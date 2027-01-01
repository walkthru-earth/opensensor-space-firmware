#include "os_upload_ledger.h"

#include "os_upload_policy.h"
#include "os_upload_text.h"

#include <json_writer.h>
#include <os_crc32.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace opensensor::upload {
namespace {

std::uint32_t crc_of(std::string_view s) {
  return crc::crc32(
      {reinterpret_cast<const std::uint8_t *>(s.data()), s.size()});
}

bool etag_char(char c) { return text::is_alnum(c) || c == '-'; }

// A Parquet name, or the sidecar of a finalized dated Parquet (#144). The
// Collection is rewritten and never recorded.
bool recordable(std::string_view name) {
  if (safe_archive_name(name))
    return true;
  const auto kind = admit_object(name, {});
  return kind && *kind == ObjectKind::Sidecar;
}

// Splits the next space separated field off `rest`.
std::string_view next_field(std::string_view &rest) {
  const std::size_t at = rest.find(' ');
  const std::string_view field = rest.substr(0, at);
  rest =
      at == std::string_view::npos ? std::string_view{} : rest.substr(at + 1);
  return field;
}

bool is_sidecar(std::string_view name) {
  const auto kind = admit_object(name, {});
  return kind && *kind == ObjectKind::Sidecar;
}

// The rules ExtentScan reads an Item with, so a line never holds a box the
// scan would refuse. West may exceed east across the antimeridian.
bool extent_ok(const ItemExtent &e) {
  // cppcheck-suppress useStlAlgorithm
  for (const double v : e.bbox)
    if (!std::isfinite(v))
      return false;
  const auto [west, south, east, north] = e.bbox;
  return e.start_us >= 0 && e.end_us >= e.start_us && west >= -180 &&
         west <= 180 && east >= -180 && east <= 180 && south >= -90 &&
         north <= 90 && south <= north;
}

void put_int(text::Writer &w, std::int64_t value) {
  if (value < 0) {
    w.put('-');
    w.put_uint(static_cast<std::uint64_t>(-(value + 1)) + 1);
    return;
  }
  w.put_uint(static_cast<std::uint64_t>(value));
}

[[nodiscard]] bool put_real(text::Writer &w, double value) {
  std::array<char, json::kRealBytes> text{};
  const auto n = json::format_real(text, value);
  if (!n)
    return false;
  w.put({text.data(), *n});
  return true;
}

bool parse_int(std::string_view text, std::int64_t &out) {
  bool negative = false;
  if (text.starts_with('-')) {
    negative = true;
    text.remove_prefix(1);
  }
  const std::int64_t value = text::parse_digits(text);
  if (value < 0)
    return false;
  out = negative ? -value : value;
  return true;
}

bool parse_real(std::string_view text, double &out) {
  if (text.empty() || text.size() > json::kRealBytes)
    return false;
  std::array<char, json::kRealBytes + 1> buffer{};
  std::copy(text.begin(), text.end(), buffer.begin());
  char *end = nullptr;
  out = std::strtod(buffer.data(), &end);
  return end == buffer.data() + text.size() && std::isfinite(out);
}

} // namespace

std::string_view sanitize_etag(std::string_view raw) {
  if (raw.starts_with("W/"))
    raw.remove_prefix(2);
  if (raw.size() >= 2 && raw.front() == '"' && raw.back() == '"')
    raw = raw.substr(1, raw.size() - 2);
  if (raw.empty() || raw.size() > kMaxEtag ||
      !std::ranges::all_of(raw, etag_char))
    return "-";
  return raw;
}

std::string_view reply_etag(std::string_view raw) {
  const std::string_view etag = sanitize_etag(raw);
  const bool ours = etag == kEtagExists || etag == kEtagTaken ||
                    etag == kEtagUnsent || etag == kEtagRefused;
  return ours ? std::string_view("-") : etag;
}

std::expected<std::size_t, LedgerError>
format_ledger_line(const LedgerEntry &entry, std::span<char> out) {
  if (!recordable(entry.name))
    return std::unexpected(LedgerError::BadName);
  if (entry.etag != "-" && sanitize_etag(entry.etag) != entry.etag)
    return std::unexpected(LedgerError::BadEtag);
  if (entry.extent && (!is_sidecar(entry.name) || !extent_ok(*entry.extent)))
    return std::unexpected(LedgerError::BadExtent);
  text::Writer w(out);
  w.put(entry.name);
  w.put(' ');
  w.put_uint(entry.bytes);
  w.put(' ');
  w.put_hex32(entry.crc32);
  w.put(' ');
  w.put(entry.etag);
  if (entry.extent) {
    w.put(' ');
    put_int(w, entry.extent->start_us);
    w.put(' ');
    put_int(w, entry.extent->end_us);
    for (const double value : entry.extent->bbox) {
      w.put(' ');
      if (!put_real(w, value))
        return std::unexpected(LedgerError::BadExtent);
    }
  }
  if (!w.ok())
    return std::unexpected(LedgerError::Overflow);
  const std::uint32_t line_crc = crc_of(w.view());
  w.put(' ');
  w.put_hex32(line_crc);
  w.put('\n');
  if (!w.ok())
    return std::unexpected(LedgerError::Overflow);
  return w.size();
}

std::expected<LedgerEntry, LedgerError>
parse_ledger_line(std::string_view line) {
  if (line.size() < 10 || line.size() + 1 > kLedgerLineMax)
    return std::unexpected(LedgerError::BadLine);
  const std::size_t last = line.rfind(' ');
  if (last == std::string_view::npos || line.size() - last != 9)
    return std::unexpected(LedgerError::BadLine);
  std::uint32_t line_crc = 0;
  if (!text::parse_hex32(line.substr(last + 1), line_crc))
    return std::unexpected(LedgerError::BadLine);
  const std::string_view body = line.substr(0, last);
  if (crc_of(body) != line_crc)
    return std::unexpected(LedgerError::BadChecksum);
  std::string_view rest = body;
  LedgerEntry entry;
  entry.name = next_field(rest);
  const std::string_view bytes = next_field(rest);
  const std::string_view crc = next_field(rest);
  entry.etag = next_field(rest);
  if (!recordable(entry.name))
    return std::unexpected(LedgerError::BadLine);
  if (!rest.empty()) {
    ItemExtent extent{};
    bool ok = parse_int(next_field(rest), extent.start_us) &&
              parse_int(next_field(rest), extent.end_us);
    for (double &value : extent.bbox)
      ok = ok && parse_real(next_field(rest), value);
    if (!ok || !rest.empty() || !is_sidecar(entry.name) || !extent_ok(extent))
      return std::unexpected(LedgerError::BadExtent);
    entry.extent = extent;
  }
  const std::int64_t size = text::parse_digits(bytes);
  if (size < 0 || !text::parse_hex32(crc, entry.crc32))
    return std::unexpected(LedgerError::BadLine);
  entry.bytes = static_cast<std::uint64_t>(size);
  if (entry.etag != "-" && sanitize_etag(entry.etag) != entry.etag)
    return std::unexpected(LedgerError::BadEtag);
  return entry;
}

std::expected<std::size_t, LedgerError>
ledger_folder_path(std::uint32_t ledger, std::string_view folder,
                   std::span<char> out) {
  text::Writer w(out);
  w.put(kLedgerRoot);
  for (int shift = 28; shift >= 0; shift -= 4)
    w.put(text::kLowerHex[(ledger >> shift) & 0x0fU]);
  w.put('/');
  w.put(folder);
  w.put(".log");
  if (!w.terminate())
    return std::unexpected(LedgerError::Overflow);
  return w.size();
}

std::expected<std::size_t, LedgerError> ledger_day_path(std::uint32_t ledger,
                                                        std::string_view name,
                                                        std::span<char> out) {
  const auto kind = admit_object(name, {});
  if (!kind || *kind == ObjectKind::Collection)
    return std::unexpected(LedgerError::BadName);
  // "thing=<id>/year=YYYY/month=MM/day=DD" is everything before the last '/',
  // so a sidecar shares its Parquet's day file.
  return ledger_folder_path(ledger, name.substr(0, name.rfind('/')), out);
}

void LedgerScan::feed(std::span<const char> chunk) {
  for (const char c : chunk) {
    if (c == '\n') {
      line_done();
      continue;
    }
    if (size_ < line_.size())
      line_[size_++] = c;
    else
      overlong_ = true;
  }
}

void LedgerScan::finish() {
  // A final line with no newline was torn by a power cut. Ignore it.
  torn_ = size_ > 0 || overlong_;
  if (torn_)
    ++bad_;
  size_ = 0;
  overlong_ = false;
}

void LedgerScan::line_done() {
  const std::string_view line(line_.data(), size_);
  const bool overlong = overlong_;
  size_ = 0;
  overlong_ = false;
  if (line.empty() && !overlong)
    return;
  const auto entry = overlong ? std::expected<LedgerEntry, LedgerError>(
                                    std::unexpected(LedgerError::BadLine))
                              : parse_ledger_line(line);
  if (!entry) {
    ++bad_;
    return;
  }
  ++good_;
  if (entry->name == wanted_)
    found_ = true;
}

} // namespace opensensor::upload
