#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>

#include <os_wipe.h>

#include "os_logger_pin_gate.h"

// Keeps secrets out of the FreeRTOS command queue (#171). xQueueReset only
// rewinds the queue pointers (pinned FreeRTOS queue.c xQueueGenericReset), so
// a PSK or PIN copied into a queue item stays in RAM until a later command
// lands in that slot. A command that carries a secret is copied once into a
// worker-owned SecretSlot instead, and the queue gets only a marker with no
// payload. The worker serves the held value and release() wipes it with the
// shared opensensor::wipe_bytes.
//
// One value at a time. put() claims the slot with a compare and swap, so the
// BLE host, the LAN task and the main loop may race for it, and a second
// caller gets false while the first value is held. The caller then answers
// busy, as for a full queue. Only the worker calls held() and release().
// The value lives in storage the owner attaches once before any producer
// runs, PSRAM on the device, so the slot itself costs internal DRAM only its
// state and a pointer. A slot with no storage refuses every put().
// Pure and host tested (logger/tests/test_privacy.cpp).
namespace oslogger {

template <typename T> class SecretSlot {
public:
  // Points the slot at its storage. Once, before any producer runs.
  void attach(T *storage) { value_ = storage; }

  // Copies `value` into the slot. False, and nothing copied, while the slot
  // holds an earlier value or has no storage.
  [[nodiscard]] bool put(const T &value) {
    return put_with([&value](T &slot) { slot = value; });
  }

  // Lets `fill(T &)` write the value straight into the slot, so a producer
  // keeps no copy of the secret on its own stack. Same refusals as put().
  template <typename Fill> [[nodiscard]] bool put_with(Fill &&fill) {
    if (value_ == nullptr)
      return false;
    auto expected = State::Free;
    if (!state_.compare_exchange_strong(expected, State::Writing,
                                        std::memory_order_acquire))
      return false;
    fill(*value_);
    state_.store(State::Full, std::memory_order_release);
    return true;
  }

  // The held value, or null when the slot holds none. Worker only.
  [[nodiscard]] T *held() {
    return state_.load(std::memory_order_acquire) == State::Full ? value_
                                                                 : nullptr;
  }

  // Wipes the value and frees the slot. Called by the worker after it served
  // the value, after a queue reset dropped its marker, and by the producer
  // when its marker could not be queued.
  void release() {
    if (value_ != nullptr)
      opensensor::wipe_bytes(*value_);
    state_.store(State::Free, std::memory_order_release);
  }

  [[nodiscard]] bool busy() const {
    return state_.load(std::memory_order_acquire) != State::Free;
  }

private:
  enum class State : std::uint8_t { Free, Writing, Full };
  std::atomic<State> state_{State::Free};
  T *value_ = nullptr;
};

// The serial commands that carry the device PIN or a credential. A line that
// names one of these verbs goes through the serial SecretSlot, never the
// queue, whatever surrounds it.
namespace secret_command {

enum class Verb : std::uint8_t { ConfigHex, EraseArchive, FactoryReset };

inline constexpr std::string_view kConfigHex = "parquet config-hex";
inline constexpr std::string_view kEraseArchive = "parquet erase-archive";
inline constexpr std::string_view kFactoryReset = "parquet factory-reset";

[[nodiscard]] constexpr std::string_view verb_name(Verb verb) {
  using enum Verb;
  switch (verb) {
  case ConfigHex:
    return "config-hex";
  case EraseArchive:
    return "erase-archive";
  case FactoryReset:
    return "factory-reset";
  }
  return "unknown";
}

// The verb whose word starts `line`, the word followed by a space or the end.
[[nodiscard]] constexpr bool word_at(std::string_view line,
                                     std::string_view word) {
  return line.starts_with(word) &&
         (line.size() == word.size() || line[word.size()] == ' ');
}

// True when `needle` appears anywhere in `line`, ASCII case ignored.
[[nodiscard]] constexpr bool contains_folded(std::string_view line,
                                             std::string_view needle) {
  const auto fold = [](char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
  };
  if (needle.size() > line.size())
    return false;
  for (std::size_t start = 0; start + needle.size() <= line.size(); ++start) {
    std::size_t i = 0;
    while (i < needle.size() && fold(line[start + i]) == needle[i])
      ++i;
    if (i == needle.size())
      return true;
  }
  return false;
}

// True for any line that names a secret verb anywhere, in any case and
// spacing, so a mistyped `Parquet  config-hex <pin> <hex>` also stays out of
// the queue. parse() then refuses what is not the exact form.
[[nodiscard]] constexpr bool carries_secret(std::string_view line) {
  return contains_folded(line, kConfigHex.substr(8)) ||
         contains_folded(line, kEraseArchive.substr(8)) ||
         contains_folded(line, kFactoryReset.substr(8));
}
static_assert(kConfigHex.substr(8) == "config-hex" &&
              kEraseArchive.substr(8) == "erase-archive" &&
              kFactoryReset.substr(8) == "factory-reset");

// Why a secret line could not be parsed. Error only.
enum class [[nodiscard]] ParseError : std::uint8_t {
  Unknown, // no secret verb
  Missing, // the PIN, or the hex of config-hex, is absent
  Extra,   // text after the PIN of erase-archive or factory-reset
};

[[nodiscard]] constexpr const char *parse_error_name(ParseError error) {
  using enum ParseError;
  switch (error) {
  case Unknown:
    return "unknown-command";
  case Missing:
    return "missing-argument";
  case Extra:
    return "extra-argument";
  }
  return "unknown";
}

// One parsed line. `pin` and `hex` are views into the slot, wiped with it.
struct Parsed {
  Verb verb = Verb::ConfigHex;
  std::string_view pin;
  std::string_view hex; // config-hex only
};

// `<verb> <pin>` for erase-archive and factory-reset, `<verb> <pin> <hex>`
// for config-hex. Single spaces, the PIN is not checked here.
[[nodiscard]] constexpr std::expected<Parsed, ParseError>
parse(std::string_view line) {
  Parsed parsed{};
  std::string_view word;
  if (word_at(line, kConfigHex)) {
    parsed.verb = Verb::ConfigHex;
    word = kConfigHex;
  } else if (word_at(line, kEraseArchive)) {
    parsed.verb = Verb::EraseArchive;
    word = kEraseArchive;
  } else if (word_at(line, kFactoryReset)) {
    parsed.verb = Verb::FactoryReset;
    word = kFactoryReset;
  } else {
    return std::unexpected(ParseError::Unknown);
  }
  std::string_view rest = line.substr(word.size());
  if (rest.size() < 2)
    return std::unexpected(ParseError::Missing);
  rest.remove_prefix(1);
  const auto space = rest.find(' ');
  parsed.pin = rest.substr(0, space);
  if (parsed.pin.empty())
    return std::unexpected(ParseError::Missing);
  const std::string_view after =
      space == std::string_view::npos ? std::string_view{} : rest.substr(space);
  if (parsed.verb == Verb::ConfigHex) {
    if (after.size() < 2)
      return std::unexpected(ParseError::Missing);
    parsed.hex = after.substr(1);
  } else if (!after.empty()) {
    return std::unexpected(ParseError::Extra);
  }
  return parsed;
}

// What the worker does with one held line. `run` is set only after the PIN
// check passed, so a refused PIN or a line that is not a form runs nothing.
// `refused` and `unparsed` say why not, for the refusal log line, which
// names the verb and never the digits.
struct Decision {
  std::optional<Verb> run;
  Verb verb = Verb::ConfigHex;
  std::optional<pin_gate::Refusal> refused;
  std::optional<ParseError> unparsed;
  std::string_view hex; // config-hex only, a view into the line
};

// Parses `line` and checks its PIN against `pin` through `gate`. No gate, as
// before begin() made it, refuses as Locked.
[[nodiscard]] inline Decision decide(std::string_view line, std::uint32_t pin,
                                     pin_gate::Gate *gate,
                                     std::int64_t now_us) {
  Decision decision;
  const auto parsed = parse(line);
  if (!parsed) {
    decision.unparsed = parsed.error();
    return decision;
  }
  decision.verb = parsed->verb;
  if (gate == nullptr) {
    decision.refused = pin_gate::Refusal::Locked;
    return decision;
  }
  const auto checked = gate->check(parsed->pin, pin, now_us);
  if (!checked) {
    decision.refused = checked.error();
    return decision;
  }
  decision.run = parsed->verb;
  decision.hex = parsed->hex;
  return decision;
}

} // namespace secret_command
} // namespace oslogger
