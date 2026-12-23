#pragma once

// The sensors that answered since boot, for the footer `sensors` (decision
// record 0008). The board reports each one with the start of its column names,
// and the logger keeps it for the rest of the boot. Fixed size and pure. The
// caller holds the lock.
//
// There is no place for a serial here. A SEN63C and an SPS30 report one, and
// it must never reach a file, since it would name the hardware for ever. The
// footer takes only the serial the owner typed (config::SensorSerial).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

namespace oslogger {
struct SensorReport {
  // The product name the sensor reports. A Plantower reports none, so there
  // it is the model the build expects.
  std::string_view model;
  // `sen6x_` or `sps30_`, empty for the main sensor, which has the plain
  // names.
  std::string_view prefix;
  // The firmware version as text, empty when the sensor gave none.
  std::string_view firmware;
};

// The frame counters of a Plantower main sensor since boot, and the last error
// byte it sent.
struct SensorErrors {
  std::uint32_t checksum = 0;
  std::uint32_t length = 0;
  std::uint32_t last_error = 0;
};

struct SensorEntry {
  // A SEN6x product name is at most 32 bytes.
  std::array<char, 33> model{};
  std::array<char, 9> prefix{};
  std::array<char, 14> firmware{};
};

// The footer.json prefix pattern, ^(?:[a-z][a-z0-9]*_)?$.
[[nodiscard]] constexpr bool sensor_prefix(std::string_view prefix) {
  if (prefix.empty())
    return true;
  if (prefix.size() < 2 || prefix.back() != '_' || prefix[0] < 'a' ||
      prefix[0] > 'z')
    return false;
  return std::all_of(prefix.begin(), prefix.end() - 1, [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
  });
}

class SensorList {
public:
  static constexpr std::size_t kMax = 3;

  // Keeps `report`, or replaces the entry with the same prefix. The main
  // sensor goes first, the others follow in the order they answered. False
  // when the report is not valid or the list is full.
  [[nodiscard]] constexpr bool report(const SensorReport &report) {
    SensorEntry entry;
    if (report.model.empty() || !sensor_prefix(report.prefix) ||
        !copy(entry.model, report.model) ||
        !copy(entry.prefix, report.prefix) ||
        !copy(entry.firmware, report.firmware))
      return false;
    const auto end = entries_.begin() + count_;
    const auto same = std::find_if(entries_.begin(), end,
                                   [&entry](const SensorEntry &candidate) {
                                     return candidate.prefix == entry.prefix;
                                   });
    if (same != end) {
      *same = entry;
      return true;
    }
    if (count_ == kMax)
      return false;
    *end = entry;
    ++count_;
    if (report.prefix.empty())
      std::rotate(entries_.begin(), end, end + 1);
    return true;
  }
  [[nodiscard]] constexpr std::span<const SensorEntry> entries() const {
    return std::span(entries_).first(count_);
  }

private:
  template <std::size_t N>
  static constexpr bool copy(std::array<char, N> &out, std::string_view text) {
    if (text.size() >= N)
      return false;
    std::copy(text.begin(), text.end(), out.begin());
    return true;
  }

  std::array<SensorEntry, kMax> entries_{};
  std::size_t count_ = 0;
};
} // namespace oslogger
