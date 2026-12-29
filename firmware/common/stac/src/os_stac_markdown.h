#pragma once

#include "json_writer.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

// README.md and AGENTS.md of a Thing Collection (#144), the text of
// scripts/portolan.mjs renderCollectionReadme and renderCollectionAgents at
// stac-opensensor commit 770f0886eb8c72a7b3a3abd609f17c245ea10ec0, byte for
// byte. The host gate stac-markdown-test proves the output equal to that
// script and clean under its markdownErrors rules.
//
// Pure and board neutral. The input is the Collection JSON text, as
// write_collection() made it, so every column hint, fallback and provider
// order is already applied. Nothing allocates. The caller gives a line
// buffer, which holds one Markdown line before the 120 column wrap, and a
// staging buffer for the sink.

namespace opensensor::stac {

// The line width of portolan.mjs, in UTF-16 code units as JavaScript counts
// String.length.
inline constexpr std::size_t kMarkdownWidth = 120;
// The line buffer the wiring should pass. It holds one paragraph before the
// wrap, and the longest is the description with each escaped byte doubled,
// so it fits a description of about 2000 bytes. A longer line is
// LineTooLong and sends nothing.
inline constexpr std::size_t kMarkdownLineBytes = 4096;
// Largest README.md or AGENTS.md of a Collection. README.md has a table row per
// measured column, `pixi run document-room-test` checks the room left.
inline constexpr std::size_t kMaxMarkdownBytes = 24 * 1024;

enum class MarkdownKind : std::uint8_t {
  CollectionReadme, // renderCollectionReadme
  CollectionAgents, // renderCollectionAgents
};

// Why no Markdown is written. Error only, no success value.
enum class [[nodiscard]] MarkdownError : std::uint8_t {
  BadCollection, // not one JSON value, a key named twice in one object, or
                 // a member the renderer reads is missing, of another type,
                 // escaped where a plain text is needed, a number that
                 // JavaScript would print another way, or a control
                 // character in a value of the DuckDB query
  NoAccess,      // portolan.mjs accessOf gives no store, the glob is not of
                 // the profile form or no storage:schemes entry fits it
  LineTooLong,   // one line does not fit the line buffer
  Overflow,      // the document is longer than `limit`
  Sink,          // the sink refused bytes
};

[[nodiscard]] const char *markdown_error_name(MarkdownError error);

// Renders one file of `kind` from the Collection text into `sink`, through
// `staging`, and returns the bytes written. A first pass renders without
// the sink, so a refused Collection, a long line or an overflow sends no
// byte. The text ends with a newline, as the script joins its lines with a
// final empty one.
[[nodiscard]] std::expected<std::size_t, MarkdownError>
render_markdown(MarkdownKind kind, std::string_view collection,
                std::span<char> line, std::span<char> staging, json::Sink sink,
                std::size_t limit);

} // namespace opensensor::stac
