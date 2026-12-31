#pragma once

// The SEN63C probe of the two e-paper boards on a fake bus. Each contract test
// includes its board sensor_modules.h first and calls epaperprobe::check(). A
// host model proves the board logic only, never a real sensor.

#include <array>
#include <cassert>
#include <cstdint>
#include <embedded_sensor_codecs/sen6x.h>
#include <embedded_sensor_codecs/sensirion_crc.h>
#include <expected>
#include <span>
#include <string_view>
#include <vector>

namespace epaperprobe {
using board_modules::ProbeError;
using embedded_sensor_codecs::Sen6x;
using embedded_sensor_codecs::Sen6xError;

// One sensor on the bus. It answers the commands of a probe and refuses every
// other one, so a probe that starts or reads a measurement fails the test.
struct Bus {
  std::string_view name;
  bool powered = true;
  bool nack_name = false;
  bool corrupt_name = false;
  bool identity_fails = false; // serial number and version
  std::uint16_t command = 0;
  std::vector<std::uint16_t> commands{};

  [[nodiscard]] embedded_sensor_codecs::Sen6xIo io() {
    return {.context = this,
            .write = write,
            .read = read,
            .delay_ms = [](void *, std::uint32_t) {}};
  }
  static bool write(void *context, std::uint8_t address,
                    std::span<const std::uint8_t> data) {
    auto &bus = *static_cast<Bus *>(context);
    assert(address == Sen6x::kAddress && data.size() == 2);
    bus.command = static_cast<std::uint16_t>((data[0] << 8) | data[1]);
    bus.commands.push_back(bus.command);
    switch (bus.command) {
    case 0x0104: // stop
      return bus.powered;
    case 0xD014: // product name
      return bus.powered && !bus.nack_name;
    case 0xD033: // serial number
    case 0xD100: // version
      return bus.powered && !bus.identity_fails;
    default:
      assert(false && "a command a probe must not send");
      return false;
    }
  }
  static bool read(void *context, std::uint8_t, std::span<std::uint8_t> data) {
    const auto &bus = *static_cast<Bus *>(context);
    const std::string_view text = bus.command == 0xD014   ? bus.name
                                  : bus.command == 0xD033 ? "0123ABCD"
                                                          : "\x05\x02";
    for (std::size_t i = 0; i < data.size() / 3; ++i) {
      const auto byte = [text](std::size_t at) {
        return at < text.size() ? static_cast<std::uint8_t>(text[at])
                                : std::uint8_t{0};
      };
      const std::array<std::uint8_t, 2> word{byte(2 * i), byte(2 * i + 1)};
      data[3 * i] = word[0];
      data[3 * i + 1] = word[1];
      data[3 * i + 2] = embedded_sensor_codecs::sensirion_crc8(word);
    }
    if (bus.command == 0xD014 && bus.corrupt_name)
      data[0] ^= 1;
    return true;
  }
};

struct Board {
  Bus bus;
  Sen6x driver{bus.io()};
  board_modules::Sen63cSnapshot snapshot{};
  board_modules::SensorProbe probe{};

  explicit Board(std::string_view name) : bus{.name = name} {}
  Board(const Board &) = delete;
  Board &operator=(const Board &) = delete;
  std::expected<void, ProbeError> run(std::int64_t now) {
    bus.commands.clear();
    return board_modules::probe_sensor(driver, snapshot, probe, now);
  }
};

[[nodiscard]] inline std::size_t
reported(const board_modules::Sen63cSnapshot &snapshot) {
  std::size_t count = 0;
  board_modules::each_sensor(
      snapshot, [&count](const oslogger::SensorReport &) { ++count; });
  return count;
}

// Status 0, every other sensor column null and no sensor in the footer.
inline void check_missing(const board_modules::Sen63cSnapshot &snapshot,
                          std::int64_t now) {
  using namespace telemetry::contract;
  assert(!snapshot.present && reported(snapshot) == 0);
  const auto reading = board_modules::reading_of(snapshot, now);
  assert(reading.status == ossensor::sen63c::kStatusMissing);
  Sample row{};
  board_modules::write_sen63c(row, reading);
  for (std::size_t i = 0; i < field_count; ++i)
    assert(row.valid[i] == (i == sensor_status));
  assert(row.data[sensor_status] == ossensor::sen63c::kStatusMissing);
}

inline void check_taken(const Board &board, std::int64_t now) {
  assert(board.snapshot.present && reported(board.snapshot) == 1);
  assert(std::string_view{board.snapshot.model.data()} == "SEN63C");
  assert(board.probe.next_attempt_us == now); // the start may follow at once
  assert(!board.probe.logged);
}

inline void right_model() {
  Board board{"SEN63C"};
  assert(board.run(5));
  check_taken(board, 5);
  assert(std::string_view{board.snapshot.firmware.data()} == "5.2");
  assert(std::string_view{board.probe.serial.data()} == "0123ABCD");
  assert((board.bus.commands ==
          std::vector<std::uint16_t>{0x0104, 0xD014, 0xD033, 0xD100}));
  // The name decides alone. The serial number and the version are for the log.
  Board bare{"SEN63C"};
  bare.bus.identity_fails = true;
  assert(bare.run(5));
  check_taken(bare, 5);
  assert(!bare.snapshot.firmware[0] && !bare.probe.serial[0]);
}

// The name is all the board asks another model.
inline void other_model() {
  for (const std::string_view name :
       {"SEN62", "SEN65", "SEN66", "SEN68", "SEN69C", "SEN63", "SEN63CX",
        "sen63c", " SEN63C"}) {
    Board board{name};
    const auto found = board.run(0);
    assert(!found && found.error() == ProbeError::WrongModel);
    assert(board.probe.name.view() == name);
    assert((board.bus.commands == std::vector<std::uint16_t>{0x0104, 0xD014}));
    check_missing(board.snapshot, 0);
    // A SEN63C in its place is taken at the next try.
    board.bus.name = "SEN63C";
    const auto next = board.probe.next_attempt_us;
    assert(next == board_modules::kRetryMinUs);
    assert(board.run(next));
    check_taken(board, next);
  }
}

// An empty name may come from a sensor that is still starting.
inline void empty_name() {
  Board board{""};
  const auto found = board.run(0);
  assert(!found && found.error() == ProbeError::NoName);
  check_missing(board.snapshot, 0);
  board.bus.name = "SEN63C";
  assert(board.run(board.probe.next_attempt_us));
  check_taken(board, board_modules::kRetryMinUs);
}

inline void read_error_then_right_model() {
  // One bad read at boot, a NACK, a bad CRC or no power yet.
  for (const auto fault : {&Bus::nack_name, &Bus::corrupt_name}) {
    Board board{"SEN63C"};
    board.bus.*fault = true;
    const auto found = board.run(0);
    assert(!found && found.error() == ProbeError::NoAnswer);
    assert(
        board.probe.error ==
        (fault == &Bus::nack_name ? Sen6xError::WriteNack : Sen6xError::Crc));
    check_missing(board.snapshot, 0);
    board.bus.*fault = false;
    assert(board.run(board.probe.next_attempt_us));
    check_taken(board, board_modules::kRetryMinUs);
  }
  // A day without an answer, then another model for a day. The board tries at
  // least once a minute, so the SEN63C is never locked out.
  Board board{"SEN66"};
  board.bus.powered = false;
  std::int64_t now = 0;
  unsigned lines = 0;
  for (unsigned i = 0; i < 2880; ++i) {
    board.bus.powered = i >= 1440;
    const auto found = board.run(now);
    assert(!found);
    assert(found.error() ==
           (i >= 1440 ? ProbeError::WrongModel : ProbeError::NoAnswer));
    lines += board.probe.log_once(found.error());
    const auto wait = board.probe.next_attempt_us - now;
    assert(wait > 0 && wait <= board_modules::kRetryMaxUs);
    now = board.probe.next_attempt_us;
  }
  assert(lines == 2); // one per reason
  check_missing(board.snapshot, now);
  board.bus.name = "SEN63C";
  assert(board.run(now));
  check_taken(board, now);
}

inline void check() {
  right_model();
  other_model();
  empty_name();
  read_error_then_right_model();
}
} // namespace epaperprobe
