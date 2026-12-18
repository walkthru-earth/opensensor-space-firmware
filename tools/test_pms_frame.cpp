// Plantower frame parser from walkthru-earth/embedded-sensor-codecs on byte
// streams, including the two length guards from the library PR #1 review and
// the command answer rule of codecs 1.1.0 and later.
// The library runs the same cases in its own CI. This copy builds the commit
// the board locks name, through tools/sensor_codecs_library.py.

#include <embedded_sensor_codecs/pms_frame.h>

#include <array>
#include <cassert>
#include <cstdint>
#include <vector>

namespace {
namespace plantower = embedded_sensor_codecs::plantower;

std::array<std::uint8_t, 32> frame(std::uint16_t word11, std::uint16_t word12,
                                   std::uint8_t error = 0) {
  std::array<std::uint8_t, 32> bytes{};
  bytes[0] = 0x42;
  bytes[1] = 0x4d;
  bytes[3] = 28;
  for (int i = 0; i < 10; ++i)
    bytes[4 + 2 * i + 1] = static_cast<std::uint8_t>(i + 1);
  bytes[24] = static_cast<std::uint8_t>(word11 >> 8);
  bytes[25] = static_cast<std::uint8_t>(word11);
  bytes[26] = static_cast<std::uint8_t>(word12 >> 8);
  bytes[27] = static_cast<std::uint8_t>(word12);
  bytes[28] = 7;
  bytes[29] = error;
  std::uint16_t sum = 0;
  for (int i = 0; i < 30; ++i)
    sum = static_cast<std::uint16_t>(sum + bytes[i]);
  bytes[30] = static_cast<std::uint8_t>(sum >> 8);
  bytes[31] = static_cast<std::uint8_t>(sum);
  return bytes;
}

// The firmware tests fed push(byte, frame), which kept the last frame. This
// keeps that shape so the checks below read the same.
bool push(plantower::Parser &parser, std::uint8_t byte,
          plantower::Frame &result) {
  if (const auto parsed = parser.push(byte)) {
    result = *parsed;
    return true;
  }
  return false;
}

void models() {
  const auto bytes = frame(251, 634);
  plantower::Parser temp_parser{plantower::Model::Pms5003t};
  plantower::Frame result{};
  for (std::size_t i = 0; i < 31; ++i)
    assert(!push(temp_parser, bytes[i], result));
  assert(push(temp_parser, bytes[31], result));
  assert(result.particle_count_fields == 4);
  assert(result.particle_counts[3] == 10);
  assert(result.particle_counts[4] == 0 && result.particle_counts[5] == 0);
  assert(result.has_temperature_humidity);
  assert(result.temperature_deci_c == 251);
  assert(result.humidity_deci_percent == 634);
  assert(result.atmospheric_pm25 == 5);
  assert(result.cf1_pm1 == 1 && result.cf1_pm25 == 2 && result.cf1_pm10 == 3);
  assert(result.atmospheric_pm1 == 4 && result.atmospheric_pm10 == 6);
  assert(result.firmware_version == 7 && result.sensor_error == 0);
  plantower::Parser particle_parser{plantower::Model::Pmsa003};
  for (std::uint8_t byte : bytes)
    static_cast<void>(push(particle_parser, byte, result));
  assert(result.particle_count_fields == 6);
  assert(result.particle_counts[4] == 251);
  assert(result.particle_counts[5] == 634);
  assert(!result.has_temperature_humidity);
  auto bad = bytes;
  bad[12] ^= 1;
  for (std::uint8_t byte : bad)
    assert(!push(temp_parser, byte, result));
  assert(temp_parser.checksum_failures() == 1);
  for (std::uint8_t byte : bytes)
    static_cast<void>(push(temp_parser, byte, result));
  assert(result.has_temperature_humidity && result.temperature_deci_c == 251);

  // A negative PMS5003T temperature is two's complement, -1.5 C is -15.
  const auto cold = frame(static_cast<std::uint16_t>(-15), 500);
  plantower::Parser cold_parser{plantower::Model::Pms5003t};
  for (std::uint8_t byte : cold)
    static_cast<void>(push(cold_parser, byte, result));
  assert(result.temperature_deci_c == -15);

  // The sensor error byte is passed through.
  const auto failing = frame(0, 0, 0x5a);
  plantower::Parser error_parser{plantower::Model::Pmsa003};
  for (std::uint8_t byte : failing)
    static_cast<void>(push(error_parser, byte, result));
  assert(result.sensor_error == 0x5a);
}

// A cut frame, then a header with a bad length, then a good frame. The
// checksum failure moves the bad header to the front with its length word
// already there. It counts as a length failure, not a second checksum
// failure, and the good frame still parses on its last byte. Length 5 stands
// for a bad length, because length 4 is a command answer (codecs 1.1.0 and
// later), checked second.
void resynchronize() {
  const auto bytes = frame(251, 634);
  plantower::Frame result{};
  plantower::Parser resync{plantower::Model::Pms5003t};
  std::vector<std::uint8_t> stream(bytes.begin(), bytes.begin() + 14);
  for (std::uint8_t byte : {0x42, 0x4d, 0x00, 0x05})
    stream.push_back(byte);
  stream.insert(stream.end(), bytes.begin(), bytes.end());
  std::size_t parsed = 0, at = 0;
  for (std::uint8_t byte : stream) {
    ++at;
    if (push(resync, byte, result))
      parsed = at;
  }
  assert(parsed == stream.size());
  assert(resync.checksum_failures() == 1 && resync.length_failures() == 1);
  assert(result.temperature_deci_c == 251 && result.atmospheric_pm25 == 5);

  // The same cut frame, then 42 4D 00 04. That header is a command answer
  // since codecs 1.1.0, never a length failure. Its 8 bytes run into the good
  // frame's header, so its sum fails too, and the good frame still parses.
  // Codecs 1.0.0 counted one checksum and one length failure here.
  plantower::Parser answer_resync{plantower::Model::Pms5003t};
  std::vector<std::uint8_t> answer_stream(bytes.begin(), bytes.begin() + 14);
  for (std::uint8_t byte : {0x42, 0x4d, 0x00, 0x04})
    answer_stream.push_back(byte);
  answer_stream.insert(answer_stream.end(), bytes.begin(), bytes.end());
  parsed = 0;
  at = 0;
  for (std::uint8_t byte : answer_stream) {
    ++at;
    if (push(answer_resync, byte, result))
      parsed = at;
  }
  assert(parsed == answer_stream.size());
  assert(answer_resync.checksum_failures() == 2 &&
         answer_resync.length_failures() == 0 &&
         answer_resync.command_answers() == 0);
  assert(result.temperature_deci_c == 251 && result.atmospheric_pm25 == 5);

  // Noise before a header, a lone 0x42 at the end of a bad header, two frames
  // back to back.
  plantower::Parser noisy{plantower::Model::Pms5003t};
  std::vector<std::uint8_t> noise{0x00, 0x4d, 0x42, 0x00, 0x42};
  noise.insert(noise.end(), bytes.begin(), bytes.end());
  noise.insert(noise.end(), bytes.begin(), bytes.end());
  int frames = 0;
  for (std::uint8_t byte : noise)
    frames += push(noisy, byte, result) ? 1 : 0;
  assert(frames == 2);
  assert(noisy.checksum_failures() == 0 && noisy.length_failures() == 0);
}

// The fourth byte check in push(). A fresh header with a wrong length is
// refused there as a length failure, not later as a checksum failure. The
// cases here use length 5 and 6, because length 4 is a command answer, see
// command_answer_counting().
void bad_length_on_fresh_header() {
  const auto bytes = frame(251, 634);
  plantower::Frame result{};
  plantower::Parser parser{plantower::Model::Pms5003t};
  std::vector<std::uint8_t> stream{0x42, 0x4d, 0x00, 0x05};
  stream.insert(stream.end(), bytes.begin(), bytes.end());
  int frames = 0;
  for (std::uint8_t byte : stream)
    frames += push(parser, byte, result) ? 1 : 0;
  assert(frames == 1);
  assert(parser.length_failures() == 1);
  assert(parser.checksum_failures() == 0);
  assert(result.temperature_deci_c == 251);
}

// The resync loop from firmware #178. After a cut frame, two bad headers in a
// row are each refused for their length, so the loop must keep moving past
// every wrong length word, not stop after one.
void two_bad_headers_after_cut_frame() {
  const auto bytes = frame(251, 634);
  plantower::Frame result{};
  plantower::Parser parser{plantower::Model::Pms5003t};
  std::vector<std::uint8_t> stream(bytes.begin(), bytes.begin() + 14);
  for (std::uint8_t byte : {0x42, 0x4d, 0x00, 0x05, 0x42, 0x4d, 0x00, 0x06})
    stream.push_back(byte);
  stream.insert(stream.end(), bytes.begin(), bytes.end());
  int frames = 0;
  for (std::uint8_t byte : stream)
    frames += push(parser, byte, result) ? 1 : 0;
  assert(frames == 1);
  assert(parser.length_failures() == 2);
  assert(parser.checksum_failures() == 1);
  assert(result.temperature_deci_c == 251);
}
// Length word 4 is the 8-byte answer to a passive mode command. From codecs
// 1.1.0 every parser takes it, pinned ones too, so it is never a length
// failure. A good answer counts in command_answers() only. One with a bad
// sum, or 42 4D 00 04 from line noise, is a checksum failure once 8 bytes
// are in. Codecs 1.0.0 counted all three as length failures. The
// pms_length_errors and pms_checksum_errors columns follow this rule.
std::vector<std::uint8_t> answer(bool good_sum) {
  std::vector<std::uint8_t> bytes{0x42, 0x4d, 0x00, 0x04, 0xe4, 0x00};
  std::uint16_t sum = 0;
  for (const std::uint8_t byte : bytes)
    sum = static_cast<std::uint16_t>(sum + byte);
  if (!good_sum)
    sum = static_cast<std::uint16_t>(sum ^ 1);
  bytes.push_back(static_cast<std::uint8_t>(sum >> 8));
  bytes.push_back(static_cast<std::uint8_t>(sum));
  return bytes;
}

void command_answer_counting() {
  const auto bytes = frame(251, 634);
  struct Case {
    bool frame_before;
    std::vector<std::uint8_t> between;
    int frames;
    std::uint32_t checksum_failures;
    std::uint32_t command_answers;
  };
  const std::array<Case, 3> cases{{
      {.frame_before = true,
       .between = answer(true),
       .frames = 2,
       .checksum_failures = 0,
       .command_answers = 1},
      {.frame_before = true,
       .between = answer(false),
       .frames = 2,
       .checksum_failures = 1,
       .command_answers = 0},
      // Line noise. The parser waits for 8 bytes, so it reads the next
      // frame's first 4 bytes as the answer's tail, fails the sum and finds
      // that frame's header again.
      {.frame_before = false,
       .between = {0x42, 0x4d, 0x00, 0x04},
       .frames = 1,
       .checksum_failures = 1,
       .command_answers = 0},
  }};
  for (const auto model :
       {plantower::Model::Pms5003t, plantower::Model::Pmsa003}) {
    for (const auto &c : cases) {
      plantower::Parser parser{model};
      plantower::Frame result{};
      std::vector<std::uint8_t> stream;
      if (c.frame_before)
        stream.insert(stream.end(), bytes.begin(), bytes.end());
      stream.insert(stream.end(), c.between.begin(), c.between.end());
      stream.insert(stream.end(), bytes.begin(), bytes.end());
      int frames = 0;
      for (std::uint8_t byte : stream)
        frames += push(parser, byte, result) ? 1 : 0;
      assert(frames == c.frames);
      assert(parser.length_failures() == 0);
      assert(parser.checksum_failures() == c.checksum_failures);
      assert(parser.command_answers() == c.command_answers);
      assert(result.atmospheric_pm25 == 5);
    }
  }
}
} // namespace

int main() {
  models();
  resynchronize();
  bad_length_on_fresh_header();
  two_bad_headers_after_cut_frame();
  command_answer_counting();
  return 0;
}
