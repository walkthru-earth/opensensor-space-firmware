#pragma once

// Fake SEN63C and SPS30 on one I2C bus with a fake clock, for
// tools/test_waveshare_contract.cpp (#292). They answer the commands
// sensor_bringup.h sends, from the SEN6x datasheet 4.8 and the SPS30 datasheet
// 6.3, and refuse every other command, so a new command fails the test. A
// host model proves the board logic only, never the real sensors.

#include "../firmware/esp-idf-waveshare-sim7670g/logger/sensor_bringup.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstdint>
#include <embedded_sensor_codecs/sen6x.h>
#include <embedded_sensor_codecs/sensirion_crc.h>
#include <embedded_sensor_codecs/sps30.h>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace fakebus {
using embedded_sensor_codecs::Sen6x;
using embedded_sensor_codecs::Sps30;

inline std::int64_t clock_us = 0;
// The longest pass over both sensors since the last reset.
inline std::int64_t longest_poll_us = 0;
inline std::string logged;

struct Sensor {
  bool powered = false;
  bool measuring = false;
  bool silent = false; // measures but never has a new result
  bool stop_nack_idle = false;
  std::uint16_t failing = 0; // this command NACKs
  std::uint32_t status = 0;
  std::int64_t started_us = 0;
  std::int64_t read_second = 0; // the result second read last
  unsigned starts = 0;
  unsigned stops = 0;
  unsigned unanswered = 0; // commands sent while it had no power
  unsigned clears = 0;
  std::uint16_t command = 0;
  std::string name;
  std::uint16_t version = 0;

  void power_on() {
    powered = true;
    measuring = false;
    read_second = 0;
  }
  void power_off() { powered = measuring = false; }
  void start() {
    ++starts;
    measuring = true;
    started_us = clock_us;
    read_second = 0;
  }
  [[nodiscard]] std::int64_t second() const {
    return measuring ? (clock_us - started_us) / 1000000 : 0;
  }
  [[nodiscard]] bool ready() const { return !silent && second() > read_second; }
};
inline Sensor sen63c{};
inline Sensor sps30{};
// Raw words the sensors send, set by the test.
inline std::array<std::uint16_t, 7> sen_mass{};
inline std::array<std::uint16_t, 5> sen_number{};
inline std::array<float, 10> sps_values{};
inline std::vector<std::uint16_t> seen; // each command, both sensors

inline Sensor &at(std::uint8_t address) {
  assert(address == Sen6x::kAddress || address == Sps30::kAddress);
  return address == Sen6x::kAddress ? sen63c : sps30;
}
inline bool write(void *, std::uint8_t address,
                  std::span<const std::uint8_t> data) {
  auto &sensor = at(address);
  if (!sensor.powered) {
    ++sensor.unanswered;
    return false;
  }
  assert(data.size() >= 2);
  const auto command = static_cast<std::uint16_t>((data[0] << 8) | data[1]);
  seen.push_back(command);
  if (command == sensor.failing)
    return false;
  sensor.command = command;
  const bool sps = &sensor == &sps30;
  switch (command) {
  case 0x0021: // SEN6x start
    assert(!sps && !sensor.measuring && data.size() == 2);
    sensor.start();
    return true;
  case 0x0010: // SPS30 start, big endian float
    assert(sps && !sensor.measuring && data.size() == 5 && data[2] == 0x03);
    sensor.start();
    return true;
  case 0x0104:
    ++sensor.stops;
    if (!sensor.measuring && sensor.stop_nack_idle)
      return false;
    sensor.measuring = false;
    return true;
  case 0xD210: // SEN6x read and clear, SPS30 clear
    ++sensor.clears;
    if (sps)
      sensor.status = 0;
    return true;
  case 0xD014: // Get Product Name exists on the SEN6x only
    return !sps;
  // The board takes the SEN63C by its name (0xD014) and never asks its type.
  // identify() would leave the name empty (#292).
  case 0xD002:
    assert(sps);
    return true;
  case 0x0202:
  case 0x0471:
  case 0x0316:
  case 0x0300:
  case 0xD033:
  case 0xD100:
  case 0xD206:
    return true;
  default:
    assert(false && "a command the fake sensors do not know");
    return false;
  }
}
inline std::vector<std::uint16_t> text_words(std::string_view text,
                                             std::size_t words) {
  std::vector<std::uint16_t> out(words);
  for (std::size_t i = 0; i < text.size(); ++i)
    out[i / 2] |= static_cast<std::uint16_t>(static_cast<unsigned char>(text[i])
                                             << (i % 2 ? 0 : 8));
  return out;
}
inline std::vector<std::uint16_t> reply(Sensor &sensor) {
  const bool sps = &sensor == &sps30;
  switch (sensor.command) {
  case 0x0202:
    return {static_cast<std::uint16_t>(sensor.ready())};
  case 0x0471:
    sensor.read_second = sensor.second();
    return {sen_mass.begin(), sen_mass.end()};
  case 0x0316:
    return {sen_number.begin(), sen_number.end()};
  case 0x0300: {
    sensor.read_second = sensor.second();
    std::vector<std::uint16_t> out;
    for (const auto value : sps_values) {
      const auto bits = std::bit_cast<std::uint32_t>(value);
      out.push_back(static_cast<std::uint16_t>(bits >> 16));
      out.push_back(static_cast<std::uint16_t>(bits));
    }
    return out;
  }
  case 0xD002:
    return text_words(sensor.name, 4);
  case 0xD014:
    return text_words(sensor.name, 16);
  case 0xD033:
    return text_words("0123456789ABCDEF", 16);
  case 0xD100:
    return {sensor.version};
  case 0xD206:
  case 0xD210: {
    const auto raw = sensor.status;
    if (sensor.command == 0xD210 && !sps)
      sensor.status = 0;
    return {static_cast<std::uint16_t>(raw >> 16),
            static_cast<std::uint16_t>(raw)};
  }
  default:
    return {};
  }
}
inline bool read(void *, std::uint8_t address, std::span<std::uint8_t> data) {
  auto &sensor = at(address);
  if (!sensor.powered)
    return false;
  const auto words = reply(sensor);
  if (data.size() != words.size() * 3)
    return false;
  for (std::size_t i = 0; i < words.size(); ++i) {
    const std::array<std::uint8_t, 2> word{
        static_cast<std::uint8_t>(words[i] >> 8),
        static_cast<std::uint8_t>(words[i])};
    data[i * 3] = word[0];
    data[i * 3 + 1] = word[1];
    data[i * 3 + 2] = embedded_sensor_codecs::sensirion_crc8(word);
  }
  return true;
}
inline void delay_ms(void *, std::uint32_t milliseconds) {
  clock_us += std::int64_t{milliseconds} * 1000;
}

inline constexpr board_modules::Host kHost{
    .now_us = [] { return clock_us; },
    .print = [](const char *line) { logged += line; },
    .bus_error = [] { return 259; },
};

// Fresh sensors, both powered and idle, with plausible values.
inline void reset() {
  clock_us = 600000;
  longest_poll_us = 0;
  logged.clear();
  seen.clear();
  sen63c = {.powered = true, .name = "SEN63C", .version = 0x0503};
  sps30 = {.powered = true, .name = "00080000", .version = 0x0202};
  // PM 1.1, 2.2, 3.3, 4.4 ug/m3, RH 45.67 %, T 23.5 C, CO2 612 ppm.
  sen_mass = {11, 22, 33, 44, 4567, 4700, 612};
  sen_number = {101, 102, 103, 104, 105};
  sps_values = {1.5F,  2.5F,  3.5F,  4.5F,  10.5F,
                11.5F, 12.5F, 13.5F, 14.5F, 0.55F};
}

// The two board sensors on this bus, with the module table that reads them.
struct Rig {
  board_modules::Sen63cSnapshot sen63c_snapshot{};
  board_modules::Sps30Snapshot sps30_snapshot{};
  board_modules::Sen63cSensor sen63c{
      {.write = write, .read = read, .delay_ms = delay_ms},
      kHost,
      sen63c_snapshot};
  board_modules::Sps30Sensor sps30{
      {.write = write, .read = read, .delay_ms = delay_ms},
      kHost,
      sps30_snapshot};

  // The main loop for `seconds`, one pass every 100 ms.
  // `blocking` is what the board passes, false shortly before a sample.
  void run(double seconds, bool blocking = true) {
    const auto end = clock_us + static_cast<std::int64_t>(seconds * 1000000);
    while (clock_us < end) {
      const auto before = clock_us;
      sen63c.poll(blocking);
      sps30.poll(blocking);
      longest_poll_us = std::max(longest_poll_us, clock_us - before);
      clock_us += 100000;
    }
  }
  // One row, as collect() writes it.
  [[nodiscard]] oslogger::Row row() {
    board_modules::Sources sources{.sen63c = &sen63c_snapshot,
                                   .sps30 = &sps30_snapshot};
    oslogger::Row out{};
    board_modules::collect_sen63c(out, clock_us, &sources);
    board_modules::collect_sps30(out, clock_us, &sources);
    return out;
  }
};
} // namespace fakebus
