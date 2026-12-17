#include "os_upload_target.h"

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

bool region_ok(std::string_view region) {
  return !region.empty() && region.size() <= kMaxRegion &&
         std::ranges::all_of(region,
                             [](char c) { return lower_alnum(c) || c == '-'; });
}

// The source.coop product rule, the same as the dev key slug.
bool slug_ok(std::string_view s) {
  return !s.empty() && s.size() <= 64 && s.front() != '-' && s.back() != '-' &&
         std::ranges::all_of(s,
                             [](char c) { return lower_alnum(c) || c == '-'; });
}

// The profile bucket rule (canonical.mjs BUCKET), 3 to 63 of [a-z0-9.-]
// with alphanumeric ends, and never ".." or an IPv4 literal. Every bucket
// and the source.coop account must pass it, since each is the glob bucket.
bool bucket_ok(std::string_view b) {
  return b.size() >= 3 && b.size() <= kMaxBucket && lower_alnum(b.front()) &&
         lower_alnum(b.back()) && b.find("..") == std::string_view::npos &&
         !ipv4_literal(b) && std::ranges::all_of(b, [](char c) {
           return lower_alnum(c) || c == '-' || c == '.';
         });
}

// The bucket rule plus the AWS general purpose and GCS name rules. GCS also
// allows '_' and dotted names up to 222 bytes, which the profile refuses.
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

// Azure container names, 3 to 63 of [a-z0-9-], alphanumeric ends, no "--".
bool container_ok(std::string_view c) {
  return c.size() >= 3 && c.size() <= kMaxBucket && lower_alnum(c.front()) &&
         lower_alnum(c.back()) && c.find("--") == std::string_view::npos &&
         std::ranges::all_of(c,
                             [](char x) { return lower_alnum(x) || x == '-'; });
}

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

void put_endpoint(text::Writer &w, const Endpoint &e) {
  w.put(e.scheme == Scheme::Http ? kHttp : kHttps);
  w.put(e.host);
  if (e.port != 0) {
    w.put(':');
    w.put_uint(e.port);
  }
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
  } else if (t.ends_with('Z')) {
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

bool target_prefix_ok(std::string_view prefix) {
  if (prefix.empty())
    return true;
  if (prefix.size() > kMaxTargetPrefix ||
      prefix.find("..") != std::string_view::npos)
    return false;
  // Every segment is an alphanumeric then [A-Za-z0-9._-], so no empty
  // segment and no slash at either end.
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

std::expected<ResolvedTarget, TargetError>
validate_target(const Target &target) {
  ResolvedTarget r;
  r.kind = target.kind;
  r.flavor = target.flavor;
  r.style = target.style;
  r.bucket = target.bucket;
  r.prefix = target.prefix;
  r.public_url_base = target.public_url_base;
  if (!target_prefix_ok(target.prefix))
    return std::unexpected(TargetError::BadPrefix);
  if (!public_url_ok(target.public_url_base))
    return std::unexpected(TargetError::BadPublicUrl);

  switch (target.kind) {
  case TargetKind::SourceCoop: {
    if (target.flavor != S3Flavor::Generic)
      return std::unexpected(TargetError::BadFlavor);
    if (target.allow_http_lan)
      return std::unexpected(TargetError::HttpRefused);
    if (!target.endpoint.empty()) {
      const auto e = parse_endpoint(target.endpoint);
      if (!e)
        return std::unexpected(e.error());
      if (e->scheme != Scheme::Https)
        return std::unexpected(TargetError::HttpRefused);
      if (e->host != kSourceCoopHost || e->port != 0)
        return std::unexpected(TargetError::FixedEndpoint);
    }
    r.endpoint = {.scheme = Scheme::Https, .host = kSourceCoopHost, .port = 0};
    if (!target.region.empty() && !region_ok(target.region))
      return std::unexpected(TargetError::BadRegion);
    r.region = target.region.empty() ? kSourceCoopRegion : target.region;
    if (!bucket_ok(target.bucket))
      return std::unexpected(TargetError::BadBucket);
    if (target.style != AddressStyle::Path)
      return std::unexpected(TargetError::BadStyle);
    // Grants are per product, so the prefix names one first.
    if (!slug_ok(target.prefix.substr(0, target.prefix.find('/'))))
      return std::unexpected(TargetError::BadPrefix);
    break;
  }
  case TargetKind::AzureSas: {
    if (target.flavor != S3Flavor::Generic)
      return std::unexpected(TargetError::BadFlavor);
    if (target.allow_http_lan)
      return std::unexpected(TargetError::HttpRefused);
    const auto e = parse_endpoint(target.endpoint);
    if (!e)
      return std::unexpected(e.error());
    if (e->scheme != Scheme::Https)
      return std::unexpected(TargetError::HttpRefused);
    // The Collection names the account in its ms-azure scheme.
    const std::string_view account = e->host.substr(
        0, e->host.size() - std::min(e->host.size(), kAzureBlobSuffix.size()));
    if (!e->host.ends_with(kAzureBlobSuffix) || e->port != 0 ||
        account.size() < 3 || account.size() > 24 ||
        !std::ranges::all_of(account, lower_alnum))
      return std::unexpected(TargetError::FixedEndpoint);
    r.endpoint = *e;
    if (!target.region.empty())
      return std::unexpected(TargetError::BadRegion);
    if (!container_ok(target.bucket))
      return std::unexpected(TargetError::BadBucket);
    if (target.style != AddressStyle::Path)
      return std::unexpected(TargetError::BadStyle);
    break;
  }
  case TargetKind::S3: {
    if (target.endpoint.empty() && target.flavor == S3Flavor::Gcs) {
      r.endpoint = {.scheme = Scheme::Https, .host = kGcsHost, .port = 0};
    } else {
      const auto e = parse_endpoint(target.endpoint);
      if (!e)
        return std::unexpected(e.error());
      r.endpoint = *e;
    }
    if (r.endpoint.scheme == Scheme::Http &&
        (!target.allow_http_lan || !rfc1918_ipv4(r.endpoint.host)))
      return std::unexpected(TargetError::HttpRefused);
    if (target.region.empty()) {
      if (target.flavor == S3Flavor::Aws)
        return std::unexpected(TargetError::BadRegion);
      r.region = target.flavor == S3Flavor::Gcs ? kGcsRegion : kGenericRegion;
    } else if (!region_ok(target.region)) {
      return std::unexpected(TargetError::BadRegion);
    } else {
      r.region = target.region;
    }
    if (!s3_bucket_ok(target.bucket, target.flavor))
      return std::unexpected(TargetError::BadBucket);
    if (target.style == AddressStyle::VirtualHost &&
        (target.bucket.find('.') != std::string_view::npos ||
         ipv4_literal(r.endpoint.host) ||
         target.bucket.size() + 1 + r.endpoint.host.size() > kMaxHost))
      return std::unexpected(TargetError::BadStyle);
    break;
  }
  }
  r.precondition = resolve_precondition(r, target.create_only);
  return r;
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
  if (!w.ok())
    return std::unexpected(TargetError::Overflow);
  w.put('/');
  const std::size_t head = w.size();
  if (!w.ok() || head >= bounded.size())
    return std::unexpected(TargetError::Overflow);
  const auto root = tree_root(dest, target.prefix, bounded.subspan(head));
  if (!root)
    return std::unexpected(root.error() == KeyError::Overflow
                               ? TargetError::Overflow
                               : TargetError::BadPrefix);
  return GlobLocation{.scheme = scheme, .size = head + *root};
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
      put_endpoint(w, target.endpoint);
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
    w.put(kHttps);
    w.put(kSourceCoopHost);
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
  if (target.kind != TargetKind::AzureSas)
    return {};
  return target.endpoint.host.substr(0, target.endpoint.host.find('.'));
}

std::expected<SasInfo, TargetError> validate_sas(std::string_view sas) {
  const auto bad = std::unexpected(TargetError::BadSas);
  if (sas.empty() || sas.size() > kMaxSas)
    return bad;
  if (!std::ranges::all_of(sas, [](char c) {
        return text::unreserved(c) || c == '%' || c == '&' || c == '=' ||
               c == ':';
      }))
    return bad;
  std::string_view sv, sr, sig, si, sp, se;
  std::size_t start = 0;
  while (start <= sas.size()) {
    const std::size_t amp = sas.find('&', start);
    const std::size_t end = amp == std::string_view::npos ? sas.size() : amp;
    const std::string_view pair = sas.substr(start, end - start);
    const std::size_t eq = pair.find('=');
    if (eq == 0 || eq == std::string_view::npos || eq + 1 == pair.size())
      return bad;
    const std::string_view name = pair.substr(0, eq);
    const std::string_view value = pair.substr(eq + 1);
    std::string_view *slot = nullptr;
    if (name == "sv")
      slot = &sv;
    else if (name == "sr")
      slot = &sr;
    else if (name == "sig")
      slot = &sig;
    else if (name == "si")
      slot = &si;
    else if (name == "sp")
      slot = &sp;
    else if (name == "se")
      slot = &se;
    if (slot != nullptr) {
      // A field named twice is ambiguous, so refuse it.
      if (!slot->empty())
        return bad;
      *slot = value;
    }
    if (amp == std::string_view::npos)
      break;
    start = amp + 1;
  }
  if (sv.empty() || sig.empty() || (sr != "c" && sr != "d"))
    return bad;
  SasInfo info;
  info.stored_policy = !si.empty();
  if (sp.empty() != se.empty() && !info.stored_policy)
    return bad;
  if (sp.empty()) {
    if (!info.stored_policy)
      return bad;
    info.create = true;
    info.overwrite = true;
  } else {
    if (!std::ranges::all_of(sp, text::is_lower))
      return bad;
    info.overwrite = sp.find('w') != std::string_view::npos;
    info.create = info.overwrite || sp.find('c') != std::string_view::npos;
    if (!info.create)
      return bad;
  }
  if (!se.empty()) {
    const auto expires = sas_time(se);
    if (!expires)
      return bad;
    info.expires_utc_s = *expires;
  } else if (!info.stored_policy) {
    return bad;
  }
  return info;
}

} // namespace opensensor::upload
