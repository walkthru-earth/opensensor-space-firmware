#include "os_upload_target.h"

#include "os_crc32.h"

#include "os_upload_sts.h"
#include "os_upload_text.h"

#include <algorithm>
#include <array>

namespace opensensor::upload {
namespace {

constexpr std::string_view kHttps = "https://";
constexpr std::string_view kHttp = "http://";

bool lower_alnum(char c) { return text::is_lower(c) || text::is_digit(c); }

// One DNS label, 1 to 63 of [a-z0-9-], no hyphen at either end.
bool label_ok(std::string_view label) {
  return !label.empty() && label.size() <= 63 && label.front() != '-' &&
         label.back() != '-' && std::ranges::all_of(label, [](char c) {
           return lower_alnum(c) || c == '-';
         });
}

bool dns_name_ok(std::string_view host) {
  if (host.empty() || host.size() > kMaxHost)
    return false;
  std::size_t start = 0;
  while (true) {
    const std::size_t dot = host.find('.', start);
    const std::string_view label = host.substr(
        start,
        dot == std::string_view::npos ? std::string_view::npos : dot - start);
    if (!label_ok(label))
      return false;
    if (dot == std::string_view::npos)
      return true;
    start = dot + 1;
  }
}

bool all_digits_and_dots(std::string_view s) {
  return std::ranges::all_of(
      s, [](char c) { return text::is_digit(c) || c == '.'; });
}

// The value of one octet, or -1.
int octet(std::string_view s) {
  if (s.empty() || s.size() > 3 || (s.size() > 1 && s.front() == '0'))
    return -1;
  const std::int64_t v = text::parse_digits(s);
  return v < 0 || v > 255 ? -1 : static_cast<int>(v);
}

// The four octets of an IPv4 literal, or nothing.
std::expected<std::array<int, 4>, TargetError> octets(std::string_view host) {
  std::array<int, 4> out{};
  std::size_t start = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    const std::size_t dot = host.find('.', start);
    if ((i < 3) == (dot == std::string_view::npos))
      return std::unexpected(TargetError::BadEndpoint);
    const std::string_view part = host.substr(
        start,
        dot == std::string_view::npos ? std::string_view::npos : dot - start);
    out[i] = octet(part);
    if (out[i] < 0)
      return std::unexpected(TargetError::BadEndpoint);
    start = dot + 1;
  }
  return out;
}

} // namespace

bool region_ok(std::string_view region) {
  return !region.empty() && region.size() <= kMaxRegion &&
         std::ranges::all_of(region,
                             [](char c) { return lower_alnum(c) || c == '-'; });
}

bool product_ok(std::string_view s) {
  return !s.empty() && s.size() <= kMaxProduct && lower_alnum(s.front()) &&
         lower_alnum(s.back()) && std::ranges::all_of(s, [](char c) {
           return lower_alnum(c) || c == '-';
         });
}

bool sc_account_ok(std::string_view s) {
  return s.size() >= kMinScAccount && s.size() <= kMaxScAccount &&
         product_ok(s) && s.find("--") == std::string_view::npos;
}

bool azure_account_ok(std::string_view s) {
  return s.size() >= kMinAzureAccount && s.size() <= kMaxAzureAccount &&
         std::ranges::all_of(s, lower_alnum);
}

// The '/' separated segment rule of target_prefix_ok and key_root_ok.
static bool segments_ok(std::string_view prefix) {
  // Every segment is an alphanumeric then [A-Za-z0-9._-], so no empty
  // segment, no slash at either end and no "." or ".." segment.
  bool segment_start = true;
  for (const char c : prefix) {
    if (c == '/') {
      if (segment_start)
        return false;
      segment_start = true;
    } else if (segment_start) {
      if (!text::is_alnum(c))
        return false;
      segment_start = false;
    } else if (!text::is_alnum(c) && c != '.' && c != '_' && c != '-') {
      return false;
    }
  }
  return !segment_start;
}

// "s3.<region>.amazonaws.com", the Aws host before any bucket label.
static void put_aws_host(text::Writer &w, std::string_view region) {
  w.put("s3.");
  w.put(region);
  w.put(".amazonaws.com");
}

// up.s3.bucket and the profile bucket rule (canonical.mjs BUCKET), 3 to 63
// of [a-z0-9.-] with alphanumeric ends, and never ".." or an IPv4 literal.
static bool bucket_ok(std::string_view b) {
  return b.size() >= 3 && b.size() <= kMaxBucket && lower_alnum(b.front()) &&
         lower_alnum(b.back()) && b.find("..") == std::string_view::npos &&
         !ipv4_literal(b) && std::ranges::all_of(b, [](char c) {
           return lower_alnum(c) || c == '-' || c == '.';
         });
}

bool s3_bucket_ok(std::string_view b, S3Flavor flavor) {
  if (!bucket_ok(b))
    return false;
  if (flavor == S3Flavor::Aws) {
    for (const std::string_view p : {"xn--", "sthree-", "amzn-s3-demo-"})
      if (b.starts_with(p))
        return false;
    for (const std::string_view s :
         {"-s3alias", "--ol-s3", ".mrap", "--x-s3", "--table-s3"})
      if (b.ends_with(s))
        return false;
  }
  if (flavor == S3Flavor::Gcs &&
      (b.starts_with("goog") || b.find("google") != std::string_view::npos))
    return false;
  return true;
}

bool container_ok(std::string_view c) {
  return c.size() >= 3 && c.size() <= kMaxBucket && lower_alnum(c.front()) &&
         lower_alnum(c.back()) && c.find("--") == std::string_view::npos &&
         std::ranges::all_of(c,
                             [](char x) { return lower_alnum(x) || x == '-'; });
}

namespace {

bool key_char(char c) {
  return text::is_alnum(c) || c == '.' || c == '_' || c == '=' || c == '-';
}

bool url_path_ok(std::string_view path) {
  if (path.empty())
    return true;
  return path.front() == '/' && path.back() != '/' &&
         path.find("//") == std::string_view::npos &&
         path.find("..") == std::string_view::npos &&
         std::ranges::all_of(
             path, [](char c) { return key_char(c) || c == '/' || c == '~'; });
}

bool public_url_ok(std::string_view url) {
  if (url.empty())
    return true;
  if (url.size() > kMaxPublicUrlBase || !url.starts_with(kHttps))
    return false;
  const std::size_t slash = url.find('/', kHttps.size());
  const auto endpoint = parse_endpoint(url.substr(0, slash));
  return endpoint.has_value() &&
         url_path_ok(slash == std::string_view::npos ? std::string_view{}
                                                     : url.substr(slash));
}

bool backblaze(std::string_view host) {
  return host == "backblazeb2.com" || host.ends_with(".backblazeb2.com");
}

Precondition resolve_precondition(const ResolvedTarget &t,
                                  CreateOnlyMode mode) {
  const bool gcs = t.kind == TargetKind::S3 && t.flavor == S3Flavor::Gcs;
  switch (mode) {
  case CreateOnlyMode::Off:
    return Precondition::None;
  case CreateOnlyMode::Header:
    return gcs ? Precondition::GenerationMatchZero : Precondition::IfNoneMatch;
  case CreateOnlyMode::Auto:
    if (gcs)
      return Precondition::GenerationMatchZero;
    // B2 answered If-None-Match with 400 in July 2025. Garage ignores it,
    // so sending it there is harmless, and its host is the owner's own.
    if (t.kind == TargetKind::S3 && t.flavor == S3Flavor::Generic &&
        backblaze(t.endpoint.host))
      return Precondition::None;
    return Precondition::IfNoneMatch;
  }
  return Precondition::IfNoneMatch;
}

// Writes "YYYY-MM-DDThh:mm:ssZ" for the Azure se forms, or fails.
std::expected<std::int64_t, TargetError> sas_time(std::string_view raw) {
  std::array<char, kMaxExpiration + 8> buf{};
  text::Writer w(buf);
  for (std::size_t i = 0; i < raw.size(); ++i) {
    if (raw[i] == '%') {
      const std::string_view code = raw.substr(i + 1, 2);
      if (code != "3A" && code != "3a")
        return std::unexpected(TargetError::BadSas);
      w.put(':');
      i += 2;
    } else {
      w.put(raw[i]);
    }
  }
  if (!w.ok())
    return std::unexpected(TargetError::BadSas);
  const std::string_view t = w.view();
  std::array<char, kMaxExpiration + 8> full{};
  text::Writer f(full);
  if (t.size() == 10) {
    // YYYY-MM-DD
    f.put(t);
    f.put("T00:00:00Z");
  } else if (t.size() == 17 && t.back() == 'Z') {
    // YYYY-MM-DDThh:mmZ
    f.put(t.substr(0, 16));
    f.put(":00Z");
  } else if (t.size() == 20 && t.back() == 'Z') {
    // YYYY-MM-DDThh:mm:ssZ
    f.put(t);
  } else {
    return std::unexpected(TargetError::BadSas);
  }
  if (!f.ok())
    return std::unexpected(TargetError::BadSas);
  const auto seconds = parse_iso8601(f.view());
  if (!seconds)
    return std::unexpected(TargetError::BadSas);
  return *seconds;
}

} // namespace

bool sends_content_md5(const ResolvedTarget &target) {
  return target.kind != TargetKind::SourceCoop &&
         !(target.kind == TargetKind::S3 &&
           target.flavor == S3Flavor::Generic &&
           backblaze(target.endpoint.host));
}

bool ipv4_literal(std::string_view host) { return octets(host).has_value(); }

bool rfc1918_ipv4(std::string_view host) {
  const auto o = octets(host);
  if (!o)
    return false;
  const auto &a = *o;
  return a[0] == 10 || (a[0] == 172 && a[1] >= 16 && a[1] <= 31) ||
         (a[0] == 192 && a[1] == 168);
}

bool http_allowed(Scheme scheme, std::string_view host) {
  return scheme == Scheme::Https || rfc1918_ipv4(host);
}

std::expected<Endpoint, TargetError> parse_endpoint(std::string_view url) {
  const auto bad = std::unexpected(TargetError::BadEndpoint);
  if (url.size() > kMaxEndpoint)
    return bad;
  Endpoint e;
  std::string_view rest = url;
  if (rest.starts_with(kHttps)) {
    e.scheme = Scheme::Https;
    rest.remove_prefix(kHttps.size());
  } else if (rest.starts_with(kHttp)) {
    e.scheme = Scheme::Http;
    rest.remove_prefix(kHttp.size());
  } else {
    return bad;
  }
  // No path, query, fragment, user info or IPv6 brackets.
  if (rest.find_first_of("/?#@[]\\") != std::string_view::npos)
    return bad;
  const std::size_t colon = rest.find(':');
  std::string_view host = rest.substr(0, colon);
  if (colon != std::string_view::npos) {
    const std::string_view port = rest.substr(colon + 1);
    if (port.empty() || port.size() > 5 || port.front() == '0')
      return bad;
    const std::int64_t value = text::parse_digits(port);
    if (value < 1 || value > 65535)
      return bad;
    e.port = static_cast<std::uint16_t>(value);
  }
  // A numeric host must be a whole IPv4 literal, never "10.1" or "999.1.1.1".
  if (all_digits_and_dots(host) ? !ipv4_literal(host) : !dns_name_ok(host))
    return bad;
  if ((e.scheme == Scheme::Https && e.port == 443) ||
      (e.scheme == Scheme::Http && e.port == 80))
    e.port = 0;
  e.host = host;
  return e;
}

bool public_endpoint_ok(std::string_view url) {
  const auto e = parse_endpoint(url);
  if (!e || url.size() > kMaxPublicEndpoint || e->scheme != Scheme::Https)
    return false;
  // parse_endpoint reads a written 443 as port 0.
  if (e->port == 0 && url.size() != kHttps.size() + e->host.size())
    return false;
  const std::size_t dot = e->host.rfind('.');
  return dot != std::string_view::npos && text::is_lower(e->host[dot + 1]);
}

bool reads_at_source_coop(std::string_view public_endpoint,
                          const Endpoint &endpoint) {
  if (!public_endpoint.empty())
    return public_endpoint == kSourceCoopUrl;
  return endpoint.scheme == Scheme::Https && endpoint.port == 0 &&
         endpoint.host == kSourceCoopHost;
}

bool target_prefix_ok(std::string_view prefix) {
  return prefix.empty() ||
         (prefix.size() <= kMaxTargetPrefix && segments_ok(prefix));
}

bool key_root_ok(std::string_view root) {
  return root.empty() || (root.size() <= kMaxKeyRoot && segments_ok(root));
}

std::expected<ResolvedTarget, TargetError>
validate_target(const Target &target) {
  ResolvedTarget r;
  r.kind = target.kind;
  r.flavor = target.flavor;
  r.style = target.style;
  r.bucket = target.bucket;
  r.product = target.product;
  r.account = target.account;
  r.prefix = target.prefix;
  r.public_url_base = target.public_url_base;
  r.public_endpoint = target.public_endpoint;
  if (!target_prefix_ok(target.prefix))
    return std::unexpected(TargetError::BadPrefix);
  if (!public_url_ok(target.public_url_base))
    return std::unexpected(TargetError::BadPublicUrl);
  const bool generic =
      target.kind == TargetKind::S3 && target.flavor == S3Flavor::Generic;
  // up.endpoint and up.s3.http_lan belong to Generic alone. Every other
  // host is fixed, so an endpoint there could only send the key or the SAS
  // somewhere else.
  if (!generic && !target.endpoint.empty())
    return std::unexpected(TargetError::FixedEndpoint);
  if (!target.public_endpoint.empty() &&
      (!generic || !public_endpoint_ok(target.public_endpoint)))
    return std::unexpected(TargetError::BadPublicEndpoint);
  if (!generic && target.allow_http_lan)
    return std::unexpected(TargetError::HttpRefused);
  if (target.kind != TargetKind::S3 && target.flavor != S3Flavor::Generic)
    return std::unexpected(TargetError::BadFlavor);
  if (target.kind != TargetKind::SourceCoop && !target.product.empty())
    return std::unexpected(TargetError::BadProduct);
  if (target.kind != TargetKind::AzureSas && !target.account.empty())
    return std::unexpected(TargetError::BadAccount);
  r.endpoint = {.scheme = Scheme::Https, .host = {}, .port = 0};

  switch (target.kind) {
  case TargetKind::SourceCoop:
    if (!target.region.empty())
      return std::unexpected(TargetError::BadRegion);
    r.region = kSourceCoopRegion;
    if (!sc_account_ok(target.bucket))
      return std::unexpected(TargetError::BadBucket);
    // Grants are per product, so every key starts with one.
    if (!product_ok(target.product))
      return std::unexpected(TargetError::BadProduct);
    if (target.style != AddressStyle::Path)
      return std::unexpected(TargetError::BadStyle);
    break;
  case TargetKind::AzureSas:
    if (!target.region.empty())
      return std::unexpected(TargetError::BadRegion);
    // The Collection names the account in its ms-azure scheme.
    if (!azure_account_ok(target.account))
      return std::unexpected(TargetError::BadAccount);
    if (!container_ok(target.bucket))
      return std::unexpected(TargetError::BadBucket);
    if (target.style != AddressStyle::Path)
      return std::unexpected(TargetError::BadStyle);
    break;
  case TargetKind::S3: {
    if (generic) {
      if (target.endpoint.empty())
        return std::unexpected(TargetError::FixedEndpoint);
      const auto e = parse_endpoint(target.endpoint);
      if (!e)
        return std::unexpected(e.error());
      r.endpoint = *e;
      if (target.prefix.empty() &&
          reads_at_source_coop(target.public_endpoint, r.endpoint))
        return std::unexpected(TargetError::BadPrefix);
    }
    if (r.endpoint.scheme == Scheme::Http &&
        (!target.allow_http_lan || !rfc1918_ipv4(r.endpoint.host)))
      return std::unexpected(TargetError::HttpRefused);
    if (target.region.empty())
      r.region = target.flavor == S3Flavor::Gcs ? kGcsRegion : kDefaultRegion;
    else if (region_ok(target.region))
      r.region = target.region;
    else
      return std::unexpected(TargetError::BadRegion);
    if (!s3_bucket_ok(target.bucket, target.flavor))
      return std::unexpected(TargetError::BadBucket);
    if (target.style == AddressStyle::VirtualHost) {
      // GCS is always path style (the up.s3.style row).
      if (target.flavor == S3Flavor::Gcs ||
          target.bucket.find('.') != std::string_view::npos ||
          ipv4_literal(r.endpoint.host))
        return std::unexpected(TargetError::BadStyle);
      std::array<char, kMaxHost> host{};
      if (!connect_host(r, host))
        return std::unexpected(TargetError::BadStyle);
    }
    break;
  }
  }
  r.precondition = resolve_precondition(r, target.create_only);
  return r;
}

std::expected<std::size_t, TargetError>
connect_host(const ResolvedTarget &target, std::span<char> out) {
  text::Writer w(out.size() > kMaxHost ? out.first(kMaxHost) : out);
  if (target.style == AddressStyle::VirtualHost) {
    w.put(target.bucket);
    w.put('.');
  }
  switch (target.kind) {
  case TargetKind::SourceCoop:
    w.put(kSourceCoopHost);
    break;
  case TargetKind::AzureSas:
    w.put(target.account);
    w.put(kAzureBlobSuffix);
    break;
  case TargetKind::S3:
    if (target.flavor == S3Flavor::Aws)
      put_aws_host(w, target.region);
    else if (target.flavor == S3Flavor::Gcs)
      w.put(kGcsHost);
    else
      w.put(target.endpoint.host);
    break;
  }
  if (!w.ok())
    return std::unexpected(TargetError::Overflow);
  return w.size();
}

std::expected<std::size_t, TargetError> key_root(const ResolvedTarget &target,
                                                 std::span<char> out) {
  text::Writer w(out.size() > kMaxKeyRoot ? out.first(kMaxKeyRoot) : out);
  if (target.kind == TargetKind::SourceCoop) {
    w.put(target.product);
    if (!target.prefix.empty())
      w.put('/');
  }
  w.put(target.prefix);
  if (!w.ok())
    return std::unexpected(TargetError::Overflow);
  return w.size();
}

std::expected<GlobLocation, TargetError>
glob_location(const ResolvedTarget &target, const Destination &dest,
              std::span<char> out) {
  const std::span<char> bounded =
      out.size() > kMaxGlobLocation ? out.first(kMaxGlobLocation) : out;
  text::Writer w(bounded);
  std::string_view scheme = "s3";
  if (target.kind == TargetKind::AzureSas)
    scheme = "az";
  else if (target.kind == TargetKind::S3 && target.flavor == S3Flavor::Gcs)
    scheme = "gs";
  w.put(target.bucket);
  w.put('/');
  const std::size_t head = w.size();
  if (!w.ok() || head >= bounded.size())
    return std::unexpected(TargetError::Overflow);
  std::array<char, kMaxKeyRoot> root{};
  const auto root_size = key_root(target, root);
  if (!root_size)
    return std::unexpected(root_size.error());
  const auto folder = tree_root(dest, std::string_view(root.data(), *root_size),
                                bounded.subspan(head));
  if (!folder)
    return std::unexpected(folder.error() == KeyError::Overflow
                               ? TargetError::Overflow
                               : TargetError::BadPrefix);
  // A Root tree with no prefix is the bucket alone, as canonical.mjs
  // targetOf drops an empty path segment. A trailing '/' is a BadPrefix.
  if (*folder == 0)
    return GlobLocation{.scheme = scheme, .size = head - 1};
  return GlobLocation{.scheme = scheme, .size = head + *folder};
}

std::expected<std::size_t, TargetError>
object_href(const ResolvedTarget &target, std::string_view key,
            std::span<char> out) {
  if (key.empty() || key.front() == '/' ||
      !std::ranges::all_of(key, [](char c) { return key_char(c) || c == '/'; }))
    return std::unexpected(TargetError::BadPrefix);
  text::Writer w(out);
  if (!target.public_url_base.empty()) {
    w.put(target.public_url_base);
  } else {
    switch (target.kind) {
    case TargetKind::SourceCoop:
      w.put("s3://");
      w.put(target.bucket);
      break;
    case TargetKind::AzureSas:
      w.put(kHttps);
      w.put(target.account);
      w.put(kAzureBlobSuffix);
      w.put('/');
      w.put(target.bucket);
      break;
    case TargetKind::S3:
      w.put(target.flavor == S3Flavor::Gcs ? "gs://" : "s3://");
      w.put(target.bucket);
      break;
    }
  }
  w.put('/');
  w.put(key);
  if (!w.ok())
    return std::unexpected(TargetError::Overflow);
  return w.size();
}

std::string_view storage_scheme_type(const ResolvedTarget &target) {
  switch (target.kind) {
  case TargetKind::SourceCoop:
    return "custom-s3";
  case TargetKind::AzureSas:
    return "ms-azure";
  case TargetKind::S3:
    if (target.flavor == S3Flavor::Aws)
      return "aws-s3";
    return target.flavor == S3Flavor::Gcs ? std::string_view{} : "custom-s3";
  }
  return {};
}

std::expected<std::size_t, TargetError>
storage_platform(const ResolvedTarget &target, std::span<char> out) {
  text::Writer w(out);
  switch (target.kind) {
  case TargetKind::SourceCoop:
    w.put(kSourceCoopUrl);
    break;
  case TargetKind::AzureSas:
    w.put("https://{account}");
    w.put(kAzureBlobSuffix);
    break;
  case TargetKind::S3:
    if (target.flavor == S3Flavor::Gcs)
      return std::unexpected(TargetError::BadFlavor);
    if (target.flavor == S3Flavor::Aws) {
      w.put("https://{bucket}.s3.{region}.amazonaws.com");
      break;
    }
    if (!target.public_endpoint.empty()) {
      w.put(target.public_endpoint);
      break;
    }
    w.put(target.endpoint.scheme == Scheme::Http ? kHttp : kHttps);
    if (target.style == AddressStyle::VirtualHost)
      w.put("{bucket}.");
    w.put(target.endpoint.host);
    if (target.endpoint.port != 0) {
      w.put(':');
      w.put_uint(target.endpoint.port);
    }
    break;
  }
  if (!w.ok())
    return std::unexpected(TargetError::Overflow);
  return w.size();
}

std::string_view azure_account(const ResolvedTarget &target) {
  return target.kind == TargetKind::AzureSas ? target.account
                                             : std::string_view{};
}

std::expected<StorageFields, TargetError>
storage_fields(const ResolvedTarget &target, std::string_view region,
               std::span<char> platform) {
  StorageFields f{};
  f.type = storage_scheme_type(target);
  if (f.type.empty())
    return f;
  const auto size = storage_platform(target, platform);
  if (!size)
    return std::unexpected(size.error());
  f.platform = std::string_view(platform.data(), *size);
  switch (target.kind) {
  case TargetKind::SourceCoop:
    f.bucket = target.bucket;
    f.region = kSourceCoopRegion;
    f.title = "Source Cooperative";
    break;
  case TargetKind::AzureSas:
    f.account = target.account;
    f.container = target.bucket;
    f.title = "Azure Blob Storage";
    break;
  case TargetKind::S3:
    f.bucket = target.bucket;
    if (target.flavor == S3Flavor::Aws) {
      f.region = target.region;
      f.title = "Amazon S3";
    } else if (target.public_endpoint == kSourceCoopUrl) {
      // The region people read with, whatever region the upload signs for.
      f.region = kSourceCoopRegion;
      f.title = "Source Cooperative";
    } else {
      f.region = region;
      f.title = "S3 compatible object storage";
    }
    break;
  }
  return f;
}

std::expected<SasInfo, TargetError> validate_sas(std::string_view sas,
                                                 std::int64_t now_utc_s) {
  const auto bad = std::unexpected(TargetError::BadSas);
  if (sas.empty() || sas.size() > kMaxSas)
    return bad;
  // The contract set, so a base64 '+' or '/' in sig may come raw.
  if (!std::ranges::all_of(sas, [](char c) {
        return text::unreserved(c) || c == '%' || c == '&' || c == '=' ||
               c == '+' || c == '/' || c == ':';
      }))
    return bad;
  struct Field {
    std::string_view name;
    std::string_view value{};
    bool seen = false;
  };
  std::array<Field, 7> fields = {{{.name = "sv"},
                                  {.name = "sr"},
                                  {.name = "sig"},
                                  {.name = "si"},
                                  {.name = "sp"},
                                  {.name = "se"},
                                  {.name = "spr"}}};
  auto &[sv, sr, sig, si, sp, se, spr] = fields;
  // Names seen so far, to refuse any repeated one. A SAS holds at most
  // 512 / 4 pairs ("a=b&").
  std::array<std::string_view, kMaxSas / 4 + 1> names{};
  std::size_t name_count = 0;
  std::size_t start = 0;
  while (true) {
    const std::size_t amp = sas.find('&', start);
    const std::size_t end = amp == std::string_view::npos ? sas.size() : amp;
    const std::string_view pair = sas.substr(start, end - start);
    const std::size_t eq = pair.find('=');
    if (eq == 0 || eq == std::string_view::npos || eq + 1 == pair.size())
      return bad;
    const std::string_view name = pair.substr(0, eq);
    const std::string_view value = pair.substr(eq + 1);
    // An account SAS (ss, srt) or a user delegation SAS (skoid).
    if (name == "ss" || name == "srt" || name == "skoid")
      return bad;
    const std::span<const std::string_view> seen(names.data(), name_count);
    if (std::ranges::contains(seen, name) || name_count == names.size())
      return bad;
    names[name_count++] = name;
    for (Field &f : fields)
      if (f.name == name) {
        f.value = value;
        f.seen = true;
      }
    if (amp == std::string_view::npos)
      break;
    start = amp + 1;
  }
  if (!sv.seen || !sig.seen || sr.value != "c")
    return bad;
  if (spr.seen && spr.value != "https")
    return bad;
  // a, c and w in that order, with w. The Collection overwrites, so a SAS
  // without w could never upload it.
  if (sp.seen && sp.value != "w" && sp.value != "aw" && sp.value != "cw" &&
      sp.value != "acw")
    return bad;
  SasInfo info{.stored_policy = si.seen, .expires_utc_s = 0};
  if ((!sp.seen || !se.seen) && !si.seen)
    return bad;
  if (se.seen) {
    const auto expires = sas_time(se.value);
    if (!expires || (now_utc_s != 0 && *expires <= now_utc_s))
      return bad;
    info.expires_utc_s = *expires;
  }
  return info;
}

std::uint32_t ledger_id(const ResolvedTarget &target) {
  std::uint32_t state = crc::kCrc32Init;
  const auto feed = [&state](std::string_view bytes) {
    state = crc::crc32_update(
        state, std::span(reinterpret_cast<const std::uint8_t *>(bytes.data()),
                         bytes.size()));
    constexpr std::array<std::uint8_t, 1> kEnd{0};
    state = crc::crc32_update(state, kEnd);
  };
  const std::array<std::uint8_t, 5> head{
      static_cast<std::uint8_t>(target.kind),
      static_cast<std::uint8_t>(target.flavor),
      static_cast<std::uint8_t>(target.endpoint.scheme),
      static_cast<std::uint8_t>(target.endpoint.port & 0xffU),
      static_cast<std::uint8_t>(target.endpoint.port >> 8)};
  state = crc::crc32_update(state, head);
  feed(target.endpoint.host);
  feed(target.bucket);
  feed(target.product);
  feed(target.account);
  feed(target.prefix);
  return crc::crc32_finish(state);
}

} // namespace opensensor::upload
