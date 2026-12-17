// Host test for the serial export data line (#258 L1). With no argument it
// checks the format. With `--lines` it turns stdin into the DATA lines the
// worker sends, and tools/test_logger_export.py parses them with the same
// reader the host export tools use.
#include "os_logger_export.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <vector>

namespace {
namespace serial = oslogger::serial_export;

constexpr std::string_view line_of(std::uint32_t offset,
                                   std::span<const std::uint8_t> block,
                                   std::span<char> out) {
  return {out.data(), serial::data_line(offset, block, out)};
}

void formats_offset_and_hex() {
  constexpr std::array<std::uint8_t, 3> bytes = {0x00, 0xab, 0xff};
  std::array<char, serial::kLineBytes> out{};
  assert(line_of(0, bytes, out) == "PARQUET DATA offset=0 hex=00abff\n");
  assert(line_of(4294967295U, bytes, out) ==
         "PARQUET DATA offset=4294967295 hex=00abff\n");
  assert(line_of(256, bytes, out) == "PARQUET DATA offset=256 hex=00abff\n");
}

void full_block_at_largest_offset_fits() {
  std::array<std::uint8_t, serial::kBlockBytes> block{};
  block.fill(0x5a);
  std::array<char, serial::kLineBytes> out{};
  const auto length = serial::data_line(4294967295U, block, out);
  assert(length == serial::kLineBytes);
  assert(out[length - 1] == '\n');
  // Never a NUL inside the line, it goes to the console by length.
  assert(std::memchr(out.data(), '\0', length) == nullptr);
}

void refuses_rather_than_cuts() {
  std::array<std::uint8_t, serial::kBlockBytes + 1> big{};
  std::array<char, serial::kLineBytes + 8> roomy{};
  assert(serial::data_line(0, big, roomy) == 0);
  assert(serial::data_line(0, std::span<const std::uint8_t>{}, roomy) == 0);
  std::array<std::uint8_t, 4> small{};
  std::array<char, 8> tight{};
  assert(serial::data_line(0, small, tight) == 0);
  // One byte short of the exact length.
  constexpr std::size_t exact = 20 + 1 + 5 + 8 + 1;
  std::array<char, exact> fits{};
  std::array<char, exact - 1> short_by_one{};
  assert(serial::data_line(0, small, fits) == exact);
  assert(serial::data_line(0, small, short_by_one) == 0);
}

static_assert([] {
  constexpr std::array<std::uint8_t, 1> one = {0x7f};
  std::array<char, 40> out{};
  const auto n = serial::data_line(12, one, out);
  return std::string_view{out.data(), n} == "PARQUET DATA offset=12 hex=7f\n";
}());

int emit_lines() {
  std::vector<std::uint8_t> data;
  for (int c; (c = std::getchar()) != EOF;)
    data.push_back(static_cast<std::uint8_t>(c));
  std::array<char, serial::kLineBytes> out{};
  for (std::size_t at = 0; at < data.size(); at += serial::kBlockBytes) {
    const std::size_t count = std::min(serial::kBlockBytes, data.size() - at);
    const auto length = serial::data_line(
        static_cast<std::uint32_t>(at),
        std::span<const std::uint8_t>(data).subspan(at, count), out);
    if (!length || std::fwrite(out.data(), 1, length, stdout) != length)
      return 1;
  }
  return 0;
}
} // namespace

int main(int argc, char **argv) {
  if (argc > 1 && std::strcmp(argv[1], "--lines") == 0)
    return emit_lines();
  formats_offset_and_hex();
  full_block_at_largest_offset_fits();
  refuses_rather_than_cuts();
  std::puts("export ok");
}
