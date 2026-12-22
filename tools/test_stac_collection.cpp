// Host checks for the Thing Collection builder in firmware/common/stac (#145).
// Run by tools/test_stac_collection.py.
//
//   test_stac_collection collection <input> <limit> <chunk> <fail_after>
//       builds one Collection from the input lines and prints it, or prints
//       "error <name> sent <bytes>" with the bytes the sink took first
//   test_stac_collection latest <input>
//       prints latest_file() for each line of files
//   test_stac_collection unit
//       compile time and error path checks that need no input
//
// Text in the input files is hex, written x<hex>, so it may hold any byte.
#include "os_stac_collection.h"

#include <array>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace stac = opensensor::stac;
namespace json = opensensor::json;
using stac::CollectionError;
using stac::FileSummary;

int failures = 0;

void check(bool ok, const char *what) {
  if (!ok) {
    std::fprintf(stderr, "FAIL %s\n", what);
    ++failures;
  }
}

// ---- compile time, canonical.mjs compareFiles ----

constexpr FileSummary at(std::string_view name, std::int64_t window,
                         std::int64_t end, std::int64_t start) {
  return {.name = name,
          .window_us = window,
          .start_us = start,
          .end_us = end,
          .bbox = {}};
}
// compareFiles never reads the start, so it falls as the window rises and an
// order by start gives the other answer.
constexpr FileSummary at(std::string_view name, std::int64_t window,
                         std::int64_t end) {
  return at(name, window, end, -window);
}
// A mutant build checks the same order at run time (unit()), so the gate
// sees a wrong tie break instead of a build that stops.
#ifndef STAC_COLLECTION_MUTANT
static_assert(stac::compare_files(at("a", 2, 1), at("b", 1, 9)) > 0,
              "the later window wins over a later end");
static_assert(stac::compare_files(at("a", 1, 9), at("b", 1, 8)) > 0,
              "the later end wins over a greater name");
static_assert(stac::compare_files(at("b", 1, 8), at("a", 1, 8)) > 0,
              "the greater name breaks the tie");
static_assert(stac::compare_files(at("a", 1, 8), at("a", 1, 8)) == 0);
static_assert(stac::compare_files(at("x\xc3", 1, 1), at("x~", 1, 1)) > 0,
              "names compare as unsigned bytes");
static_assert(stac::compare_files(at("data_0900_a", 1, 1),
                                  at("data_0900_B", 1, 1)) > 0,
              "lower case sorts after upper case in byte order");
#endif

// ---- input ----

// Owns every decoded string, so the views in CollectionInputs stay valid.
struct Store {
  std::deque<std::string> text;
  std::deque<std::vector<std::string_view>> roles;
  std::vector<stac::Provider> providers;
  std::vector<stac::ColumnHint> hints;
  std::vector<stac::Scale> scales;
  std::vector<FileSummary> files;
  stac::CollectionInputs inputs{};

  std::string_view hex(std::string_view token) {
    if (!token.starts_with('x') || token.size() % 2 == 0) {
      std::fprintf(stderr, "bad hex token %.*s\n",
                   static_cast<int>(std::min<std::size_t>(token.size(), 40)),
                   token.data());
      std::exit(2);
    }
    std::string out;
    for (std::size_t i = 1; i < token.size(); i += 2) {
      unsigned byte = 0;
      std::from_chars(token.data() + i, token.data() + i + 2, byte, 16);
      out.push_back(static_cast<char>(byte));
    }
    return text.emplace_back(std::move(out));
  }
};

std::vector<std::string> split(const std::string &line) {
  std::vector<std::string> out;
  std::istringstream stream(line);
  for (std::string token; stream >> token;)
    out.push_back(token);
  return out;
}

std::int64_t integer(const std::string &token) {
  return std::strtoll(token.c_str(), nullptr, 10);
}

double real(const std::string &token) {
  return std::strtod(token.c_str(), nullptr);
}

FileSummary file_of(Store &store, const std::vector<std::string> &t) {
  return {.name = store.hex(t[1]),
          .window_us = integer(t[2]),
          .start_us = integer(t[3]),
          .end_us = integer(t[4]),
          .bbox = {real(t[5]), real(t[6]), real(t[7]), real(t[8])}};
}

// One line per input. The owner fields follow canonical.mjs `owner`.
void read_input(const char *path, Store &store) {
  std::ifstream in(path);
  auto &inputs = store.inputs;
  auto &owner = inputs.owner;
  for (std::string line; std::getline(in, line);) {
    const auto t = split(line);
    if (t.empty())
      continue;
    const std::string_view kind = t[0];
    if (kind == "thing")
      inputs.thing = store.hex(t[1]);
    else if (kind == "mobility")
      inputs.mobility =
          t[1] == "moving" ? stac::Mobility::Moving : stac::Mobility::Fixed;
    else if (kind == "template")
      inputs.template_json = store.hex(t[1]);
    else if (kind == "href")
      inputs.template_href = store.hex(t[1]);
    else if (kind == "sha256")
      inputs.template_sha256 = store.hex(t[1]);
    else if (kind == "title")
      owner.title = store.hex(t[1]);
    else if (kind == "description")
      owner.description = store.hex(t[1]);
    else if (kind == "contacts")
      owner.contacts = store.hex(t[1]);
    else if (kind == "prefix")
      owner.prefix = store.hex(t[1]);
    else if (kind == "primary")
      owner.primary = store.hex(t[1]);
    else if (kind == "glob_scheme")
      owner.glob_scheme = store.hex(t[1]);
    else if (kind == "source_url")
      owner.source_url = store.hex(t[1]);
    else if (kind == "storage")
      owner.storage = {.type = store.hex(t[1]),
                       .platform = store.hex(t[2]),
                       .bucket = store.hex(t[3]),
                       .region = store.hex(t[4]),
                       .account = store.hex(t[5]),
                       .container = store.hex(t[6]),
                       .title = store.hex(t[7])};
    else if (kind == "provider") {
      auto &roles = store.roles.emplace_back();
      for (std::size_t i = 5; i < t.size(); ++i)
        roles.push_back(store.hex(t[i]));
      store.providers.push_back({.name = store.hex(t[1]),
                                 .description = store.hex(t[2]),
                                 .roles = roles,
                                 .url = store.hex(t[3]),
                                 .email = store.hex(t[4])});
    } else if (kind == "hint")
      store.hints.push_back({.column = store.hex(t[1]),
                             .key = store.hex(t[2]),
                             .json = store.hex(t[3])});
    else if (kind == "scale")
      store.scales.push_back({.id = store.hex(t[1]), .json = store.hex(t[2])});
    else if (kind == "file")
      store.files.push_back(file_of(store, t));
    else {
      std::fprintf(stderr, "unknown input line %s\n", t[0].c_str());
      std::exit(2);
    }
  }
  owner.providers = store.providers;
  owner.columns = store.hints;
  owner.scales = store.scales;
  inputs.files = store.files;
}

// ---- modes ----

struct Capture {
  std::string bytes;
  long calls_left = -1; // the sink refuses once this reaches 0, -1 never
};

bool capture(void *context, std::span<const char> bytes) {
  auto &out = *static_cast<Capture *>(context);
  if (out.calls_left == 0)
    return false;
  if (out.calls_left > 0)
    --out.calls_left;
  out.bytes.append(bytes.data(), bytes.size());
  return true;
}

int collection(const char *path, std::size_t limit, std::size_t chunk,
               long fail_after) {
  Store store;
  read_input(path, store);
  const auto checked = stac::check_collection(store.inputs);
  std::vector<char> staging(chunk);
  Capture out{.bytes = {}, .calls_left = fail_after};
  const auto written = stac::write_collection(
      store.inputs, staging, {.write = capture, .context = &out}, limit);
  if (!written) {
    // write_collection() checks first, so a check failure is its error.
    check(checked ? true : checked.error() == written.error(),
          "check_collection and write_collection agree");
    std::printf("error %s sent %zu\n",
                stac::collection_error_name(written.error()), out.bytes.size());
    return failures == 0 ? 0 : 1;
  }
  check(checked.has_value(),
        "check_collection passes what write_collection writes");
  check(*written == out.bytes.size(), "the length is the bytes the sink took");
  std::fwrite(out.bytes.data(), 1, out.bytes.size(), stdout);
  std::fputc('\n', stdout);
  return failures == 0 ? 0 : 1;
}

// Each line is one list, tokens x<hex name>:<window_us>:<start_us>:<end_us>.
int latest(const char *path) {
  std::ifstream in(path);
  for (std::string line; std::getline(in, line);) {
    Store store;
    std::vector<FileSummary> files;
    for (const auto &token : split(line)) {
      const auto first = token.find(':');
      const auto second = token.find(':', first + 1);
      const auto third = token.find(':', second + 1);
      files.push_back(
          at(store.hex(std::string_view(token).substr(0, first)),
             integer(token.substr(first + 1, second - first - 1)),
             integer(token.substr(third + 1)),
             integer(token.substr(second + 1, third - second - 1))));
    }
    const auto index = stac::latest_file(files);
    if (!index) {
      std::printf("error %s\n", stac::collection_error_name(index.error()));
      continue;
    }
    std::printf("%zu\n", *index);
  }
  return 0;
}

template <typename T>
bool fails(const std::expected<T, CollectionError> &result,
           CollectionError error) {
  return !result && result.error() == error;
}

int unit() {
  check(stac::compare_files(at("b", 1, 8), at("a", 1, 8)) > 0,
        "the greater name breaks the tie");
  check(stac::compare_files(at("x\xc3", 1, 1), at("x~", 1, 1)) > 0,
        "names compare as unsigned bytes");
  check(fails(stac::latest_file({}), CollectionError::NoFile),
        "no file has no latest");
  check(fails(stac::extent_of({}), CollectionError::NoFile),
        "no file has no extent");
  const std::array files = {
      FileSummary{.name = "b",
                  .window_us = 5,
                  .start_us = 7,
                  .end_us = 9,
                  .bbox = {1, 2, 3, 4}},
      FileSummary{.name = "a",
                  .window_us = 0,
                  .start_us = 6,
                  .end_us = 8,
                  .bbox = {-1, 3, 2, 5}},
  };
  const auto extent = stac::extent_of(files);
  check(extent && extent->start_us == 6, "the earliest start, not the first");
  check(extent && extent->end_us == 9, "the latest end, not the last");
  check(extent && extent->bbox == std::array<double, 4>{-1, 2, 3, 5},
        "the union of the boxes");
  auto bad = files;
  bad[1].bbox[0] = std::numeric_limits<double>::quiet_NaN();
  check(fails(stac::extent_of(bad), CollectionError::BadFile), "NaN box");
  bad = files;
  bad[0].bbox = {3, 2, 1, 4};
  check(fails(stac::extent_of(bad), CollectionError::BadFile),
        "west after east");
  bad = files;
  bad[0].bbox = {1, -91, 3, 4};
  check(fails(stac::extent_of(bad), CollectionError::BadFile), "south of -90");
  bad = files;
  bad[0].name = {};
  check(fails(stac::extent_of(bad), CollectionError::BadFile), "empty name");
  bad = files;
  bad[0].start_us = -1;
  check(fails(stac::extent_of(bad), CollectionError::TimeRange),
        "a start before 1970");
  bad[0].start_us = stac::kMaxTimeUs;
  bad[0].end_us = stac::kMaxTimeUs;
  check(fails(stac::extent_of(bad), CollectionError::TimeRange),
        "a start in 2100");
  bad = files;
  bad[0].end_us = stac::kMaxTimeUs;
  check(fails(stac::extent_of(bad), CollectionError::TimeRange),
        "an end in 2100");
  bad = files;
  bad[0].end_us = bad[0].start_us - 1;
  check(fails(stac::extent_of(bad), CollectionError::BadFile),
        "an end before its start");
  for (int e = 0; e <= static_cast<int>(CollectionError::JsonSink); ++e) {
    const std::string_view name =
        stac::collection_error_name(static_cast<CollectionError>(e));
    check(!name.empty() && name != "unknown", "every error has a name");
  }
  return failures == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char **argv) {
  const std::string_view mode = argc >= 2 ? argv[1] : "";
  if (mode == "collection" && argc == 6)
    return collection(argv[2], std::strtoull(argv[3], nullptr, 10),
                      std::strtoull(argv[4], nullptr, 10),
                      std::strtol(argv[5], nullptr, 10));
  if (mode == "latest" && argc == 3)
    return latest(argv[2]);
  if (mode == "unit" && argc == 2)
    return unit();
  if (mode == "limit" && argc == 2) {
    std::printf("%zu\n", stac::kMaxCollectionBytes);
    return 0;
  }
  std::fprintf(stderr,
               "usage: %s collection <input> <limit> <chunk> <fail_after> | "
               "latest <input> | unit | limit\n",
               argv[0]);
  return 2;
}
