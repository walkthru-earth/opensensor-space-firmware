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
// of the stac-opensensor profile at commit dbcc4a41 (PROFILE.md "Canonical
// Thing Collection" and "Portolan", scripts/canonical.mjs buildCollection,
// latestFile and compareFiles). The host gate stac-collection-test proves the
// output equal to that script under its `differences` rules.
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
inline constexpr std::string_view kStorageExtension =
    "https://stac-extensions.github.io/storage/v2.0.0/schema.json";
inline constexpr std::string_view kPortolanExtension =
    "https://schemas.portolan-sdi.org/portolan/v0.3.0/schema.json";
// Longest owner prefix, the bucket and key prefix before /thing=<id>/. At
// least upload::kMaxGlobLocation (362), the longest location an upload
// target of the contract makes. tools/test_upload.py checks it.
inline constexpr std::size_t kMaxPrefixBytes = 384;
// Longest template title. The description a Collection falls back to quotes
// it (canonical.mjs descriptionOf).
inline constexpr std::size_t kMaxTemplateTitleBytes = 256;

// Why no Collection is written. Error only, no success value.
enum class [[nodiscard]] CollectionError : std::uint8_t {
  NoFile,          // no uploaded file, so no extent and no latest footer
  BadFile,         // an empty name, a box not finite or off the globe, or
                   // an end before its start
  TimeRange,       // a start or end outside 1970 to 2099, see rfc3339()
  BadThing,        // the Thing id is not a lowercase 8-4-4-4-12 UUID
  BadTemplate,     // the template is not JSON, lacks a member it must have,
                   // names one key twice in one object, has a title that is
                   // empty, escaped, over kMaxTemplateTitleBytes or holds a
                   // control byte, or a sample interval with an exponent or
                   // a trailing zero, which JavaScript would print otherwise
  BadTemplateLink, // the footer template href has no scheme or sha256 is bad
  BadOwner,        // a title or description holds a control byte, U+0000
                   // to U+001F or U+007F (profile.json)
  BadProvider,     // a provider with no name or a role STAC does not define,
                   // two host providers, or a host with neither an http or
                   // https url nor an email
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
  NoSourceUrl,     // a mirror, no producer has the host name, without an
                   // https source_url with a host for its via link
  BadStorage,      // the storage scheme does not describe the glob bucket or
                   // container as the profile Portolan rules ask, or a gs
                   // glob has one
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

// Collection extent, the earliest start, the latest end and the union of the
// boxes. The latest end is the Collection `updated` (portolan.mjs latestEnd).
struct Extent {
  std::int64_t start_us = 0;
  std::int64_t end_us = 0;
  std::array<double, 4> bbox{};
};
// The extent of uploaded files. The Collection extent never shrinks, so the
// caller passes every uploaded file, or one summary that already holds the
// union, and never drops one.
[[nodiscard]] std::expected<Extent, CollectionError>
extent_of(std::span<const FileSummary> files);

// An owner provider. Empty description, url and email are left out, and so
// are empty roles, as canonical.mjs leaves out a member it was not given.
// The members are written in this order.
struct Provider {
  std::string_view name;
  std::string_view description;
  std::span<const std::string_view>
      roles; // licensor, producer, processor, host
  std::string_view url;
  std::string_view email;
};
// The `storage:schemes` `upload` entry, as canonical.mjs targetOf names it.
// The upload component gives the values (storage_scheme_type,
// storage_platform and the target fields). An empty type means none, as for
// a gs glob, and then the Storage extension is left out. Empty bucket,
// region, account and container are left out. The members are written in
// this order.
struct StorageScheme {
  std::string_view type; // aws-s3, custom-s3 or ms-azure
  std::string_view platform;
  std::string_view bucket;
  std::string_view region;
  std::string_view account;
  std::string_view container;
  std::string_view title;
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
// rest are plain inputs until owner decisions add keys. canonical.mjs reads
// the upload `target` and builds the glob and the storage scheme from it
// (targetOf). Here the upload component does that, so the builder takes its
// results, `prefix`, `glob_scheme` and `storage`, and never the target.
struct Owner {
  // A blank title or description, empty or only the spaces JavaScript trim()
  // drops, falls back to the template title and to a sentence with the
  // mobility, the template title and the sample interval (canonical.mjs
  // titleOf and descriptionOf). A title that is not blank is written as it
  // is, spaces included.
  std::string_view title;
  std::string_view description;
  // Written with the one host last, the others in this order (providersOf).
  std::span<const Provider> providers;
  std::string_view contacts; // JSON array, empty for none
  // The partition:glob location, the bucket or container and key prefix
  // between "<scheme>://" and "/thing=<id>/", from upload::glob_location.
  std::string_view prefix;
  // The partition:glob scheme of the upload target, s3, gs (GCS) or az
  // (Azure Blob), the listable forms Portolan reads. Empty means s3. The
  // upload component writes it and the prefix (glob_location).
  std::string_view glob_scheme;
  StorageScheme storage;
  // The via link of a mirror, a Collection whose host is no producer
  // (canonical.mjs isMirror). Ignored when the Collection is no mirror.
  std::string_view source_url;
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

// Largest Collection of an image with `columns` columns. A sensor set takes
// 700 to 1,100 bytes per column with the escaped template of an image
// (measured 2026-12-22, docs/shared/board-porting.md). `pixi run
// document-room-test` fails when a board comes within 10 percent of it.
[[nodiscard]] constexpr std::size_t collection_limit(std::size_t columns) {
  return 16 * 1024 + 960 * columns;
}

// Streams the Collection through `sink`, at most `limit` bytes. Returns the
// document length.
[[nodiscard]] std::expected<std::size_t, CollectionError>
write_collection(const CollectionInputs &inputs, std::span<char> staging,
                 json::Sink sink, std::size_t limit);

} // namespace opensensor::stac
