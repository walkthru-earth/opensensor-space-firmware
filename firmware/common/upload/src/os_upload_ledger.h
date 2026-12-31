#pragma once

// The append only upload ledger (#81). One text line per uploaded archive
// file, a Parquet or its STAC sidecar "<stem>.json" (#144), kept on SD under
// upload/ledger/, outside output/, so sync never lists it. The rewritten
// Thing Collection is never recorded. The archive itself is never deleted,
// renamed or relabelled because of an upload. A re-run reads the ledger and
// uploads nothing new.
//
// Line format, one space between fields
//   <name> <bytes> <crc32 8 hex> <etag or -> [<extent>] <line crc32 8 hex>\n
// A sidecar line carries the extent of its File Item (#145) when the Item
// could be read, "<start_us> <end_us> <west> <south> <east> <north>", times
// as decimal int64 microseconds and the box as JSON numbers in the shortest
// form that round trips. A Parquet line never has one. The line crc covers
// everything before its own leading space, so a torn or bit flipped line is
// skipped instead of trusted.

#include "os_upload_extent.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>

namespace opensensor::upload {

inline constexpr std::size_t kMaxEtag = 64;
// Two int64 times and four shortest round trip doubles (json::kRealBytes).
inline constexpr std::size_t kLedgerExtentMax = 2 * (1 + 20) + 4 * (1 + 24);
inline constexpr std::size_t kLedgerLineMax =
    384 + 1 + 20 + 1 + 8 + 1 + kMaxEtag + kLedgerExtentMax + 1 + 8 + 1;
inline constexpr std::string_view kLedgerRoot = "upload/ledger/";
// The etag field of an object the store already had (0007). Our own earlier
// PUT, whose answer or ledger line was lost, or a name that was there before,
// whose bytes nobody compared.
inline constexpr std::string_view kEtagExists = "exists";
inline constexpr std::string_view kEtagTaken = "taken";
// The etag field of a File Item that was read for its extent and not sent,
// because the store had its Parquet or the Item itself already. Without an
// extent, the Item of a Parquet the store refused.
inline constexpr std::string_view kEtagUnsent = "unsent";
// The etag field of a file the store never accepts for its content (#340). An
// image before it reads the word as the etag of an uploaded file, so it does
// not send the file again either.
inline constexpr std::string_view kEtagRefused = "refused";

struct LedgerEntry {
  std::string_view name;
  std::uint64_t bytes = 0;
  std::uint32_t crc32 = 0;
  // "-" when the server sent none or one we do not accept, kEtagExists or
  // kEtagTaken after a 412, kEtagUnsent for an Item that was only read,
  // kEtagRefused for a file the store never accepts.
  std::string_view etag;
  // Sidecar lines only, the File Item extent when it could be read.
  std::optional<ItemExtent> extent{};

  [[nodiscard]] bool taken() const { return etag == kEtagTaken; }
  [[nodiscard]] bool unsent() const { return etag == kEtagUnsent; }
  [[nodiscard]] bool refused() const { return etag == kEtagRefused; }
};

enum class LedgerError : std::uint8_t {
  BadName,
  BadEtag,
  Overflow,
  BadLine,
  BadChecksum,
  // An extent on a line that is not a sidecar, or one that is not a valid
  // extent.
  BadExtent,
};

// Quotes stripped, [0-9A-Za-z-] only, at most 64 bytes. Anything else is "-".
[[nodiscard]] std::string_view sanitize_etag(std::string_view raw);
// The etag of a 2xx reply. A store that answers one of our own words gets
// "-", so a ledger line never lies about how the object got there.
[[nodiscard]] std::string_view reply_etag(std::string_view raw);

[[nodiscard]] std::expected<std::size_t, LedgerError>
format_ledger_line(const LedgerEntry &entry, std::span<char> out);

// `line` excludes the newline. Views in the result point into `line`.
[[nodiscard]] std::expected<LedgerEntry, LedgerError>
parse_ledger_line(std::string_view line);

// "upload/ledger/<ledger>/thing=<id>/year=YYYY/month=MM/day=DD.log" for a
// dated archive name or its sidecar, so a ledger file stays small and is
// found by name. <ledger> is the destination's ledger_id (os_upload_target.h)
// as 8 lowercase hex digits, so each bucket and prefix keeps its own ledger.
[[nodiscard]] std::expected<std::size_t, LedgerError>
ledger_day_path(std::uint32_t ledger, std::string_view name,
                std::span<char> out);
// "upload/ledger/<ledger>/<folder>.log" for a day folder
// "thing=<id>/year=YYYY/month=MM/day=DD".
[[nodiscard]] std::expected<std::size_t, LedgerError>
ledger_folder_path(std::uint32_t ledger, std::string_view folder,
                   std::span<char> out);

// Streams a ledger file in chunks of any size and answers whether one name
// is recorded. Bad lines are counted and skipped. A final line without its
// newline is torn and ignored.
class LedgerScan {
public:
  explicit LedgerScan(std::string_view wanted) : wanted_(wanted) {}

  void feed(std::span<const char> chunk);
  // Call at end of file.
  void finish();

  [[nodiscard]] bool found() const { return found_; }
  [[nodiscard]] std::uint32_t bad_lines() const { return bad_; }
  [[nodiscard]] std::uint32_t good_lines() const { return good_; }
  // The file ended without a newline. The appender writes one first, so
  // the next entry never joins the torn bytes.
  [[nodiscard]] bool torn_tail() const { return torn_; }

private:
  void line_done();

  std::string_view wanted_;
  std::array<char, kLedgerLineMax> line_{};
  std::size_t size_ = 0;
  bool overlong_ = false;
  bool found_ = false;
  bool torn_ = false;
  std::uint32_t bad_ = 0;
  std::uint32_t good_ = 0;
};

} // namespace opensensor::upload
