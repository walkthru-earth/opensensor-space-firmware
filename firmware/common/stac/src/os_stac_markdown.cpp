#include "os_stac_markdown.h"

#include "os_stac_json_read.h"

#include <algorithm>
#include <array>
#include <optional>

namespace opensensor::stac {

const char *markdown_error_name(MarkdownError error) {
  switch (error) {
  case MarkdownError::BadCollection:
    return "bad-collection";
  case MarkdownError::NoAccess:
    return "no-access";
  case MarkdownError::LineTooLong:
    return "line-too-long";
  case MarkdownError::Overflow:
    return "overflow";
  case MarkdownError::Sink:
    return "sink";
  }
  return "unknown";
}

namespace {

using namespace json_read;
using Fail = std::unexpected<MarkdownError>;

// canonical.mjs LICENSE_LINK.href.
constexpr std::string_view kLicenseHref =
    "https://creativecommons.org/licenses/by/4.0/";
constexpr std::string_view kGlobTail = "/year=*/month=*/day=*/*.parquet";
constexpr std::string_view kHiveTypes =
    "  hive_types = {'year': 'INTEGER', 'month': 'INTEGER', 'day': "
    "'INTEGER'},";

// ---- reading the Collection ----

// A member that must be a string with no escape, the text itself. The
// renderer slices and compares these, and the builder never escapes them.
std::optional<std::string_view> plain_member(std::string_view object,
                                             std::string_view key) {
  const auto value = member(object, key);
  return value ? plain_string(*value) : std::nullopt;
}

// A member that may be absent. nullopt inside means present and not plain.
struct Optional {
  bool present = false;
  std::optional<std::string_view> text;
};
Optional optional_plain(std::string_view object, std::string_view key) {
  const auto value = member(object, key);
  if (!value)
    return {};
  return {.present = true, .text = plain_string(*value)};
}

bool is_string(std::string_view value) { return value.starts_with('"'); }

// A number JavaScript String(n) prints as the same text, a sign allowed.
bool js_number(std::string_view text) {
  const auto digits = text.starts_with('-') ? text.substr(1) : text;
  return js_number_text(digits) && text != "-0";
}

// A storage:schemes entry, the members accessOf reads.
struct Entry {
  std::string_view type;
  std::string_view platform;
  std::string_view region;
  std::string_view account;
  std::optional<std::string_view> title; // absent is not empty
};

// portolan.mjs accessOf.
struct Access {
  std::string_view scheme;
  std::string_view bucket;
  std::string_view folder;
  std::string_view store;
  bool has_entry = false;
  Entry entry;
};

// What both renderers read, checked once.
struct Doc {
  std::string_view id;
  std::string_view title;       // JSON string, escapes kept
  std::string_view description; // JSON string, escapes kept
  std::string_view mobility;
  std::string_view interval; // number text
  std::string_view start;
  std::string_view updated;
  std::string_view license;
  std::string_view glob;
  std::string_view primary; // empty when absent
  std::string_view providers;
  std::string_view host;
  std::string_view columns;
  std::string_view datetime;
  std::string_view geometry;
  std::string_view template_href;
  std::string_view dictionary_href;
  // The valid_when gate of the primary column, no column when none.
  std::string_view gate_column;
  bool gate_finite = false;
  std::string_view gate_equals; // JSON value text
  Access access;
};

// A string that JavaScript `.` matches, no line terminator. The Collection
// strings hold no raw control byte, so only U+2028 and U+2029 can appear.
bool one_line(std::string_view text) {
  return !text.contains("\xe2\x80\xa8") && !text.contains("\xe2\x80\xa9");
}

std::expected<Entry, MarkdownError> entry_of(std::string_view object) {
  Entry entry;
  const std::array<std::pair<std::string_view, std::string_view *>, 4> keys = {
      {{"type", &entry.type},
       {"platform", &entry.platform},
       {"region", &entry.region},
       {"account", &entry.account}}};
  for (const auto &[key, out] : keys) {
    const auto value = optional_plain(object, key);
    if (value.present && !value.text)
      return Fail(MarkdownError::BadCollection);
    *out = value.text.value_or("");
  }
  const auto title = optional_plain(object, "title");
  if (title.present && !title.text)
    return Fail(MarkdownError::BadCollection);
  entry.title = title.text;
  return entry;
}

// portolan.mjs accessOf. Object.values lists integer like keys first, the
// builder writes only `upload`, so entries are read in text order.
std::expected<Access, MarkdownError> access_of(std::string_view collection,
                                               std::string_view glob) {
  Access access;
  const auto scheme_end = glob.find("://");
  access.scheme = glob.substr(0, scheme_end);
  if (scheme_end == std::string_view::npos ||
      (access.scheme != "s3" && access.scheme != "gs" && access.scheme != "az"))
    return Fail(MarkdownError::NoAccess);
  const auto rest = glob.substr(scheme_end + 3);
  const auto slash = rest.find('/');
  if (slash == 0 || slash == std::string_view::npos ||
      !rest.ends_with(kGlobTail) ||
      rest.size() < slash + 1 + 1 + kGlobTail.size())
    return Fail(MarkdownError::NoAccess);
  access.bucket = rest.substr(0, slash);
  access.folder =
      rest.substr(slash + 1, rest.size() - slash - 1 - kGlobTail.size());
  if (!one_line(access.folder))
    return Fail(MarkdownError::NoAccess);
  const auto schemes = member(collection, "storage:schemes");
  if (schemes && !is_object(*schemes))
    return Fail(MarkdownError::BadCollection);
  for (Walk walk(schemes.value_or("{}")); const auto m = walk.next();) {
    if (!is_object(m->value))
      return Fail(MarkdownError::BadCollection);
    const auto where = optional_plain(
        m->value, access.scheme == "az" ? "container" : "bucket");
    if (where.present && !where.text)
      return Fail(MarkdownError::BadCollection);
    if (where.text != access.bucket)
      continue;
    const auto entry = entry_of(m->value);
    if (!entry)
      return Fail(entry.error());
    access.has_entry = true;
    access.entry = *entry;
    break;
  }
  const auto &e = access.entry;
  if (access.scheme == "gs") {
    access.has_entry = false;
    access.store = "Google Cloud Storage";
  } else if (access.scheme == "az" && e.type == "ms-azure" &&
             !e.account.empty()) {
    access.store = "Azure Blob Storage";
  } else if (access.scheme == "s3" && e.type == "aws-s3" && !e.region.empty()) {
    access.store = "Amazon S3";
  } else if (access.scheme == "s3" && e.type == "custom-s3" &&
             (e.platform.starts_with("https://") ||
              e.platform.starts_with("http://"))) {
    access.store = e.title.value_or("S3 compatible object storage");
  } else {
    return Fail(MarkdownError::NoAccess);
  }
  return access;
}

// portolan.mjs linkOf, the href of the first link with this rel and type.
std::optional<std::string_view>
link_href(std::string_view links, std::string_view rel, std::string_view type) {
  for (Walk walk(links); const auto link = walk.next();) {
    if (!is_object(link->value))
      return std::nullopt;
    if (plain_member(link->value, "rel") == rel &&
        plain_member(link->value, "type") == type)
      return plain_member(link->value, "href");
  }
  return std::nullopt;
}

bool has_role(std::string_view object, std::string_view role) {
  const auto roles = member(object, "roles");
  if (!roles || !is_array(*roles))
    return false;
  for (Walk walk(*roles); const auto r = walk.next();) {
    if (plain_string(r->value) == role)
      return true;
  }
  return false;
}

// Every column is an object with a plain name and type, and plain or
// absent unit, first role, property and CF name, and a string or absent
// title.
bool columns_ok(std::string_view columns) {
  if (!is_array(columns))
    return false;
  for (Walk walk(columns); const auto c = walk.next();) {
    if (!is_object(c->value) || !plain_member(c->value, "name") ||
        !plain_member(c->value, "type"))
      return false;
    // cppcheck-suppress useStlAlgorithm
    for (const auto key : {"unit", "opensensor:property", "cf:standard_name"}) {
      const auto value = optional_plain(c->value, key);
      if (value.present && !value.text)
        return false;
    }
    if (const auto title = member(c->value, "title");
        title && !is_string(*title))
      return false;
    if (const auto roles = member(c->value, "roles"); roles) {
      if (!is_array(*roles))
        return false;
      if (const auto first = Walk(*roles).next();
          first && !plain_string(first->value))
        return false;
    }
  }
  return true;
}

bool providers_ok(std::string_view providers) {
  if (!is_array(providers) || !Walk(providers).next())
    return false;
  for (Walk walk(providers); const auto p = walk.next();) {
    const auto name = member(p->value, "name");
    if (!is_object(p->value) || !name || !is_string(*name))
      return false;
    if (const auto roles = member(p->value, "roles");
        roles && !is_array(*roles))
      return false;
  }
  return true;
}

std::string_view last_element(std::string_view array) {
  std::string_view last;
  for (Walk walk(array); const auto m = walk.next();)
    last = m->value;
  return last;
}

// The gate of the first column named like the primary. JavaScript skips a
// falsy gate. Here only null is falsy, any other value is an object with a
// plain column, and a finite of true, or an equals that String(v) prints as
// its JSON text, a string, a number, true, false or null.
std::expected<void, MarkdownError> read_gate(Doc &doc,
                                             std::string_view columns) {
  if (doc.primary.empty())
    return {};
  std::optional<std::string_view> value;
  for (Walk walk(columns); const auto c = walk.next();) {
    if (plain_member(c->value, "name") == doc.primary) {
      value = member(c->value, "opensensor:valid_when");
      break;
    }
  }
  if (!value || *value == "null")
    return {};
  if (!is_object(*value))
    return Fail(MarkdownError::BadCollection);
  const auto column = plain_member(*value, "column");
  const auto finite = member(*value, "finite");
  const auto equals = member(*value, "equals");
  if (!column || (finite && *finite != "true" && *finite != "false"))
    return Fail(MarkdownError::BadCollection);
  doc.gate_column = *column;
  doc.gate_finite = finite == "true";
  if (doc.gate_finite)
    return {};
  if (!equals ||
      !(is_string(*equals) || js_number(*equals) || *equals == "true" ||
        *equals == "false" || *equals == "null"))
    return Fail(MarkdownError::BadCollection);
  doc.gate_equals = *equals;
  return {};
}

std::expected<Doc, MarkdownError> read_doc(std::string_view text) {
  const auto collection = one_value(text, kMaxDocumentDepth);
  if (!is_object(collection) || !unique_keys(collection))
    return Fail(MarkdownError::BadCollection);
  Doc doc;
  const auto plain = [&](std::string_view key, std::string_view &out) {
    const auto value = plain_member(collection, key);
    out = value.value_or("");
    return value.has_value();
  };
  const auto title = member(collection, "title");
  const auto description = member(collection, "description");
  const auto interval = member(collection, "opensensor:sample_interval_s");
  if (!plain("id", doc.id) || !plain("opensensor:mobility", doc.mobility) ||
      !plain("updated", doc.updated) || !plain("license", doc.license) ||
      !plain("partition:glob", doc.glob) || !title || !is_string(*title) ||
      !description || !is_string(*description) || !interval ||
      !js_number_text(*interval))
    return Fail(MarkdownError::BadCollection);
  doc.title = *title;
  doc.description = *description;
  doc.interval = *interval;
  const auto primary = optional_plain(collection, "opensensor:primary");
  if (primary.present && !primary.text)
    return Fail(MarkdownError::BadCollection);
  doc.primary = primary.text.value_or("");
  // extent.temporal.interval[0][0]
  std::optional<std::string_view> start;
  if (const auto extent = member(collection, "extent");
      extent && is_object(*extent)) {
    if (const auto temporal = member(*extent, "temporal");
        temporal && is_object(*temporal)) {
      if (const auto list = member(*temporal, "interval");
          list && is_array(*list)) {
        if (const auto first = Walk(*list).next();
            first && is_array(first->value)) {
          if (const auto at = Walk(first->value).next())
            start = plain_string(at->value);
        }
      }
    }
  }
  if (!start)
    return Fail(MarkdownError::BadCollection);
  doc.start = *start;
  const auto providers = member(collection, "providers");
  if (!providers || !providers_ok(*providers))
    return Fail(MarkdownError::BadCollection);
  doc.providers = *providers;
  doc.host = last_element(*providers);
  // The host contact, its url when not empty, else its email.
  const auto url = optional_plain(doc.host, "url");
  const auto email = optional_plain(doc.host, "email");
  if ((url.present && !url.text) || (email.present && !email.text) ||
      (url.text.value_or("").empty() && !email.text))
    return Fail(MarkdownError::BadCollection);
  // item_assets.data
  std::optional<std::string_view> data;
  if (const auto assets = member(collection, "item_assets");
      assets && is_object(*assets))
    data = member(*assets, "data");
  if (!data || !is_object(*data))
    return Fail(MarkdownError::BadCollection);
  const auto columns = member(*data, "table:columns");
  const auto datetime = plain_member(*data, "table:primary_datetime");
  const auto geometry = optional_plain(*data, "table:primary_geometry");
  if (!columns || !columns_ok(*columns) || !datetime ||
      (geometry.present && !geometry.text))
    return Fail(MarkdownError::BadCollection);
  doc.columns = *columns;
  if (const auto read = read_gate(doc, *columns); !read)
    return Fail(read.error());
  doc.datetime = *datetime;
  doc.geometry = geometry.text.value_or("geometry");
  const auto links = member(collection, "links");
  if (!links || !is_array(*links))
    return Fail(MarkdownError::BadCollection);
  const auto dictionary = link_href(*links, "describedby", "text/plain");
  const auto board = link_href(*links, "describedby", "application/json");
  if (!dictionary || !board)
    return Fail(MarkdownError::BadCollection);
  doc.dictionary_href = *dictionary;
  doc.template_href = *board;
  const auto access = access_of(collection, doc.glob);
  if (!access)
    return Fail(access.error());
  doc.access = *access;
  return doc;
}

// ---- output ----

// The bytes of the document. It counts them all, and sends them through
// the staging buffer when `send` is set.
class Out {
public:
  Out(std::span<char> staging, json::Sink sink, std::size_t limit, bool send)
      : staging_(staging), sink_(sink), limit_(limit), send_(send) {}

  void put(std::string_view text) {
    if (error_)
      return;
    if (text.size() > limit_ - total_) {
      error_ = MarkdownError::Overflow;
      return;
    }
    total_ += text.size();
    if (!send_)
      return;
    if (staging_.empty()) {
      deliver(text);
      return;
    }
    while (!text.empty() && !error_) {
      const auto n = std::min(text.size(), staging_.size() - used_);
      std::copy_n(text.begin(), n, staging_.begin() + used_);
      used_ += n;
      text.remove_prefix(n);
      if (used_ == staging_.size())
        flush();
    }
  }
  void flush() {
    if (used_ != 0 && !error_)
      deliver({staging_.data(), used_});
    used_ = 0;
  }
  void fail(MarkdownError why) {
    if (!error_)
      error_ = why;
  }
  [[nodiscard]] std::optional<MarkdownError> error() const { return error_; }
  [[nodiscard]] std::size_t total() const { return total_; }

private:
  void deliver(std::string_view bytes) {
    if (sink_.write == nullptr ||
        !sink_.write(sink_.context, {bytes.data(), bytes.size()}))
      error_ = MarkdownError::Sink;
  }

  std::span<char> staging_;
  json::Sink sink_;
  std::size_t limit_;
  bool send_;
  std::size_t total_ = 0;
  std::size_t used_ = 0;
  std::optional<MarkdownError> error_;
};

void put_utf8(char32_t c, auto &&put) {
  if (c < 0x80) {
    put(static_cast<char>(c));
  } else if (c < 0x800) {
    put(static_cast<char>(0xC0 | (c >> 6)));
    put(static_cast<char>(0x80 | (c & 0x3F)));
  } else if (c < 0x10000) {
    put(static_cast<char>(0xE0 | (c >> 12)));
    put(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
    put(static_cast<char>(0x80 | (c & 0x3F)));
  } else {
    put(static_cast<char>(0xF0 | (c >> 18)));
    put(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
    put(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
    put(static_cast<char>(0x80 | (c & 0x3F)));
  }
}

unsigned hex4(std::string_view t) {
  unsigned v = 0;
  for (const char c : t.substr(0, 4)) {
    v <<= 4;
    v |= c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10;
  }
  return v;
}

enum class Quote : std::uint8_t { None, Markdown };

// The characters portolan.mjs escapeText puts a backslash before.
constexpr bool markdown_special(char c) {
  return c == '<' || c == '>' || c == '|' || c == '[' || c == ']' || c == '\\';
}

// A byte of a name that SQL reads without quotes.
constexpr bool sql_word(char c) {
  return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9');
}

// One Markdown line before the wrap.
class Line {
public:
  explicit Line(std::span<char> buffer) : buffer_(buffer) {}
  void clear() {
    size_ = 0;
    over_ = false;
    control_ = false;
  }
  Line &raw(std::string_view bytes) {
    for (const char c : bytes)
      put(c);
    return *this;
  }
  // portolan.mjs escapeText, a backslash before < > | [ ] and \.
  Line &escaped(std::string_view bytes) {
    for (const char c : bytes) {
      if (markdown_special(c))
        put('\\');
      put(c);
    }
    return *this;
  }
  // The text of a JSON string value, its escapes decoded, then escaped for
  // Markdown (escapeText). A lone surrogate becomes U+FFFD, as Node writes it
  // to UTF-8.
  Line &text(std::string_view value, Quote quote = Quote::None) {
    const auto emit = [&](char c) {
      if (quote == Quote::Markdown && markdown_special(c))
        put('\\');
      put(c);
    };
    const auto body = value.substr(1, value.size() - 2);
    for (std::size_t i = 0; i < body.size(); ++i) {
      if (body[i] != '\\') {
        emit(body[i]);
        continue;
      }
      const char e = body[++i];
      switch (e) {
      case 'b':
        emit('\b');
        break;
      case 'f':
        emit('\f');
        break;
      case 'n':
        emit('\n');
        break;
      case 'r':
        emit('\r');
        break;
      case 't':
        emit('\t');
        break;
      case 'u': {
        char32_t c = hex4(body.substr(i + 1));
        i += 4;
        if (c >= 0xD800 && c <= 0xDBFF &&
            body.substr(i + 1).starts_with("\\u")) {
          const auto low = hex4(body.substr(i + 3));
          if (low >= 0xDC00 && low <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
            i += 6;
          }
        }
        if (c >= 0xD800 && c <= 0xDFFF)
          c = 0xFFFD;
        put_utf8(c, emit);
        break;
      }
      default: // " \ /
        emit(e);
      }
    }
    return *this;
  }
  // What `write` puts, between two `quote`, with each one inside doubled.
  template <typename Write> Line &quoted(char quote, Write &&write) {
    put(quote);
    quote_ = quote;
    write();
    quote_ = '\0';
    put(quote);
    return *this;
  }
  // portolan.mjs sqlText.
  Line &sql_text(std::string_view value) {
    return quoted('\'', [&] { raw(value); });
  }
  // portolan.mjs sqlName of `before` and `name` together. Only a name of
  // letters, digits and _ with no digit first stays without quotes.
  Line &sql_name(std::string_view name, std::string_view before = "") {
    const auto first = before.empty() ? name : before;
    if (!first.empty() && !(first[0] >= '0' && first[0] <= '9') &&
        std::ranges::all_of(before, sql_word) &&
        std::ranges::all_of(name, sql_word))
      return raw(before).raw(name);
    return quoted('"', [&] { raw(before).raw(name); });
  }
  [[nodiscard]] std::string_view view() const {
    return {buffer_.data(), size_};
  }
  [[nodiscard]] bool over() const { return over_; }
  // A control character is between quotes, where portolan.mjs sqlSafe throws.
  [[nodiscard]] bool control() const { return control_; }

private:
  void put(char c) {
    if (quote_ != '\0') {
      // U+0000 to U+001F, U+007F, and U+0080 to U+009F as C2 80 to C2 9F.
      const auto b = static_cast<unsigned char>(c);
      if (b < 0x20 || b == 0x7F || (last_ == 0xC2 && b >= 0x80 && b <= 0x9F))
        control_ = true;
      if (c == quote_)
        store(c);
    }
    last_ = static_cast<unsigned char>(c);
    store(c);
  }
  void store(char c) {
    if (size_ < buffer_.size())
      buffer_[size_++] = c;
    else
      over_ = true;
  }

  std::span<char> buffer_;
  std::size_t size_ = 0;
  bool over_ = false;
  bool control_ = false;
  char quote_ = '\0';
  unsigned char last_ = 0;
};

// JavaScript String.length of UTF-8 text, two code units past U+FFFF.
std::size_t utf16_length(std::string_view text) {
  std::size_t n = 0;
  for (const char c : text) {
    const auto b = static_cast<unsigned char>(c);
    if ((b & 0xC0U) != 0x80U)
      n += b >= 0xF0 ? 2 : 1;
  }
  return n;
}

// portolan.mjs markdown, wrapLine and tokens. Lines are joined with "\n".
class Markdown {
public:
  Markdown(Out &out, Line &line) : out_(out), line_(line) {}

  Line &line() {
    line_.clear();
    return line_;
  }
  Line &more() { return line_; }
  void end() {
    if (line_.over()) {
      out_.fail(MarkdownError::LineTooLong);
      return;
    }
    if (line_.control()) {
      out_.fail(MarkdownError::BadCollection);
      return;
    }
    const auto text = line_.view();
    if (!first_)
      out_.put("\n");
    first_ = false;
    const bool fence = text.starts_with("```");
    if (fence)
      fenced_ = !fenced_;
    if (fenced_ || fence || text.starts_with('|') || text.starts_with('#'))
      out_.put(text);
    else
      wrap(text);
  }
  void put(std::string_view text) {
    line().raw(text);
    end();
  }

private:
  // Words split at a space outside a code span and outside brackets or
  // parentheses. Only ASCII bytes matter, so bytes stand for code points.
  void wrap(std::string_view text) {
    if (utf16_length(text) <= kMarkdownWidth) {
      out_.put(text);
      return;
    }
    const std::string_view indent = text.starts_with("- ") ? "  " : "";
    std::size_t current = 0;
    bool any = false;
    const auto word = [&](std::string_view w) {
      const auto length = utf16_length(w);
      if (any && current + 1 + length > kMarkdownWidth) {
        out_.put("\n");
        out_.put(indent);
        current = indent.size() + length;
      } else {
        if (any)
          out_.put(" ");
        current += (any ? 1 : 0) + length;
      }
      out_.put(w);
      any = true;
    };
    bool code = false;
    std::size_t depth = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
      const char c = text[i];
      if (c == '`')
        code = !code;
      if (!code && (c == '[' || c == '('))
        ++depth;
      if (!code && (c == ']' || c == ')'))
        depth = depth == 0 ? 0 : depth - 1;
      if (c == ' ' && !code && depth == 0) {
        if (i > start)
          word(text.substr(start, i - start));
        start = i + 1;
      }
    }
    if (text.size() > start)
      word(text.substr(start));
  }

  Out &out_;
  Line &line_;
  bool fenced_ = false;
  bool first_ = true;
};

// ---- the shared pieces ----

// portolan.mjs list, "a", "a and b", "a, b and c".
template <typename Each> void list(Line &line, std::size_t count, Each &&each) {
  for (std::size_t i = 0; i < count; ++i) {
    if (i != 0)
      line.raw(i + 1 == count ? " and " : ", ");
    each(i);
  }
}

// The names of the providers with `role`, escaped.
void names(Line &line, std::string_view providers, std::string_view role) {
  std::size_t count = 0;
  for (Walk walk(providers); const auto p = walk.next();)
    count += has_role(p->value, role) ? 1 : 0;
  Walk walk(providers);
  list(line, count, [&](std::size_t) {
    auto p = walk.next();
    while (!has_role(p->value, role))
      p = walk.next();
    line.text(*member(p->value, "name"), Quote::Markdown);
  });
}

void https(Line &line, const Access &a) {
  const auto &e = a.entry;
  if (a.scheme == "gs") {
    line.raw("https://storage.googleapis.com/").raw(a.bucket);
  } else if (a.scheme == "az") {
    line.raw("https://").raw(e.account).raw(".blob.core.windows.net/");
    line.raw(a.bucket);
  } else if (e.type == "aws-s3") {
    line.raw("https://").raw(a.bucket).raw(".s3.").raw(e.region);
    line.raw(".amazonaws.com");
  } else if (const auto at = e.platform.find("{bucket}");
             at != std::string_view::npos) {
    // endpoint, the platform with its first {bucket} replaced.
    line.raw(e.platform.substr(0, at)).raw(a.bucket);
    line.raw(e.platform.substr(at + 8));
  } else {
    line.raw(e.platform).raw("/").raw(a.bucket);
  }
  line.raw("/").raw(a.folder).raw("/");
}

// The custom-s3 host, the platform without its scheme and its first
// "{bucket}.".
void custom_host(Line &line, std::string_view platform) {
  auto host = platform.substr(platform.starts_with("https://") ? 8 : 7);
  if (const auto at = host.find("{bucket}."); at != std::string_view::npos) {
    line.raw(host.substr(0, at)).raw(host.substr(at + 9));
    return;
  }
  line.raw(host);
}

// portolan.mjs duckdbSecret, no line for gs.
void secret(Markdown &md, const Access &a) {
  const auto &e = a.entry;
  if (a.scheme == "gs")
    return;
  auto &line = md.line();
  if (a.scheme == "az") {
    line.raw("CREATE SECRET (TYPE azure, ACCOUNT_NAME ").sql_text(e.account);
    line.raw(");");
  } else if (e.type == "custom-s3") {
    const bool vhost = e.platform.contains("{bucket}");
    line.raw("CREATE SECRET (TYPE s3, ENDPOINT ");
    line.quoted('\'', [&] { custom_host(line, e.platform); });
    line.raw(", URL_STYLE '").raw(vhost ? "vhost" : "path").raw("'");
    if (!e.region.empty())
      line.raw(", REGION ").sql_text(e.region);
    if (e.platform.starts_with("http://"))
      line.raw(", USE_SSL false");
    line.raw(");");
  } else {
    line.raw("CREATE SECRET (TYPE s3, REGION ").sql_text(e.region).raw(");");
  }
  md.end();
}

// portolan.mjs gdalOf, the path and the options.
void gdal(Line &line, const Access &a) {
  const auto &e = a.entry;
  line.raw(a.scheme == "gs"   ? "/vsigs/"
           : a.scheme == "az" ? "/vsiaz/"
                              : "/vsis3/");
  line.raw(a.bucket).raw("/").raw(a.folder);
  line.raw("/year=YYYY/month=MM/day=DD/<file>.parquet` with ");
  if (a.scheme == "gs") {
    line.raw("`GS_NO_SIGN_REQUEST=YES`");
  } else if (a.scheme == "az") {
    line.raw("`AZURE_STORAGE_ACCOUNT=").raw(e.account);
    line.raw("` and `AZURE_NO_SIGN_REQUEST=YES`");
  } else if (e.type == "aws-s3") {
    line.raw("`AWS_REGION=").raw(e.region);
    line.raw("` and `AWS_NO_SIGN_REQUEST=YES`");
  } else {
    const bool vhost = e.platform.contains("{bucket}");
    const bool http = e.platform.starts_with("http://");
    const bool region = !e.region.empty();
    const std::size_t count = 3 + (http ? 1 : 0) + (region ? 1 : 0);
    std::size_t at = 0;
    list(line, count, [&](std::size_t) {
      line.raw("`");
      switch (at++) {
      case 0:
        line.raw("AWS_S3_ENDPOINT=");
        custom_host(line, e.platform);
        break;
      case 1:
        line.raw("AWS_VIRTUAL_HOSTING=").raw(vhost ? "TRUE" : "FALSE");
        break;
      default:
        if (http && at == 3)
          line.raw("AWS_HTTPS=NO");
        else if (region && at == count - 1)
          line.raw("AWS_REGION=").raw(e.region);
        else
          line.raw("AWS_NO_SIGN_REQUEST=YES");
      }
      line.raw("`");
    });
  }
}

void read_parquet(Markdown &md, std::string_view glob) {
  md.put("SELECT * FROM read_parquet(");
  md.line().raw("  ").sql_text(glob).raw(",");
  md.end();
  md.put("  hive_partitioning = true,");
  md.put(kHiveTypes);
  md.put("  union_by_name = true)");
}

// portolan.mjs quantity, the column title, else a link to its property
// named by its CF name, else the last part of the property.
void quantity(Line &line, std::string_view column) {
  if (const auto title = member(column, "title"); title && title->size() > 2) {
    line.text(*title, Quote::Markdown);
    return;
  }
  const auto property =
      plain_member(column, "opensensor:property").value_or("");
  if (property.starts_with("https://") || property.starts_with("http://")) {
    const auto name = plain_member(column, "cf:standard_name");
    line.raw("[").raw(name.value_or("definition")).raw("](").raw(property);
    line.raw(")");
    return;
  }
  line.escaped(property.substr(property.rfind(':') + 1));
}

// ---- the two files ----

void readme(Markdown &md, const Doc &doc) {
  const auto &a = doc.access;
  md.line().raw("# ").text(doc.title, Quote::Markdown);
  md.end();
  md.put("");
  md.line().text(doc.description, Quote::Markdown);
  md.end();
  md.put("");
  md.put("## Data");
  md.put("");
  md.line().raw("- Thing id `").raw(doc.id).raw("`, a ").raw(doc.mobility);
  md.more().raw(" Thing with one row every ").raw(doc.interval).raw(" s.");
  md.end();
  md.line().raw("- Data from ").raw(doc.start).raw(" on, last updated ");
  md.more().raw(doc.updated).raw(".");
  md.end();
  md.line().raw("- Parquet files with a native GEOMETRY point column, in ");
  md.more().raw(a.store).raw(", at `").raw(doc.glob).raw("`.");
  md.end();
  https(md.line().raw("- Over https at <"), a);
  md.more().raw(">. Each file has a STAC Item beside it with the same name "
                "and `.json`.");
  md.end();
  md.put("- Folders are `year=YYYY/month=MM/day=DD/`, the UTC date of the "
         "file window, zero padded.");
  md.line().raw("- The time column is `").raw(doc.datetime);
  md.more().raw("` and the geometry column is `").raw(doc.geometry).raw("`.");
  md.end();
  md.put("");
  md.put("## Columns");
  md.put("");
  md.put("| Column | Type | Unit | Role | Quantity |");
  md.put("| --- | --- | --- | --- | --- |");
  for (Walk walk(doc.columns); const auto c = walk.next();) {
    const auto &column = c->value;
    auto &line = md.line();
    line.raw("| `").raw(*plain_member(column, "name")).raw("` | ");
    line.raw(*plain_member(column, "type")).raw(" | ");
    if (const auto unit = plain_member(column, "unit"))
      line.raw("`").raw(*unit).raw("`");
    line.raw(" | ");
    if (const auto roles = member(column, "roles")) {
      if (const auto first = Walk(*roles).next())
        line.raw(*plain_string(first->value));
    }
    line.raw(" | ");
    quantity(line, column);
    line.raw(" |");
    md.end();
  }
  md.put("");
  md.put("## Reading");
  md.put("");
  md.put("```sql");
  secret(md, a);
  read_parquet(md, doc.glob);
  md.line().raw("ORDER BY ").sql_name(doc.datetime).raw(";");
  md.end();
  md.put("```");
  md.put("");
  md.put("Read the year, month and day keys as integers and union the files "
         "by column name,");
  md.put("because files from older firmware can have other columns.");
  md.put("");
  md.put("## License");
  md.put("");
  md.line().raw("License ").raw(doc.license).raw(", <").raw(kLicenseHref);
  md.more().raw(">.");
  md.end();
  names(md.line().raw("Credit "), doc.providers, "licensor");
  md.more().raw(" when you use the data.");
  md.end();
  md.put("");
  md.put("## Provenance");
  md.put("");
  names(md.line().raw("- Producer "), doc.providers, "producer");
  md.more()
      .raw(". Host ")
      .text(*member(doc.host, "name"), Quote::Markdown)
      .raw(", <");
  const auto url = plain_member(doc.host, "url").value_or("");
  md.more().raw(url.empty() ? *plain_member(doc.host, "email") : url);
  md.more().raw(">.");
  md.end();
  md.line().raw("- Measured by the board the [board template](");
  md.more().raw(doc.template_href).raw(") describes.");
  md.end();
  md.line().raw("- Columns from the [firmware column dictionary](");
  md.more().raw(doc.dictionary_href).raw(").");
  md.end();
  md.put("- The board wrote this README, the [Collection](./collection.json) "
         "and every File Item.");
  md.put("- Locations are H3 resolution 8 cells, never the device position.");
  md.put("");
}

// The FILTER of the hourly mean, the valid_when gate of the primary column
// (portolan.mjs renderCollectionAgents). literal() prints a number, true and
// false as they are, and quotes any other value. Here that is a string or null.
void gate(Line &line, const Doc &doc) {
  if (doc.gate_column.empty())
    return;
  line.raw(" FILTER (WHERE ");
  if (doc.gate_finite) {
    line.raw("isfinite(").sql_name(doc.gate_column).raw(")");
  } else {
    line.sql_name(doc.gate_column).raw(" = ");
    if (is_string(doc.gate_equals))
      line.quoted('\'', [&] { line.text(doc.gate_equals); });
    else if (doc.gate_equals == "null")
      line.sql_text(doc.gate_equals);
    else
      line.raw(doc.gate_equals);
  }
  line.raw(")");
}

void agents(Markdown &md, const Doc &doc) {
  const auto &a = doc.access;
  md.line()
      .raw("# ")
      .text(doc.title, Quote::Markdown)
      .raw(", guide for AI agents");
  md.end();
  md.put("");
  md.line().raw("This folder is one OpenSensor Thing, `").raw(doc.id);
  md.more().raw("`. Its metadata is in [collection.json](./collection.json).");
  md.end();
  md.put("");
  md.put("## Access");
  md.put("");
  md.line().raw("- List and read the Parquet files with the glob `");
  md.more().raw(doc.glob).raw("`, anonymous read.");
  md.end();
  md.line().raw("- The store is ").raw(a.store);
  if (a.has_entry)
    md.more().raw(", described by `storage:schemes` in collection.json");
  md.more().raw(".");
  md.end();
  https(md.line().raw("- One file over https is `"), a);
  md.more().raw("year=YYYY/month=MM/day=DD/<file>.parquet`.");
  md.end();
  md.put("- `<file>` is `data_HHMM`, the UTC start of its 15 minute window. "
         "More files of the window are `data_HHMM_02`, `data_HHMM_03` and so "
         "on.");
  md.put("- Without a listing, ask for each `.parquet` in turn and stop after "
         "two in a row are missing. This is a quick look.");
  md.put("  Numbers can be skipped, so it can miss a file. Only a listing "
         "finds every file.");
  md.put("- `updated` in collection.json counts only files with an Item, and "
         "a file can arrive weeks late. List the day folders again.");
  md.put("- Set `hive_types` so the zero padded keys read as integers, and "
         "`union_by_name = true`.");
  gdal(md.line().raw("- GDAL opens one file at a time as `"), a);
  md.more().raw(".");
  md.end();
  md.put("- A file with a location has a STAC Item beside it, "
         "`<file>.json`, with row count, time range and column statistics.");
  md.put("");
  md.put("## Schema");
  md.put("");
  md.line().raw("- `").raw(doc.datetime);
  md.more().raw("` is the sample time in UTC microseconds, "
                "`TIMESTAMP(MICROS, UTC)`.");
  md.end();
  md.line().raw("- `").raw(doc.geometry);
  md.more().raw("` is the centre of the H3 resolution 8 cell, never the "
                "device position.");
  md.end();
  {
    const auto measured = [&](std::string_view column) {
      const auto roles = member(column, "roles");
      const auto first = roles ? Walk(*roles).next() : std::nullopt;
      return first && plain_string(first->value) == "physicalMeasurement";
    };
    std::size_t count = 0;
    for (Walk walk(doc.columns); const auto c = walk.next();)
      count += measured(c->value) ? 1 : 0;
    auto &line = md.line().raw("- Measurement columns are ");
    Walk walk(doc.columns);
    list(line, count, [&](std::size_t) {
      auto c = walk.next();
      while (!measured(c->value))
        c = walk.next();
      line.raw("`").raw(*plain_member(c->value, "name")).raw("`");
    });
    line.raw(".");
    md.end();
  }
  if (!doc.primary.empty()) {
    md.line().raw("- The main metric is `").raw(doc.primary).raw("`.");
    md.end();
  }
  md.put("- Units are UCUM codes in `unit` of each column in collection.json. "
         "`opensensor:property` names the quantity.");
  md.put("- A null value means no valid reading. A missing reading is never "
         "written as zero.");
  md.put("");
  md.put("## Quality");
  md.put("");
  md.put("- A value counts only when it is not null and passes the "
         "`opensensor:valid_when` gate of its column.");
  md.put("- `opensensor:settle_s` is the warm-up after power on. It removes "
         "no row, so skip those seconds yourself when needed.");
  md.put("- `opensensor:plausible_range` flags suspect values. It does not "
         "mark them missing.");
  md.put("- `opensensor:aggregate` says how a column rolls up over time, "
         "such as mean or mode.");
  md.put("- One window can hold more than one file, after a reboot for "
         "example. Read them all.");
  md.put("- A repeated row has the same Thing, boot id and `sequence`. Drop "
         "repeats by those and never by time.");
  md.put("");
  md.put("## Queries");
  md.put("");
  md.put("```sql");
  secret(md, a);
  md.line().raw("SELECT date_trunc('hour', ").sql_name(doc.datetime);
  md.more().raw(") AS hour,");
  md.end();
  if (doc.primary.empty()) {
    md.put("  count(*) AS rows");
  } else {
    md.line().raw("  avg(").sql_name(doc.primary).raw(")");
    gate(md.more(), doc);
    md.more().raw(" AS ").sql_name(doc.primary, "mean_");
    md.end();
  }
  md.put("FROM read_parquet(");
  md.line().raw("  ").sql_text(doc.glob).raw(",");
  md.end();
  md.put("  hive_partitioning = true,");
  md.put(kHiveTypes);
  md.put("  union_by_name = true)");
  md.put("GROUP BY hour ORDER BY hour;");
  md.put("```");
  md.put("");
  md.put("## Related");
  md.put("");
  md.put("- [README.md](./README.md) for people, with license and "
         "provenance.");
  md.put("- The [root catalog](../catalog.json) lists every Thing of this "
         "store.");
  md.put("- The [OpenSensor profile](https://github.com/walkthru-earth/"
         "stac-opensensor) defines every `opensensor:` field.");
  md.put("");
}

} // namespace

std::expected<std::size_t, MarkdownError>
render_markdown(MarkdownKind kind, std::string_view collection,
                std::span<char> line, std::span<char> staging, json::Sink sink,
                std::size_t limit) {
  const auto doc = read_doc(collection);
  if (!doc)
    return Fail(doc.error());
  // The first pass sends nothing, so an error leaves the sink untouched.
  for (const bool send : {false, true}) {
    Out out(staging, sink, limit, send);
    Line text(line);
    Markdown md(out, text);
    if (kind == MarkdownKind::CollectionReadme)
      readme(md, *doc);
    else
      agents(md, *doc);
    out.flush();
    if (const auto error = out.error())
      return Fail(*error);
    if (send)
      return out.total();
  }
  return Fail(MarkdownError::Sink);
}

} // namespace opensensor::stac
