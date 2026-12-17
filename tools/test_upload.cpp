// Host tests for the device uploader (#81), firmware/common/upload.
//
// The SigV4 vectors below come from the AWS signing test suite in
// awslabs/aws-c-auth (tests/aws-signing-test-suite/v4), Apache-2.0. The
// upstream NOTICE reads, verbatim:
//   AWS C Auth
//   Copyright Amazon.com, Inc. or its affiliates. All Rights Reserved.
//   SPDX-License-Identifier: Apache-2.0.
// They use the public AKIDEXAMPLE example credentials, which sign nothing
// real.
//
// Never put a real or realistic API key, PSK, PIN or token in this file.

#include "../firmware/common/upload/src/os_upload_ledger.h"
#include "../firmware/common/upload/src/os_upload_policy.h"
#include "../firmware/common/upload/src/os_upload_request.h"
#include "../firmware/common/upload/src/os_upload_scratch.h"
#include "../firmware/common/upload/src/os_upload_session.h"
#include "../firmware/common/upload/src/os_upload_sigv4.h"
#include "../firmware/common/upload/src/os_upload_sts.h"
#include "../firmware/common/upload/src/os_upload_target.h"
#include "../firmware/common/upload/src/os_upload_text.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

using namespace opensensor::upload;

namespace {

int checks = 0;
#define CHECK(cond)                                                            \
  do {                                                                         \
    ++checks;                                                                  \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "%s:%d CHECK failed: %s\n", __FILE__, __LINE__,     \
                   #cond);                                                     \
      std::abort();                                                            \
    }                                                                          \
  } while (0)

// FIPS 180-4 SHA-256, a plain reference for the host. The device uses PSA.
class RefSha256 : public Sha256 {
public:
  void begin() override {
    state_ = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
              0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    length_ = 0;
    used_ = 0;
  }
  void update(std::span<const std::uint8_t> data) override {
    for (const std::uint8_t b : data) {
      block_[used_++] = b;
      if (used_ == 64) {
        compress();
        used_ = 0;
      }
    }
    length_ += data.size();
  }
  using Sha256::update;
  bool finish(Digest &out) override {
    const std::uint64_t bits = length_ * 8;
    block_[used_++] = 0x80;
    if (used_ > 56) {
      while (used_ < 64)
        block_[used_++] = 0;
      compress();
      used_ = 0;
    }
    while (used_ < 56)
      block_[used_++] = 0;
    for (int i = 7; i >= 0; --i)
      block_[used_++] = static_cast<std::uint8_t>(bits >> (8 * i));
    compress();
    for (std::size_t i = 0; i < 8; ++i)
      for (std::size_t j = 0; j < 4; ++j)
        out[4 * i + j] = static_cast<std::uint8_t>(state_[i] >> (24 - 8 * j));
    return true;
  }

private:
  static std::uint32_t rotr(std::uint32_t x, int n) {
    return (x >> n) | (x << (32 - n));
  }
  void compress() {
    static constexpr std::array<std::uint32_t, 64> k = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
        0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
        0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
        0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
        0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
        0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
        0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
        0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
        0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    std::array<std::uint32_t, 64> w{};
    for (std::size_t i = 0; i < 16; ++i)
      w[i] = (std::uint32_t(block_[4 * i]) << 24) |
             (std::uint32_t(block_[4 * i + 1]) << 16) |
             (std::uint32_t(block_[4 * i + 2]) << 8) | block_[4 * i + 3];
    for (std::size_t i = 16; i < 64; ++i) {
      const std::uint32_t s0 =
          rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const std::uint32_t s1 =
          rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    auto [a, b, c, d, e, f, g, h] = state_;
    for (std::size_t i = 0; i < 64; ++i) {
      const std::uint32_t t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) +
                               ((e & f) ^ (~e & g)) + k[i] + w[i];
      const std::uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) +
                               ((a & b) ^ (a & c) ^ (b & c));
      h = g;
      g = f;
      f = e;
      e = d + t1;
      d = c;
      c = b;
      b = a;
      a = t1 + t2;
    }
    const std::array<std::uint32_t, 8> add = {a, b, c, d, e, f, g, h};
    for (std::size_t i = 0; i < 8; ++i)
      state_[i] += add[i];
  }

  std::array<std::uint32_t, 8> state_{};
  std::array<std::uint8_t, 64> block_{};
  std::size_t used_ = 0;
  std::uint64_t length_ = 0;
};

// Records the bytes of the first digest, the canonical request.
class TeeSha256 : public RefSha256 {
public:
  void begin() override {
    ++digests_;
    RefSha256::begin();
  }
  void update(std::span<const std::uint8_t> data) override {
    if (digests_ == 1)
      first_.append(reinterpret_cast<const char *>(data.data()), data.size());
    RefSha256::update(data);
  }
  using Sha256::update;
  std::string first_;

private:
  int digests_ = 0;
};

std::span<const std::uint8_t> bytes(std::string_view s) {
  return {reinterpret_cast<const std::uint8_t *>(s.data()), s.size()};
}

std::string hex(const Digest &d) {
  HexDigest h{};
  to_hex(d, h);
  return std::string(h.data(), h.size());
}

std::string sv(const HexDigest &h) { return std::string(h.data(), h.size()); }

void test_sha256_and_hmac() {
  RefSha256 hash;
  Digest d{};
  CHECK(sha256(hash, bytes("abc"), d));
  CHECK(hex(d) ==
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  CHECK(sha256(hash, bytes(""), d));
  CHECK(hex(d) ==
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  CHECK(sha256(
      hash, bytes("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
      d));
  CHECK(hex(d) ==
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

  // RFC 4231 test case 1, 2 and 6 (a key longer than one block).
  std::array<std::uint8_t, 20> k1{};
  k1.fill(0x0b);
  CHECK(hmac_sha256(hash, k1, bytes("Hi There"), d));
  CHECK(hex(d) ==
        "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
  CHECK(hmac_sha256(hash, bytes("Jefe"), bytes("what do ya want for nothing?"),
                    d));
  CHECK(hex(d) ==
        "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
  std::array<std::uint8_t, 131> k6{};
  k6.fill(0xaa);
  CHECK(hmac_sha256(
      hash, k6, bytes("Test Using Larger Than Block-Size Key - Hash Key First"),
      d));
  CHECK(hex(d) ==
        "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
}

constexpr std::string_view kAkid = "AKIDEXAMPLE";
constexpr std::string_view kSecret = "wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY";
constexpr std::string_view kDate = "20150830T123600Z";
constexpr std::string_view kHost = "example.amazonaws.com";
constexpr std::string_view kEmpty =
    "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";

SignRequest vanilla(std::string_view method, std::span<const Header> headers,
                    std::string_view payload = kEmpty) {
  return {.method = method,
          .canonical_uri = "/",
          .canonical_query = "",
          .headers = headers,
          .payload_sha256_hex = payload,
          .amz_date = kDate,
          .region = "us-east-1",
          .service = "service",
          .access_key_id = kAkid,
          .secret_access_key = kSecret};
}

void test_sigv4_vectors() {
  const std::array basic = {Header{.name = "host", .value = kHost},
                            Header{.name = "x-amz-date", .value = kDate}};
  {
    TeeSha256 hash;
    const auto sig = signature(hash, vanilla("GET", basic));
    CHECK(sig.has_value());
    CHECK(sv(*sig) ==
          "5fa00fa31553b73ebf1942676e86291e8372ff2a2260956d9b8aae1d763fbf31");
    CHECK(hash.first_ == "GET\n/\n\nhost:example.amazonaws.com\n"
                         "x-amz-date:20150830T123600Z\n\nhost;x-amz-date\n" +
                             std::string(kEmpty));
  }
  {
    RefSha256 hash;
    const auto sig = signature(hash, vanilla("POST", basic));
    CHECK(
        sig &&
        sv(*sig) ==
            "5da7c1a2acd57cee7505fc6676e4e544621c30862966e37dddb68e92efbe5d6b");
    std::array<char, 256> auth{};
    const auto size = authorization(hash, vanilla("POST", basic), auth);
    CHECK(size.has_value());
    CHECK(std::string_view(auth.data(), *size) ==
          "AWS4-HMAC-SHA256 Credential=AKIDEXAMPLE/20150830/us-east-1/service/"
          "aws4_request, SignedHeaders=host;x-amz-date, "
          "Signature="
          "5da7c1a2acd57cee7505fc6676e4e544621c30862966e37dddb68e92efbe5d6b");
    CHECK(auth[*size] == '\0');
    std::array<char, 40> small{};
    CHECK(authorization(hash, vanilla("POST", basic), small).error() ==
          SignError::Overflow);
  }
  {
    // The STS shape, a form body with its hash signed in a header.
    constexpr std::string_view body_hash =
        "9095672bbd1f56dfc5b65f3e153adc8731a4a654192329106275f4c7b24d0b6e";
    RefSha256 hash;
    Digest d{};
    CHECK(sha256(hash, bytes("Param1=value1"), d) && hex(d) == body_hash);
    const std::array form = {
        Header{.name = "content-length", .value = "13"},
        Header{.name = "content-type",
               .value = "application/x-www-form-urlencoded"},
        Header{.name = "host", .value = kHost},
        Header{.name = "x-amz-content-sha256", .value = body_hash},
        Header{.name = "x-amz-date", .value = kDate}};
    TeeSha256 tee;
    const auto sig = signature(tee, vanilla("POST", form, body_hash));
    CHECK(
        sig &&
        sv(*sig) ==
            "d3875051da38690788ef43de4db0d8f280229d82040bfac253562e56c3f20e0b");
    CHECK(tee.first_.find(
              "\ncontent-length;content-type;host;x-amz-content-sha256;"
              "x-amz-date\n") != std::string::npos);
  }
  {
    const std::array token = {
        Header{.name = "host", .value = kHost},
        Header{.name = "x-amz-date", .value = kDate},
        Header{.name = "x-amz-security-token",
               .value = "6e86291e8372ff2a2260956d9b8aae1d763fbf315fa00fa31553b"
                        "73ebf194267"}};
    RefSha256 hash;
    const auto sig = signature(hash, vanilla("GET", token));
    CHECK(
        sig &&
        sv(*sig) ==
            "07ec1639c89043aa0e3e2de82b96708f198cceab042d4a97044c66dd9f74e7f8");
  }
}

void test_sigv4_rejects() {
  RefSha256 hash;
  const auto fails = [&](std::span<const Header> h, SignError e,
                         std::string_view payload = kEmpty) {
    const auto sig = signature(hash, vanilla("GET", h, payload));
    return !sig && sig.error() == e;
  };
  const std::array unsorted = {Header{.name = "x-amz-date", .value = kDate},
                               Header{.name = "host", .value = kHost}};
  CHECK(fails(unsorted, SignError::BadHeaders));
  const std::array duplicate = {Header{.name = "host", .value = kHost},
                                Header{.name = "host", .value = kHost},
                                Header{.name = "x-amz-date", .value = kDate}};
  CHECK(fails(duplicate, SignError::BadHeaders));
  const std::array no_host = {Header{.name = "x-amz-date", .value = kDate}};
  CHECK(fails(no_host, SignError::BadHeaders));
  const std::array no_date = {Header{.name = "host", .value = kHost}};
  CHECK(fails(no_date, SignError::BadHeaders));
  const std::array other_date = {
      Header{.name = "host", .value = kHost},
      Header{.name = "x-amz-date", .value = "20150830T123601Z"}};
  CHECK(fails(other_date, SignError::BadDate));
  const std::array upper = {Header{.name = "Host", .value = kHost},
                            Header{.name = "x-amz-date", .value = kDate}};
  CHECK(fails(upper, SignError::BadHeaders));
  const std::array newline = {
      Header{.name = "host", .value = "example.amazonaws.com\nx-evil:1"},
      Header{.name = "x-amz-date", .value = kDate}};
  CHECK(fails(newline, SignError::BadHeaders));
  const std::array spaces = {Header{.name = "a", .value = "x  y"},
                             Header{.name = "host", .value = kHost},
                             Header{.name = "x-amz-date", .value = kDate}};
  CHECK(fails(spaces, SignError::BadHeaders));
  const std::array basic = {Header{.name = "host", .value = kHost},
                            Header{.name = "x-amz-date", .value = kDate}};
  CHECK(fails(basic, SignError::BadPayloadHash, "E3B0"));
  CHECK(fails(
      basic, SignError::BadPayloadHash,
      "E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA495991B7852B855"));
  SignRequest r = vanilla("GET", basic);
  r.region = "us east";
  CHECK(signature(hash, r).error() == SignError::BadScope);
  // up.s3.key_id is 3 to 128 of 0x21 to 0x7E. A MinIO user name such as
  // thing-01 signs, and the key id never enters the string to sign, so the
  // signature is the vanilla one and only the Credential changes.
  const auto vanilla_signature = signature(hash, vanilla("GET", basic));
  for (const std::string_view id :
       {"thing-01", "abc", "!~\"#$%&'()*+-.:;<=>?@[]^_`{|}\\"}) {
    r = vanilla("GET", basic);
    r.access_key_id = id;
    CHECK(vanilla_signature && signature(hash, r) == vanilla_signature);
    std::array<char, 512> auth{};
    const auto size = authorization(hash, r, auth);
    CHECK(size && std::string_view(auth.data(), *size)
                      .starts_with("AWS4-HMAC-SHA256 Credential=" +
                                   std::string(id) + "/20150830/us-east-1/"));
  }
  const std::string longest_id(128, 'k');
  r = vanilla("GET", basic);
  r.access_key_id = longest_id;
  CHECK(signature(hash, r).has_value());
  for (const std::string_view id :
       {"", "ab", "AKID EXAMPLE", "thing\x01", "caf\xc3\xa9", "AKID/EXAMPLE",
        "thing,01", "/ab", "ab,"}) {
    r = vanilla("GET", basic);
    r.access_key_id = id;
    CHECK(!key_id_ok(id));
    CHECK(signature(hash, r).error() == SignError::BadCredentials);
  }
  // '/' splits the Credential scope and ',' the Authorization parameters.
  for (char c = 0x21; c <= 0x7e; ++c) {
    const std::string id = std::string("ab") + c;
    CHECK(key_id_ok(id) == (c != '/' && c != ','));
  }
  const std::string long_id(129, 'k');
  r = vanilla("GET", basic);
  r.access_key_id = long_id;
  CHECK(signature(hash, r).error() == SignError::BadCredentials);
  r = vanilla("GET", basic);
  r.secret_access_key = "";
  CHECK(signature(hash, r).error() == SignError::BadCredentials);
  r = vanilla("GET", basic);
  r.canonical_uri = "/a b";
  CHECK(signature(hash, r).error() == SignError::BadHeaders);
  r = vanilla("get", basic);
  CHECK(signature(hash, r).error() == SignError::BadHeaders);
}

void test_dates_and_encoding() {
  // 2026-10-27T09:05:07Z
  const auto d = format_amz_date(1793091907);
  CHECK(d && std::string_view(d->data(), d->size()) == "20261027T090507Z");
  const auto leap = format_amz_date(1709164800); // 2024-02-29T00:00:00Z
  CHECK(leap &&
        std::string_view(leap->data(), leap->size()) == "20240229T000000Z");
  CHECK(!format_amz_date(1440938160)); // 2015, before supported clocks
  CHECK(!format_amz_date(4102444800)); // 2100
  CHECK(!format_amz_date(-1));

  std::array<char, 64> out{};
  auto n = encode_path("/walkthru-earth/a b=c/~x_y.z", out);
  CHECK(n &&
        std::string_view(out.data(), *n) == "/walkthru-earth/a%20b%3Dc/~x_y.z");
  n = encode_component("a/b:c", out);
  CHECK(n && std::string_view(out.data(), *n) == "a%2Fb%3Ac");
  std::array<char, 4> tiny{};
  CHECK(!encode_path("/abcd", tiny));
}

// Public AWS documentation example values, not credentials.
constexpr std::string_view kStsOk =
    "<AssumeRoleWithWebIdentityResponse "
    "xmlns=\"https://sts.amazonaws.com/doc/2011-06-15/\">\n"
    "  <AssumeRoleWithWebIdentityResult>\n"
    "    <SubjectFromWebIdentityToken>example</SubjectFromWebIdentityToken>\n"
    "    <AssumedRoleUser>\n"
    "      <Arn>arn:aws:sts::123456789012:assumed-role/Example/app</Arn>\n"
    "      <AssumedRoleId>AROACLKWSDQRAOEXAMPLE:app</AssumedRoleId>\n"
    "    </AssumedRoleUser>\n"
    "    <Credentials>\n"
    "      <SessionToken>AQoDYXdzEE0a8ANXXXXXXXXNO1ewxE5TijQyp+IEXAMPLE"
    "</SessionToken>\n"
    "      <SecretAccessKey>wJalrXUtnFEMI/K7MDENG/bPxRfiCYzEXAMPLEKEY"
    "</SecretAccessKey>\n"
    "      <Expiration>2026-10-27T10:00:00.000Z</Expiration>\n"
    "      <AccessKeyId>ASIAIOSFODNN7EXAMPLE</AccessKeyId>\n"
    "    </Credentials>\n"
    "  </AssumeRoleWithWebIdentityResult>\n"
    "  <ResponseMetadata><RequestId>ad4156e9</RequestId></ResponseMetadata>\n"
    "</AssumeRoleWithWebIdentityResponse>\n";

constexpr std::string_view kStsDenied =
    "<ErrorResponse xmlns=\"https://sts.amazonaws.com/doc/2011-06-15/\">"
    "<Error><Type>Sender</Type><Code>InvalidIdentityToken</Code>"
    "<Message>refused</Message></Error><RequestId>x</RequestId>"
    "</ErrorResponse>";

std::string replace(std::string s, std::string_view from, std::string_view to) {
  const auto at = s.find(from);
  assert(at != std::string::npos);
  s.replace(at, from.size(), to);
  return s;
}

void test_sts() {
  std::array<char, kStsBodyMax> body{};
  const auto size =
      build_sts_body({.role_arn = "arn:aws:iam::example--board:role/FullAccess",
                      .session_name = "cores3",
                      .web_identity_token = "<sck-key>"},
                     body);
  CHECK(size.has_value());
  CHECK(std::string_view(body.data(), *size) ==
        "Action=AssumeRoleWithWebIdentity&DurationSeconds=3600&RoleArn=arn%"
        "3Aaws%3Aiam%3A%3Aexample--board%3Arole%2FFullAccess&RoleSessionName="
        "cores3&Version=2011-06-15&WebIdentityToken=%3Csck-key%3E");
  const StsParams ok{.role_arn = "arn:x",
                     .session_name = "cores3",
                     .web_identity_token = "<sck-key>"};
  StsParams p = ok;
  p.web_identity_token = "<sck key>";
  CHECK(build_sts_body(p, body).error() == StsBuildError::BadToken);
  p = ok;
  p.web_identity_token = "";
  CHECK(build_sts_body(p, body).error() == StsBuildError::BadToken);
  p = ok;
  p.role_arn = "role/FullAccess";
  CHECK(build_sts_body(p, body).error() == StsBuildError::BadRoleArn);
  p = ok;
  p.session_name = "a b";
  CHECK(build_sts_body(p, body).error() == StsBuildError::BadSessionName);
  p = ok;
  p.duration_s = 60;
  CHECK(build_sts_body(p, body).error() == StsBuildError::BadDuration);
  std::array<char, 40> small{};
  CHECK(build_sts_body(ok, small).error() == StsBuildError::Overflow);

  Credentials creds;
  CHECK(parse_sts_response(kStsOk, creds).has_value());
  CHECK(creds.key_id() == "ASIAIOSFODNN7EXAMPLE");
  CHECK(creds.secret() == "wJalrXUtnFEMI/K7MDENG/bPxRfiCYzEXAMPLEKEY");
  CHECK(creds.token() == "AQoDYXdzEE0a8ANXXXXXXXXNO1ewxE5TijQyp+IEXAMPLE");
  CHECK(creds.expires_utc_s == 1793095200); // 2026-10-27T10:00:00Z
  creds.wipe();
  CHECK(!creds.present() && creds.token().empty());

  // Every truncation fails and leaves no partial credentials behind. The
  // document ends in ">\n", so the last two prefixes are complete.
  for (std::size_t n = 0; n + 1 < kStsOk.size(); ++n) {
    Credentials c;
    c.access_key_id[0] = 'X';
    const auto r = parse_sts_response(kStsOk.substr(0, n), c);
    CHECK(!r.has_value());
    CHECK(!c.present());
  }
  CHECK(parse_sts_response(kStsOk.substr(0, 100), creds).error() ==
        StsParseError::Truncated);

  const std::string good(kStsOk);
  const auto parse = [&](const std::string &xml) {
    Credentials c;
    const auto r = parse_sts_response(xml, c);
    CHECK(r.has_value() || !c.present());
    return r;
  };
  CHECK(parse(replace(good, "<AccessKeyId>",
                      "<AccessKeyId>A</AccessKeyId><AccessKeyId>"))
            .error() == StsParseError::Malformed);
  CHECK(parse(replace(good, "<AccessKeyId>ASIAIOSFODNN7EXAMPLE</AccessKeyId>",
                      ""))
            .error() == StsParseError::MissingField);
  CHECK(parse(replace(good, "ASIAIOSFODNN7EXAMPLE", "ASIA&amp;X")).error() ==
        StsParseError::Malformed);
  CHECK(parse(replace(good, "ASIAIOSFODNN7EXAMPLE", "ASIA<b>X</b>")).error() ==
        StsParseError::Malformed);
  CHECK(parse(replace(good, "ASIAIOSFODNN7EXAMPLE", "ASIA/X")).error() ==
        StsParseError::Malformed);
  CHECK(parse(replace(good, "ASIAIOSFODNN7EXAMPLE", "")).error() ==
        StsParseError::MissingField);
  CHECK(parse(replace(good, "IEXAMPLE</SessionToken>",
                      std::string(3000, 'A') + "</SessionToken>"))
            .error() == StsParseError::FieldTooLong);
  CHECK(parse(replace(good, "2026-10-27T10", "2026-02-30T10")).error() ==
        StsParseError::BadExpiration);
  CHECK(parse(replace(good, "</Credentials>",
                      "</Credentials><Credentials></Credentials>"))
            .error() == StsParseError::Malformed);
  CHECK(parse(replace(good, "<Credentials>", "<Credentials><Credentials>"))
            .error() == StsParseError::Malformed);
  CHECK(parse(replace(good, "ad4156e9", std::string("a\0b", 3))).error() ==
        StsParseError::Malformed);
  CHECK(parse(good + std::string(kStsDenied)).error() ==
        StsParseError::Malformed);
  CHECK(parse(good + std::string(9000, ' ')).error() ==
        StsParseError::Malformed);
  CHECK(parse(std::string(kStsDenied)).error() == StsParseError::Rejected);
  CHECK(parse(std::string(kStsDenied.substr(0, 60))).error() ==
        StsParseError::Truncated);
  CHECK(error_code(kStsDenied) == "InvalidIdentityToken");
  CHECK(error_code("<Error><Code>ExpiredToken</Code></Error>") ==
        "ExpiredToken");
  CHECK(error_code("<Code>").empty());
  CHECK(error_code("<Code></Code>").empty());
  CHECK(error_code("<Code>a b</Code>").empty());
  CHECK(error_code("<Code>" + std::string(65, 'A') + "</Code>").empty());

  // Flipping any single byte never yields credentials that differ from the
  // ones in the document, and never reads out of bounds (ASan).
  for (std::size_t i = 0; i < good.size(); ++i) {
    for (const char c : {'<', '>', '/', '&', '\0', 'Z'}) {
      std::string hostile = good;
      hostile[i] = c;
      Credentials out;
      if (parse_sts_response(hostile, out)) {
        CHECK(out.present());
        CHECK(hostile.find(out.key_id()) != std::string::npos);
        CHECK(hostile.find(out.token()) != std::string::npos);
      }
    }
  }

  CHECK(parse_iso8601("2026-10-27T10:00:00Z").value() == 1793095200);
  CHECK(parse_iso8601("2026-10-27T10:00:00.5Z").value() == 1793095200);
  CHECK(!parse_iso8601("2026-10-27T10:00:00.Z"));
  CHECK(!parse_iso8601("2026-10-27T24:00:00Z"));
  CHECK(!parse_iso8601("2019-12-31T23:59:59Z"));
  CHECK(!parse_iso8601("2026-10-27 10:00:00Z"));
  // The source.coop proxy writes chrono to_rfc3339 output, "+00:00" with 0,
  // 3, 6 or 9 fraction digits (source-cooperative/data.source.coop).
  for (const std::string_view form :
       {"2026-10-27T10:00:00+00:00", "2026-10-27T10:00:00.123+00:00",
        "2026-10-27T10:00:00.123456+00:00",
        "2026-10-27T10:00:00.123456789+00:00", "2026-10-27T10:00:00.123Z",
        "2026-10-27T10:00:00.123456789Z", "2026-10-27T12:30:00+02:30",
        "2026-10-27T04:30:00-05:30", "2026-10-28T09:59:00+23:59",
        "2026-10-26T10:59:00-23:01"})
    CHECK(parse_iso8601(form).value_or(0) == 1793095200);
  CHECK(parse_iso8601("2026-12-31T23:30:00-01:00").value_or(0) ==
        parse_iso8601("2027-01-01T00:30:00Z").value_or(1));
  for (const std::string_view bad :
       {"2026-10-27T10:00:00.1234567890Z", "2026-10-27T10:00:00.+00:00",
        "2026-10-27T10:00:00z", "2026-10-27t10:00:00Z",
        "2026-10-27T10:00:00+0000", "2026-10-27T10:00:00+00",
        "2026-10-27T10:00:00+24:00", "2026-10-27T10:00:00+00:60",
        "2026-10-27T10:00:00", "2026-10-27T10:00:00+00:00Z",
        "2026-10-27T10:00:00Z ", "2026-10-27T10:00:00.12a+00:00",
        "2026-10-27T10:00:00 +00:00", "2026-10-27T10:00:00*00:00",
        "2026-02-30T10:00:00+00:00", "2026-10-27T10:00:60Z"})
    CHECK(!parse_iso8601(bad));
  // The STS reply carries the proxy form, so the credentials parse.
  std::string proxy(kStsOk);
  const std::string zulu = "2026-10-27T10:00:00.000Z";
  proxy.replace(proxy.find(zulu), zulu.size(),
                "2026-10-27T10:00:00.123456789+00:00");
  Credentials from_proxy;
  CHECK(parse_sts_response(proxy, from_proxy).has_value());
  CHECK(from_proxy.expires_utc_s == 1793095200);
}

// The key root of the source.coop target, its product.
constexpr std::string_view kRoot = "opensensor-space";
constexpr std::string_view kThing =
    "thing=8d5b4f8e-0f6b-4b3e-9c55-2b8d0e7c1a10";
std::string dated(int day, int hhmm, int attempt = 0) {
  char buf[256];
  std::snprintf(buf, sizeof buf,
                "%.*s/year=2026/month=10/day=%02d/"
                "data_%04d_0123456789abcdef0123456789abcdef_0-59-%d.parquet",
                static_cast<int>(kThing.size()), kThing.data(), day, hhmm,
                attempt);
  return buf;
}

struct SetLedger : LedgerView {
  std::vector<std::string> names;
  mutable int asked = 0;
  bool contains(std::string_view n) const override {
    ++asked;
    for (const auto &x : names)
      if (x == n)
        return true;
    return false;
  }
};

void test_policy() {
  const Destination dev{
      .tree = Tree::Dev, .board = "m5stack-cores3", .prod_prefix = ""};
  std::array<char, kMaxObjectKey> key{};
  const std::string name = dated(27, 905);
  auto n = object_key(dev, kRoot, name, key);
  CHECK(n.has_value());
  const std::string_view k(key.data(), *n);
  CHECK(k == "opensensor-space/dev/opensensor-space-firmware/m5stack-cores3/" +
                 name);
  CHECK(key_within_target(dev, kRoot, k));

  // Dev never writes outside the dev prefix.
  Destination bad = dev;
  bad.prod_prefix = "m5stack-cores3/";
  CHECK(object_key(bad, kRoot, name, key).error() == KeyError::BadPrefix);
  CHECK(!key_within_target(dev, kRoot, "opensensor-space/" + name));
  CHECK(!key_within_target(dev, kRoot,
                           "opensensor-space/dev/opensensor-space-firmware/"
                           "waveshare-esp32-s3-sim7670g/" +
                               name));
  CHECK(!key_within_target(
      dev, kRoot,
      "opensensor-space/dev/opensensor-space-firmware/m5stack-cores3/../" +
          name));
  CHECK(!key_within_target(
      dev, kRoot,
      "other/dev/opensensor-space-firmware/m5stack-cores3/" + name));
  bad = dev;
  bad.board = "Cores3";
  CHECK(object_key(bad, kRoot, name, key).error() == KeyError::BadBoard);
  bad = dev;
  bad.board = "a/b";
  CHECK(object_key(bad, kRoot, name, key).error() == KeyError::BadBoard);
  CHECK(object_key(dev, "a/../b", name, key).error() == KeyError::BadRoot);
  CHECK(object_key(dev, "/a", name, key).error() == KeyError::BadRoot);
  CHECK(object_key(dev, "a/", name, key).error() == KeyError::BadRoot);
  // An S3 target may have no prefix, the tree then starts at the bucket.
  n = object_key(dev, "", name, key);
  CHECK(n && std::string_view(key.data(), *n) ==
                 "dev/opensensor-space-firmware/m5stack-cores3/" + name);
  CHECK(key_within_target(dev, "", std::string_view(key.data(), *n)));
  CHECK(!key_within_target(dev, "opensensor-space",
                           std::string_view(key.data(), *n)));
  n = object_key(dev, "team/air", name, key);
  CHECK(n &&
        std::string_view(key.data(), *n) ==
            "team/air/dev/opensensor-space-firmware/m5stack-cores3/" + name);
  // "a..b" is a plain segment the contract allows, a ".." segment is not.
  n = object_key(dev, "team/a..b", name, key);
  CHECK(n &&
        key_within_target(dev, "team/a..b", std::string_view(key.data(), *n)));
  CHECK(!key_within_target(
      dev, "team",
      "team/dev/opensensor-space-firmware/m5stack-cores3/./" + name));
  // The last guard holds even for a Prod prefix nobody checked.
  for (const std::string_view odd : {"a/./", "a/../", "./", "../"}) {
    const Destination loose{
        .tree = Tree::Prod, .board = "m5stack-cores3", .prod_prefix = odd};
    CHECK(!key_within_target(loose, "team", "team/" + std::string(odd) + name));
  }
  const Destination plain{
      .tree = Tree::Prod, .board = "m5stack-cores3", .prod_prefix = "a/b../"};
  CHECK(key_within_target(plain, "team", "team/a/b../" + name));
  // The longest key root and Prod prefix with the longest admitted name fit.
  const std::string long_root =
      std::string(kMaxProduct, 'p') + "/" + std::string(kMaxTargetPrefix, 'q');
  const std::string long_prod = std::string(kMaxProdPrefix - 1, 'd') + "/";
  const Destination long_dest{
      .tree = Tree::Prod, .board = "m5stack-cores3", .prod_prefix = long_prod};
  n = object_key(long_dest, long_root, name, key);
  CHECK(n && *n == long_root.size() + 1 + long_prod.size() + name.size());
  CHECK(object_key(dev, long_root + "x", name, key).error() ==
        KeyError::BadRoot);

  Destination prod{.tree = Tree::Prod,
                   .board = "waveshare-esp32-s3-sim7670g",
                   .prod_prefix = "dev/x/"};
  CHECK(object_key(prod, kRoot, name, key).error() == KeyError::BadPrefix);
  prod.prod_prefix = "";
  CHECK(object_key(prod, kRoot, name, key).error() == KeyError::BadPrefix);
  prod.prod_prefix = "intake/";
  n = object_key(prod, kRoot, name, key);
  CHECK(n &&
        std::string_view(key.data(), *n) == "opensensor-space/intake/" + name);
  CHECK(!key_within_target(dev, kRoot, std::string_view(key.data(), *n)));
  std::array<char, 40> tiny{};
  CHECK(object_key(dev, kRoot, name, tiny).error() == KeyError::Overflow);

  // Only finalized dated files are eligible.
  CHECK(finalized_dated(name).has_value());
  const auto t = *finalized_dated(name);
  CHECK(t.year == 2026 && t.month == 10 && t.day == 27 && t.hour == 9 &&
        t.minute == 5);
  for (const std::string &reject : {
           std::string(kThing) +
               "/unsynced/boot=ab/data_unsynced_ab_0-3-0.parquet",
           std::string(kThing) + "/year=2026/month=10/day=27/"
                                 "data_0905_ab_42-3-ab-00000007.partial",
           std::string("quarantine/") + name,
           std::string("bench/") + name,
           replace(name, ".parquet", ".parquet.tmp"),
           replace(name, "data_0905", "data_2460"),
           replace(name, "month=10", "month=13"),
           replace(name, "_0123", "_XYZ"),
           replace(name, "year=2026/", "year=2026//"),
           replace(name, "year=2026", "year=../.."),
           replace(name, "-0.parquet", "-0.x.parquet"),
           "/" + name,
       })
    CHECK(!finalized_dated(reject));
  CHECK(object_key(dev, kRoot, std::string(kThing) + "/unsynced/x.parquet", key)
            .error() == KeyError::BadName);

  // Oldest first, ties by name, ledger asked only for a better candidate.
  SetLedger ledger;
  ledger.names = {dated(26, 2300)};
  NextFile next(ledger);
  next.offer(dated(27, 905), 10);
  next.offer(dated(26, 2300), 10);
  next.offer(dated(27, 100, 1), 10);
  next.offer(dated(27, 100, 0), 10);
  next.offer(std::string(kThing) + "/unsynced/boot=ab/data_unsynced_ab_0-3-0."
                                   "parquet",
             10);
  next.offer(dated(28, 0), 0);
  CHECK(next.found());
  CHECK(next.name() == dated(27, 100, 0));
  const int asked = ledger.asked;
  next.offer(dated(28, 0), 10);
  CHECK(ledger.asked == asked);
  SetLedger all;
  all.names = {dated(1, 0)};
  NextFile none(all);
  none.offer(dated(1, 0), 5);
  CHECK(!none.found());

  // Gate order.
  PolicyState s;
  Inputs in{.enabled = true,
            .clock = ClockSource::Network,
            .network_up = true,
            .mono_ms = 1000,
            .key_generation = 1};
  CHECK(decide(s, in) == Gate::Run);
  Inputs x = in;
  x.enabled = false;
  CHECK(decide(s, x) == Gate::Disabled);
  for (const ClockSource c : {ClockSource::None, ClockSource::Rtc}) {
    x = in;
    x.clock = c;
    CHECK(decide(s, x) == Gate::ClockUntrusted);
  }
  x = in;
  x.clock = ClockSource::Host;
  CHECK(decide(s, x) == Gate::Run);
  x = in;
  x.network_up = false;
  CHECK(decide(s, x) == Gate::Offline);
  // Wi-Fi up never stands in for a trusted clock.
  x = in;
  x.clock = ClockSource::None;
  x.network_up = true;
  CHECK(decide(s, x) == Gate::ClockUntrusted);

  // Backoff grows and caps.
  CHECK(backoff_ms(0) == 0);
  CHECK(backoff_ms(1) == 30000);
  CHECK(backoff_ms(2) == 60000);
  CHECK(backoff_ms(3) == 120000);
  CHECK(backoff_ms(8) == 3600000);
  CHECK(backoff_ms(4000000000U) == 3600000);
  apply(s, Outcome::Transient, in);
  CHECK(s.failures == 1 && s.retry_at_ms == 31000);
  CHECK(decide(s, in) == Gate::BackingOff);
  x = in;
  x.mono_ms = 31000;
  CHECK(decide(s, x) == Gate::Run);
  apply(s, Outcome::Transient, x);
  CHECK(s.failures == 2 && s.retry_at_ms == 91000);
  apply(s, Outcome::Uploaded, x);
  CHECK(s.failures == 0 && decide(s, x) == Gate::Run);

  // 401 and 403 stop until the key changes, and stay stopped past backoff.
  for (const Outcome o : {Outcome::AuthRejected, Outcome::RequestRejected,
                          Outcome::OutsideTarget}) {
    PolicyState st;
    apply(st, o, in);
    CHECK(decide(st, in) == Gate::Stopped);
    x = in;
    x.mono_ms = 1ULL << 40;
    CHECK(decide(st, x) == Gate::Stopped);
    x.key_generation = 2;
    CHECK(decide(st, x) == Gate::Run);
    apply(st, Outcome::Uploaded, x);
    CHECK(!st.stopped);
  }
  x = in;
  x.enabled = false;
  PolicyState st;
  apply(st, Outcome::AuthRejected, in);
  CHECK(decide(st, x) == Gate::Disabled);

  CHECK(classify_put(200, "") == PutClass::Created);
  CHECK(classify_put(412, "PreconditionFailed") == PutClass::Exists);
  CHECK(classify_put(403, "ExpiredToken") == PutClass::Expired);
  CHECK(classify_put(400, "ExpiredToken") == PutClass::Expired);
  CHECK(classify_put(403, "AccessDenied") == PutClass::Auth);
  CHECK(classify_put(401, "") == PutClass::Auth);
  CHECK(classify_put(0, "") == PutClass::Transient);
  CHECK(classify_put(408, "") == PutClass::Transient);
  CHECK(classify_put(429, "") == PutClass::Transient);
  CHECK(classify_put(500, "") == PutClass::Transient);
  CHECK(classify_put(503, "SlowDown") == PutClass::Transient);
  CHECK(classify_put(400, "BadDigest") == PutClass::Rejected);
  CHECK(classify_put(404, "NoSuchBucket") == PutClass::Rejected);
  CHECK(classify_put(301, "") == PutClass::Rejected);
  CHECK(classify_put(400, "RequestTimeTooSkewed") == PutClass::Transient);
  CHECK(classify_put(403, "RequestTimeTooSkewed") == PutClass::Transient);
  CHECK(classify_put(400, "SlowDown") == PutClass::Transient);
  CHECK(classify_put(400, "Throttling") == PutClass::Transient);
  CHECK(classify_sts_failure(403, "AccessDenied") == Outcome::AuthRejected);
  CHECK(classify_sts_failure(400, "") == Outcome::AuthRejected);
  CHECK(classify_sts_failure(429, "") == Outcome::Transient);
  CHECK(classify_sts_failure(502, "") == Outcome::Transient);
  CHECK(classify_sts_failure(200, "") == Outcome::Transient);
  // A refused key stops, throttling and an IdP fault wait (STS error codes,
  // AssumeRoleWithWebIdentity reference).
  CHECK(classify_sts_failure(400, "InvalidIdentityToken") ==
        Outcome::AuthRejected);
  CHECK(classify_sts_failure(500, "InvalidIdentityToken") ==
        Outcome::AuthRejected);
  CHECK(classify_sts_failure(400, "Throttling") == Outcome::Transient);
  CHECK(classify_sts_failure(400, "ThrottlingException") == Outcome::Transient);
  CHECK(classify_sts_failure(400, "IDPCommunicationError") ==
        Outcome::Transient);
  CHECK(classify_sts_failure(403, "ExpiredTokenException") ==
        Outcome::AuthRejected);
}

void test_ledger() {
  const std::string name = dated(27, 905);
  CHECK(sanitize_etag("\"9b2cf535f27731c974343645a3985328\"") ==
        "9b2cf535f27731c974343645a3985328");
  CHECK(sanitize_etag("W/\"abc-2\"") == "abc-2");
  CHECK(sanitize_etag("") == "-");
  CHECK(sanitize_etag("\"a b\"") == "-");
  CHECK(sanitize_etag("a\nb") == "-");
  CHECK(sanitize_etag(std::string(65, 'a')) == "-");

  std::array<char, kLedgerLineMax> line{};
  const auto n = format_ledger_line(
      {.name = name, .bytes = 123456, .crc32 = 0xcbf43926, .etag = "abc-2"},
      line);
  CHECK(n.has_value());
  const std::string text(line.data(), *n);
  CHECK(text.starts_with(name + " 123456 cbf43926 abc-2 "));
  CHECK(text.back() == '\n');
  // The line CRC is CRC-32/ISO-HDLC over the text before its own space (#17).
  // Python zlib.crc32 over those bytes gives 12820f13, as main de2df4e wrote.
  // The round trip below cannot catch a wrong CRC that both sides share.
  CHECK(text == name + " 123456 cbf43926 abc-2 12820f13\n");
  const auto e = parse_ledger_line(std::string_view(text).substr(0, *n - 1));
  CHECK(e && e->name == name && e->bytes == 123456 && e->crc32 == 0xcbf43926 &&
        e->etag == "abc-2");
  // Any single byte change fails the line checksum or the field rules.
  for (std::size_t i = 0; i + 1 < text.size(); ++i) {
    std::string flipped = text.substr(0, text.size() - 1);
    flipped[i] = static_cast<char>(flipped[i] ^ 0x01);
    CHECK(!parse_ledger_line(flipped));
  }
  CHECK(
      format_ledger_line({.name = "../x.parquet", .etag = "-"}, line).error() ==
      LedgerError::BadName);
  CHECK(format_ledger_line({.name = name, .etag = "a b"}, line).error() ==
        LedgerError::BadEtag);
  std::array<char, 20> small{};
  CHECK(format_ledger_line({.name = name, .etag = "-"}, small).error() ==
        LedgerError::Overflow);

  std::array<char, 256> path{};
  const auto p = ledger_day_path(name, path);
  CHECK(p && std::string_view(path.data(), *p) ==
                 "upload/ledger/" + std::string(kThing) +
                     "/year=2026/month=10/day=27.log");
  CHECK(!ledger_day_path("x.parquet", path));

  // Chunked scans agree for every chunk size, torn and bad lines skipped.
  std::string file;
  for (int i = 0; i < 5; ++i) {
    const auto m = format_ledger_line(
        {.name = dated(27, i), .bytes = 1, .crc32 = 2, .etag = "-"}, line);
    CHECK(m.has_value());
    file.append(line.data(), *m);
  }
  file += "garbage line\n";
  file += std::string(kLedgerLineMax + 50, 'x') + "\n";
  file += "\n";
  const auto torn = format_ledger_line(
      {.name = dated(27, 9), .bytes = 1, .crc32 = 2, .etag = "-"}, line);
  CHECK(torn.has_value());
  file.append(line.data(), *torn - 5);
  for (std::size_t chunk = 1; chunk <= file.size(); chunk += 7) {
    for (const std::string &want : {dated(27, 3), dated(27, 9), dated(27, 7)}) {
      LedgerScan scan(want);
      for (std::size_t at = 0; at < file.size(); at += chunk)
        scan.feed(std::span<const char>(file.data() + at,
                                        std::min(chunk, file.size() - at)));
      scan.finish();
      CHECK(scan.found() == (want == dated(27, 3)));
      CHECK(scan.good_lines() == 5);
      CHECK(scan.bad_lines() == 3);
      CHECK(scan.torn_tail());
    }
  }
  // A complete line without its newline is still torn, never trusted.
  {
    const auto whole = format_ledger_line(
        {.name = name, .bytes = 1, .crc32 = 2, .etag = "-"}, line);
    CHECK(whole.has_value());
    LedgerScan scan(name);
    scan.feed(std::span<const char>(line.data(), *whole - 1));
    scan.finish();
    CHECK(!scan.found());
    CHECK(scan.torn_tail());
    CHECK(scan.good_lines() == 0);
    CHECK(scan.bad_lines() == 1);
  }
}

constexpr std::string_view kThingId = "8d5b4f8e-0f6b-4b3e-9c55-2b8d0e7c1a10";
constexpr std::string_view kOtherThingId =
    "3f2b9c1e-6a7d-4e58-9b1c-2d4f6a8e0c13";

std::string sidecar_of(const std::string &parquet) {
  return replace(parquet, ".parquet", ".json");
}

std::string collection_of(std::string_view id) {
  return "thing=" + std::string(id) + "/collection.json";
}

// #144. A sidecar only beside a finalized dated Parquet stem, the Collection
// only for the caller's own Thing, and nothing else.
void test_admission() {
  const std::string parquet = dated(27, 905);
  const std::string sidecar = sidecar_of(parquet);
  const std::string own = collection_of(kThingId);
  CHECK(admit_object(parquet, kThingId) == ObjectKind::Parquet);
  CHECK(admit_object(sidecar, kThingId) == ObjectKind::Sidecar);
  CHECK(admit_object(sidecar, {}) == ObjectKind::Sidecar);
  CHECK(admit_object(own, kThingId) == ObjectKind::Collection);
  CHECK(content_type_of(ObjectKind::Parquet) ==
        "application/vnd.apache.parquet");
  CHECK(content_type_of(ObjectKind::Sidecar) == "application/json");
  CHECK(content_type_of(ObjectKind::Collection) == "application/json");
  CHECK(create_only(ObjectKind::Parquet));
  CHECK(create_only(ObjectKind::Sidecar));
  CHECK(!create_only(ObjectKind::Collection));

  std::array<char, kMaxArchiveName> out{};
  const auto n = sidecar_parquet(sidecar, out);
  CHECK(n && std::string_view(out.data(), *n) == parquet);
  std::array<char, 20> small{};
  CHECK(sidecar_parquet(sidecar, small).error() == NameError::Overflow);
  CHECK(sidecar_parquet(parquet, out).error() == NameError::NotAdmitted);
  CHECK(sidecar_parquet(own, out).error() == NameError::NotAdmitted);

  // A Collection for another Thing, or with no own Thing, is refused.
  CHECK(admit_object(collection_of(kOtherThingId), kThingId).error() ==
        NameError::OtherThing);
  CHECK(admit_object(own, {}).error() == NameError::OtherThing);
  CHECK(admit_object(own, "8D5B4F8E-0F6B-4B3E-9C55-2B8D0E7C1A10").error() ==
        NameError::OtherThing);
  CHECK(admit_object(own, kOtherThingId).error() == NameError::OtherThing);

  const std::string unsynced =
      std::string(kThing) + "/unsynced/boot=0123456789abcdef0123456789abcdef/"
                            "data_unsynced_0123456789abcdef0123456789abcdef_0-"
                            "3-0.json";
  for (const std::string &reject : {
           // No finalized Parquet stem.
           unsynced,
           sidecar + ".partial",
           replace(sidecar, ".json", ".json.tmp"),
           replace(sidecar, "-0.json", "-0.parquet.json"),
           replace(sidecar, "data_0905", "data_2460"),
           replace(sidecar, "month=10", "month=13"),
           // A boot id finalized_dated refuses, so its sidecar goes too.
           replace(sidecar, "_0123456789abcdef0123456789abcdef_",
                   "_0123456789abcdef0123456789abcdef0_"),
           replace(sidecar, "_0123456789abcdef0123456789abcdef_", "__"),
           replace(sidecar, "_0123456789abcdef0123456789abcdef_", "_AB_"),
           std::string("quarantine/") + sidecar,
           std::string("bench/") + sidecar,
           std::string(kThing) + "/year=2026/month=10/day=27/x.json",
           std::string(kThing) + "/collection.json.json",
           std::string(".json"),
           std::string(),
           // Traversal, absolute paths and double slashes.
           "/" + sidecar,
           "/" + own,
           "./" + own,
           "../" + own,
           replace(sidecar, "year=2026/", "year=2026//"),
           replace(sidecar, "year=2026", "year=../.."),
           replace(own, "/collection", "//collection"),
           replace(own, "/collection", "/../collection"),
           std::string("thing=../collection.json"),
           std::string("thing=/collection.json"),
           "thing=" + std::string(kThingId) + "/x/collection.json",
           own + "/",
           own + ".partial",
           replace(own, "/collection", "\\collection"),
           // Case tricks.
           replace(sidecar, ".json", ".JSON"),
           replace(sidecar, ".json", ".Json"),
           replace(sidecar, "thing=", "THING="),
           replace(own, "collection.json", "Collection.json"),
           replace(own, "collection.json", "collection.JSON"),
           replace(own, "thing=", "Thing="),
       }) {
    CHECK(!admit_object(reject, kThingId));
    CHECK(!sidecar_parquet(reject, out));
  }
  // A sidecar is admitted exactly when its Parquet is. finalized_dated takes
  // a boot id of 1 to 32 hex, so a short id Parquet and its sidecar both
  // pass, though sync::sidecar_parquet_name wants all 32.
  {
    const std::string short_parquet =
        replace(parquet, "_0123456789abcdef0123456789abcdef_", "_ab_");
    const std::string short_sidecar = sidecar_of(short_parquet);
    CHECK(admit_object(short_parquet, kThingId) == ObjectKind::Parquet);
    CHECK(admit_object(short_sidecar, kThingId) == ObjectKind::Sidecar);
    const auto m = sidecar_parquet(short_sidecar, out);
    CHECK(m && std::string_view(out.data(), *m) == short_parquet);
  }
  // An embedded NUL never matches.
  const std::string with_nul = own + std::string(1, '\0');
  CHECK(!admit_object(with_nul, kThingId));
  CHECK(!admit_object(sidecar + std::string(1, '\0'), kThingId));

  // object_key admits the same three kinds, the Collection only with the
  // Destination's own Thing, and key_within_target checks it again.
  const Destination dev{.tree = Tree::Dev,
                        .board = "m5stack-cores3",
                        .prod_prefix = "",
                        .thing = kThingId};
  const std::string base =
      "opensensor-space/dev/opensensor-space-firmware/m5stack-cores3/";
  std::array<char, kMaxObjectKey> key{};
  for (const std::string &name : {parquet, sidecar, own}) {
    const auto k = object_key(dev, kRoot, name, key);
    CHECK(k && std::string_view(key.data(), *k) == base + name);
    CHECK(key_within_target(dev, kRoot, base + name));
  }
  CHECK(object_key(dev, kRoot, collection_of(kOtherThingId), key).error() ==
        KeyError::BadName);
  CHECK(!key_within_target(dev, kRoot, base + collection_of(kOtherThingId)));
  CHECK(!key_within_target(dev, kRoot, base + sidecar + ".partial"));
  Destination no_thing = dev;
  no_thing.thing = {};
  CHECK(object_key(no_thing, kRoot, own, key).error() == KeyError::BadName);
  CHECK(object_key(no_thing, kRoot, sidecar, key).has_value());
  // A prod key still needs a prefix. Where prod goes waits on the owner.
  Destination prod = dev;
  prod.tree = Tree::Prod;
  CHECK(object_key(prod, kRoot, own, key).error() == KeyError::BadPrefix);
  prod.prod_prefix = "intake/";
  const auto pk = object_key(prod, kRoot, own, key);
  CHECK(pk &&
        std::string_view(key.data(), *pk) == "opensensor-space/intake/" + own);

  // The ledger records a sidecar in its Parquet's day file, never the
  // Collection. The line format is unchanged.
  std::array<char, kLedgerLineMax> line{};
  const auto m = format_ledger_line(
      {.name = sidecar, .bytes = 9, .crc32 = 1, .etag = "-"}, line);
  CHECK(m.has_value());
  const auto e =
      parse_ledger_line(std::string_view(line.data(), *m).substr(0, *m - 1));
  CHECK(e && e->name == sidecar && e->bytes == 9);
  CHECK(format_ledger_line({.name = own, .etag = "-"}, line).error() ==
        LedgerError::BadName);
  CHECK(format_ledger_line({.name = unsynced, .etag = "-"}, line).error() ==
        LedgerError::BadName);
  std::array<char, 256> a{};
  std::array<char, 256> b{};
  const auto pa = ledger_day_path(parquet, a);
  const auto pb = ledger_day_path(sidecar, b);
  CHECK(pa && pb &&
        std::string_view(a.data(), *pa) == std::string_view(b.data(), *pb));
  CHECK(!ledger_day_path(own, a));
}

// The board key segment is the footer thing.board slug. tools/test_upload.py
// reads each board's kBoard from its telemetry_contract.h, checks it against
// board.json and passes the slugs here.
void test_board_slugs(int argc, char **argv) {
  CHECK(argc >= 3);
  bool cores3 = false;
  bool waveshare = false;
  const std::string sidecar = sidecar_of(dated(27, 905));
  for (int i = 1; i < argc; ++i) {
    const std::string slug = argv[i];
    cores3 |= slug == "m5stack-cores3";
    waveshare |= slug == "waveshare-esp32-s3-sim7670g";
    const Destination dev{
        .tree = Tree::Dev, .board = slug, .prod_prefix = "", .thing = kThingId};
    const std::string prefix =
        "opensensor-space/dev/opensensor-space-firmware/" + slug +
        "/thing=" + std::string(kThingId) + "/";
    std::array<char, kMaxObjectKey> key{};
    for (const std::string &name :
         {dated(27, 905), sidecar, collection_of(kThingId)}) {
      const auto n = object_key(dev, kRoot, name, key);
      CHECK(n.has_value());
      const std::string_view k(key.data(), *n);
      CHECK(k == "opensensor-space/dev/opensensor-space-firmware/" + slug +
                     "/" + name);
      CHECK(k.starts_with(prefix));
    }
  }
  CHECK(cores3 && waveshare);
}

// ---- Targets, requests and hrefs (upload round decisions 1, 4 to 6, 11) --

// The AWS documentation example key pair, which signs nothing real.
constexpr std::string_view kStaticKeyId = "AKIAIOSFODNN7EXAMPLE";
constexpr std::string_view kStaticSecret =
    "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY";
// A container SAS shaped like the portal output. The signature is a
// placeholder that signs nothing.
constexpr std::string_view kSas = "sv=2026-04-06&sr=c&sp=cw&se=2026-12-31T23%"
                                  "3A59%3A59Z&spr=https&sig=EXAMPLEsig%3D";

constexpr Target kAwsTarget{.kind = TargetKind::S3,
                            .flavor = S3Flavor::Aws,
                            .region = "eu-central-1",
                            .bucket = "opensensor-test",
                            .style = AddressStyle::VirtualHost,
                            .prefix = "air"};
constexpr Target kGcsTarget{.kind = TargetKind::S3,
                            .flavor = S3Flavor::Gcs,
                            .bucket = "opensensor-gcs",
                            .prefix = "air"};
constexpr Target kMinioTarget{.kind = TargetKind::S3,
                              .endpoint = "http://192.168.1.20:9000",
                              .bucket = "opensensor",
                              .allow_http_lan = true};
constexpr Target kCoopTarget{.kind = TargetKind::SourceCoop,
                             .bucket = "walkthru-earth",
                             .product = "opensensor-space"};
constexpr Target kAzureTarget{
    .kind = TargetKind::AzureSas, .bucket = "opensensor", .account = "acct"};

std::optional<TargetError> target_error(const Target &t) {
  const auto r = validate_target(t);
  if (r)
    return std::nullopt;
  return r.error();
}

ResolvedTarget resolved(const Target &t, int line = __builtin_LINE()) {
  const auto r = validate_target(t);
  if (!r)
    std::fprintf(stderr, "resolved() at line %d gave error %d\n", line,
                 static_cast<int>(r.error()));
  CHECK(r.has_value());
  return r ? *r : ResolvedTarget{};
}

void test_target() {
  // Endpoint syntax.
  const auto e = parse_endpoint("https://s3.example.org:8443");
  CHECK(e && e->scheme == Scheme::Https && e->host == "s3.example.org" &&
        e->port == 8443);
  CHECK(parse_endpoint("https://s3.example.org:443")->port == 0);
  CHECK(parse_endpoint("http://10.0.0.1:80")->port == 0);
  CHECK(parse_endpoint("http://10.0.0.1:443")->port == 443);
  for (const std::string_view bad :
       {"s3.example.org",     "ftp://h.example",     "https://",
        "https://h/x",        "https://h/",          "https://h?x=1",
        "https://h#x",        "https://u@h",         "https://[::1]",
        "https://h:0",        "https://h:65536",     "https://h:",
        "https://h:08",       "https://H.example",   "https://h..example",
        "https://-h.example", "https://h-.example",  "https://h.example.",
        "https://10.1",       "https://256.1.1.1",   "https://01.1.1.1",
        "https://1.2.3.4.5",  "https://h_x.example", "https://h\\x"})
    CHECK(!parse_endpoint(bad));

  // RFC 1918 literals only, never a name, loopback or link local.
  for (const std::string_view lan :
       {"10.0.0.1", "10.255.255.255", "172.16.0.1", "172.31.255.255",
        "192.168.0.1", "192.168.255.254"})
    CHECK(rfc1918_ipv4(lan) && http_allowed(Scheme::Http, lan));
  for (const std::string_view wan :
       {"172.15.0.1", "172.32.0.1", "192.169.0.1", "127.0.0.1", "169.254.1.1",
        "8.8.8.8", "100.64.0.1", "11.0.0.1", "minio.lan", "10.0.0", "010.0.0.1",
        "10.0.0.1.example"})
    CHECK(!rfc1918_ipv4(wan) && !http_allowed(Scheme::Http, wan));
  CHECK(http_allowed(Scheme::Https, "s3.example.org"));

  // Only Generic takes an endpoint. Every other host is fixed and comes
  // from connect_host.
  std::array<char, kMaxHost> host{};
  const auto host_of = [&](const Target &x) {
    const auto n = connect_host(resolved(x), host);
    CHECK(n.has_value());
    return n ? std::string(host.data(), *n) : std::string();
  };
  for (const Target &fixed :
       {kAwsTarget, kGcsTarget, kCoopTarget, kAzureTarget}) {
    Target x = fixed;
    x.endpoint = "https://evil.example.com";
    CHECK(target_error(x) == TargetError::FixedEndpoint);
    x.endpoint = "https://s3.eu-central-1.amazonaws.com";
    CHECK(target_error(x) == TargetError::FixedEndpoint);
    x = fixed;
    x.allow_http_lan = true;
    CHECK(target_error(x) == TargetError::HttpRefused);
  }

  // AWS, the host from the region and the style.
  const ResolvedTarget aws = resolved(kAwsTarget);
  CHECK(aws.endpoint.host.empty() && aws.endpoint.scheme == Scheme::Https &&
        aws.endpoint.port == 0 && aws.region == "eu-central-1" &&
        aws.precondition == Precondition::IfNoneMatch);
  CHECK(host_of(kAwsTarget) == "opensensor-test.s3.eu-central-1.amazonaws.com");
  Target t = kAwsTarget;
  t.style = AddressStyle::Path;
  CHECK(host_of(t) == "s3.eu-central-1.amazonaws.com");
  // The up.s3.region default.
  t.region = "";
  CHECK(resolved(t).region == "us-east-1" &&
        host_of(t) == "s3.us-east-1.amazonaws.com");
  for (const std::string_view region :
       {"EU-central-1", "eu_central", "eu central", "eu.central",
        "a23456789012345678901234567890123"}) {
    t.region = region;
    CHECK(target_error(t) == TargetError::BadRegion);
  }
  t = kAwsTarget;
  for (const std::string_view bucket :
       {"ab",
        "a234567890123456789012345678901234567890123456789012345678901234",
        "Opensensor", "a..b", "-ab", "ab-", ".ab", "192.168.1.1", "a_b",
        "xn--abc", "sthree-abc", "amzn-s3-demo-abc", "abc-s3alias",
        "abc--ol-s3", "abc.mrap", "abc--x-s3", "abc--table-s3"}) {
    t.bucket = bucket;
    CHECK(target_error(t) == TargetError::BadBucket);
  }
  // A dotted bucket breaks the TLS wildcard, so path style only.
  t.bucket = "open.sensor";
  CHECK(target_error(t) == TargetError::BadStyle);
  t.style = AddressStyle::Path;
  CHECK(!target_error(t));
  t = kMinioTarget;
  t.style = AddressStyle::VirtualHost;
  CHECK(target_error(t) == TargetError::BadStyle);

  // Plain http only for an RFC 1918 literal the owner allowed.
  const ResolvedTarget minio = resolved(kMinioTarget);
  CHECK(minio.endpoint.scheme == Scheme::Http &&
        minio.endpoint.host == "192.168.1.20" && minio.endpoint.port == 9000 &&
        minio.region == "us-east-1" &&
        minio.precondition == Precondition::IfNoneMatch);
  CHECK(host_of(kMinioTarget) == "192.168.1.20");
  t = kMinioTarget;
  t.allow_http_lan = false;
  CHECK(target_error(t) == TargetError::HttpRefused);
  for (const std::string_view wan :
       {"http://8.8.8.8", "http://minio.lan:9000", "http://127.0.0.1:9000",
        "http://172.32.0.1", "http://169.254.0.1"}) {
    t = kMinioTarget;
    t.endpoint = wan;
    CHECK(target_error(t) == TargetError::HttpRefused);
  }
  t = kMinioTarget;
  t.endpoint = "https://192.168.1.20:9000";
  CHECK(!target_error(t));
  // The up.endpoint row, at most 128 bytes and nothing after the port.
  const std::string label(63, 'a');
  const std::string at_limit =
      "https://" + label + "." + std::string(128 - 8 - 64 - 4, 'b') + ".org";
  CHECK(at_limit.size() == kMaxEndpoint && parse_endpoint(at_limit));
  CHECK(!parse_endpoint(at_limit + "g"));
  t = kMinioTarget;
  t.endpoint = "";
  CHECK(target_error(t) == TargetError::FixedEndpoint);
  // A Generic virtual host is "<bucket>.<host>".
  t = {.kind = TargetKind::S3,
       .endpoint = "https://fsn1.your-objectstorage.com:8443",
       .bucket = "opensensor",
       .style = AddressStyle::VirtualHost};
  CHECK(host_of(t) == "opensensor.fsn1.your-objectstorage.com" &&
        resolved(t).endpoint.port == 8443);

  // GCS, fixed host, path style only, its create only header.
  const ResolvedTarget gcs = resolved(kGcsTarget);
  CHECK(gcs.endpoint.host.empty() && host_of(kGcsTarget) == kGcsHost &&
        gcs.region == "auto" &&
        gcs.precondition == Precondition::GenerationMatchZero);
  t = kGcsTarget;
  t.style = AddressStyle::VirtualHost;
  CHECK(target_error(t) == TargetError::BadStyle);
  t = kGcsTarget;
  t.create_only = CreateOnlyMode::Header;
  CHECK(resolved(t).precondition == Precondition::GenerationMatchZero);
  t.create_only = CreateOnlyMode::Off;
  CHECK(resolved(t).precondition == Precondition::None);
  t = kGcsTarget;
  // GCS allows '_', but the profile bucket rule does not.
  for (const std::string_view bucket :
       {"goog-air", "my-google-air", "a..b", "open_sensor"}) {
    t.bucket = bucket;
    CHECK(target_error(t) == TargetError::BadBucket);
  }

  // Generic stores. B2 refused If-None-Match, so Auto sends none there.
  t = {.kind = TargetKind::S3,
       .endpoint = "https://s3.us-west-004.backblazeb2.com",
       .bucket = "opensensor"};
  CHECK(resolved(t).precondition == Precondition::None);
  t.create_only = CreateOnlyMode::Header;
  CHECK(resolved(t).precondition == Precondition::IfNoneMatch);
  t.endpoint = "https://acct.r2.cloudflarestorage.com";
  t.create_only = CreateOnlyMode::Auto;
  CHECK(resolved(t).precondition == Precondition::IfNoneMatch);
  t.create_only = CreateOnlyMode::Off;
  CHECK(resolved(t).precondition == Precondition::None);
  // A product or an account belongs to its own kind only.
  t = kMinioTarget;
  t.product = "opensensor-space";
  CHECK(target_error(t) == TargetError::BadProduct);
  t = kMinioTarget;
  t.account = "acct";
  CHECK(target_error(t) == TargetError::BadAccount);

  // source.coop, pinned to its proxy over https.
  const ResolvedTarget coop = resolved(kCoopTarget);
  CHECK(coop.endpoint.scheme == Scheme::Https && coop.endpoint.port == 0 &&
        host_of(kCoopTarget) == kSourceCoopHost && coop.region == "us-west-2" &&
        coop.precondition == Precondition::IfNoneMatch);
  t = kCoopTarget;
  t.region = "us-west-2";
  CHECK(target_error(t) == TargetError::BadRegion);
  t = kCoopTarget;
  t.style = AddressStyle::VirtualHost;
  CHECK(target_error(t) == TargetError::BadStyle);
  t = kCoopTarget;
  t.flavor = S3Flavor::Aws;
  CHECK(target_error(t) == TargetError::BadFlavor);
  t = kCoopTarget;
  t.account = "acct";
  CHECK(target_error(t) == TargetError::BadAccount);
  // up.sc.account, 3 to 40 of [a-z0-9-], alphanumeric ends, no "--".
  for (const std::string_view account :
       {"Walkthru", "ab", "-walkthru", "walkthru-", "walkthru_earth",
        "walkthru.earth", "walkthru--earth", "10.0.0.1",
        "a2345678901234567890123456789012345678901"}) {
    t = kCoopTarget;
    t.bucket = account;
    CHECK(target_error(t) == TargetError::BadBucket);
  }
  for (const std::string_view account :
       {"abc", "walkthru-earth", "a234567890123456789012345678901234567890"}) {
    t = kCoopTarget;
    t.bucket = account;
    CHECK(!target_error(t));
  }
  // up.sc.product, 1 to 64 of [a-z0-9-] with alphanumeric ends.
  const std::string product64(64, 'p');
  const std::string product65(65, 'p');
  for (const std::string_view product : std::initializer_list<std::string_view>{
           "", "Opensensor", "-x", "x-", "a_b", "a.b", "a/b", product65}) {
    t = kCoopTarget;
    t.product = product;
    CHECK(target_error(t) == TargetError::BadProduct);
  }
  for (const std::string_view product :
       std::initializer_list<std::string_view>{"p", "a--b", product64}) {
    t = kCoopTarget;
    t.product = product;
    CHECK(!target_error(t));
  }
  // The product and a 128 byte prefix together, the contract worst case.
  const std::string prefix128(kMaxTargetPrefix, 'q');
  t = kCoopTarget;
  t.product = product64;
  t.prefix = prefix128;
  std::array<char, kMaxKeyRoot> root{};
  const auto root_size = key_root(resolved(t), root);
  CHECK(root_size && *root_size == kMaxKeyRoot &&
        std::string_view(root.data(), *root_size) ==
            product64 + "/" + prefix128);
  CHECK(key_root_ok(std::string_view(root.data(), kMaxKeyRoot)));
  CHECK(!key_root_ok(std::string(kMaxKeyRoot + 1, 'r')));
  const auto short_root = key_root(resolved(kCoopTarget), root);
  CHECK(short_root &&
        std::string_view(root.data(), *short_root) == "opensensor-space");
  CHECK(key_root(resolved(t), std::span(root).first(kMaxKeyRoot - 1)).error() ==
        TargetError::Overflow);

  // Azure, https to <account>.blob.core.windows.net only, no region.
  const ResolvedTarget azure = resolved(kAzureTarget);
  CHECK(azure.endpoint.scheme == Scheme::Https && azure.endpoint.port == 0 &&
        host_of(kAzureTarget) == "acct.blob.core.windows.net" &&
        azure.precondition == Precondition::IfNoneMatch);
  t = kAzureTarget;
  t.region = "westeurope";
  CHECK(target_error(t) == TargetError::BadRegion);
  t = kAzureTarget;
  t.flavor = S3Flavor::Gcs;
  CHECK(target_error(t) == TargetError::BadFlavor);
  t = kAzureTarget;
  t.product = "x";
  CHECK(target_error(t) == TargetError::BadProduct);
  t = kAzureTarget;
  t.style = AddressStyle::VirtualHost;
  CHECK(target_error(t) == TargetError::BadStyle);
  for (const std::string_view container :
       {"ab", "a--b", "Open", "a_b", "a.b", "-ab", "ab-"}) {
    t.style = AddressStyle::Path;
    t.bucket = container;
    CHECK(target_error(t) == TargetError::BadBucket);
  }
  // up.az.account, 3 to 24 of [a-z0-9].
  for (const std::string_view account :
       {"", "ab", "Acct", "ac-ct", "ac.ct", "a2345678901234567890123456"}) {
    t = kAzureTarget;
    t.account = account;
    CHECK(target_error(t) == TargetError::BadAccount);
  }
  t = kAzureTarget;
  t.account = "a23456789012345678901234";
  CHECK(!target_error(t));
  CHECK(azure_account(azure) == "acct");
  CHECK(azure_account(resolved(kAwsTarget)).empty());

  // Key prefix and public URL base.
  for (const std::string_view prefix :
       {"air/../x", "/air", "air/", "a//b", "a/./b", ".", "..", "a b", "a%b",
        "a\\b", "a=b", "air/thing=x", ".x", "a/_b", "-a", "/",
        "a2345678901234567890123456789012345678901234567890123456789012345678"
        "901234567890123456789012345678901234567890123456789012345678901"}) {
    CHECK(!target_prefix_ok(prefix));
    t = kAwsTarget;
    t.prefix = prefix;
    CHECK(target_error(t) == TargetError::BadPrefix);
  }
  CHECK(target_prefix_ok(""));
  CHECK(target_prefix_ok("a.b/c_d-e/X9"));
  // ".." inside a segment is a plain name, only a "." or ".." segment is not.
  CHECK(target_prefix_ok("a..b/c..") && !target_prefix_ok("a/../b"));
  t = kAwsTarget;
  t.prefix = "a..b";
  CHECK(!target_error(t));
  CHECK(target_prefix_ok(std::string(kMaxTargetPrefix, 'a')));
  t = kAwsTarget;
  for (const std::string_view base :
       {"http://cdn.example.org", "https://cdn.example.org/data/",
        "https://cdn.example.org/a//b", "https://cdn.example.org?x=1",
        "https://cdn.example.org/a/../b", "cdn.example.org"}) {
    t.public_url_base = base;
    CHECK(target_error(t) == TargetError::BadPublicUrl);
  }
  t.public_url_base = "https://cdn.example.org/data";
  CHECK(!target_error(t));
}

void test_globs_and_hrefs() {
  const Destination dev{.tree = Tree::Dev, .board = "cores3"};
  std::array<char, kMaxGlobLocation + 8> out{};
  const auto glob = [&](const Target &t, const Destination &d) {
    const auto g = glob_location(resolved(t), d, out);
    CHECK(g.has_value());
    return g ? std::string(g->scheme) + "://" + std::string(out.data(), g->size)
             : std::string();
  };
  // The forms of stac-opensensor canonical.mjs targetOf at 7af9be2.
  CHECK(glob(kCoopTarget, dev) == "s3://walkthru-earth/opensensor-space/dev/"
                                  "opensensor-space-firmware/cores3");
  CHECK(glob(kAwsTarget, dev) ==
        "s3://opensensor-test/air/dev/opensensor-space-firmware/cores3");
  CHECK(glob(kGcsTarget, dev) ==
        "gs://opensensor-gcs/air/dev/opensensor-space-firmware/cores3");
  CHECK(glob(kAzureTarget, dev) ==
        "az://opensensor/dev/opensensor-space-firmware/cores3");
  CHECK(
      glob(kMinioTarget,
           {.tree = Tree::Prod, .board = "cores3", .prod_prefix = "intake/"}) ==
      "s3://opensensor/intake");
  // Every location the contract allows fits. The longest is a 40 byte
  // source.coop account, a 64 byte product, a 128 byte prefix and a 128 byte
  // Prod prefix, exactly kMaxGlobLocation.
  Target longest = kAwsTarget;
  const std::string bucket(63, 'b');
  const std::string prefix(kMaxTargetPrefix, 'p');
  longest.bucket = bucket;
  longest.prefix = prefix;
  const auto aws_longest = glob_location(resolved(longest), dev, out);
  CHECK(aws_longest && aws_longest->size == 63 + 1 + 128 + 1 + 29 + 1 + 6);
  const std::string account(kMaxScAccount, 'a');
  const std::string product(kMaxProduct, 'r');
  const std::string prod(kMaxProdPrefix - 1, 'd');
  const std::string prod_prefix = prod + "/";
  Target coop_longest = kCoopTarget;
  coop_longest.bucket = account;
  coop_longest.product = product;
  coop_longest.prefix = prefix;
  const Destination prod_dest{
      .tree = Tree::Prod, .board = "cores3", .prod_prefix = prod_prefix};
  const auto worst = glob_location(resolved(coop_longest), prod_dest, out);
  CHECK(worst && worst->size == kMaxGlobLocation &&
        std::string_view(out.data(), worst->size) ==
            account + "/" + product + "/" + prefix + "/" + prod);
  CHECK(glob_location(resolved(coop_longest), prod_dest,
                      std::span(out).first(kMaxGlobLocation - 1))
            .error() == TargetError::Overflow);
  // The object key of the same worst case fits kMaxObjectKey with the
  // longest archive name.
  static_assert(kMaxObjectKey ==
                kMaxKeyRoot + 1 + kMaxProdPrefix + kMaxArchiveName);
  std::array<char, 16> tiny{};
  CHECK(glob_location(resolved(kAwsTarget), dev, tiny).error() ==
        TargetError::Overflow);
  CHECK(glob_location(resolved(kAwsTarget), {.tree = Tree::Dev, .board = "A"},
                      out)
            .error() == TargetError::BadPrefix);

  std::array<char, 512> href{};
  const auto object = [&](const ResolvedTarget &r, std::string_view key) {
    const auto n = object_href(r, key, href);
    CHECK(n.has_value());
    return n ? std::string(href.data(), *n) : std::string();
  };
  const std::string key = "air/thing=x/a.parquet";
  CHECK(object(resolved(kCoopTarget), "opensensor-space/" + key) ==
        "s3://walkthru-earth/opensensor-space/" + key);
  CHECK(object(resolved(kAwsTarget), key) == "s3://opensensor-test/" + key);
  CHECK(object(resolved(kGcsTarget), key) == "gs://opensensor-gcs/" + key);
  CHECK(object(resolved(kMinioTarget), key) == "s3://opensensor/" + key);
  // The blob URL, never with the SAS.
  CHECK(object(resolved(kAzureTarget), key) ==
        "https://acct.blob.core.windows.net/opensensor/" + key);
  Target cdn = kAwsTarget;
  cdn.public_url_base = "https://cdn.example.org/data";
  CHECK(object(resolved(cdn), key) == "https://cdn.example.org/data/" + key);
  CHECK(!object_href(resolved(kAwsTarget), "/x", href));
  CHECK(!object_href(resolved(kAwsTarget), "a b", href));
  CHECK(!object_href(resolved(kAwsTarget), "", href));
  CHECK(object_href(resolved(kAwsTarget), key, tiny).error() ==
        TargetError::Overflow);

  // The Storage v2.0.0 scheme per target, as canonical.mjs targetOf.
  const auto platform = [&](const Target &t) {
    const auto n = storage_platform(resolved(t), href);
    CHECK(n.has_value());
    return n ? std::string(href.data(), *n) : std::string();
  };
  CHECK(storage_scheme_type(resolved(kAwsTarget)) == "aws-s3");
  CHECK(platform(kAwsTarget) == "https://{bucket}.s3.{region}.amazonaws.com");
  CHECK(storage_scheme_type(resolved(kMinioTarget)) == "custom-s3");
  CHECK(platform(kMinioTarget) == "http://192.168.1.20:9000");
  Target hosted = {.kind = TargetKind::S3,
                   .endpoint = "https://fsn1.your-objectstorage.com:443",
                   .bucket = "opensensor",
                   .style = AddressStyle::VirtualHost};
  CHECK(platform(hosted) == "https://{bucket}.fsn1.your-objectstorage.com");
  CHECK(storage_scheme_type(resolved(kCoopTarget)) == "custom-s3");
  CHECK(platform(kCoopTarget) == "https://data.source.coop");
  CHECK(storage_scheme_type(resolved(kAzureTarget)) == "ms-azure");
  CHECK(platform(kAzureTarget) == "https://{account}.blob.core.windows.net");
  CHECK(storage_scheme_type(resolved(kGcsTarget)).empty());
  CHECK(storage_platform(resolved(kGcsTarget), href).error() ==
        TargetError::BadFlavor);
  CHECK(storage_platform(resolved(kAwsTarget), tiny).error() ==
        TargetError::Overflow);
}

// The SAS rules of the contract (ble-sync-protocol.md, Upload target).
void test_sas() {
  const auto ok = validate_sas(kSas, 0);
  CHECK(ok && !ok->stored_policy);
  CHECK(ok &&
        ok->expires_utc_s == parse_iso8601("2026-12-31T23:59:59Z").value_or(0));
  // se must be later than the device clock when there is one.
  const std::int64_t end = parse_iso8601("2026-12-31T23:59:59Z").value_or(0);
  CHECK(validate_sas(kSas, end - 1));
  CHECK(!validate_sas(kSas, end));
  CHECK(!validate_sas(kSas, end + 3600));
  // The three se forms, ':' as is or %3A.
  const auto day = validate_sas(
      "sv=2026-04-06&sr=c&sp=w&se=2026-12-31&sig=EXAMPLEsig%3D", 0);
  CHECK(day && day->expires_utc_s ==
                   parse_iso8601("2026-12-31T00:00:00Z").value_or(0));
  const auto minutes = validate_sas(
      "sv=2026-04-06&sr=c&sp=w&se=2026-12-31T23%3a59Z&sig=EXAMPLEsig%3D", 0);
  CHECK(minutes && minutes->expires_utc_s ==
                       parse_iso8601("2026-12-31T23:59:00Z").value_or(0));
  CHECK(validate_sas(
      "sv=2026-04-06&sr=c&sp=w&se=2026-12-31T23:59:59Z&sig=EXAMPLEsig%3D", 0));
  // sp is a, c and w in that order, with w.
  for (const std::string_view sp : {"w", "aw", "cw", "acw"})
    CHECK(validate_sas("sv=2026-04-06&sr=c&sp=" + std::string(sp) +
                           "&se=2026-12-31&sig=x",
                       0));
  for (const std::string_view sp : {"c", "a", "ac", "wc", "caw", "wa", "racwdl",
                                    "rw", "cwd", "acwl", "CW", "ww", "acww"})
    CHECK(!validate_sas("sv=2026-04-06&sr=c&sp=" + std::string(sp) +
                            "&se=2026-12-31&sig=x",
                        0));
  // A stored access policy may hold sp, se or both.
  const auto policy =
      validate_sas("sv=2026-04-06&sr=c&si=upload&sig=EXAMPLEsig%3D", 0);
  CHECK(policy && policy->stored_policy && policy->expires_utc_s == 0);
  CHECK(validate_sas("sv=2026-04-06&sr=c&si=upload&sp=cw&sig=x", 0));
  CHECK(validate_sas("sv=2026-04-06&sr=c&si=upload&se=2026-12-31&sig=x", 0));
  // spr https, sip and st pass, a raw base64 '+' and '/' in sig too.
  CHECK(validate_sas("sv=2026-04-06&sr=c&sp=cw&st=2026-01-01&se=2026-12-31&"
                     "sip=10.0.0.1-10.0.0.9&spr=https&sig=ab+c/d=",
                     0));
  for (const std::string_view bad : {
           "",
           "?sv=2026-04-06&sr=c&sp=cw&se=2026-12-31&sig=x",
           "sr=c&sp=cw&se=2026-12-31&sig=x",
           "sv=2026-04-06&sp=cw&se=2026-12-31&sig=x",
           "sv=2026-04-06&sr=c&sp=cw&se=2026-12-31",
           "sv=2026-04-06&sr=b&sp=cw&se=2026-12-31&sig=x",
           "sv=2026-04-06&sr=d&sp=cw&se=2026-12-31&sig=x",
           "sv=2026-04-06&sr=c&sp=cw&sig=x",
           "sv=2026-04-06&sr=c&se=2026-12-31&sig=x",
           "sv=2026-04-06&sr=c&sp=cw&se=2026-12-31T23:59:59&sig=x",
           "sv=2026-04-06&sr=c&sp=cw&se=2026-12-31T23:59:59.1234567Z&sig=x",
           "sv=2026-04-06&sr=c&sp=cw&se=2026-12-31%3B&sig=x",
           "sv=2026-04-06&sr=c&sp=cw&se=2026-12-31&spr=http&sig=x",
           "sv=2026-04-06&sr=c&sp=cw&se=2026-12-31&spr=https%2Chttp&sig=x",
           "sv=2026-04-06&sr=c&sp=cw&se=2026-12-31&skoid=x&sig=x",
           "sv=2026-04-06&ss=b&srt=co&sp=cw&se=2026-12-31&sig=x",
           "sv=2026-04-06&srt=co&sr=c&sp=cw&se=2026-12-31&sig=x",
           "sv=2026-04-06&sr=c&sp=cw&se=2026-12-31&sig=a b",
           "sv=2026-04-06&sr=c&sp=cw&se=2026-12-31&sig=",
           "sv=2026-04-06&sr=c&sp=cw&se=2026-12-31&sig=x&",
           "sv=2026-04-06&&sr=c&sp=cw&se=2026-12-31&sig=x",
           "sv=1&sv=2&sr=c&sp=cw&se=2026-12-31&sig=x",
           "sv=2026-04-06&st=1&st=2&sr=c&sp=cw&se=2026-12-31&sig=x",
           "sv=2026-04-06&sr=c&sp=cw&se=2026-12-31&sig=x#y",
       })
    CHECK(!validate_sas(bad, 0));
  // 512 bytes in total, never more.
  const std::string pad = "&x=";
  const std::string longest =
      std::string(kSas) + pad +
      std::string(kMaxSas - kSas.size() - pad.size(), 'a');
  CHECK(longest.size() == kMaxSas && validate_sas(longest, 0));
  CHECK(!validate_sas(longest + "a", 0));
  static_assert(kMaxSas == 512 && kMaxSasLine == 256);
}

std::optional<std::string_view> header_of(std::span<const Header> headers,
                                          std::string_view name) {
  for (const Header &h : headers)
    if (h.name == name)
      return h.value;
  return std::nullopt;
}

void test_requests() {
  CHECK(std::string_view(format_http_date(1793091907)->data(),
                         kHttpDateBytes) == "Tue, 27 Oct 2026 09:05:07 GMT");
  CHECK(std::string_view(format_http_date(1577836800)->data(),
                         kHttpDateBytes) == "Wed, 01 Jan 2020 00:00:00 GMT");
  CHECK(std::string_view(format_http_date(4102444799)->data(),
                         kHttpDateBytes) == "Thu, 31 Dec 2099 23:59:59 GMT");
  CHECK(!format_http_date(1577836799));
  CHECK(!format_http_date(4102444800));

  const PutParams base{
      .kind = ObjectKind::Parquet,
      .key = "air/thing=x/a.parquet",
      .payload_sha256_hex = kEmpty,
      .amz_date = kDate,
      .keys = {.access_key_id = kStaticKeyId,
               .secret_access_key = kStaticSecret},
  };
  // Path and virtual host canonical requests, pinned by the separate Python
  // SigV4 that also reproduces the source.coop pins below.
  {
    Target path = kAwsTarget;
    path.style = AddressStyle::Path;
    TeeSha256 tee;
    PutRequest req;
    CHECK(req.build(tee, resolved(path), base).has_value());
    CHECK(tee.first_ ==
          "PUT\n/opensensor-test/air/thing%3Dx/a.parquet\n\n"
          "content-type:application/vnd.apache.parquet\n"
          "host:s3.eu-central-1.amazonaws.com\nif-none-match:*\n"
          "x-amz-content-sha256:" +
              std::string(kEmpty) +
              "\nx-amz-date:20150830T123600Z\n\ncontent-type;host;if-none-"
              "match;x-amz-content-sha256;x-amz-date\n" +
              std::string(kEmpty));
    CHECK(header_of(req.headers(), "authorization") ==
          "AWS4-HMAC-SHA256 Credential=AKIAIOSFODNN7EXAMPLE/20150830/"
          "eu-central-1/s3/aws4_request, SignedHeaders=content-type;host;"
          "if-none-match;x-amz-content-sha256;x-amz-date, Signature="
          "3d24fdcbb0ded2a041ebc37b9f79dc799c80976800620536b956cb029776dff3");
    const HttpRequest http = req.http(0, nullptr);
    CHECK(http.host == "s3.eu-central-1.amazonaws.com" &&
          http.path == "/opensensor-test/air/thing%3Dx/a.parquet" &&
          http.scheme == Scheme::Https && http.port == 0 && http.query.empty());
  }
  {
    TeeSha256 tee;
    PutRequest req;
    CHECK(req.build(tee, resolved(kAwsTarget), base).has_value());
    CHECK(tee.first_ ==
          "PUT\n/air/thing%3Dx/a.parquet\n\n"
          "content-type:application/vnd.apache.parquet\n"
          "host:opensensor-test.s3.eu-central-1.amazonaws.com\n"
          "if-none-match:*\nx-amz-content-sha256:" +
              std::string(kEmpty) +
              "\nx-amz-date:20150830T123600Z\n\ncontent-type;host;if-none-"
              "match;x-amz-content-sha256;x-amz-date\n" +
              std::string(kEmpty));
    CHECK(header_of(req.headers(), "authorization") ==
          "AWS4-HMAC-SHA256 Credential=AKIAIOSFODNN7EXAMPLE/20150830/"
          "eu-central-1/s3/aws4_request, SignedHeaders=content-type;host;"
          "if-none-match;x-amz-content-sha256;x-amz-date, Signature="
          "c5a39128ed584747904adfaee7b22a527b72dae2f81763cebec40dc27e66f85f");
    const HttpRequest http = req.http(0, nullptr);
    CHECK(http.host == "opensensor-test.s3.eu-central-1.amazonaws.com" &&
          http.path == "/air/thing%3Dx/a.parquet");
    // A static key sends no token header at all.
    CHECK(!header_of(req.headers(), "x-amz-security-token"));
    CHECK(!header_of(req.headers(), "host"));
    req.wipe();
    CHECK(req.headers().empty() && req.host_header().empty());
  }
  // Only the SourceCoop STS session has a token. An s3 target stores none,
  // so a token there is refused, and SourceCoop without one is refused too.
  {
    PutParams p = base;
    p.keys.session_token = "EXAMPLEsessionTOKEN";
    RefSha256 hash;
    PutRequest req;
    for (const Target &t : {kAwsTarget, kMinioTarget, kGcsTarget})
      CHECK(req.build(hash, resolved(t), p).error() == RequestError::BadToken);
    CHECK(req.build(hash, resolved(kCoopTarget), p).has_value());
    CHECK(header_of(req.headers(), "x-amz-security-token") ==
          "EXAMPLEsessionTOKEN");
    CHECK(header_of(req.headers(), "authorization")
              ->find("x-amz-date;x-amz-security-token, ") !=
          std::string_view::npos);
    CHECK(req.build(hash, resolved(kCoopTarget), base).error() ==
          RequestError::BadToken);
  }
  // Content type and create only per object kind. The Collection, README
  // and AGENTS.md overwrite, Parquet and Items never do.
  struct KindCase {
    ObjectKind kind;
    std::string_view type;
    bool create_only;
  };
  for (const KindCase &c :
       {KindCase{ObjectKind::Parquet, "application/vnd.apache.parquet", true},
        KindCase{ObjectKind::Sidecar, "application/json", true},
        KindCase{ObjectKind::Collection, "application/json", false},
        KindCase{ObjectKind::Readme, "text/markdown", false},
        KindCase{ObjectKind::Agents, "text/markdown", false}}) {
    CHECK(create_only(c.kind) == c.create_only);
    CHECK(content_type_of(c.kind) == c.type);
    PutParams p = base;
    p.kind = c.kind;
    RefSha256 hash;
    PutRequest req;
    for (const Target &t : {kAwsTarget, kMinioTarget, kCoopTarget}) {
      PutParams q = p;
      if (t.kind == TargetKind::SourceCoop)
        q.keys.session_token = "EXAMPLEsessionTOKEN";
      CHECK(req.build(hash, resolved(t), q).has_value());
      CHECK(header_of(req.headers(), "content-type") == c.type);
      CHECK(header_of(req.headers(), "if-none-match").has_value() ==
            c.create_only);
      CHECK(!header_of(req.headers(), "x-goog-if-generation-match"));
    }
    CHECK(req.build(hash, resolved(kGcsTarget), p).has_value());
    CHECK(!header_of(req.headers(), "if-none-match"));
    CHECK(
        header_of(req.headers(), "x-goog-if-generation-match") ==
        (c.create_only ? std::optional<std::string_view>("0") : std::nullopt));
    PutParams az = p;
    az.sas = kSas;
    az.http_date = "Tue, 27 Oct 2026 09:05:07 GMT";
    CHECK(req.build(hash, resolved(kAzureTarget), az).has_value());
    CHECK(header_of(req.headers(), "content-type") == c.type);
    CHECK(header_of(req.headers(), "if-none-match").has_value() ==
          c.create_only);
  }
  // Off and the B2 default send no precondition at all.
  {
    Target off = kAwsTarget;
    off.create_only = CreateOnlyMode::Off;
    RefSha256 hash;
    PutRequest req;
    CHECK(req.build(hash, resolved(off), base).has_value());
    CHECK(!header_of(req.headers(), "if-none-match"));
  }
  // The signed Host carries a port the URL names, as esp_http_client sends.
  {
    TeeSha256 tee;
    PutRequest req;
    CHECK(req.build(tee, resolved(kMinioTarget), base).has_value());
    CHECK(req.host_header() == "192.168.1.20:9000");
    CHECK(tee.first_.find("\nhost:192.168.1.20:9000\n") != std::string::npos);
    const HttpRequest http = req.http(0, nullptr);
    CHECK(http.scheme == Scheme::Http && http.host == "192.168.1.20" &&
          http.port == 9000 &&
          http.path == "/opensensor/air/thing%3Dx/a.parquet");
    // An explicit :443 is the https default, so the Host has no port.
    Target tls = kAwsTarget;
    tls.flavor = S3Flavor::Generic;
    tls.endpoint = "https://s3.example.org:443";
    CHECK(req.build(tee, resolved(tls), base).has_value());
    CHECK(req.host_header() == "opensensor-test.s3.example.org");
    tls.endpoint = "https://s3.example.org:8443";
    CHECK(req.build(tee, resolved(tls), base).has_value());
    CHECK(req.host_header() == "opensensor-test.s3.example.org:8443");
  }
  // Azure Put Blob. Nothing signed here, the SAS is the query.
  {
    PutParams p = base;
    p.http_date = "Tue, 27 Oct 2026 09:05:07 GMT";
    p.sas = kSas;
    RefSha256 hash;
    PutRequest req;
    CHECK(req.build(hash, resolved(kAzureTarget), p).has_value());
    const auto h = req.headers();
    CHECK(h.size() == 5);
    CHECK(h[0].name == "content-type" &&
          h[0].value == "application/vnd.apache.parquet");
    CHECK(h[1].name == "if-none-match" && h[1].value == "*");
    CHECK(h[2].name == "x-ms-blob-type" && h[2].value == "BlockBlob");
    CHECK(h[3].name == "x-ms-date" &&
          h[3].value == "Tue, 27 Oct 2026 09:05:07 GMT");
    CHECK(h[4].name == "x-ms-version" && h[4].value == "2026-04-06");
    const HttpRequest http = req.http(9, nullptr);
    CHECK(http.method == "PUT" && http.scheme == Scheme::Https &&
          http.host == "acct.blob.core.windows.net" &&
          http.path == "/opensensor/air/thing%3Dx/a.parquet" &&
          http.query == kSas && http.body_bytes == 9);
    for (const Header &x : h)
      CHECK(x.value.find("sig=") == std::string_view::npos);
    // A SAS that cannot overwrite is refused for every object, since the
    // Collection overwrites.
    p.kind = ObjectKind::Collection;
    p.sas = "sv=2026-04-06&sr=c&sp=c&se=2026-12-31&sig=EXAMPLEsig%3D";
    CHECK(req.build(hash, resolved(kAzureTarget), p).error() ==
          RequestError::BadSas);
    CHECK(req.headers().empty());
    p.kind = ObjectKind::Parquet;
    CHECK(req.build(hash, resolved(kAzureTarget), p).error() ==
          RequestError::BadSas);
    p.sas = kSas;
    CHECK(req.build(hash, resolved(kAzureTarget), p).has_value());
    p.sas = "sv=2026-04-06&sr=c&sp=r&se=2026-12-31&sig=EXAMPLEsig%3D";
    CHECK(req.build(hash, resolved(kAzureTarget), p).error() ==
          RequestError::BadSas);
  }
  {
    RefSha256 hash;
    PutRequest req;
    for (const std::string_view key : {"", "/a", "a b", "a?b", "a%2Fb"}) {
      PutParams p = base;
      p.key = key;
      CHECK(req.build(hash, resolved(kAwsTarget), p).error() ==
            RequestError::BadKey);
    }
    PutParams p = base;
    p.keys.secret_access_key = "";
    CHECK(req.build(hash, resolved(kAwsTarget), p).error() ==
          RequestError::Sign);
  }

  // Replies per kind.
  using enum TargetKind;
  CHECK(classify_response(AzureSas, 201, "") == PutClass::Created);
  CHECK(classify_response(AzureSas, 409, "BlobAlreadyExists") ==
        PutClass::Exists);
  CHECK(classify_response(AzureSas, 412, "ConditionNotMet") ==
        PutClass::Exists);
  CHECK(classify_response(AzureSas, 409, "LeaseIdMissing") ==
        PutClass::Transient);
  CHECK(classify_response(AzureSas, 403, "AuthenticationFailed") ==
        PutClass::Auth);
  CHECK(classify_response(AzureSas, 403, "ExpiredToken") == PutClass::Auth);
  CHECK(classify_response(AzureSas, 503, "ServerBusy") == PutClass::Transient);
  CHECK(classify_response(AzureSas, 500, "OperationTimedOut") ==
        PutClass::Transient);
  CHECK(classify_response(S3, 200, "") == PutClass::Created);
  CHECK(classify_response(S3, 409, "BlobAlreadyExists") == PutClass::Transient);
  CHECK(classify_response(S3, 412, "PreconditionFailed") == PutClass::Exists);
  CHECK(classify_response(S3, 403, "ExpiredToken") == PutClass::Expired);
  CHECK(classify_response(SourceCoop, 403, "ExpiredToken") ==
        PutClass::Expired);
  CHECK(classify_response(S3, 401, "") == PutClass::Auth);
  CHECK(classify_response(S3, 503, "SlowDown") == PutClass::Transient);
  CHECK(classify_response(S3, 429, "") == PutClass::Transient);
}

// ---- Session against fakes ----------------------------------------------

struct FakeArchive final : Archive {
  std::map<std::string, std::string> files;
  bool fail_list = false;
  int reads = 0;
  bool list(NextFile &next) override {
    if (fail_list)
      return false;
    for (const auto &[name, data] : files)
      next.offer(name, data.size());
    return true;
  }
  std::expected<std::size_t, IoError>
  read(std::string_view name, std::uint64_t offset,
       std::span<std::uint8_t> out) override {
    ++reads;
    const auto it = files.find(std::string(name));
    if (it == files.end() || offset > it->second.size())
      return std::unexpected(IoError::Failed);
    const std::size_t n =
        std::min<std::size_t>(out.size(), it->second.size() - offset);
    std::memcpy(out.data(), it->second.data() + offset, n);
    return n;
  }
};

// Stores the ledger as the real text format and scans it like the device.
struct FakeLedger final : Ledger {
  std::string text;
  bool fail_append = false;
  bool contains(std::string_view name) const override {
    LedgerScan scan(name);
    scan.feed(text);
    scan.finish();
    return scan.found();
  }
  bool append(const LedgerEntry &entry) override {
    if (fail_append)
      return false;
    if (!text.empty() && text.back() != '\n')
      text += '\n';
    std::array<char, kLedgerLineMax> line{};
    const auto n = format_ledger_line(entry, line);
    if (!n)
      return false;
    text.append(line.data(), *n);
    return true;
  }
};

constexpr std::string_view kApiKey = "<sck-key>";

// Signatures of every PUT the session tests make. They were computed by a
// separate Python SigV4 written from the AWS spec, not by this signer. The
// first one also matches the independent review of #129.
std::string_view expected_signature(std::string_view tail,
                                    std::string_view date) {
  constexpr std::string_view kName =
      "_0123456789abcdef0123456789abcdef_0-59-0.parquet";
  const std::string day26 = "/day%3D26/data_2300" + std::string(kName);
  const std::string day27 = "/day%3D27/data_0905" + std::string(kName);
  if (tail == day26 && date == "20261027T090507Z")
    return "69dd2231b35cbcc137c57d10eeb9d27bc673b3552adebd8e404a44108bb0caee";
  if (tail == day27 && date == "20261027T090507Z")
    return "55fb4093e202d73dfb0d2debed58c56db3ce126bde73c44b4f085551ea5cb66b";
  if (tail == day27 && date == "20261027T090607Z")
    return "06f7197886ad05c3d38b22998cf5a761f074f398e0378137c165b56ebf45949a";
  return {};
}

struct FakeCloud final : Transport {
  int signatures_checked = 0;
  std::map<std::string, std::string> objects;
  int sts_calls = 0;
  int put_calls = 0;
  int sts_status = 200;
  std::string sts_body = std::string(kStsOk);
  int put_status = 0; // 0 means behave like S3
  std::string put_body;
  bool fail_transport = false;
  std::vector<std::string> seen; // every path and header value sent

  std::expected<HttpResponse, TransportError>
  send(const HttpRequest &r, std::span<char> out) override {
    if (fail_transport)
      return std::unexpected(TransportError::Connect);
    seen.emplace_back(r.path);
    for (const Header &h : r.headers) {
      seen.emplace_back(h.name);
      seen.emplace_back(h.value);
    }
    CHECK(r.host == "data.source.coop" && r.scheme == Scheme::Https &&
          r.port == 0 && r.query.empty());
    std::string body{};
    std::array<std::uint8_t, 7> buf{};
    while (body.size() < r.body_bytes) {
      const auto got = r.body->read(body.size(), buf);
      if (!got || *got == 0)
        return std::unexpected(TransportError::Body);
      body.append(reinterpret_cast<const char *>(buf.data()), *got);
    }
    HttpResponse resp;
    const auto reply = [&](int status, std::string_view text) {
      resp.status = status;
      resp.body_bytes = std::min(text.size(), out.size());
      resp.truncated = text.size() > out.size();
      std::memcpy(out.data(), text.data(), resp.body_bytes);
      return resp;
    };
    if (r.method == "POST") {
      ++sts_calls;
      CHECK(r.path == "/.sts");
      CHECK(body.find("WebIdentityToken=%3Csck-key%3E") != std::string::npos);
      return reply(sts_status, sts_body);
    }
    ++put_calls;
    CHECK(r.method == "PUT");
    const std::string prefix =
        "/walkthru-earth/opensensor-space/dev/opensensor-space-firmware/"
        "cores3/thing%3D";
    CHECK(std::string_view(r.path).starts_with(prefix));
    bool if_none_match = false;
    bool token = false;
    std::string_view date;
    std::string_view auth;
    for (const Header &h : r.headers) {
      if_none_match |= h.name == "if-none-match" && h.value == "*";
      token |= h.name == "x-amz-security-token" &&
               h.value == "AQoDYXdzEE0a8ANXXXXXXXXNO1ewxE5TijQyp+IEXAMPLE";
      if (h.name == "x-amz-date")
        date = h.value;
      if (h.name == "authorization")
        auth = h.value;
    }
    CHECK(if_none_match && token);
    // The whole Authorization value is pinned, so any signer change fails.
    const std::string_view tail = std::string_view(r.path).substr(
        std::string_view(r.path).find("/day%3D"));
    const std::string_view signature = expected_signature(tail, date);
    CHECK(!signature.empty());
    CHECK(auth == std::string("AWS4-HMAC-SHA256 Credential="
                              "ASIAIOSFODNN7EXAMPLE/20261027/us-west-2/s3/"
                              "aws4_request, SignedHeaders=content-type;"
                              "host;if-none-match;x-amz-content-sha256;"
                              "x-amz-date;x-amz-security-token, "
                              "Signature=") +
                      std::string(signature));
    ++signatures_checked;
    if (put_status != 0)
      return reply(put_status, put_body);
    if (objects.contains(std::string(r.path)))
      return reply(412, "<Error><Code>PreconditionFailed</Code></Error>");
    objects[std::string(r.path)] = body;
    resp = reply(200, "");
    constexpr std::string_view etag = "\"9b2cf535f27731c974343645a3985328\"";
    std::memcpy(resp.etag.data(), etag.data(), etag.size());
    resp.etag_bytes = etag.size();
    return resp;
  }
};

// The board segment stays "cores3" here and in FakeCloud above. It is part
// of the signed path, so the footer slug would move the pinned signatures.
// test_policy, test_admission and test_board_slugs use the footer slugs.
const SessionConfig kConfig{
    .target = kCoopTarget,
    .destination = {.tree = Tree::Dev, .board = "cores3", .prod_prefix = ""},
    .role_arn = "arn:aws:iam::example--board:role/FullAccess",
    .session_name = "cores3",
    .secrets = {.api_key = kApiKey},
};

// 2026-10-27T09:05:07Z, inside the STS credential lifetime above.
constexpr std::int64_t kNow = 1793091907;

Inputs running(std::uint64_t mono_ms = 1000, std::uint32_t generation = 1) {
  return {.enabled = true,
          .clock = ClockSource::Network,
          .network_up = true,
          .mono_ms = mono_ms,
          .key_generation = generation};
}

FakeArchive sample_archive() {
  FakeArchive a;
  a.files[dated(27, 905)] = std::string(3000, 'b');
  a.files[dated(26, 2300)] = std::string(2500, 'a');
  a.files[std::string(kThing) + "/unsynced/boot=ab/data_unsynced_ab_0-3-0."
                                "parquet"] = "u";
  a.files[std::string(kThing) +
          "/year=2026/month=10/day=27/data_1000_ab_1-2-ab-00000001.partial"] =
      "p";
  return a;
}

// #144 upload order, through the real ledger text and LedgerScan.
struct Planner {
  std::vector<Candidate> files;
  FakeLedger ledger{};
  PlanInputs in{.own_thing = kThingId, .collection_due = true};

  [[nodiscard]] std::optional<NextObject> next() const {
    return plan_next(ledger, files, in);
  }
  // Records the planned object as the session does after a 2xx or a 412.
  void record(const NextObject &o) {
    CHECK(ledger.append({.name = o.name, .bytes = o.bytes, .etag = "-"}));
  }
};

ObjectKind kind_of(std::string_view name, std::string_view collection) {
  if (name == collection)
    return ObjectKind::Collection;
  return name.ends_with(".json") ? ObjectKind::Sidecar : ObjectKind::Parquet;
}

void test_plan() {
  const std::string p1 = dated(26, 2300);
  const std::string p2 = dated(27, 905);
  const std::string s1 = sidecar_of(p1);
  const std::string s2 = sidecar_of(p2);
  const std::string col = collection_of(kThingId);
  const std::string other = collection_of(kOtherThingId);
  const std::string partial = s2 + ".partial";
  const std::string unsynced = std::string(kThing) +
                               "/unsynced/boot=ab/data_unsynced_ab_0-3-0."
                               "parquet";

  // Every order of the listing gives the same sequence. Parquet, record,
  // sidecar, record, oldest file first, Collection last.
  std::vector<Candidate> files = {
      {.name = col, .bytes = 50},     {.name = s2, .bytes = 20},
      {.name = p2, .bytes = 300},     {.name = other, .bytes = 50},
      {.name = s1, .bytes = 10},      {.name = partial, .bytes = 5},
      {.name = unsynced, .bytes = 7}, {.name = p1, .bytes = 200},
  };
  const std::array<std::string, 5> expected = {p1, s1, p2, s2, col};
  // A fixed seed, so a failure repeats.
  std::mt19937 shuffle_rng(144);
  for (int orders = 0; orders < 500; ++orders) {
    std::ranges::shuffle(files, shuffle_rng);
    Planner plan{.files = files};
    for (const std::string &want : expected) {
      const auto o = plan.next();
      CHECK(o && o->name == want);
      CHECK(o->kind == kind_of(want, col));
      CHECK(o->if_none_match == (o->kind != ObjectKind::Collection));
      CHECK(o->content_type == content_type_of(o->kind));
      if (o->kind == ObjectKind::Collection)
        plan.in.collection_due = false;
      else
        plan.record(*o);
    }
    CHECK(!plan.next());
  }

  // A sidecar is never returned before its Parquet is recorded, even when
  // the Parquet is missing from the listing.
  {
    Planner plan{
        .files = {{.name = s1, .bytes = 10}, {.name = col, .bytes = 1}}};
    const auto o = plan.next();
    CHECK(o && o->kind == ObjectKind::Collection);
    plan.in.collection_due = false;
    CHECK(!plan.next());
  }
  // An older sidecar goes before a newer Parquet, and a newer sidecar waits
  // for its own Parquet.
  {
    Planner plan{.files = {{.name = s2, .bytes = 1},
                           {.name = p2, .bytes = 1},
                           {.name = s1, .bytes = 1}}};
    CHECK(plan.ledger.append({.name = p1, .bytes = 1, .etag = "-"}));
    auto o = plan.next();
    CHECK(o && o->name == s1);
    plan.record(*o);
    o = plan.next();
    CHECK(o && o->name == p2);
  }
  // Empty files and another Thing's Collection are skipped, and no
  // Collection goes while collection_due is clear.
  {
    Planner plan{.files = {{.name = p1, .bytes = 0},
                           {.name = other, .bytes = 5},
                           {.name = col, .bytes = 0}}};
    CHECK(!plan.next());
    plan.files.push_back({.name = col, .bytes = 5});
    plan.in.collection_due = false;
    CHECK(!plan.next());
    plan.in.collection_due = true;
    const auto o = plan.next();
    CHECK(o && o->name == col && !o->if_none_match);
    // No own Thing admits no Collection.
    plan.in.own_thing = {};
    CHECK(!plan.next());
  }

  // A sidecar is ordered by its Parquet's file time, so an older Parquet that
  // shows up late goes before a newer sidecar that is already pending.
  {
    Planner plan{.files = {{.name = s2, .bytes = 1}, {.name = p1, .bytes = 1}}};
    CHECK(plan.ledger.append({.name = p2, .bytes = 1, .etag = "-"}));
    const auto o = plan.next();
    CHECK(o && o->name == p1);
  }
  // File time decides, not name order. The other Thing's id sorts first, but
  // its files are newer, so the own Thing's older Parquet goes first, and
  // only then the other Thing's Parquet and its sidecar.
  {
    const std::string own_old = dated(26, 2300);
    const std::string other_new =
        replace(dated(28, 100), kThing, "thing=" + std::string(kOtherThingId));
    const std::string other_side = sidecar_of(other_new);
    CHECK(other_new < own_old);
    Planner plan{.files = {{.name = other_new, .bytes = 1},
                           {.name = other_side, .bytes = 1},
                           {.name = own_old, .bytes = 1}}};
    for (const std::string &want : {own_old, other_new, other_side}) {
      const auto o = plan.next();
      CHECK(o && o->name == want);
      plan.record(*o);
    }
    CHECK(!plan.next());
  }
  // A short boot id pair goes like any other, Parquet then sidecar.
  {
    const std::string sp =
        replace(p1, "_0123456789abcdef0123456789abcdef_", "_ab_");
    const std::string ss = sidecar_of(sp);
    Planner plan{.files = {{.name = ss, .bytes = 1}, {.name = sp, .bytes = 1}}};
    auto o = plan.next();
    CHECK(o && o->name == sp);
    plan.record(*o);
    o = plan.next();
    CHECK(o && o->name == ss && o->kind == ObjectKind::Sidecar);
    plan.record(*o);
    CHECK(!plan.next());
  }

  // Torn tail. A power cut stopped the Parquet line before its newline. On
  // reload LedgerScan drops it, so the Parquet goes again (a 412 records it)
  // and its sidecar still waits.
  const Planner pair{
      .files = {{.name = p1, .bytes = 200}, {.name = s1, .bytes = 10}}};
  std::array<char, kLedgerLineMax> line{};
  const auto n = format_ledger_line(
      {.name = p1, .bytes = 200, .crc32 = 0, .etag = "-"}, line);
  CHECK(n.has_value());
  for (const std::size_t cut : {*n - 1, *n / 2, std::size_t{1}}) {
    Planner torn = pair;
    const std::string bytes(line.data(), cut);
    torn.ledger.text = bytes;
    LedgerScan scan(p1);
    scan.feed(torn.ledger.text);
    scan.finish();
    CHECK(scan.torn_tail() && !scan.found());
    auto o = torn.next();
    CHECK(o && o->name == p1 && o->if_none_match);
    torn.record(*o);
    // The appender starts a new line after the torn bytes.
    CHECK(torn.ledger.text.starts_with(bytes + "\n"));
    o = torn.next();
    CHECK(o && o->name == s1 && o->if_none_match);
    torn.record(*o);
    CHECK(!torn.next());
  }
  // The sidecar line torn instead. The Parquet stays recorded and only the
  // sidecar goes again.
  Planner torn = pair;
  CHECK(torn.ledger.append({.name = p1, .bytes = 200, .etag = "-"}));
  const auto m = format_ledger_line(
      {.name = s1, .bytes = 10, .crc32 = 0, .etag = "-"}, line);
  CHECK(m.has_value());
  torn.ledger.text.append(line.data(), *m - 1);
  const auto o = torn.next();
  CHECK(o && o->name == s1 && o->if_none_match);
}

void test_session_happy_and_rerun() {
  RefSha256 hash;
  FakeArchive archive = sample_archive();
  const auto before = archive.files;
  FakeLedger ledger;
  FakeCloud cloud;
  {
    Session s(kConfig, hash, cloud, archive, ledger);
    auto r = s.step(running(), kNow);
    CHECK(r.gate == Gate::Run && r.outcome == Outcome::Uploaded);
    CHECK(cloud.sts_calls == 1 && cloud.put_calls == 1);
    // Oldest first.
    CHECK(cloud.objects.begin()->first.ends_with(
        "day%3D26/data_2300_0123456789abcdef0123456789abcdef_0-59-0.parquet"));
    CHECK(cloud.objects.begin()->second == std::string(2500, 'a'));
    r = s.step(running(2000), kNow + 60);
    CHECK(r.outcome == Outcome::Uploaded);
    CHECK(cloud.sts_calls == 1 && cloud.put_calls == 2);
    r = s.step(running(3000), kNow + 120);
    CHECK(r.outcome == Outcome::NothingPending);
    CHECK(cloud.put_calls == 2 && cloud.signatures_checked == 2);
  }
  CHECK(ledger.text.find(dated(26, 2300) + " 2500 ") == 0);
  CHECK(ledger.text.find(" 9b2cf535f27731c974343645a3985328 ") !=
        std::string::npos);
  // A re-run, even after a reboot, uploads nothing new.
  {
    Session again(kConfig, hash, cloud, archive, ledger);
    const auto r = again.step(running(), kNow);
    CHECK(r.outcome == Outcome::NothingPending);
    CHECK(cloud.put_calls == 2 && cloud.sts_calls == 1);
  }
  // The archive is never deleted, renamed or relabelled.
  CHECK(archive.files == before);
  // The API key only ever travels in the STS body.
  for (const std::string &s : cloud.seen)
    CHECK(s.find("sck") == std::string::npos);
}

void test_session_lost_ledger_records_412() {
  RefSha256 hash;
  FakeArchive archive = sample_archive();
  FakeLedger first;
  FakeCloud cloud;
  Session a(kConfig, hash, cloud, archive, first);
  CHECK(a.step(running(), kNow).outcome == Outcome::Uploaded);
  // The ledger is gone. The server says 412 and the ledger learns it.
  FakeLedger fresh;
  Session b(kConfig, hash, cloud, archive, fresh);
  CHECK(b.step(running(), kNow).outcome == Outcome::AlreadyUploaded);
  CHECK(fresh.text.find(dated(26, 2300) + " 2500 ") == 0);
  CHECK(fresh.text.find(" - ") != std::string::npos);
  CHECK(b.step(running(2000), kNow).outcome == Outcome::Uploaded);
  CHECK(b.step(running(3000), kNow).outcome == Outcome::NothingPending);
  // A failed append is retried, and the retry is a 412.
  FakeLedger flaky;
  flaky.fail_append = true;
  Session c(kConfig, hash, cloud, archive, flaky);
  CHECK(c.step(running(), kNow).outcome == Outcome::Transient);
  flaky.fail_append = false;
  CHECK(c.step(running(1000 + 30000), kNow).outcome ==
        Outcome::AlreadyUploaded);
  // A torn last line is fenced off by the next append.
  FakeLedger torn;
  torn.text = "thing=x/year=2026/month=10/day=26/data_23";
  Session d(kConfig, hash, cloud, archive, torn);
  CHECK(d.step(running(), kNow).outcome == Outcome::AlreadyUploaded);
  CHECK(torn.contains(dated(26, 2300)));
}

void test_session_gates() {
  RefSha256 hash;
  FakeArchive archive = sample_archive();
  FakeLedger ledger;
  FakeCloud cloud;
  Session s(kConfig, hash, cloud, archive, ledger);
  Inputs in = running();
  in.enabled = false;
  CHECK(s.step(in, kNow).gate == Gate::Disabled);
  in = running();
  in.clock = ClockSource::Rtc;
  CHECK(s.step(in, kNow).gate == Gate::ClockUntrusted);
  in = running();
  in.network_up = false;
  CHECK(s.step(in, kNow).gate == Gate::Offline);
  CHECK(cloud.sts_calls == 0 && cloud.put_calls == 0 && archive.reads == 0);
}

void test_session_auth_stops() {
  RefSha256 hash;
  FakeArchive archive = sample_archive();
  FakeLedger ledger;
  {
    // A revoked key, STS says InvalidIdentityToken.
    FakeCloud cloud;
    cloud.sts_status = 400;
    cloud.sts_body = std::string(kStsDenied);
    Session s(kConfig, hash, cloud, archive, ledger);
    CHECK(s.step(running(), kNow).outcome == Outcome::AuthRejected);
    for (int i = 0; i < 50; ++i)
      CHECK(s.step(running(1000 + i * 3600000ULL), kNow).gate == Gate::Stopped);
    CHECK(cloud.sts_calls == 1 && cloud.put_calls == 0);
    // A new key resumes.
    cloud.sts_status = 200;
    cloud.sts_body = std::string(kStsOk);
    CHECK(s.step(running(5000, 2), kNow).outcome == Outcome::Uploaded);
    CHECK(cloud.sts_calls == 2);
  }
  {
    // S3 refuses the credentials. Stop and drop them.
    FakeCloud cloud;
    cloud.put_status = 403;
    cloud.put_body = "<Error><Code>AccessDenied</Code></Error>";
    Session s(kConfig, hash, cloud, archive, ledger);
    CHECK(s.step(running(), kNow).outcome == Outcome::AuthRejected);
    CHECK(!s.has_credentials());
    CHECK(s.step(running(1ULL << 40), kNow).gate == Gate::Stopped);
    CHECK(cloud.put_calls == 1);
  }
  {
    // Expired credentials refresh after a backoff, never stop.
    FakeCloud cloud;
    cloud.put_status = 403;
    cloud.put_body = "<Error><Code>ExpiredToken</Code></Error>";
    FakeLedger l;
    Session s(kConfig, hash, cloud, archive, l);
    CHECK(s.step(running(), kNow).outcome == Outcome::Transient);
    CHECK(!s.has_credentials());
    CHECK(s.step(running(2000), kNow).gate == Gate::BackingOff);
    cloud.put_status = 0;
    CHECK(s.step(running(1000 + 30000), kNow).outcome == Outcome::Uploaded);
    CHECK(cloud.sts_calls == 2);
  }
  {
    // A 400 the server will never accept stops instead of looping.
    FakeCloud cloud;
    cloud.put_status = 400;
    cloud.put_body = "<Error><Code>BadDigest</Code></Error>";
    FakeLedger l;
    Session s(kConfig, hash, cloud, archive, l);
    CHECK(s.step(running(), kNow).outcome == Outcome::RequestRejected);
    CHECK(s.step(running(1ULL << 40), kNow).gate == Gate::Stopped);
  }
}

void test_session_transient_and_refresh() {
  RefSha256 hash;
  FakeArchive archive = sample_archive();
  FakeLedger ledger;
  FakeCloud cloud;
  Session s(kConfig, hash, cloud, archive, ledger);
  cloud.fail_transport = true;
  CHECK(s.step(running(), kNow).outcome == Outcome::Transient);
  CHECK(s.step(running(2000), kNow).gate == Gate::BackingOff);
  cloud.fail_transport = false;
  cloud.put_status = 503;
  CHECK(s.step(running(31000), kNow).outcome == Outcome::Transient);
  CHECK(s.state().failures == 2);
  CHECK(s.step(running(31000 + 59999), kNow).gate == Gate::BackingOff);
  cloud.put_status = 0;
  CHECK(s.step(running(31000 + 60000), kNow).outcome == Outcome::Uploaded);
  CHECK(s.state().failures == 0);
  const int sts = cloud.sts_calls;
  // Close to expiry the credentials refresh before the next PUT.
  CHECK(s.step(running(200000), 1793095200 - 200).outcome ==
        Outcome::Transient); // the fresh STS reply also expires too soon
  CHECK(cloud.sts_calls == sts + 1);
  archive.fail_list = true;
  CHECK(s.step(running(1ULL << 30), kNow).outcome == Outcome::Transient);
}

void test_session_config_guard() {
  RefSha256 hash;
  FakeArchive archive = sample_archive();
  FakeLedger ledger;
  FakeCloud cloud;
  SessionConfig bad = kConfig;
  bad.destination.prod_prefix = "elsewhere/";
  Session s(bad, hash, cloud, archive, ledger);
  CHECK(s.step(running(), kNow).outcome == Outcome::RequestRejected);
  CHECK(s.step(running(1ULL << 40), kNow).gate == Gate::Stopped);
  CHECK(cloud.sts_calls == 0 && cloud.put_calls == 0);
  // A target that fails validation sends nothing, the key included.
  for (const std::string_view endpoint :
       {"https://sts.example.org", "http://data.source.coop"}) {
    SessionConfig moved = kConfig;
    moved.target.endpoint = endpoint;
    Session m(moved, hash, cloud, archive, ledger);
    CHECK(m.step(running(), kNow).outcome == Outcome::RequestRejected);
  }
  CHECK(cloud.sts_calls == 0 && cloud.put_calls == 0);
}

// Records every request of the non source.coop kinds and answers like the
// store would, created_status for a new key and exists_status after.
struct RecordingCloud final : Transport {
  struct Sent {
    std::string method;
    Scheme scheme = Scheme::Https;
    std::string host;
    std::uint16_t port = 0;
    std::string path;
    std::string query;
    std::vector<std::pair<std::string, std::string>> headers{};
    std::string body{};

    [[nodiscard]] std::optional<std::string> header(std::string_view n) const {
      for (const auto &[name, value] : headers)
        if (name == n)
          return value;
      return std::nullopt;
    }
  };
  std::vector<Sent> sent;
  std::map<std::string, std::string> objects;
  int created_status = 200;
  int exists_status = 412;
  std::string exists_body = "<Error><Code>PreconditionFailed</Code></Error>";
  int put_status = 0;
  std::string put_body;

  std::expected<HttpResponse, TransportError>
  send(const HttpRequest &r, std::span<char> out) override {
    Sent x{.method = std::string(r.method),
           .scheme = r.scheme,
           .host = std::string(r.host),
           .port = r.port,
           .path = std::string(r.path),
           .query = std::string(r.query)};
    for (const Header &h : r.headers)
      x.headers.emplace_back(h.name, h.value);
    std::array<std::uint8_t, 11> buf{};
    while (x.body.size() < r.body_bytes) {
      const auto got = r.body->read(x.body.size(), buf);
      if (!got || *got == 0)
        return std::unexpected(TransportError::Body);
      x.body.append(reinterpret_cast<const char *>(buf.data()), *got);
    }
    sent.push_back(x);
    HttpResponse resp;
    const auto reply = [&](int status, std::string_view text) {
      resp.status = status;
      resp.body_bytes = std::min(text.size(), out.size());
      std::memcpy(out.data(), text.data(), resp.body_bytes);
      return resp;
    };
    if (put_status != 0)
      return reply(put_status, put_body);
    const std::string where = x.host + x.path;
    if (objects.contains(where))
      return reply(exists_status, exists_body);
    objects[where] = x.body;
    return reply(created_status, "");
  }
};

const std::string kFirstObject =
    "dev/opensensor-space-firmware/cores3/"
    "thing%3D8d5b4f8e-0f6b-4b3e-9c55-2b8d0e7c1a10/year%3D2026/month%3D10/"
    "day%3D26/data_2300_0123456789abcdef0123456789abcdef_0-59-0.parquet";

SessionConfig static_config(const Target &target) {
  return {.target = target,
          .destination = {.tree = Tree::Dev, .board = "cores3"},
          .secrets = {.access_key_id = kStaticKeyId,
                      .secret_access_key = kStaticSecret}};
}

// Static keys, no STS and no token. Each Authorization is pinned by the
// separate Python SigV4 that reproduces expected_signature() above.
void test_session_static_keys() {
  struct Case {
    Target target;
    Scheme scheme;
    std::string_view host;
    std::uint16_t port;
    std::string path;
    std::string_view authorization;
    std::string_view precondition;
  };
  const Case cases[] = {
      {kAwsTarget, Scheme::Https,
       "opensensor-test.s3.eu-central-1.amazonaws.com", 0,
       "/air/" + kFirstObject,
       "AWS4-HMAC-SHA256 Credential=AKIAIOSFODNN7EXAMPLE/20261027/"
       "eu-central-1/s3/aws4_request, SignedHeaders=content-type;host;"
       "if-none-match;x-amz-content-sha256;x-amz-date, Signature="
       "8bfd4eded529da43ada7c691c66c5ae357de75a295ee677ed7fea2f081dd69c2",
       "if-none-match"},
      {kMinioTarget, Scheme::Http, "192.168.1.20", 9000,
       "/opensensor/" + kFirstObject,
       "AWS4-HMAC-SHA256 Credential=AKIAIOSFODNN7EXAMPLE/20261027/us-east-1/"
       "s3/aws4_request, SignedHeaders=content-type;host;if-none-match;"
       "x-amz-content-sha256;x-amz-date, Signature="
       "486d91667c050b399c5d69dcbb7c3263d2a03bf9161d7941107115d26759e7d1",
       "if-none-match"},
      {kGcsTarget, Scheme::Https, "storage.googleapis.com", 0,
       "/opensensor-gcs/air/" + kFirstObject,
       "AWS4-HMAC-SHA256 Credential=AKIAIOSFODNN7EXAMPLE/20261027/auto/s3/"
       "aws4_request, SignedHeaders=content-type;host;x-amz-content-sha256;"
       "x-amz-date;x-goog-if-generation-match, Signature="
       "95228c1358dc9c9c8d6307d398ae70e49db9fe6148d0f0f2a8e6868b45851c77",
       "x-goog-if-generation-match"},
  };
  for (const Case &c : cases) {
    RefSha256 hash;
    FakeArchive archive = sample_archive();
    FakeLedger ledger;
    RecordingCloud cloud;
    const SessionConfig config = static_config(c.target);
    Session s(config, hash, cloud, archive, ledger);
    CHECK(s.step(running(), kNow).outcome == Outcome::Uploaded);
    CHECK(cloud.sent.size() == 1);
    const auto &put = cloud.sent.front();
    CHECK(put.method == "PUT" && put.scheme == c.scheme && put.host == c.host &&
          put.port == c.port && put.path == c.path && put.query.empty());
    CHECK(put.header("authorization") == c.authorization);
    CHECK(put.header(c.precondition).has_value());
    CHECK(!put.header("x-amz-security-token"));
    CHECK(put.body == std::string(2500, 'a'));
    // A lost ledger learns the upload from the store's 412.
    FakeLedger fresh;
    Session again(config, hash, cloud, archive, fresh);
    CHECK(again.step(running(), kNow).outcome == Outcome::AlreadyUploaded);
    CHECK(cloud.sent.size() == 2);
  }
  {
    // A static key never sends a token. An ExpiredToken reply to an s3
    // target waits for the phone, the device cannot renew it.
    RefSha256 hash;
    FakeArchive archive = sample_archive();
    FakeLedger ledger;
    RecordingCloud cloud;
    SessionConfig config = static_config(kAwsTarget);
    Session s(config, hash, cloud, archive, ledger);
    CHECK(s.step(running(), kNow).outcome == Outcome::Uploaded);
    CHECK(!cloud.sent.front().header("x-amz-security-token"));
    cloud.put_status = 400;
    cloud.put_body = "<Error><Code>ExpiredToken</Code></Error>";
    CHECK(s.step(running(2000), kNow).outcome == Outcome::AuthRejected);
    CHECK(s.step(running(1ULL << 40), kNow).gate == Gate::Stopped);
  }
  {
    // No key, no request.
    RefSha256 hash;
    FakeArchive archive = sample_archive();
    FakeLedger ledger;
    RecordingCloud cloud;
    SessionConfig config = static_config(kAwsTarget);
    config.secrets.secret_access_key = "";
    Session s(config, hash, cloud, archive, ledger);
    CHECK(s.step(running(), kNow).outcome == Outcome::RequestRejected);
    // A key id no store could parse sends nothing.
    for (const std::string_view id : {"thing/01", "thing,01"}) {
      config = static_config(kAwsTarget);
      config.secrets.access_key_id = id;
      Session slash(config, hash, cloud, archive, ledger);
      CHECK(slash.step(running(), kNow).outcome == Outcome::RequestRejected);
    }
    // Plain http to a public address never leaves the device.
    config = static_config(kMinioTarget);
    config.target.endpoint = "http://8.8.8.8:9000";
    Session wan(config, hash, cloud, archive, ledger);
    CHECK(wan.step(running(), kNow).outcome == Outcome::RequestRejected);
    config.target.endpoint = "http://192.168.1.20:9000";
    config.target.allow_http_lan = false;
    Session closed(config, hash, cloud, archive, ledger);
    CHECK(closed.step(running(), kNow).outcome == Outcome::RequestRejected);
    CHECK(cloud.sent.empty());
  }
}

void test_session_azure() {
  RefSha256 hash;
  FakeArchive archive = sample_archive();
  FakeLedger ledger;
  RecordingCloud cloud;
  cloud.created_status = 201;
  cloud.exists_status = 409;
  cloud.exists_body = "<?xml version=\"1.0\" encoding=\"utf-8\"?><Error><Code>"
                      "BlobAlreadyExists</Code></Error>";
  const SessionConfig config{
      .target = kAzureTarget,
      .destination = {.tree = Tree::Dev, .board = "cores3"},
      .secrets = {.sas = kSas},
  };
  Session s(config, hash, cloud, archive, ledger);
  CHECK(s.step(running(), kNow).outcome == Outcome::Uploaded);
  CHECK(cloud.sent.size() == 1);
  const auto &put = cloud.sent.front();
  CHECK(put.method == "PUT" && put.scheme == Scheme::Https &&
        put.host == "acct.blob.core.windows.net" && put.port == 0 &&
        put.path == "/opensensor/" + kFirstObject && put.query == kSas);
  CHECK(put.header("x-ms-blob-type") == "BlockBlob");
  CHECK(put.header("x-ms-version") == "2026-04-06");
  CHECK(put.header("x-ms-date") == "Tue, 27 Oct 2026 09:05:07 GMT");
  CHECK(put.header("if-none-match") == "*");
  CHECK(!put.header("authorization"));
  CHECK(!put.header("x-amz-date"));
  for (const auto &[name, value] : put.headers)
    CHECK(value.find("EXAMPLEsig") == std::string::npos);
  CHECK(put.path.find("EXAMPLEsig") == std::string::npos);
  FakeLedger fresh;
  Session again(config, hash, cloud, archive, fresh);
  CHECK(again.step(running(), kNow).outcome == Outcome::AlreadyUploaded);
  CHECK(fresh.text.find(dated(26, 2300) + " 2500 ") == 0);
  // A refused SAS stops until the phone sends a new one.
  cloud.put_status = 403;
  cloud.put_body = "<Error><Code>AuthenticationFailed</Code></Error>";
  FakeLedger other;
  Session refused(config, hash, cloud, archive, other);
  CHECK(refused.step(running(), kNow).outcome == Outcome::AuthRejected);
  // No SAS, or one that cannot write, sends nothing.
  const std::size_t before = cloud.sent.size();
  SessionConfig none = config;
  none.secrets.sas = "";
  Session empty(none, hash, cloud, archive, other);
  CHECK(empty.step(running(), kNow).outcome == Outcome::RequestRejected);
  none.secrets.sas = "sv=2026-04-06&sr=c&sp=r&se=2026-12-31&sig=EXAMPLEsig";
  Session read_only(none, hash, cloud, archive, other);
  CHECK(read_only.step(running(), kNow).outcome == Outcome::RequestRejected);
  CHECK(cloud.sent.size() == before);
}

} // namespace

// The device transport takes a ScratchLease first thing in send(). Every
// exit, early or late, must leave no byte of the key, token or signature.
bool scratch_clean(const TransportScratch &s) {
  const auto zero = [](const auto &a) {
    return std::ranges::all_of(a, [](auto v) { return v == decltype(v){}; });
  };
  return zero(s.host) && zero(s.path) && zero(s.query) && zero(s.name) &&
         zero(s.value) && zero(s.chunk) && !s.busy.load();
}

// Mirrors the send() shape. `exit_at` picks which stage returns.
int leased_send(TransportScratch &s, int exit_at) {
  const ScratchLease lease(s);
  if (!lease.owned())
    return -1;
  constexpr std::string_view form = "Action=AssumeRoleWithWebIdentity&"
                                    "WebIdentityToken=%3Csck-key%3E";
  std::memcpy(s.host.data(), "data.source.coop", 16);
  std::memcpy(s.path.data(), "/.sts", 5);
  std::memcpy(s.query.data(), "sig=EXAMPLEsig%3D", 17);
  if (exit_at == 0)
    return 0;
  std::memcpy(s.name.data(), "x-amz-security-token", 20);
  std::memcpy(s.value.data(), "AQoDYXdzEE0a8ANXXXXXXXXNO1ewxE5TijQyp+IEXAMPLE",
              46);
  if (exit_at == 1)
    return 1;
  std::memcpy(s.chunk.data(), form.data(), form.size());
  if (exit_at == 2)
    return 2;
  return 3;
}

// The transport refuses a header that could split the request (#258 L5).
void test_header_safe() {
  using text::header_safe;
  static_assert(header_safe("x-amz-date", "20261217T000000Z"));
  static_assert(header_safe("authorization",
                            "AWS4-HMAC-SHA256 Credential=AKIDEXAMPLE/x, "
                            "SignedHeaders=host, Signature=ab"));
  static_assert(header_safe("x-amz-security-token", ""));
  CHECK(!header_safe("", "v"));
  CHECK(!header_safe("x amz", "v"));
  CHECK(!header_safe("x:amz", "v"));
  CHECK(!header_safe("x-amz\r", "v"));
  CHECK(!header_safe("x", "a\r\nx-evil: 1"));
  CHECK(!header_safe("x", "a\nb"));
  CHECK(!header_safe("x", "a\rb"));
  CHECK(!header_safe("x", "a\tb"));
  CHECK(!header_safe("x", std::string_view{"a\0b", 3}));
  CHECK(!header_safe("x", "a\x7f"));
  CHECK(!header_safe("x", "a\x80"));
  CHECK(!header_safe("x", "\xff"));
  // Every byte the rule admits in a value, and only those.
  for (int c = 0; c < 256; ++c) {
    const char byte = static_cast<char>(c);
    CHECK(header_safe("x", std::string_view{&byte, 1}) ==
          (c >= 0x20 && c <= 0x7e));
  }
}

void test_scratch_wipe() {
  static TransportScratch s;
  for (int exit_at = 0; exit_at <= 3; ++exit_at) {
    s.chunk.fill(0x5a);
    s.value.fill('k');
    CHECK(leased_send(s, exit_at) == exit_at);
    CHECK(scratch_clean(s));
  }
  // One request at a time. A second lease is refused and wipes nothing early.
  {
    const ScratchLease first(s);
    CHECK(first.owned());
    s.chunk[0] = 1;
    CHECK(leased_send(s, 3) == -1);
    CHECK(s.chunk[0] == 1);
  }
  CHECK(scratch_clean(s));
  CHECK(leased_send(s, 3) == 3);
  CHECK(scratch_clean(s));
}

int main(int argc, char **argv) {
  test_header_safe();
  test_scratch_wipe();
  test_sha256_and_hmac();
  test_sigv4_vectors();
  test_sigv4_rejects();
  test_dates_and_encoding();
  test_sts();
  test_policy();
  test_ledger();
  test_admission();
  test_board_slugs(argc, argv);
  test_target();
  test_globs_and_hrefs();
  test_sas();
  test_requests();
  test_plan();
  test_session_happy_and_rerun();
  test_session_lost_ledger_records_412();
  test_session_gates();
  test_session_auth_stops();
  test_session_transient_and_refresh();
  test_session_config_guard();
  test_session_static_keys();
  test_session_azure();
  std::printf("upload: %d checks passed\n", checks);
  return 0;
}
