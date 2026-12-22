// The largest Parquet footer an image can write fits footer_capacity(), the
// scratch the CrowPanel history restore reads it into. Built once per column
// limit by tools/test_document_room.py.
#include "../firmware/common/src/lz4_codec.h"
#include "../firmware/common/src/parquet_reader.h"
#include "../firmware/common/src/parquet_writer.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace {
// The longest column name the reader takes, its array keeps the NUL.
constexpr std::size_t kName = telemetry::kMaxNameLength - 1;
constexpr std::size_t kRows = 90;

bool to_vector(void *context, const std::uint8_t *bytes, std::size_t length) {
  auto &out = *static_cast<std::vector<std::uint8_t> *>(context);
  out.insert(out.end(), bytes, bytes + length);
  return true;
}

bool from_vector(void *context, std::uint64_t offset, std::uint8_t *out,
                 std::size_t length) {
  const auto &in = *static_cast<const std::vector<std::uint8_t> *>(context);
  if (offset > in.size() || length > in.size() - offset)
    return false;
  std::memcpy(out, in.data() + offset, length);
  return true;
}

// The footer length of one full file, 0 on an error.
std::uint32_t largest(bool compressed, telemetry::IntegerEncoding integers) {
  static std::array<std::int64_t, kRows> values{};
  static std::array<std::uint8_t, kRows> valid{};
  // The widest bounds, and a null so every count is there.
  for (std::size_t i = 0; i < kRows; ++i) {
    values[i] = i % 2 ? std::numeric_limits<std::int64_t>::max()
                      : std::numeric_limits<std::int64_t>::min();
    valid[i] = i != 7;
  }
  std::vector<std::string> names(telemetry::kMaxColumns);
  std::vector<telemetry::Column> columns(telemetry::kMaxColumns);
  for (std::size_t i = 0; i < columns.size(); ++i) {
    names[i] = "c" + std::to_string(i) + "_";
    names[i].resize(kName, 'n');
    columns[i] = {names[i].c_str(),
                  telemetry::PhysicalType::Int64,
                  values.data(),
                  sizeof(values[0]),
                  valid.data(),
                  sizeof(valid[0]),
                  telemetry::LogicalType::TimestampMicrosUtc};
    columns[i].field_id = static_cast<std::int32_t>(i + 1);
  }
  const std::string footer(telemetry::kMaxMetadataValue, 'f');
  const std::string geo(2048, 'g');
  const std::array<telemetry::KeyValue, 2> metadata = {
      {{"opensensor", footer.c_str()}, {"geo", geo.c_str()}}};
  const auto workspace = std::make_unique<telemetry::Workspace>();
  const auto lz4 = std::make_unique<telemetry::Lz4Workspace>();
  auto compression = lz4->configuration();
  std::vector<std::uint8_t> file;
  telemetry::Writer writer;
  auto result =
      writer.begin(to_vector, &file, *workspace, columns.data(), columns.size(),
                   compressed ? &compression : nullptr, integers);
  for (std::size_t g = 0; g < telemetry::kMaxRowGroups && result.ok; ++g)
    result = writer.row_group(kRows);
  if (result.ok)
    result = writer.finish(metadata.data(), metadata.size(), "footer room");
  if (!result.ok) {
    std::fprintf(stderr, "write: %s\n", result.error);
    return 0;
  }
  const auto summary = std::make_unique<telemetry::FileSummary>();
  std::vector<std::uint8_t> scratch(
      telemetry::footer_capacity(telemetry::kMaxColumns));
  const auto read =
      telemetry::read_parquet_footer(from_vector, &file, file.size(),
                                     scratch.data(), scratch.size(), *summary);
  if (!read.ok || summary->column_count != telemetry::kMaxColumns ||
      summary->row_group_count != telemetry::kMaxRowGroups) {
    std::uint32_t size = 0;
    for (int i = 0; i < 4; ++i)
      size |= static_cast<std::uint32_t>(file[file.size() - 8 + i]) << (8 * i);
    std::fprintf(stderr, "read: %s, the footer is %u of %zu bytes\n",
                 read.error ? read.error : "shape", size, scratch.size());
    return 0;
  }
  return summary->footer_size;
}
} // namespace

int main() {
  // An e-paper board, 40 columns, uses no more than the 64 KiB it had.
  static_assert(telemetry::footer_capacity(40) <= 64 * 1024);
  std::uint32_t most = 0;
  for (const bool compressed : {false, true})
    for (const auto integers :
         {telemetry::IntegerEncoding::Plain,
          telemetry::IntegerEncoding::DeltaBinaryPacked}) {
      const auto size = largest(compressed, integers);
      if (size == 0)
        return 1;
      most = size > most ? size : most;
    }
  std::printf("%zu columns, the largest Parquet footer takes %u of %zu bytes\n",
              telemetry::kMaxColumns, most,
              telemetry::footer_capacity(telemetry::kMaxColumns));
}
