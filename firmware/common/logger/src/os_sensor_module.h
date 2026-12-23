#pragma once

// Sensor module glue of the plugin contract (#17, docs/shared/plugins/README.md
// section 10). Each module has a generated <id>_module.h beside its manifest
// with a Column enum and kColumns in manifest order. resolve() maps those
// names to the board's column indices at build time, and a board hook loops
// over a static constexpr table of Module entries from its collect callback,
// so the logger and Hooks::collect keep their signatures.
//
// It lives in the logger component because Module::collect takes
// oslogger::Row. Slot, kNoSlot, InitErrorCode, init_error() and resolve() are
// board neutral and come from walkthru-earth/embedded-sensor-codecs
// (firmware/common/sensors/idf_component.yml). They are named here in
// ossensor, so module and board code reads the same as before.

#include "os_logger.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <embedded_sensor_codecs/module.h>
#include <expected>
#include <iterator>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

namespace ossensor {

using embedded_sensor_codecs::init_error;
using embedded_sensor_codecs::InitErrorCode;
using embedded_sensor_codecs::kNoSlot;
using embedded_sensor_codecs::resolve;
using embedded_sensor_codecs::Slot;
using embedded_sensor_codecs::Slots;

// The writer caps a board at kMaxColumns, so a Slot byte holds every column
// index and leaves kNoSlot free.
static_assert(telemetry::kMaxColumns < kNoSlot,
              "a Slot holds every column index and kNoSlot");

struct Module {
  std::string_view procedure;
  std::expected<void, InitErrorCode> (*init)(void *context) = nullptr;
  // Main loop only, from the board Hooks::collect.
  void (*collect)(oslogger::Row &row, std::int64_t now_us,
                  void *context) = nullptr;
  void *context = nullptr;
};

// Runs one Module::init. A call through the function pointer drops the
// [[nodiscard]] of the result, so board code calls this instead and a
// dropped result warns again. A module with no init succeeds. Kept out of
// line, so the pointer call stays in this function, where the exact stack
// rule of each board image in tools/stack_budget.json names it.
[[nodiscard, gnu::noinline]] inline std::expected<void, InitErrorCode>
init_module(const Module &module) {
  if (module.init == nullptr)
    return {};
  return module.init(module.context);
}

// Runs every Module::init of a board table in table order, once at boot on
// the board task, after the board started the buses the modules use. Each
// init logs its own failure and leaves its columns to collect, which writes
// them null or with a failure status, so one failed init never stops the
// others or the logger.
inline void init_all(std::span<const Module> modules) {
  for (const auto &module : modules)
    static_cast<void>(init_module(module));
}

// Runtime slot writes for module code. Each skips kNoSlot and any slot past
// the row, so a column of a segment the board does not select stays null and
// nothing outside the row is touched. Prefer Writer, which also checks the
// column type at build time.
inline void integer(oslogger::Row &row, Slot slot, std::int32_t value) {
  if (slot < row.data.size())
    row.integer(slot, value);
}
inline void counter(oslogger::Row &row, Slot slot, std::int64_t value) {
  if (slot < row.data.size())
    row.counter(slot, value);
}
inline void number(oslogger::Row &row, Slot slot, float value) {
  if (slot < row.data.size())
    row.number(slot, value);
}

namespace detail {
// Never defined and never constexpr, like the guards of resolve(). Writer calls
// it when a module writes a column with a call of another physical type than
// the board field, so the build stops with this name in the diagnostic.
void module_column_type_differs_from_board_field();

template <class ModuleColumn, const auto &Fields, const auto &Slots,
          auto Column>
consteval Slot typed_slot(telemetry::PhysicalType type) {
  static_assert(std::is_same_v<decltype(Column), ModuleColumn>,
                "the Column belongs to another module than this Writer");
  static_assert(std::to_underlying(Column) < std::size(Slots),
                "the Column is past the slots of this Writer");
  const Slot slot = Slots[std::to_underlying(Column)];
  if (slot != kNoSlot &&
      (slot >= std::size(Fields) || Fields[slot].type != type))
    module_column_type_differs_from_board_field();
  return slot;
}
} // namespace detail

// Typed writes of one module. ModuleColumn is that module's generated
// Column enum, Fields the board table (kFields) and Slots that module's
// resolve() result, both static constexpr. A write names a Column. The build
// stops when the Column is of another module, and when the board field has
// another type than the call. integer writes Int32, counter Int64 and number
// Float, as the manifest firmware.type says. A kNoSlot column compiles to no
// write.
//
//   static constexpr auto kSlots = ossensor::resolve(pms5003t::kColumns,
//                                                    std::span{kFields});
//   const ossensor::Writer<pms5003t::Column, kFields, kSlots> out{row};
//   out.integer<pms5003t::Column::sensor_status>(status);
template <class ModuleColumn, const auto &Fields, const auto &Slots>
  requires std::is_enum_v<ModuleColumn>
class Writer {
  static_assert(std::size(Fields) <=
                    std::tuple_size_v<decltype(oslogger::Row::data)>,
                "the board table fits in a row");

public:
  constexpr explicit Writer(oslogger::Row &row) : row_(row) {}

  template <auto Column> void integer(std::int32_t value) const {
    constexpr Slot slot =
        detail::typed_slot<ModuleColumn, Fields, Slots, Column>(
            telemetry::PhysicalType::Int32);
    if constexpr (slot != kNoSlot)
      row_.integer(slot, value);
  }
  template <auto Column> void counter(std::int64_t value) const {
    constexpr Slot slot =
        detail::typed_slot<ModuleColumn, Fields, Slots, Column>(
            telemetry::PhysicalType::Int64);
    if constexpr (slot != kNoSlot)
      row_.counter(slot, value);
  }
  template <auto Column> void number(float value) const {
    constexpr Slot slot =
        detail::typed_slot<ModuleColumn, Fields, Slots, Column>(
            telemetry::PhysicalType::Float);
    if constexpr (slot != kNoSlot)
      row_.number(slot, value);
  }

private:
  oslogger::Row &row_;
};

} // namespace ossensor
