#pragma once

// Which files the chart history restore reads, and in which order. Pure C++23
// with no ESP-IDF, so the host test builds the same code the board runs.
//
// A dated file name holds its UTC slot and its number in the slot (decision
// record 0007), so the names alone give the newest files. The footer then says
// which boot wrote a file and where that boot's own clock stood. Boots go
// newest first by their newest name, and the files of one boot newest first by
// its clock, so a clock set back inside a boot cannot put its rows out of
// order. A boot whose UTC was ahead sorts too new. The worst result is a
// misordered chart, never a data change.

#include <data_file_name.h>
#include <sync_codec.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace opensensor::crowpanel::restore_order {

// The 32 lowercase hex digits of the footer `boot_id`.
using BootId = std::array<char, 32>;

struct File {
  std::uint64_t key = 0; // file_key(), larger is newer
  BootId boot{};
  std::int64_t first_us = 0; // the boot's monotonic time of the first row
  // The newest key of the same boot, set by order().
  std::uint64_t boot_key = 0;
};

// YYYYMMDD and "data_HHMM[_NN].parquet" as one number that sorts by day, slot
// and number. Any other name gives nullopt, so a ".partial", an Item and an
// owner file with another name are skipped.
[[nodiscard]] constexpr std::optional<std::uint64_t>
file_key(std::uint32_t day, std::string_view name) {
  if (!name.ends_with(sync::kParquetSuffix))
    return std::nullopt;
  name.remove_suffix(sync::kParquetSuffix.size());
  const auto file = data_name::parse(name);
  if (!file)
    return std::nullopt;
  return (std::uint64_t{day} * 1440 + file->minute) * 100 + file->number;
}

struct KeyParts {
  std::uint32_t day = 0;
  unsigned hhmm = 0;
  unsigned number = 0;
};

// The parts file_key() was made of, to build the path again.
[[nodiscard]] constexpr KeyParts key_parts(std::uint64_t key) {
  const auto minute = static_cast<unsigned>(key / 100 % 1440);
  return {.day = static_cast<std::uint32_t>(key / 100 / 1440),
          .hhmm = minute / 60 * 100 + minute % 60,
          .number = static_cast<unsigned>(key % 100)};
}

// Adds `key` to the `count` newest ones, newest first. The oldest gives way
// once `files` is full.
constexpr void keep_newest(std::span<File> files, std::size_t &count,
                           std::uint64_t key) {
  std::size_t at = count;
  while (at > 0 && files[at - 1].key < key)
    --at;
  if (at == files.size())
    return;
  if (count < files.size())
    ++count;
  for (std::size_t i = count - 1; i > at; --i)
    files[i] = files[i - 1];
  files[at] = File{.key = key};
}

// The boot id in our footer JSON. A quote inside an owner text is escaped
// there, so no text can hold this key.
[[nodiscard]] constexpr std::optional<BootId>
footer_boot(std::string_view footer) {
  constexpr std::string_view kKey = "\"boot_id\":\"";
  const std::size_t at = footer.find(kKey);
  if (at == std::string_view::npos)
    return std::nullopt;
  const std::string_view value = footer.substr(at + kKey.size());
  BootId boot{};
  if (value.size() <= boot.size() || value[boot.size()] != '"')
    return std::nullopt;
  for (std::size_t i = 0; i < boot.size(); ++i) {
    const char c = value[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
      return std::nullopt;
    boot[i] = c;
  }
  return boot;
}

// Sorts files with a known boot into reading order, newest first.
constexpr void order(std::span<File> files) {
  for (File &file : files) {
    file.boot_key = 0;
    for (const File &other : files)
      if (other.boot == file.boot)
        file.boot_key = std::max(file.boot_key, other.key);
  }
  std::sort(files.begin(), files.end(), [](const File &a, const File &b) {
    if (a.boot_key != b.boot_key)
      return a.boot_key > b.boot_key;
    if (a.first_us != b.first_us)
      return a.first_us > b.first_us;
    return a.key > b.key;
  });
}

} // namespace opensensor::crowpanel::restore_order
