#include "os_stac_collection.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

// Built with -ffp-contract=off like the Item, see CMakeLists.txt. The
// Collection only copies doubles, so this keeps one rule for the component.
namespace opensensor::stac {

const char *collection_error_name(CollectionError error) {
  switch (error) {
  case CollectionError::NoFile:
    return "no-file";
  case CollectionError::BadFile:
    return "bad-file";
  case CollectionError::TimeRange:
    return "time-range";
  case CollectionError::BadThing:
    return "bad-thing";
  case CollectionError::BadTemplate:
    return "bad-template";
  case CollectionError::BadTemplateLink:
    return "bad-template-link";
  case CollectionError::BadOwner:
    return "bad-owner";
  case CollectionError::BadProvider:
    return "bad-provider";
  case CollectionError::NoProducer:
    return "no-producer";
  case CollectionError::NoHost:
    return "no-host";
  case CollectionError::BadContacts:
    return "bad-contacts";
  case CollectionError::BadPrefix:
    return "bad-prefix";
  case CollectionError::BadPrimary:
    return "bad-primary";
  case CollectionError::BadHint:
    return "bad-hint";
  case CollectionError::BadScale:
    return "bad-scale";
  case CollectionError::UnknownScale:
    return "unknown-scale";
  case CollectionError::JsonOverflow:
    return "json-overflow";
  case CollectionError::JsonNotFinite:
    return "json-not-finite";
  case CollectionError::JsonStructure:
    return "json-structure";
  case CollectionError::JsonSink:
    return "json-sink";
  }
  return "unknown";
}

std::expected<std::size_t, CollectionError>
latest_file(std::span<const FileSummary> files) {
  if (files.empty())
    return std::unexpected(CollectionError::NoFile);
  std::size_t latest = 0;
  for (std::size_t i = 1; i < files.size(); ++i) {
    if (compare_files(files[i], files[latest]) > 0)
      latest = i;
  }
  return latest;
}

std::expected<Extent, CollectionError>
extent_of(std::span<const FileSummary> files) {
  if (files.empty())
    return std::unexpected(CollectionError::NoFile);
  Extent extent{.start_us = files[0].start_us, .bbox = files[0].bbox};
  for (const auto &file : files) {
    const auto [west, south, east, north] = file.bbox;
    if (file.name.empty() ||
        !std::ranges::all_of(file.bbox,
                             [](double v) { return std::isfinite(v); }) ||
        west < -180 || east > 180 || west > east || south < -90 || north > 90 ||
        south > north)
      return std::unexpected(CollectionError::BadFile);
    if (file.start_us < 0 || file.start_us >= kMaxTimeUs)
      return std::unexpected(CollectionError::TimeRange);
    // canonical.mjs earliest, compared as instants.
    extent.start_us = std::min(extent.start_us, file.start_us);
    extent.bbox[0] = std::min(extent.bbox[0], west);
    extent.bbox[1] = std::min(extent.bbox[1], south);
    extent.bbox[2] = std::max(extent.bbox[2], east);
    extent.bbox[3] = std::max(extent.bbox[3], north);
  }
  return extent;
}

namespace {

using Fail = std::unexpected<CollectionError>;

// ---- JSON reading, RFC 8259, no heap ----

constexpr std::size_t kNone = std::string_view::npos;
// Deepest nesting of one input value. A column member sits five levels down
// in the Collection, and json::Writer allows 32.
constexpr std::size_t kMaxDepth = 24;

constexpr bool blank(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}
constexpr bool hex_digit(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}
constexpr bool lower_hex(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}
std::size_t skip_blank(std::string_view t, std::size_t i) {
  while (i < t.size() && blank(t[i]))
    ++i;
  return i;
}

// Past the closing quote of the string that opens at t[i] (section 7).
std::size_t string_end(std::string_view t, std::size_t i) {
  if (i >= t.size() || t[i] != '"')
    return kNone;
  for (++i; i < t.size(); ++i) {
    if (static_cast<unsigned char>(t[i]) < 0x20)
      return kNone;
    if (t[i] == '"')
      return i + 1;
    if (t[i] != '\\')
      continue;
    if (++i == t.size())
      return kNone;
    switch (t[i]) {
    case '"':
    case '\\':
    case '/':
    case 'b':
    case 'f':
    case 'n':
    case 'r':
    case 't':
      break;
    case 'u':
      if (t.size() - i < 5 ||
          !std::ranges::all_of(t.substr(i + 1, 4), hex_digit))
        return kNone;
      i += 4;
      break;
    default:
      return kNone;
    }
  }
  return kNone;
}

std::size_t digits_end(std::string_view t, std::size_t i) {
  while (i < t.size() && t[i] >= '0' && t[i] <= '9')
    ++i;
  return i;
}

// Past the number that starts at t[i] (section 6).
std::size_t number_end(std::string_view t, std::size_t i) {
  if (i < t.size() && t[i] == '-')
    ++i;
  // At least one digit, and a leading zero stands alone.
  const auto integer = digits_end(t, i);
  if (integer == i || (integer - i > 1 && t.substr(i).starts_with('0')))
    return kNone;
  i = integer;
  if (i < t.size() && t[i] == '.') {
    const auto end = digits_end(t, i + 1);
    if (end == i + 1)
      return kNone;
    i = end;
  }
  if (i < t.size() && (t[i] == 'e' || t[i] == 'E')) {
    ++i;
    if (i < t.size() && (t[i] == '+' || t[i] == '-'))
      ++i;
    const auto end = digits_end(t, i);
    if (end == i)
      return kNone;
    i = end;
  }
  return i;
}

std::size_t scalar_end(std::string_view t, std::size_t i) {
  const auto literal = [&](std::string_view word) {
    return t.substr(i).starts_with(word) ? i + word.size() : kNone;
  };
  switch (t[i]) {
  case '"':
    return string_end(t, i);
  case 't':
    return literal("true");
  case 'f':
    return literal("false");
  case 'n':
    return literal("null");
  default:
    return number_end(t, i);
  }
}

// Past the one JSON value that starts at t[i], or kNone. Iterative, so a
// deep document costs no stack. A key with an escape is refused, so the key
// text between the quotes is the key and json::Writer::key() writes it back
// unchanged. Values keep their escapes.
std::size_t value_end(std::string_view t, std::size_t i) {
  enum class Want : std::uint8_t {
    Value,
    ValueOrEnd,
    Key,
    KeyOrEnd,
    Colon,
    Next
  };
  std::uint32_t arrays = 0; // bit d is set when depth d is an array
  std::size_t depth = 0;
  Want want = Want::Value;
  while (true) {
    i = skip_blank(t, i);
    if (i >= t.size())
      return kNone;
    const char c = t[i];
    const bool in_array = depth != 0 && ((arrays >> (depth - 1)) & 1U) != 0;
    switch (want) {
    case Want::ValueOrEnd:
      if (c == ']')
        break;
      [[fallthrough]];
    case Want::Value:
      if (c == '{' || c == '[') {
        if (depth == kMaxDepth)
          return kNone;
        if (c == '[')
          arrays |= 1U << depth;
        else
          arrays &= ~(1U << depth);
        ++depth;
        ++i;
        want = c == '[' ? Want::ValueOrEnd : Want::KeyOrEnd;
        continue;
      }
      i = scalar_end(t, i);
      if (i == kNone || depth == 0)
        return i;
      want = Want::Next;
      continue;
    case Want::KeyOrEnd:
      if (c == '}')
        break;
      [[fallthrough]];
    case Want::Key: {
      const auto end = string_end(t, i);
      if (end == kNone || t.substr(i, end - i).contains('\\'))
        return kNone;
      i = end;
      want = Want::Colon;
      continue;
    }
    case Want::Colon:
      if (c != ':')
        return kNone;
      ++i;
      want = Want::Value;
      continue;
    case Want::Next:
      if (c == ',') {
        ++i;
        want = in_array ? Want::Value : Want::Key;
        continue;
      }
      if (c != (in_array ? ']' : '}'))
        return kNone;
      break;
    }
    // The bracket that closes the innermost container.
    --depth;
    ++i;
    if (depth == 0)
      return i;
    want = Want::Next;
  }
}

// The value of text that holds exactly one JSON value, without the blanks
// around it. Empty when it is not one value.
std::string_view one_value(std::string_view text) {
  const auto start = skip_blank(text, 0);
  if (start >= text.size())
    return {};
  const auto end = value_end(text, start);
  if (end == kNone || skip_blank(text, end) != text.size())
    return {};
  return text.substr(start, end - start);
}

// The text of a string value with no escapes, which is then the string
// itself. Template names and ids never need an escape.
std::optional<std::string_view> plain_string(std::string_view value) {
  if (value.size() < 2 || value.front() != '"' ||
      value.find('\\') != std::string_view::npos)
    return std::nullopt;
  return value.substr(1, value.size() - 2);
}

struct Member {
  std::string_view key; // the text between the quotes
  std::string_view value;
};

// The members of an object or the elements of an array that one_value()
// already checked, so a step never meets bad JSON.
class Walk {
public:
  explicit Walk(std::string_view container)
      : text_(container), object_(container.starts_with('{')) {}
  std::optional<Member> next() {
    auto i = skip_blank(text_, at_);
    if (i < text_.size() && text_[i] == ',')
      i = skip_blank(text_, i + 1);
    if (i >= text_.size() || text_[i] == '}' || text_[i] == ']')
      return std::nullopt;
    Member member{};
    if (object_) {
      const auto key_end = string_end(text_, i);
      if (key_end == kNone)
        return std::nullopt;
      member.key = text_.substr(i + 1, key_end - i - 2);
      i = skip_blank(text_, skip_blank(text_, key_end) + 1);
    }
    const auto end = value_end(text_, i);
    if (end == kNone)
      return std::nullopt;
    member.value = text_.substr(i, end - i);
    at_ = end;
    return member;
  }

private:
  std::string_view text_;
  bool object_;
  std::size_t at_ = 1;
};

// The last member named `key`, as JSON.parse keeps it.
std::optional<std::string_view> member(std::string_view object,
                                       std::string_view key) {
  std::optional<std::string_view> found;
  for (Walk walk(object); const auto m = walk.next();) {
    if (m->key == key)
      found = m->value;
  }
  return found;
}

bool is_object(std::string_view value) { return value.starts_with('{'); }
bool is_array(std::string_view value) { return value.starts_with('['); }
bool non_empty_array(std::string_view value) {
  return is_array(value) && Walk(value).next().has_value();
}

// True when no object in a checked JSON value names one key twice.
// JSON.parse keeps the last of two equal keys, while copy() would write both.
// Keys hold no escape (value_end()), so equal text is an equal key.
bool unique_keys(std::string_view value) {
  bool inside = false;
  bool escaped = false;
  for (std::size_t i = 0; i < value.size(); ++i) {
    const char c = value[i];
    if (inside) {
      if (escaped)
        escaped = false;
      else if (c == '\\')
        escaped = true;
      else if (c == '"')
        inside = false;
      continue;
    }
    if (c == '"') {
      inside = true;
      continue;
    }
    if (c != '{')
      continue;
    const auto end = value_end(value, i);
    if (end == kNone)
      return false;
    const auto object = value.substr(i, end - i);
    std::size_t index = 0;
    for (Walk outer(object); const auto a = outer.next(); ++index) {
      Walk inner(object);
      for (std::size_t k = 0; k < index; ++k) {
        const auto b = inner.next();
        if (b && b->key == a->key)
          return false;
      }
    }
  }
  return true;
}

// ---- the template ----

// What the Collection copies from the board template, as checked JSON.
struct Template {
  std::string_view keywords;
  std::string_view instruments;
  std::string_view interval;
  std::string_view scales;     // empty when the template has none
  std::string_view primary;    // the name, empty when none
  std::string_view data;       // item_assets.data
  std::string_view columns;    // item_assets.data table:columns
  std::string_view dictionary; // the text/plain describedby link
};

constexpr std::string_view kScaleKey = "opensensor:scale";

bool valid_column(std::string_view column) {
  if (!is_object(column))
    return false;
  const auto name = member(column, "name");
  if (!name || !plain_string(*name))
    return false;
  const auto scale = member(column, kScaleKey);
  return !scale || plain_string(*scale);
}

// The dictionary link, canonical.mjs `template.links.find()`.
std::optional<std::string_view> dictionary_link(std::string_view links) {
  for (Walk walk(links); const auto link = walk.next();) {
    if (!is_object(link->value))
      continue;
    const auto rel = member(link->value, "rel");
    const auto type = member(link->value, "type");
    if (rel && type && *rel == "\"describedby\"" && *type == "\"text/plain\"")
      return link->value;
  }
  return std::nullopt;
}

std::expected<Template, CollectionError> read_template(std::string_view json) {
  const auto doc = one_value(json);
  if (!is_object(doc) || !unique_keys(doc))
    return Fail(CollectionError::BadTemplate);
  Template out{};
  std::string_view item_assets;
  std::string_view links;
  for (Walk walk(doc); const auto m = walk.next();) {
    if (m->key == "keywords")
      out.keywords = m->value;
    else if (m->key == "instruments")
      out.instruments = m->value;
    else if (m->key == "opensensor:sample_interval_s")
      out.interval = m->value;
    else if (m->key == "opensensor:scales")
      out.scales = m->value;
    else if (m->key == "opensensor:primary")
      out.primary = m->value;
    else if (m->key == "item_assets")
      item_assets = m->value;
    else if (m->key == "links")
      links = m->value;
  }
  if (!non_empty_array(out.keywords) || !non_empty_array(out.instruments) ||
      number_end(out.interval, 0) != out.interval.size() || !is_array(links))
    return Fail(CollectionError::BadTemplate);
  if (!out.scales.empty() && !is_object(out.scales))
    return Fail(CollectionError::BadTemplate);
  if (!out.primary.empty()) {
    const auto name = plain_string(out.primary);
    if (!name)
      return Fail(CollectionError::BadTemplate);
    out.primary = *name;
  }
  if (!is_object(item_assets))
    return Fail(CollectionError::BadTemplate);
  out.data = member(item_assets, "data").value_or("");
  if (!is_object(out.data))
    return Fail(CollectionError::BadTemplate);
  out.columns = member(out.data, "table:columns").value_or("");
  if (!non_empty_array(out.columns))
    return Fail(CollectionError::BadTemplate);
  for (Walk walk(out.columns); const auto column = walk.next();) {
    if (!valid_column(column->value))
      return Fail(CollectionError::BadTemplate);
  }
  const auto dictionary = dictionary_link(links);
  if (!dictionary)
    return Fail(CollectionError::BadTemplate);
  out.dictionary = *dictionary;
  return out;
}

std::string_view column_name(std::string_view column) {
  return plain_string(member(column, "name").value_or("")).value_or("");
}

bool has_column(const Template &t, std::string_view name) {
  for (Walk walk(t.columns); const auto column = walk.next();) {
    if (column_name(column->value) == name)
      return true;
  }
  return false;
}

// ---- the owner ----

// The display hints PROFILE.md lets a Collection change, the HINTS of
// check-profile.mjs.
constexpr std::array<std::string_view, 7> kHintKeys = {
    "title",
    "description",
    "opensensor:title_i18n",
    "opensensor:description_i18n",
    "opensensor:decimals",
    "opensensor:group",
    kScaleKey,
};
// STAC provider roles.
constexpr std::array<std::string_view, 4> kRoles = {"licensor", "producer",
                                                    "processor", "host"};

const ColumnHint *find_hint(std::span<const ColumnHint> hints,
                            std::string_view column, std::string_view key) {
  const auto found = std::ranges::find_if(hints, [&](const ColumnHint &hint) {
    return hint.column == column && hint.key == key;
  });
  return found == hints.end() ? nullptr : &*found;
}

const Scale *find_scale(std::span<const Scale> scales, std::string_view id) {
  const auto found = std::ranges::find(scales, id, &Scale::id);
  return found == scales.end() ? nullptr : &*found;
}

// The scale a merged column names, the owner hint over the template.
std::optional<std::string_view> scale_of(std::string_view column,
                                         std::span<const ColumnHint> hints) {
  if (const auto *hint = find_hint(hints, column_name(column), kScaleKey))
    return plain_string(one_value(hint->json));
  if (const auto scale = member(column, kScaleKey))
    return plain_string(*scale);
  return std::nullopt;
}

bool scale_used(const Template &t, std::span<const ColumnHint> hints,
                std::string_view id) {
  for (Walk walk(t.columns); const auto column = walk.next();) {
    if (scale_of(column->value, hints) == id)
      return true;
  }
  return false;
}

bool template_scale(const Template &t, std::string_view id) {
  return !t.scales.empty() && member(t.scales, id).has_value();
}

// canonical.mjs `owner.primary ?? template`. An empty owner primary is no
// owner primary, because owner config stores an unset string as empty and has
// no way to say "hide the template primary" (firmware rule, see AGENTS.md).
std::string_view primary_of(const Template &t, const Owner &owner) {
  return owner.primary.empty() ? t.primary : owner.primary;
}

bool uuid(std::string_view text) {
  if (text.size() != 36)
    return false;
  for (std::size_t i = 0; i < text.size(); ++i) {
    const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
    if (dash ? text[i] != '-' : !lower_hex(text[i]))
      return false;
  }
  return true;
}

bool printable(std::string_view text) {
  return std::ranges::all_of(text, [](char c) { return c > ' ' && c < 0x7f; });
}

// An absolute href, the scheme pattern of the profile catalogLink.
bool absolute_href(std::string_view href) {
  const auto colon = href.find(':');
  if (colon == std::string_view::npos || colon == 0 ||
      colon + 1 == href.size() || !printable(href))
    return false;
  const auto scheme = href.substr(0, colon);
  const auto letter = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
  };
  return letter(scheme[0]) && std::ranges::all_of(scheme, [&](char c) {
           return letter(c) || (c >= '0' && c <= '9') || c == '+' || c == '.' ||
                  c == '-';
         });
}

std::expected<void, CollectionError> check_providers(const Owner &owner) {
  bool producer = false;
  bool host = false;
  for (const auto &provider : owner.providers) {
    if (provider.name.empty())
      return Fail(CollectionError::BadProvider);
    for (const auto role : provider.roles) {
      if (std::ranges::find(kRoles, role) == kRoles.end())
        return Fail(CollectionError::BadProvider);
      producer = producer || role == "producer";
      host = host || role == "host";
    }
  }
  if (!producer)
    return Fail(CollectionError::NoProducer);
  if (!host)
    return Fail(CollectionError::NoHost);
  return {};
}

std::expected<void, CollectionError> check_hints(const Template &t,
                                                 const Owner &owner) {
  const auto hints = owner.columns;
  for (std::size_t i = 0; i < hints.size(); ++i) {
    const auto &hint = hints[i];
    const auto value = one_value(hint.json);
    if (std::ranges::find(kHintKeys, hint.key) == kHintKeys.end() ||
        value.empty() || !unique_keys(value) || !has_column(t, hint.column) ||
        find_hint(hints.first(i), hint.column, hint.key) != nullptr)
      return Fail(CollectionError::BadHint);
    if (hint.key == kScaleKey && plain_string(value).value_or("").empty())
      return Fail(CollectionError::BadHint);
  }
  for (std::size_t i = 0; i < owner.scales.size(); ++i) {
    const auto &scale = owner.scales[i];
    const auto value = one_value(scale.json);
    if (scale.id.empty() || !is_object(value) || !unique_keys(value) ||
        find_scale(owner.scales.first(i), scale.id) != nullptr)
      return Fail(CollectionError::BadScale);
  }
  // PROFILE.md, every scale a column names is in opensensor:scales.
  for (Walk walk(t.columns); const auto column = walk.next();) {
    const auto id = scale_of(column->value, hints);
    if (id && !find_scale(owner.scales, *id) && !template_scale(t, *id))
      return Fail(CollectionError::UnknownScale);
  }
  const auto primary = primary_of(t, owner);
  if (!primary.empty() && !has_column(t, primary))
    return Fail(CollectionError::BadPrimary);
  return {};
}

// What check_all() read, so write_collection() reads nothing twice.
struct Checked {
  Template t;
  Extent extent;
};

std::expected<Checked, CollectionError> check_all(const CollectionInputs &in) {
  if (!uuid(in.thing))
    return Fail(CollectionError::BadThing);
  if (!absolute_href(in.template_href) || in.template_sha256.size() != 64 ||
      !std::ranges::all_of(in.template_sha256, lower_hex))
    return Fail(CollectionError::BadTemplateLink);
  const auto extent = extent_of(in.files);
  if (!extent)
    return Fail(extent.error());
  const auto t = read_template(in.template_json);
  if (!t)
    return Fail(t.error());
  const auto &owner = in.owner;
  if (owner.description.empty())
    return Fail(CollectionError::BadOwner);
  if (const auto providers = check_providers(owner); !providers)
    return Fail(providers.error());
  if (!owner.contacts.empty()) {
    const auto contacts = one_value(owner.contacts);
    if (!is_array(contacts) || !unique_keys(contacts))
      return Fail(CollectionError::BadContacts);
  }
  if (owner.prefix.empty() || owner.prefix.size() > kMaxPrefixBytes ||
      !printable(owner.prefix) || owner.prefix.front() == '/' ||
      owner.prefix.back() == '/')
    return Fail(CollectionError::BadPrefix);
  if (!owner.glob_scheme.empty() && owner.glob_scheme != "s3" &&
      owner.glob_scheme != "gs" && owner.glob_scheme != "az")
    return Fail(CollectionError::BadPrefix);
  if (const auto hints = check_hints(*t, owner); !hints)
    return Fail(hints.error());
  return Checked{.t = *t, .extent = *extent};
}

// ---- writing ----

CollectionError json_error(json::Error error) {
  switch (error) {
  case json::Error::Overflow:
    return CollectionError::JsonOverflow;
  case json::Error::NotFinite:
    return CollectionError::JsonNotFinite;
  case json::Error::Structure:
    return CollectionError::JsonStructure;
  case json::Error::Sink:
    return CollectionError::JsonSink;
  }
  return CollectionError::JsonStructure;
}

// Writes one checked JSON value token by token, so the Collection is
// compact whatever the spacing of the template or owner text. Strings and
// numbers keep their exact text, and keys have no escape (value_end()).
void copy(json::Writer &json, std::string_view value) {
  std::uint32_t objects = 0; // bit d is set when depth d is an object
  std::size_t depth = 0;
  bool want_key = false;
  for (std::size_t i = 0; i < value.size();) {
    const char c = value[i];
    if (blank(c) || c == ':') {
      ++i;
      continue;
    }
    if (c == ',') {
      want_key = ((objects >> (depth - 1)) & 1U) != 0;
      ++i;
      continue;
    }
    if (c == '{' || c == '[') {
      if (c == '{') {
        json.begin_object();
        objects |= 1U << depth;
      } else {
        json.begin_array();
        objects &= ~(1U << depth);
      }
      ++depth;
      want_key = c == '{';
      ++i;
      continue;
    }
    if (c == '}' || c == ']') {
      if (c == '}')
        json.end_object();
      else
        json.end_array();
      --depth;
      want_key = false;
      ++i;
      continue;
    }
    const auto end = scalar_end(value, i);
    const auto token = value.substr(i, end - i);
    if (want_key)
      json.key(token.substr(1, token.size() - 2));
    else
      json.raw_value(token);
    want_key = false;
    i = end;
  }
}

void member_copy(json::Writer &json, std::string_view key,
                 std::string_view value) {
  json.key(key);
  copy(json, value);
}

// canonical.mjs buildCollection partition:keys.
struct PartitionKey {
  std::string_view name;
  std::string_view description;
};
constexpr std::array<PartitionKey, 3> kPartitionKeys = {{
    {.name = "year",
     .description = "UTC year of the file window, zero padded on disk"},
    {.name = "month",
     .description = "UTC month of the file window, zero padded on disk"},
    {.name = "day",
     .description = "UTC day of the file window, zero padded on disk"},
}};

// Joins parts into a fixed buffer. The caller sizes it for the longest
// inputs check_all() allows.
template <std::size_t N> class Text {
public:
  Text &operator<<(std::string_view part) {
    const auto room = std::min(part.size(), N - used_);
    std::ranges::copy(part.substr(0, room), bytes_.begin() + used_);
    used_ += room;
    return *this;
  }
  [[nodiscard]] std::string_view view() const { return {bytes_.data(), used_}; }

private:
  std::array<char, N> bytes_{};
  std::size_t used_ = 0;
};

void write_providers(json::Writer &json, const Owner &owner) {
  json.open_array("providers");
  for (const auto &provider : owner.providers) {
    json.begin_object();
    json.text("name", provider.name);
    if (!provider.description.empty())
      json.text("description", provider.description);
    // canonical.mjs passes a provider through, so one with no roles has no
    // roles member. An empty list and no list are the same input here.
    if (!provider.roles.empty()) {
      json.open_array("roles");
      for (const auto role : provider.roles)
        json.string_value(role);
      json.close_array();
    }
    if (!provider.url.empty())
      json.text("url", provider.url);
    json.end_object();
  }
  json.close_array();
}

void write_extent(json::Writer &json, const Extent &extent,
                  std::string_view start) {
  json.open("extent");
  json.open("spatial");
  json.open_array("bbox");
  json.begin_array();
  for (const double value : extent.bbox)
    json.real_value(value);
  json.end_array();
  json.close_array();
  json.close();
  json.open("temporal");
  json.open_array("interval");
  json.begin_array();
  json.string_value(start);
  json.null_value(); // open, the Thing still publishes
  json.end_array();
  json.close_array();
  json.close();
  json.close();
}

// canonical.mjs `{ ...known }` filtered to the scales a column uses. The
// template order first with the owner value where both define an id, then
// the owner ids the template lacks.
void write_scales(json::Writer &json, const Template &t, const Owner &owner) {
  bool any = false;
  for (Walk walk(t.columns); const auto column = walk.next();)
    any = any || scale_of(column->value, owner.columns).has_value();
  if (!any)
    return;
  json.open("opensensor:scales");
  if (!t.scales.empty()) {
    for (Walk walk(t.scales); const auto scale = walk.next();) {
      if (!scale_used(t, owner.columns, scale->key))
        continue;
      const auto *own = find_scale(owner.scales, scale->key);
      member_copy(json, scale->key, own ? own->json : scale->value);
    }
  }
  for (const auto &scale : owner.scales) {
    if (scale_used(t, owner.columns, scale.id) && !template_scale(t, scale.id))
      member_copy(json, scale.id, scale.json);
  }
  json.close();
}

// canonical.mjs `{ ...column, ...owner.columns[column.name] }` per template
// column, in template order. An owner hint replaces a template member in
// place, and the hints the template lacks follow in owner order.
void write_columns(json::Writer &json, const Template &t, const Owner &owner) {
  json.open_array("table:columns");
  for (Walk walk(t.columns); const auto column = walk.next();) {
    const auto name = column_name(column->value);
    json.begin_object();
    for (Walk members(column->value); const auto m = members.next();) {
      const auto *hint = find_hint(owner.columns, name, m->key);
      member_copy(json, m->key, hint ? hint->json : m->value);
    }
    for (const auto &hint : owner.columns) {
      if (hint.column == name && !member(column->value, hint.key))
        member_copy(json, hint.key, hint.json);
    }
    json.end_object();
  }
  json.close_array();
}

void write_item_assets(json::Writer &json, const Template &t,
                       const Owner &owner) {
  json.open("item_assets");
  json.open("data");
  for (Walk walk(t.data); const auto m = walk.next();) {
    if (m->key == "table:columns")
      write_columns(json, t, owner);
    else
      member_copy(json, m->key, m->value);
  }
  json.close();
  json.close();
}

void write_links(json::Writer &json, const Template &t,
                 const CollectionInputs &in) {
  const auto link = [&json](std::string_view rel, std::string_view href,
                            std::string_view type) {
    json.begin_object();
    json.text("rel", rel);
    json.text("href", href);
    json.text("type", type);
  };
  json.open_array("links");
  link("root", "../catalog.json", "application/json");
  json.end_object();
  link("parent", "../catalog.json", "application/json");
  json.end_object();
  copy(json, t.dictionary);
  link("describedby", in.template_href, "application/json");
  json.text("title", "Board template");
  Text<68> checksum;
  checksum << "1220" << in.template_sha256;
  json.text("file:checksum", checksum.view());
  json.end_object();
  link("license", "https://creativecommons.org/licenses/by/4.0/", "text/html");
  json.text("title", "CC BY 4.0");
  json.end_object();
  json.close_array();
}

} // namespace

std::expected<void, CollectionError>
check_collection(const CollectionInputs &inputs) {
  if (const auto t = check_all(inputs); !t)
    return Fail(t.error());
  return {};
}

std::expected<std::size_t, CollectionError>
write_collection(const CollectionInputs &in, std::span<char> staging,
                 json::Sink sink, std::size_t limit) {
  const auto checked = check_all(in);
  if (!checked)
    return Fail(checked.error());
  const auto &t = checked->t;
  std::array<char, kTimeBytes> start{};
  const auto start_length = rfc3339(start, checked->extent.start_us);
  if (!start_length)
    return Fail(CollectionError::TimeRange);
  const auto &owner = in.owner;

  json::Writer json(staging, sink, limit);
  json.begin();
  json.text("type", "Collection");
  json.text("stac_version", kStacVersion);
  json.open_array("stac_extensions");
  for (const auto extension :
       {kTableExtension, kCfExtension, kClassificationExtension, kFileExtension,
        kPartitionExtension})
    json.string_value(extension);
  if (!owner.contacts.empty())
    json.string_value(kContactsExtension);
  json.string_value(kOpensensorExtension);
  json.string_value(kProfileSchema);
  json.close_array();
  json.text("id", in.thing);
  // canonical.mjs writes an empty title as "". Here empty is unset, as in
  // owner config, and a reader then falls back to the template title
  // (PROFILE.md Thing name), which an empty title would hide.
  if (!owner.title.empty())
    json.text("title", owner.title);
  json.text("description", owner.description);
  json.text("license", "CC-BY-4.0");
  member_copy(json, "keywords", t.keywords);
  member_copy(json, "instruments", t.instruments);
  write_providers(json, owner);
  if (!owner.contacts.empty())
    member_copy(json, "contacts", owner.contacts);
  write_extent(json, checked->extent, {start.data(), *start_length});
  member_copy(json, "opensensor:sample_interval_s", t.interval);
  json.text("opensensor:mobility", mobility_name(in.mobility));
  if (const auto primary = primary_of(t, owner); !primary.empty())
    json.text("opensensor:primary", primary);
  json.text("partition:scheme", "hive");
  json.text("partition:strategy", "temporal");
  json.open_array("partition:keys");
  for (const auto &key : kPartitionKeys) {
    json.begin_object();
    json.text("name", key.name);
    json.text("type", "int32");
    json.text("description", key.description);
    json.end_object();
  }
  json.close_array();
  Text<kMaxPrefixBytes + 96> glob;
  glob << (owner.glob_scheme.empty() ? "s3" : owner.glob_scheme) << "://"
       << owner.prefix << "/thing=" << in.thing
       << "/year=*/month=*/day=*/*.parquet";
  json.text("partition:glob", glob.view());
  write_scales(json, t, owner);
  write_item_assets(json, t, owner);
  write_links(json, t, in);
  json.end_object();
  const auto length = json.finish();
  if (!length)
    return Fail(json_error(length.error()));
  return *length;
}

} // namespace opensensor::stac
