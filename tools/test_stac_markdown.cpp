// Host checks for the Collection README.md and AGENTS.md renderer in
// firmware/common/stac (#144). Run by tools/test_stac_markdown.py.
//
//   test_stac_markdown render <readme|agents> <collection> <line> <chunk>
//                      <limit> <fail_after>
//       renders one file from the Collection JSON file and prints it, or
//       prints "error <name> sent <bytes>" with the bytes the sink took
//   test_stac_markdown unit
//       error names and paths that need no input
#include "os_stac_markdown.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace stac = opensensor::stac;
using stac::MarkdownError;

int failures = 0;

void check(bool ok, const char *what) {
  if (!ok) {
    std::fprintf(stderr, "FAIL %s\n", what);
    ++failures;
  }
}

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

int render(std::string_view kind, const char *path, std::size_t line_bytes,
           std::size_t chunk, std::size_t limit, long fail_after) {
  std::ifstream in(path, std::ios::binary);
  const std::string collection{std::istreambuf_iterator<char>(in), {}};
  std::vector<char> line(line_bytes);
  std::vector<char> staging(chunk);
  Capture out{.bytes = {}, .calls_left = fail_after};
  const auto written = stac::render_markdown(
      kind == "agents" ? stac::MarkdownKind::CollectionAgents
                       : stac::MarkdownKind::CollectionReadme,
      collection, line, staging, {.write = capture, .context = &out}, limit);
  if (!written) {
    std::printf("error %s sent %zu\n",
                stac::markdown_error_name(written.error()), out.bytes.size());
    return 0;
  }
  check(*written == out.bytes.size(), "the length is the bytes the sink took");
  std::fwrite(out.bytes.data(), 1, out.bytes.size(), stdout);
  return failures == 0 ? 0 : 1;
}

int unit() {
  for (int e = 0; e <= static_cast<int>(MarkdownError::Sink); ++e) {
    const std::string_view name =
        stac::markdown_error_name(static_cast<MarkdownError>(e));
    check(!name.empty() && name != "unknown", "every error has a name");
  }
  std::vector<char> line(stac::kMarkdownLineBytes);
  std::vector<char> staging(64);
  Capture out;
  const auto none = stac::render_markdown(
      stac::MarkdownKind::CollectionReadme, "", line, staging,
      {.write = capture, .context = &out}, 1 << 20);
  check(!none && none.error() == MarkdownError::BadCollection,
        "empty text is no Collection");
  check(out.bytes.empty(), "no byte for empty text");
  return failures == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char **argv) {
  const std::string_view mode = argc >= 2 ? argv[1] : "";
  if (mode == "render" && argc == 8)
    return render(argv[2], argv[3], std::strtoull(argv[4], nullptr, 10),
                  std::strtoull(argv[5], nullptr, 10),
                  std::strtoull(argv[6], nullptr, 10),
                  std::strtol(argv[7], nullptr, 10));
  if (mode == "unit" && argc == 2)
    return unit();
  std::fprintf(stderr,
               "usage: %s render <readme|agents> <collection> <line> <chunk> "
               "<limit> <fail_after> | unit\n",
               argv[0]);
  return 2;
}
