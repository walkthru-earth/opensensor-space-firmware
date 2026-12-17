#pragma once

#include "json_writer.h"
#include "os_stac_item.h"

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

// The STAC Thing Collection of one Thing (#145). It follows the canonical form
// of the stac-opensensor profile at commit 204365f9 (PROFILE.md "Canonical
// Thing Collection" and scripts/canonical.mjs buildCollection, latestFile and
// compareFiles). The host gate stac-collection-test proves the output equal to
// that script under its `differences` rules.
//
// Board neutral and pure. The caller passes the board template JSON, the
// footer values of the latest uploaded file, a summary of every uploaded file
// and the owner config. Nothing here touches storage, NVS or a radio, and
// nothing calls it yet. Wiring into the storage worker waits on #144.
namespace opensensor::stac {

// canonical.mjs EXT entries the Collection adds to those of the Item.
inline constexpr std::string_view kCfExtension =
    "https://stac-extensions.github.io/cf/v1.0.0/schema.json";
inline constexpr std::string_view kClassificationExtension =
    "https://stac-extensions.github.io/classification/v2.0.0/schema.json";
inline constexpr std::string_view kPartitionExtension =
    "https://schemas.portolan-sdi.org/incubating/partition/v1.0.0/schema.json";
inline constexpr std::string_view kContactsExtension =
    "https://stac-extensions.github.io/contacts/v0.1.1/schema.json";
// Longest owner prefix, the bucket and key prefix before /thing=<id>/. At
// least upload::kMaxGlobLocation (362), the longest location an upload
// target of the contract makes. tools/test_upload.py checks it.
inline constexpr std::size_t kMaxPrefixBytes = 384;

// Why no Collection is written. Error only, no success value.
enum class [[nodiscard]] CollectionError : std::uint8_t {
  NoFile,          // no uploaded file, so no extent and no latest footer
  BadFile,         // an empty name, or a box not finite or off the globe
  TimeRange,       // a start outside 1970 to 2099, see rfc3339()
  BadThing,        // the Thing id is not a lowercase 8-4-4-4-12 UUID
  BadTemplate,     // the template is not JSON, lacks a member it must have
                   // or names one key twice in one object
  BadTemplateLink, // the footer template href has no scheme or sha256 is bad
  BadOwner,        // no description
  BadProvider,     // a provider with no name or a role STAC does not define
  NoProducer,      // no provider has the producer role
  NoHost,          // no provider has the host role
  BadContacts,     // contacts is given but is not a JSON array, or an
                   // object in it names one key twice
  BadPrefix,       // empty, too long, not printable ASCII, a slash at an end,
                   // or a glob scheme other than s3, gs and az
  BadPrimary,      // the primary column is not a column
  BadHint,         // a hint names no column, a key that is not a display
                   // hint, a repeated pair, or a value that is not JSON or
                   // names one key twice in one object
  BadScale,        // an empty or repeated id, a value not a JSON object, or
                   // one that names a key twice in one object
  UnknownScale,    // a column names a scale no one defines
  JsonOverflow,    // the document passed the byte limit
  JsonNotFinite,   // a number is NaN or infinite
  JsonStructure,   // a builder bug, unbalanced JSON
  JsonSink,        // the sink refused bytes, a write failed
};
[[nodiscard]] const char *collection_error_name(CollectionError error);

// One uploaded file as the Collection needs it. The name is the Item id, the
// file name without ".parquet". Times are int64 microseconds since the epoch
// and always compare as integers, never as text.
struct FileSummary {
  std::string_view name;
  std::int64_t window_us = 0;   // start of the rotation window
  std::int64_t start_us = 0;    // Item start_datetime
  std::int64_t end_us = 0;      // Item end_datetime
  std::array<double, 4> bbox{}; // Item bbox, west, south, east, north
};

// canonical.mjs compareFiles. The later window start is newer, then the later
// end, then the greater name in byte order.
[[nodiscard]] constexpr std::strong_ordering
compare_files(const FileSummary &a, const FileSummary &b) {
  if (const auto order = a.window_us <=> b.window_us; order != 0)
    return order;
  if (const auto order = a.end_us <=> b.end_us; order != 0)
    return order;
  // char_traits<char> compares as unsigned char, so this is byte order.
  return a.name <=> b.name;
}

// canonical.mjs latestFile. The index of the file whose footer sets the
// template link. An equal later file never replaces an earlier one.
[[nodiscard]] std::expected<std::size_t, CollectionError>
latest_file(std::span<const FileSummary> files);

// Collection extent, the earliest start and the union of the boxes.
struct Extent {
  std::int64_t start_us = 0;
  std::array<double, 4> bbox{};
};
// The extent of uploaded files. The Collection extent never shrinks, so the
// caller passes every uploaded file, or one summary that already holds the
// union, and never drops one.
[[nodiscard]] std::expected<Extent, CollectionError>
extent_of(std::span<const FileSummary> files);

// An owner provider. Empty description and url are left out, and so are
// empty roles, as canonical.mjs leaves out a roles member it was not given.
struct Provider {
  std::string_view name;
  std::string_view description;
  std::span<const std::string_view>
      roles; // licensor, producer, processor, host
  std::string_view url;
};
// One owner display hint for one template column. The value is JSON text.
// The keys are those the profile lets a Collection change, title,
// description, opensensor:title_i18n, opensensor:description_i18n,
// opensensor:decimals, opensensor:group and opensensor:scale.
struct ColumnHint {
  std::string_view column;
  std::string_view key;
  std::string_view json;
};
// One owner scale. The value is a JSON object.
struct Scale {
  std::string_view id;
  std::string_view json;
};

// The owner config, canonical.mjs `owner`. Only title, description and the
// producer name and url have config keys today (ble-sync-protocol.md), the
// rest are plain inputs until owner decisions add keys.
struct Owner {
  // Left out when empty. canonical.mjs would write "", but owner config
  // stores an unset title as empty, and an empty title would hide the
  // template title a reader falls back to (firmware rule).
  std::string_view title;
  std::string_view description; // required
  std::span<const Provider> providers;
  std::string_view contacts; // JSON array, empty for none
  std::string_view prefix;   // the partition:glob bucket and key prefix
  // The partition:glob scheme of the upload target, s3, gs (GCS) or az
  // (Azure Blob), the listable forms Portolan reads. Empty means s3. The
  // upload component writes it and the prefix (glob_location).
  std::string_view glob_scheme;
  // Empty means the template's, if any. canonical.mjs would publish no
  // primary for "", but owner config stores an unset value as empty, so ""
  // never means "hide the template primary" (firmware rule).
  std::string_view primary;
  std::span<const ColumnHint> columns;
  std::span<const Scale> scales;
};

struct CollectionInputs {
  std::string_view thing; // footer thing.id
  Mobility mobility = Mobility::Fixed;
  // The board template JSON whose sha256 the footer of the latest file names.
  std::string_view template_json;
  // Footer template.href and template.sha256 (64 lowercase hex digits) of the
  // file latest_file() picks.
  std::string_view template_href;
  std::string_view template_sha256;
  std::span<const FileSummary> files;
  Owner owner;
};

// Checks every input. write_collection() calls it first, so a failure here
// never reaches the sink.
[[nodiscard]] std::expected<void, CollectionError>
check_collection(const CollectionInputs &inputs);

// Streams the Collection through `sink`, at most `limit` bytes. Returns the
// document length.
[[nodiscard]] std::expected<std::size_t, CollectionError>
write_collection(const CollectionInputs &inputs, std::span<char> staging,
                 json::Sink sink, std::size_t limit);

} // namespace opensensor::stac
