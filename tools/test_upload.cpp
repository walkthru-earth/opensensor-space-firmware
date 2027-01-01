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

#include "../firmware/common/upload/src/os_upload_config.h"
#include "../firmware/common/upload/src/os_upload_engine.h"
#include "../firmware/common/upload/src/os_upload_extent.h"
#include "../firmware/common/upload/src/os_upload_ledger.h"
#include "../firmware/common/upload/src/os_upload_lifecycle.h"
#include "../firmware/common/upload/src/os_upload_planner.h"
#include "../firmware/common/upload/src/os_upload_policy.h"
#include "../firmware/common/upload/src/os_upload_request.h"
#include "../firmware/common/upload/src/os_upload_scratch.h"
#include "../firmware/common/upload/src/os_upload_sigv4.h"
#include "../firmware/common/upload/src/os_upload_status.h"
#include "../firmware/common/upload/src/os_upload_sts.h"
#include "../firmware/common/upload/src/os_upload_target.h"
#include "../firmware/common/upload/src/os_upload_text.h"

#include <os_crc32.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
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

namespace md5 = opensensor::md5;

std::string md5_base64(std::string_view s) {
  md5::Stream stream;
  stream.begin();
  stream.update(bytes(s));
  const md5::Base64 text = md5::to_base64(stream.finish());
  return {text.data(), text.size()};
}

// The RFC 1321 appendix A.5 vectors in base64, and the bodies the pinned
// signatures below sign. The values come from Python hashlib and base64.
void test_md5() {
  CHECK(md5_base64("") == "1B2M2Y8AsgTpgAmY7PhCfg==");
  CHECK(md5_base64("a") == "DMF1ucDxtqgxw5niaXcmYQ==");
  CHECK(md5_base64("abc") == "kAFQmDzST7DWlj99KOF/cg==");
  CHECK(md5_base64("message digest") == "+WtpfXy3k41SWi8xqvFh0A==");
  CHECK(md5_base64("abcdefghijklmnopqrstuvwxyz") == "w/zT12GS5AB9+0lsymfhOw==");
  CHECK(md5_base64("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
                   "0123456789") == "0XSrmNJ32fWlYRwsn0Gdnw==");
  CHECK(md5_base64("1234567890123456789012345678901234567890123456789012345678"
                   "9012345678901234567890") == "V+30oivjyVWsSdouIQe2eg==");
  CHECK(md5_base64(std::string(2500, 'a')) == "AsxdXeLlO17T8JqWW9d3AA==");
  // Chunk borders never change the digest, and begin() starts over.
  const std::string body(2500, 'a');
  md5::Stream stream;
  for (const std::size_t step : {1U, 63U, 64U, 65U, 1000U}) {
    stream.begin();
    for (std::size_t at = 0; at < body.size(); at += step)
      stream.update(bytes(std::string_view(body).substr(at, step)));
    const md5::Base64 text = md5::to_base64(stream.finish());
    CHECK(std::string_view(text.data(), text.size()) ==
          "AsxdXeLlO17T8JqWW9d3AA==");
  }
}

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
// A destination's ledger id for the tests that drive the planner alone.
constexpr std::uint32_t kLedger = 0x5eed0001;
// 2026-10-27T09:05:07Z, inside the STS credential lifetime above. The slot in
// use is 09:00.
constexpr std::int64_t kNow = 1793091907;
constexpr std::string_view kThing =
    "thing=8d5b4f8e-0f6b-4b3e-9c55-2b8d0e7c1a10";
// "data_HHMM.parquet", or "data_HHMM_NN.parquet" from number 2 on.
std::string dated(int day, int hhmm, int number = 1) {
  char buf[256];
  char further[8] = "";
  if (number > 1)
    std::snprintf(further, sizeof further, "_%02d", number);
  std::snprintf(
      buf, sizeof buf, "%.*s/year=2026/month=10/day=%02d/data_%04d%s.parquet",
      static_cast<int>(kThing.size()), kThing.data(), day, hhmm, further);
  return buf;
}

// The n-th file name of a day, slot after slot and then the next number.
std::string nth(int day, std::size_t n) {
  const int minute = static_cast<int>(n % 96) * 15;
  return dated(day, minute / 60 * 100 + minute % 60,
               static_cast<int>(n / 96) + 1);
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
  bool taken(std::string_view) const override { return false; }
  bool refused(std::string_view) const override { return false; }
};

void test_policy() {
  const Destination dev{
      .tree = Tree::Dev, .board = "m5stack-cores3", .prod_prefix = ""};
  std::array<char, kMaxObjectKey> key{};
  const std::string name = dated(27, 845);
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
  CHECK(t.year == 2026 && t.month == 10 && t.day == 27 && t.hour == 8 &&
        t.minute == 45);
  for (const std::string &reject : {
           std::string(kThing) +
               "/unsynced/boot=ab/data_unsynced_ab_0-3-0.parquet",
           std::string(kThing) + "/year=2026/month=10/day=27/"
                                 "data_0845.partial",
           std::string("quarantine/") + name,
           std::string("bench/") + name,
           replace(name, ".parquet", ".parquet.tmp"),
           replace(name, "data_0845", "data_2460"),
           replace(name, "data_0845", "data_0846"),
           replace(name, "data_0845", "data_0845_01"),
           replace(name, "data_0845", "data_0845_2"),
           replace(name, "data_0845", "data_0845_100"),
           replace(name, "data_0845", "data_845"),
           // The names before record 0007 are no data files any more.
           replace(name, "data_0845",
                   "data_0845_0123456789abcdef0123456789abcdef_0-59-0"),
           replace(name, "month=10", "month=13"),
           replace(name, "year=2026/", "year=2026//"),
           replace(name, "year=2026", "year=../.."),
           replace(name, ".parquet", ".x.parquet"),
           "/" + name,
       })
    CHECK(!finalized_dated(reject));
  CHECK(object_key(dev, kRoot, std::string(kThing) + "/unsynced/x.parquet", key)
            .error() == KeyError::BadName);

  // Oldest first, ties by name, ledger asked only for a better candidate.
  SetLedger ledger;
  ledger.names = {dated(26, 2300)};
  NextFile next(ledger);
  next.offer(dated(27, 845), 10);
  next.offer(dated(26, 2300), 10);
  next.offer(dated(27, 100, 10), 10);
  next.offer(dated(27, 100, 2), 10);
  next.offer(dated(27, 100), 10);
  next.offer(std::string(kThing) + "/unsynced/boot=ab/data_unsynced_ab_0-3-0."
                                   "parquet",
             10);
  next.offer(dated(28, 0), 0);
  CHECK(next.found());
  CHECK(next.name() == dated(27, 100));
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
  CHECK(classify_put(400, "BadDigest") == PutClass::Transient);
  CHECK(classify_put(400, "XAmzContentSHA256Mismatch") == PutClass::Transient);
  CHECK(classify_put(400, "InvalidDigest") == PutClass::Rejected);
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
  const std::string name = dated(27, 845);
  CHECK(sanitize_etag("\"9b2cf535f27731c974343645a3985328\"") ==
        "9b2cf535f27731c974343645a3985328");
  CHECK(sanitize_etag("W/\"abc-2\"") == "abc-2");
  CHECK(sanitize_etag("") == "-");
  CHECK(sanitize_etag("\"a b\"") == "-");
  CHECK(sanitize_etag("a\nb") == "-");
  CHECK(sanitize_etag(std::string(65, 'a')) == "-");
  // Our own two words never come from a store.
  CHECK(reply_etag("\"taken\"") == "-" && reply_etag("exists") == "-" &&
        reply_etag("unsent") == "-" && reply_etag("\"refused\"") == "-");
  CHECK(reply_etag("\"abc-2\"") == "abc-2");

  std::array<char, kLedgerLineMax> line{};
  const auto n = format_ledger_line(
      {.name = name, .bytes = 123456, .crc32 = 0xcbf43926, .etag = "abc-2"},
      line);
  CHECK(n.has_value());
  const std::string text(line.data(), *n);
  CHECK(text.starts_with(name + " 123456 cbf43926 abc-2 "));
  CHECK(text.back() == '\n');
  // The line CRC is CRC-32/ISO-HDLC over the text before its own space (#17).
  // Python zlib.crc32 over those bytes gives 815becd2.
  // The round trip below cannot catch a wrong CRC that both sides share.
  CHECK(text == name + " 123456 cbf43926 abc-2 815becd2\n");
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
  const auto p = ledger_day_path(kLedger, name, path);
  CHECK(p && std::string_view(path.data(), *p) ==
                 "upload/ledger/5eed0001/" + std::string(kThing) +
                     "/year=2026/month=10/day=27.log");
  // Each destination keeps its own ledger, so a new bucket uploads all.
  std::array<char, 256> other{};
  const auto q = ledger_day_path(0x00000a0b, name, other);
  CHECK(q && std::string_view(other.data(), *q)
                 .starts_with("upload/ledger/00000a0b/thing="));
  CHECK(!ledger_day_path(kLedger, "x.parquet", path));

  // Chunked scans agree for every chunk size, torn and bad lines skipped.
  std::string file;
  for (int i = 0; i < 5; ++i) {
    const auto m = format_ledger_line(
        {.name = nth(27, i), .bytes = 1, .crc32 = 2, .etag = "-"}, line);
    CHECK(m.has_value());
    file.append(line.data(), *m);
  }
  file += "garbage line\n";
  file += std::string(kLedgerLineMax + 50, 'x') + "\n";
  file += "\n";
  const auto torn = format_ledger_line(
      {.name = nth(27, 9), .bytes = 1, .crc32 = 2, .etag = "-"}, line);
  CHECK(torn.has_value());
  file.append(line.data(), *torn - 5);
  for (std::size_t chunk = 1; chunk <= file.size(); chunk += 7) {
    for (const std::string &want : {nth(27, 3), nth(27, 9), nth(27, 7)}) {
      LedgerScan scan(want);
      for (std::size_t at = 0; at < file.size(); at += chunk)
        scan.feed(std::span<const char>(file.data() + at,
                                        std::min(chunk, file.size() - at)));
      scan.finish();
      CHECK(scan.found() == (want == nth(27, 3)));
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
  const std::string parquet = dated(27, 845);
  const std::string sidecar = sidecar_of(parquet);
  const std::string own = collection_of(kThingId);
  CHECK(admit_object(parquet, kThingId) == ObjectKind::Parquet);
  CHECK(admit_object(sidecar, kThingId) == ObjectKind::Sidecar);
  CHECK(admit_object(sidecar, {}) == ObjectKind::Sidecar);
  CHECK(admit_object(own, kThingId) == ObjectKind::Collection);
  CHECK(content_type_of(ObjectKind::Parquet) ==
        "application/vnd.apache.parquet");
  // Decision 0006 "Object layout".
  CHECK(content_type_of(ObjectKind::Sidecar) == "application/geo+json");
  CHECK(content_type_of(ObjectKind::Collection) == "application/json");
  CHECK(content_type_of(ObjectKind::Readme) == "text/markdown; charset=utf-8");
  CHECK(content_type_of(ObjectKind::Agents) == "text/markdown; charset=utf-8");
  CHECK(content_type_of(ObjectKind::CreateProbe) == "application/json");
  CHECK(content_type_of(ObjectKind::OverwriteProbe) == "application/json");
  CHECK(create_only(ObjectKind::Parquet));
  CHECK(create_only(ObjectKind::Sidecar));
  CHECK(create_only(ObjectKind::CreateProbe));
  CHECK(!create_only(ObjectKind::Collection));
  CHECK(!create_only(ObjectKind::Readme));
  CHECK(!create_only(ObjectKind::Agents));
  CHECK(!create_only(ObjectKind::OverwriteProbe));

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
           replace(sidecar, ".json", ".parquet.json"),
           replace(sidecar, "data_0845", "data_2460"),
           replace(sidecar, "month=10", "month=13"),
           // A name finalized_dated refuses, so its sidecar goes too.
           replace(sidecar, "data_0845", "data_0850"),
           replace(sidecar, "data_0845", "data_0845_01"),
           replace(sidecar, "data_0845",
                   "data_0845_0123456789abcdef0123456789abcdef_0-59-0"),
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
  // A further file of the slot and its sidecar.
  {
    const std::string further = dated(27, 845, 2);
    CHECK(admit_object(further, kThingId) == ObjectKind::Parquet);
    CHECK(admit_object(sidecar_of(further), kThingId) == ObjectKind::Sidecar);
    const auto m = sidecar_parquet(sidecar_of(further), out);
    CHECK(m && std::string_view(out.data(), *m) == further);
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
  const auto pa = ledger_day_path(kLedger, parquet, a);
  const auto pb = ledger_day_path(kLedger, sidecar, b);
  CHECK(pa && pb &&
        std::string_view(a.data(), *pa) == std::string_view(b.data(), *pb));
  CHECK(!ledger_day_path(kLedger, own, a));
}

// The board key segment is the footer thing.board slug. tools/test_upload.py
// reads each board's kBoard from its telemetry_contract.h, checks it against
// board.json and passes the slugs here.
void test_board_slugs(int argc, char **argv) {
  CHECK(argc >= 4);
  bool cores3 = false;
  bool waveshare = false;
  const std::string sidecar = sidecar_of(dated(27, 845));
  for (int i = 2; i < argc; ++i) {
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
         {dated(27, 845), sidecar, collection_of(kThingId)}) {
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

// A hosted Thing (#336) with a source.coop product of its own, named by its
// UUID, a service account for that product only and no prefix.
constexpr std::string_view kHostedServiceAccount =
    "walkthru-earth--8d5b4f8e-0f6b-4b3e-9c55-2b8d0e7c1a10";
constexpr std::string_view kHostedSourceUrl =
    "https://source.coop/walkthru-earth/8d5b4f8e-0f6b-4b3e-9c55-2b8d0e7c1a10";
// Source Cooperative stores the files, so it is the host and not whoever runs
// the upload service.
constexpr std::string_view kHostedHostName = "Source Cooperative";
constexpr std::string_view kHostedHostUrl =
    "https://source.coop/walkthru-earth/opensensor-space";
constexpr Target kHostedTarget{.kind = TargetKind::SourceCoop,
                               .bucket = "walkthru-earth",
                               .product = kThingId};
// The shared product of #336, thing=<uuid>/ folders of many Things.
constexpr Target kSharedTarget{.kind = TargetKind::SourceCoop,
                               .bucket = "walkthru-earth",
                               .product = "opensensor-space",
                               .prefix = "dev"};
// The same place through a gateway that speaks the S3 PUT (#336, option C2).
// No such gateway exists, this pins what one would get from the firmware.
constexpr Target kGatewayTarget{.kind = TargetKind::S3,
                                .endpoint = "https://upload.example.org",
                                .region = "us-west-2",
                                .bucket = "walkthru-earth",
                                .prefix = "opensensor-space/dev"};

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

// The ledger the engine keeps for `t`.
std::uint32_t target_ledger(const Target &t) { return ledger_id(resolved(t)); }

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
  // The forms of stac-opensensor canonical.mjs targetOf at 770f0886.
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
  // A Root tree with no prefix is the bucket alone, no trailing '/'.
  Target bare = kAwsTarget;
  bare.prefix = {};
  CHECK(glob(bare, {.tree = Tree::Root, .board = "cores3"}) ==
        "s3://opensensor-test");
  CHECK(glob(kAwsTarget, {.tree = Tree::Root, .board = "cores3"}) ==
        "s3://opensensor-test/air");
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

  // Every storage:schemes member, as the 770f0886 collection_cases.json
  // "s3 aws", "s3 generic with region", "s3 generic bucket host",
  // "sourcecoop with prefix", "azure with prefix" and "s3 gcs" entries.
  const auto fields = [&](const Target &t, std::string_view region) {
    const auto f = storage_fields(resolved(t), region, href);
    CHECK(f.has_value());
    return f.value_or(StorageFields{});
  };
  const auto aws = fields(kAwsTarget, "eu-central-1");
  CHECK(aws.type == "aws-s3" && aws.bucket == "opensensor-test" &&
        aws.region == "eu-central-1" && aws.title == "Amazon S3" &&
        aws.account.empty() && aws.container.empty());
  Target aws_default = kAwsTarget;
  aws_default.region = "";
  CHECK(fields(aws_default, "").region == "us-east-1");
  const auto minio = fields(kMinioTarget, "");
  CHECK(minio.type == "custom-s3" && minio.bucket == "opensensor" &&
        minio.region.empty() && minio.platform == "http://192.168.1.20:9000" &&
        minio.title == "S3 compatible object storage");
  Target minio_region = kMinioTarget;
  minio_region.region = "us-east-1";
  CHECK(fields(minio_region, "us-east-1").region == "us-east-1");
  const auto coop = fields(kCoopTarget, "");
  CHECK(coop.type == "custom-s3" && coop.bucket == "walkthru-earth" &&
        coop.region == "us-west-2" &&
        coop.platform == "https://data.source.coop" &&
        coop.title == "Source Cooperative" && coop.account.empty());
  const auto azure = fields(kAzureTarget, "");
  CHECK(azure.type == "ms-azure" && azure.account == "acct" &&
        azure.container == "opensensor" && azure.bucket.empty() &&
        azure.region.empty() && azure.title == "Azure Blob Storage");
  const auto gcs = fields(kGcsTarget, "");
  CHECK(gcs.type.empty() && gcs.platform.empty() && gcs.bucket.empty() &&
        gcs.title.empty());
  CHECK(storage_fields(resolved(kAwsTarget), "", tiny).error() ==
        TargetError::Overflow);
}

// The values of a hosted Thing (#336). The glob and the scheme are what
// canonical.mjs targetOf gives for them, at the commit test_globs_and_hrefs
// names.
void test_hosted_target() {
  static_assert(kHostedTarget.product.size() == 36 &&
                kHostedServiceAccount.size() == 52 &&
                kHostedSourceUrl.size() == 71);
  CHECK(!target_error(kHostedTarget));
  const ResolvedTarget t = resolved(kHostedTarget);
  CHECK(t.region == "us-west-2");
  CHECK(precondition_for(t, ObjectKind::Parquet) == Precondition::IfNoneMatch);
  CHECK(precondition_for(t, ObjectKind::Sidecar) == Precondition::IfNoneMatch);
  CHECK(precondition_for(t, ObjectKind::Collection) == Precondition::None);

  // No prefix, so the product is the whole key root and no slash is doubled.
  std::array<char, kMaxObjectKey> key{};
  const auto root = key_root(t, key);
  CHECK(root && std::string_view(key.data(), *root) == kThingId);

  std::array<char, 512> out{};
  const Destination dest{
      .tree = Tree::Root, .board = "cores3", .thing = kThingId};
  const auto glob = glob_location(t, dest, out);
  CHECK(glob && glob->scheme == "s3" &&
        std::string_view(out.data(), glob->size) ==
            "walkthru-earth/" + std::string(kThingId));
  const auto f = storage_fields(t, "", out);
  CHECK(f && f->type == "custom-s3" && f->bucket == "walkthru-earth" &&
        f->region == "us-west-2" && f->platform == "https://data.source.coop" &&
        f->title == "Source Cooperative" && f->account.empty() &&
        f->container.empty());

  // In a shared product and through a gateway the glob is the same public
  // place. The platform of a generic target is its endpoint, so a Collection
  // written for the gateway names the gateway and not data.source.coop.
  const std::string shared_glob = "walkthru-earth/opensensor-space/dev";
  for (const Target &one : {kSharedTarget, kGatewayTarget}) {
    const auto where = glob_location(resolved(one), dest, out);
    CHECK(where && where->scheme == "s3" &&
          std::string_view(out.data(), where->size) == shared_glob);
  }
  const auto g = storage_fields(resolved(kGatewayTarget), "us-west-2", out);
  CHECK(g && g->type == "custom-s3" && g->bucket == "walkthru-earth" &&
        g->region == "us-west-2" &&
        g->platform == "https://upload.example.org" &&
        g->title == "S3 compatible object storage");
  CHECK(target_ledger(kGatewayTarget) != target_ledger(kSharedTarget));

  // Each product has a ledger of its own, and a new key does not change it.
  Target other = kHostedTarget;
  other.product = "7c1e4b9a-3d52-4f86-a0b7-e9d2c5f81a46";
  CHECK(target_ledger(other) != target_ledger(kHostedTarget));
  CHECK(target_ledger(kCoopTarget) != target_ledger(kHostedTarget));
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

  constexpr std::string_view kEmptyMd5 = "1B2M2Y8AsgTpgAmY7PhCfg==";
  constexpr std::string_view kFinished = "max-age=31536000, immutable";
  const PutParams base{
      .kind = ObjectKind::Parquet,
      .key = "air/thing=x/a.parquet",
      .payload_sha256_hex = kEmpty,
      .content_md5 = kEmptyMd5,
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
          "cache-control:max-age=31536000, immutable\n"
          "content-md5:1B2M2Y8AsgTpgAmY7PhCfg==\n"
          "content-type:application/vnd.apache.parquet\n"
          "host:s3.eu-central-1.amazonaws.com\nif-none-match:*\n"
          "x-amz-content-sha256:" +
              std::string(kEmpty) +
              "\nx-amz-date:20150830T123600Z\n\ncache-control;content-md5;"
              "content-type;host;if-none-"
              "match;x-amz-content-sha256;x-amz-date\n" +
              std::string(kEmpty));
    CHECK(header_of(req.headers(), "authorization") ==
          "AWS4-HMAC-SHA256 Credential=AKIAIOSFODNN7EXAMPLE/20150830/"
          "eu-central-1/s3/aws4_request, SignedHeaders=cache-control;"
          "content-md5;content-type;host;if-none-match;x-amz-content-sha256;x-"
          "amz-date, Signature="
          "4d6626e86992d98d906dfa42b2d37da4ae70f9bb3f93b99d880322802ff0902d");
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
          "cache-control:max-age=31536000, immutable\n"
          "content-md5:1B2M2Y8AsgTpgAmY7PhCfg==\n"
          "content-type:application/vnd.apache.parquet\n"
          "host:opensensor-test.s3.eu-central-1.amazonaws.com\n"
          "if-none-match:*\nx-amz-content-sha256:" +
              std::string(kEmpty) +
              "\nx-amz-date:20150830T123600Z\n\ncache-control;content-md5;"
              "content-type;host;if-none-"
              "match;x-amz-content-sha256;x-amz-date\n" +
              std::string(kEmpty));
    CHECK(header_of(req.headers(), "authorization") ==
          "AWS4-HMAC-SHA256 Credential=AKIAIOSFODNN7EXAMPLE/20150830/"
          "eu-central-1/s3/aws4_request, SignedHeaders=cache-control;"
          "content-md5;content-type;host;if-none-match;x-amz-content-sha256;x-"
          "amz-date, Signature="
          "a4dffb797db657af7054acc0bbd3f20e9f808b55569fedf8ed3c3908657ec892");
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
        KindCase{ObjectKind::Sidecar, "application/geo+json", true},
        KindCase{ObjectKind::Collection, "application/json", false},
        KindCase{ObjectKind::Readme, "text/markdown; charset=utf-8", false},
        KindCase{ObjectKind::Agents, "text/markdown; charset=utf-8", false},
        KindCase{ObjectKind::CreateProbe, "application/json", true},
        KindCase{ObjectKind::OverwriteProbe, "application/json", false}}) {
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
  // Content-MD5 and Cache-Control per target and object. The host of every
  // provider of decision 0006, so a new rule for one shows here.
  struct Provider {
    std::string_view endpoint;
    CreateOnlyMode mode;
    bool md5;
    bool finished;
  };
  constexpr auto Auto = CreateOnlyMode::Auto;
  constexpr auto Always = CreateOnlyMode::Header;
  constexpr auto Off = CreateOnlyMode::Off;
  std::vector<std::pair<Target, Provider>> providers;
  for (const Provider &p : {
           Provider{"https://acct.r2.cloudflarestorage.com", Auto, true, true},
           Provider{"https://s3.eu-central-1.wasabisys.com", Auto, true, true},
           Provider{"https://fra1.digitaloceanspaces.com", Auto, true, true},
           Provider{"https://fsn1.your-objectstorage.com", Auto, true, true},
           Provider{"https://s3.example.org:9000", Auto, true, true},
           // The Garage preset, and any owner who turns the header off.
           Provider{"https://garage.example.org:3900", Off, true, false},
           Provider{"https://s3.us-west-004.backblazeb2.com", Auto, false,
                    false},
           Provider{"https://s3.us-west-004.backblazeb2.com", Always, false,
                    false},
           Provider{"https://s3.us-west-004.backblazeb2.com", Off, false,
                    false},
           Provider{"https://backblazeb2.com.example.org", Auto, true, true},
       })
    providers.emplace_back(Target{.kind = TargetKind::S3,
                                  .endpoint = p.endpoint,
                                  .bucket = "opensensor",
                                  .create_only = p.mode},
                           p);
  for (const Target &t : {kAwsTarget, kGcsTarget, kAzureTarget})
    for (const CreateOnlyMode mode : {Auto, Always, Off}) {
      Target x = t;
      x.create_only = mode;
      providers.emplace_back(x, Provider{"", mode, true, mode != Off});
    }
  for (const CreateOnlyMode mode : {Auto, Always, Off}) {
    Target coop = kCoopTarget;
    coop.create_only = mode;
    providers.emplace_back(coop, Provider{"", mode, false, false});
  }
  for (const auto &[target, want] : providers)
    for (const ObjectKind kind :
         {ObjectKind::Parquet, ObjectKind::Sidecar, ObjectKind::Collection,
          ObjectKind::Readme, ObjectKind::Agents, ObjectKind::CreateProbe,
          ObjectKind::OverwriteProbe}) {
      PutParams p = base;
      p.kind = kind;
      p.sas = kSas;
      p.http_date = "Tue, 27 Oct 2026 09:05:07 GMT";
      if (target.kind == TargetKind::SourceCoop)
        p.keys.session_token = "EXAMPLEsessionTOKEN";
      RefSha256 hash;
      PutRequest req;
      CHECK(req.build(hash, resolved(target), p).has_value());
      const auto h = req.headers();
      const bool azure = target.kind == TargetKind::AzureSas;
      const bool data =
          kind == ObjectKind::Parquet || kind == ObjectKind::Sidecar;
      const bool rewritten = kind == ObjectKind::Collection ||
                             kind == ObjectKind::Readme ||
                             kind == ObjectKind::Agents;
      CHECK(header_of(h, "content-md5") ==
            (want.md5 ? std::optional(kEmptyMd5) : std::nullopt));
      CHECK(header_of(h, azure ? "x-ms-blob-cache-control" : "cache-control") ==
            (rewritten ? std::optional<std::string_view>("no-cache")
             : data && want.finished ? std::optional(kFinished)
                                     : std::nullopt));
      CHECK(!header_of(h, azure ? "cache-control" : "x-ms-blob-cache-control"));
      // `immutable` never goes out without the header that guards the name.
      if (data && want.finished)
        CHECK(header_of(h, "if-none-match") ||
              header_of(h, "x-goog-if-generation-match"));
      if (!azure) {
        // Every header sent is signed, in name order.
        std::string names;
        for (const Header &x : h)
          if (x.name != "authorization")
            names += std::string(x.name) + ";";
        const std::string_view auth = *header_of(h, "authorization");
        const std::size_t from = auth.find("SignedHeaders=") + 14;
        const std::string signed_names =
            std::string(auth.substr(from, auth.find(',', from) - from)) + ";";
        CHECK(replace(signed_names, ";host;", ";") == names);
        // Backblaze B2 gets the headers it got before Content-MD5.
        if (want.endpoint.ends_with(".backblazeb2.com"))
          CHECK(names == std::string(rewritten ? "cache-control;" : "") +
                             "content-type;" +
                             (want.mode == Always && create_only(kind)
                                  ? "if-none-match;"
                                  : "") +
                             "x-amz-content-sha256;x-amz-date;");
      }
    }
  // A target that takes Content-MD5 never gets a request without one.
  for (const Target &t : {kAwsTarget, kAzureTarget})
    for (const std::string_view bad : {"", "1B2M2Y8AsgTpgAmY7PhCfg"}) {
      PutParams p = base;
      p.sas = kSas;
      p.content_md5 = bad;
      RefSha256 hash;
      PutRequest req;
      CHECK(req.build(hash, resolved(t), p).error() == RequestError::BadMd5);
      CHECK(req.headers().empty());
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
    CHECK(h.size() == 7);
    CHECK(h[0].name == "content-md5" && h[0].value == kEmptyMd5);
    CHECK(h[1].name == "content-type" &&
          h[1].value == "application/vnd.apache.parquet");
    CHECK(h[2].name == "if-none-match" && h[2].value == "*");
    CHECK(h[3].name == "x-ms-blob-cache-control" && h[3].value == kFinished);
    CHECK(h[4].name == "x-ms-blob-type" && h[4].value == "BlockBlob");
    CHECK(h[5].name == "x-ms-date" &&
          h[5].value == "Tue, 27 Oct 2026 09:05:07 GMT");
    CHECK(h[6].name == "x-ms-version" && h[6].value == "2026-04-06");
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
  CHECK(classify_response(AzureSas, 400, "Md5Mismatch") == PutClass::Transient);
  CHECK(classify_response(AzureSas, 400, "InvalidMd5") == PutClass::Rejected);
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

// ---- Engine against fakes -------------------------------------------------

// The ledger text format, scanned like the device scans a day file.
struct FakeLedger final : LedgerView {
  std::string text;
  bool contains(std::string_view name) const override {
    LedgerScan scan(name);
    scan.feed(text);
    scan.finish();
    return scan.found();
  }
  bool taken(std::string_view name) const override {
    return etag_of(name) == kEtagTaken;
  }
  bool refused(std::string_view name) const override {
    return etag_of(name) == kEtagRefused;
  }
  // Empty without a line.
  [[nodiscard]] std::string etag_of(std::string_view name) const {
    std::string_view rest = text;
    for (auto end = rest.find('\n'); end != std::string_view::npos;
         end = rest.find('\n')) {
      const auto entry = parse_ledger_line(rest.substr(0, end));
      if (entry && entry->name == name)
        return std::string(entry->etag);
      rest.remove_prefix(end + 1);
    }
    return {};
  }
  bool append(const LedgerEntry &entry) {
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

// Signatures of every PUT the source.coop engine tests make. They were
// computed by a separate Python SigV4 written from the AWS spec, not by this
// signer. The first one also matches the independent review of #129.
std::string_view expected_signature(std::string_view tail,
                                    std::string_view date) {
  constexpr std::string_view day26 = "/day%3D26/data_2300.parquet";
  constexpr std::string_view day27 = "/day%3D27/data_0845.parquet";
  if (tail == day26 && date == "20261027T090507Z")
    return "a7106f3d5d45e6c1bd756f5dcd745b627ec283f650924f1a4c53c3402a808981";
  if (tail == day27 && date == "20261027T090507Z")
    return "7848b0bd8fd502a7d7a527eec6275c846751c23d6b87b824846592909a088113";
  if (tail == day27 && date == "20261027T090607Z")
    return "979b1dd99938b616fe9602c07c24199faf009795b8cde272f60d73ec160dcc88";
  return {};
}

// data.source.coop, the STS and the PUTs, with every PUT signature pinned.
struct FakeCloud final : Transport {
  // Every PUT path starts so, the dev tree of the source.coop target.
  std::string path_prefix =
      "/walkthru-earth/opensensor-space/dev/opensensor-space-firmware/"
      "cores3/thing%3D";
  // The pinned signatures are for that path only.
  bool pin_signatures = true;
  // The service account the STS request must name, percent encoded.
  std::string service_account = "example--board";
  // The Collection files and the overwrite probe go without If-None-Match.
  bool allow_overwrite = false;
  // Every PUT that got an answer, its path and if it was create only.
  std::vector<std::pair<std::string, bool>> puts;
  // The next PUT is stored and then the connection breaks.
  bool lose_reply = false;
  int signatures_checked = 0;
  std::map<std::string, std::string> objects;
  int sts_calls = 0;
  int put_calls = 0;
  int sts_status = 200;
  std::string sts_body = std::string(kStsOk);
  int put_status = 0; // 0 means behave like S3
  std::string put_body;
  // Answers the next PUTs with put_status, then behaves again.
  int put_status_times = -1;
  // That many PUTs of this store behave first.
  int put_status_after = 0;
  // Those PUTs get no reply at all instead of put_status.
  bool put_lost = false;
  std::optional<TransportError> fail_transport{};
  std::function<void()> on_sts{};     // runs while the STS request is open
  std::function<void()> before_sts{}; // sets what this and later replies are
  std::vector<std::string> seen;      // every path and header value sent

  std::expected<HttpResponse, TransportFailure>
  send(const HttpRequest &r, std::span<char> out) override {
    if (fail_transport)
      return std::unexpected(TransportFailure{*fail_transport});
    seen.emplace_back(r.path);
    for (const Header &h : r.headers) {
      seen.emplace_back(h.name);
      seen.emplace_back(h.value);
    }
    CHECK(r.host == "data.source.coop" && r.scheme == Scheme::Https &&
          r.port == 0 && r.query.empty() && r.ca_pem.empty());
    std::string body{};
    std::array<std::uint8_t, 7> buf{};
    while (body.size() < r.body_bytes) {
      const auto got = r.body->read(body.size(), buf);
      if (!got || *got == 0)
        return std::unexpected(TransportFailure{TransportError::Body});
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
      if (before_sts)
        before_sts();
      if (fail_transport)
        return std::unexpected(TransportFailure{*fail_transport});
      CHECK(body.find("WebIdentityToken=%3Csck-key%3E") != std::string::npos);
      CHECK(body.find("RoleArn=arn%3Aaws%3Aiam%3A%3A" + service_account +
                      "%3Arole%2FFullAccess") != std::string::npos);
      if (on_sts) {
        on_sts();
        // The request reads the engine's own buffer, so this is what is left.
        for (std::size_t at = 0; at < r.body_bytes; at += buf.size()) {
          const auto got = r.body->read(at, buf);
          CHECK(got && std::ranges::all_of(std::span(buf).first(*got),
                                           [](auto b) { return b == 0; }));
        }
      }
      return reply(sts_status, sts_body);
    }
    ++put_calls;
    CHECK(r.method == "PUT");
    CHECK(std::string_view(r.path).starts_with(path_prefix));
    bool if_none_match = false;
    bool token = false;
    std::string_view cache;
    std::string_view date;
    std::string_view auth;
    for (const Header &h : r.headers) {
      CHECK(h.name != "content-md5");
      cache = h.name == "cache-control" ? h.value : cache;
      if_none_match |= h.name == "if-none-match" && h.value == "*";
      token |= h.name == "x-amz-security-token" &&
               h.value == "AQoDYXdzEE0a8ANXXXXXXXXNO1ewxE5TijQyp+IEXAMPLE";
      if (h.name == "x-amz-date")
        date = h.value;
      if (h.name == "authorization")
        auth = h.value;
    }
    CHECK((if_none_match || allow_overwrite) && token);
    // The request the bench proved, with neither header on data.
    CHECK(!if_none_match || cache.empty());
    puts.emplace_back(r.path, if_none_match);
    // The whole Authorization value is pinned, so any signer change fails.
    const std::size_t day = std::string_view(r.path).find("/day%3D");
    CHECK(!pin_signatures || day != std::string_view::npos);
    const std::string_view signature =
        pin_signatures
            ? expected_signature(std::string_view(r.path).substr(day), date)
            : std::string_view{};
    CHECK(!pin_signatures || !signature.empty());
    CHECK(!pin_signatures ||
          auth == std::string("AWS4-HMAC-SHA256 Credential="
                              "ASIAIOSFODNN7EXAMPLE/20261027/us-west-2/s3/"
                              "aws4_request, SignedHeaders=content-type;"
                              "host;if-none-match;x-amz-content-sha256;"
                              "x-amz-date;x-amz-security-token, "
                              "Signature=") +
                      std::string(signature));
    ++signatures_checked;
    if (put_lost && put_calls > put_status_after)
      return std::unexpected(TransportFailure{TransportError::Timeout});
    if (put_status != 0 && put_status_times != 0 &&
        put_calls > put_status_after) {
      if (put_status_times > 0)
        --put_status_times;
      return reply(put_status, put_body);
    }
    if (if_none_match && objects.contains(std::string(r.path)))
      return reply(412, "<Error><Code>PreconditionFailed</Code></Error>");
    objects[std::string(r.path)] = body;
    if (std::exchange(lose_reply, false))
      return std::unexpected(
          TransportFailure{.error = TransportError::Io, .body_sent = true});
    resp = reply(200, "");
    constexpr std::string_view etag = "\"9b2cf535f27731c974343645a3985328\"";
    std::memcpy(resp.etag.data(), etag.data(), etag.size());
    resp.etag_bytes = etag.size();
    return resp;
  }
};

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
    std::string ca;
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
  // A store that ignores the create only header and overwrites.
  bool ignore_header = false;
  // A store that refuses the header (B2 style).
  int header_status = 0;
  std::string header_body;
  // That many requests with the header pass first.
  int header_status_after = 0;
  // The same for a request without the header, or no reply at all.
  int plain_status = 0;
  std::string plain_body;
  bool plain_lost = false;
  int plain_after = 0;
  // Overwrites refused, a create only key.
  bool deny_overwrite = false;
  int put_status = 0;
  std::string put_body;
  // The next request fails, before its body or after all of it. The store
  // keeps the object only when `stores` is set.
  std::optional<TransportFailure> fail_next{};
  // The next request reads this much of the body and then breaks.
  std::optional<std::size_t> cut_next{};
  // The store takes the next object and a gateway answers this instead.
  int gateway_next = 0;
  // The answer to every PUT of one object, host and path, instead of the store.
  std::map<std::string, std::pair<int, std::string>> answers;
  // A store that takes a body its Content-MD5 does not match.
  bool skip_md5_check = false;
  bool stores = true;

  std::expected<HttpResponse, TransportFailure>
  send(const HttpRequest &r, std::span<char> out) override {
    Sent x{.method = std::string(r.method),
           .scheme = r.scheme,
           .host = std::string(r.host),
           .port = r.port,
           .path = std::string(r.path),
           .query = std::string(r.query),
           .ca = std::string(r.ca_pem)};
    for (const Header &h : r.headers)
      x.headers.emplace_back(h.name, h.value);
    std::array<std::uint8_t, 11> buf{};
    if (fail_next && !fail_next->body_sent)
      return std::unexpected(*std::exchange(fail_next, std::nullopt));
    while (x.body.size() < r.body_bytes) {
      if (cut_next && x.body.size() >= *cut_next) {
        cut_next.reset();
        return std::unexpected(TransportFailure{TransportError::Io});
      }
      const auto got = r.body->read(x.body.size(), buf);
      if (!got || *got == 0)
        return std::unexpected(TransportFailure{TransportError::Body});
      x.body.append(reinterpret_cast<const char *>(buf.data()), *got);
    }
    sent.push_back(x);
    // Every PUT of these kinds carries the MD5 of the body it sent.
    if (!skip_md5_check)
      CHECK(x.header("content-md5") == md5_base64(x.body));
    HttpResponse resp;
    const auto reply = [&](int status, std::string_view text) {
      resp.status = status;
      resp.body_bytes = std::min(text.size(), out.size());
      resp.truncated = text.size() > out.size();
      std::memcpy(out.data(), text.data(), resp.body_bytes);
      return resp;
    };
    if (put_status != 0)
      return reply(put_status, put_body);
    const bool conditional =
        x.header("if-none-match") || x.header("x-goog-if-generation-match");
    if (conditional && header_status != 0 && header_status_after-- <= 0)
      return reply(header_status, header_body);
    if (!conditional && (plain_lost || plain_status != 0) &&
        plain_after-- <= 0) {
      if (plain_lost)
        return std::unexpected(TransportFailure{TransportError::Timeout});
      return reply(plain_status, plain_body);
    }
    const std::string where = x.host + x.path;
    if (const auto it = answers.find(where); it != answers.end())
      return reply(it->second.first, it->second.second);
    if (fail_next || gateway_next != 0) {
      if (stores)
        objects.try_emplace(where, x.body);
      if (fail_next)
        return std::unexpected(*std::exchange(fail_next, std::nullopt));
      return reply(std::exchange(gateway_next, 0), "");
    }
    if (objects.contains(where)) {
      if (conditional && !ignore_header)
        return reply(exists_status, exists_body);
      if (!conditional && deny_overwrite)
        return reply(403, "<Error><Code>AccessDenied</Code></Error>");
    }
    objects[where] = x.body;
    return reply(created_status, "");
  }
};

// An archive in memory. The card and the flash fallback root hold archive
// relative names, the ledger files are card paths.
struct MemFs final : ArchiveFs {
  std::map<std::string, std::string> card;
  std::map<std::string, std::string> flash;
  std::map<std::string, std::string> ledgers;
  bool fail_list = false;
  bool fail_read = false;
  // Folders opened.
  int lists = 0;
  // The ledger id of the last plan, which ledger_of reads.
  std::uint32_t ledger = kLedger;
  // NVS osup/put.
  std::optional<std::vector<std::uint8_t>> sent_put{};
  // NVS osup/ext, the range of the summary and the ledger it belongs to.
  struct Range {
    std::uint32_t ledger = 0;
    std::int64_t start_us = 0;
    std::int64_t end_us = 0;
    bool operator==(const Range &) const = default;
  };
  std::optional<Range> range{};

  std::expected<void, StorageError>
  list(Source source, std::string_view relative, EntrySink &sink) override {
    ++lists;
    if (fail_list)
      return std::unexpected(StorageError::Io);
    const auto &files = source == Source::Card ? card : flash;
    const std::string prefix = std::string(relative) + "/";
    std::vector<std::string> dirs;
    for (const auto &[name, data] : files) {
      if (!name.starts_with(prefix))
        continue;
      const std::string rest = name.substr(prefix.size());
      const auto slash = rest.find('/');
      if (slash == std::string::npos)
        sink.entry({.name = rest, .directory = false, .bytes = data.size()});
      else if (std::ranges::find(dirs, rest.substr(0, slash)) == dirs.end())
        dirs.push_back(rest.substr(0, slash));
    }
    for (const auto &d : dirs)
      sink.entry({.name = d, .directory = true});
    return {};
  }

  std::expected<std::size_t, StorageError>
  read_ledger(std::string_view path, std::span<char> out) override {
    const auto it = ledgers.find(std::string(path));
    if (it == ledgers.end())
      return 0;
    if (it->second.size() > out.size())
      return std::unexpected(StorageError::Io);
    std::memcpy(out.data(), it->second.data(), it->second.size());
    return it->second.size();
  }

  std::expected<std::size_t, StorageError>
  read(Source source, std::string_view name, std::uint64_t offset,
       std::span<std::uint8_t> out) override {
    if (fail_read)
      return std::unexpected(StorageError::Io);
    const auto &files = source == Source::Card ? card : flash;
    const auto it = files.find(std::string(name));
    if (it == files.end())
      return std::unexpected(StorageError::Gone);
    const std::size_t at = std::min<std::size_t>(offset, it->second.size());
    const std::size_t n = std::min(out.size(), it->second.size() - at);
    std::memcpy(out.data(), it->second.data() + at, n);
    return n;
  }

  [[nodiscard]] std::string ledger_of(const std::string &name) const {
    std::array<char, 512> path{};
    const auto n = ledger_day_path(ledger, name, path);
    CHECK(n.has_value());
    const auto it = ledgers.find(std::string(path.data(), n ? *n : 0));
    return it == ledgers.end() ? std::string() : it->second;
  }
};

// The summary rules of os_logger_upload_render.cpp, for the time only. The
// union belongs to one ledger, and a census rebuilds it from the ledger lines.
struct FakeSummary final : CensusSink {
  explicit FakeSummary(MemFs &f) : fs(f) {}
  MemFs &fs;
  std::uint32_t ledger = 0;
  std::optional<ItemExtent> found{};

  void add(const ItemExtent &x, std::uint32_t id) {
    MemFs::Range next{.ledger = id, .start_us = x.start_us, .end_us = x.end_us};
    if (fs.range && fs.range->ledger == id) {
      next.start_us = std::min(next.start_us, fs.range->start_us);
      next.end_us = std::max(next.end_us, fs.range->end_us);
    }
    fs.range = next;
  }
  void begin() override { found.reset(); }
  void extent(const ItemExtent &x) override {
    if (!found)
      found = x;
    found->start_us = std::min(found->start_us, x.start_us);
    found->end_us = std::max(found->end_us, x.end_us);
  }
  void end() override {
    if (found)
      add(*found, ledger);
    else if (fs.range && fs.range->ledger != ledger)
      fs.range.reset();
  }
};

// The storage worker over MemFs, with the real Planner.
struct FakeStorage final : StoragePort {
  explicit FakeStorage(MemFs &f) : fs(f) {}

  MemFs &fs;
  std::vector<Candidate> candidates = std::vector<Candidate>(kMaxDayFiles);
  std::vector<Source> sources = std::vector<Source>(kMaxDayFiles);
  std::vector<char> names = std::vector<char>(kDayNameBytes);
  std::vector<char> ledger = std::vector<char>(kDayLedgerBytes);
  std::vector<std::string_view> recorded =
      std::vector<std::string_view>(kMaxDayFiles);
  std::vector<std::uint8_t> taken = std::vector<std::uint8_t>(kMaxDayFiles);
  Planner planner{{.candidates = candidates,
                   .sources = sources,
                   .names = names,
                   .ledger = ledger,
                   .recorded = recorded,
                   .taken = taken}};
  bool ready = true;
  bool fail_read = false;
  bool fail_record = false;
  bool fail_load = false;
  bool fail_save = false;
  int saves = 0;
  std::optional<RenderError> render_error{};
  std::string collection = "{\"type\":\"Collection\",\"id\":\"x\"}";
  std::string readme = "# Thing\n";
  std::string agents = "# Agents\n";
  std::vector<ObjectKind> rendered;
  std::string host_name, host_url, source_url, platform;
  std::vector<LedgerEntry> entries;
  std::vector<std::string> entry_names;
  int reads = 0;
  std::vector<std::uint32_t> plans_for;
  // Renders only what the summary holds, as the device does.
  bool with_summary = false;
  FakeSummary summary{fs};
  // The range each rendered document had.
  std::vector<MemFs::Range> published;
  // And its mobility.
  std::vector<std::optional<ItemMobility>> mobilities;

  std::expected<PlanReply, StorageError>
  plan(std::string_view own_thing, std::uint32_t ledger_id, std::int64_t utc_s,
       bool offer_refused = false, std::uint32_t wait_from = kNoWait,
       std::string_view first = {}) override {
    if (!ready)
      return std::unexpected(StorageError::NotReady);
    fs.ledger = ledger_id;
    plans_for.push_back(ledger_id);
    summary.ledger = ledger_id;
    return planner.plan(fs, own_thing, ledger_id, utc_s, &summary,
                        offer_refused, wait_from, first);
  }
  std::expected<std::size_t, StorageError>
  read(const PlannedObject &object, std::uint64_t offset,
       std::span<std::uint8_t> out) override {
    ++reads;
    if (!ready)
      return std::unexpected(StorageError::NotReady);
    if (fail_read)
      return std::unexpected(StorageError::Io);
    const auto &files = object.source == Source::Card ? fs.card : fs.flash;
    const auto it = files.find(std::string(object.view()));
    if (it == files.end())
      return std::unexpected(StorageError::Gone);
    if (offset > it->second.size())
      return std::unexpected(StorageError::Io);
    const std::size_t n =
        std::min<std::size_t>(out.size(), it->second.size() - offset);
    std::memcpy(out.data(), it->second.data() + offset, n);
    return n;
  }
  std::expected<void, StorageError> record(const LedgerEntry &entry,
                                           std::uint32_t ledger_id) override {
    if (!ready)
      return std::unexpected(StorageError::NotReady);
    if (fail_record)
      return std::unexpected(StorageError::Io);
    CHECK(ledger_id == fs.ledger);
    if (entry.extent)
      summary.add(*entry.extent, ledger_id);
    if (entry.refused() && planner.has_refused_line(entry.name)) {
      planner.recorded(entry);
      return {};
    }
    std::array<char, 512> path{};
    const auto p = ledger_day_path(ledger_id, entry.name, path);
    CHECK(p.has_value());
    std::string &text = fs.ledgers[std::string(path.data(), *p)];
    // The appender starts a new line after a torn tail.
    if (!text.empty() && text.back() != '\n')
      text += '\n';
    std::array<char, kLedgerLineMax> line{};
    const auto n = format_ledger_line(entry, line);
    CHECK(n.has_value());
    text.append(line.data(), *n);
    entry_names.emplace_back(entry.name);
    entries.push_back(entry);
    entries.back().name = entry_names.back();
    planner.recorded(entry);
    return {};
  }
  std::expected<std::span<const char>, RenderError>
  render(ObjectKind kind, const CollectionContext &context) override {
    CHECK(context.target != nullptr);
    host_name = context.host_name;
    host_url = context.host_url;
    source_url = context.source_url;
    std::array<char, 256> scheme{};
    const auto fields = storage_fields(*context.target, context.region, scheme);
    platform = fields ? std::string(fields->platform) : std::string();
    if (render_error)
      return std::unexpected(*render_error);
    if (with_summary) {
      if (!fs.range || fs.range->ledger != context.ledger)
        return std::unexpected(RenderError::NoFile);
      published.push_back(*fs.range);
    }
    rendered.push_back(kind);
    mobilities.push_back(planner.latest_mobility(fs));
    const std::string &bytes = kind == ObjectKind::Collection ? collection
                               : kind == ObjectKind::Readme   ? readme
                                                              : agents;
    return std::span<const char>(bytes.data(), bytes.size());
  }
  // NVS osup/put lives in MemFs, so it survives a new FakeStorage. It needs
  // no card, so `ready` does not count.
  std::expected<bool, StorageError> load_put(std::string_view own_thing,
                                             SentPut &out) override {
    if (fail_load)
      return std::unexpected(StorageError::Io);
    return fs.sent_put &&
           decode_sent_put(*fs.sent_put, own_thing, out).has_value();
  }
  std::expected<void, StorageError> save_put(const SentPut *put) override {
    ++saves;
    if (fail_save)
      return std::unexpected(StorageError::Io);
    fs.sent_put.reset();
    if (put) {
      std::array<std::uint8_t, kSentPutBytes> blob{};
      CHECK(encode_sent_put(*put, blob));
      fs.sent_put.emplace(blob.begin(), blob.end());
    }
    return {};
  }
};

// Gives other bytes from the n-th read on, a file that changed after the hash.
struct ChangingStorage final : StoragePort {
  explicit ChangingStorage(MemFs &fs) : inner(fs), entries(inner.entries) {}
  FakeStorage inner;
  std::vector<LedgerEntry> &entries;
  int change_from_read = 0;

  std::expected<PlanReply, StorageError>
  plan(std::string_view thing, std::uint32_t ledger, std::int64_t utc_s,
       bool offer_refused, std::uint32_t wait_from,
       std::string_view first) override {
    return inner.plan(thing, ledger, utc_s, offer_refused, wait_from, first);
  }
  std::expected<std::size_t, StorageError>
  read(const PlannedObject &object, std::uint64_t offset,
       std::span<std::uint8_t> out) override {
    const auto got = inner.read(object, offset, out);
    if (got && *got > 0 && change_from_read > 0 &&
        inner.reads >= change_from_read)
      out[0] ^= 1;
    return got;
  }
  std::expected<void, StorageError> record(const LedgerEntry &entry,
                                           std::uint32_t ledger) override {
    return inner.record(entry, ledger);
  }
  std::expected<std::span<const char>, RenderError>
  render(ObjectKind kind, const CollectionContext &context) override {
    return inner.render(kind, context);
  }
  std::expected<bool, StorageError> load_put(std::string_view own_thing,
                                             SentPut &out) override {
    return inner.load_put(own_thing, out);
  }
  std::expected<void, StorageError> save_put(const SentPut *put) override {
    return inner.save_put(put);
  }
};

// The committed target the config side would store.
struct FakeTarget final : TargetSource {
  std::uint32_t gen = 1;
  bool enabled = true;
  std::optional<LoadError> error{};
  Target t = kCoopTarget;
  std::string key_id, secret, service_account = "example--board",
                              sc_key = std::string(kApiKey), sas, source_url,
                              host_name, host_url, ca;
  int loads = 0;
  std::uint32_t reload_count = 0;

  std::uint32_t generation() const override { return gen; }
  std::uint32_t reloads() const override { return reload_count; }
  bool on() const override { return enabled; }
  std::expected<void, LoadError> load(StoredTarget &out) override {
    ++loads;
    if (error)
      return std::unexpected(*error);
    out.kind = t.kind;
    out.flavor = t.flavor;
    out.style = t.style;
    out.create_only = t.create_only;
    out.http_lan = t.allow_http_lan;
    bool ok = out.endpoint.set(t.endpoint) &&
              out.public_endpoint.set(t.public_endpoint) &&
              out.region.set(t.region) && out.bucket.set(t.bucket) &&
              out.product.set(t.product) && out.account.set(t.account) &&
              out.prefix.set(t.prefix) && out.source_url.set(source_url) &&
              out.host_name.set(host_name) && out.host_url.set(host_url) &&
              out.key_id.set(key_id) && out.secret.set(secret) &&
              out.service_account.set(service_account) &&
              out.sc_key.set(sc_key) && out.sas.set(sas) && out.ca_pem.set(ca);
    CHECK(ok);
    return {};
  }
};

FakeTarget static_target(const Target &target) {
  FakeTarget f;
  f.t = target;
  f.service_account.clear();
  f.sc_key.clear();
  f.key_id = std::string(kStaticKeyId);
  f.secret = std::string(kStaticSecret);
  return f;
}

constexpr std::string_view kBootId = "0123456789abcdef0123456789abcdef";
// The board segment stays "cores3" here and in FakeCloud above. It is part
// of the signed path, so the footer slug would move the pinned signatures.
const EngineConfig kDevConfig{.thing = kThingId,
                              .board = "cores3",
                              .tree = Tree::Dev,
                              .boot_id = kBootId,
                              .firmware = "opensensor-space-firmware-0.3"};
const EngineConfig kRootConfig{.thing = kThingId,
                               .board = "cores3",
                               .tree = Tree::Root,
                               .boot_id = kBootId,
                               .firmware = "opensensor-space-firmware-0.3"};

Environment running(std::uint64_t mono_ms = 1000, std::int64_t utc = kNow) {
  return {.network_up = true,
          .clock = ClockSource::Network,
          .utc_s = utc,
          .mono_ms = mono_ms,
          .storage_ready = true,
          .owner_provider = "Walkthru Earth",
          .owner_url = "https://walkthru.earth"};
}

void sample_archive(MemFs &fs) {
  fs.card[dated(27, 845)] = std::string(3000, 'b');
  fs.card[dated(26, 2300)] = std::string(2500, 'a');
  fs.card[std::string(kThing) + "/unsynced/boot=ab/data_unsynced_ab_0-3-0."
                                "parquet"] = "u";
  fs.card[std::string(kThing) +
          "/year=2026/month=10/day=27/data_0900.partial"] = "p";
}

// Steps until a request for an object went out or the engine settles. The
// census and empty days take steps that send nothing.
StepResult put_step(Engine &e, const Environment &env) {
  for (int i = 0; i < 200; ++i) {
    const StepResult r = e.step(env);
    if (r.attempted || r.state != State::Uploading)
      return r;
  }
  CHECK(false);
  return {};
}

// A File Item with an extent, as os_stac_item writes it.
std::string item_json(std::string_view start, std::string_view end) {
  return "{\"type\":\"Feature\",\"stac_version\":\"1.1.0\",\"id\":\"x\","
         "\"bbox\":[31.2,30.0,31.25,30.05],\"geometry\":null,"
         "\"properties\":{\"datetime\":null,\"start_datetime\":\"" +
         std::string(start) + "\",\"end_datetime\":\"" + std::string(end) +
         "\",\"note\":{\"bbox\":[1,2]}},\"links\":[],\"assets\":{}}";
}

void test_engine_happy_and_rerun() {
  RefSha256 hash;
  MemFs fs;
  sample_archive(fs);
  const auto before = fs.card;
  FakeCloud cloud;
  FakeTarget target;
  {
    FakeStorage storage(fs);
    storage.render_error = RenderError::NoFile;
    Engine e(kDevConfig, target, hash, cloud, storage);
    CHECK(e.status().queued == kQueuedUnknown);
    auto r = put_step(e, running());
    CHECK(r.attempted && r.verdict == Verdict::Created &&
          r.kind == ObjectKind::Parquet && r.bytes == 2500);
    // The census ran first, so queued has a value.
    CHECK(e.status().queued == 1);
    CHECK(e.status().state == State::Uploading);
    CHECK(cloud.sts_calls == 1 && cloud.put_calls == 1);
    // Oldest first.
    CHECK(cloud.objects.begin()->first.ends_with("day%3D26/data_2300.parquet"));
    CHECK(cloud.objects.begin()->second == std::string(2500, 'a'));
    r = put_step(e, running(2000, kNow + 60));
    CHECK(r.verdict == Verdict::Created);
    CHECK(cloud.sts_calls == 1 && cloud.put_calls == 2);
    CHECK(e.status().queued == 0 && e.status().done == 2 &&
          e.status().kib == 5 && e.status().last_ok == kNow + 60);
    r = put_step(e, running(3000, kNow + 120));
    CHECK(!r.attempted && r.state == State::Idle);
    CHECK(e.status().state == State::Idle);
    CHECK(cloud.put_calls == 2 && cloud.signatures_checked == 2);
  }
  CHECK(fs.ledger_of(dated(26, 2300)).find(dated(26, 2300) + " 2500 ") == 0);
  CHECK(fs.ledger_of(dated(26, 2300))
            .find(" 9b2cf535f27731c974343645a3985328 ") != std::string::npos);
  // A re-run, even after a reboot, uploads nothing new.
  {
    FakeStorage storage(fs);
    storage.render_error = RenderError::NoFile;
    Engine again(kDevConfig, target, hash, cloud, storage);
    const auto r = put_step(again, running());
    CHECK(!r.attempted && r.state == State::Idle);
    CHECK(again.status().queued == 0);
    CHECK(cloud.put_calls == 2 && cloud.sts_calls == 1);
  }
  // Another destination keeps its own ledger, so every file goes up again
  // and the first ledger stays as it was (decision 0006, #144).
  {
    const std::uint32_t first_ledger = target_ledger(target.t);
    std::array<char, 512> path{};
    const auto p = ledger_day_path(first_ledger, dated(26, 2300), path);
    CHECK(p.has_value());
    const std::string kept = fs.ledgers[std::string(path.data(), *p)];
    FakeStorage storage(fs);
    storage.render_error = RenderError::NoFile;
    Engine moved(kDevConfig, target, hash, cloud, storage);
    target.t.prefix = "moved";
    ++target.gen;
    const std::string kept_prefix = cloud.path_prefix;
    cloud.path_prefix =
        "/walkthru-earth/opensensor-space/moved/dev/opensensor-space-firmware/"
        "cores3/thing%3D";
    cloud.pin_signatures = false;
    auto r = put_step(moved, running());
    CHECK(r.attempted && r.verdict == Verdict::Created && r.bytes == 2500);
    CHECK(moved.status().queued == 1);
    r = put_step(moved, running(2000, kNow + 60));
    CHECK(r.verdict == Verdict::Created && cloud.put_calls == 4);
    const std::uint32_t second_ledger = target_ledger(target.t);
    CHECK(second_ledger != first_ledger);
    CHECK(!storage.plans_for.empty() &&
          std::ranges::all_of(storage.plans_for, [&](std::uint32_t l) {
            return l == second_ledger;
          }));
    CHECK(fs.ledger_of(dated(26, 2300)).find(dated(26, 2300) + " 2500 ") == 0);
    CHECK(fs.ledgers[std::string(path.data(), *p)] == kept);
    target.t.prefix = kCoopTarget.prefix;
    ++target.gen;
    cloud.path_prefix = kept_prefix;
    cloud.pin_signatures = true;
  }
  // The archive is never deleted, renamed or relabelled.
  CHECK(fs.card == before);
  // The API key only ever travels in the STS body.
  for (const std::string &s : cloud.seen)
    CHECK(s.find("sck") == std::string::npos);
}

// A 412 without a remembered PUT. The store has the name and the board cannot
// say whose bytes it holds, so the file is `taken` and never in `done` (0007).
void test_engine_lost_ledger_is_taken() {
  RefSha256 hash;
  MemFs fs;
  sample_archive(fs);
  const auto before = fs.card;
  FakeCloud cloud;
  FakeTarget target;
  {
    FakeStorage storage(fs);
    Engine a(kDevConfig, target, hash, cloud, storage);
    CHECK(put_step(a, running()).verdict == Verdict::Created);
  }
  fs.ledgers.clear();
  {
    FakeStorage storage(fs);
    storage.render_error = RenderError::NoFile;
    Engine b(kDevConfig, target, hash, cloud, storage);
    CHECK(b.status().taken == kQueuedUnknown);
    const auto r = put_step(b, running());
    CHECK(r.verdict == Verdict::Taken && r.err == ErrClass::None &&
          r.state == State::Uploading);
    CHECK(b.status().done == 0 && b.status().kib == 0 &&
          b.status().last_ok == 0 && b.status().last_err == kNow);
    CHECK(b.status().err == ErrClass::None && b.status().taken == 1);
    const std::string day26 = fs.ledger_of(dated(26, 2300));
    CHECK(day26.find(dated(26, 2300) + " 2500 ") == 0);
    CHECK(day26.find(" taken ") != std::string::npos);
    // The upload goes on with the next file, with no backoff.
    CHECK(put_step(b, running(1000)).verdict == Verdict::Created);
    CHECK(b.status().done == 1 && b.status().taken == 1);
    CHECK(put_step(b, running(3000)).state == State::Idle);
    CHECK(b.status().queued == 0 && b.status().taken == 1);
  }
  // Still counted after a restart, and the file never goes again.
  {
    const int puts = cloud.put_calls;
    FakeStorage storage(fs);
    storage.render_error = RenderError::NoFile;
    Engine c(kDevConfig, target, hash, cloud, storage);
    CHECK(put_step(c, running()).state == State::Idle);
    CHECK(c.status().taken == 1 && c.status().queued == 0 &&
          c.status().done == 0 && cloud.put_calls == puts);
    // A new commit of the same target keeps the count of its ledger.
    ++target.gen;
    CHECK(put_step(c, running(2000)).state == State::Idle);
    CHECK(c.status().taken == 1);
    // Another destination has its own count. Page 11 says null, never the
    // count of the old one, until the census of the new one ends.
    target.t.product = "other-product";
    ++target.gen;
    auto r = c.step(running(4000));
    CHECK(r.state == State::Uploading && !r.attempted);
    CHECK(c.status().taken == kQueuedUnknown);
    while (c.status().taken == kQueuedUnknown) {
      CHECK(!r.attempted);
      r = c.step(running(4000));
    }
    CHECK(c.status().taken == 0);
    target.t.product = kCoopTarget.product;
    ++target.gen;
  }
  CHECK(fs.card == before);
  // A torn last line is fenced off by the next append.
  fs.ledgers.clear();
  {
    std::array<char, 512> path{};
    const auto p =
        ledger_day_path(target_ledger(kCoopTarget), dated(26, 2300), path);
    CHECK(p.has_value());
    fs.ledgers[std::string(path.data(), *p)] =
        std::string(kThing) + "/year=2026/month=10/day=26/data_23";
    FakeStorage storage(fs);
    Engine d(kDevConfig, target, hash, cloud, storage);
    CHECK(put_step(d, running()).verdict == Verdict::Taken);
    FakeLedger check;
    check.text = fs.ledger_of(dated(26, 2300));
    CHECK(check.contains(dated(26, 2300)) && check.taken(dated(26, 2300)));
  }
}

void test_engine_gates() {
  RefSha256 hash;
  MemFs fs;
  sample_archive(fs);
  FakeCloud cloud;
  FakeTarget target;
  FakeStorage storage(fs);
  Engine e(kDevConfig, target, hash, cloud, storage);
  target.enabled = false;
  CHECK(e.step(running()).state == State::Off);
  target.enabled = true;
  Environment in = running();
  in.clock = ClockSource::Rtc;
  CHECK(e.step(in).state == State::WaitClock);
  in.clock = ClockSource::None;
  CHECK(e.step(in).state == State::WaitClock);
  in = running();
  in.network_up = false;
  CHECK(e.step(in).state == State::WaitNetwork);
  // Network before clock, as the page 11 list reads.
  in.clock = ClockSource::Rtc;
  CHECK(e.step(in).state == State::WaitNetwork);
  in = running();
  in.storage_ready = false;
  CHECK(e.step(in).state == State::WaitStorage);
  // A card that leaves during the plan also waits, without an error.
  storage.ready = false;
  CHECK(e.step(running()).state == State::WaitStorage);
  CHECK(e.status().state == State::WaitStorage &&
        e.status().err == ErrClass::None);
  CHECK(cloud.sts_calls == 0 && cloud.put_calls == 0 && storage.reads == 0);
  storage.ready = true;
  // No committed target.
  target.error = LoadError::NoTarget;
  ++target.gen;
  CHECK(e.step(running()).state == State::NoTarget);
  CHECK(e.status().collection == CollectionState::NoTarget);
  // A damaged one stops with config.
  target.error = LoadError::Damaged;
  ++target.gen;
  CHECK(e.step(running()).state == State::Stopped);
  CHECK(e.status().err == ErrClass::Config);
  CHECK(cloud.sts_calls == 0 && cloud.put_calls == 0);
  // The same generation is not loaded again.
  const int loads = target.loads;
  CHECK(e.step(running()).state == State::Stopped);
  CHECK(target.loads == loads);
  // The config side checked the same target again, so it loads once more
  // with no new gen (#284 review).
  target.error.reset();
  ++target.reload_count;
  CHECK(e.step(running()).state != State::Stopped);
  CHECK(target.loads == loads + 1 && e.status().err == ErrClass::None);
  target.error = LoadError::Damaged;
  ++target.gen;
  CHECK(e.step(running()).state == State::Stopped);
  target.error.reset();
  ++target.gen;
  CHECK(put_step(e, running()).verdict == Verdict::Created);
  CHECK(e.status().err == ErrClass::None);
}

void test_engine_stops_and_retry() {
  RefSha256 hash;
  {
    // park() wipes the STS request with the API key in it. The device parks an
    // engine only after its task stopped, which can be inside the request.
    MemFs fs;
    sample_archive(fs);
    FakeCloud cloud;
    FakeTarget target;
    FakeStorage storage(fs);
    Engine e(kDevConfig, target, hash, cloud, storage);
    cloud.on_sts = [&] { e.park(); };
    (void)put_step(e, running());
    CHECK(cloud.sts_calls == 1);
  }
  {
    // A revoked key, STS says InvalidIdentityToken.
    MemFs fs;
    sample_archive(fs);
    FakeCloud cloud;
    cloud.sts_status = 400;
    cloud.sts_body = std::string(kStsDenied);
    FakeTarget target;
    FakeStorage storage(fs);
    Engine e(kDevConfig, target, hash, cloud, storage);
    auto r = put_step(e, running());
    CHECK(r.state == State::Stopped && r.err == ErrClass::Auth);
    CHECK(e.status().code.view() == "InvalidIdentityToken" &&
          e.status().http == 400);
    for (int i = 0; i < 50; ++i)
      CHECK(e.step(running(1000 + i * 3600000ULL)).state == State::Stopped);
    CHECK(cloud.sts_calls == 1 && cloud.put_calls == 0);
    // up.retry runs once more and stops again.
    e.request_retry();
    CHECK(put_step(e, running(5000)).state == State::Stopped);
    CHECK(cloud.sts_calls == 2);
    // A new commit resumes.
    cloud.sts_status = 200;
    cloud.sts_body = std::string(kStsOk);
    ++target.gen;
    CHECK(put_step(e, running(6000)).verdict == Verdict::Created);
    CHECK(cloud.sts_calls == 3);
  }
  {
    // A refused credential stops and drops the session.
    MemFs fs;
    sample_archive(fs);
    FakeCloud cloud;
    cloud.put_status = 403;
    cloud.put_body = "<Error><Code>AccessDenied</Code></Error>";
    FakeTarget target;
    FakeStorage storage(fs);
    Engine e(kDevConfig, target, hash, cloud, storage);
    const auto r = put_step(e, running());
    CHECK(r.state == State::Stopped && r.err == ErrClass::Auth);
    CHECK(!e.has_credentials());
    CHECK(e.step(running(1ULL << 40)).state == State::Stopped);
    CHECK(cloud.put_calls == 1);
  }
  {
    // ExpiredToken renews the source.coop session at once and puts again.
    MemFs fs;
    sample_archive(fs);
    FakeCloud cloud;
    cloud.put_status = 400;
    cloud.put_status_times = 1;
    cloud.put_body = "<Error><Code>ExpiredToken</Code></Error>";
    FakeTarget target;
    FakeStorage storage(fs);
    Engine e(kDevConfig, target, hash, cloud, storage);
    const auto r = put_step(e, running());
    CHECK(r.verdict == Verdict::Created && r.err == ErrClass::None);
    CHECK(cloud.sts_calls == 2 && cloud.put_calls == 2);
    // Twice in a row is an sts backoff, never a loop.
    cloud.put_status_times = 2;
    const auto twice = put_step(e, running(2000));
    CHECK(twice.state == State::Backoff && twice.err == ErrClass::Sts);
  }
  {
    // A 400 the server will never accept stops instead of looping, and so
    // do the other stop classes.
    struct Case {
      int status;
      std::string_view code;
      ErrClass err;
    };
    for (const Case c : {Case{400, "InvalidDigest", ErrClass::Rejected},
                         Case{404, "NoSuchBucket", ErrClass::NotFound},
                         Case{301, "PermanentRedirect", ErrClass::Region},
                         Case{501, "NotImplemented", ErrClass::Rejected}}) {
      MemFs fs;
      sample_archive(fs);
      FakeCloud cloud;
      cloud.put_status = c.status;
      cloud.put_body =
          "<Error><Code>" + std::string(c.code) + "</Code></Error>";
      FakeTarget target;
      FakeStorage storage(fs);
      Engine e(kDevConfig, target, hash, cloud, storage);
      const auto r = put_step(e, running());
      CHECK(r.state == State::Stopped && r.err == c.err);
      CHECK(e.status().code.view() == c.code);
      CHECK(e.step(running(1ULL << 40)).state == State::Stopped);
    }
  }
}

// A 403 whose body could not be read still stops, for STS and for a PUT.
// The transport keeps the status and marks the body cut short (#281).
void test_engine_unread_rejection() {
  RefSha256 hash;
  struct CutBody final : Transport {
    FakeCloud inner;
    bool cut_sts = false;
    std::expected<HttpResponse, TransportFailure>
    send(const HttpRequest &r, std::span<char> out) override {
      if (r.method == "POST" && !cut_sts)
        return inner.send(r, out);
      return HttpResponse{.status = 403, .body_bytes = 0, .truncated = true};
    }
  };
  for (const bool sts : {true, false}) {
    MemFs fs;
    sample_archive(fs);
    CutBody cloud;
    cloud.cut_sts = sts;
    FakeTarget target;
    FakeStorage storage(fs);
    Engine e(kDevConfig, target, hash, cloud, storage);
    const auto r = put_step(e, running());
    CHECK(r.state == State::Stopped && stops(r.err));
    CHECK(e.status().http == 403);
  }
}

void test_engine_backoff() {
  RefSha256 hash;
  MemFs fs;
  sample_archive(fs);
  FakeCloud cloud;
  FakeTarget target;
  FakeStorage storage(fs);
  Engine e(kDevConfig, target, hash, cloud, storage);
  // Each transport failure maps to its contract class.
  struct Case {
    TransportError error;
    ErrClass err;
  };
  std::uint64_t now = 1000;
  std::uint32_t failures = 0;
  for (const Case c : {Case{TransportError::Connect, ErrClass::Connect},
                       Case{TransportError::Dns, ErrClass::Dns},
                       Case{TransportError::Tls, ErrClass::Tls},
                       Case{TransportError::Timeout, ErrClass::Timeout},
                       Case{TransportError::Io, ErrClass::Connect}}) {
    cloud.fail_transport = c.error;
    const auto r = put_step(e, running(now));
    CHECK(r.state == State::Backoff && r.err == c.err);
    ++failures;
    const std::uint32_t delay = backoff_ms(failures);
    CHECK(e.status().retry_s == delay / 1000);
    CHECK(e.step(running(now + delay - 1)).state == State::Backoff);
    now += delay;
  }
  cloud.fail_transport.reset();
  cloud.put_status = 503;
  cloud.put_body = "<Error><Code>ServiceUnavailable</Code></Error>";
  CHECK(put_step(e, running(now)).err == ErrClass::Server);
  now += backoff_ms(++failures);
  cloud.put_body = "<Error><Code>SlowDown</Code></Error>";
  CHECK(put_step(e, running(now)).err == ErrClass::Throttled);
  now += backoff_ms(++failures);
  cloud.put_status = 403;
  cloud.put_body = "<Error><Code>RequestTimeTooSkewed</Code></Error>";
  CHECK(put_step(e, running(now)).err == ErrClass::Skew);
  // The cap, 1 h.
  CHECK(e.status().retry_s <= 3600);
  now += backoff_ms(++failures);
  // up.retry clears a backoff too.
  cloud.put_status = 0;
  e.request_retry();
  CHECK(put_step(e, running(now - 1)).verdict == Verdict::Created);
  CHECK(e.status().err == ErrClass::None);
  // Close to expiry the credentials refresh before the next PUT. The fresh
  // STS reply expires too soon as well, which is an sts backoff.
  const int sts = cloud.sts_calls;
  CHECK(put_step(e, running(now + 1, 1793095200 - 200)).err == ErrClass::Sts);
  CHECK(cloud.sts_calls == sts + 1);
  // A listing that fails is io.
  fs.fail_list = true;
  e.request_retry();
  CHECK(put_step(e, running(now + 2)).err == ErrClass::Io);
}

void test_engine_config_guard() {
  RefSha256 hash;
  MemFs fs;
  sample_archive(fs);
  FakeCloud cloud;
  // A target that fails validation sends nothing, the key included.
  for (const std::string_view endpoint :
       {"https://sts.example.org", "http://data.source.coop"}) {
    FakeTarget target;
    target.t.endpoint = endpoint;
    FakeStorage storage(fs);
    Engine m(kDevConfig, target, hash, cloud, storage);
    const auto r = put_step(m, running());
    CHECK(r.state == State::Stopped && r.err == ErrClass::Config);
  }
  CHECK(cloud.sts_calls == 0 && cloud.put_calls == 0);
  // Plain http to a public address, or with http_lan off, is http_refused.
  RecordingCloud lan;
  for (const bool flag : {true, false}) {
    FakeTarget target = static_target(kMinioTarget);
    target.t.endpoint =
        flag ? "http://8.8.8.8:9000" : "http://192.168.1.20:9000";
    target.t.allow_http_lan = !flag ? false : true;
    FakeStorage storage(fs);
    Engine e(kDevConfig, target, hash, lan, storage);
    const auto r = put_step(e, running());
    CHECK(r.state == State::Stopped && r.err == ErrClass::HttpRefused);
  }
  // No key, or a key id no store could parse, sends nothing.
  for (const std::string_view id : {"", "thing/01", "thing,01"}) {
    FakeTarget target = static_target(kAwsTarget);
    target.key_id = id;
    FakeStorage storage(fs);
    Engine e(kDevConfig, target, hash, lan, storage);
    CHECK(put_step(e, running()).err == ErrClass::Config);
  }
  CHECK(lan.sent.empty());
}

const std::string kFirstObject =
    "dev/opensensor-space-firmware/cores3/"
    "thing%3D8d5b4f8e-0f6b-4b3e-9c55-2b8d0e7c1a10/year%3D2026/month%3D10/"
    "day%3D26/data_2300.parquet";

// Static keys, no STS and no token. Each Authorization is pinned by the
// separate Python SigV4 that reproduces expected_signature() above.
void test_engine_static_keys() {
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
       "eu-central-1/s3/aws4_request, SignedHeaders=cache-control;"
       "content-md5;content-type;host;if-none-match;x-amz-content-sha256;x-amz-"
       "date, Signature="
       "b83b2f9dd34885f44deae4b19c06daa9bfb454f09968e6f06cefde24a214882c",
       "if-none-match"},
      {kMinioTarget, Scheme::Http, "192.168.1.20", 9000,
       "/opensensor/" + kFirstObject,
       "AWS4-HMAC-SHA256 Credential=AKIAIOSFODNN7EXAMPLE/20261027/us-east-1/"
       "s3/aws4_request, SignedHeaders=cache-control;content-md5;"
       "content-type;host;if-none-match;"
       "x-amz-content-sha256;x-amz-date, Signature="
       "8a19e95bdcbc7b2454353d5ed7efa1e359f86613cde5a0a32562601c4ec9cfc8",
       "if-none-match"},
      {kGcsTarget, Scheme::Https, "storage.googleapis.com", 0,
       "/opensensor-gcs/air/" + kFirstObject,
       "AWS4-HMAC-SHA256 Credential=AKIAIOSFODNN7EXAMPLE/20261027/auto/s3/"
       "aws4_request, SignedHeaders=cache-control;content-md5;content-type;"
       "host;x-amz-content-sha256;"
       "x-amz-date;x-goog-if-generation-match, Signature="
       "fd983e23a441658d272e284b885a71f229150ab00c02b7a55d6d17a35c06a423",
       "x-goog-if-generation-match"},
  };
  for (const Case &c : cases) {
    RefSha256 hash;
    MemFs fs;
    sample_archive(fs);
    RecordingCloud cloud;
    FakeTarget target = static_target(c.target);
    {
      FakeStorage storage(fs);
      Engine e(kDevConfig, target, hash, cloud, storage);
      CHECK(put_step(e, running()).verdict == Verdict::Created);
      CHECK(cloud.sent.size() == 1);
      const auto &put = cloud.sent.front();
      CHECK(put.method == "PUT" && put.scheme == c.scheme &&
            put.host == c.host && put.port == c.port && put.path == c.path &&
            put.query.empty() && put.ca.empty());
      CHECK(put.header("authorization") == c.authorization);
      CHECK(put.header(c.precondition).has_value());
      CHECK(!put.header("x-amz-security-token"));
      CHECK(put.body == std::string(2500, 'a'));
    }
    // A lost ledger cannot tell whose bytes the store holds.
    fs.ledgers.clear();
    FakeStorage storage(fs);
    Engine again(kDevConfig, target, hash, cloud, storage);
    CHECK(put_step(again, running()).verdict == Verdict::Taken);
    CHECK(cloud.sent.size() == 2);
  }
  {
    // A static key never sends a token. An ExpiredToken reply to an s3
    // target waits for the phone, the device cannot renew it.
    RefSha256 hash;
    MemFs fs;
    sample_archive(fs);
    RecordingCloud cloud;
    FakeTarget target = static_target(kAwsTarget);
    FakeStorage storage(fs);
    Engine e(kDevConfig, target, hash, cloud, storage);
    CHECK(put_step(e, running()).verdict == Verdict::Created);
    cloud.put_status = 400;
    cloud.put_body = "<Error><Code>ExpiredToken</Code></Error>";
    const auto r = put_step(e, running(2000));
    CHECK(r.state == State::Stopped && r.err == ErrClass::Auth);
  }
  {
    // The owner CA reaches the transport, nothing else changes.
    RefSha256 hash;
    MemFs fs;
    sample_archive(fs);
    RecordingCloud cloud;
    FakeTarget target = static_target(kMinioTarget);
    target.ca =
        "-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----\n";
    FakeStorage storage(fs);
    Engine e(kDevConfig, target, hash, cloud, storage);
    CHECK(put_step(e, running()).verdict == Verdict::Created);
    CHECK(cloud.sent.front().ca == target.ca);
  }
}

void test_engine_azure() {
  RefSha256 hash;
  MemFs fs;
  sample_archive(fs);
  RecordingCloud cloud;
  cloud.created_status = 201;
  cloud.exists_status = 409;
  cloud.exists_body = "<?xml version=\"1.0\" encoding=\"utf-8\"?><Error><Code>"
                      "BlobAlreadyExists</Code></Error>";
  FakeTarget target;
  target.t = kAzureTarget;
  target.service_account.clear();
  target.sc_key.clear();
  target.sas = std::string(kSas);
  {
    FakeStorage storage(fs);
    Engine e(kDevConfig, target, hash, cloud, storage);
    CHECK(put_step(e, running()).verdict == Verdict::Created);
    CHECK(cloud.sent.size() == 1);
    const auto &put = cloud.sent.front();
    CHECK(put.method == "PUT" && put.scheme == Scheme::Https &&
          put.host == "acct.blob.core.windows.net" && put.port == 0 &&
          put.path == "/opensensor/" + kFirstObject && put.query == kSas);
    CHECK(put.header("x-ms-blob-type") == "BlockBlob");
    CHECK(put.header("x-ms-date") == "Tue, 27 Oct 2026 09:05:07 GMT");
    CHECK(put.header("if-none-match") == "*");
    CHECK(!put.header("authorization"));
    for (const auto &[name, value] : put.headers)
      CHECK(value.find("EXAMPLEsig") == std::string::npos);
    CHECK(put.path.find("EXAMPLEsig") == std::string::npos);
    // The status never holds the SAS.
    std::array<char, kStatusJsonMax> json{};
    const auto n = format_status_json(e.status(), json);
    CHECK(n && std::string_view(json.data(), *n).find("sig") ==
                   std::string_view::npos);
  }
  fs.ledgers.clear();
  {
    FakeStorage storage(fs);
    Engine again(kDevConfig, target, hash, cloud, storage);
    CHECK(put_step(again, running()).verdict == Verdict::Taken);
    CHECK(fs.ledger_of(dated(26, 2300)).find(dated(26, 2300) + " 2500 ") == 0);
  }
  // A refused SAS stops until the phone sends a new one.
  cloud.put_status = 403;
  cloud.put_body = "<Error><Code>AuthenticationFailed</Code></Error>";
  {
    MemFs other;
    sample_archive(other);
    FakeStorage storage(other);
    Engine refused(kDevConfig, target, hash, cloud, storage);
    CHECK(put_step(refused, running()).err == ErrClass::Auth);
  }
  // An expired SAS sends nothing and stops with expired.
  const std::size_t before = cloud.sent.size();
  {
    FakeStorage storage(fs);
    Engine late(kDevConfig, target, hash, cloud, storage);
    // 2027-01-01, after the SAS se.
    const auto r = put_step(late, running(1000, 1798761600));
    CHECK(r.state == State::Stopped && r.err == ErrClass::Expired);
  }
  // No SAS, or one that cannot write, sends nothing.
  for (const std::string_view sas :
       {std::string_view{},
        std::string_view{
            "sv=2026-04-06&sr=c&sp=r&se=2026-12-31&sig=EXAMPLEsig"}}) {
    target.sas = sas;
    ++target.gen;
    FakeStorage storage(fs);
    Engine none(kDevConfig, target, hash, cloud, storage);
    CHECK(put_step(none, running()).err == ErrClass::Config);
  }
  CHECK(cloud.sent.size() == before);
}

// The object path the request carries for an archive name, '=' encoded.
std::string encoded(std::string name) {
  for (auto at = name.find('='); at != std::string::npos;
       at = name.find('=', at))
    name.replace(at, 1, "%3D");
  return name;
}

// Parquet, then its File Item with the extent in the ledger, then README.md,
// AGENTS.md and the Collection last, on a Root tree with a prefix.
void test_engine_items_and_collection() {
  RefSha256 hash;
  MemFs fs;
  const std::string p1 = dated(26, 2300);
  const std::string s1 = sidecar_of(p1);
  fs.card[p1] = std::string(100, 'a');
  fs.card[s1] = item_json("2026-10-26T23:00:00Z", "2026-10-26T23:59:50.5Z");
  RecordingCloud cloud;
  FakeTarget target = static_target(kAwsTarget);
  FakeStorage storage(fs);
  Engine e(kRootConfig, target, hash, cloud, storage);
  CHECK(e.step(running()).state == State::Uploading);
  CHECK(e.status().collection == CollectionState::Ok);
  std::vector<StepResult> steps;
  for (int i = 0; i < 50 && e.status().state != State::Idle; ++i) {
    const auto r = e.step(running(1000 + i));
    if (r.attempted)
      steps.push_back(r);
  }
  // One step each for the Parquet and the Item. The three Collection files
  // go in one step, the Collection last.
  CHECK(steps.size() == 3 && cloud.sent.size() == 5);
  CHECK(steps[2].kind == ObjectKind::Collection);
  const std::array kinds = {ObjectKind::Parquet, ObjectKind::Sidecar,
                            ObjectKind::Readme, ObjectKind::Agents,
                            ObjectKind::Collection};
  const std::string root = "/air/thing%3D" + std::string(kThingId) + "/";
  const std::array paths = {"/air/" + encoded(p1), "/air/" + encoded(s1),
                            root + "README.md", root + "AGENTS.md",
                            root + "collection.json"};
  for (std::size_t i = 0; i < cloud.sent.size(); ++i) {
    CHECK(steps[std::min<std::size_t>(i, 2)].verdict == Verdict::Created);
    CHECK(cloud.sent[i].path == paths[i]);
    CHECK(cloud.sent[i].header("content-type") == content_type_of(kinds[i]));
    CHECK(cloud.sent[i].header("if-none-match").has_value() == (i < 2));
  }
  CHECK(cloud.sent[1].header("content-type") == "application/geo+json");
  CHECK(cloud.sent[2].header("content-type") == "text/markdown; charset=utf-8");
  CHECK(cloud.sent[4].body == storage.collection);
  CHECK(storage.rendered ==
        std::vector<ObjectKind>(kinds.begin() + 2, kinds.end()));
  // The ledger holds the Parquet and the Item with its extent, never the
  // Collection files.
  CHECK(storage.entries.size() == 2);
  CHECK(!storage.entries[0].extent);
  CHECK(storage.entries[1].extent.has_value());
  const ItemExtent x = *storage.entries[1].extent;
  CHECK(x.start_us == 1793055600LL * 1000000 &&
        x.end_us == 1793059190LL * 1000000 + 500000);
  CHECK(x.bbox == (std::array{31.2, 30.0, 31.25, 30.05}));
  const std::string day = fs.ledger_of(p1);
  CHECK(day.find(" 1793055600000000 1793059190500000 31.2 30 31.25 30.05 ") !=
        std::string::npos);
  CHECK(day.find("collection") == std::string::npos);
  // Nothing new, no new Collection. A new file brings all three again.
  CHECK(put_step(e, running(5000)).state == State::Idle);
  CHECK(cloud.sent.size() == 5);
  const std::string p2 = dated(27, 845);
  fs.card[p2] = std::string(10, 'c');
  storage.planner.changed(p2, 1);
  CHECK(e.step(running(6000)).attempted);
  CHECK(e.status().queued == 0);
  for (int i = 0; i < 20 && e.status().state != State::Idle; ++i)
    (void)e.step(running(6001 + i));
  CHECK(cloud.sent.size() == 9);
  CHECK(cloud.sent.back().path == root + "collection.json");
  // An Item that cannot be read still uploads, without an extent.
  const std::string s2 = sidecar_of(p2);
  fs.card[s2] = "{\"type\":\"Feature\"}";
  storage.planner.changed(s2, 1);
  CHECK(e.step(running(7000)).attempted);
  for (int i = 0; i < 20 && e.status().state != State::Idle; ++i)
    (void)e.step(running(7001 + i));
  CHECK(cloud.sent.size() == 13);
  CHECK(e.step(running(8000)).state == State::Idle);
  CHECK(storage.entries.size() == 4 && !storage.entries[3].extent);
  // The Collection context carries the host and mirror keys.
  CHECK(storage.host_name.empty() && storage.source_url.empty());
}

// A render that cannot get PSRAM or the stored extent backs off and keeps
// the Collection due, so it goes out once the render works (#281).
void test_engine_render_unavailable() {
  RefSha256 hash;
  MemFs fs;
  const std::string p1 = dated(26, 2300);
  fs.card[p1] = std::string(100, 'a');
  fs.card[sidecar_of(p1)] =
      item_json("2026-10-26T23:00:00Z", "2026-10-26T23:59:50Z");
  RecordingCloud cloud;
  FakeTarget target = static_target(kAwsTarget);
  FakeStorage storage(fs);
  storage.render_error = RenderError::Unavailable;
  Engine e(kRootConfig, target, hash, cloud, storage);
  StepResult r{};
  for (int i = 0; i < 50 && e.status().state != State::Backoff; ++i)
    r = e.step(running(1000 + i));
  CHECK(e.status().state == State::Backoff && r.err == ErrClass::Io);
  CHECK(cloud.sent.size() == 2 && storage.rendered.empty());
  storage.render_error.reset();
  // Still in backoff, nothing goes.
  CHECK(e.step(running(2000)).state == State::Backoff);
  CHECK(cloud.sent.size() == 2);
  for (int i = 0; i < 20 && e.status().state != State::Idle; ++i)
    (void)e.step(running(5 * 60 * 1000 + i));
  CHECK(cloud.sent.size() == 5);
  CHECK(cloud.sent.back().path ==
        "/air/thing%3D" + std::string(kThingId) + "/collection.json");
  CHECK(e.status().err == ErrClass::None);
}

// ---- The public endpoint of a generic target (#336) ----------------------

// One target of upload-targets.json, which test_upload.py writes as one line
// of key=hex pairs. "endpoint" with "{bucket}." is up.s3.style=virtual.
struct Golden {
  std::map<std::string, std::string> fields;
  bool accepted = false;

  [[nodiscard]] std::string_view get(const std::string &key) const {
    const auto it = fields.find(key);
    return it == fields.end() ? std::string_view{}
                              : std::string_view(it->second);
  }
  [[nodiscard]] bool has(const std::string &key) const {
    return fields.contains(key);
  }
  // Views into `endpoint` and this object.
  [[nodiscard]] Target target(std::string &endpoint) const {
    Target t;
    const std::string_view kind = get("kind");
    const std::string_view flavor = get("flavor");
    CHECK(kind == "s3" || kind == "sourcecoop" || kind == "azure_sas");
    t.kind = kind == "s3"           ? TargetKind::S3
             : kind == "sourcecoop" ? TargetKind::SourceCoop
                                    : TargetKind::AzureSas;
    t.flavor = flavor == "aws"   ? S3Flavor::Aws
               : flavor == "gcs" ? S3Flavor::Gcs
                                 : S3Flavor::Generic;
    endpoint = get("endpoint");
    constexpr std::string_view kBucket = "{bucket}.";
    if (const auto at = endpoint.find(kBucket); at != std::string::npos) {
      endpoint.erase(at, kBucket.size());
      t.style = AddressStyle::VirtualHost;
    }
    t.endpoint = endpoint;
    t.allow_http_lan = endpoint.starts_with("http://");
    t.public_endpoint = get("public_endpoint");
    t.region = get("region");
    t.bucket = kind == "s3"           ? get("bucket")
               : kind == "sourcecoop" ? get("account")
                                      : get("container");
    t.product = get("product");
    t.account =
        t.kind == TargetKind::AzureSas ? get("account") : std::string_view{};
    t.prefix = get("prefix");
    return t;
  }
};

std::vector<Golden> golden_targets;

void read_golden_targets(const char *path) {
  std::ifstream in(path);
  const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
  for (std::string line; std::getline(in, line);) {
    Golden g;
    std::istringstream words(line);
    std::string word;
    words >> word;
    CHECK(word == "accepted" || word == "refused");
    g.accepted = word == "accepted";
    while (words >> word) {
      const auto equals = word.find('=');
      std::string value;
      for (std::size_t i = equals + 1; i + 1 < word.size(); i += 2)
        value += static_cast<char>(digit(word[i]) * 16 + digit(word[i + 1]));
      g.fields[word.substr(0, equals)] = value;
    }
    golden_targets.push_back(std::move(g));
  }
  // The two refused ones that are no text never reach a board.
  CHECK(std::ranges::count(golden_targets, true, &Golden::accepted) == 10 &&
        golden_targets.size() == 10 + 52 - 2);
}

// What the Collection takes from a target, and so README.md and AGENTS.md,
// which come from the Collection text.
struct Published {
  std::string glob, type, platform, bucket, region, account, container, title;
  bool operator==(const Published &) const = default;
};
Published published(const Target &t) {
  const ResolvedTarget r = resolved(t);
  std::array<char, kMaxGlobLocation> location{};
  std::array<char, 256> platform{};
  const auto g =
      glob_location(r, {.tree = Tree::Root, .board = "cores3"}, location);
  const auto f = storage_fields(r, t.region, platform);
  CHECK(g.has_value() && f.has_value());
  if (!g || !f)
    return {};
  return {.glob = std::string(g->scheme) + "://" +
                  std::string(location.data(), g->size),
          .type = std::string(f->type),
          .platform = std::string(f->platform),
          .bucket = std::string(f->bucket),
          .region = std::string(f->region),
          .account = std::string(f->account),
          .container = std::string(f->container),
          .title = std::string(f->title)};
}

// The address people read the target at is source.coop.
bool at_source_coop(const Target &t) {
  return (t.public_endpoint.empty() ? t.endpoint : t.public_endpoint) ==
         kSourceCoopUrl;
}

// The spec and region_ok have one rule for a region that is there.
bool bad_region(const Target &t) {
  return !t.region.empty() && !region_ok(t.region);
}

void test_public_endpoint() {
  int gateways = 0;
  int refused = 0;
  int regions = 0;
  for (const Golden &g : golden_targets) {
    std::string endpoint;
    const Target t = g.target(endpoint);
    if (!g.accepted) {
      const auto error = target_error(t);
      if (g.has("public_endpoint") && t.public_endpoint.empty())
        // The spec refuses an empty text, which is a missing field here.
        CHECK(!error);
      else if (t.kind == TargetKind::S3 && t.flavor == S3Flavor::Generic &&
               t.endpoint.empty())
        CHECK(error == TargetError::FixedEndpoint);
      else if (bad_region(t)) {
        CHECK(error == TargetError::BadRegion);
        ++regions;
      } else if (at_source_coop(t))
        CHECK(error == TargetError::BadPrefix && t.prefix.empty());
      else
        CHECK(error == TargetError::BadPublicEndpoint);
      ++refused;
      continue;
    }
    const Published p = published(t);
    const std::string folder = "/thing=" + std::string(g.get("thing")) + "/";
    CHECK(p.glob + folder + "year=*/month=*/day=*/*.parquet" == g.get("glob"));
    CHECK(p.type == g.get("scheme_type") &&
          p.platform == g.get("scheme_platform") &&
          p.bucket == g.get("scheme_bucket") &&
          p.region == g.get("scheme_region") &&
          p.title == g.get("scheme_title") && p.account.empty() &&
          p.container.empty());
    CHECK(p.platform + "/" + p.glob.substr(5) + folder == g.get("https"));
    // A gateway in front of source.coop and a sourcecoop target for the same
    // place publish the same, whatever region signs the upload.
    if (t.public_endpoint == kSourceCoopUrl) {
      const std::size_t slash = t.prefix.find('/');
      CHECK(p == published({.kind = TargetKind::SourceCoop,
                            .bucket = t.bucket,
                            .product = t.prefix.substr(0, slash),
                            .prefix = slash == std::string_view::npos
                                          ? std::string_view{}
                                          : t.prefix.substr(slash + 1)}));
      ++gateways;
    }
    // The upload still goes to up.endpoint, and the address people read at
    // is no part of the destination.
    if (!t.public_endpoint.empty()) {
      Target without = t;
      without.public_endpoint = {};
      std::array<char, kMaxHost> a{};
      std::array<char, kMaxHost> b{};
      const auto x = connect_host(resolved(t), a);
      const auto y = connect_host(resolved(without), b);
      CHECK(x && y &&
            std::string_view(a.data(), *x) == std::string_view(b.data(), *y));
      CHECK(target_ledger(t) == target_ledger(without));
      CHECK((published(without) == p) == (t.public_endpoint == t.endpoint));
    }
  }
  CHECK(refused == 52 - 2 && regions == 10 && gateways == 3);

  // At source.coop the first segment of the prefix is the product, so an
  // empty prefix is refused there and nowhere else.
  Target gateway{.kind = TargetKind::S3,
                 .endpoint = "https://upload.example.org",
                 .public_endpoint = "https://data.source.coop",
                 .bucket = "my-org"};
  CHECK(target_error(gateway) == TargetError::BadPrefix);
  gateway.prefix = "air";
  CHECK(!target_error(gateway));
  gateway.prefix = "";
  gateway.public_endpoint = "https://read.example.org";
  CHECK(!target_error(gateway));
  // The same holds for source.coop as the endpoint, unless people read
  // somewhere else.
  gateway.endpoint = "https://data.source.coop:443";
  CHECK(!target_error(gateway));
  gateway.public_endpoint = {};
  CHECK(target_error(gateway) == TargetError::BadPrefix);
  gateway.endpoint = "https://data.source.coop:8443";
  CHECK(!target_error(gateway));
  gateway.endpoint = "https://store.source.coop";
  CHECK(!target_error(gateway));
  // As the endpoint alone it is a generic store in the documents, with the
  // title and the region of one. Only the public endpoint gives those of
  // source.coop.
  Target plain = gateway;
  plain.endpoint = "https://data.source.coop";
  plain.region = "auto";
  plain.prefix = "air/dev";
  const Published generic = published(plain);
  CHECK(generic.platform == "https://data.source.coop" &&
        generic.title == "S3 compatible object storage" &&
        generic.region == "auto");
  plain.public_endpoint = "https://data.source.coop";
  const Published named = published(plain);
  CHECK(named.platform == generic.platform && named.glob == generic.glob &&
        named.title == "Source Cooperative" && named.region == "us-west-2");

  // Every other kind refuses it, and so does the validator for a bad one.
  for (Target t : {kAwsTarget, kGcsTarget, kCoopTarget, kAzureTarget}) {
    t.public_endpoint = "https://read.example.org";
    CHECK(target_error(t) == TargetError::BadPublicEndpoint);
  }
  // Bounds the golden file does not have.
  for (const std::string_view good :
       {"https://read.example.org:1", "https://read.example.org:65535",
        "https://read.example.org:4430", "https://a.b", "https://1.2.3.4a.x1",
        "https://xn--bcher-kva.example"})
    CHECK(public_endpoint_ok(good));
  for (const std::string_view bad :
       {"", "https://", "https://read.example.1org", "https://1.2.3",
        "https://read.example.org:0443", "https://read.example.org:443/",
        "https://read.example.org:80a", "https://.example.org",
        "http://192.168.1.20:9000", "http://read.example.org:9000"})
    CHECK(!public_endpoint_ok(bad));
}

// A new public endpoint writes README.md, AGENTS.md and the Collection again
// and sends no data file again.
void test_engine_public_endpoint_change() {
  RefSha256 hash;
  MemFs fs;
  const std::string p1 = dated(26, 2300);
  fs.card[p1] = std::string(100, 'a');
  fs.card[sidecar_of(p1)] =
      item_json("2026-10-26T23:00:00Z", "2026-10-26T23:59:50Z");
  RecordingCloud cloud;
  FakeTarget target = static_target({.kind = TargetKind::S3,
                                     .endpoint = "https://upload.example.org",
                                     .region = "us-west-2",
                                     .bucket = "my-org",
                                     .prefix = "air/dev"});
  FakeStorage storage(fs);
  Engine e(kRootConfig, target, hash, cloud, storage);
  std::uint64_t mono = 1000;
  const auto settle = [&] {
    do
      (void)e.step(running(++mono));
    while (e.status().state != State::Idle && mono < 1100);
    CHECK(e.status().state == State::Idle);
  };
  settle();
  CHECK(cloud.sent.size() == 5 &&
        storage.platform == "https://upload.example.org");
  const std::uint32_t ledger = storage.plans_for.back();
  const std::string folder =
      "/my-org/air/dev/thing%3D" + std::string(kThingId) + "/";
  std::size_t sent = cloud.sent.size();
  for (const std::string_view address :
       {"https://data.source.coop", "https://read.example.org", ""}) {
    target.t.public_endpoint = address;
    ++target.gen;
    mono = 1000;
    settle();
    CHECK(cloud.sent.size() == sent + 3);
    CHECK(cloud.sent[sent].path == folder + "README.md" &&
          cloud.sent[sent + 1].path == folder + "AGENTS.md" &&
          cloud.sent[sent + 2].path == folder + "collection.json");
    CHECK(cloud.sent[sent].host == "upload.example.org");
    CHECK(storage.platform ==
          (address.empty() ? std::string_view("https://upload.example.org")
                           : address));
    CHECK(storage.plans_for.back() == ledger && storage.entries.size() == 2);
    sent = cloud.sent.size();
  }
}

// Host names against the owner "Walkthru Earth", and whether the host is the
// owner. The rule is JavaScript trim() and an ASCII case fold, the Collection
// builder's canonical.mjs rule, and tools/test_stac_collection.py holds the
// same names (#287). Never a space and tab trim alone.
struct MirrorName {
  std::string_view host;
  bool owner;
};
constexpr std::string_view kMirrorOwner = "Walkthru Earth";
constexpr MirrorName kMirrorNames[] = {
    {" walkthru EARTH ", true},
    {"\tWalkthru Earth\t", true},
    {"walkthru earth\u3000", true},
    {"\u00a0Walkthru Earth", true},
    {"Walkthru Earth\ufeff", true},
    {"\u2028WALKTHRU earth\u2029", true},
    {"\u2000\u200aWalkthru Earth\u202f\u205f\u1680", true},
    {"\n\v\f\rWalkthru Earth", true},
    // Not ECMAScript spaces, or a space inside the name.
    {"Walkthru Earth\u200b", false},
    {"Walkthru Earth\u0085", false},
    {"Walkthru Earth\u180e", false},
    {"Walkthru\u3000Earth", false},
    {"Walkthru Earth Network", false},
};

void test_engine_collection_state() {
  RefSha256 hash;
  MemFs fs;
  RecordingCloud cloud;
  struct Case {
    std::string_view provider;
    std::string_view owner_url;
    std::string_view host_name;
    std::string_view host_url;
    std::string_view source_url;
    CollectionState want;
  };
  const Case cases[] = {
      {"Walkthru Earth", "https://walkthru.earth", "", "", "",
       CollectionState::Ok},
      {"", "https://walkthru.earth", "", "", "", CollectionState::NoProvider},
      {"Walkthru Earth", "", "", "", "", CollectionState::NoHostUrl},
      // A host that is the owner, case and space folded, needs no via.
      {"Walkthru Earth", "", " walkthru EARTH ", "https://walkthru.earth", "",
       CollectionState::Ok},
      {"Walkthru Earth", "", "Source Cooperative", "", "",
       CollectionState::NoHostUrl},
      {"Walkthru Earth", "", "Source Cooperative", "https://source.coop", "",
       CollectionState::NoSourceUrl},
      {"Walkthru Earth", "", "Source Cooperative", "https://source.coop",
       "https://walkthru.earth/data", CollectionState::Ok},
  };
  for (const Case &c : cases) {
    FakeTarget target = static_target(kAwsTarget);
    target.host_name = c.host_name;
    target.host_url = c.host_url;
    target.source_url = c.source_url;
    FakeStorage storage(fs);
    Engine e(kRootConfig, target, hash, cloud, storage);
    Environment env = running();
    env.owner_provider = c.provider;
    env.owner_url = c.owner_url;
    (void)e.step(env);
    CHECK(e.status().collection == c.want);
    // Not ok publishes no Collection files at all.
    const auto r = put_step(e, env);
    CHECK(r.state == State::Idle);
    CHECK(storage.rendered.empty() == (c.want != CollectionState::Ok));
    if (c.want == CollectionState::Ok) {
      CHECK(storage.host_name == c.host_name &&
            storage.host_url == c.host_url &&
            storage.source_url == c.source_url);
    }
  }
  // A host that is the owner needs no source_url, page 11 says ok. Any other
  // host is a mirror, page 11 says no_source_url and no Collection goes.
  for (const MirrorName &m : kMirrorNames) {
    FakeTarget target = static_target(kAwsTarget);
    target.host_name = m.host;
    target.host_url = "https://walkthru.earth";
    FakeStorage storage(fs);
    Engine e(kRootConfig, target, hash, cloud, storage);
    Environment env = running();
    env.owner_provider = kMirrorOwner;
    (void)e.step(env);
    CHECK(e.status().collection ==
          (m.owner ? CollectionState::Ok : CollectionState::NoSourceUrl));
    std::array<char, kStatusJsonMax> json{};
    const auto n = format_status_json(e.status(), json);
    CHECK(n && std::string_view(json.data(), *n)
                   .contains(m.owner ? "\"collection\":\"ok\""
                                     : "\"collection\":\"no_source_url\""));
    (void)put_step(e, env);
    CHECK(storage.rendered.empty() != m.owner);
  }
}

// The worst case of a power cut, between the Parquet PUT and its ledger line
// or between the Parquet and its sidecar. The ledger resumes and no object
// goes twice as a new object.
void test_engine_power_loss() {
  RefSha256 hash;
  const std::string p1 = dated(26, 2300);
  const std::string s1 = sidecar_of(p1);
  const auto count_puts = [](const RecordingCloud &c, std::string_view tail) {
    return std::ranges::count_if(
        c.sent, [&](const auto &s) { return s.path.ends_with(tail); });
  };
  for (const bool record_lost : {false, true}) {
    MemFs fs;
    fs.card[p1] = std::string(100, 'a');
    fs.card[s1] = item_json("2026-10-26T23:00:00Z", "2026-10-26T23:59:50Z");
    RecordingCloud cloud;
    FakeTarget target = static_target(kAwsTarget);
    {
      FakeStorage storage(fs);
      Engine e(kRootConfig, target, hash, cloud, storage);
      storage.fail_record = record_lost;
      const auto r = put_step(e, running());
      CHECK(r.kind == ObjectKind::Parquet);
      // The power goes here, the engine and the planner with it.
    }
    FakeStorage storage(fs);
    Engine e(kRootConfig, target, hash, cloud, storage);
    for (int i = 0; i < 50 && e.status().state != State::Idle; ++i)
      (void)e.step(running(1000 + i));
    CHECK(e.status().state == State::Idle);
    // One create of each object. A lost line comes back as a 412, and the
    // remembered PUT in NVS says it is ours.
    CHECK(cloud.objects.size() == 5);
    CHECK(count_puts(cloud, ".parquet") == (record_lost ? 2 : 1));
    CHECK(count_puts(cloud, "data_2300.json") == 1);
    FakeLedger check;
    check.text = fs.ledger_of(p1);
    CHECK(check.contains(p1) && check.contains(s1));
    // The Parquet line is first, the sidecar never goes before it.
    CHECK(check.text.find(p1) < check.text.find(s1));
    CHECK((check.text.find(" exists ") != std::string::npos) == record_lost);
    CHECK(!check.taken(p1) && e.status().taken == 0);
    CHECK(e.status().done == (record_lost ? 5U : 4U));
    CHECK(!fs.sent_put);
  }
}

void test_sent_put_format() {
  // One NVS data entry, see "NVS budget" in ble-sync-protocol.md.
  static_assert(kSentPutBytes <= 32);
  SentPut put;
  const std::string name = dated(27, 845, 12);
  CHECK(put.set(name, 0x01020304U, 0xcbf43926, 0x5eed0001));
  std::array<std::uint8_t, kSentPutBytes> blob{};
  CHECK(encode_sent_put(put, blob));
  // Little endian, whatever the host is. The object is 0, 26, 10, 27, 35, 12.
  constexpr std::array<std::uint8_t, 20> head = {
      'O',  'S',  'P',  '1',  0x01, 0x00, 0xed, 0x5e, 0x26, 0x39,
      0xf4, 0xcb, 0x04, 0x03, 0x02, 0x01, 0x8c, 0xd1, 0x56, 0x0d};
  CHECK(std::ranges::equal(std::span(blob).first(head.size()), head));
  SentPut back;
  CHECK(decode_sent_put(blob, kThingId, back));
  CHECK(back.matches(name, put.bytes, 0xcbf43926, 0x5eed0001));
  CHECK(!back.matches(dated(27, 845), put.bytes, put.crc32, put.ledger));
  CHECK(!back.matches(name, put.bytes + 1, put.crc32, put.ledger));
  CHECK(!back.matches(name, put.bytes, put.crc32 + 1, put.ledger));
  CHECK(!back.matches(name, put.bytes, put.crc32, put.ledger + 1));
  // Another Thing, one flipped bit or a cut anywhere is damaged.
  CHECK(!decode_sent_put(blob, kOtherThingId, back));
  const auto data = std::span<const std::uint8_t>(blob);
  for (std::size_t i = 0; i < blob.size(); ++i) {
    auto bad = blob;
    bad[i] ^= 0x10;
    CHECK(!decode_sent_put(bad, kThingId, back));
    CHECK(!decode_sent_put(data.first(i), kThingId, back));
  }
  std::array<std::uint8_t, kSentPutBytes + 1> longer{};
  std::ranges::copy(blob, longer.begin());
  CHECK(!decode_sent_put(longer, kThingId, back));
  // Every name of a data file comes back as it was, and no two are one value.
  std::set<std::vector<std::uint8_t>> seen;
  std::size_t names = 0;
  const auto round = [&](const std::string &object) {
    CHECK(put.set(object, UINT32_MAX, 2, 3) && encode_sent_put(put, blob));
    CHECK(decode_sent_put(blob, kThingId, back) && back.view() == object);
    seen.emplace(blob.begin(), blob.end());
    ++names;
  };
  for (int slot = 0; slot < 96; ++slot)
    for (int number = 1; number <= 99; ++number) {
      const std::string parquet =
          dated(27, slot / 4 * 100 + slot % 4 * 15, number);
      round(parquet);
      round(sidecar_of(parquet));
    }
  for (const char *day :
       {"year=2024/month=01/day=01", "year=2024/month=12/day=31",
        "year=2099/month=12/day=31"})
    round(replace(dated(27, 0), "year=2026/month=10/day=27", day));
  CHECK(seen.size() == names);
  // A value no name packs to is refused, also with a good CRC.
  const auto sealed = [&](std::uint32_t object) {
    auto bytes = std::vector<std::uint8_t>(blob.begin(), blob.end() - 4);
    for (std::size_t i = 0; i < 4; ++i)
      bytes[16 + i] = static_cast<std::uint8_t>(object >> (8 * i));
    auto all = bytes;
    for (const char c : std::string_view(kThingId))
      all.push_back(static_cast<std::uint8_t>(c));
    const std::uint32_t sum = opensensor::crc::crc32(all);
    for (std::size_t i = 0; i < 4; ++i)
      bytes.push_back(static_cast<std::uint8_t>(sum >> (8 * i)));
    return decode_sent_put(bytes, kThingId, back).has_value();
  };
  constexpr std::uint32_t kGood = 0x0d56d18c;
  CHECK(sealed(kGood));
  CHECK(!sealed(kGood | 1U << 31));       // the bit above the object
  CHECK(!sealed(kGood & ~0x7fU));         // number 0
  CHECK(!sealed((kGood & ~0x7fU) | 100)); // number 100
  CHECK(!sealed(kGood | 0x7fU << 7));     // slot 127 of the day
  CHECK(!sealed(kGood & ~(0x0fU << 19))); // month 0
  // What does not fit is never saved. The copy in RAM still answers.
  CHECK(put.set(name, std::uint64_t{UINT32_MAX} + 1, 2, 3));
  CHECK(!encode_sent_put(put, blob));
  for (const std::string &other :
       {std::string(kThing) + "/collection.json",
        replace(name, "year=2026", "year=2128"), std::string("a.parquet")}) {
    CHECK(put.set(other, 1, 2, 3));
    CHECK(!encode_sent_put(put, blob));
  }
  CHECK(!put.set(std::string(kMaxArchiveName + 1, 'a'), 1, 2, 3));
}

// Time past every backoff these tests reach.
constexpr std::uint64_t kHour = 3600000;

// The store may hold our bytes, so the 412 of the retry is our own. A failed
// connect in between changes nothing, and a restart keeps it through NVS.
void test_engine_remembered_put() {
  RefSha256 hash;
  const std::string p1 = dated(26, 2300);
  enum class Loss { Answer, Gateway, Ledger };
  for (const Loss loss : {Loss::Answer, Loss::Gateway, Loss::Ledger}) {
    for (const bool restart : {false, true}) {
      for (const bool moved : {false, true}) {
        MemFs fs;
        fs.card[p1] = std::string(100, 'a');
        RecordingCloud cloud;
        FakeTarget target = static_target(kAwsTarget);
        std::optional<FakeStorage> storage(std::in_place, fs);
        storage->render_error = RenderError::NoFile;
        std::optional<Engine> e(std::in_place, kRootConfig, target, hash, cloud,
                                *storage);
        const auto again = [&] {
          if (!restart)
            return;
          e.reset();
          storage.emplace(fs);
          storage->render_error = RenderError::NoFile;
          e.emplace(kRootConfig, target, hash, cloud, *storage);
        };
        if (loss == Loss::Answer)
          cloud.fail_next = TransportFailure{TransportError::Timeout, true};
        if (loss == Loss::Gateway)
          cloud.gateway_next = 502;
        storage->fail_record = loss == Loss::Ledger;
        auto r = put_step(*e, running());
        CHECK(r.state == State::Backoff && cloud.objects.size() == 1);
        CHECK(fs.sent_put.has_value() && e->status().done == 0);
        storage->fail_record = false;
        again();
        // Not one byte went out here, so the old PUT stays remembered.
        cloud.fail_next = TransportFailure{TransportError::Connect, false};
        r = put_step(*e, running(kHour));
        CHECK(r.state == State::Backoff && r.err == ErrClass::Connect);
        CHECK(fs.sent_put.has_value());
        again();
        if (moved) {
          // Another prefix whose store holds the name with other bytes.
          target.t.prefix = "other";
          ++target.gen;
          const std::string old = cloud.objects.begin()->first;
          cloud.objects[replace(old, "/air/", "/other/")] = "x";
        }
        r = put_step(*e, running(2 * kHour));
        CHECK(r.verdict == (moved ? Verdict::Taken : Verdict::Exists));
        CHECK(e->status().done == (moved ? 0 : 1));
        CHECK(e->status().taken == (moved ? 1 : 0));
        CHECK(fs.ledger_of(p1).find(moved ? " taken " : " exists ") !=
              std::string::npos);
        // Its line is in the ledger, or the target changed.
        CHECK(!fs.sent_put);
      }
    }
  }
  // Without NVS the copy in RAM still answers, and a restart loses it. That
  // gives a false `taken`, never a false `exists`.
  for (const bool restart : {false, true}) {
    MemFs fs;
    fs.card[p1] = std::string(100, 'a');
    RecordingCloud cloud;
    FakeTarget target = static_target(kAwsTarget);
    FakeStorage storage(fs);
    storage.fail_save = true;
    Engine e(kRootConfig, target, hash, cloud, storage);
    cloud.fail_next = TransportFailure{TransportError::Io, true};
    CHECK(put_step(e, running()).state == State::Backoff && !fs.sent_put);
    FakeStorage fresh(fs);
    Engine next(kRootConfig, target, hash, cloud, fresh);
    CHECK(put_step(restart ? next : e, running(kHour)).verdict ==
          (restart ? Verdict::Taken : Verdict::Exists));
  }
  // A target change clears it at the first step, so a change back does not
  // bring it back.
  {
    MemFs fs;
    fs.card[p1] = std::string(100, 'a');
    RecordingCloud cloud;
    FakeTarget target = static_target(kAwsTarget);
    FakeStorage storage(fs);
    Engine e(kRootConfig, target, hash, cloud, storage);
    cloud.fail_next = TransportFailure{TransportError::Io, true};
    CHECK(put_step(e, running()).state == State::Backoff && fs.sent_put);
    const auto prefix = target.t.prefix;
    target.t.prefix = "other";
    ++target.gen;
    cloud.fail_next = TransportFailure{TransportError::Dns, false};
    CHECK(put_step(e, running(2000)).err == ErrClass::Dns && !fs.sent_put);
    target.t.prefix = prefix;
    ++target.gen;
    CHECK(put_step(e, running(3000)).verdict == Verdict::Taken);
  }
  // NVS that cannot be read waits, it does not guess `taken`. A damaged entry
  // counts as none.
  {
    MemFs fs;
    fs.card[p1] = std::string(100, 'a');
    RecordingCloud cloud;
    FakeTarget target = static_target(kAwsTarget);
    FakeStorage storage(fs);
    storage.fail_load = true;
    Engine e(kRootConfig, target, hash, cloud, storage);
    CHECK(put_step(e, running()).err == ErrClass::Io && cloud.sent.empty());
    storage.fail_load = false;
    fs.sent_put = std::vector<std::uint8_t>(40, 7);
    CHECK(put_step(e, running(kHour)).verdict == Verdict::Created);
  }
  // A clean upload never writes NVS.
  {
    MemFs fs;
    fs.card[p1] = std::string(100, 'a');
    RecordingCloud cloud;
    FakeTarget target = static_target(kAwsTarget);
    FakeStorage storage(fs);
    Engine e(kRootConfig, target, hash, cloud, storage);
    CHECK(put_step(e, running()).verdict == Verdict::Created);
    CHECK(storage.saves == 0);
    // The same lost answer again and again writes it once.
    const std::string p2 = dated(27, 100);
    fs.card[p2] = std::string(90, 'b');
    storage.planner.changed(p2, 1);
    for (std::uint64_t i = 1; i < 5; ++i) {
      cloud.fail_next = TransportFailure{TransportError::Timeout, true};
      CHECK(put_step(e, running(i * kHour)).err == ErrClass::Timeout);
    }
    CHECK(storage.saves == 1);
  }
}

// The store cannot hold our bytes after any of these, so its 412 means other
// bytes. The file is never in `done`.
void test_engine_not_remembered() {
  RefSha256 hash;
  const std::string p1 = dated(26, 2300);
  const std::string where = "opensensor-test.s3.eu-central-1.amazonaws.com/air/"
                            "thing%3D8d5b4f8e-0f6b-4b3e-9c55-2b8d0e7c1a10/"
                            "year%3D2026/month%3D10/day%3D26/data_2300.parquet";
  using Fault = void (*)(RecordingCloud &);
  const Fault faults[] = {
      [](RecordingCloud &c) { c.fail_next = {TransportError::Dns, false}; },
      [](RecordingCloud &c) { c.fail_next = {TransportError::Connect, false}; },
      [](RecordingCloud &c) { c.fail_next = {TransportError::Tls, false}; },
      [](RecordingCloud &c) { c.fail_next = {TransportError::Busy, false}; },
      [](RecordingCloud &c) { c.fail_next = {TransportError::Timeout, false}; },
      [](RecordingCloud &c) { c.cut_next = 50; },
      [](RecordingCloud &c) { c.put_status = 403; },
      [](RecordingCloud &c) { c.put_status = 307; },
      [](RecordingCloud &c) { c.put_status = 408; },
      [](RecordingCloud &c) {
        c.put_status = 503;
        c.put_body = "<Error><Code>SlowDown</Code></Error>";
      },
  };
  for (const Fault fault : faults) {
    MemFs fs;
    fs.card[p1] = std::string(100, 'a');
    RecordingCloud cloud;
    FakeTarget target = static_target(kAwsTarget);
    FakeStorage storage(fs);
    Engine e(kRootConfig, target, hash, cloud, storage);
    fault(cloud);
    CHECK(put_step(e, running()).verdict == Verdict::Failed);
    CHECK(!fs.sent_put && cloud.objects.empty());
    cloud.put_status = 0;
    cloud.objects[where] = "other";
    e.request_retry();
    CHECK(put_step(e, running(kHour)).verdict == Verdict::Taken);
    CHECK(e.status().done == 0 && e.status().taken == 1);
    CHECK(cloud.objects[where] == "other");
  }
  // A 2xx for bytes other than the hashed ones, a file that changed between
  // the two reads.
  MemFs fs;
  fs.card[p1] = std::string(100, 'a');
  RecordingCloud cloud;
  cloud.skip_md5_check = true;
  FakeTarget target = static_target(kAwsTarget);
  ChangingStorage storage(fs);
  Engine e(kRootConfig, target, hash, cloud, storage);
  storage.change_from_read = 2;
  CHECK(put_step(e, running()).err == ErrClass::Io);
  CHECK(!fs.sent_put && storage.entries.empty());
  storage.change_from_read = 0;
  CHECK(put_step(e, running(kHour)).verdict == Verdict::Taken);
  // The same with the answer lost.
  fs.ledgers.clear();
  cloud.objects.clear();
  ChangingStorage lost(fs);
  Engine f(kRootConfig, target, hash, cloud, lost);
  lost.change_from_read = 2;
  cloud.fail_next = {TransportError::Timeout, true};
  CHECK(put_step(f, running()).err == ErrClass::Timeout && !fs.sent_put);
}

// One PUT is remembered. A newer one replaces it, and the object of the older
// one can then only be `taken`. Other bytes under the remembered name are
// `taken` too.
void test_engine_remembered_replaced() {
  RefSha256 hash;
  MemFs fs;
  const std::string p1 = dated(26, 2300);
  const std::string p0 = dated(26, 1000);
  fs.card[p1] = std::string(100, 'a');
  RecordingCloud cloud;
  FakeTarget target = static_target(kAwsTarget);
  FakeStorage storage(fs);
  Engine e(kRootConfig, target, hash, cloud, storage);
  cloud.fail_next = {TransportError::Timeout, true};
  CHECK(put_step(e, running()).state == State::Backoff);
  // An older file comes back to the card, but the first one has no answer yet,
  // so that one goes first.
  fs.card[p0] = std::string(50, 'z');
  storage.planner.changed(p0, 1);
  CHECK(put_step(e, running(kHour)).verdict == Verdict::Exists);
  CHECK(!fs.sent_put);
  cloud.fail_next = {TransportError::Timeout, true};
  CHECK(put_step(e, running(2 * kHour)).state == State::Backoff);
  CHECK(put_step(e, running(3 * kHour)).verdict == Verdict::Exists);
  CHECK(e.status().done == 2 && e.status().taken == 0 && !fs.sent_put);

  // The same name and size, one byte apart.
  MemFs other;
  other.card[p1] = std::string(100, 'a');
  RecordingCloud store;
  FakeStorage worker(other);
  Engine f(kRootConfig, target, hash, store, worker);
  store.fail_next = {TransportError::Timeout, true};
  CHECK(put_step(f, running()).state == State::Backoff);
  other.card[p1].back() = 'b';
  CHECK(put_step(f, running(kHour)).verdict == Verdict::Taken);
}

// A stored file whose answer was lost goes again before every older file, also
// after a restart and when those lose their answers too. So each Parquet and
// each Item is complete in the end and none is `taken`.
void test_engine_lost_answer_first() {
  RefSha256 hash;
  const std::string p1 = dated(26, 2300);
  const std::string s1 = sidecar_of(p1);
  const std::string same_day = dated(26, 1000);
  const std::string day_before = dated(25, 1000);
  const auto item = item_json("2026-10-26T23:00:00Z", "2026-10-26T23:14:50Z");
  enum class Loss { Answer, Ledger };
  const auto stored = [](const RecordingCloud &store, const std::string &name) {
    return std::ranges::any_of(store.objects, [&](const auto &object) {
      return object.first.ends_with(encoded(name));
    });
  };
  for (const Loss loss : {Loss::Answer, Loss::Ledger})
    for (const std::string &lost : {p1, s1})
      for (const std::string &older : {same_day, day_before})
        for (const bool restart : {false, true})
          for (const Source root : {Source::Card, Source::Flash}) {
            MemFs fs;
            auto &files = root == Source::Card ? fs.card : fs.flash;
            files[p1] = std::string(100, 'a');
            files[s1] = item;
            RecordingCloud cloud;
            FakeTarget target = static_target(kAwsTarget);
            std::optional<FakeStorage> storage(std::in_place, fs);
            std::optional<Engine> e(std::in_place, kRootConfig, target, hash,
                                    cloud, *storage);
            std::uint64_t at = kHour;
            if (lost == s1)
              CHECK(put_step(*e, running(at)).verdict == Verdict::Created);
            const auto lose = [&] {
              if (loss == Loss::Answer)
                cloud.fail_next =
                    TransportFailure{TransportError::Timeout, true};
              storage->fail_record = loss == Loss::Ledger;
              const auto r = put_step(*e, running(at += 2 * kHour));
              storage->fail_record = false;
              CHECK(r.state == State::Backoff && fs.sent_put);
              return r;
            };
            CHECK(lose().kind ==
                  (lost == p1 ? ObjectKind::Parquet : ObjectKind::Sidecar));
            fs.card[older] = std::string(50, 'z');
            fs.card[sidecar_of(older)] = item;
            storage->planner.changed(older, 2);
            if (restart) {
              e.reset();
              storage.emplace(fs);
              e.emplace(kRootConfig, target, hash, cloud, *storage);
            }
            auto r = put_step(*e, running(at += 2 * kHour));
            CHECK(r.verdict == Verdict::Exists &&
                  r.kind ==
                      (lost == p1 ? ObjectKind::Parquet : ObjectKind::Sidecar));
            // The files are counted before any of them goes.
            CHECK(!fs.sent_put && e->status().queued != kQueuedUnknown);
            // Then the older ones, each with a lost answer as well.
            for (const ObjectKind kind :
                 {ObjectKind::Parquet, ObjectKind::Sidecar}) {
              CHECK(lose().kind == kind);
              r = put_step(*e, running(at += 2 * kHour));
              CHECK(r.verdict == Verdict::Exists && r.kind == kind);
            }
            for (int i = 0; i < 20 && r.state != State::Idle; ++i)
              r = put_step(*e, running(at += 2 * kHour));
            CHECK(e->status().state == State::Idle && e->status().queued == 0 &&
                  e->status().taken == 0);
            for (const std::string &name : {p1, s1, older, sidecar_of(older)}) {
              CHECK(stored(cloud, name));
              CHECK(!fs.ledger_of(name).contains(" taken ") &&
                    !fs.ledger_of(name).contains(" unsent "));
            }
          }
  // The file left the card, so the older one goes. When it comes back it is
  // still the remembered one.
  MemFs fs;
  fs.card[p1] = std::string(100, 'a');
  fs.card[same_day] = std::string(50, 'z');
  RecordingCloud cloud;
  FakeTarget target = static_target(kAwsTarget);
  FakeStorage storage(fs);
  Engine e(kRootConfig, target, hash, cloud, storage);
  CHECK(put_step(e, running(kHour)).verdict == Verdict::Created);
  cloud.fail_next = TransportFailure{TransportError::Timeout, true};
  CHECK(put_step(e, running(2 * kHour)).state == State::Backoff);
  fs.card.erase(p1);
  fs.card[day_before] = std::string(50, 'y');
  storage.planner.changed(day_before, 1);
  CHECK(put_step(e, running(3 * kHour)).verdict == Verdict::Created);
  CHECK(stored(cloud, day_before) && fs.sent_put);
  fs.card[p1] = std::string(100, 'a');
  storage.planner.changed(p1, 1);
  CHECK(put_step(e, running(4 * kHour)).verdict == Verdict::Exists);
  CHECK(!fs.sent_put && e.status().taken == 0);
  // An entry that NVS could not erase names a file the ledger has. It does not
  // go again, and it holds nothing up.
  const std::string last = dated(27, 800);
  fs.card[last] = std::string(70, 'x');
  storage.planner.changed(last, 1);
  cloud.fail_next = TransportFailure{TransportError::Timeout, true};
  CHECK(put_step(e, running(5 * kHour)).state == State::Backoff);
  storage.fail_save = true;
  CHECK(put_step(e, running(6 * kHour)).verdict == Verdict::Exists);
  CHECK(fs.sent_put.has_value());
  const auto sent = cloud.objects.size();
  const std::string next = dated(27, 815);
  fs.card[next] = std::string(60, 'w');
  FakeStorage fresh(fs);
  fresh.render_error = RenderError::NoFile;
  Engine f(kRootConfig, target, hash, cloud, fresh);
  CHECK(put_step(f, running(7 * kHour)).verdict == Verdict::Created);
  CHECK(put_step(f, running(8 * kHour)).state == State::Idle);
  CHECK(cloud.objects.size() == sent + 1 && f.status().queued == 0);
}

// The Item goes after a Parquet that is sent or exists, never after a taken
// one. Then it is not queued, only its extent is recorded, and the upload ends.
void test_engine_taken_item() {
  RefSha256 hash;
  const std::string p1 = dated(26, 2300);
  const std::string s1 = sidecar_of(p1);
  const std::string p2 = dated(27, 845);
  const std::string s2 = sidecar_of(p2);
  const auto fill = [&](MemFs &fs) {
    fs.card[p1] = std::string(100, 'a');
    fs.card[s1] = item_json("2026-10-26T23:00:00Z", "2026-10-26T23:14:50Z");
    fs.card[p2] = std::string(100, 'b');
    fs.card[s2] = item_json("2026-10-27T08:45:00Z", "2026-10-27T08:59:50Z");
  };
  const auto finish = [](Engine &e, std::uint64_t from) {
    std::vector<StepResult> done;
    for (std::uint64_t i = 0; i < 60; ++i) {
      const auto r = e.step(running(from + i));
      if (r.attempted)
        done.push_back(r);
      if (r.state == State::Idle)
        break;
    }
    CHECK(e.status().state == State::Idle);
    return done;
  };
  const std::string root = "opensensor-test.s3.eu-central-1.amazonaws.com/air/";
  // The Parquet of another board is in the store.
  {
    MemFs fs;
    fill(fs);
    const auto card = fs.card;
    RecordingCloud cloud;
    cloud.objects[root + encoded(p1)] = "other";
    FakeTarget target = static_target(kAwsTarget);
    FakeStorage storage(fs);
    Engine e(kRootConfig, target, hash, cloud, storage);
    const auto steps = finish(e, 1000);
    CHECK(steps.size() == 4);
    CHECK(steps[0].verdict == Verdict::Taken);
    CHECK(steps[1].kind == ObjectKind::Parquet &&
          steps[2].kind == ObjectKind::Sidecar &&
          steps[3].kind == ObjectKind::Collection);
    CHECK(!cloud.objects.contains(root + encoded(s1)));
    CHECK(cloud.objects.contains(root + encoded(s2)));
    CHECK(cloud.objects[root + encoded(p1)] == "other");
    // Both Items have an extent in the ledger, and the first one never went.
    CHECK(storage.entries.size() == 4 && storage.entries[1].name == s1 &&
          storage.entries[1].unsent() && storage.entries[1].extent);
    CHECK(storage.entries[3].name == s2 && !storage.entries[3].unsent() &&
          storage.entries[3].extent);
    CHECK(e.status().queued == 0 && e.status().taken == 1 &&
          e.status().done == 5);
    CHECK(fs.card == card);
    // A restart counts the same, from the census on, and sends nothing.
    const auto sent = cloud.sent.size();
    FakeStorage fresh(fs);
    auto census = fresh.planner.plan(fs, kThingId, fs.ledger, kNow);
    while (census && census->queued == kQueuedUnknown) {
      CHECK(census->taken == kQueuedUnknown);
      census = fresh.planner.plan(fs, kThingId, fs.ledger, kNow);
    }
    CHECK(census && census->queued == 0 && census->taken == 1);
    fresh.render_error = RenderError::NoFile;
    Engine next(kRootConfig, target, hash, cloud, fresh);
    CHECK(finish(next, 1000).empty() && cloud.sent.size() == sent);
    CHECK(next.status().queued == 0 && next.status().taken == 1);
  }
  // `queued` drops both at once, and nothing else is pending.
  {
    MemFs fs;
    fill(fs);
    fs.card.erase(p2);
    fs.card.erase(s2);
    RecordingCloud cloud;
    cloud.objects[root + encoded(p1)] = "other";
    FakeTarget target = static_target(kAwsTarget);
    FakeStorage storage(fs);
    Engine e(kRootConfig, target, hash, cloud, storage);
    CHECK(put_step(e, running()).verdict == Verdict::Taken);
    CHECK(storage.planner.queued() == 0 && storage.planner.taken() == 1);
    CHECK(storage.entries.size() == 1);
  }
  // `exists` lets the Item go.
  {
    MemFs fs;
    fill(fs);
    RecordingCloud cloud;
    FakeTarget target = static_target(kAwsTarget);
    FakeStorage storage(fs);
    Engine e(kRootConfig, target, hash, cloud, storage);
    cloud.fail_next = {TransportError::Timeout, true};
    CHECK(put_step(e, running()).state == State::Backoff);
    const auto steps = finish(e, kHour);
    CHECK(steps[0].verdict == Verdict::Exists);
    CHECK(steps[1].kind == ObjectKind::Sidecar &&
          steps[1].verdict == Verdict::Created);
    CHECK(e.status().taken == 0 && e.status().done == 7);
  }
  // An Item name the store had before is taken as well. Its Parquet is ours, so
  // the line has the extent.
  {
    MemFs fs;
    fill(fs);
    RecordingCloud cloud;
    cloud.objects[root + encoded(s1)] = "other";
    FakeTarget target = static_target(kAwsTarget);
    FakeStorage storage(fs);
    Engine e(kRootConfig, target, hash, cloud, storage);
    CHECK(put_step(e, running()).verdict == Verdict::Created);
    CHECK(put_step(e, running()).verdict == Verdict::Taken);
    CHECK(storage.entries.back().extent && e.status().taken == 1);
    CHECK(cloud.objects[root + encoded(s1)] == "other");
  }
}

// ---- A taken file keeps its range in the summary --------------------------

// A Thing whose files are in the store already, sent under another address, so
// the ledger of this one starts empty. The store answers 412 to each of them.
struct Moved {
  static constexpr std::string_view kRoot =
      "opensensor-test.s3.eu-central-1.amazonaws.com/air/";
  static constexpr std::int64_t kStart =
      1793055600LL * 1000000; // day 26, 23:00
  static constexpr std::int64_t kEnd =
      1793091590LL * 1000000; // day 27, 08:59:50
  const std::string p1 = dated(26, 2300);
  const std::string p2 = dated(26, 2315);
  const std::string p3 = dated(27, 830);
  const std::string p4 = dated(27, 845);
  MemFs fs;
  RecordingCloud cloud;
  RefSha256 hash;
  FakeTarget target = static_target(kAwsTarget);
  std::uint64_t now_ms = 1000;

  Moved() {
    const auto file = [&](const std::string &name, char c,
                          std::string_view start, std::string_view end) {
      fs.card[name] = std::string(100, c);
      fs.card[sidecar_of(name)] = item_json(start, end);
    };
    file(p1, 'a', "2026-10-26T23:00:00Z", "2026-10-26T23:14:50Z");
    file(p2, 'b', "2026-10-26T23:15:00Z", "2026-10-26T23:29:50Z");
    file(p3, 'c', "2026-10-27T08:30:00Z", "2026-10-27T08:44:50Z");
    file(p4, 'd', "2026-10-27T08:45:00Z", "2026-10-27T08:59:50Z");
    fs.ledger = target_ledger(kAwsTarget);
    for (const auto &p : {p1, p2, p3})
      for (const auto &name : {p, sidecar_of(p)})
        cloud.objects[object(name)] = fs.card[name];
  }
  [[nodiscard]] static std::string object(const std::string &name) {
    return std::string(kRoot) + encoded(name);
  }
  // A ledger line as an image before this change wrote it.
  void old_line(const std::string &name, std::string_view etag) {
    std::array<char, 512> path{};
    const auto p = ledger_day_path(fs.ledger, name, path);
    std::array<char, kLedgerLineMax> line{};
    const auto n = format_ledger_line(
        {.name = name, .bytes = fs.card[name].size(), .etag = etag}, line);
    CHECK(p && n);
    fs.ledgers[std::string(path.data(), *p)].append(line.data(), *n);
  }
  // Steps until the engine is idle and gives what it sent.
  std::vector<StepResult> finish(Engine &e) {
    std::vector<StepResult> sent;
    for (int i = 0; i < 200; ++i) {
      const auto r = e.step(running(now_ms++));
      if (r.attempted)
        sent.push_back(r);
      if (r.state != State::Uploading)
        break;
    }
    CHECK(e.status().state == State::Idle);
    return sent;
  }
  [[nodiscard]] bool full() const {
    return fs.range == MemFs::Range{.ledger = fs.ledger,
                                    .start_us = kStart,
                                    .end_us = kEnd};
  }
  // Every document that went out had the whole range, never a shorter one.
  [[nodiscard]] bool published_full(const FakeStorage &s) const {
    return !s.published.empty() &&
           std::ranges::all_of(s.published, [&](const MemFs::Range &r) {
             return r.start_us == kStart && r.end_us == kEnd;
           });
  }
  [[nodiscard]] std::size_t puts_of(const std::string &name) const {
    return static_cast<std::size_t>(
        std::ranges::count_if(cloud.sent, [&](const auto &s) {
          return s.host + s.path == object(name);
        }));
  }
};

// The place changes and three of four files are there already. The first
// Collection for the new address covers all four.
void test_engine_taken_keeps_range() {
  Moved m;
  // The union of the old address, which is no union for this one.
  m.fs.range = {.ledger = m.fs.ledger ^ 1, .start_us = 1, .end_us = 2};
  const auto card = m.fs.card;
  const auto before = m.cloud.objects;
  FakeStorage storage(m.fs);
  storage.with_summary = true;
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  const auto steps = m.finish(e);
  // Three 412, then the new Parquet, its Item and the Collection files.
  CHECK(steps.size() == 6);
  for (std::size_t i = 0; i < 3; ++i)
    CHECK(steps[i].verdict == Verdict::Taken);
  CHECK(m.full() && m.published_full(storage));
  // The Item of a taken file is read and never sent.
  for (const auto &p : {m.p1, m.p2, m.p3})
    CHECK(m.puts_of(p) == 1 && m.puts_of(sidecar_of(p)) == 0);
  // Page 11. Three files, not their Items, and nothing of them in done.
  CHECK(e.status().taken == 3 && e.status().queued == 0 &&
        e.status().done == 5 && e.status().err == ErrClass::None);
  // Nothing that was there is written again, and the card stays as it is.
  for (const auto &[name, bytes] : before)
    CHECK(m.cloud.objects[name] == bytes);
  CHECK(m.fs.card == card);
  const std::string day = m.fs.ledger_of(m.p1);
  CHECK(day.find(m.p1 + " 100 ") != std::string::npos);
  CHECK(day.find(" unsent 1793055600000000 ") != std::string::npos);

  // A later file that is there already brings the documents again, and nothing
  // new went up.
  const std::string p5 = dated(27, 800);
  m.fs.card[p5] = std::string(100, 'e');
  m.fs.card[sidecar_of(p5)] =
      item_json("2026-10-27T08:00:00Z", "2026-10-27T08:14:50Z");
  m.cloud.objects[Moved::object(p5)] = "other bytes";
  storage.planner.changed(p5, 2);
  const auto more = m.finish(e);
  CHECK(more.size() == 2 && more[0].verdict == Verdict::Taken &&
        more[1].kind == ObjectKind::Collection);
  CHECK(m.cloud.objects[Moved::object(p5)] == "other bytes" &&
        m.puts_of(sidecar_of(p5)) == 0);
  CHECK(e.status().taken == 4 && e.status().queued == 0);

  // After a restart the ledger alone gives the range, also when NVS lost it. No
  // Item is read again, and nothing is recorded again.
  const auto ledgers = m.fs.ledgers;
  const auto sent = m.cloud.sent.size();
  m.fs.range.reset();
  FakeStorage fresh(m.fs);
  fresh.with_summary = true;
  Engine next(kRootConfig, m.target, m.hash, m.cloud, fresh);
  CHECK(m.finish(next).size() == 1 && m.cloud.sent.size() == sent + 3);
  CHECK(m.full() && m.published_full(fresh));
  CHECK(fresh.reads == 0 && m.fs.ledgers == ledgers);
  CHECK(next.status().taken == 4 && next.status().queued == 0);
}

// Every file is there already. The documents of the new address still go out,
// with the whole range.
void test_engine_all_taken() {
  Moved m;
  for (const auto &name : {m.p4, sidecar_of(m.p4)})
    m.cloud.objects[Moved::object(name)] = m.fs.card[name];
  FakeStorage storage(m.fs);
  storage.with_summary = true;
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  const auto steps = m.finish(e);
  CHECK(steps.size() == 5 && steps.back().kind == ObjectKind::Collection);
  CHECK(m.full() && m.published_full(storage));
  CHECK(e.status().taken == 4 && e.status().done == 3);
}

// A record of an image before this change. Its `taken` lines have no range and
// nothing beside them, and the summary may hold only the newest file. The first
// walk after the update reads the Items, with no hand on the card.
void test_engine_old_taken_record() {
  for (const bool short_range : {false, true}) {
    Moved m;
    m.old_line(m.p1, kEtagTaken);
    m.old_line(m.p2, kEtagTaken);
    if (short_range)
      m.fs.range = {.ledger = m.fs.ledger,
                    .start_us = Moved::kEnd - 1,
                    .end_us = Moved::kEnd};
    const auto old = m.fs.ledgers;
    FakeStorage storage(m.fs);
    storage.with_summary = true;
    Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
    // The count after the census. Two files wait, each with its Item, and the
    // Items that are only read are not among them.
    while (e.status().queued == kQueuedUnknown)
      CHECK(!e.step(running(m.now_ms++)).attempted);
    CHECK(e.status().queued == 4 && e.status().taken == 2);
    // Two Items are read before the first PUT, and they change neither count.
    CHECK(put_step(e, running(m.now_ms++)).verdict == Verdict::Taken);
    CHECK(storage.entries.size() == 3 && e.status().queued == 3 &&
          e.status().taken == 3);
    CHECK(m.finish(e).size() == 3);
    CHECK(m.full() && m.published_full(storage));
    CHECK(m.puts_of(m.p1) == 0 && m.puts_of(m.p2) == 0);
    CHECK(e.status().taken == 3 && e.status().queued == 0);
    // The old lines stay as they were, new ones follow.
    for (const auto &[path, text] : old)
      CHECK(m.fs.ledgers[path].starts_with(text) &&
            m.fs.ledgers[path].size() > text.size());
  }
}

// ---- The Collection names the mobility of its latest file ----------------

std::string item_of(std::string_view mobility, std::string_view start,
                    std::string_view end) {
  return replace(item_json(start, end), "\"datetime\":null",
                 "\"opensensor:mobility\":\"" + std::string(mobility) + "\"");
}

// One Thing whose owner changes it from fixed to moving and back.
void test_engine_collection_mobility() {
  constexpr auto kFixed = ItemMobility::Fixed;
  constexpr auto kMoving = ItemMobility::Moving;
  Moved m;
  m.cloud.objects.clear();
  const auto file = [&](const std::string &name, std::string_view mobility,
                        std::string_view start, std::string_view end) {
    m.fs.card[name] = std::string(100, 'x');
    m.fs.card[sidecar_of(name)] = item_of(mobility, start, end);
  };
  m.fs.card.clear();
  file(m.p1, "fixed", "2026-10-26T23:00:00Z", "2026-10-26T23:14:50Z");
  file(m.p2, "fixed", "2026-10-26T23:15:00Z", "2026-10-26T23:29:50Z");
  // Every document of one batch says the same.
  const auto all = [](const FakeStorage &s, ItemMobility want) {
    return !s.mobilities.empty() &&
           std::ranges::all_of(s.mobilities,
                               [&](const auto &x) { return x == want; });
  };
  FakeStorage storage(m.fs);
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  CHECK(storage.planner.latest_item().empty() &&
        !storage.planner.latest_mobility(m.fs));
  (void)m.finish(e);
  CHECK(storage.mobilities.size() == 3 && all(storage, kFixed));
  CHECK(storage.planner.latest_item() == sidecar_of(m.p2));

  // The first moving file. The Collection follows with it, not before.
  storage.mobilities.clear();
  file(m.p3, "moving", "2026-10-27T08:30:00Z", "2026-10-27T08:44:50Z");
  storage.planner.changed(m.p3, 2);
  (void)m.finish(e);
  CHECK(all(storage, kMoving));

  // A file of an earlier window goes up late. It is not the latest one.
  storage.mobilities.clear();
  const std::string late = dated(26, 2330);
  file(late, "fixed", "2026-10-26T23:30:00Z", "2026-10-26T23:44:50Z");
  storage.planner.changed(late, 2);
  (void)m.finish(e);
  CHECK(all(storage, kMoving) &&
        storage.planner.latest_item() == sidecar_of(m.p3));

  // A restart reads it from the ledger and the card, and back to fixed.
  const auto ledgers = m.fs.ledgers;
  FakeStorage fresh(m.fs);
  Engine next(kRootConfig, m.target, m.hash, m.cloud, fresh);
  CHECK(m.finish(next).size() == 1);
  CHECK(all(fresh, kMoving) && m.fs.ledgers == ledgers);
  fresh.mobilities.clear();
  file(m.p4, "fixed", "2026-10-27T08:45:00Z", "2026-10-27T08:59:50Z");
  fresh.planner.changed(m.p4, 2);
  (void)m.finish(next);
  CHECK(all(fresh, kFixed));

  // The latest Item is gone from the card, cannot be read, or is on flash.
  const std::string item = sidecar_of(m.p4);
  const std::string bytes = m.fs.card[item];
  m.fs.card.erase(item);
  CHECK(!fresh.planner.latest_mobility(m.fs));
  m.fs.flash[item] = bytes;
  CHECK(fresh.planner.latest_mobility(m.fs) == kFixed);
  m.fs.fail_read = true;
  CHECK(!fresh.planner.latest_mobility(m.fs));
  m.fs.fail_read = false;
  // Cut short, it is no Item, whatever its first bytes say.
  m.fs.flash[item] = bytes.substr(0, bytes.size() - 1);
  CHECK(!fresh.planner.latest_mobility(m.fs));
  // An Item longer than one read is read to its end.
  m.fs.flash[item] = replace(bytes, "\"links\":[]",
                             "\"links\":[" + std::string(9000, ' ') + "]");
  CHECK(fresh.planner.latest_mobility(m.fs) == kFixed);
  // Another destination has a latest file of its own, and none at first.
  fresh.planner.reset();
  CHECK(fresh.planner.latest_item().empty());
}

// Two files of one window, after a restart or a correction of the clock. The
// later end wins, then the greater name, in any order of the lines.
void test_latest_item_ties() {
  const auto one = sidecar_of(dated(26, 2300));
  const auto two = replace(one, "data_2300.", "data_2300_02.");
  const auto three = replace(one, "data_2300.", "data_2300_03.");
  const auto next_day = sidecar_of(dated(27, 0));
  struct Line {
    std::string name;
    std::int64_t end_us;
  };
  struct Case {
    std::vector<Line> lines;
    std::string want;
  };
  for (Case c : {Case{{{one, 9}, {two, 5}}, one},
                 Case{{{one, 5}, {two, 9}, {three, 7}}, two},
                 Case{{{one, 5}, {two, 5}, {three, 5}}, three},
                 // The window comes first, also when an older one ends later.
                 Case{{{one, 99}, {next_day, 5}}, next_day}}) {
    std::ranges::sort(c.lines, {}, &Line::name);
    do {
      MemFs fs;
      FakeStorage storage(fs);
      (void)storage.plan(kThingId, kLedger, kNow);
      for (const Line &l : c.lines)
        CHECK(storage.record({.name = l.name,
                              .bytes = 1,
                              .etag = "-",
                              .extent = ItemExtent{.end_us = l.end_us}},
                             kLedger));
      CHECK(storage.planner.latest_item() == c.want);
      // A Parquet, and an Item with no extent, change nothing.
      CHECK(storage.record({.name = dated(28, 100), .bytes = 1, .etag = "-"},
                           kLedger));
      CHECK(storage.record(
          {.name = sidecar_of(dated(28, 100)), .bytes = 1, .etag = "-"},
          kLedger));
      CHECK(storage.planner.latest_item() == c.want);
      // The same from the lines alone.
      fs.card[one] = "{}";
      fs.card[next_day] = "{}";
      FakeStorage fresh(fs);
      auto r = fresh.plan(kThingId, kLedger, kNow);
      while (r && r->more)
        r = fresh.plan(kThingId, kLedger, kNow);
      CHECK(r && fresh.planner.latest_item() == c.want);
    } while (std::ranges::next_permutation(c.lines, {}, &Line::name).found);
  }
}

// The Parquet went up and its Item met a 412. An image before this change left
// that line without a range too.
void test_engine_old_taken_item() {
  for (const bool readable : {true, false}) {
    Moved m;
    m.old_line(m.p1, "-");
    m.old_line(sidecar_of(m.p1), kEtagTaken);
    if (!readable)
      m.fs.card[sidecar_of(m.p1)] = "{\"type\":\"Feature\"}";
    FakeStorage storage(m.fs);
    storage.with_summary = true;
    Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
    // Three files wait, each with its Item. The one that is only read does not.
    while (e.status().queued == kQueuedUnknown)
      CHECK(!e.step(running(m.now_ms++)).attempted);
    CHECK(e.status().queued == 6 && e.status().taken == 1);
    (void)m.finish(e);
    CHECK(m.puts_of(sidecar_of(m.p1)) == 0);
    CHECK(m.full() == readable);
    CHECK(e.status().taken == 3 && e.status().queued == 0);
    // Settled, also for an Item without a readable range.
    const auto ledgers = m.fs.ledgers;
    FakeStorage fresh(m.fs);
    fresh.with_summary = true;
    Engine next(kRootConfig, m.target, m.hash, m.cloud, fresh);
    (void)m.finish(next);
    CHECK(fresh.reads == 0 && m.fs.ledgers == ledgers);
    CHECK(next.status().taken == 3 && m.full() == readable);
  }
}

// ---- A file the store never accepts (#340) --------------------------------

std::string error_body(std::string_view code) {
  return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<Error><Code>" +
         std::string(code) + "</Code><Message>ObjectNotAccepted</Message>" +
         "</Error>";
}

// The store refuses `name` for its content.
void refuse(Moved &m, const std::string &name) {
  m.cloud.answers[Moved::object(name)] = {400, error_body(kObjectNotAccepted)};
}

// Steps through the census, which sends nothing, until page 11 has a value.
void count_all(Engine &e, Moved &m, std::uint32_t Status::*field,
               std::uint32_t unlike) {
  for (int i = 0; i < 50 && e.status().*field == unlike; ++i)
    CHECK(!e.step(running(m.now_ms++)).attempted);
  CHECK(e.status().*field != unlike);
}

// Counts the lines of one name in the ledger of its day.
std::size_t lines_of(const MemFs &fs, const std::string &name) {
  const std::string day = fs.ledger_of(name);
  std::size_t lines = 0;
  for (auto at = day.find(name + " "); at != std::string::npos;
       at = day.find(name + " ", at + 1))
    ++lines;
  return lines;
}

// The oldest and the newest file are refused. The board steps over both, sends
// the two between them, and the documents cover only what is in the store.
void test_engine_refused_parquet() {
  Moved m;
  m.cloud.objects.clear();
  refuse(m, m.p1);
  refuse(m, m.p4);
  const auto card = m.fs.card;
  FakeStorage storage(m.fs);
  storage.with_summary = true;
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  const auto first = put_step(e, running(m.now_ms++));
  CHECK(first.verdict == Verdict::Refused && first.err == ErrClass::None &&
        first.state == State::Uploading && first.http == 400);
  // Not in `done`, no error and no wait. Its Item left `queued` with it.
  CHECK(e.status().refused == 1 && e.status().done == 0 &&
        e.status().taken == 0 && e.status().queued == 7 &&
        e.status().err == ErrClass::None && e.status().code.view().empty() &&
        e.status().last_err == kNow && e.status().last_ok == 0);
  CHECK(storage.planner.queued() == 6 && storage.planner.refused() == 1);
  CHECK(e.has_credentials() == false);
  const auto steps = m.finish(e);
  // Two pairs, the other refused file, then the three documents in one step.
  CHECK(steps.size() == 6 && steps[4].verdict == Verdict::Refused &&
        steps[5].kind == ObjectKind::Collection);
  CHECK(e.status().refused == 2 && e.status().queued == 0 &&
        e.status().done == 7 && e.status().taken == 0);
  for (const auto &p : {m.p1, m.p4}) {
    CHECK(m.puts_of(p) == 1 && m.puts_of(sidecar_of(p)) == 0);
    CHECK(m.fs.ledger_of(p).find(p + " 100 ") != std::string::npos);
    CHECK(lines_of(m.fs, p) == 1 && lines_of(m.fs, sidecar_of(p)) == 1);
  }
  // Only the two files that went up are in the range of the documents.
  const MemFs::Range sent{.ledger = m.fs.ledger,
                          .start_us = 1793056500LL * 1000000,
                          .end_us = 1793090690LL * 1000000};
  CHECK(m.fs.range == sent && storage.published.size() == 3);
  CHECK(std::ranges::all_of(storage.published,
                            [&](const auto &r) { return r == sent; }));
  CHECK(m.fs.card == card);
  // The Item of a refused file has a line of its own, without its range.
  for (const LedgerEntry &line : storage.entries)
    CHECK(line.refused() == (line.name == m.p1 || line.name == m.p4) &&
          line.unsent() == (line.name == sidecar_of(m.p1) ||
                            line.name == sidecar_of(m.p4)) &&
          line.extent.has_value() ==
              (line.name == sidecar_of(m.p2) || line.name == sidecar_of(m.p3)));

  // After a restart nothing is offered again, the count is still there, and the
  // ledger alone gives the same range.
  const auto ledgers = m.fs.ledgers;
  m.fs.range.reset();
  FakeStorage fresh(m.fs);
  fresh.with_summary = true;
  Engine next(kRootConfig, m.target, m.hash, m.cloud, fresh);
  CHECK(next.status().refused == kQueuedUnknown);
  const auto again = m.finish(next);
  CHECK(again.size() == 1 && again[0].kind == ObjectKind::Collection);
  CHECK(next.status().refused == 2 && next.status().queued == 0);
  CHECK(m.fs.range == sent && m.fs.ledgers == ledgers && fresh.reads == 0);
  CHECK(m.puts_of(m.p1) == 1 && m.puts_of(m.p4) == 1);
  // A new file that is refused changes nothing in the store, so the documents
  // do not go again.
  const std::string p5 = dated(27, 800);
  m.fs.card[p5] = std::string(100, 'e');
  m.fs.card[sidecar_of(p5)] =
      item_json("2026-10-27T08:00:00Z", "2026-10-27T08:14:50Z");
  refuse(m, p5);
  fresh.planner.changed(p5, 2);
  CHECK(m.finish(next).size() == 1 && lines_of(m.fs, sidecar_of(p5)) == 1);
  CHECK(next.status().refused == 3 && next.status().queued == 0);
  m.cloud.answers.erase(Moved::object(p5));

  // Another store has its own ledger, so it is offered everything.
  FakeTarget other = static_target(kAwsTarget);
  other.t.prefix = "elsewhere";
  other.gen = 2;
  FakeStorage moved(m.fs);
  Engine there(kRootConfig, other, m.hash, m.cloud, moved);
  CHECK(m.finish(there).size() == 11);
  CHECK(there.status().refused == 0 && there.status().done == 13 &&
        there.status().queued == 0);
}

// The rules of the store changed, so a person asks with up.retry to offer the
// refused files once more. The board never does it by itself.
void test_engine_offer_refused_again() {
  Moved m;
  m.cloud.objects.clear();
  for (const auto &p : {m.p1, m.p3, m.p4})
    refuse(m, p);
  refuse(m, sidecar_of(m.p2));
  const auto card = m.fs.card;
  FakeStorage storage(m.fs);
  storage.with_summary = true;
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  (void)m.finish(e);
  CHECK(e.status().refused == 4 && e.status().queued == 0);
  // PUTs of each Parquet and its Item, in order.
  using Counts = std::vector<std::size_t>;
  const auto puts = [&] {
    Counts n;
    for (const auto &p : {m.p1, m.p2, m.p3, m.p4})
      for (const auto &name : {p, sidecar_of(p)})
        n.push_back(m.puts_of(name));
    return n;
  };
  CHECK(puts() == Counts({1, 0, 1, 1, 1, 0, 1, 0}));

  // Nothing changed at the store. Each one is asked once and refused again, and
  // no line is added.
  const auto ledgers = m.fs.ledgers;
  e.request_retry();
  count_all(e, m, &Status::refused, 4);
  CHECK(e.status().refused == 0 && e.status().queued == 4);
  for (std::uint32_t n = 1; n <= 4; ++n) {
    CHECK(put_step(e, running(m.now_ms++)).verdict == Verdict::Refused);
    CHECK(storage.planner.refused() == n && storage.planner.queued() == 4 - n);
  }
  CHECK(m.finish(e).empty());
  CHECK(puts() == Counts({2, 0, 1, 2, 2, 0, 2, 0}));
  CHECK(e.status().refused == 4 && e.status().queued == 0 &&
        e.status().err == ErrClass::None && m.fs.ledgers == ledgers);
  // It ends there.
  storage.planner.changed(m.p1, 0);
  CHECK(m.finish(e).empty());

  // Now the store takes the second and the third file. A lost connection in
  // the middle does not end the offer.
  m.cloud.answers.erase(Moved::object(sidecar_of(m.p2)));
  m.cloud.answers.erase(Moved::object(m.p3));
  e.request_retry();
  CHECK(put_step(e, running(m.now_ms++)).verdict == Verdict::Refused);
  m.cloud.fail_next = {TransportError::Connect, false};
  CHECK(put_step(e, running(m.now_ms++)).state == State::Backoff);
  m.now_ms += kHour;
  (void)m.finish(e);
  CHECK(e.status().refused == 2 && e.status().queued == 0);
  CHECK(puts() == Counts({3, 0, 1, 3, 3, 1, 3, 0}));
  CHECK(m.cloud.objects.contains(Moved::object(sidecar_of(m.p2))) &&
        m.cloud.objects.contains(Moved::object(sidecar_of(m.p3))));
  const MemFs::Range sent{.ledger = m.fs.ledger,
                          .start_us = 1793056500LL * 1000000,
                          .end_us = 1793090690LL * 1000000};
  CHECK(m.fs.range == sent && storage.published.back() == sent);
  CHECK(m.fs.card == card);

  // The new lines win over the old ones after a restart, and nothing goes.
  const auto after = m.fs.ledgers;
  m.fs.range.reset();
  FakeStorage fresh(m.fs);
  fresh.with_summary = true;
  Engine next(kRootConfig, m.target, m.hash, m.cloud, fresh);
  CHECK(m.finish(next).size() == 1 && next.status().refused == 2 &&
        next.status().queued == 0 && m.fs.range == sent &&
        m.fs.ledgers == after);
  CHECK(puts() == Counts({3, 0, 1, 3, 3, 1, 3, 0}));

  // The others too, with the retry as the first thing after a restart. The
  // store had one of them meanwhile, whose Item is then only read.
  m.cloud.answers.clear();
  m.cloud.objects[Moved::object(m.p4)] = "other";
  FakeStorage last(m.fs);
  last.with_summary = true;
  Engine third(kRootConfig, m.target, m.hash, m.cloud, last);
  third.request_retry();
  (void)m.finish(third);
  CHECK(third.status().refused == 0 && third.status().taken == 1 &&
        third.status().queued == 0 && m.full());
  CHECK(puts() == Counts({4, 1, 1, 3, 3, 1, 4, 0}));
  FakeStorage end(m.fs);
  Engine fourth(kRootConfig, m.target, m.hash, m.cloud, end);
  CHECK(m.finish(fourth).size() == 1 && fourth.status().refused == 0 &&
        fourth.status().taken == 1 && puts()[0] == 4);

  // A reset between a Parquet that went up after all and its Item.
  Moved cut;
  cut.cloud.objects.clear();
  refuse(cut, cut.p1);
  {
    FakeStorage s(cut.fs);
    Engine x(kRootConfig, cut.target, cut.hash, cut.cloud, s);
    (void)cut.finish(x);
    cut.cloud.answers.clear();
    x.request_retry();
    CHECK(put_step(x, running(cut.now_ms++)).verdict == Verdict::Created);
    // Its Item waits now and is in the count.
    CHECK(s.planner.queued() == 1);
  }
  FakeStorage s(cut.fs);
  s.with_summary = true;
  Engine x(kRootConfig, cut.target, cut.hash, cut.cloud, s);
  (void)cut.finish(x);
  CHECK(cut.puts_of(cut.p1) == 2 && cut.puts_of(sidecar_of(cut.p1)) == 1 &&
        cut.full());
}

// The Parquet is refused, then taken after up.retry, and now the store does not
// take its Item. The Item has its turn once, and newer files are not held up.
void test_engine_offered_item_refused() {
  for (const bool there : {false, true}) {
    Moved m;
    m.cloud.objects.clear();
    refuse(m, m.p1);
    const std::string item = sidecar_of(m.p1);
    if (there) // The Item has no range that can be read.
      m.fs.card[item] = "{}";
    FakeStorage storage(m.fs);
    Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
    (void)m.finish(e);
    CHECK(m.puts_of(item) == 0 && lines_of(m.fs, item) == 1);

    m.cloud.answers.clear();
    // Refused as well, or the store has one that this board did not send.
    if (there)
      m.cloud.objects[Moved::object(item)] = "other";
    else
      refuse(m, item);
    const std::string p5 = dated(27, 800);
    m.fs.card[p5] = std::string(100, 'e');
    storage.planner.changed(p5, 1);
    e.request_retry();
    (void)m.finish(e);
    CHECK(m.puts_of(m.p1) == 2 && m.puts_of(item) == 1 && m.puts_of(p5) == 1);
    CHECK(e.status().queued == 0 && e.status().refused == (there ? 0 : 1));

    // Nothing more after a restart.
    const auto ledgers = m.fs.ledgers;
    FakeStorage fresh(m.fs);
    Engine next(kRootConfig, m.target, m.hash, m.cloud, fresh);
    (void)m.finish(next);
    CHECK(m.puts_of(item) == 1 && m.fs.ledgers == ledgers);
    CHECK(next.status().queued == 0 &&
          next.status().refused == (there ? 0 : 1));
    if (there)
      continue;
    // A second offer, refused with no new line, and a third one that goes up.
    next.request_retry();
    (void)m.finish(next);
    CHECK(m.puts_of(item) == 2 && m.fs.ledgers == ledgers);
    m.cloud.answers.clear();
    next.request_retry();
    (void)m.finish(next);
    CHECK(m.puts_of(item) == 3 && m.puts_of(m.p1) == 2);
    CHECK(m.cloud.objects.contains(Moved::object(item)));
    CHECK(next.status().queued == 0 && next.status().refused == 0);
  }
}

// up.retry between the line of a refused Parquet and that of its Item. The Item
// has no line, so the new count has it, and it leaves with its Parquet.
void test_engine_retry_before_item_line() {
  for (const bool taken : {false, true}) {
    Moved m;
    m.cloud.objects.clear();
    refuse(m, m.p1);
    FakeStorage storage(m.fs);
    Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
    CHECK(put_step(e, running(m.now_ms++)).verdict == Verdict::Refused);
    CHECK(lines_of(m.fs, sidecar_of(m.p1)) == 0);
    if (taken)
      m.cloud.answers.clear();
    e.request_retry();
    CHECK(put_step(e, running(m.now_ms++)).verdict ==
          (taken ? Verdict::Created : Verdict::Refused));
    CHECK(storage.planner.queued() == (taken ? 7 : 6));
    (void)m.finish(e);
    CHECK(e.status().queued == 0 && e.status().refused == (taken ? 0 : 1));
  }
  // The line of a Parquet is lost, that of its Item is not. Only one waits.
  {
    Moved m;
    m.cloud.objects.clear();
    FakeStorage storage(m.fs);
    Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
    (void)m.finish(e);
    const std::string line = m.p1 + " ";
    for (auto &[path, day] : m.fs.ledgers)
      if (const auto at = day.find(line); at != std::string::npos)
        day.erase(at, day.find('\n', at) + 1 - at);
    CHECK(lines_of(m.fs, m.p1) == 0 && lines_of(m.fs, sidecar_of(m.p1)) == 1);
    FakeStorage fresh(m.fs);
    Engine next(kRootConfig, m.target, m.hash, m.cloud, fresh);
    m.cloud.objects.clear();
    CHECK(put_step(next, running(m.now_ms++)).verdict == Verdict::Created);
    CHECK(fresh.planner.queued() == 0);
  }
  // Another card may have other lines, so a reset forgets those of this one.
  Moved m;
  refuse(m, m.p1);
  m.cloud.objects.clear();
  FakeStorage storage(m.fs);
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  CHECK(put_step(e, running(m.now_ms++)).verdict == Verdict::Refused);
  CHECK(storage.plan(kThingId, m.fs.ledger, kNow).has_value());
  CHECK(storage.planner.has_refused_line(m.p1));
  storage.planner.reset();
  CHECK(!storage.planner.has_refused_line(m.p1));
}

// Without a refused file a retry walks and sends nothing more than before.
void test_engine_retry_without_refused() {
  Moved m;
  m.cloud.objects.clear();
  FakeStorage storage(m.fs);
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  (void)m.finish(e);
  const auto sent = m.cloud.sent.size();
  const auto plans = storage.plans_for.size();
  e.request_retry();
  CHECK(e.step(running(m.now_ms++)).state == State::Idle);
  CHECK(m.cloud.sent.size() == sent && storage.plans_for.size() == plans + 1);
  CHECK(e.status().queued == 0 && e.status().refused == 0);
}

// The store takes the Parquet and refuses its Item. The Parquet stays there
// like a file with no Item, and the documents go out without it.
void test_engine_refused_item() {
  Moved m;
  m.cloud.objects.clear();
  refuse(m, sidecar_of(m.p1));
  FakeStorage storage(m.fs);
  storage.with_summary = true;
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  CHECK(put_step(e, running(m.now_ms++)).verdict == Verdict::Created);
  CHECK(put_step(e, running(m.now_ms++)).verdict == Verdict::Refused);
  CHECK(storage.entries.size() == 2 && storage.entries[1].refused() &&
        !storage.entries[1].extent && storage.planner.queued() == 6);
  (void)m.finish(e);
  CHECK(e.status().refused == 1 && e.status().queued == 0 &&
        e.status().done == 10);
  CHECK(m.fs.range && m.fs.range->start_us == 1793056500LL * 1000000 &&
        m.fs.range->end_us == Moved::kEnd);
  FakeStorage fresh(m.fs);
  fresh.with_summary = true;
  Engine next(kRootConfig, m.target, m.hash, m.cloud, fresh);
  CHECK(m.finish(next).size() == 1 && next.status().refused == 1);
  CHECK(m.puts_of(sidecar_of(m.p1)) == 1 && m.puts_of(m.p1) == 1);
}

// Every file is refused. Nothing is in the store, so no document goes out.
void test_engine_all_refused() {
  Moved m;
  m.cloud.objects.clear();
  for (const auto &p : {m.p1, m.p2, m.p3, m.p4})
    refuse(m, p);
  FakeStorage storage(m.fs);
  storage.with_summary = true;
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  CHECK(m.finish(e).size() == 4);
  CHECK(e.status().refused == 4 && e.status().done == 0 && !m.fs.range &&
        m.cloud.objects.empty() && storage.rendered.empty());
}

// Status and code decide, both exactly, and only for the two file kinds. Every
// other answer does what it did before.
void test_engine_refused_exactly() {
  using enum ObjectKind;
  CHECK(kObjectNotAccepted == "ObjectNotAccepted");
  for (const ObjectKind kind : {Parquet, Sidecar, Collection, Readme, Agents,
                                CreateProbe, OverwriteProbe})
    CHECK(file_refused(kind, 400, "ObjectNotAccepted") ==
          (kind == Parquet || kind == Sidecar));
  struct Case {
    int status;
    std::string_view code;
    State state;
    ErrClass err;
  };
  for (const Case c : {
           Case{401, "ObjectNotAccepted", State::Stopped, ErrClass::Auth},
           Case{403, "ObjectNotAccepted", State::Stopped, ErrClass::Auth},
           Case{404, "ObjectNotAccepted", State::Stopped, ErrClass::NotFound},
           Case{409, "ObjectNotAccepted", State::Stopped, ErrClass::Rejected},
           Case{422, "ObjectNotAccepted", State::Stopped, ErrClass::Rejected},
           Case{500, "ObjectNotAccepted", State::Backoff, ErrClass::Server},
           Case{400, "objectnotaccepted", State::Stopped, ErrClass::Rejected},
           Case{400, "ObjectNotAccepted2", State::Stopped, ErrClass::Rejected},
           Case{400, "ObjectNotAccepte", State::Stopped, ErrClass::Rejected},
           // The message of error_body() has the word, and it counts for
           // nothing.
           Case{400, "MovingThing", State::Stopped, ErrClass::Rejected},
           Case{400, "DateInFuture", State::Stopped, ErrClass::Rejected},
           Case{400, "", State::Stopped, ErrClass::Rejected},
           Case{400, "InvalidRequest", State::Stopped, ErrClass::Rejected},
           Case{400, "SlowDown", State::Backoff, ErrClass::Throttled},
           Case{400, "XAmzContentSHA256Mismatch", State::Backoff, ErrClass::Io},
           Case{403, "RequestTimeTooSkewed", State::Backoff, ErrClass::Skew},
           Case{403, "SignatureDoesNotMatch", State::Stopped, ErrClass::Auth},
       }) {
    for (const bool item : {false, true}) {
      Moved m;
      m.cloud.objects.clear();
      const std::string name = item ? sidecar_of(m.p1) : m.p1;
      m.cloud.answers[Moved::object(name)] = {c.status, error_body(c.code)};
      FakeStorage storage(m.fs);
      Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
      if (item)
        CHECK(put_step(e, running(m.now_ms++)).verdict == Verdict::Created);
      const auto r = put_step(e, running(m.now_ms++));
      CHECK(r.verdict == Verdict::Failed && r.state == c.state &&
            r.err == c.err);
      CHECK(e.status().refused == 0 && lines_of(m.fs, name) == 0);
    }
  }
  {
    // A damaged answer, with the word as a code in the message before the real
    // one.
    Moved m;
    m.cloud.objects.clear();
    m.cloud.answers[Moved::object(m.p1)] = {
        400, "<Error><Message><Code>ObjectNotAccepted</Code></Message>"
             "<Code>InvalidRequest</Code></Error>"};
    FakeStorage storage(m.fs);
    Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
    CHECK(put_step(e, running(m.now_ms++)).state == State::Stopped);
    CHECK(e.status().refused == 0 && lines_of(m.fs, m.p1) == 0);
  }
  // The documents and the probes. An answer that is right for a file stops the
  // upload and fails the test, as it did.
  for (const std::string_view file :
       {"README.md", "AGENTS.md", "collection.json"}) {
    Moved m;
    m.cloud.objects.clear();
    refuse(m, "thing=" + std::string(kThingId) + "/" + std::string(file));
    FakeStorage storage(m.fs);
    Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
    StepResult r;
    do
      r = put_step(e, running(m.now_ms++));
    while (r.kind == ObjectKind::Parquet || r.kind == ObjectKind::Sidecar);
    CHECK(r.state == State::Stopped && r.err == ErrClass::Rejected &&
          r.verdict == Verdict::Failed);
    CHECK(e.status().code.view() == "ObjectNotAccepted" &&
          e.status().refused == 0);
  }
  {
    Moved m;
    m.cloud.put_status = 400;
    m.cloud.put_body = error_body(kObjectNotAccepted);
    FakeStorage storage(m.fs);
    Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
    CHECK(e.request_test());
    CHECK(e.step(running()).tested);
    CHECK(e.status().test.result == TestResult::Failed &&
          e.status().test.err == ErrClass::Rejected &&
          e.status().test.code.view() == "ObjectNotAccepted");
  }
}

// What can go wrong between the answer and its ledger line.
void test_engine_refused_faults() {
  {
    // The line cannot be written. The file is offered again and refused again.
    Moved m;
    m.cloud.objects.clear();
    refuse(m, m.p1);
    FakeStorage storage(m.fs);
    storage.fail_record = true;
    Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
    const auto r = put_step(e, running(m.now_ms++));
    CHECK(r.state == State::Backoff && r.err == ErrClass::Io);
    CHECK(e.status().refused == 0 && lines_of(m.fs, m.p1) == 0 &&
          !m.fs.sent_put);
    storage.fail_record = false;
    m.now_ms = kHour;
    CHECK(put_step(e, running(m.now_ms++)).verdict == Verdict::Refused);
    CHECK(m.puts_of(m.p1) == 2 && e.status().refused == 1);
  }
  {
    // Other bytes went out than the board hashed, so the refusal says nothing
    // about the file.
    Moved m;
    m.cloud.objects.clear();
    m.cloud.skip_md5_check = true;
    refuse(m, m.p1);
    ChangingStorage storage(m.fs);
    storage.change_from_read = 2;
    Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
    const auto r = put_step(e, running(m.now_ms++));
    CHECK(r.state == State::Backoff && r.err == ErrClass::Io);
    CHECK(lines_of(m.fs, m.p1) == 0 && e.status().refused == 0);
  }
  {
    // The card cannot read the Item of a refused Parquet. It is not needed, so
    // it holds nothing up.
    Moved m;
    m.cloud.objects.clear();
    refuse(m, m.p1);
    FakeStorage storage(m.fs);
    Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
    CHECK(put_step(e, running(m.now_ms++)).verdict == Verdict::Refused);
    storage.fail_read = true;
    const auto r = e.step(running(m.now_ms++));
    CHECK(r.state == State::Uploading && r.err == ErrClass::None);
    CHECK(lines_of(m.fs, sidecar_of(m.p1)) == 1);
    storage.fail_read = false;
    CHECK(put_step(e, running(m.now_ms++)).verdict == Verdict::Created);
    CHECK(m.puts_of(m.p2) == 1 && m.puts_of(sidecar_of(m.p1)) == 0);
  }
  {
    // A reset after the line of the Parquet and before that of its Item.
    Moved m;
    m.cloud.objects.clear();
    refuse(m, m.p1);
    {
      FakeStorage storage(m.fs);
      Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
      CHECK(put_step(e, running(m.now_ms++)).verdict == Verdict::Refused);
      CHECK(lines_of(m.fs, sidecar_of(m.p1)) == 0);
    }
    FakeStorage fresh(m.fs);
    Engine next(kRootConfig, m.target, m.hash, m.cloud, fresh);
    count_all(next, m, &Status::queued, kQueuedUnknown);
    CHECK(next.status().queued == 6 && next.status().refused == 1);
    (void)m.finish(next);
    CHECK(m.puts_of(sidecar_of(m.p1)) == 0 && m.puts_of(m.p1) == 1 &&
          lines_of(m.fs, sidecar_of(m.p1)) == 1);
    CHECK(next.status().refused == 1 && next.status().queued == 0);
  }
  {
    // A lost answer first, then the refusal. The remembered PUT goes, or a
    // later 412 of that name would read as our own.
    Moved m;
    m.cloud.objects.clear();
    m.cloud.stores = false;
    m.cloud.fail_next = {TransportError::Timeout, true};
    FakeStorage storage(m.fs);
    Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
    CHECK(put_step(e, running(m.now_ms++)).state == State::Backoff);
    CHECK(m.fs.sent_put.has_value());
    refuse(m, m.p1);
    m.now_ms = kHour;
    CHECK(put_step(e, running(m.now_ms++)).verdict == Verdict::Refused);
    CHECK(!m.fs.sent_put);
  }
}

// A new target counts anew. Until its first walk page 11 has no old number.
void test_engine_refused_new_target() {
  Moved m;
  m.cloud.objects.clear();
  refuse(m, m.p1);
  FakeStorage storage(m.fs);
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  (void)m.finish(e);
  CHECK(e.status().refused == 1);
  m.target.t.prefix = "elsewhere";
  ++m.target.gen;
  (void)e.step(running(m.now_ms++));
  CHECK(e.status().refused == kQueuedUnknown);
  count_all(e, m, &Status::refused, kQueuedUnknown);
  CHECK(e.status().refused == 0);
}

// The owner set moving, and the store does not take moving files. The
// Collection stays fixed with the files that are there. After its rules changed
// and a person asked again, it follows the moving files.
void test_engine_refused_mobility() {
  constexpr auto kFixed = ItemMobility::Fixed;
  constexpr auto kMoving = ItemMobility::Moving;
  Moved m;
  m.cloud.objects.clear();
  m.fs.card.clear();
  const auto file = [&](const std::string &name, std::string_view mobility,
                        std::string_view start, std::string_view end) {
    m.fs.card[name] = std::string(100, 'x');
    m.fs.card[sidecar_of(name)] = item_of(mobility, start, end);
  };
  file(m.p1, "fixed", "2026-10-26T23:00:00Z", "2026-10-26T23:14:50Z");
  file(m.p2, "fixed", "2026-10-26T23:15:00Z", "2026-10-26T23:29:50Z");
  file(m.p3, "moving", "2026-10-27T08:30:00Z", "2026-10-27T08:44:50Z");
  file(m.p4, "moving", "2026-10-27T08:45:00Z", "2026-10-27T08:59:50Z");
  refuse(m, m.p3);
  refuse(m, m.p4);
  const auto all = [](const FakeStorage &s, ItemMobility want) {
    return !s.mobilities.empty() &&
           std::ranges::all_of(s.mobilities,
                               [&](const auto &x) { return x == want; });
  };
  FakeStorage storage(m.fs);
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  (void)m.finish(e);
  CHECK(e.status().refused == 2 && all(storage, kFixed));
  CHECK(storage.planner.latest_item() == sidecar_of(m.p2));
  // Also after a restart.
  FakeStorage fresh(m.fs);
  Engine next(kRootConfig, m.target, m.hash, m.cloud, fresh);
  (void)m.finish(next);
  CHECK(next.status().refused == 2 && all(fresh, kFixed));
  // Refused once more, nothing moves.
  fresh.mobilities.clear();
  next.request_retry();
  count_all(next, m, &Status::refused, 2);
  (void)m.finish(next);
  CHECK(next.status().refused == 2 &&
        fresh.planner.latest_item() == sidecar_of(m.p2));
  // Now the store takes them.
  m.cloud.answers.clear();
  fresh.mobilities.clear();
  next.request_retry();
  count_all(next, m, &Status::refused, 2);
  (void)m.finish(next);
  CHECK(next.status().refused == 0 && next.status().queued == 0);
  CHECK(all(fresh, kMoving) && fresh.planner.latest_item() == sidecar_of(m.p4));
  FakeStorage last(m.fs);
  Engine again(kRootConfig, m.target, m.hash, m.cloud, last);
  (void)m.finish(again);
  CHECK(all(last, kMoving));
}

// v0.1.0 has no word for a refused file. It takes `refused` for the etag of an
// uploaded one, so it sends neither the file nor its Item, and nothing else is
// different for it. tools/test_upload.cpp of v0.1.0 has no such line, so the
// rule it relies on stands here.
void test_refused_line_in_v0_1_0() {
  Moved m;
  m.cloud.objects.clear();
  refuse(m, m.p1);
  refuse(m, sidecar_of(m.p2));
  FakeStorage storage(m.fs);
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  (void)m.finish(e);
  std::vector<Candidate> files;
  FakeLedger ledger;
  for (const auto &[path, text] : m.fs.ledgers)
    ledger.text += text;
  for (const auto &[name, bytes] : m.fs.card) {
    files.push_back({.name = name, .bytes = bytes.size()});
    // One line each, with an etag v0.1.0 takes, [0-9A-Za-z-] to 64 bytes.
    CHECK(lines_of(m.fs, name) == 1);
    CHECK(sanitize_etag(ledger.etag_of(name)) == ledger.etag_of(name) &&
          !ledger.etag_of(name).empty());
  }
  struct Old final : LedgerView {
    const FakeLedger &now;
    explicit Old(const FakeLedger &l) : now(l) {}
    bool contains(std::string_view n) const override { return now.contains(n); }
    bool taken(std::string_view n) const override { return now.taken(n); }
    bool refused(std::string_view) const override { return false; }
  };
  const PlanInputs in{.own_thing = kThingId, .utc_s = kNow};
  CHECK(!plan_next(Old(ledger), files, in) && !plan_next(ledger, files, in));
}

// ---- A store that takes files only later ----------------------------------

constexpr std::string_view kDayAfter = "2026-10-29T00:00:00Z";
constexpr std::int64_t kDayAfterS = 1793232000;
constexpr std::uint64_t kDayAfterMs =
    static_cast<std::uint64_t>(kDayAfterS - kNow) * 1000;

// The answer of the gateway, byte for byte.
std::string early_body(std::string_view not_before) {
  return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
         "<Error><Code>ObjectTooEarly</Code><NotBefore>" +
         std::string(not_before) +
         "</NotBefore><Message>This file may come later</Message></Error>";
}

const std::string kOwnCollection =
    "thing=" + std::string(kThingId) + "/collection.json";
const std::string kOwnReadme = "thing=" + std::string(kThingId) + "/README.md";

// The store takes `name`, and the Item of a Parquet, only from `not_before` on.
void too_early(Moved &m, const std::string &name,
               std::string_view not_before = kDayAfter) {
  m.cloud.answers[Moved::object(name)] = {429, early_body(not_before)};
  if (name.ends_with(".parquet"))
    m.cloud.answers[Moved::object(sidecar_of(name))] = {429,
                                                        early_body(not_before)};
}

// Steps until the engine is idle, at one monotonic time and UTC.
std::size_t settle(Engine &e, const Environment &env) {
  std::size_t sent = 0;
  for (int i = 0; i < 300; ++i) {
    const auto r = e.step(env);
    sent += r.attempted ? 1 : 0;
    if (r.state != State::Uploading)
      break;
  }
  CHECK(e.status().state == State::Idle);
  return sent;
}

std::string page_of(const Engine &e) {
  std::array<char, kStatusJsonMax> out{};
  const auto n = format_status_json(e.status(), out);
  CHECK(n.has_value());
  return {out.data(), n ? *n : 0};
}

// The files of one day come too early. Those of the day before still go, the
// Collection follows them, and nothing of it is an error.
void test_engine_early_files() {
  Moved m;
  m.cloud.objects.clear();
  too_early(m, m.p3);
  too_early(m, m.p4);
  const auto card = m.fs.card;
  FakeStorage storage(m.fs);
  storage.with_summary = true;
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  const auto steps = m.finish(e);
  CHECK(steps.size() == 6);
  for (std::size_t i = 0; i < 4; ++i)
    CHECK(steps[i].verdict == Verdict::Created);
  CHECK(steps[4].verdict == Verdict::Early && steps[4].err == ErrClass::None &&
        steps[4].state == State::Uploading && steps[4].http == 429 &&
        steps[4].wait_s == kDayAfterMs / 1000);
  CHECK(steps[5].kind == ObjectKind::Collection &&
        steps[5].verdict == Verdict::Created);
  // One request for the whole day, and none for its later files or an Item.
  CHECK(m.puts_of(m.p3) == 1 && m.puts_of(sidecar_of(m.p3)) == 0 &&
        m.puts_of(m.p4) == 0 && m.puts_of(sidecar_of(m.p4)) == 0);
  CHECK(e.status().queued == 4 && e.status().done == 7 &&
        e.status().refused == 0 && e.status().taken == 0);
  CHECK(e.status().err == ErrClass::None && e.status().code.view().empty() &&
        e.status().last_err == 0 && e.status().last_ok == kNow);
  CHECK(e.status().wait_until == kDayAfterS);
  CHECK(page_of(e).contains("\"state\":\"idle\",\"collection\":\"ok\","
                            "\"err\":null,\"code\":\"\",\"http\":200,"
                            "\"retry_s\":null,\"queued\":4,"
                            "\"wait_until\":1793232000,"));
  // Nothing is written down, on the card or in NVS.
  CHECK(m.fs.card == card && !m.fs.sent_put);
  CHECK(lines_of(m.fs, m.p3) == 0 && lines_of(m.fs, m.p4) == 0);

  // While it waits it opens no folder and sends nothing.
  const int lists = m.fs.lists;
  for (int i = 0; i < 20; ++i)
    CHECK(m.finish(e).empty());
  CHECK(m.fs.lists == lists && e.status().queued == 4);

  // A file of the day before goes, and the Collection after it.
  const std::string p0 = dated(26, 2200);
  m.fs.card[p0] = std::string(90, 'z');
  m.fs.card[sidecar_of(p0)] =
      item_json("2026-10-26T22:00:00Z", "2026-10-26T22:14:50Z");
  storage.planner.changed(p0, 2);
  CHECK(m.finish(e).size() == 3 && m.puts_of(p0) == 1 &&
        m.puts_of(sidecar_of(p0)) == 1 && m.puts_of(kOwnCollection) == 2);
  CHECK(e.status().queued == 4 && e.status().wait_until == kDayAfterS);

  // A second file of the same 15 minutes and a later one wait too.
  for (const std::string &name : {dated(27, 830, 2), dated(27, 915)}) {
    m.fs.card[name] = std::string(80, 'n');
    storage.planner.changed(name, 1);
    CHECK(m.finish(e).empty() && m.puts_of(name) == 0);
  }
  CHECK(e.status().queued == 6);

  // The clock can step while files wait. Only the time that passed counts.
  CHECK(settle(e, running(m.now_ms, kDayAfterS + 86400)) == 0);
  CHECK(settle(e, running(m.now_ms, kNow - 86400)) == 0);

  // The day has come. Everything goes, oldest first, and each file once.
  m.cloud.answers.clear();
  const auto before = m.cloud.sent.size();
  CHECK(settle(e, running(kDayAfterMs, kDayAfterS)) == 0);
  CHECK(settle(e, running(kDayAfterMs + 2000, kDayAfterS + 2)) == 7);
  CHECK(m.cloud.sent[before].path.ends_with("data_0830.parquet"));
  CHECK(e.status().queued == 0 && e.status().wait_until == 0);
  CHECK(!page_of(e).contains("wait_until"));
  for (const auto &[name, bytes] : m.fs.card)
    CHECK(m.cloud.objects.at(Moved::object(name)) == bytes);
}

// The wait ends at the named time and up to 30 minutes more, never before.
void test_engine_early_random() {
  struct Case {
    std::uint32_t random;
    std::uint64_t more_ms;
  };
  for (const Case c : {Case{0, 0}, Case{1, 1}, Case{1800000, 1800000},
                       Case{1800001, 0}, Case{UINT32_MAX, 164909}}) {
    CHECK(early_wait_ms(kDayAfterS, kNow, c.random) == kDayAfterMs + c.more_ms);
    for (const std::string &name :
         {dated(27, 830), sidecar_of(dated(27, 830))}) {
      Moved m;
      m.cloud.objects.clear();
      too_early(m, name);
      FakeStorage storage(m.fs);
      Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
      Environment env = running(5000);
      env.random = c.random;
      (void)settle(e, env);
      CHECK(m.puts_of(name) == 1);
      env.random = 7;
      env.mono_ms = 5000 + kDayAfterMs + c.more_ms - 1;
      CHECK(settle(e, env) == 0);
      // It comes too early once more, so it waits again.
      env.utc_s = kDayAfterS - 60;
      ++env.mono_ms;
      (void)settle(e, env);
      CHECK(m.puts_of(name) == 2 && e.status().err == ErrClass::None);
      env.mono_ms += 60000 + 6;
      CHECK(settle(e, env) == 0);
      m.cloud.answers.clear();
      ++env.mono_ms;
      (void)settle(e, env);
      CHECK(m.puts_of(name) == 3);
    }
  }
}

// An Item comes too early after its Parquet went up, such as at the yes of the
// place. It waits, and its Parquet is not sent again.
void test_engine_early_item() {
  Moved m;
  m.cloud.objects.clear();
  too_early(m, sidecar_of(m.p1));
  FakeStorage storage(m.fs);
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  const auto steps = m.finish(e);
  CHECK(steps.size() == 3 && steps[1].verdict == Verdict::Early &&
        steps[1].kind == ObjectKind::Sidecar &&
        steps[2].kind == ObjectKind::Collection);
  CHECK(e.status().queued == 7 && m.puts_of(m.p2) == 0);
  m.cloud.answers.clear();
  (void)settle(e, running(kDayAfterMs + 9000, kDayAfterS + 9));
  CHECK(m.puts_of(m.p1) == 1 && m.puts_of(sidecar_of(m.p1)) == 2);
  CHECK(e.status().queued == 0 && e.status().taken == 0);
}

// The store is busy for the Collection alone. Its two documents went up just
// before, and the waits still grow. A new file ends them.
void test_engine_collection_backoff() {
  Moved m;
  m.cloud.objects.clear();
  m.cloud.answers[Moved::object(kOwnCollection)] = {429, ""};
  FakeStorage storage(m.fs);
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  std::uint64_t at = 1000;
  std::size_t tries = 0;
  for (const std::uint32_t wait :
       {30U, 60U, 120U, 240U, 480U, 960U, 1920U, 3600U, 3600U}) {
    StepResult r;
    do
      r = put_step(e, running(at));
    while (r.verdict == Verdict::Created);
    CHECK(r.kind == ObjectKind::Collection && r.state == State::Backoff &&
          r.err == ErrClass::Throttled);
    CHECK(e.status().retry_s == wait && m.puts_of(kOwnCollection) == ++tries &&
          m.puts_of(kOwnReadme) == tries);
    at += std::uint64_t{wait} * 1000;
    CHECK(e.step(running(at - 1)).state == State::Backoff);
  }
  m.cloud.answers.clear();
  CHECK(settle(e, running(at)) == 1);
  CHECK(e.status().err == ErrClass::None);
  CHECK(settle(e, running(at + 1)) == 0);
  // The next error starts at 30 s again.
  const std::string p5 = dated(27, 800);
  m.fs.card[p5] = std::string(80, 'n');
  storage.planner.changed(p5, 1);
  m.cloud.answers[Moved::object(kOwnCollection)] = {503, ""};
  CHECK(put_step(e, running(at + 2)).verdict == Verdict::Created);
  CHECK(put_step(e, running(at + 3)).err == ErrClass::Server);
  CHECK(e.status().retry_s == 30);
}

// A store that fails only the Collection holds no data file up, and a file
// that goes up does not ask for the Collection sooner.
void test_engine_collection_holds_no_file() {
  Moved m;
  m.cloud.objects.clear();
  m.cloud.answers[Moved::object(kOwnCollection)] = {
      503, "<Error><Code>InternalError</Code></Error>"};
  FakeStorage storage(m.fs);
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  const auto until_rest = [&](std::uint64_t at) {
    StepResult r;
    for (int i = 0; i < 300; ++i) {
      r = e.step(running(at));
      if (r.state != State::Uploading)
        break;
    }
    return r;
  };
  std::uint64_t at = 1000;
  for (const std::uint32_t wait : {30U, 60U, 120U, 240U}) {
    CHECK(until_rest(at).err == ErrClass::Server);
    CHECK(e.status().retry_s == wait);
    at += std::uint64_t{wait} * 1000;
  }
  const std::uint64_t tried = at - 240000;
  CHECK(m.puts_of(kOwnCollection) == 4);
  // One second later a new file is there, and it goes at once.
  const std::string p5 = dated(27, 800);
  m.fs.card[p5] = std::string(80, 'n');
  storage.planner.changed(p5, 1);
  CHECK(put_step(e, running(tried + 1000)).verdict == Verdict::Created);
  CHECK(m.puts_of(p5) == 1 && e.status().err == ErrClass::None);
  // Then page 11 shows the backoff of the Collection again, with its error.
  auto r = until_rest(tried + 2000);
  CHECK(r.state == State::Backoff && r.err == ErrClass::Server && !r.attempted);
  CHECK(page_of(e).contains("\"state\":\"backoff\",\"collection\":\"ok\","
                            "\"err\":\"server\",\"code\":\"InternalError\""));
  CHECK(e.status().retry_s == 238 && e.status().queued == 0);
  // A walk in the backoff does not flicker on page 11.
  const std::string p6 = dated(27, 815);
  m.fs.card[p6] = std::string(80, 'o');
  storage.planner.reset();
  for (int i = 0; i < 300 && m.puts_of(p6) == 0; ++i) {
    CHECK(e.status().state == State::Backoff);
    (void)e.step(running(tried + 3000));
  }
  CHECK(m.puts_of(p6) == 1);
  // A file that fails has its own backoff from 30 s on, and its own error.
  const std::string p7 = dated(27, 745);
  m.fs.card[p7] = std::string(80, 'p');
  storage.planner.changed(p7, 1);
  m.cloud.answers[Moved::object(p7)] = {429, ""};
  CHECK(put_step(e, running(tried + 4000)).err == ErrClass::Throttled);
  CHECK(e.status().retry_s == 30);
  CHECK(e.step(running(tried + 33999)).state == State::Backoff);
  CHECK(e.status().err == ErrClass::Throttled && m.puts_of(p7) == 1);
  m.cloud.answers.erase(Moved::object(p7));
  CHECK(put_step(e, running(tried + 34000)).verdict == Verdict::Created);
  CHECK(until_rest(tried + 34000).err == ErrClass::Server);
  CHECK(m.puts_of(kOwnCollection) == 4);
  // The Collection goes at its own time, not before.
  CHECK(until_rest(at - 1).state == State::Backoff);
  CHECK(m.puts_of(kOwnCollection) == 4);
  CHECK(until_rest(at).err == ErrClass::Server);
  CHECK(m.puts_of(kOwnCollection) == 5 && e.status().retry_s == 480);
  // up.retry and a new target ask at once, from 30 s on again.
  e.request_retry();
  CHECK(until_rest(at + 1).err == ErrClass::Server);
  CHECK(m.puts_of(kOwnCollection) == 6 && e.status().retry_s == 30);
  ++m.target.gen;
  CHECK(until_rest(at + 2).err == ErrClass::Server);
  CHECK(m.puts_of(kOwnCollection) == 7 && e.status().retry_s == 30);
  // park() is no reason to ask again.
  e.park();
  CHECK(until_rest(at + 3).state == State::Backoff);
  CHECK(m.puts_of(kOwnCollection) == 7);
  // A Collection that there is nothing to write for ends its backoff.
  storage.render_error = RenderError::NoFile;
  CHECK(until_rest(at + 30002).state == State::Idle);
  storage.render_error.reset();
  const std::string p8 = dated(27, 730);
  m.fs.card[p8] = std::string(80, 'q');
  storage.planner.changed(p8, 1);
  CHECK(until_rest(at + 30003).err == ErrClass::Server);
  CHECK(m.puts_of(kOwnCollection) == 8 && e.status().retry_s == 30);
}

// A PUT without an answer whose second try comes too early waits like the rest.
// Older files go meanwhile, and it goes again at its time.
void test_engine_early_after_lost_answer() {
  Moved m;
  m.cloud.objects.clear();
  FakeStorage storage(m.fs);
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  // Everything before the day of p3.
  while (m.puts_of(sidecar_of(m.p2)) == 0)
    (void)put_step(e, running());
  m.cloud.fail_next = TransportFailure{TransportError::Timeout, true};
  CHECK(put_step(e, running()).err == ErrClass::Timeout &&
        m.puts_of(m.p3) == 1);
  // The store did not keep it.
  m.cloud.objects.erase(Moved::object(m.p3));
  too_early(m, m.p3);
  too_early(m, m.p4);
  CHECK(put_step(e, running(40000)).verdict == Verdict::Early);
  (void)settle(e, running(40001));
  CHECK(m.puts_of(m.p3) == 2 && e.status().queued == 4 && m.fs.sent_put);
  const std::string p0 = dated(26, 2200);
  m.fs.card[p0] = std::string(90, 'z');
  storage.planner.changed(p0, 1);
  (void)settle(e, running(40002));
  CHECK(m.puts_of(p0) == 1 && m.puts_of(m.p3) == 2);
  m.cloud.answers.clear();
  (void)settle(e, running(kDayAfterMs + 3600000, kDayAfterS + 3600));
  CHECK(e.status().queued == 0 && e.status().taken == 0 && !m.fs.sent_put);
  CHECK(m.cloud.objects.contains(Moved::object(sidecar_of(m.p3))));
}

// A reply that is longer than the buffer is cut, so a second code in it is not
// seen. It is a 429 like any other.
void test_engine_early_cut_reply() {
  for (const bool cut : {false, true}) {
    Moved m;
    m.cloud.objects.clear();
    const std::string body =
        early_body(kDayAfter) + std::string(cut ? 8192 : 0, ' ');
    m.cloud.answers[Moved::object(m.p1)] = {429, body};
    FakeStorage storage(m.fs);
    Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
    const auto r = put_step(e, running());
    CHECK(m.puts_of(m.p1) == 1);
    CHECK((r.verdict == Verdict::Early) == !cut);
    CHECK((r.err == ErrClass::Throttled) == cut);
  }
}

// Another card where the Parquet of a remembered Item was `taken`, `refused`
// or not sent yet. The Item there may be about other bytes, so it does not go
// before its Parquet, and never after one that stays here.
void test_engine_lost_item_other_card() {
  for (const std::string_view line :
       {kEtagTaken, kEtagRefused, std::string_view{}}) {
    Moved m;
    m.cloud.objects.clear();
    FakeStorage before(m.fs);
    before.render_error = RenderError::NoFile;
    Engine g(kRootConfig, m.target, m.hash, m.cloud, before);
    const std::string item_name = sidecar_of(m.p1);
    while (m.puts_of(m.p1) == 0)
      (void)put_step(g, running(kHour));
    m.cloud.fail_next = TransportFailure{TransportError::Timeout, true};
    CHECK(put_step(g, running(2 * kHour)).err == ErrClass::Timeout);
    CHECK(m.puts_of(item_name) == 1 && m.fs.sent_put);
    m.cloud.objects.erase(Moved::object(item_name));
    m.fs.ledgers.clear();
    if (!line.empty())
      m.old_line(m.p1, line);
    before.planner.reset();
    const auto from = m.cloud.sent.size();
    for (int i = 0; i < 300 && g.status().state != State::Idle; ++i)
      (void)g.step(running(4 * kHour));
    CHECK(g.status().state == State::Idle);
    if (!line.empty())
      CHECK(m.puts_of(item_name) == 1);
    else
      CHECK(m.cloud.sent[from].path.ends_with(encoded(m.p1)));
  }
}

// A refused file goes up after up.retry, but its answer is lost. It still has
// its old `refused` line, and it goes before an older file all the same.
void test_engine_lost_answer_of_retry() {
  Moved m;
  m.cloud.objects.clear();
  refuse(m, m.p3);
  FakeStorage storage(m.fs);
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  (void)m.finish(e);
  CHECK(e.status().refused == 1 && e.status().queued == 0);
  m.cloud.answers.clear();
  e.request_retry();
  m.cloud.fail_next = TransportFailure{TransportError::Timeout, true};
  CHECK(put_step(e, running(m.now_ms++)).err == ErrClass::Timeout);
  CHECK(m.puts_of(m.p3) == 2 && m.fs.sent_put &&
        m.cloud.objects.contains(Moved::object(m.p3)));
  const std::string p0 = dated(25, 1000);
  m.fs.card[p0] = std::string(90, 'z');
  storage.planner.changed(p0, 1);
  m.now_ms += kHour;
  CHECK(put_step(e, running(m.now_ms++)).verdict == Verdict::Exists);
  CHECK(m.puts_of(m.p3) == 3 && m.puts_of(p0) == 0);
  (void)m.finish(e);
  CHECK(e.status().queued == 0 && e.status().taken == 0 &&
        e.status().refused == 0 && !m.fs.sent_put);
  CHECK(m.puts_of(p0) == 1 &&
        m.cloud.objects.contains(Moved::object(sidecar_of(m.p3))));
}

// The file without an answer goes first after up.retry and is refused. The
// older refused files still get their offer, and every count is right.
void test_engine_retry_refuses_lost_answer() {
  for (const bool had_line : {false, true}) {
    Moved m;
    m.cloud.objects.clear();
    refuse(m, m.p1);
    refuse(m, m.p2);
    FakeStorage storage(m.fs);
    Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
    if (had_line) {
      refuse(m, m.p3);
      (void)m.finish(e);
      CHECK(e.status().refused == 3);
      e.request_retry();
    }
    for (int i = 0; i < 2; ++i)
      CHECK(put_step(e, running(m.now_ms++)).verdict == Verdict::Refused);
    m.cloud.answers.erase(Moved::object(m.p3));
    m.cloud.fail_next = TransportFailure{TransportError::Timeout, true};
    CHECK(put_step(e, running(m.now_ms++)).err == ErrClass::Timeout);
    const std::size_t before = had_line ? 2 : 1;
    CHECK(m.puts_of(m.p3) == before && m.fs.sent_put);

    // Now the store takes all but the one without an answer.
    m.cloud.objects.clear();
    m.cloud.answers.clear();
    refuse(m, m.p3);
    e.request_retry();
    count_all(e, m, &Status::refused, 2);
    const auto counts = [&](std::uint32_t queued, std::uint32_t refused) {
      return storage.planner.queued() == queued &&
             storage.planner.refused() == refused;
    };
    // The Item of a file with a `refused` line is not in `queued`. The newest
    // pair waits behind all of them unless it went up before.
    const std::uint32_t rest = had_line ? 0 : 2;
    const std::uint32_t own = had_line ? 1 : 2;
    CHECK(counts(2 + own + rest, 0));
    CHECK(put_step(e, running(m.now_ms++)).verdict == Verdict::Refused);
    CHECK(m.puts_of(m.p3) == before + 1 && counts(2 + own + rest, 0) &&
          !m.fs.sent_put);
    for (const std::uint32_t queued : {2, 1, 1, 0}) {
      CHECK(put_step(e, running(m.now_ms++)).verdict == Verdict::Created);
      CHECK(counts(queued + own + rest, 0));
    }
    CHECK(put_step(e, running(m.now_ms++)).verdict == Verdict::Refused);
    CHECK(m.puts_of(m.p3) == before + 2 && counts(rest, 1));
    (void)m.finish(e);
    CHECK(m.puts_of(m.p3) == before + 2 && lines_of(m.fs, m.p3) == 1);
    CHECK(e.status().refused == 1 && e.status().queued == 0);
    for (const auto &p : {m.p1, m.p2})
      CHECK(m.cloud.objects.contains(Moved::object(p)) &&
            m.cloud.objects.contains(Moved::object(sidecar_of(p))));
  }
}

// A refused file without an answer that has no turn to come counts at once.
// Without up.retry no file has one, and with it only those after the last
// one that was offered.
void test_engine_lost_answer_refused_once() {
  for (const bool retry : {false, true}) {
    Moved m;
    m.cloud.objects.clear();
    // With the retry a file before the last one offered, else one after it.
    const std::string lost = retry ? m.p1 : m.p4;
    const auto parquet = m.fs.card.extract(lost);
    const auto item = m.fs.card.extract(sidecar_of(lost));
    refuse(m, m.p2);
    FakeStorage storage(m.fs);
    Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
    (void)m.finish(e);
    if (retry) {
      e.request_retry();
      (void)m.finish(e);
    }
    CHECK(e.status().refused == 1 && e.status().queued == 0);
    m.fs.card[lost] = parquet.mapped();
    m.fs.card[sidecar_of(lost)] = item.mapped();
    storage.planner.changed(lost, 2);
    m.cloud.fail_next = TransportFailure{TransportError::Timeout, true};
    CHECK(put_step(e, running(m.now_ms++)).err == ErrClass::Timeout);
    m.cloud.objects.erase(Moved::object(lost));
    refuse(m, lost);
    m.now_ms += kHour;
    CHECK(put_step(e, running(m.now_ms++)).verdict == Verdict::Refused);
    CHECK(storage.planner.refused() == 2 && storage.planner.queued() == 0);
    (void)m.finish(e);
    CHECK(m.puts_of(lost) == 2 && e.status().refused == 2);
  }
}

// Another card has none of the files that wait, so page 11 names no time.
void test_engine_early_other_card() {
  Moved m;
  m.cloud.objects.clear();
  too_early(m, m.p3);
  too_early(m, m.p4);
  FakeStorage storage(m.fs);
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  (void)m.finish(e);
  CHECK(e.status().queued == 4 && page_of(e).contains("wait_until"));
  m.fs.card.clear();
  m.fs.ledgers.clear();
  storage.planner.reset();
  (void)m.finish(e);
  CHECK(e.status().queued == 0 && !page_of(e).contains("wait_until"));
}

// A restart, a new target and up.retry ask the store once and hear it again.
// A task that ends and starts again does not.
void test_engine_early_once() {
  Moved m;
  m.cloud.objects.clear();
  too_early(m, m.p3);
  too_early(m, m.p4);
  FakeStorage storage(m.fs);
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  std::size_t asked = 0;
  const auto once = [&](Engine &engine) {
    ++asked;
    (void)m.finish(engine);
    (void)m.finish(engine);
    CHECK(m.puts_of(m.p3) == asked && m.puts_of(m.p4) == 0);
    CHECK(engine.status().err == ErrClass::None &&
          engine.status().queued == 4 &&
          engine.status().wait_until == kDayAfterS);
  };
  once(e);
  e.request_retry();
  once(e);
  ++m.target.reload_count;
  once(e);
  ++m.target.gen;
  once(e);
  e.park();
  CHECK(m.finish(e).empty());
  FakeStorage fresh(m.fs);
  Engine next(kRootConfig, m.target, m.hash, m.cloud, fresh);
  once(next);
  // Another store has other rules, so nothing waits there.
  m.target.t.prefix = "elsewhere";
  ++m.target.gen;
  (void)m.finish(next);
  CHECK(next.status().queued == 0 && next.status().wait_until == 0);
  CHECK(m.puts_of(m.p3) == asked);
}

// An older file can come too early as well, with its own time. From then on
// everything from that file on waits for it.
void test_engine_early_older() {
  Moved m;
  m.cloud.objects.clear();
  too_early(m, m.p3);
  too_early(m, m.p4);
  FakeStorage storage(m.fs);
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  (void)m.finish(e);
  const std::string p0 = dated(26, 2200);
  const std::string p00 = dated(26, 2145);
  for (const auto &name : {p0, p00}) {
    m.fs.card[name] = std::string(70, 'o');
    storage.planner.changed(name, 1);
  }
  constexpr std::int64_t kNight = kDayAfterS - 86400;
  too_early(m, p0, "2026-10-28T00:00:00Z");
  CHECK(m.finish(e).size() == 3);
  CHECK(m.puts_of(p00) == 1 && m.puts_of(p0) == 1 && m.puts_of(m.p3) == 1);
  CHECK(e.status().queued == 5 && e.status().wait_until == kNight);
  m.cloud.answers.erase(Moved::object(p0));
  const std::uint64_t then = static_cast<std::uint64_t>(kNight - kNow) * 1000;
  (void)settle(e, running(then + 9000, kNight + 9));
  CHECK(m.puts_of(p0) == 2 && m.puts_of(m.p3) == 2 && m.puts_of(m.p4) == 0);
  CHECK(e.status().queued == 4 && e.status().wait_until == kDayAfterS);
}

// The wait ends while the walk is past the day that waited, and the next day
// comes too early. The walk goes back, so the first day does not wait with it.
void test_planner_wait_changes() {
  MemFs fs;
  const std::string a = dated(26, 1000);
  const std::string b = dated(27, 800);
  fs.card[a] = "a";
  fs.card[b] = "b";
  FakeStorage storage(fs);
  const auto plan = [&](std::uint32_t wait_from) {
    const auto r = storage.plan(kThingId, kLedger, kNow, false, wait_from);
    CHECK(r.has_value());
    return *r;
  };
  while (plan(kNoWait).queued == kQueuedUnknown) {
  }
  auto r = plan(*file_order(a)); // passes the day of a
  CHECK(!r.next && r.more);
  r = plan(kNoWait);
  CHECK(r.next && r.next->view() == a);
  // The same with an answer for b, without a look at a between them.
  FakeStorage other(fs);
  while (other.plan(kThingId, kLedger, kNow)->queued == kQueuedUnknown) {
  }
  (void)other.plan(kThingId, kLedger, kNow, false, *file_order(a));
  const auto next = other.plan(kThingId, kLedger, kNow, false, *file_order(b));
  CHECK(next && next->next && next->next->view() == a);
  // Each file counts once after such a walk.
  do
    r = plan(*file_order(a));
  while (r.more);
  CHECK(!r.next && r.queued == 2);
}

// A file of the slot in use is older than those that wait for the store. It
// goes when its slot is over, and Items that are only read never wait.
void test_engine_early_and_others() {
  {
    Moved m;
    m.cloud.objects.clear();
    const std::string now = dated(27, 900);
    const std::string ahead = dated(28, 1200);
    m.fs.card[now] = "now";
    m.fs.card[ahead] = "ahead";
    too_early(m, ahead);
    FakeStorage storage(m.fs);
    Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
    (void)m.finish(e);
    CHECK(m.puts_of(now) == 0 && m.puts_of(ahead) == 1 &&
          e.status().queued == 2);
    (void)settle(e, running(m.now_ms, kNow + 900));
    CHECK(m.puts_of(now) == 1 && m.puts_of(ahead) == 1 &&
          e.status().queued == 1);
  }
  Moved m;
  m.cloud.objects.clear();
  m.cloud.objects[Moved::object(m.p1)] = "other bytes";
  refuse(m, m.p2);
  too_early(m, m.p3);
  m.old_line(m.p4, kEtagTaken);
  FakeStorage storage(m.fs);
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  (void)m.finish(e);
  CHECK(e.status().taken == 2 && e.status().refused == 1 &&
        e.status().queued == 2);
  CHECK(m.puts_of(m.p3) == 1 && m.puts_of(m.p4) == 0);
  for (const auto &p : {m.p1, m.p2, m.p4})
    CHECK(m.puts_of(sidecar_of(p)) == 0 && lines_of(m.fs, sidecar_of(p)) == 1);
  // up.retry offers the refused one once more, and the day is heard again.
  e.request_retry();
  (void)m.finish(e);
  CHECK(m.puts_of(m.p2) == 2 && m.puts_of(m.p3) == 2 &&
        e.status().refused == 1 && e.status().queued == 2);
}

// Only the exact answer makes a file wait. Everything else is a 429 like any
// other, which backs off.
void test_engine_early_exactly() {
  using enum ObjectKind;
  CHECK(kObjectTooEarly == "ObjectTooEarly");
  const auto read = [](std::string_view body, int status = 429,
                       ObjectKind kind = Parquet) {
    return file_too_early(kind, status, error_code(body), body, kNow);
  };
  const std::string good = early_body(kDayAfter);
  CHECK(read(good) == kDayAfterS);
  for (const ObjectKind kind : {Parquet, Sidecar, Collection, Readme, Agents,
                                CreateProbe, OverwriteProbe})
    CHECK(read(good, 429, kind).has_value() ==
          (kind == Parquet || kind == Sidecar));
  for (const int status : {200, 400, 403, 404, 412, 428, 430, 503})
    CHECK(!read(good, status));
  // 2026-10-27T09:05:07Z is now. The first second after it and exactly three
  // days are the limits.
  CHECK(read(early_body("2026-10-27T09:05:08Z")) == kNow + 1);
  CHECK(read(early_body("2026-10-30T09:05:07Z")) == kNow + 3 * 86400);
  std::vector<std::string> bad = {
      replace(good, "<NotBefore>2026-10-29T00:00:00Z</NotBefore>", ""),
      replace(good, "</NotBefore>",
              "</NotBefore><NotBefore>" + std::string(kDayAfter) +
                  "</NotBefore>"),
      replace(good, "</NotBefore>", ""),
      replace(good, "ObjectTooEarly", "objecttooearly"),
      replace(good, "ObjectTooEarly", "ObjectTooEarly2"),
      replace(good, "ObjectTooEarly", "SlowDown"),
      replace(good, "<Message>", "<Message><Code>SlowDown</Code>"),
      "",
  };
  for (const std::string_view time :
       {"2026-10-27T09:05:07Z", "2026-10-27T09:05:06Z", "2026-10-26T00:00:00Z",
        "2026-10-30T09:05:08Z", "2027-10-29T00:00:00Z", "", "soon",
        "2026-10-29T00:00:00", "2026-10-29T00:00:00z", "2026-10-29 00:00:00Z",
        "2026-10-29T00:00:00.5Z", "2026-10-29T00:00:00+00:00",
        "2026-10-29T24:00:00Z", "2026-02-30T00:00:00Z", "2026-10-29T00:00Z",
        " 2026-10-29T00:00:00Z", "2026-10-29T00:00:00Z ",
        "2026-10-29T00:00:00ZZ", "1793232000"})
    bad.push_back(early_body(time));
  for (const std::string &body : bad) {
    const bool two_codes = body.find("<Code>") != body.rfind("<Code>");
    CHECK(two_codes || !read(body));
    for (const bool collection : {false, true}) {
      Moved m;
      m.cloud.objects.clear();
      m.cloud.answers[Moved::object(collection ? kOwnCollection : m.p1)] = {
          429, body};
      FakeStorage storage(m.fs);
      Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
      std::uint64_t at = 1000;
      for (const std::uint32_t wait : {30U, 60U, 120U, 240U}) {
        StepResult r;
        do
          r = put_step(e, running(at));
        while (r.verdict == Verdict::Created);
        CHECK(r.verdict == Verdict::Failed && r.state == State::Backoff &&
              r.err == ErrClass::Throttled);
        CHECK(e.status().retry_s == wait && e.status().wait_until == 0);
        at += std::uint64_t{wait} * 1000;
      }
      CHECK(e.status().err == ErrClass::Throttled &&
            e.status().last_err == kNow);
      // It ends with the next success, and a new error starts at 30 s.
      m.cloud.answers.clear();
      (void)settle(e, running(at));
      CHECK(e.status().err == ErrClass::None && e.status().queued == 0);
    }
  }
  // The three documents and the probes never wait for a day.
  for (const std::string_view file :
       {"README.md", "AGENTS.md", "collection.json"}) {
    Moved m;
    m.cloud.objects.clear();
    too_early(m, "thing=" + std::string(kThingId) + "/" + std::string(file));
    FakeStorage storage(m.fs);
    Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
    StepResult r;
    do
      r = put_step(e, running(m.now_ms++));
    while (r.verdict == Verdict::Created);
    CHECK(r.state == State::Backoff && r.err == ErrClass::Throttled &&
          e.status().code.view() == "ObjectTooEarly");
  }
  {
    Moved m;
    m.cloud.put_status = 429;
    m.cloud.put_body = good;
    FakeStorage storage(m.fs);
    Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
    CHECK(e.request_test());
    CHECK(e.step(running()).tested);
    CHECK(e.status().test.result == TestResult::Failed &&
          e.status().test.err == ErrClass::Throttled);
  }
  // An answer about a day ends the backoff of an error before it.
  Moved m;
  m.cloud.objects.clear();
  m.cloud.answers[Moved::object(m.p1)] = {503, ""};
  FakeStorage storage(m.fs);
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  CHECK(put_step(e, running()).err == ErrClass::Server);
  too_early(m, m.p1);
  CHECK(put_step(e, running(31000)).verdict == Verdict::Early);
  CHECK(e.status().err == ErrClass::None && e.status().code.view().empty());

  CHECK(file_order(m.p1) == file_order(sidecar_of(m.p1)));
  CHECK(*file_order(m.p1) < *file_order(m.p2));
  CHECK(file_order(dated(27, 830)) == file_order(dated(27, 830, 2)));
  CHECK(!file_order(kOwnCollection) && !file_order("data_0830.parquet"));
}

// While the Item of a taken file cannot be read or recorded, no document goes
// out. An Item that is no valid Item counts as read and holds nothing up.
void test_engine_taken_item_faults() {
  for (int fault = 0; fault < 3; ++fault) {
    Moved m;
    for (const auto &p : {m.p1, m.p2, m.p3})
      m.old_line(p, kEtagTaken);
    FakeStorage storage(m.fs);
    storage.with_summary = true;
    Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
    while (e.status().queued == kQueuedUnknown)
      (void)e.step(running(m.now_ms++));
    storage.fail_read = fault == 0;
    storage.fail_record = fault == 1;
    const std::string s1 = sidecar_of(m.p1);
    const std::string item = m.fs.card[s1];
    if (fault == 2)
      m.fs.card[s1].clear();
    StepResult r;
    for (int i = 0; i < 20 && e.status().state != State::Backoff; ++i)
      r = e.step(running(m.now_ms++));
    if (fault == 2) {
      // An empty Item is no Item. The walk passes it.
      CHECK(e.status().state == State::Idle && !m.full());
      continue;
    }
    CHECK(r.state == State::Backoff && r.err == ErrClass::Io);
    CHECK(storage.published.empty() && m.cloud.sent.empty());
    storage.fail_read = storage.fail_record = false;
    m.now_ms += kHour;
    (void)m.finish(e);
    CHECK(m.full() && m.published_full(storage));
    CHECK(e.status().err == ErrClass::None);
  }
  Moved m;
  m.old_line(m.p1, kEtagTaken);
  m.fs.card[sidecar_of(m.p1)] = "{\"type\":\"Feature\"}";
  FakeStorage storage(m.fs);
  storage.with_summary = true;
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  (void)m.finish(e);
  CHECK(m.fs.range && m.fs.range->start_us > Moved::kStart &&
        m.fs.range->end_us == Moved::kEnd);
}

// The clock steps back over the end of the slot after its Parquet met a 412.
// The Item needs no PUT, so it does not wait for the slot.
void test_engine_taken_item_does_not_wait() {
  Moved m;
  m.old_line(m.p4, kEtagTaken);
  FakeStorage storage(m.fs);
  storage.with_summary = true;
  Engine e(kRootConfig, m.target, m.hash, m.cloud, storage);
  constexpr std::int64_t kInSlot = 1793091599; // 2026-10-27T08:59:59Z
  for (int i = 0; i < 200 && e.status().state != State::Idle; ++i)
    (void)e.step(running(m.now_ms++, kInSlot));
  CHECK(e.status().state == State::Idle && e.status().queued == 0);
  CHECK(m.full() && m.published_full(storage));
}

// A file waits while its slot is the one in use, and goes once it is over.
void test_engine_slot_in_use() {
  // Midnight, the first and the last second of a slot.
  const auto at = [](const std::string &name) {
    return *finalized_dated(name);
  };
  constexpr std::int64_t kSlot = 1793091600; // 2026-10-27T09:00:00Z
  CHECK(slot_in_use(at(dated(27, 900)), kSlot));
  CHECK(slot_in_use(at(dated(27, 900, 7)), kSlot + 899));
  CHECK(!slot_in_use(at(dated(27, 900)), kSlot - 1));
  CHECK(!slot_in_use(at(dated(27, 900)), kSlot + 900));
  CHECK(!slot_in_use(at(dated(26, 900)), kSlot));
  CHECK(slot_in_use(at(dated(27, 0)), kSlot - 9 * 3600));
  CHECK(!slot_in_use(at(dated(27, 0)), 0));

  RefSha256 hash;
  MemFs fs;
  const std::string done = dated(27, 845);
  const std::string first = dated(27, 900);
  const std::string second = dated(27, 900, 2);
  const std::string tenth = dated(27, 900, 10);
  // Written while the clock was a day ahead.
  const std::string future = dated(28, 1200);
  fs.card[tenth] = std::string(13, 'j');
  fs.card[first] = std::string(11, 'f');
  fs.card[sidecar_of(first)] = "{}";
  fs.card[second] = std::string(12, 's');
  fs.card[done] = std::string(10, 'd');
  fs.card[future] = std::string(14, 'u');
  // Items whose Parquet is gone or empty. Nothing offers them, so they do not
  // wait either.
  fs.card[sidecar_of(dated(27, 900, 3))] = "{}";
  fs.card[dated(27, 900, 4)] = "";
  fs.card[sidecar_of(dated(27, 900, 4))] = "{}";
  RecordingCloud cloud;
  FakeTarget target = static_target(kAwsTarget);
  FakeStorage storage(fs);
  storage.render_error = RenderError::NoFile;
  Engine e(kRootConfig, target, hash, cloud, storage);
  CHECK(put_step(e, running()).bytes == 10);
  CHECK(put_step(e, running(2000)).bytes == 14);
  // The four of the slot wait, and page 11 says so while the task is idle.
  for (std::uint64_t i = 0; i < 5; ++i) {
    const auto r = put_step(e, running(3000 + i, kSlot + 899));
    CHECK(r.state == State::Idle && !r.attempted);
    CHECK(e.status().queued == 4 && e.status().state == State::Idle);
  }
  CHECK(cloud.sent.size() == 2);
  // The slot is over. Number order, 2 before 10.
  const std::array<std::uint64_t, 4> order = {11, 2, 12, 13};
  for (std::size_t i = 0; i < order.size(); ++i) {
    CHECK(put_step(e, running(4000 + i, kSlot + 900)).bytes == order[i]);
    CHECK(e.status().queued == order.size() - 1 - i);
  }
  CHECK(put_step(e, running(5000, kSlot + 900)).state == State::Idle);
  CHECK(e.status().queued == 0 && e.status().done == 6);

  // Midnight between two passes of one walk. Neither day is lost.
  MemFs night;
  const std::string late = dated(26, 2345);
  const std::string early = dated(27, 0);
  night.card[late] = "l";
  night.card[early] = "ee";
  FakeStorage worker(night);
  Planner &p = worker.planner;
  constexpr std::int64_t kMidnight = kSlot - 9 * 3600;
  auto r = p.plan(night, kThingId, kLedger, kMidnight - 1);
  while (r && r->queued == kQueuedUnknown)
    r = p.plan(night, kThingId, kLedger, kMidnight - 1);
  r = p.plan(night, kThingId, kLedger, kMidnight - 1);
  CHECK(r && !r->next && r->more);
  r = p.plan(night, kThingId, kLedger, kMidnight);
  CHECK(r && !r->next && r->more);
  r = p.plan(night, kThingId, kLedger, kMidnight);
  CHECK(r && !r->next && !r->more && r->queued == 2);
  r = p.plan(night, kThingId, kLedger, kMidnight);
  CHECK(r && r->next && r->next->view() == late);

  // A file of an earlier day comes while the walk is past the day whose files
  // wait. The walk goes back and passes that day twice, and counts it once.
  MemFs back;
  back.card[early] = "ee";
  back.card[dated(28, 0)] = "f";
  FakeStorage again(back);
  Planner &q = again.planner;
  const auto step = [&] {
    auto x = q.plan(back, kThingId, kLedger, kMidnight);
    CHECK(x.has_value());
    return *x;
  };
  while (step().queued == kQueuedUnknown) {
  }
  // The day of the slot in use is walked, then the later file is offered.
  auto s = step();
  CHECK(!s.next && s.more);
  s = step();
  CHECK(s.next && s.next->view() == dated(28, 0));
  const auto put = [&](const std::string &name) {
    CHECK(again.record({.name = name, .bytes = 1, .etag = "-"}, kLedger));
  };
  put(dated(28, 0));
  back.card[late] = "l";
  q.changed(late, 1);
  s = step();
  CHECK(s.next && s.next->view() == late);
  put(late);
  do
    s = step();
  while (s.more);
  CHECK(!s.next && s.queued == 1);

  // Two days wait, one on each side of midnight, and a new file of the second
  // day sends the walk back. It starts at the first day, so nothing counts
  // twice and the file of the slot that is over goes now (#328).
  FakeStorage both(night);
  Planner &w = both.planner;
  std::int64_t now = kMidnight - 1;
  const auto walk = [&] {
    auto x = w.plan(night, kThingId, kLedger, now);
    CHECK(x.has_value());
    return *x;
  };
  while (walk().queued == kQueuedUnknown) {
  }
  s = walk(); // the day before midnight
  CHECK(!s.next && s.more);
  now = kMidnight;
  s = walk(); // and the day after it
  CHECK(!s.next && s.more);
  night.card[dated(27, 0, 2)] = "n";
  w.changed(dated(27, 0, 2), 1);
  s = walk();
  CHECK(s.next && s.next->view() == late);
  CHECK(both.record({.name = late, .bytes = 1, .etag = "-"}, kLedger));
  do
    s = walk();
  while (s.more);
  CHECK(!s.next && s.queued == 2);
}

// The census goes back when a file of an earlier day is finalized while it
// walks. A day it passes twice counts its taken files once (0007).
void test_census_goes_back() {
  MemFs fs;
  const std::string first = dated(26, 1000);
  const std::string second = dated(27, 1000);
  fs.card[first] = "a";
  fs.card[second] = "b";
  FakeStorage storage(fs);
  for (const std::string &name : {first, second})
    CHECK(storage.record({.name = name, .bytes = 1, .etag = kEtagTaken},
                         kLedger));
  Planner &p = storage.planner;
  p.reset();
  auto r = p.plan(fs, kThingId, kLedger, kNow);
  CHECK(r && r->more && r->taken == kQueuedUnknown);
  fs.card[dated(26, 1100)] = "c";
  p.changed(dated(26, 1100), 1);
  int steps = 1;
  while (r && r->queued == kQueuedUnknown) {
    CHECK(r->taken == kQueuedUnknown);
    r = p.plan(fs, kThingId, kLedger, kNow);
    ++steps;
  }
  // Day 26, day 26 again, day 27, the end.
  CHECK(steps == 4 && r && r->taken == 2);
}

// Files with other names are in no plan, no count and no request, and stay
// byte for byte (0007).
void test_engine_other_names() {
  RefSha256 hash;
  MemFs fs;
  const std::string day = std::string(kThing) + "/year=2026/month=10/day=26/";
  const std::string old =
      day + "data_2300_0123456789abcdef0123456789abcdef_0-59-0";
  for (const std::string &name :
       {old + ".parquet", old + ".json", day + "data_2305.parquet",
        day + "data_2300_01.parquet", day + "data_unsynced_ab_0-3-0.parquet",
        day + "notes.json",
        std::string(kThing) + "/unsynced/boot=ab/data_unsynced_ab_0-3-0."
                              "parquet"})
    fs.card[name] = "owner bytes " + name;
  fs.flash = fs.card;
  const auto card = fs.card;
  RecordingCloud cloud;
  FakeTarget target = static_target(kAwsTarget);
  FakeStorage storage(fs);
  storage.render_error = RenderError::NoFile;
  Engine e(kRootConfig, target, hash, cloud, storage);
  CHECK(put_step(e, running()).state == State::Idle);
  CHECK(e.status().queued == 0 && e.status().taken == 0);
  CHECK(cloud.sent.empty() && storage.reads == 0 && fs.ledgers.empty());
  CHECK(fs.card == card && fs.flash == card);
}

// Finished files say immutable and the files the device writes again say
// no-cache, signed on S3.
void test_engine_cache_control() {
  RefSha256 hash;
  for (const Target &t : {kAwsTarget, kGcsTarget, kAzureTarget}) {
    MemFs fs;
    fs.card[dated(26, 2300)] = std::string(100, 'a');
    fs.card[sidecar_of(dated(26, 2300))] =
        item_json("2026-10-26T23:00:00Z", "2026-10-26T23:14:50Z");
    RecordingCloud cloud;
    FakeTarget target = static_target(t);
    if (t.kind == TargetKind::AzureSas) {
      target.key_id.clear();
      target.secret.clear();
      target.sas = std::string(kSas);
    }
    FakeStorage storage(fs);
    Engine e(kRootConfig, target, hash, cloud, storage);
    for (int i = 0; i < 50 && e.status().state != State::Idle; ++i)
      (void)e.step(running(1000 + i));
    CHECK(cloud.sent.size() == 5);
    const bool azure = t.kind == TargetKind::AzureSas;
    const std::string_view own =
        azure ? "x-ms-blob-cache-control" : "cache-control";
    const std::string_view other =
        azure ? "cache-control" : "x-ms-blob-cache-control";
    for (std::size_t i = 0; i < cloud.sent.size(); ++i) {
      const auto &sent = cloud.sent[i];
      CHECK(sent.header(own) ==
            (i < 2 ? "max-age=31536000, immutable" : "no-cache"));
      CHECK(!sent.header(other));
      if (!azure)
        CHECK(sent.header("authorization")
                  ->contains("SignedHeaders=cache-control;content-md5;"
                             "content-type;"));
    }
  }
}

// A store that read other bytes answers 400. The file is never recorded, the
// engine backs off, and the next try sends it again.
void test_engine_digest_errors() {
  RefSha256 hash;
  struct Case {
    const Target &target;
    std::string_view code;
    ErrClass err;
  };
  for (const Case &c : {
           Case{kAwsTarget, "BadDigest", ErrClass::Io},
           Case{kGcsTarget, "BadDigest", ErrClass::Io},
           Case{kAwsTarget, "XAmzContentSHA256Mismatch", ErrClass::Io},
           Case{kAzureTarget, "Md5Mismatch", ErrClass::Io},
           Case{kAwsTarget, "InvalidDigest", ErrClass::Rejected},
           Case{kAzureTarget, "InvalidMd5", ErrClass::Rejected},
       }) {
    MemFs fs;
    sample_archive(fs);
    RecordingCloud cloud;
    cloud.put_status = 400;
    cloud.put_body = "<Error><Code>" + std::string(c.code) + "</Code></Error>";
    FakeTarget target = static_target(c.target);
    if (c.target.kind == TargetKind::AzureSas) {
      target.key_id.clear();
      target.secret.clear();
      target.sas = std::string(kSas);
    }
    FakeStorage storage(fs);
    Engine e(kRootConfig, target, hash, cloud, storage);
    const auto r = put_step(e, running());
    CHECK(r.verdict == Verdict::Failed && r.err == c.err);
    CHECK(r.state == (c.err == ErrClass::Io ? State::Backoff : State::Stopped));
    CHECK(e.status().code.view() == c.code && e.status().done == 0);
    // Not in the ledger, and not remembered as maybe stored.
    CHECK(fs.ledgers.empty() && !fs.sent_put);
    cloud.put_status = 0;
    e.request_retry();
    CHECK(put_step(e, running(2000)).verdict == Verdict::Created);
    CHECK(cloud.sent.size() == 2 && cloud.sent[0].path == cloud.sent[1].path);
    // The probe never blames the create only header for it.
    cloud.put_status = 400;
    CHECK(e.request_test());
    (void)e.step(running(3000));
    const TestStatus &t = e.status().test;
    CHECK(t.result == TestResult::Failed && t.err == c.err &&
          t.create_only == CreateOnlyResult::Untested);
  }
}

// `code` belongs to the error in `err`. An error with no store reply shows
// none, and a test keeps its code to itself.
void test_engine_code_is_of_this_error() {
  enum class Next { Read, Record, Network, Render, Test, NotReady };
  using enum Next;
  for (const Next next : {Read, Record, Network, Render, Test, NotReady}) {
    RefSha256 hash;
    MemFs fs;
    if (next != Render)
      sample_archive(fs);
    RecordingCloud cloud;
    cloud.put_status = 400;
    cloud.put_body = "<Error><Code>BadDigest</Code></Error>";
    FakeTarget target = static_target(kAwsTarget);
    FakeStorage storage(fs);
    Engine e(kRootConfig, target, hash, cloud, storage);
    // Without a file the Collection batch gets the BadDigest.
    CHECK(put_step(e, running()).err == ErrClass::Io);
    CHECK(e.status().code.view() == "BadDigest");
    cloud.put_status = 0;
    switch (next) {
    case Read:
      storage.fail_read = true;
      break;
    case Record:
      storage.fail_record = true;
      break;
    case Network:
      cloud.fail_next = TransportFailure{TransportError::Io};
      break;
    case Render:
      storage.render_error = RenderError::Unavailable;
      break;
    case Test:
      cloud.put_status = 403;
      cloud.put_body = "<Error><Code>AccessDenied</Code></Error>";
      CHECK(e.request_test());
      break;
    case NotReady:
      storage.ready = false;
      break;
    }
    if (next != Test)
      e.request_retry();
    (void)e.step(running(2000));
    CHECK(e.status().err != ErrClass::None);
    if (next == Test)
      CHECK(e.status().test.code.view() == "AccessDenied");
    // The old error still shows after a test or a wait, with its own code.
    const bool old = next == Test || next == NotReady;
    CHECK(e.status().code.view() == (old ? "BadDigest" : ""));
  }
}

// Files spooled to the flash fallback root are planned from there, and the
// card copy wins once there is one.
void test_engine_flash_source() {
  RefSha256 hash;
  MemFs fs;
  const std::string p1 = dated(26, 2300);
  const std::string p2 = dated(27, 845);
  fs.flash[p1] = std::string(100, 'f');
  fs.flash[p2] = std::string(20, 'f');
  fs.card[p2] = std::string(20, 'c');
  RecordingCloud cloud;
  FakeTarget target = static_target(kAwsTarget);
  FakeStorage storage(fs);
  storage.render_error = RenderError::NoFile;
  Engine e(kRootConfig, target, hash, cloud, storage);
  CHECK(put_step(e, running()).verdict == Verdict::Created);
  CHECK(cloud.sent.back().body == std::string(100, 'f'));
  // The name on both roots counts once.
  CHECK(e.status().queued == 1);
  CHECK(put_step(e, running(2000)).verdict == Verdict::Created);
  CHECK(cloud.sent.back().body == std::string(20, 'c'));
  // A flash file copied to the card between the plan and the read is
  // planned again, with no backoff.
  const std::string p3 = dated(28, 100);
  fs.flash[p3] = std::string(30, 'g');
  storage.planner.changed(p3, 1);
  // The copy back moves it during the first read.
  struct Mover final : StoragePort {
    FakeStorage &inner;
    std::string name;
    explicit Mover(FakeStorage &s, std::string n)
        : inner(s), name(std::move(n)) {}
    std::expected<PlanReply, StorageError>
    plan(std::string_view t, std::uint32_t l, std::int64_t utc,
         bool offer_refused, std::uint32_t wait_from,
         std::string_view first) override {
      return inner.plan(t, l, utc, offer_refused, wait_from, first);
    }
    std::expected<bool, StorageError> load_put(std::string_view own_thing,
                                               SentPut &out) override {
      return inner.load_put(own_thing, out);
    }
    std::expected<void, StorageError> save_put(const SentPut *put) override {
      return inner.save_put(put);
    }
    std::expected<std::size_t, StorageError>
    read(const PlannedObject &o, std::uint64_t off,
         std::span<std::uint8_t> out) override {
      if (inner.fs.flash.contains(name)) {
        inner.fs.card[name] = inner.fs.flash[name];
        inner.fs.flash.erase(name);
        inner.planner.changed(name, 0);
      }
      return inner.read(o, off, out);
    }
    std::expected<void, StorageError> record(const LedgerEntry &x,
                                             std::uint32_t l) override {
      return inner.record(x, l);
    }
    std::expected<std::span<const char>, RenderError>
    render(ObjectKind k, const CollectionContext &c) override {
      return inner.render(k, c);
    }
  };
  Mover mover(storage, p3);
  Engine moved(kRootConfig, target, hash, cloud, mover);
  // The census of the new engine sees p3 on flash.
  auto r = put_step(moved, running(3000));
  CHECK(r.attempted && r.err == ErrClass::None && r.state == State::Uploading &&
        moved.status().err == ErrClass::None);
  r = put_step(moved, running(3001));
  CHECK(r.verdict == Verdict::Exists || r.verdict == Verdict::Created);
  CHECK(cloud.sent.back().body == std::string(30, 'g'));
  CHECK(put_step(moved, running(3002)).state == State::Idle);
  // The same for the Item of a taken file, which is only read.
  const std::string p4 = dated(28, 115);
  const std::string s4 = sidecar_of(p4);
  fs.card[p4] = "h";
  fs.flash[s4] = item_json("2026-10-28T01:15:00Z", "2026-10-28T01:29:50Z");
  CHECK(storage.record({.name = p4, .bytes = 1, .etag = kEtagTaken},
                       storage.fs.ledger));
  storage.planner.changed(p4, 0);
  Mover item(storage, s4);
  Engine last(kRootConfig, target, hash, cloud, item);
  const auto sent = cloud.sent.size();
  CHECK(put_step(last, running(4000)).state == State::Idle);
  CHECK(last.status().err == ErrClass::None && cloud.sent.size() == sent);
  CHECK(fs.card.contains(s4) && storage.entries.back().name == s4 &&
        storage.entries.back().unsent() && storage.entries.back().extent);
}

// Only the own Thing uploads, from any listing, card or flash.
void test_engine_own_thing_only() {
  RefSha256 hash;
  MemFs fs;
  const std::string other =
      replace(dated(25, 100), kThing, "thing=" + std::string(kOtherThingId));
  fs.card[other] = "x";
  fs.card[sidecar_of(other)] =
      item_json("2026-10-25T01:00:00Z", "2026-10-25T01:59:50Z");
  fs.flash[other] = "x";
  fs.card[dated(26, 2300)] = "y";
  RecordingCloud cloud;
  FakeTarget target = static_target(kAwsTarget);
  FakeStorage storage(fs);
  storage.render_error = RenderError::NoFile;
  Engine e(kRootConfig, target, hash, cloud, storage);
  for (int i = 0; i < 50 && e.status().state != State::Idle; ++i)
    (void)e.step(running(1000 + i));
  CHECK(cloud.sent.size() == 1);
  CHECK(cloud.sent[0].path.find(kOtherThingId) == std::string::npos);
}

void test_engine_test_probe() {
  RefSha256 hash;
  MemFs fs;
  const auto run = [&](RecordingCloud &cloud, FakeTarget &target,
                       const Environment &env) {
    FakeStorage storage(fs);
    Engine e(kRootConfig, target, hash, cloud, storage);
    CHECK(e.request_test());
    CHECK(e.status().test.state == TestState::Running);
    CHECK(!e.request_test());
    const auto r = e.step(env);
    CHECK(r.tested && !r.attempted);
    CHECK(e.status().test.state == TestState::Done);
    return e.status().test;
  };
  const std::string create = "/air/_probe/thing=" + std::string(kThingId) +
                             "/create/" + std::string(kBootId) + "-1.json";
  const std::string overwrite = "/air/_probe/thing=" + std::string(kThingId) +
                                "/overwrite/" + std::string(kBootId) +
                                "-1.json";
  {
    // A store that honours If-None-Match.
    RecordingCloud cloud;
    FakeTarget target = static_target(kAwsTarget);
    const TestStatus t = run(cloud, target, running());
    CHECK(t.result == TestResult::Ok && t.err == ErrClass::None);
    CHECK(t.create_only == CreateOnlyResult::Honoured);
    CHECK(t.overwrite == OverwriteResult::Ok);
    CHECK(t.http == 200 && t.at == kNow);
    CHECK(cloud.sent.size() == 4);
    CHECK(replace(cloud.sent[0].path, "%3D", "=") == create &&
          replace(cloud.sent[1].path, "%3D", "=") == create);
    CHECK(replace(cloud.sent[2].path, "%3D", "=") == overwrite &&
          replace(cloud.sent[3].path, "%3D", "=") == overwrite);
    CHECK(cloud.sent[0].header("if-none-match") == "*");
    CHECK(!cloud.sent[2].header("if-none-match"));
    CHECK(cloud.sent[0].body ==
          "{\"probe\":1,\"thing\":\"" + std::string(kThingId) +
              "\",\"fw\":\"opensensor-space-firmware-0.3\",\"utc_s\":" +
              std::to_string(kNow) + "}");
    CHECK(cloud.sent[0].body.size() <= kProbeBodyMax);
    CHECK(cloud.sent[0].header("content-type") == "application/json");
  }
  {
    // A store that ignores the header.
    RecordingCloud cloud;
    cloud.ignore_header = true;
    FakeTarget target = static_target(kAwsTarget);
    const TestStatus t = run(cloud, target, running());
    CHECK(t.result == TestResult::Ok &&
          t.create_only == CreateOnlyResult::Ignored);
  }
  {
    // A store that refuses the header, create_only rejected.
    RecordingCloud cloud;
    cloud.header_status = 501;
    cloud.header_body = "<Error><Code>NotImplemented</Code></Error>";
    FakeTarget target = static_target(kAwsTarget);
    const TestStatus t = run(cloud, target, running());
    CHECK(t.result == TestResult::Failed &&
          t.create_only == CreateOnlyResult::Rejected &&
          t.err == ErrClass::Rejected && t.code.view() == "NotImplemented" &&
          t.http == 501);
    CHECK(cloud.sent.size() == 1);
    // And a 400 the same way.
    RecordingCloud b2;
    b2.header_status = 400;
    b2.header_body = "<Error><Code>InvalidRequest</Code></Error>";
    CHECK(run(b2, target, running()).create_only == CreateOnlyResult::Rejected);
  }
  {
    // create_only off sends no header and says off.
    RecordingCloud cloud;
    FakeTarget target = static_target(kAwsTarget);
    target.t.create_only = CreateOnlyMode::Off;
    const TestStatus t = run(cloud, target, running());
    CHECK(t.result == TestResult::Ok && t.create_only == CreateOnlyResult::Off);
    CHECK(cloud.sent.size() == 3 && !cloud.sent[0].header("if-none-match"));
  }
  {
    // A create only key cannot overwrite the Collection.
    RecordingCloud cloud;
    cloud.deny_overwrite = true;
    FakeTarget target = static_target(kAwsTarget);
    const TestStatus t = run(cloud, target, running());
    CHECK(t.result == TestResult::Failed &&
          t.overwrite == OverwriteResult::Denied && t.err == ErrClass::Auth &&
          t.http == 403);
  }
  {
    // No network, no clock, no target.
    RecordingCloud cloud;
    FakeTarget target = static_target(kAwsTarget);
    Environment env = running();
    env.network_up = false;
    CHECK(run(cloud, target, env).err == ErrClass::Offline);
    env = running();
    env.clock = ClockSource::Rtc;
    const TestStatus t = run(cloud, target, env);
    CHECK(t.err == ErrClass::Clock && t.at == 0);
    target.error = LoadError::NoTarget;
    CHECK(run(cloud, target, running()).err == ErrClass::Config);
    CHECK(cloud.sent.empty());
  }
  // probe_key rules.
  std::array<char, kMaxObjectKey> key{};
  const auto k = probe_key("", kThingId, true, kBootId, 7, key);
  CHECK(k && std::string_view(key.data(), *k) ==
                 "_probe/thing=" + std::string(kThingId) + "/create/" +
                     std::string(kBootId) + "-7.json");
  CHECK(!probe_key("air", kThingId, true, "ABC", 1, key));
  CHECK(!probe_key("air", "", true, kBootId, 1, key));
  CHECK(!probe_key("air", "a/b", true, kBootId, 1, key));
  CHECK(!probe_key("air", kThingId, true, kBootId, 0, key));
}

// The source.coop targets of #336 as the engine and the store see them, a
// shared product with a prefix or one product per Thing without.
struct Hosted {
  RefSha256 hash;
  MemFs fs;
  FakeCloud cloud;
  FakeTarget target;
  FakeStorage storage{fs};
  Engine engine{kRootConfig, target, hash, cloud, storage};
  std::uint64_t mono_ms = 1000;

  explicit Hosted(const Target &t = kSharedTarget) {
    cloud.path_prefix = "/walkthru-earth/" + std::string(t.product) + "/";
    if (!t.prefix.empty())
      cloud.path_prefix += std::string(t.prefix) + "/";
    cloud.pin_signatures = false;
    cloud.allow_overwrite = true;
    cloud.service_account = kHostedServiceAccount;
    target.t = t;
    target.service_account = kHostedServiceAccount;
    target.source_url = kHostedSourceUrl;
    target.host_name = kHostedHostName;
    target.host_url = kHostedHostUrl;
  }

  Environment env() {
    mono_ms += 1000;
    Environment e = running(mono_ms);
    e.owner_provider = "Osu air sensor owner";
    e.owner_url = {};
    return e;
  }
  // Steps until nothing is left to send or the engine cannot go on.
  void settle() {
    for (int i = 0; i < 300; ++i) {
      const State s = engine.step(env()).state;
      if (s != State::Uploading)
        return;
    }
    CHECK(false);
  }
  TestStatus test() {
    CHECK(engine.request_test());
    CHECK(engine.step(env()).tested);
    CHECK(engine.status().test.state == TestState::Done);
    return engine.status().test;
  }
  // The key ended, was revoked or its service account is disabled. The
  // source.coop STS has one answer for all of them.
  void refuse_key() {
    cloud.sts_status = 400;
    cloud.sts_body = std::string(kStsDenied);
  }
  void accept_key() {
    cloud.sts_status = 200;
    cloud.sts_body = std::string(kStsOk);
  }
};

void test_engine_hosted_upload(const Target &where) {
  Hosted h(where);
  const std::string p = dated(26, 2300);
  const std::string item = sidecar_of(p);
  h.fs.card[p] = std::string(100, 'a');
  h.fs.card[item] = item_json("2026-10-26T23:00:00Z", "2026-10-26T23:14:50Z");
  h.settle();
  CHECK(h.engine.status().state == State::Idle);
  CHECK(h.engine.status().collection == CollectionState::Ok);
  // Every object is under thing=<uuid>/ below the product and the prefix. Only
  // the data goes with the create only header.
  const std::string root =
      h.cloud.path_prefix + "thing%3D" + std::string(kThingId) + "/";
  CHECK(h.cloud.puts == (std::vector<std::pair<std::string, bool>>{
                            {h.cloud.path_prefix + encoded(p), true},
                            {h.cloud.path_prefix + encoded(item), true},
                            {root + "README.md", false},
                            {root + "AGENTS.md", false},
                            {root + "collection.json", false}}));
  CHECK(h.cloud.puts[0].first ==
        root + "year%3D2026/month%3D10/day%3D26/data_2300.parquet");
  CHECK(h.cloud.sts_calls == 1);
  // The Collection is a mirror, the host and its via link reach the builder.
  CHECK(h.storage.host_name == kHostedHostName &&
        h.storage.host_url == kHostedHostUrl &&
        h.storage.source_url == kHostedSourceUrl);

  // Without up.source_url the data goes up and the Collection waits.
  Hosted bare(where);
  bare.target.source_url.clear();
  bare.fs.card[p] = "x";
  bare.settle();
  CHECK(bare.engine.status().collection == CollectionState::NoSourceUrl);
  CHECK(bare.cloud.puts.size() == 1 && bare.storage.rendered.empty());
}

// The key of a hosted Thing ends after one year (#336).
void test_engine_hosted_key_ends(bool new_key) {
  Hosted h;
  const std::string first = dated(26, 2300);
  h.fs.card[first] = "a";
  h.settle();
  CHECK(h.engine.status().state == State::Idle && h.engine.status().done == 4);
  const std::size_t puts = h.cloud.puts.size();

  // The session of the old key ran out and the key is refused.
  h.engine.park();
  h.refuse_key();
  const std::string second = dated(27, 830), third = dated(27, 845);
  h.fs.card[second] = "b";
  h.fs.card[third] = "c";
  h.storage.planner.changed(second, 1);
  h.storage.planner.changed(third, 1);
  h.settle();
  const Status &s = h.engine.status();
  CHECK(s.state == State::Stopped && s.err == ErrClass::Auth &&
        s.code.view() == "InvalidIdentityToken" && s.http == 400);
  // Ten weeks of steps send nothing more.
  for (int i = 0; i < 1700; ++i) {
    h.mono_ms += 3600000;
    CHECK(h.engine.step(h.env()).state == State::Stopped);
  }
  CHECK(h.cloud.sts_calls == 2 && h.cloud.puts.size() == puts);
  CHECK(!h.engine.has_credentials());

  // A new key is a new commit. The files that waited go up, the first one
  // does not go again, and the Collection follows. The same key with a later
  // end has no new commit, up.retry does the same.
  h.accept_key();
  if (new_key)
    ++h.target.gen;
  else
    h.engine.request_retry();
  h.settle();
  CHECK(s.state == State::Idle && s.err == ErrClass::None && s.queued == 0 &&
        s.taken == 0);
  CHECK(h.cloud.puts.size() == puts + 5);
  CHECK(h.cloud.puts[puts].first == h.cloud.path_prefix + encoded(second) &&
        h.cloud.puts[puts + 1].first == h.cloud.path_prefix + encoded(third) &&
        h.cloud.puts.back().first.ends_with("/collection.json"));
}

// A file sent twice (#336). The bucket keeps the first object each time.
void test_engine_hosted_sent_again() {
  const std::string p = dated(26, 2300);
  {
    // The reply got lost. The board knows its own PUT and counts it.
    Hosted h;
    h.fs.card[p] = "a";
    h.cloud.lose_reply = true;
    h.settle();
    CHECK(h.engine.status().state == State::Backoff);
    h.mono_ms += 3600000;
    h.settle();
    CHECK(h.engine.status().state == State::Idle);
    CHECK(h.engine.status().taken == 0 && h.engine.status().queued == 0);
    CHECK(h.cloud.puts[0] == h.cloud.puts[1] && h.cloud.puts[0].second);
    CHECK(h.fs.ledger_of(p).find(" taken ") == std::string::npos);
  }
  {
    // The card with the ledger was replaced. The name is taken, the object in
    // the store stays and the board goes on.
    Hosted h;
    const std::string where = h.cloud.path_prefix + encoded(p);
    h.cloud.objects[where] = "first";
    h.fs.card[p] = "second";
    h.settle();
    CHECK(h.engine.status().state == State::Idle);
    CHECK(h.engine.status().taken == 1 && h.engine.status().queued == 0 &&
          h.engine.status().err == ErrClass::None);
    CHECK(h.cloud.objects[where] == "first");
    CHECK(h.fs.ledger_of(p).find(" taken ") != std::string::npos);
  }
}

void test_engine_hosted_test_probe(const Target &where) {
  const std::string dir = "_probe/thing%3D" + std::string(kThingId) + "/";
  {
    Hosted h(where);
    const TestStatus t = h.test();
    CHECK(t.result == TestResult::Ok && t.err == ErrClass::None &&
          t.create_only == CreateOnlyResult::Honoured &&
          t.overwrite == OverwriteResult::Ok);
    // Beside thing=<uuid>/ and never below it.
    const std::string name = std::string(kBootId) + "-1.json";
    const std::string create = h.cloud.path_prefix + dir + "create/" + name;
    const std::string over = h.cloud.path_prefix + dir + "overwrite/" + name;
    CHECK(h.cloud.puts ==
          (std::vector<std::pair<std::string, bool>>{
              {create, true}, {create, true}, {over, false}, {over, false}}));
    // All a probe says, the UUID, the firmware and the time of the test.
    CHECK(h.cloud.objects[create] ==
          "{\"probe\":1,\"thing\":\"" + std::string(kThingId) +
              "\",\"fw\":\"opensensor-space-firmware-0.3\",\"utc_s\":" +
              std::to_string(kNow) + "}");
  }
  {
    // A refused key is no word about the create only header.
    Hosted h(where);
    h.refuse_key();
    const TestStatus t = h.test();
    CHECK(t.result == TestResult::Failed && t.err == ErrClass::Auth &&
          t.create_only == CreateOnlyResult::Untested &&
          t.overwrite == OverwriteResult::Untested && t.http == 400 &&
          t.code.view() == "InvalidIdentityToken");
    CHECK(h.cloud.puts.empty());
    // Neither is a session that never came.
    h.accept_key();
    h.cloud.fail_transport = TransportError::Timeout;
    const TestStatus lost = h.test();
    CHECK(lost.err == ErrClass::Timeout &&
          lost.create_only == CreateOnlyResult::Untested);
  }
  // Nor is a session refused twice in a row, at the first create probe or at
  // the second.
  for (const int after : {0, 1}) {
    Hosted h(where);
    h.cloud.put_status = 400;
    h.cloud.put_status_after = after;
    h.cloud.put_body = "<Error><Code>ExpiredToken</Code></Error>";
    const TestStatus t = h.test();
    CHECK(h.cloud.put_calls == after + 2);
    CHECK(t.err == ErrClass::Sts &&
          t.create_only == CreateOnlyResult::Untested);
    // A store that does refuse the header still says so.
    h.cloud.put_body = "<Error><Code>InvalidRequest</Code></Error>";
    const TestStatus refused = h.test();
    CHECK(refused.err == ErrClass::Rejected &&
          refused.create_only == CreateOnlyResult::Rejected);
  }
}

// What the test says about the create only header when a store answers a create
// probe with an error, for every kind of target, at the first probe and at the
// second (#336). A refused header is always named, and nothing else reads as
// one.
void test_engine_test_refusals() {
  struct Case {
    int status;
    std::string_view code;
    ErrClass err;
  };
  constexpr std::array<Case, 9> kCases = {{
      {400, "", ErrClass::Rejected},
      {400, "InvalidRequest", ErrClass::Rejected},
      {501, "", ErrClass::Rejected},
      {501, "NotImplemented", ErrClass::Rejected},
      {400, "AuthorizationHeaderMalformed", ErrClass::Region},
      {400, "ExpiredToken", ErrClass::Auth},
      {400, "SlowDown", ErrClass::Throttled},
      {400, "BadDigest", ErrClass::Io},
      {503, "", ErrClass::Server},
  }};
  const auto body = [](std::string_view code) {
    return code.empty()
               ? std::string()
               : "<Error><Code>" + std::string(code) + "</Code></Error>";
  };
  const auto check = [](const TestStatus &t, const Case &c, ErrClass err) {
    CHECK(t.result == TestResult::Failed && t.err == err &&
          t.http == c.status && t.code.view() == c.code);
    CHECK(t.create_only == (err == ErrClass::Rejected
                                ? CreateOnlyResult::Rejected
                                : CreateOnlyResult::Untested));
  };
  const std::string denied = body("AccessDenied");
  for (const Case &c : kCases) {
    for (const int after : {0, 1}) {
      for (const Target &where :
           {kAwsTarget, kGcsTarget, kGatewayTarget, kAzureTarget}) {
        RefSha256 hash;
        MemFs fs;
        RecordingCloud cloud;
        cloud.header_status = c.status;
        cloud.header_body = body(c.code);
        cloud.header_status_after = after;
        FakeTarget target = static_target(where);
        if (where.kind == TargetKind::AzureSas) {
          target.key_id.clear();
          target.secret.clear();
          target.sas = std::string(kSas);
        }
        FakeStorage storage(fs);
        Engine e(kRootConfig, target, hash, cloud, storage);
        CHECK(e.request_test() && e.step(running()).tested);
        CHECK(cloud.sent.size() == static_cast<std::size_t>(after) + 1);
        check(e.status().test, c, c.err);
        // A probe that got no reply says nothing, whatever came before it.
        cloud.header_status = 0;
        cloud.objects.clear();
        cloud.fail_next = TransportFailure{TransportError::Timeout};
        CHECK(e.request_test() && e.step(running(2000)).tested);
        const TestStatus &lost = e.status().test;
        CHECK(lost.err == ErrClass::Timeout && lost.code.view().empty() &&
              lost.create_only == CreateOnlyResult::Untested);
      }
      if (c.code == "ExpiredToken")
        continue; // source.coop takes a new session, below
      Hosted h;
      h.cloud.put_status = c.status;
      h.cloud.put_status_after = after;
      h.cloud.put_body = body(c.code);
      check(h.test(), c, c.err);
      CHECK(h.cloud.put_calls == after + 1);
      // The same answer to the PUT that follows a new session.
      Hosted again;
      again.cloud.put_status = 400;
      again.cloud.put_status_after = after;
      again.cloud.put_body = body("ExpiredToken");
      again.cloud.before_sts = [&] {
        if (again.cloud.sts_calls == 2) {
          again.cloud.put_status = c.status;
          again.cloud.put_body = body(c.code);
        }
      };
      check(again.test(), c, c.err);
      CHECK(again.cloud.put_calls == after + 2 && again.cloud.sts_calls == 2);
    }
  }
  // The session ends at the overwrite probe and the key is refused with a 403.
  // The store never judged the overwrite.
  Hosted h;
  h.cloud.put_status = 400;
  h.cloud.put_status_after = 2;
  h.cloud.put_body = body("ExpiredToken");
  h.cloud.before_sts = [&] {
    if (h.cloud.sts_calls == 2) {
      h.cloud.sts_status = 403;
      h.cloud.sts_body = denied;
    }
  };
  const TestStatus t = h.test();
  CHECK(t.result == TestResult::Failed && t.err == ErrClass::Auth &&
        t.http == 403 && t.create_only == CreateOnlyResult::Honoured &&
        t.overwrite == OverwriteResult::Untested);
}

// What the test says about the overwrite when the store refuses that probe, for
// every kind of target, at the first one and at the second (#336). A 401 or 403
// of the store is `denied`. Nothing else is, and no reply least of all.
void test_engine_test_overwrite_refusals() {
  struct Case {
    int status;
    std::string_view code;
    ErrClass err;
  };
  constexpr std::array<Case, 7> kCases = {{
      {401, "", ErrClass::Auth},
      {401, "Unauthorized", ErrClass::Auth},
      {403, "", ErrClass::Auth},
      {403, "AccessDenied", ErrClass::Auth},
      {400, "InvalidRequest", ErrClass::Rejected},
      {404, "NoSuchBucket", ErrClass::NotFound},
      {503, "", ErrClass::Server},
  }};
  const auto body = [](std::string_view code) {
    return code.empty()
               ? std::string()
               : "<Error><Code>" + std::string(code) + "</Code></Error>";
  };
  const auto check = [](const TestStatus &t, const Case &c) {
    CHECK(t.result == TestResult::Failed && t.err == c.err &&
          t.http == c.status && t.code.view() == c.code &&
          t.create_only == CreateOnlyResult::Honoured);
    CHECK(t.overwrite == (c.err == ErrClass::Auth ? OverwriteResult::Denied
                                                  : OverwriteResult::Untested));
  };
  const auto untested = [](const TestStatus &t, ErrClass err) {
    CHECK(t.result == TestResult::Failed && t.err == err &&
          t.code.view().empty() &&
          t.create_only == CreateOnlyResult::Honoured &&
          t.overwrite == OverwriteResult::Untested);
  };
  for (const int after : {0, 1}) {
    for (const Case &c : kCases) {
      for (const Target &where :
           {kAwsTarget, kGcsTarget, kGatewayTarget, kAzureTarget}) {
        RefSha256 hash;
        MemFs fs;
        RecordingCloud cloud;
        cloud.plain_status = c.status;
        cloud.plain_body = body(c.code);
        cloud.plain_after = after;
        FakeTarget target = static_target(where);
        if (where.kind == TargetKind::AzureSas) {
          target.key_id.clear();
          target.secret.clear();
          target.sas = std::string(kSas);
        }
        FakeStorage storage(fs);
        Engine e(kRootConfig, target, hash, cloud, storage);
        CHECK(e.request_test() && e.step(running()).tested);
        CHECK(cloud.sent.size() == static_cast<std::size_t>(after) + 3);
        check(e.status().test, c);
        // The next test loses the same probe.
        cloud.plain_lost = true;
        cloud.plain_after = after;
        CHECK(e.request_test() && e.step(running(2000)).tested);
        CHECK(cloud.sent.size() == 2 * (static_cast<std::size_t>(after) + 3));
        untested(e.status().test, ErrClass::Timeout);
      }
      Hosted h;
      h.cloud.put_status = c.status;
      h.cloud.put_status_after = after + 2;
      h.cloud.put_body = body(c.code);
      check(h.test(), c);
      CHECK(h.cloud.put_calls == after + 3);
      // The same answer to the PUT that follows a new session.
      Hosted again;
      again.cloud.put_status = 400;
      again.cloud.put_status_after = after + 2;
      again.cloud.put_body = body("ExpiredToken");
      again.cloud.before_sts = [&] {
        if (again.cloud.sts_calls == 2) {
          again.cloud.put_status = c.status;
          again.cloud.put_body = body(c.code);
        }
      };
      check(again.test(), c);
      CHECK(again.cloud.put_calls == after + 4 && again.cloud.sts_calls == 2);
    }
    // source.coop loses the probe.
    Hosted lost;
    lost.cloud.put_lost = true;
    lost.cloud.put_status_after = after + 2;
    untested(lost.test(), ErrClass::Timeout);
    CHECK(lost.cloud.put_calls == after + 3);
    // An ended session can be a 403 too. The new one is refused as well, or its
    // request is lost, or the PUT after it is.
    for (const int broken : {0, 1, 2}) {
      Hosted ended;
      ended.cloud.put_status = 403;
      ended.cloud.put_status_after = after + 2;
      ended.cloud.put_body = body("ExpiredToken");
      ended.cloud.before_sts = [&] {
        if (ended.cloud.sts_calls == 2 && broken == 1)
          ended.cloud.fail_transport = TransportError::Timeout;
        ended.cloud.put_lost = ended.cloud.sts_calls == 2 && broken == 2;
      };
      untested(ended.test(), broken == 0 ? ErrClass::Sts : ErrClass::Timeout);
      CHECK(ended.cloud.sts_calls == 2 &&
            ended.cloud.put_calls == after + (broken == 1 ? 3 : 4));
    }
  }
}

// Every request a gateway for a shared product would get (#336, option C2).
void test_engine_gateway_requests() {
  RefSha256 hash;
  MemFs fs;
  const std::string p = dated(26, 2300);
  const std::string item = sidecar_of(p);
  fs.card[p] = std::string(100, 'a');
  fs.card[item] = item_json("2026-10-26T23:00:00Z", "2026-10-26T23:14:50Z");
  RecordingCloud cloud;
  FakeTarget target = static_target(kGatewayTarget);
  FakeStorage storage(fs);
  Engine e(kRootConfig, target, hash, cloud, storage);
  CHECK(e.request_test());
  for (int i = 0; i < 50 && e.status().state != State::Idle; ++i)
    (void)e.step(running(1000 + i));
  CHECK(e.status().test.result == TestResult::Ok);
  // Four probes, the Parquet, the Item and the three Collection files.
  CHECK(cloud.sent.size() == 9);
  const std::string base = "/walkthru-earth/opensensor-space/dev/";
  const std::string own = "thing%3D" + std::string(kThingId) + "/";
  for (std::size_t i = 0; i < cloud.sent.size(); ++i) {
    const auto &r = cloud.sent[i];
    CHECK(r.method == "PUT" && r.scheme == Scheme::Https && r.port == 0 &&
          r.host == "upload.example.org" && r.query.empty());
    // A rule of thing=<uuid>/ alone would refuse every test.
    CHECK(r.path.starts_with(base + (i < 4 ? "_probe/" : "") + own));
    CHECK(r.header("if-none-match").has_value() == (i < 2 || i == 4 || i == 5));
    // The hash of the whole body is signed, never UNSIGNED-PAYLOAD and never a
    // chunked signature, and there is no session token.
    RefSha256 body;
    Digest digest{};
    HexDigest hex{};
    body.begin();
    body.update(std::span(reinterpret_cast<const std::uint8_t *>(r.body.data()),
                          r.body.size()));
    CHECK(body.finish(digest));
    to_hex(digest, hex);
    CHECK(r.header("x-amz-content-sha256") ==
          std::string(hex.data(), hex.size()));
    CHECK(!r.header("x-amz-security-token"));
    const std::string auth = r.header("authorization").value_or("");
    CHECK(auth.starts_with(
        "AWS4-HMAC-SHA256 Credential=" + std::string(kStaticKeyId) +
        "/20261027/us-west-2/s3/aws4_request, "
        "SignedHeaders="));
    // Each header that goes out is signed, and host.
    for (const auto &[name, value] : r.headers)
      CHECK(name == "authorization" || auth.find(name) != std::string::npos);
    CHECK(auth.find(";host;") != std::string::npos);
  }
}

// The classes that can come with an error code of the store. The others are
// found before a request goes out or when no answer came.
bool answered(ErrClass err) {
  using enum ErrClass;
  switch (err) {
  case None:
  case Config:
  case Expired:
  case HttpRefused:
  case Dns:
  case Connect:
  case Tls:
  case Offline:
  case Clock:
    return false;
  default:
    return true;
  }
}

// Page 11 JSON, the reply classes and the worst case size.
void test_status() {
  Status s;
  std::array<char, kStatusJsonMax> out{};
  auto n = format_status_json(s, out);
  CHECK(n.has_value());
  CHECK(std::string_view(out.data(), *n) ==
        "{\"up\":{\"state\":\"off\",\"collection\":\"no_target\",\"err\":null,"
        "\"code\":\"\",\"http\":null,\"retry_s\":null,\"queued\":null,"
        "\"done\":0,\"taken\":null,\"refused\":null,\"kib\":0,"
        "\"last_ok\":null,\"last_err\":null,\"test\":{"
        "\"state\":\"idle\",\"result\":\"untested\",\"create_only\":"
        "\"untested\",\"overwrite\":\"untested\",\"err\":null,\"code\":\"\","
        "\"http\":null,\"at\":null}}}");
  // The contract example.
  s.state = State::Uploading;
  s.collection = CollectionState::Ok;
  s.http = 201;
  s.queued = 12;
  s.done = 40;
  s.taken = 2;
  s.refused = 1;
  s.kib = 610;
  s.last_ok = 1797465600;
  s.test = {.state = TestState::Done,
            .result = TestResult::Ok,
            .create_only = CreateOnlyResult::Honoured,
            .overwrite = OverwriteResult::Ok,
            .http = 200,
            .at = 1797465000};
  n = format_status_json(s, out);
  CHECK(n &&
        std::string_view(out.data(), *n) ==
            "{\"up\":{\"state\":\"uploading\",\"collection\":\"ok\","
            "\"err\":null,\"code\":\"\",\"http\":201,\"retry_s\":null,"
            "\"queued\":12,\"done\":40,\"taken\":2,\"refused\":1,"
            "\"kib\":610,\"last_ok\":1797465600,"
            "\"last_err\":null,\"test\":{\"state\":\"done\",\"result\":"
            "\"ok\",\"create_only\":\"honoured\",\"overwrite\":\"ok\","
            "\"err\":null,\"code\":\"\",\"http\":200,\"at\":1797465000}}}");
  // The longest page fits kStatusJsonMax and a GET_CONFIG page. A class with no
  // answer of the store has no `code`, test_engine_code_is_of_this_error() pins
  // it, and a test that is not done has only its first values.
  static_assert(kStatusJsonMax == 480);
  Status w;
  w.collection = CollectionState::NoSourceUrl;
  w.http = 599;
  w.retry_s = 3600;
  w.queued = UINT32_MAX - 1;
  w.done = UINT32_MAX;
  w.taken = UINT32_MAX - 1;
  w.refused = UINT32_MAX - 1;
  w.kib = UINT32_MAX;
  w.last_ok = 4102444799;
  w.last_err = 4102444799;
  w.wait_until = 4102444799;
  std::size_t longest = 0;
  const auto measure = [&] {
    const auto size = format_status_json(w, out);
    CHECK(size.has_value());
    longest = std::max(longest, *size);
  };
  for (int st = 0; st <= static_cast<int>(State::Idle); ++st)
    for (int err = 0; err <= static_cast<int>(ErrClass::Io); ++err)
      for (int test = 0; test <= static_cast<int>(ErrClass::Clock); ++test)
        for (const TestState ts :
             {TestState::Idle, TestState::Running, TestState::Done}) {
          w.state = static_cast<State>(st);
          w.err = static_cast<ErrClass>(err);
          w.code.set(answered(w.err) ? std::string(40, 'A') : std::string());
          w.test = {.state = ts};
          if (ts == TestState::Done) {
            w.test = {.state = ts,
                      .result = TestResult::Failed,
                      .create_only = CreateOnlyResult::Honoured,
                      .err = static_cast<ErrClass>(test),
                      .http = 599,
                      .at = 4102444799};
            w.test.code.set(answered(w.test.err) ? std::string(40, 'B')
                                                 : std::string());
          }
          measure();
        }
  CHECK(longest == 477);
  // Files that wait for the store show until when, and only where no error and
  // no other state needs the room.
  for (int st = 0; st <= static_cast<int>(State::Idle); ++st)
    for (const ErrClass err : {ErrClass::None, ErrClass::Io})
      for (const std::int64_t until :
           {std::int64_t{0}, std::int64_t{1793232000}}) {
        Status x;
        x.state = static_cast<State>(st);
        x.err = err;
        x.queued = 4;
        x.wait_until = until;
        const auto size = format_status_json(x, out);
        CHECK(size.has_value());
        const std::string_view page(out.data(), *size);
        const bool shown =
            until != 0 && err == ErrClass::None &&
            (x.state == State::Uploading || x.state == State::Idle);
        CHECK(page.contains(
                  "\"queued\":4,\"wait_until\":1793232000,\"done\"") == shown);
        CHECK(page.contains("wait_until") == shown);
        for (const std::uint32_t none : {0U, kQueuedUnknown}) {
          x.queued = none;
          const auto n = format_status_json(x, out);
          CHECK(n.has_value());
          CHECK(!std::string_view(out.data(), *n).contains("wait_until"));
        }
      }
  // A code outside [A-Za-z0-9.] or over 40 bytes is dropped.
  ErrCode c;
  c.set("Access\"Denied");
  CHECK(c.view().empty());
  c.set(std::string(41, 'A'));
  CHECK(c.view().empty());
  c.set("x.Y9");
  CHECK(c.view() == "x.Y9");
  // Every class has its contract name, and only the stop ones stop.
  const std::array<std::pair<ErrClass, std::string_view>, 19> names = {{
      {ErrClass::Config, "config"},
      {ErrClass::Auth, "auth"},
      {ErrClass::Expired, "expired"},
      {ErrClass::NotFound, "not_found"},
      {ErrClass::Region, "region"},
      {ErrClass::Rejected, "rejected"},
      {ErrClass::HttpRefused, "http_refused"},
      {ErrClass::Skew, "skew"},
      {ErrClass::Conflict, "conflict"},
      {ErrClass::Throttled, "throttled"},
      {ErrClass::Server, "server"},
      {ErrClass::Sts, "sts"},
      {ErrClass::Dns, "dns"},
      {ErrClass::Connect, "connect"},
      {ErrClass::Tls, "tls"},
      {ErrClass::Timeout, "timeout"},
      {ErrClass::Io, "io"},
      {ErrClass::Offline, "offline"},
      {ErrClass::Clock, "clock"},
  }};
  for (std::size_t i = 0; i < names.size(); ++i) {
    CHECK(err_name(names[i].first) == names[i].second);
    CHECK(stops(names[i].first) == (i < 7));
  }
  for (const auto [state, name] :
       std::array<std::pair<State, std::string_view>, 9>{{
           {State::Off, "off"},
           {State::NoTarget, "no_target"},
           {State::WaitNetwork, "wait_network"},
           {State::WaitClock, "wait_clock"},
           {State::WaitStorage, "wait_storage"},
           {State::Backoff, "backoff"},
           {State::Stopped, "stopped"},
           {State::Uploading, "uploading"},
           {State::Idle, "idle"},
       }})
    CHECK(state_name(state) == name);

  using enum TargetKind;
  struct Case {
    TargetKind kind;
    int status;
    std::string_view code;
    bool header;
    Verdict verdict;
    ErrClass err;
  };
  const Case cases[] = {
      {S3, 200, "", true, Verdict::Created, ErrClass::None},
      {AzureSas, 201, "", true, Verdict::Created, ErrClass::None},
      {S3, 412, "PreconditionFailed", true, Verdict::Exists, ErrClass::None},
      {S3, 412, "PreconditionFailed", false, Verdict::Failed,
       ErrClass::Rejected},
      {AzureSas, 409, "BlobAlreadyExists", true, Verdict::Exists,
       ErrClass::None},
      {S3, 409, "BlobAlreadyExists", true, Verdict::Failed, ErrClass::Rejected},
      {S3, 409, "ConditionalRequestConflict", true, Verdict::Failed,
       ErrClass::Conflict},
      {S3, 403, "RequestTimeTooSkewed", true, Verdict::Failed, ErrClass::Skew},
      {S3, 503, "SlowDown", true, Verdict::Failed, ErrClass::Throttled},
      {S3, 429, "", true, Verdict::Failed, ErrClass::Throttled},
      {AzureSas, 503, "ServerBusy", true, Verdict::Failed, ErrClass::Throttled},
      {SourceCoop, 400, "ExpiredToken", true, Verdict::Refresh, ErrClass::None},
      {S3, 400, "ExpiredToken", true, Verdict::Failed, ErrClass::Auth},
      {S3, 403, "AccessDenied", true, Verdict::Failed, ErrClass::Auth},
      {AzureSas, 403, "AuthorizationPermissionMismatch", true, Verdict::Failed,
       ErrClass::Auth},
      {S3, 401, "", true, Verdict::Failed, ErrClass::Auth},
      {S3, 404, "NoSuchBucket", true, Verdict::Failed, ErrClass::NotFound},
      {AzureSas, 404, "ContainerNotFound", true, Verdict::Failed,
       ErrClass::NotFound},
      {S3, 404, "", true, Verdict::Failed, ErrClass::NotFound},
      {S3, 301, "", true, Verdict::Failed, ErrClass::Region},
      {S3, 400, "AuthorizationHeaderMalformed", true, Verdict::Failed,
       ErrClass::Region},
      {S3, 501, "NotImplemented", true, Verdict::Failed, ErrClass::Rejected},
      {S3, 400, "InvalidRequest", true, Verdict::Failed, ErrClass::Rejected},
      {S3, 400, "BadDigest", true, Verdict::Failed, ErrClass::Io},
      {S3, 400, "XAmzContentSHA256Mismatch", true, Verdict::Failed,
       ErrClass::Io},
      {AzureSas, 400, "Md5Mismatch", true, Verdict::Failed, ErrClass::Io},
      {S3, 400, "InvalidDigest", true, Verdict::Failed, ErrClass::Rejected},
      {AzureSas, 400, "InvalidMd5", true, Verdict::Failed, ErrClass::Rejected},
      {S3, 408, "", true, Verdict::Failed, ErrClass::Timeout},
      {S3, 500, "InternalError", true, Verdict::Failed, ErrClass::Server},
      {S3, 502, "", true, Verdict::Failed, ErrClass::Server},
  };
  for (const Case &c : cases) {
    const Reply r = classify_reply(c.kind, c.status, c.code, c.header);
    CHECK(r.verdict == c.verdict && r.err == c.err);
  }
  CHECK(classify_sts(400, "InvalidIdentityToken") == ErrClass::Auth);
  CHECK(classify_sts(403, "") == ErrClass::Auth);
  CHECK(classify_sts(429, "") == ErrClass::Throttled);
  CHECK(classify_sts(408, "") == ErrClass::Sts);
  CHECK(classify_sts(500, "") == ErrClass::Sts);
  CHECK(transport_err(TransportError::Dns) == ErrClass::Dns);
  CHECK(transport_err(TransportError::Tls) == ErrClass::Tls);
  CHECK(transport_err(TransportError::Timeout) == ErrClass::Timeout);
  CHECK(transport_err(TransportError::Body) == ErrClass::Io);
  CHECK(transport_err(TransportError::Connect) == ErrClass::Connect);
}

std::expected<ItemExtent, ExtentError> scan_in(std::string_view json,
                                               std::size_t chunk) {
  ExtentScan scan;
  for (std::size_t at = 0; at < json.size(); at += chunk) {
    const auto part = json.substr(at, chunk);
    scan.feed(std::span(reinterpret_cast<const std::uint8_t *>(part.data()),
                        part.size()));
  }
  return scan.finish();
}

void test_extent() {
  CHECK(parse_item_time("2026-10-26T23:00:00Z") == 1793055600LL * 1000000);
  CHECK(parse_item_time("2026-10-26T23:00:00.5Z") ==
        1793055600LL * 1000000 + 500000);
  CHECK(parse_item_time("2026-10-26T23:00:00.000001Z") ==
        1793055600LL * 1000000 + 1);
  CHECK(parse_item_time("1970-01-01T00:00:00Z") == 0);
  for (const std::string_view bad :
       {"2026-10-26T23:00:00", "2026-10-26 23:00:00Z", "2026-02-30T00:00:00Z",
        "2026-13-01T00:00:00Z", "2026-10-26T24:00:00Z", "1969-12-31T23:59:59Z",
        "2026-10-26T23:00:00.Z", "2026-10-26T23:00:00.1234567Z",
        "2026-10-26T23:00:00+00:00", ""})
    CHECK(!parse_item_time(bad));
  const std::string item =
      item_json("2026-10-26T23:00:00Z", "2026-10-26T23:59:50Z");
  // Any chunking gives the same extent, a nested "bbox" is not the Item's.
  for (const std::size_t chunk : {1UL, 3UL, 7UL, 4096UL}) {
    const auto x = scan_in(item, chunk);
    CHECK(x && x->bbox == (std::array{31.2, 30.0, 31.25, 30.05}) &&
          x->start_us == 1793055600LL * 1000000 &&
          x->end_us == 1793059190LL * 1000000);
  }
  // An antimeridian box is kept, a box out of range or upside down is not.
  CHECK(scan_in(replace(item, "31.2,30.0,31.25", "179.5,30.0,-179.5"), 64));
  CHECK(!scan_in(replace(item, "31.2,30.0", "181,30.0"), 64));
  CHECK(!scan_in(replace(item, "30.0,31.25,30.05", "30.5,31.25,30.05"), 64));
  // End before start, a missing field, a duplicate or broken JSON.
  CHECK(
      !scan_in(item_json("2026-10-26T23:00:00Z", "2026-10-26T22:00:00Z"), 64));
  CHECK(!scan_in(replace(item, "\"start_datetime\"", "\"x\""), 64));
  CHECK(!scan_in(replace(item, "\"bbox\":[31.2,30.0,31.25,30.05],", ""), 64));
  CHECK(
      !scan_in(replace(item, "\"geometry\"", "\"bbox\":[1,2,3,4],\"g\""), 64));
  CHECK(!scan_in(item.substr(0, item.size() - 1), 64));
  CHECK(!scan_in("[]", 64));

  // Ledger lines carry the extent on sidecars only, and parse back exactly.
  const std::string side = sidecar_of(dated(26, 2300));
  const ItemExtent x{.start_us = 1793055600LL * 1000000,
                     .end_us = 1793059190LL * 1000000 + 1,
                     .bbox = {-179.99999999999997, -90, 180, 0.1}};
  std::array<char, kLedgerLineMax> line{};
  auto n = format_ledger_line(
      {.name = side, .bytes = 9, .crc32 = 0xdeadbeef, .etag = "-", .extent = x},
      line);
  CHECK(n.has_value());
  const auto back = parse_ledger_line(std::string_view(line.data(), *n - 1));
  CHECK(back && back->name == side && back->extent &&
        back->extent->start_us == x.start_us &&
        back->extent->end_us == x.end_us && back->extent->bbox == x.bbox);
  CHECK(
      std::string_view(line.data(), *n)
          .find(
              " 1793055600000000 1793059190000001 -179.99999999999997 -90 180 "
              "0.1 ") != std::string_view::npos);
  n = format_ledger_line(
      {.name = dated(26, 2300), .bytes = 9, .etag = "-", .extent = x}, line);
  CHECK(!n && n.error() == LedgerError::BadExtent);
  ItemExtent upside = x;
  upside.bbox = {0, 10, 1, 5};
  n = format_ledger_line(
      {.name = side, .bytes = 9, .etag = "-", .extent = upside}, line);
  CHECK(!n && n.error() == LedgerError::BadExtent);
}

// The mobility an Item names, and what is no answer to it.
void test_item_mobility() {
  const std::string item =
      item_json("2026-10-26T23:00:00Z", "2026-10-26T23:14:50Z");
  const auto with = [&](std::string_view member) {
    return replace(item, "\"datetime\":null", member);
  };
  const auto scan = [](const std::string &json, std::size_t chunk) {
    ExtentScan s;
    const auto bytes = std::span(
        reinterpret_cast<const std::uint8_t *>(json.data()), json.size());
    for (std::size_t at = 0; at < bytes.size(); at += chunk)
      s.feed(bytes.subspan(at, std::min(chunk, bytes.size() - at)));
    // The extent reads the same whatever the Item says here.
    CHECK(s.finish().has_value());
    return s.mobility();
  };
  for (const std::size_t chunk : {1UL, 7UL, 4096UL}) {
    CHECK(scan(with("\"opensensor:mobility\":\"moving\""), chunk) ==
          ItemMobility::Moving);
    CHECK(scan(with("\"opensensor:mobility\":\"fixed\""), chunk) ==
          ItemMobility::Fixed);
    CHECK(!scan(item, chunk));
  }
  for (const std::string_view other :
       {"\"opensensor:mobility\":\"parked\"", "\"opensensor:mobility\":null",
        "\"x\":\"moving\"", "\"opensensor:mobility\":\"mov\\u0069ng\"",
        "\"opensensor:mobility\":{\"a\":\"moving\"}",
        "\"x\":{\"opensensor:mobility\":\"moving\"}"}) {
    CHECK(!scan(with(other), 5));
  }
  CHECK(!scan(
      replace(item, "\"geometry\":null", "\"opensensor:mobility\":\"moving\""),
      5));
}

// The planner alone. Census counts, day walking and the flash root.
void test_planner() {
  MemFs fs;
  std::vector<Candidate> c(kMaxDayFiles);
  std::vector<Source> s(kMaxDayFiles);
  std::vector<char> names(kDayNameBytes);
  std::vector<char> ledger(kDayLedgerBytes);
  std::vector<std::string_view> rec(kMaxDayFiles);
  std::vector<std::uint8_t> taken(kMaxDayFiles);
  Planner p({.candidates = c,
             .sources = s,
             .names = names,
             .ledger = ledger,
             .recorded = rec,
             .taken = taken});
  // Nothing at all. The census ends at once with 0.
  auto r = p.plan(fs, kThingId, kLedger, kNow);
  CHECK(r && !r->next && r->more && r->queued == 0);
  r = p.plan(fs, kThingId, kLedger, kNow);
  CHECK(r && !r->next && !r->more && r->queued == 0);
  // Days across a year boundary, on both roots.
  const std::string a =
      replace(dated(31, 2300), "month=10/day=31", "month=12/day=31");
  const std::string b = replace(
      replace(dated(1, 100), "year=2026", "year=2027"), "month=10", "month=01");
  fs.card[a] = "a";
  fs.card[sidecar_of(a)] = "{}";
  fs.flash[b] = "b";
  fs.card[dated(26, 2300) + ".partial"] = "p";
  p.reset();
  CHECK(p.queued() == kQueuedUnknown);
  int census_steps = 0;
  do {
    r = p.plan(fs, kThingId, kLedger, kNow);
    CHECK(r && !r->next);
    ++census_steps;
  } while (r->queued == kQueuedUnknown);
  // Days 2026-10-26 (a partial only), 2026-12-31 and 2027-01-01, then the end.
  CHECK(census_steps == 4 && r->queued == 3);
  const auto walk = [&](MemFs &f) {
    auto x = p.plan(f, kThingId, kLedger, kNow);
    while (x && !x->next && x->more)
      x = p.plan(f, kThingId, kLedger, kNow);
    return x;
  };
  r = walk(fs);
  CHECK(r && r->next && r->next->view() == a &&
        r->next->source == Source::Card && r->next->bytes == 1);
  // The next day, from flash, once the day is recorded.
  FakeLedger day;
  CHECK(day.append({.name = a, .bytes = 1, .etag = "-"}));
  CHECK(day.append({.name = sidecar_of(a), .bytes = 2, .etag = "-"}));
  std::array<char, 512> path{};
  const auto n = ledger_day_path(kLedger, a, path);
  CHECK(n.has_value());
  fs.ledgers[std::string(path.data(), *n)] = day.text;
  p.recorded({.name = a, .etag = "-"});
  p.recorded({.name = sidecar_of(a), .etag = "-"});
  CHECK(p.queued() == 1);
  // A new census skips what the ledger holds.
  p.reset();
  do
    r = p.plan(fs, kThingId, kLedger, kNow);
  while (r && r->queued == kQueuedUnknown);
  CHECK(r && r->queued == 1);
  r = walk(fs);
  CHECK(r && r->next && r->next->view() == b &&
        r->next->source == Source::Flash);
  // A file finalized on an earlier day takes the cursor back and counts.
  const std::string late = dated(26, 2300);
  fs.card[late] = "l";
  p.changed(late, 1);
  CHECK(p.queued() == 2);
  r = p.plan(fs, kThingId, kLedger, kNow);
  CHECK(r && r->next && r->next->view() == late);
  // A copy back does not count again.
  p.changed(late, 0);
  CHECK(p.queued() == 2);
  // A Parquet finalized with its File Item adds both (#281 nit 2).
  p.changed(late, 2);
  CHECK(p.queued() == 4);
  // Another Thing and a bad name change nothing.
  p.changed(replace(late, kThing, "thing=" + std::string(kOtherThingId)), 1);
  p.changed("thing=x/collection.json", 1);
  // An oversized day or ledger is io, never a silent skip.
  fs.ledgers[std::string(path.data(), *n)] =
      std::string(kDayLedgerBytes + 1, 'x');
  p.reset();
  bool failed = false;
  for (int i = 0; i < 10 && !failed; ++i)
    failed = !p.plan(fs, kThingId, kLedger, kNow).has_value();
  CHECK(failed);
  fs.ledgers.clear();
  MemFs full;
  for (std::size_t i = 0; i <= kMaxDayFiles; ++i)
    full.card[nth(26, i)] = "z";
  p.reset();
  failed = false;
  for (int i = 0; i < 10 && !failed; ++i)
    failed = !p.plan(full, kThingId, kLedger, kNow).has_value();
  CHECK(failed);
  // A listing error and a card that is not ready pass through.
  fs.fail_list = true;
  CHECK(!p.plan(fs, kThingId, kLedger, kNow));
}

// A day of 192 files, two in each slot, every Parquet and File Item recorded
// with a 32 byte ETag and an extent, reads whole and the walk moves to the next
// day (#281).
void test_planner_full_day() {
  MemFs fs;
  std::vector<Candidate> c(kMaxDayFiles);
  std::vector<Source> s(kMaxDayFiles);
  std::vector<char> names(kDayNameBytes);
  std::vector<char> ledger(kDayLedgerBytes);
  std::vector<std::string_view> rec(kMaxDayFiles);
  std::vector<std::uint8_t> taken(kMaxDayFiles);
  Planner p({.candidates = c,
             .sources = s,
             .names = names,
             .ledger = ledger,
             .recorded = rec,
             .taken = taken});
  FakeLedger day;
  std::string first;
  for (int slot = 0; slot < 96; ++slot) {
    for (int number = 0; number < 2; ++number) {
      const std::string parquet =
          nth(26, static_cast<std::size_t>(number * 96 + slot));
      if (first.empty())
        first = parquet;
      fs.card[parquet] = "z";
      fs.card[sidecar_of(parquet)] = "{}";
      const std::int64_t start =
          1792972800LL * 1000000 + slot * 900 * 1000000LL;
      const ItemExtent extent{.start_us = start,
                              .end_us = start + 899990000LL,
                              .bbox = {31.233452377733891, 30.044420149943215,
                                       31.260706443227021, 30.066131788316102}};
      CHECK(day.append({.name = parquet,
                        .bytes = 123456,
                        .crc32 = 0x01234567,
                        .etag = "0123456789abcdef0123456789abcdef"}));
      CHECK(day.append({.name = sidecar_of(parquet),
                        .bytes = 4567,
                        .crc32 = 0x89abcdef,
                        .etag = "fedcba9876543210fedcba9876543210",
                        .extent = extent}));
    }
  }
  CHECK(day.text.size() > 64 * 1024 && day.text.size() <= kDayLedgerBytes);
  std::array<char, 512> path{};
  const auto n = ledger_day_path(kLedger, first, path);
  CHECK(n.has_value());
  fs.ledgers[std::string(path.data(), *n)] = day.text;
  const std::string next = dated(27, 0);
  fs.card[next] = "n";
  p.reset();
  auto r = p.plan(fs, kThingId, kLedger, kNow);
  while (r && !r->next && r->more)
    r = p.plan(fs, kThingId, kLedger, kNow);
  CHECK(r && r->next && r->next->view() == next && r->queued == 1);

  // The census hands every extent of the destination's ledger to the sink,
  // and another ledger starts a census of its own (#144).
  struct Sink final : CensusSink {
    int begins = 0, ends = 0, extents = 0;
    void begin() override {
      ++begins;
      extents = 0;
    }
    void extent(const ItemExtent &) override { ++extents; }
    void end() override { ++ends; }
  } sink;
  p.reset();
  r = p.plan(fs, kThingId, kLedger, kNow, &sink);
  while (r && !r->next && r->more)
    r = p.plan(fs, kThingId, kLedger, kNow, &sink);
  CHECK(sink.begins == 1 && sink.ends == 1 && sink.extents == 192);
  r = p.plan(fs, kThingId, kLedger + 1, kNow, &sink);
  while (r && !r->next && r->more)
    r = p.plan(fs, kThingId, kLedger + 1, kNow, &sink);
  CHECK(sink.begins == 2 && sink.ends == 2 && sink.extents == 0);
  CHECK(r && r->next && r->next->view() == first && r->queued == 385);

  // A full day in the middle of a copy back. The flash copies of card names
  // are dropped before the room check, so the day still plans (#281 nit 4).
  MemFs both;
  for (std::size_t i = 0; i < kMaxDayFiles; ++i) {
    const std::string name = nth(26, i);
    both.card[name] = "z";
    both.flash[name] = "z";
  }
  p.reset();
  auto b = p.plan(both, kThingId, kLedger, kNow);
  while (b && !b->next && b->more)
    b = p.plan(both, kThingId, kLedger, kNow);
  CHECK(b && b->next && b->next->source == Source::Card &&
        b->queued == kMaxDayFiles);
}

// #144 upload order, through the real ledger text and LedgerScan.
struct PlanCase {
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
  const std::string p2 = dated(27, 845);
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
    PlanCase plan{.files = files};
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
    PlanCase plan{
        .files = {{.name = s1, .bytes = 10}, {.name = col, .bytes = 1}}};
    const auto o = plan.next();
    CHECK(o && o->kind == ObjectKind::Collection);
    plan.in.collection_due = false;
    CHECK(!plan.next());
  }
  // An older sidecar goes before a newer Parquet, and a newer sidecar waits
  // for its own Parquet.
  {
    PlanCase plan{.files = {{.name = s2, .bytes = 1},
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
    PlanCase plan{.files = {{.name = p1, .bytes = 0},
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
    PlanCase plan{
        .files = {{.name = s2, .bytes = 1}, {.name = p1, .bytes = 1}}};
    CHECK(plan.ledger.append({.name = p2, .bytes = 1, .etag = "-"}));
    const auto o = plan.next();
    CHECK(o && o->name == p1);
  }
  // Only the own Thing uploads (#144 review). Another Thing's files on the
  // same card are skipped, older or newer, Parquet or sidecar, even when
  // its Parquet is already in the ledger.
  {
    const std::string own_old = dated(26, 2300);
    const std::string other_new =
        replace(dated(28, 100), kThing, "thing=" + std::string(kOtherThingId));
    const std::string other_old =
        replace(dated(25, 100), kThing, "thing=" + std::string(kOtherThingId));
    const std::string other_side = sidecar_of(other_old);
    CHECK(other_new < own_old);
    PlanCase plan{.files = {{.name = other_new, .bytes = 1},
                            {.name = other_side, .bytes = 1},
                            {.name = other_old, .bytes = 1},
                            {.name = own_old, .bytes = 1}}};
    CHECK(plan.ledger.append({.name = other_old, .bytes = 1, .etag = "-"}));
    const auto o = plan.next();
    CHECK(o && o->name == own_old);
    plan.record(*o);
    CHECK(!plan.next());
    // A card of another Thing alone gives nothing.
    plan.in.own_thing = kOtherThingId;
    plan.ledger.text.clear();
    const auto theirs = plan.next();
    CHECK(theirs && theirs->name.find(kOtherThingId) != std::string_view::npos);
  }
  // Torn tail. A power cut stopped the Parquet line before its newline. On
  // reload LedgerScan drops it, so the Parquet goes again (a 412 records it)
  // and its sidecar still waits.
  const PlanCase pair{
      .files = {{.name = p1, .bytes = 200}, {.name = s1, .bytes = 10}}};
  std::array<char, kLedgerLineMax> line{};
  const auto n = format_ledger_line(
      {.name = p1, .bytes = 200, .crc32 = 0, .etag = "-"}, line);
  CHECK(n.has_value());
  for (const std::size_t cut : {*n - 1, *n / 2, std::size_t{1}}) {
    PlanCase torn = pair;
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
  PlanCase torn = pair;
  CHECK(torn.ledger.append({.name = p1, .bytes = 200, .etag = "-"}));
  const auto m = format_ledger_line(
      {.name = s1, .bytes = 10, .crc32 = 0, .etag = "-"}, line);
  CHECK(m.has_value());
  torn.ledger.text.append(line.data(), *m - 1);
  const auto o = torn.next();
  CHECK(o && o->name == s1 && o->if_none_match);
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

// ---- When the upload task runs (#297) -------------------------------------

namespace lifetest {
using Action = Lifecycle::Action;
constexpr Settings kOn{
    .on = true, .target = TargetState::Ready, .generation = 1, .reloads = 1};
constexpr Settings kOff{
    .on = false, .target = TargetState::Ready, .generation = 1, .reloads = 1};

Status engine_status(State state, ErrClass err = ErrClass::None) {
  Status s;
  s.state = state;
  s.err = err;
  s.queued = 3;
  s.done = 7;
  return s;
}

// A task runs only for upload on with a complete target.
void test_when_it_runs() {
  Lifecycle l;
  CHECK(l.next(0) == Action::None && !l.running());
  CHECK(l.snapshot(0).state == State::Off);
  CHECK(!l.update(kOff));
  CHECK(l.next(0) == Action::None);
  // On without a target, or with a damaged one, takes no memory. Page 11
  // still says why.
  Settings s = kOn;
  s.target = TargetState::None;
  CHECK(!l.update(s) && l.next(0) == Action::None);
  CHECK(l.snapshot(0).state == State::NoTarget);
  s.target = TargetState::Damaged;
  CHECK(!l.update(s) && l.next(0) == Action::None);
  CHECK(l.snapshot(0).state == State::Stopped &&
        l.snapshot(0).err == ErrClass::Config);

  CHECK(!l.update(kOn));
  CHECK(l.next(0) == Action::Start && l.running());
  CHECK(l.next(0) == Action::None);
  CHECK(l.turn().run);
  l.publish(engine_status(State::Uploading));
  CHECK(l.wanted() && l.snapshot(0).state == State::Uploading);
  // The same settings again wake nobody.
  CHECK(!l.update(kOn));

  // Off. The turn in progress keeps its status until it ends.
  CHECK(l.update(kOff));
  CHECK(!l.wanted() && l.running());
  CHECK(l.next(0) == Action::None);
  l.publish(engine_status(State::Uploading));
  CHECK(!l.turn().run && !l.running());
  CHECK(l.snapshot(0).state == State::Off && l.snapshot(0).done == 7 &&
        l.snapshot(0).queued == 3);
  CHECK(l.next(0) == Action::Reap);
  CHECK(l.next(0) == Action::Reap);
  l.reaped();
  CHECK(l.next(0) == Action::None);
}

// On again at every point of the end. Nothing is lost and no second task
// starts before the first is gone.
void test_restart() {
  for (int when = 0; when < 3; ++when) {
    Lifecycle l;
    (void)l.update(kOn);
    CHECK(l.next(0) == Action::Start);
    CHECK(l.turn().run);
    CHECK(l.update(kOff));
    if (when == 0) {
      // Before the task looked. It stays.
      CHECK(l.update(kOn));
      CHECK(l.turn().run && l.running());
      CHECK(l.next(0) == Action::None);
      continue;
    }
    CHECK(!l.turn().run);
    if (when == 1)
      (void)l.update(kOn);
    CHECK(l.next(0) == Action::Reap);
    l.reaped();
    if (when == 2)
      (void)l.update(kOn);
    CHECK(l.next(0) == Action::Start);
    CHECK(l.turn().run);
  }
}

// up.test with upload off starts a task for one turn.
void test_probe() {
  Lifecycle l;
  (void)l.update(kOff);
  CHECK(l.request_test());
  CHECK(l.snapshot(0).test.state == TestState::Running);
  CHECK(!l.request_test());
  CHECK(l.next(0) == Action::Start);
  const auto turn = l.turn();
  CHECK(turn.run && turn.test && !turn.retry);
  // It runs for up to 150 s. Page 11 says so and a second one is busy.
  CHECK(l.snapshot(0).test.state == TestState::Running);
  CHECK(!l.request_test());
  Status done = engine_status(State::Off);
  done.test = {.state = TestState::Done, .result = TestResult::Ok};
  l.publish(done);
  CHECK(l.snapshot(0).test.result == TestResult::Ok);
  CHECK(!l.wanted());
  // One more request before the task ends runs on the same task.
  CHECK(l.request_test() && l.wanted());
  CHECK(l.turn().test);
  l.publish(done);
  CHECK(!l.turn().run);
  // And one after it ended waits for a new task.
  CHECK(l.request_test());
  CHECK(l.next(0) == Action::Reap);
  l.reaped();
  CHECK(l.next(0) == Action::Start);
  CHECK(l.turn().test);

  // A request during a turn that began without it still waits after it.
  Lifecycle m;
  (void)m.update(kOn);
  CHECK(m.next(0) == Action::Start);
  CHECK(!m.turn().test);
  CHECK(m.request_test());
  m.publish(engine_status(State::Uploading));
  CHECK(m.snapshot(0).test.state == TestState::Running && !m.request_test());
  CHECK(m.turn().test);
  m.publish(done);
  CHECK(m.snapshot(0).test.state == TestState::Done);
}

// No memory for the stack.
void test_no_memory() {
  Lifecycle l;
  (void)l.update(kOn);
  CHECK(l.next(1000) == Action::Start);
  l.start_failed(1000, 77);
  CHECK(!l.running());
  Status s = l.snapshot(1000);
  CHECK(s.state == State::Backoff && s.err == ErrClass::Io && s.retry_s == 30 &&
        s.last_err == 77);
  std::array<char, 480> page{};
  CHECK(format_status_json(s, page));
  CHECK(std::string_view(page.data())
            .starts_with("{\"up\":{\"state\":\"backoff\",\"collection\":\"no_"
                         "target\",\"err\":\"io\""));
  // No busy loop, the next try waits.
  CHECK(l.next(1001) == Action::None && l.next(30999) == Action::None);
  CHECK(l.snapshot(30999).retry_s == 1);
  CHECK(l.next(31000) == Action::Start);
  l.start_failed(31000, 0);
  CHECK(l.snapshot(31000).retry_s == 60 && l.next(90999) == Action::None);
  std::uint64_t now = 91000;
  for (int i = 0; i < 12; ++i) {
    CHECK(l.next(now) == Action::Start);
    l.start_failed(now, 0);
    now += std::uint64_t{l.snapshot(now).retry_s} * 1000;
  }
  CHECK(l.snapshot(now - 3600000).retry_s == 3600);
  // up.retry and a new commit try at once, off ends the backoff.
  CHECK(l.next(now - 1) == Action::None);
  l.request_retry();
  CHECK(l.next(now - 1) == Action::Start);
  l.start_failed(now, 0);
  Settings next = kOn;
  next.generation = 2;
  (void)l.update(next);
  CHECK(l.next(now) == Action::Start);
  l.start_failed(now, 0);
  next.on = false;
  (void)l.update(next);
  CHECK(l.snapshot(now).state == State::Off && l.next(now) == Action::None);
  next.on = true;
  (void)l.update(next);
  CHECK(l.next(now) == Action::Start);
  // The retry is still there for the engine, and a start that worked clears
  // the count.
  CHECK(l.turn().retry && l.failures() == 0);
  CHECK(!l.turn().retry);

  // A test fails at once with io, never hangs in running.
  Lifecycle t;
  (void)t.update(kOff);
  CHECK(t.request_test() && t.next(0) == Action::Start);
  t.start_failed(0, 55);
  s = t.snapshot(0);
  CHECK(s.state == State::Off && s.test.state == TestState::Done &&
        s.test.result == TestResult::Failed && s.test.err == ErrClass::Io &&
        s.test.at == 55);
  CHECK(t.next(0) == Action::None);
  CHECK(t.request_test() && t.next(0) == Action::Start);
  t.start_failed(0, 55);
  // A test with upload off is no failed upload start, so on starts at once.
  (void)t.update(kOn);
  CHECK(t.failures() == 0 && t.next(0) == Action::Start);
  // A code of an earlier upload does not sit beside the io of a start.
  CHECK(t.turn().run);
  Status old = engine_status(State::Stopped, ErrClass::Auth);
  old.code.set("AccessDenied");
  t.publish(old);
  (void)t.update(kOff);
  CHECK(!t.turn().run && t.next(0) == Action::Reap);
  t.reaped();
  (void)t.update(kOn);
  CHECK(t.next(0) == Action::Start);
  t.start_failed(0, 0);
  CHECK(t.snapshot(0).err == ErrClass::Io && t.snapshot(0).code.size == 0);
  // With upload on a test tries inside the backoff.
  Lifecycle b;
  (void)b.update(kOn);
  CHECK(b.next(0) == Action::Start);
  b.start_failed(0, 0);
  CHECK(b.next(1) == Action::None);
  CHECK(b.request_test() && b.next(1) == Action::Start);
}

// A commit or a forget while no task runs clears the old error.
void test_settings_clear_error() {
  Lifecycle l;
  (void)l.update(kOn);
  CHECK(l.next(0) == Action::Start);
  CHECK(l.turn().run);
  Status s = engine_status(State::Stopped, ErrClass::Auth);
  s.code.set("AccessDenied");
  l.publish(s);
  CHECK(l.snapshot(0).state == State::Stopped);
  CHECK(l.update(kOff));
  CHECK(!l.turn().run);
  CHECK(l.snapshot(0).err == ErrClass::Auth);
  Settings next = kOff;
  next.generation = 2;
  CHECK(!l.update(next));
  CHECK(l.snapshot(0).err == ErrClass::None && l.snapshot(0).code.size == 0);

  // The stored target checked again counts too, with the same generation.
  CHECK(l.next(0) == Action::Reap);
  l.reaped();
  (void)l.update(kOn);
  CHECK(l.next(0) == Action::Start && l.turn().run);
  l.publish(s);
  (void)l.update(kOff);
  CHECK(!l.turn().run && l.snapshot(0).err == ErrClass::Auth);
  next = kOff;
  ++next.reloads;
  CHECK(!l.update(next));
  CHECK(l.snapshot(0).err == ErrClass::None && l.snapshot(0).code.size == 0);
}

// A forget or a commit that ends a running task takes the old error with it.
// up.on=0 alone keeps it.
void test_end_clears_error() {
  Status s = engine_status(State::Stopped, ErrClass::Auth);
  s.code.set("AccessDenied");
  Settings forget{.on = false, .generation = 2, .reloads = 2};
  Settings commit = kOff;
  commit.generation = 2;
  Settings reload = kOff;
  reload.reloads = 2;
  for (const Settings &end : {forget, commit, reload, kOff}) {
    // 0 in stopped, asleep between two turns. 1 inside a PUT that then fails.
    for (const bool inside_put : {false, true}) {
      Lifecycle l;
      (void)l.update(kOn);
      CHECK(l.next(0) == Action::Start && l.turn().run);
      if (!inside_put)
        l.publish(s);
      CHECK(l.update(end));
      if (inside_put) {
        CHECK(l.running());
        l.publish(s);
      }
      CHECK(!l.turn().run && l.next(0) == Action::Reap);
      const Status after = l.snapshot(0);
      const bool kept = end == kOff;
      CHECK(after.state == State::Off && after.done == 7);
      CHECK(after.err == (kept ? ErrClass::Auth : ErrClass::None));
      CHECK((after.code.size == 0) == !kept);
      l.reaped();
      CHECK(l.snapshot(0).err == after.err);
    }
  }
}

// A test or a start that failed for memory stays on page 11 when the task runs
// later, until the engine has a newer test or error.
void test_failed_start_is_remembered() {
  Lifecycle l;
  (void)l.update(kOff);
  CHECK(l.request_test() && l.next(0) == Action::Start);
  l.start_failed(0, 55);
  (void)l.update(kOn);
  CHECK(l.next(0) == Action::Start);
  l.start_failed(0, 77);
  CHECK(l.snapshot(0).last_err == 77);
  // Without a clock the known time stays.
  l.request_retry();
  CHECK(l.next(0) == Action::Start);
  l.start_failed(0, 0);
  CHECK(l.snapshot(0).last_err == 77);

  l.request_retry();
  CHECK(l.next(0) == Action::Start);
  Status s = engine_status(State::Idle);
  for (int i = 0; i < 3; ++i) {
    CHECK(l.turn().run);
    l.publish(s);
    const Status seen = l.snapshot(0);
    CHECK(seen.test.state == TestState::Done &&
          seen.test.result == TestResult::Failed &&
          seen.test.err == ErrClass::Io && seen.test.at == 55);
    CHECK(seen.last_err == 77 && seen.done == 7);
  }
  // A newer error of the engine takes over, the test stays.
  s.last_err = 90;
  CHECK(l.turn().run);
  l.publish(s);
  CHECK(l.snapshot(0).last_err == 90 && l.snapshot(0).test.at == 55);
  CHECK(l.turn().run);
  l.publish(s);
  CHECK(l.snapshot(0).last_err == 90);
  // A test asked for inside a turn is not run by that turn.
  CHECK(l.turn().run && l.request_test());
  l.publish(s);
  CHECK(l.snapshot(0).test.state == TestState::Running);
  // A test that ran replaces the lost one for good.
  CHECK(l.turn().test);
  s.test =
      TestStatus{.state = TestState::Done, .result = TestResult::Ok, .at = 99};
  l.publish(s);
  CHECK(l.snapshot(0).test.result == TestResult::Ok);
  CHECK(l.turn().run);
  l.publish(s);
  CHECK(l.snapshot(0).test.at == 99);

  // A later failed test covers the engine's older result, and a later failed
  // start its older error.
  CHECK(l.update(kOff) && !l.turn().run && l.next(0) == Action::Reap);
  l.reaped();
  CHECK(l.request_test() && l.next(0) == Action::Start);
  l.start_failed(0, 120);
  (void)l.update(kOn);
  CHECK(l.next(0) == Action::Start);
  l.start_failed(0, 121);
  l.request_retry();
  CHECK(l.next(0) == Action::Start && l.turn().run);
  l.publish(s);
  CHECK(l.snapshot(0).test.at == 120 && l.snapshot(0).last_err == 121);
}

// The floor of a start, at its edges and against the bench records.
void test_memory_floor() {
  CHECK(start_has_free(18432) && !start_has_free(18431) && !start_has_free(0));
  CHECK(start_leaves_room(4096) && !start_leaves_room(4095));
  // CoreS3 bench of 2026-12-22, both must start. {free before, largest block
  // after}. A clean boot, and a restart after the first TLS upload, where the
  // largest block was 13,824 before the start too.
  struct Start {
    std::uint32_t free_before, free_after, largest_after;
  };
  for (const Start &c :
       {Start{29427, 16271, 13824}, Start{29159, 16271, 13824}}) {
    CHECK(start_has_free(c.free_before) && start_leaves_room(c.largest_after));
    // The free floor counts before the stack is taken. Asked after it, it
    // would refuse this board every time.
    CHECK(!start_has_free(c.free_after));
    // One block for the stack and the rest would refuse the restart.
    CHECK(c.largest_after < 12288 + kStartBlockBytes);
  }
}

// Random orders of the worker, the task, the owner and failed starts, against
// a plain model. One task at most, every accepted test runs once or fails,
// and at rest a task is there exactly when it should be.
void test_random_orders() {
  std::uint32_t seed = 0x297;
  const auto roll = [&](std::uint32_t n) {
    seed = seed * 1664525U + 1013904223U;
    return (seed >> 16) % n;
  };
  for (int round = 0; round < 400; ++round) {
    Lifecycle l;
    Settings want{};
    std::uint64_t now = 0;
    // 0 no task, 1 between turns, 2 inside a turn, 3 ended and not deleted.
    int task = 0;
    bool testing = false;
    int accepted = 0, ran = 0, failed = 0;
    const auto worker = [&](bool memory) {
      switch (l.next(now)) {
      case Action::None:
        break;
      case Action::Start:
        CHECK(task == 0);
        if (memory) {
          task = 1;
        } else {
          failed += accepted - ran - failed;
          l.start_failed(now, 1);
        }
        break;
      case Action::Reap:
        CHECK(task == 3);
        task = 0;
        l.reaped();
        break;
      }
    };
    const auto step = [&] {
      if (task == 1) {
        const auto turn = l.turn();
        testing = turn.test;
        task = turn.run ? 2 : 3;
      } else if (task == 2) {
        ran += testing ? 1 : 0;
        Status s = engine_status(State::Idle);
        s.test.state = TestState::Done;
        l.publish(s);
        task = 1;
      }
    };
    for (int i = 0; i < 200; ++i) {
      now += roll(5000);
      switch (roll(6)) {
      case 0:
        want.on = roll(2) != 0;
        want.target = static_cast<TargetState>(roll(3));
        want.generation += roll(2);
        (void)l.update(want);
        break;
      case 1:
        accepted += l.request_test() ? 1 : 0;
        break;
      case 2:
        l.request_retry();
        break;
      case 3:
        worker(roll(3) != 0);
        break;
      default:
        step();
      }
      CHECK(accepted - ran - failed <= 1);
      CHECK(l.running() == (task == 1 || task == 2));
      if (accepted != ran + failed)
        CHECK(l.snapshot(now).test.state == TestState::Running);
    }
    for (int i = 0; i < 12; ++i) {
      now += 3600000;
      worker(true);
      step();
    }
    const bool wanted = want.on && want.target == TargetState::Ready;
    CHECK(l.running() == wanted && (task == 0) == !wanted);
    CHECK(accepted == ran + failed);
    CHECK(l.snapshot(now).test.state != TestState::Running);
  }
}

// The engine between two tasks. park() leaves no secret, keeps the stop, the
// counters and the probe number, and the next step loads the target again.
void test_engine_park() {
  RefSha256 hash;
  MemFs fs;
  RecordingCloud cloud;
  FakeStorage storage(fs);
  FakeTarget target = static_target(kAwsTarget);
  Engine e(kRootConfig, target, hash, cloud, storage);
  const auto holds = [&](std::string_view secret) {
    const std::string_view bytes(reinterpret_cast<const char *>(&e), sizeof(e));
    return bytes.contains(secret);
  };
  const std::string secret(target.secret);
  CHECK(secret.size() >= 8);
  CHECK(e.request_test());
  CHECK(e.step(running()).tested && holds(secret));
  CHECK(e.status().test.result == TestResult::Ok);
  e.park();
  CHECK(!holds(secret) && !e.has_credentials());
  CHECK(e.status().state == State::Off);
  CHECK(e.status().test.result == TestResult::Ok);
  const int loads = target.loads;
  CHECK(e.request_test());
  CHECK(e.step(running()).tested);
  CHECK(target.loads == loads + 1);
  CHECK(e.status().test.result == TestResult::Ok);
  // The probe number goes on, so a create probe is a new key.
  CHECK(cloud.sent.back().path.contains("-2.json"));

  // A stop holds over a new task. A new commit clears it.
  sample_archive(fs);
  cloud.put_status = 403;
  Environment env = running();
  for (int i = 0; i < 50 && e.status().state != State::Stopped; ++i)
    (void)e.step(env);
  CHECK(e.status().state == State::Stopped);
  const auto sent = cloud.sent.size();
  e.park();
  CHECK(e.step(env).state == State::Stopped && cloud.sent.size() == sent);
  CHECK(e.status().err == ErrClass::Auth);
  e.park();
  ++target.gen;
  (void)e.step(env);
  CHECK(e.status().state != State::Stopped || cloud.sent.size() > sent);

  // A source.coop target also holds an STS session. Both it and the key go.
  MemFs coop_fs;
  sample_archive(coop_fs);
  FakeCloud coop_cloud;
  FakeStorage coop_storage(coop_fs);
  FakeTarget coop;
  Engine c(kDevConfig, coop, hash, coop_cloud, coop_storage);
  const auto coop_holds = [&](std::string_view text) {
    const std::string_view bytes(reinterpret_cast<const char *>(&c), sizeof(c));
    return bytes.contains(text);
  };
  CHECK(put_step(c, running()).verdict == Verdict::Created);
  CHECK(c.has_credentials() && coop_holds(coop.sc_key));
  // The stored key stays while upload is on, the STS request with it does not.
  CHECK(!coop_holds("WebIdentityToken"));
  c.park();
  CHECK(!c.has_credentials() && !coop_holds(coop.sc_key));
  // Nor in the request or the response buffer.
  CHECK(!coop_holds("AQoDYXdzEE0a8ANXXXXXXXXNO1ewxE5TijQyp") &&
        !coop_holds("wJalrXUtnFEMI/K7MDENG"));
  CHECK(!coop_holds("AWS4-HMAC-SHA256") && !coop_holds("example--board"));
  CHECK(c.status().state == State::Off);
  // The next task takes a new session and goes on.
  CHECK(put_step(c, running()).verdict == Verdict::Created);
  CHECK(c.has_credentials());
}
} // namespace lifetest

// ---- up. config keys (#144) ------------------------------------------------

namespace cfgtest {
namespace conf = opensensor::upload::conf;

// NVS osup and /flash/osup in memory. `uncertain` makes the next put of that
// key land and still report failure, `fail` makes it fail without landing,
// `blind` makes it land, report failure and leave the key unreadable. A key
// in `unreadable` reads as Io, and `stuck` will not erase.
struct MemStore final : conf::Store {
  std::map<std::string, std::vector<std::uint8_t>> nvs;
  std::map<int, std::vector<std::uint8_t>> ca;
  std::vector<std::string> tmp;
  bool flash = true;
  std::string uncertain, fail, blind, stuck;
  std::set<std::string, std::less<>> unreadable;
  int puts = 0;

  std::expected<std::size_t, conf::StoreError>
  get(std::string_view key, std::span<std::uint8_t> out) override {
    if (unreadable.contains(key))
      return std::unexpected(conf::StoreError::Io);
    const auto it = nvs.find(std::string(key));
    if (it == nvs.end())
      return std::unexpected(conf::StoreError::NotFound);
    if (it->second.size() > out.size())
      return std::unexpected(conf::StoreError::Io);
    std::ranges::copy(it->second, out.begin());
    return it->second.size();
  }
  bool put(std::string_view key, std::span<const std::uint8_t> value) override {
    ++puts;
    if (key == fail) {
      fail.clear();
      return false;
    }
    nvs[std::string(key)] = {value.begin(), value.end()};
    if (key == uncertain) {
      uncertain.clear();
      return false;
    }
    if (key == blind) {
      unreadable.emplace(key);
      blind.clear();
      return false;
    }
    return true;
  }
  bool erase(std::string_view key) override {
    if (key == stuck)
      return false;
    nvs.erase(std::string(key));
    return true;
  }
  bool ca_available() override { return flash; }
  // As the device store, a volume that is not mounted may still hold a file.
  bool ca_write(conf::Slot slot, std::span<const std::uint8_t> pem) override {
    ca[static_cast<int>(slot)] = {pem.begin(), pem.end()};
    return true;
  }
  std::expected<std::size_t, conf::StoreError>
  ca_read(conf::Slot slot, std::span<std::uint8_t> out) override {
    const auto it = ca.find(static_cast<int>(slot));
    if (it == ca.end())
      return std::unexpected(conf::StoreError::NotFound);
    if (it->second.size() > out.size())
      return std::unexpected(conf::StoreError::Io);
    std::ranges::copy(it->second, out.begin());
    return it->second.size();
  }
  bool ca_remove(conf::Slot slot) override {
    if (!flash)
      return false;
    ca.erase(static_cast<int>(slot));
    return true;
  }
  void ca_clean() override { tmp.clear(); }
};

struct FakeHost final : conf::Host {
  std::string owner = "Walkthru.Earth";
  std::int64_t utc = 1793059200; // 2026-10-27
  std::uint32_t ble_generation = 1;
  bool busy = false;
  int tests = 0, retries = 0, changes = 0;

  bool provider_ok(std::string_view v) override {
    return !v.empty() && v.size() <= 64 && std::ranges::none_of(v, [](char c) {
      return static_cast<unsigned char>(c) < 0x20;
    });
  }
  bool url_ok(std::string_view v) override {
    return v.starts_with("https://") && v.size() > 8 &&
           v.find_first_of("\"\\ ") == std::string_view::npos;
  }
  bool certificate_ok(std::span<const std::uint8_t> der) override {
    return der.size() > 2 && der[0] == 0x30;
  }
  std::size_t owner_provider(std::span<char> out) override {
    const std::size_t n = std::min(owner.size(), out.size());
    std::memcpy(out.data(), owner.data(), n);
    return n;
  }
  std::int64_t utc_s() override { return utc; }
  bool link_open(const conf::Caller &c) override {
    return c.origin != conf::Origin::Ble || c.generation == ble_generation;
  }
  conf::TestStart test() override {
    ++tests;
    return busy ? conf::TestStart::Busy : conf::TestStart::Started;
  }
  void retry() override { ++retries; }
  void changed() override { ++changes; }
};

constexpr conf::Caller kBle{.origin = conf::Origin::Ble,
                            .peer = 0,
                            .generation = 1,
                            .authenticated = true};
constexpr conf::Caller kBleOpen{.origin = conf::Origin::Ble,
                                .peer = 0,
                                .generation = 1,
                                .authenticated = false};
constexpr conf::Caller kLan{.origin = conf::Origin::Lan,
                            .peer = 1,
                            .generation = 4,
                            .authenticated = false};
constexpr conf::Caller kConsole{.origin = conf::Origin::Console};

constexpr std::string_view kKeyId = "AKIAIOSFODNN7EXAMPLE";
// Its checksum is the zlib CRC-32 of the 30 body bytes in base62, computed
// by Python's zlib, not by sc_key_ok.
constexpr std::string_view kScKey = "sck_EXAMPLEEXAMPLEEXAMPLEEXAMPLE0011UUE5";
// kSas without its se, an expiry kept in a stored access policy instead.
constexpr std::string_view kPolicySas =
    "sv=2026-04-06&sr=c&si=upload&spr=https&sig=EXAMPLEsig%3D";

struct Rig {
  MemStore store;
  FakeHost host;
  RefSha256 hash;
  std::unique_ptr<conf::Config> config =
      std::make_unique<conf::Config>(store, host, hash);
  std::uint64_t now = 1'000'000;

  conf::Reply set(const conf::Caller &c, const std::string &body) {
    now += 1'000'000;
    return config->set(c, body, now);
  }
  std::string page(std::uint8_t n) {
    std::array<char, conf::kMaxPageJson + 1> out{};
    // The task starts on target_state() (#297), so it must never say less or
    // more than load() finds.
    StoredTarget t;
    const auto loaded = config->load(t);
    const auto state = config->target_state();
    CHECK((state == TargetState::None) ==
          (!loaded && loaded.error() == LoadError::NoTarget));
    CHECK(!loaded || state == TargetState::Ready);
    CHECK(state != TargetState::Damaged || !loaded);
    CHECK((config->collection_state("Example", "https://example.org") ==
           CollectionState::NoTarget) == (state != TargetState::Ready));
    const std::size_t size = config->page(n, out, now);
    return std::string(out.data(), size);
  }
  void reboot() {
    config = std::make_unique<conf::Config>(store, host, hash);
    config->boot();
  }
};

bool ok(const conf::Reply &r) { return r.code == conf::Code::Ok; }
bool refused(const conf::Reply &r, conf::Code code, std::string_view detail) {
  if (r.code == code && r.detail == detail)
    return true;
  std::fprintf(stderr, "reply %d %.*s, wanted %d %.*s\n",
               static_cast<int>(r.code), static_cast<int>(r.detail.size()),
               r.detail.data(), static_cast<int>(code),
               static_cast<int>(detail.size()), detail.data());
  return false;
}
bool invalid(const conf::Reply &r, std::string_view detail) {
  return refused(r, conf::Code::Invalid, detail);
}

std::string base64(std::string_view in) {
  constexpr std::string_view a =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  std::size_t i = 0;
  for (; i + 2 < in.size(); i += 3) {
    const unsigned v = (static_cast<unsigned char>(in[i]) << 16) |
                       (static_cast<unsigned char>(in[i + 1]) << 8) |
                       static_cast<unsigned char>(in[i + 2]);
    out += {a[v >> 18], a[(v >> 12) & 63], a[(v >> 6) & 63], a[v & 63]};
  }
  if (in.size() - i == 1) {
    const unsigned v = static_cast<unsigned char>(in[i]) << 16;
    out += {a[v >> 18], a[(v >> 12) & 63], '=', '='};
  } else if (in.size() - i == 2) {
    const unsigned v = (static_cast<unsigned char>(in[i]) << 16) |
                       (static_cast<unsigned char>(in[i + 1]) << 8);
    out += {a[v >> 18], a[(v >> 12) & 63], a[(v >> 6) & 63], '='};
  }
  return out;
}

// A PEM whose blocks hold `der` bytes, which FakeHost accepts when they
// start with 0x30.
std::string pem(int blocks, char first = '\x30', std::size_t pad = 240) {
  std::string out;
  for (int b = 0; b < blocks; ++b) {
    std::string der = {
        first, '\x05', 'E', 'X', 'A', 'M', static_cast<char>('0' + b)};
    der += std::string(pad, 'x');
    out += "-----BEGIN CERTIFICATE-----\n" + base64(der) +
           "\n-----END CERTIFICATE-----\n";
  }
  return out;
}

const std::string kAwsBody = std::string("up.kind=s3\nup.s3.flavor=aws\n") +
                             "up.s3.region=eu-central-1\n"
                             "up.s3.bucket=opensensor-test\n"
                             "up.s3.style=virtual\n"
                             "up.s3.key_id=" +
                             std::string(kKeyId) + "\n" +
                             "up.s3.secret=" + std::string(kSecret) + "\n";

void test_config_empty_and_pages() {
  Rig rig;
  rig.config->boot();
  CHECK(rig.page(8) == "{\"up\":{\"on\":0,\"kind\":null,\"complete\":0,"
                       "\"draft\":0,\"gen\":0,\"create_only\":\"auto\","
                       "\"ca_set\":0,\"ca_sha256\":\"\"}}");
  CHECK(rig.page(9) == "{\"up\":{\"endpoint\":\"\",\"public_endpoint\":\"\"}}");
  CHECK(rig.page(10) == "{\"up\":{\"prefix\":\"\",\"source_url\":\"\"}}");
  CHECK(rig.page(12) == "{\"up\":{\"host_name\":\"\",\"host_url\":\"\"}}");
  // Page 11 is the task's, and nothing else is a config page.
  CHECK(rig.page(11).empty() && rig.page(7).empty() && rig.page(13).empty());
  StoredTarget t;
  CHECK(rig.config->load(t).error() == LoadError::NoTarget);
  CHECK(invalid(rig.set(kBle, "up.on=1"), "up.on"));
  CHECK(invalid(rig.set(kBle, "up.test=1"), "up.test"));
  CHECK(ok(rig.set(kLan, "up.retry=1")) && rig.host.retries == 1);
  CHECK(ok(rig.set(kBle, "up.on=0")) && rig.store.puts == 0);
}

void test_config_s3_commit_and_secrets() {
  Rig rig;
  rig.config->boot();
  const std::string commit = kAwsBody + "up.commit=1\nup.on=1";
  // Secrets only over an authenticated BLE link.
  CHECK(refused(rig.set(kLan, commit), conf::Code::NotOnThisLink, "ble-only"));
  CHECK(refused(rig.set(kConsole, commit), conf::Code::NotOnThisLink,
                "ble-only"));
  CHECK(refused(rig.set(kBleOpen, commit), conf::Code::NotOnThisLink,
                "ble-auth"));
  CHECK(rig.store.puts == 0 && !rig.config->draft_open());
  CHECK(ok(rig.set(kBle, commit)));
  CHECK(rig.config->generation() == 1 && rig.config->on() &&
        rig.config->complete() && !rig.config->draft_open());
  CHECK(rig.host.changes == 1);
  CHECK(rig.store.nvs.contains("cfg") && rig.store.nvs.contains("s3kid_a") &&
        rig.store.nvs.contains("s3sec_a") && rig.store.nvs.size() == 3);
  const std::string p8 = rig.page(8);
  CHECK(p8 == "{\"up\":{\"on\":1,\"kind\":\"s3\",\"complete\":1,\"draft\":0,"
              "\"gen\":1,\"create_only\":\"auto\",\"ca_set\":0,"
              "\"ca_sha256\":\"\",\"s3\":{\"flavor\":\"aws\",\"region\":"
              "\"eu-central-1\",\"bucket\":\"opensensor-test\",\"style\":"
              "\"virtual\",\"http_lan\":0,\"key_id_set\":1,"
              "\"secret_set\":1}}}");
  // No page holds a secret.
  for (const std::uint8_t n : {8, 9, 10, 12}) {
    const std::string page = rig.page(n);
    CHECK(page.find(kKeyId) == std::string::npos &&
          page.find("EXAMPLEKEY") == std::string::npos);
  }
  StoredTarget t;
  CHECK(rig.config->load(t).has_value());
  CHECK(t.kind == TargetKind::S3 && t.flavor == S3Flavor::Aws &&
        t.key_id.view() == kKeyId && t.secret.view() == kSecret &&
        t.bucket.view() == "opensensor-test" &&
        t.region.view() == "eu-central-1" &&
        t.style == AddressStyle::VirtualHost);
  // The same values again change nothing and write nothing.
  const int puts = rig.store.puts;
  CHECK(ok(rig.set(kBle, kAwsBody + "up.commit=1")));
  CHECK(rig.config->generation() == 1 && rig.store.puts == puts &&
        rig.host.changes == 1);
  // A new secret goes to the other slot, then the old one is erased.
  CHECK(ok(
      rig.set(kBle, "up.s3.secret=EXAMPLEsecretEXAMPLEsecret\nup.commit=1")));
  CHECK(rig.config->generation() == 2 && rig.store.nvs.contains("s3sec_b") &&
        !rig.store.nvs.contains("s3sec_a") &&
        rig.store.nvs.contains("s3kid_a"));
  CHECK(rig.config->load(t) && t.secret.view() == "EXAMPLEsecretEXAMPLEsecret");
  // A reboot reads the same target back.
  rig.reboot();
  CHECK(rig.config->generation() == 2 && rig.config->on() &&
        rig.config->complete() &&
        rig.page(8).find("\"gen\":2") != std::string::npos);
  // up.on alone keeps gen and works from any link.
  CHECK(ok(rig.set(kLan, "up.on=0")) && !rig.config->on() &&
        rig.config->generation() == 2);
  // Empty secrets, keys of another kind and bad values name their key.
  CHECK(invalid(rig.set(kBle, "up.s3.key_id="), "up.s3.key_id"));
  CHECK(invalid(rig.set(kBle, "up.s3.secret="), "up.s3.secret"));
  CHECK(invalid(rig.set(kBle, "up.s3.secret=short"), "up.s3.secret"));
  CHECK(invalid(rig.set(kBle, "up.s3.key_id=a/b"), "up.s3.key_id"));
  CHECK(
      invalid(rig.set(kBle, "up.sc.key=" + std::string(kScKey)), "up.sc.key"));
  CHECK(invalid(rig.set(kBle, "up.endpoint=https://minio.lan"), "up.endpoint"));
  CHECK(invalid(rig.set(kBle, "up.s3.bucket=192.168.1.10"), "up.s3.bucket"));
  CHECK(invalid(rig.set(kBle, "up.s3.region="), "up.s3.region"));
  CHECK(invalid(rig.set(kBle, "up.s3.style=VIRTUAL"), "up.s3.style"));
  CHECK(invalid(rig.set(kBle, "up.nope=1"), "unknown-key"));
  // A virtual host bucket with a dot fails at commit, not at the line.
  CHECK(ok(rig.set(kBle, "up.s3.bucket=open.sensor")));
  CHECK(invalid(rig.set(kBle, "up.commit=1"), "up.s3.style"));
  CHECK(ok(rig.set(kBle, "up.discard=1")) && !rig.config->draft_open());
  CHECK(rig.config->generation() == 2);
}

void test_config_shapes_and_drafts() {
  Rig rig;
  rig.config->boot();
  CHECK(invalid(rig.set(kBle, "up.on=1\nwifi.on=1"), "up-mixed"));
  CHECK(invalid(rig.set(kBle, "up.prefix=a\nup.prefix=b"), "up-shape"));
  CHECK(invalid(rig.set(kBle, "up.prefix=a\nup.kind=s3"), "up-shape"));
  CHECK(invalid(rig.set(kBle, "up.kind=s3\nup.s3.bucket=abc\nup.s3.flavor=aws"),
                "up-shape"));
  CHECK(invalid(rig.set(kBle, "up.test=1\nup.retry=1"), "up-shape"));
  CHECK(invalid(rig.set(kBle, "up.on=1\nup.prefix=a"), "up-shape"));
  CHECK(invalid(rig.set(kBle, "up.commit=1\nup.prefix=a"), "up-shape"));
  CHECK(invalid(rig.set(kBle, "up.on=1\nup.commit=1"), "up-shape"));
  CHECK(invalid(rig.set(kBle, "up.kind=azure_sas\nup.az.sas=sv\n"
                              "up.az.sas.add=a\nup.az.sas.add=b"),
                "up-shape"));
  CHECK(invalid(rig.set(kBle, "up.retry=0"), "up.retry"));
  CHECK(invalid(rig.set(kBle, "up.prefix"), "no-equals"));
  CHECK(invalid(rig.set(kBle, "up.prefix=" + std::string(300, 'a')),
                "line-too-long"));
  CHECK(invalid(rig.set(kBle, std::string("up.prefix=a\0b", 13)), "malformed"));
  CHECK(invalid(rig.set(kBle, "up.commit=1"), "up-no-draft"));
  CHECK(!rig.config->draft_open() && rig.store.puts == 0);
  // A draft belongs to its link.
  CHECK(ok(rig.set(kBle, "up.kind=sourcecoop\nup.sc.account=walkthru-earth")));
  CHECK(rig.config->draft_open() &&
        rig.page(8).find("\"draft\":1") != std::string::npos);
  CHECK(refused(rig.set(kLan, "up.prefix=x"), conf::Code::Busy, "up-draft"));
  CHECK(refused(rig.set(kLan, "up.commit=1"), conf::Code::Busy, "up-draft"));
  CHECK(ok(rig.set(kLan, "up.discard=1")) && rig.config->draft_open());
  CHECK(ok(rig.set(kBle, "up.sc.product=opensensor-space\n"
                         "up.sc.service_account=example--board")));
  // The secret line over the same link completes it.
  CHECK(
      ok(rig.set(kBle, "up.sc.key=" + std::string(kScKey) + "\nup.commit=1")));
  CHECK(rig.config->complete() && rig.config->generation() == 1 &&
        rig.store.nvs.contains("sckey_a"));
  CHECK(rig.page(8) ==
        "{\"up\":{\"on\":0,\"kind\":\"sourcecoop\",\"complete\":1,\"draft\":0,"
        "\"gen\":1,\"create_only\":\"auto\",\"ca_set\":0,\"ca_sha256\":\"\","
        "\"sc\":{\"account\":\"walkthru-earth\",\"product\":"
        "\"opensensor-space\",\"service_account\":\"example--board\","
        "\"key_set\":1}}}");
  StoredTarget t;
  CHECK(rig.config->load(t) && t.kind == TargetKind::SourceCoop &&
        t.sc_key.view() == kScKey && t.region.size == 0 &&
        t.bucket.view() == "walkthru-earth");
  // A draft that waited 300 s, or whose link closed, is gone.
  CHECK(ok(rig.set(kBle, "up.prefix=team")));
  rig.config->service(rig.now + conf::kDraftIdleUs - 1);
  CHECK(rig.config->draft_open());
  rig.config->service(rig.now + conf::kDraftIdleUs);
  CHECK(!rig.config->draft_open());
  CHECK(ok(rig.set(kBle, "up.prefix=team")));
  rig.host.ble_generation = 2;
  rig.config->service(rig.now);
  CHECK(!rig.config->draft_open());
  rig.host.ble_generation = 1;
  // A kind change wipes the other kind's keys and its secret.
  CHECK(ok(rig.set(kBle, kAwsBody + "up.commit=1")));
  CHECK(rig.config->generation() == 2 && !rig.store.nvs.contains("sckey_a") &&
        rig.store.nvs.contains("s3kid_a") && rig.store.nvs.contains("s3sec_a"));
  // A kind change needs the new secrets again.
  CHECK(ok(rig.set(kBle, "up.kind=sourcecoop\nup.sc.account=walkthru-earth\n"
                         "up.sc.product=opensensor-space\n"
                         "up.sc.service_account=example--board")));
  CHECK(invalid(rig.set(kBle, "up.commit=1"), "up.sc.key"));
  CHECK(ok(rig.set(kBle, "up.discard=1")));
  // up.test and up.retry go to the task.
  CHECK(ok(rig.set(kLan, "up.test=1")) && rig.host.tests == 1);
  rig.host.busy = true;
  CHECK(refused(rig.set(kLan, "up.test=1"), conf::Code::Busy, "up-test"));
  // Forget erases the target, its secrets and its CA, from any link.
  CHECK(ok(rig.set(kLan, "up.forget=1")));
  CHECK(rig.config->generation() == 3 && !rig.config->on() &&
        !rig.config->complete() && rig.store.nvs.size() == 1 &&
        rig.store.nvs.contains("cfg"));
  CHECK(rig.page(8).find("\"kind\":null") != std::string::npos);
  CHECK(rig.config->load(t).error() == LoadError::NoTarget);
}

// All keys of a hosted Thing (#336), as the owner types them in the app.
void test_config_hosted(const Target &where) {
  Rig rig;
  rig.host.owner = "Osu air sensor owner";
  rig.config->boot();
  const std::string id(where.product);
  CHECK(ok(rig.set(kBle, "up.kind=sourcecoop\nup.sc.account=walkthru-earth\n"
                         "up.sc.product=" +
                             id + "\nup.sc.service_account=" +
                             std::string(kHostedServiceAccount))));
  CHECK(ok(rig.set(kBle, "up.prefix=" + std::string(where.prefix))));
  CHECK(ok(rig.set(kBle, "up.host_name=" + std::string(kHostedHostName) +
                             "\nup.host_url=" + std::string(kHostedHostUrl))));
  CHECK(ok(rig.set(kBle, "up.sc.key=" + std::string(kScKey))));
  // The host is not the owner, so a mirror needs the page of its source.
  CHECK(invalid(rig.set(kBle, "up.commit=1"), "up.source_url"));
  CHECK(ok(rig.set(kBle, "up.source_url=" + std::string(kHostedSourceUrl))));
  CHECK(ok(rig.set(kBle, "up.commit=1")));
  CHECK(rig.config->complete() && rig.config->generation() == 1);
  CHECK(rig.page(8).find("\"sc\":{\"account\":\"walkthru-earth\",\"product\":"
                         "\"" +
                         id + "\",\"service_account\":\"" +
                         std::string(kHostedServiceAccount) +
                         "\",\"key_set\":1}") != std::string::npos);
  StoredTarget t;
  CHECK(rig.config->load(t).has_value());
  CHECK(t.prefix.view() == where.prefix &&
        t.source_url.view() == kHostedSourceUrl &&
        t.host_name.view() == kHostedHostName &&
        t.host_url.view() == kHostedHostUrl);
  CHECK(target_ledger(t.target()) == target_ledger(where));
  CHECK(rig.config->collection_state("Osu air sensor owner", "") ==
        CollectionState::Ok);
  // The same key again, after its expiry was extended, changes nothing. So it
  // does not clear a stop, up.retry does.
  CHECK(ok(rig.set(kBle, "up.sc.key=" + std::string(kScKey))));
  CHECK(ok(rig.set(kBle, "up.commit=1")));
  CHECK(rig.config->generation() == 1);
}

void test_config_generic_az_ca_and_mirror() {
  Rig rig;
  rig.config->boot();
  // A LAN MinIO over http needs http_lan and a private IPv4 literal.
  const std::string generic =
      "up.kind=s3\nup.endpoint=http://192.168.1.20:9000\n"
      "up.s3.bucket=opensensor\nup.s3.key_id=" +
      std::string(kKeyId) + "\nup.s3.secret=" + std::string(kSecret) + "\n";
  CHECK(invalid(rig.set(kBle, generic + "up.commit=1"), "up.s3.http_lan"));
  // A refused request leaves no draft behind.
  CHECK(!rig.config->draft_open());
  CHECK(ok(rig.set(kBle, generic)));
  CHECK(invalid(rig.set(kBle, "up.commit=1"), "up.s3.http_lan"));
  CHECK(rig.config->draft_open());
  CHECK(ok(rig.set(kBle, "up.s3.http_lan=1\nup.commit=1")));
  CHECK(rig.page(9) == "{\"up\":{\"endpoint\":\"http://192.168.1.20:9000\","
                       "\"public_endpoint\":\"\"}}");
  CHECK(invalid(rig.set(kBle, "up.endpoint=http://192.168.01.20"),
                "up.endpoint"));
  // Azure with the SAS split over two lines, its se on page 8.
  const std::string az = "up.kind=azure_sas\nup.az.account=acct\n"
                         "up.az.container=opensensor\nup.az.sas=" +
                         std::string(kSas.substr(0, 40));
  CHECK(ok(rig.set(kBle, az)));
  CHECK(ok(rig.set(kBle, "up.az.sas.add=" + std::string(kSas.substr(40)))));
  CHECK(ok(rig.set(kBle, "up.commit=1")));
  CHECK(rig.page(8).ends_with(
      "\"az\":{\"account\":\"acct\",\"container\":\"opensensor\","
      "\"sas_set\":1,\"se\":1798761599}}}"));
  StoredTarget t;
  CHECK(rig.config->load(t) && t.sas.view() == kSas &&
        !rig.store.nvs.contains("s3kid_a"));
  // An .add with no base in the draft names the base key.
  CHECK(invalid(rig.set(kBle, "up.az.sas.add=x"), "up.az.sas"));
  // A stored access policy SAS has no se.
  CHECK(ok(
      rig.set(kBle, "up.az.sas=" + std::string(kPolicySas) + "\nup.commit=1")));
  CHECK(rig.page(8).ends_with("\"sas_set\":1,\"se\":null}}}"));
  // An expired SAS fails at commit with a known clock.
  rig.host.utc = 1798761600;
  CHECK(
      invalid(rig.set(kBle, "up.az.sas=" + std::string(kSas) + "\nup.commit=1"),
              "up.az.sas"));
  rig.host.utc = 1793059200;
  CHECK(ok(rig.set(kBle, "up.discard=1")));

  // A CA for an s3 target, one or two blocks.
  CHECK(ok(rig.set(kBle, kAwsBody)));
  const std::string ca = base64(pem(2));
  CHECK(ca.size() > 3 * conf::kMaxPart);
  CHECK(ok(rig.set(kBle, "up.ca=" + ca.substr(0, conf::kMaxPart))));
  for (std::size_t at = conf::kMaxPart; at < ca.size(); at += conf::kMaxPart)
    CHECK(ok(rig.set(kBle, "up.ca.add=" + ca.substr(at, conf::kMaxPart))));
  CHECK(ok(rig.set(kBle, "up.commit=1")));
  CHECK(rig.page(8).find("\"ca_set\":1,\"ca_sha256\":\"") != std::string::npos);
  CHECK(rig.config->load(t) && t.ca_pem.view() == pem(2) &&
        rig.store.ca.contains(1));
  // A third block, a bad certificate and a CA with no flash are refused.
  CHECK(invalid(
      rig.set(kBle, "up.ca=" + base64(pem(1, '\x31', 0)) + "\nup.commit=1"),
      "up.ca"));
  CHECK(ok(rig.set(kBle, "up.discard=1")));
  const std::string three = base64(pem(3, '\x30', 0));
  CHECK(three.size() > conf::kMaxPart && three.size() <= 2 * conf::kMaxPart);
  CHECK(ok(rig.set(kBle, "up.ca=" + three.substr(0, conf::kMaxPart))));
  CHECK(ok(rig.set(kBle, "up.ca.add=" + three.substr(conf::kMaxPart))));
  CHECK(invalid(rig.set(kBle, "up.commit=1"), "up.ca"));
  CHECK(ok(rig.set(kBle, "up.discard=1")));
  // The header line must end in a line break, as the TLS client reads it.
  const std::string header = "-----BEGIN CERTIFICATE-----";
  std::string joined = pem(1, '\x30', 0);
  joined.erase(header.size(), 1);
  CHECK(invalid(rig.set(kBle, "up.ca=" + base64(joined) + "\nup.commit=1"),
                "up.ca"));
  CHECK(ok(rig.set(kBle, "up.discard=1")));
  std::string crlf = pem(1, '\x30', 0);
  crlf.insert(header.size(), " \r");
  CHECK(ok(rig.set(kBle, "up.ca=" + base64(crlf) + "\nup.commit=1")));
  rig.store.flash = false;
  CHECK(invalid(rig.set(kBle, "up.ca=" + base64(pem(1, '\x30', 0))), "up.ca"));
  rig.store.flash = true;
  // Clearing it removes the file after the commit.
  CHECK(ok(rig.set(kBle, "up.ca=\nup.commit=1")));
  CHECK(rig.store.ca.empty() &&
        rig.page(8).find("\"ca_set\":0,\"ca_sha256\":\"\"") !=
            std::string::npos);

  // A mirror needs source_url. The owner's own host does not.
  CHECK(ok(
      rig.set(kBle, "up.host_name=Other Org\nup.host_url=https://o.example")));
  CHECK(invalid(rig.set(kBle, "up.commit=1"), "up.source_url"));
  CHECK(ok(rig.set(kBle, "up.host_name= walkthru.earth \nup.commit=1")));
  CHECK(invalid(rig.set(kBle, "up.host_url=\nup.commit=1"), "up.host_url"));
  CHECK(ok(rig.set(kBle, "up.discard=1")));
  CHECK(rig.page(12) == "{\"up\":{\"host_name\":\" walkthru.earth \","
                        "\"host_url\":\"https://o.example\"}}");
  // up.commit asks for source_url by the engine's rule (#287). A control byte
  // never passes provider_ok, so those names go on the owner side.
  rig.host.owner = kMirrorOwner;
  for (const MirrorName &m : kMirrorNames) {
    const bool control = std::ranges::any_of(
        m.host, [](char c) { return static_cast<unsigned char>(c) < 0x20; });
    std::string host(m.host);
    if (control) {
      rig.host.owner = m.host;
      host = kMirrorOwner;
    }
    const auto r = rig.set(kBle, "up.host_name=" + host +
                                     "\nup.host_url=https://o.example"
                                     "\nup.commit=1");
    CHECK(m.owner ? ok(r) : invalid(r, "up.source_url"));
    CHECK(ok(rig.set(kBle, "up.discard=1")));
    rig.host.owner = kMirrorOwner;
  }
  rig.host.owner = "Walkthru.Earth";
}

// GCS has no region or style of its own, page 8 still lists every s3 key.
void test_config_gcs_page() {
  Rig rig;
  rig.config->boot();
  CHECK(ok(rig.set(kBle,
                   "up.kind=s3\nup.s3.flavor=gcs\nup.s3.bucket=opensensor-gcs\n"
                   "up.s3.key_id=GOOGEXAMPLEEXAMPLE\nup.s3.secret=" +
                       std::string(kSecret) + "\nup.commit=1")));
  CHECK(rig.page(8).ends_with(
      "\"s3\":{\"flavor\":\"gcs\",\"region\":\"us-east-1\",\"bucket\":"
      "\"opensensor-gcs\",\"style\":\"path\",\"http_lan\":0,"
      "\"key_id_set\":1,\"secret_set\":1}}}"));
  CHECK(invalid(rig.set(kBle, "up.s3.style=virtual"), "up.s3.style"));
  CHECK(invalid(rig.set(kBle, "up.s3.http_lan=1"), "up.s3.http_lan"));
}

// The PEM body rule of the pinned mbedtls_base64_decode
// (tf-psa-crypto/utilities/base64.c, Mbed TLS 4.1.1), one case per
// character on each side (#285). "TWFu" is "Man", "TWE=" is "Ma".
std::optional<std::string> pem_body(std::string_view in) {
  std::array<std::uint8_t, 16> out{};
  const auto n = conf::pem_body_decode(in, out);
  if (!n)
    return std::nullopt;
  return std::string(reinterpret_cast<const char *>(out.data()), *n);
}

void test_config_pem_body() {
  // Line ends, LF and CRLF, blank lines and a body with no line end.
  CHECK(pem_body("TWFu\nTWE=\n") == "ManMa");
  CHECK(pem_body("TWFu\r\nTWE=\r\n") == "ManMa");
  CHECK(pem_body("\n\r\n\nTWFu\n\n") == "Man");
  CHECK(pem_body("TWFuTWE=") == "ManMa");
  CHECK(pem_body("TW\nFu") == "Man");
  CHECK(pem_body("TWE\n=") == "Ma");
  // Spaces right before a line end or at the end of the body.
  CHECK(pem_body("TWFu \nTWE=") == "ManMa");
  CHECK(pem_body("TWFu  \r\nTWE=") == "ManMa");
  CHECK(pem_body("TWFu\nTWE=   ") == "ManMa");
  CHECK(pem_body("   ") == "");
  CHECK(pem_body("TWFu\n  \nTWE=") == "ManMa");
  CHECK(pem_body("TWFu\n \r\nTWE=") == "ManMa");
  CHECK(pem_body("") == "");
  // A space inside a line, at the start of a line or of the body.
  CHECK(!pem_body("TW Fu"));
  CHECK(!pem_body("TWFu\n TWE="));
  CHECK(!pem_body(" TWFu"));
  CHECK(!pem_body("TWFu\r\n TWE="));
  // A tab anywhere.
  CHECK(!pem_body("TW\tFu"));
  CHECK(!pem_body("TWFu\t\nTWE="));
  CHECK(!pem_body("\tTWFu"));
  CHECK(!pem_body("TWFu\t"));
  CHECK(!pem_body("TWFu \t\n"));
  // A bare CR, inside, before another CR, at the end and after spaces.
  CHECK(!pem_body("TWFu\rTWE="));
  CHECK(!pem_body("TWFu\r\r\nTWE="));
  CHECK(!pem_body("TWFu\r"));
  CHECK(!pem_body("TWFu \r"));
  CHECK(!pem_body("\rTWFu"));
  // Other whitespace and bytes outside the alphabet.
  CHECK(!pem_body("TWFu\f"));
  CHECK(!pem_body("TWFu\v"));
  CHECK(!pem_body("TW-u"));
  CHECK(!pem_body("TWF\xc3\xa9"));
  CHECK(!pem_body(std::string_view("TW\0u", 4)));
  // Padding, whole quads and the output size.
  CHECK(pem_body("TQ==") == "M");
  CHECK(!pem_body("TQ==="));
  CHECK(!pem_body("T==="));
  CHECK(!pem_body("TQ==TWFu"));
  CHECK(!pem_body("TQ=a"));
  CHECK(!pem_body("TWF"));
  CHECK(!pem_body("TWFuT"));
  CHECK(!pem_body("TWFuTQ="));
  std::array<std::uint8_t, 2> small{};
  CHECK(!conf::pem_body_decode("TWFu", small));
  // mbedtls ignores the bits below the last byte, the up.ca wire form does
  // not.
  CHECK(pem_body("TR==") == "M");
  std::array<std::uint8_t, 4> wire{};
  CHECK(!conf::base64_decode("TR==", wire));
  CHECK(!conf::base64_decode("TQ==\n", wire));
  CHECK(conf::base64_decode("TQ==", wire) == 1U);

  // Through a commit, a CA the TLS client reads is stored and one it
  // refuses answers up.ca.
  Rig rig;
  rig.config->boot();
  CHECK(ok(rig.set(kBle, kAwsBody + "up.commit=1")));
  const std::string one = pem(1, '\x30', 60);
  const std::size_t footer = one.find("\n-----END");
  const auto commit_ca = [&](const std::string &text) {
    const auto r = rig.set(kBle, "up.ca=" + base64(text) + "\nup.commit=1");
    if (!ok(r))
      CHECK(ok(rig.set(kBle, "up.discard=1")));
    return r;
  };
  std::string crlf;
  for (const char c : one)
    crlf += c == '\n' ? std::string("\r\n") : std::string(1, c);
  CHECK(ok(commit_ca(crlf)));
  std::string spaced = one;
  spaced.insert(footer, "  ");
  CHECK(ok(commit_ca(spaced)));
  std::string tab = one;
  tab.insert(footer, "\t");
  CHECK(invalid(commit_ca(tab), "up.ca"));
  // A CR right before the footer's LF is CRLF, so the bare one goes inside.
  std::string bare_cr = one;
  bare_cr.insert(footer - 4, "\r");
  CHECK(invalid(commit_ca(bare_cr), "up.ca"));
  std::string inner = one;
  inner.insert(footer - 8, " ");
  CHECK(invalid(commit_ca(inner), "up.ca"));
  std::string leading = one;
  leading.insert(one.find('\n') + 1, " ");
  CHECK(invalid(commit_ca(leading), "up.ca"));
  // The good CA stays.
  StoredTarget t;
  CHECK(rig.config->load(t) && t.ca_pem.view() == spaced);
}

void test_config_persistence() {
  Rig rig;
  rig.config->boot();
  CHECK(ok(rig.set(kBle, kAwsBody + "up.commit=1\nup.on=1")));
  // A cfg write that lands but reports failure is a commit.
  rig.store.uncertain = "cfg";
  CHECK(ok(rig.set(kBle, "up.s3.bucket=opensensor-two\nup.commit=1")));
  CHECK(rig.config->generation() == 2 &&
        rig.page(8).find("opensensor-two") != std::string::npos);
  // One that never lands keeps the old target and drops the new slot.
  rig.store.fail = "cfg";
  CHECK(invalid(rig.set(kBle, "up.s3.secret=EXAMPLEsecretEXAMPLEsecret\n"
                              "up.commit=1"),
                "nvs"));
  CHECK(rig.config->generation() == 2 && !rig.store.nvs.contains("s3sec_b") &&
        rig.config->complete());
  // A failed slot write changes nothing.
  rig.store.fail = "s3sec_b";
  CHECK(invalid(rig.set(kBle, "up.s3.secret=EXAMPLEsecretEXAMPLEsecret\n"
                              "up.commit=1"),
                "nvs"));
  CHECK(rig.config->generation() == 2 && rig.config->complete());
  // Boot erases what cfg does not name.
  rig.store.nvs["s3kid_b"] = {1, 2, 3};
  rig.store.nvs["sckey_a"] = {1, 2, 3};
  rig.store.ca[2] = {1};
  rig.store.tmp = {"ca_a.pem.tmp"};
  rig.reboot();
  CHECK(!rig.store.nvs.contains("s3kid_b") &&
        !rig.store.nvs.contains("sckey_a") && rig.store.ca.empty() &&
        rig.store.tmp.empty() && rig.config->complete());
  // A slot that fails its CRC makes the target incomplete, nothing uploads
  // and nothing is erased, not even a slot cfg does not name.
  rig.store.nvs["s3sec_a"][0] ^= 1;
  rig.store.nvs["sckey_b"] = {1, 2, 3};
  rig.reboot();
  StoredTarget t;
  CHECK(rig.store.nvs.contains("sckey_b"));
  CHECK(!rig.config->complete() && rig.config->on() &&
        rig.config->load(t).error() == LoadError::Damaged &&
        rig.page(8).find("\"complete\":0") != std::string::npos);
  // A damaged cfg erases nothing and loads nothing.
  rig.store.nvs["cfg"][5] ^= 1;
  const auto before = rig.store.nvs;
  rig.reboot();
  CHECK(rig.store.nvs == before &&
        rig.config->load(t).error() == LoadError::Damaged &&
        rig.page(8).find("\"kind\":null") != std::string::npos);
  // Forget recovers it.
  CHECK(ok(rig.set(kBle, "up.forget=1")) && rig.store.nvs.size() == 1);

  // An unreadable cfg at boot leaves its slots unknown. A commit, up.on and
  // up.forget answer nvs and touch nothing until cfg reads again.
  CHECK(ok(rig.set(kBle, kAwsBody + "up.commit=1")) && rig.config->complete());
  auto kept = rig.store.nvs;
  rig.store.unreadable = {"cfg"};
  rig.reboot();
  const std::string other_body =
      std::string("up.kind=s3\nup.s3.flavor=aws\n") +
      "up.s3.region=eu-central-1\nup.s3.bucket=opensensor-test\n"
      "up.s3.style=virtual\nup.s3.key_id=" +
      std::string(kKeyId) + "\nup.s3.secret=EXAMPLEotherSecret0123\n";
  CHECK(invalid(rig.set(kBle, other_body + "up.commit=1"), "nvs"));
  CHECK(invalid(rig.set(kBle, "up.on=0"), "nvs"));
  CHECK(invalid(rig.set(kBle, "up.forget=1"), "nvs"));
  CHECK(rig.store.nvs == kept);
  rig.store.unreadable.clear();
  CHECK(ok(rig.set(kBle, other_body + "up.commit=1")) &&
        rig.config->complete());
  // A cfg write that lands but cannot be read back leaves cfg unknown the
  // same way. The next commit reads it again before it picks a slot, so the
  // slots the landed cfg names survive.
  rig.store.blind = "cfg";
  CHECK(invalid(rig.set(kBle, kAwsBody + "up.commit=1"), "nvs"));
  CHECK(invalid(rig.set(kBle, other_body + "up.commit=1"), "nvs"));
  rig.store.unreadable.clear();
  rig.reboot();
  CHECK(rig.config->complete() && rig.config->load(t).has_value() &&
        t.secret.view() == kSecret);
  CHECK(ok(rig.set(kBle, other_body + "up.commit=1")) &&
        rig.config->complete());
  rig.reboot();
  CHECK(rig.config->complete() && rig.config->load(t).has_value() &&
        t.secret.view() == "EXAMPLEotherSecret0123");

  // A slot that would not read at boot comes back when the same commit is
  // sent again, with no reboot.
  const std::string held =
      rig.store.nvs.contains("s3sec_a") ? "s3sec_a" : "s3sec_b";
  rig.store.unreadable = {held};
  rig.reboot();
  CHECK(!rig.config->complete());
  rig.store.unreadable.clear();
  CHECK(ok(rig.set(kBle, other_body + "up.commit=1")) &&
        rig.config->complete());

  // A forget whose slot will not erase still drops the target, answers nvs
  // and erases it when sent again.
  rig.store.stuck = held;
  CHECK(invalid(rig.set(kBle, "up.forget=1"), "nvs"));
  CHECK(rig.page(8).find("\"kind\":null") != std::string::npos &&
        rig.store.nvs.contains(held));
  rig.store.stuck.clear();
  CHECK(ok(rig.set(kBle, "up.forget=1")) && rig.store.nvs.size() == 1);

  // The cfg record round trips and its widest form fits kCfgMax.
  conf::Record r{};
  r.on = true;
  r.gen = 0xffffffffU;
  r.plain.kind = conf::Kind::S3;
  r.plain.flavor = S3Flavor::Generic;
  r.plain.style = AddressStyle::VirtualHost;
  r.plain.create_only = CreateOnlyMode::Off;
  r.plain.http_lan = true;
  CHECK(r.plain.endpoint.set(std::string(kMaxEndpoint, 'e')) &&
        r.plain.public_endpoint.set(std::string(kMaxPublicEndpoint, 'o')) &&
        r.plain.region.set(std::string(kMaxRegion, 'r')) &&
        r.plain.bucket.set(std::string(kMaxBucket, 'b')) &&
        r.plain.prefix.set(std::string(kMaxTargetPrefix, 'p')) &&
        r.plain.source_url.set(std::string(conf::kMaxSourceUrl, 's')) &&
        r.plain.host_name.set(std::string(conf::kMaxHostName, 'h')) &&
        r.plain.host_url.set(std::string(conf::kMaxHostUrl, 'u')));
  r.secrets[0] = {.slot = conf::Slot::B, .size = 128, .crc = 0x01020304};
  r.ca = {.slot = conf::Slot::A, .size = 4096, .crc = 7, .sha256 = {9}};
  std::array<std::uint8_t, conf::kCfgMax> bytes{};
  const std::size_t n = conf::encode_record(r, bytes);
  CHECK(n == 780 && n == conf::kCfgMax);
  conf::Record back{};
  CHECK(conf::decode_record(std::span(bytes).first(n), back));
  CHECK(back.gen == r.gen && back.on && back.plain.style == r.plain.style &&
        back.plain.create_only == CreateOnlyMode::Off && back.plain.http_lan &&
        back.plain.host_url.view() == r.plain.host_url.view() &&
        back.plain.public_endpoint.view() == r.plain.public_endpoint.view() &&
        back.secrets[0].crc == 0x01020304 && back.ca.sha256[0] == 9);
  bytes[n - 1] ^= 1;
  CHECK(!conf::decode_record(std::span(bytes).first(n), back));
}

// The verify-284 review points.
void test_config_review_284() {
  // 1. The review's probe. A slot fails its read at boot, so the engine
  // stops with err config. The same commit once the slot reads again and
  // up.retry move the engine on with no reboot.
  {
    Rig rig;
    rig.config->boot();
    CHECK(ok(rig.set(kBle, kAwsBody + "up.commit=1\nup.on=1")));
    struct Source final : TargetSource {
      explicit Source(Rig &r) : rig(r) {}
      Rig &rig;
      std::uint32_t generation() const override {
        return rig.config->generation();
      }
      std::uint32_t reloads() const override { return rig.config->reloads(); }
      bool on() const override { return rig.config->on(); }
      std::expected<void, LoadError> load(StoredTarget &out) override {
        return rig.config->load(out);
      }
    };
    const std::string held =
        rig.store.nvs.contains("s3sec_a") ? "s3sec_a" : "s3sec_b";
    rig.store.unreadable = {held};
    rig.reboot();
    CHECK(!rig.config->complete());
    RefSha256 hash;
    MemFs fs;
    FakeCloud cloud;
    FakeStorage storage(fs);
    Source source(rig);
    Engine e(kDevConfig, source, hash, cloud, storage);
    Environment offline = running();
    offline.network_up = false;
    CHECK(e.step(offline).state == State::Stopped &&
          e.status().err == ErrClass::Config);
    rig.store.unreadable.clear();
    const std::uint32_t gen = rig.config->generation();
    CHECK(ok(rig.set(kBle, kAwsBody + "up.commit=1")));
    CHECK(rig.config->generation() == gen && rig.config->complete());
    CHECK(ok(rig.set(kBle, "up.retry=1")) && rig.host.retries == 1);
    e.request_retry();
    CHECK(e.step(offline).state == State::WaitNetwork &&
          e.status().err == ErrClass::None);
    CHECK(cloud.sts_calls == 0 && cloud.put_calls == 0);
  }

  // 2. A BLE request is judged by the link it arrived on.
  CHECK(conf::ble_link_authenticated(5, 5, true, 5, true));
  // A newer link answers for none of the old link's requests.
  CHECK(!conf::ble_link_authenticated(5, 6, true, 6, true));
  // A link that changed while its state was read.
  CHECK(!conf::ble_link_authenticated(5, 5, true, 6, true));
  CHECK(!conf::ble_link_authenticated(5, 4, true, 5, true));
  CHECK(!conf::ble_link_authenticated(5, 5, false, 5, true));
  // No PIN pairing mode, no secrets.
  CHECK(!conf::ble_link_authenticated(5, 5, true, 5, false));

  // 3. A generic S3 endpoint that moves over a link that may not carry
  // secrets drops key_id and secret in the same commit (lead decision
  // 2026-12-17). Authenticated BLE keeps them.
  {
    Rig rig;
    rig.config->boot();
    const std::string keys = "up.s3.key_id=" + std::string(kKeyId) +
                             "\nup.s3.secret=" + std::string(kSecret) + "\n";
    CHECK(ok(rig.set(kBle, "up.kind=s3\nup.endpoint=https://minio.example.org"
                           "\nup.s3.bucket=opensensor\n" +
                               keys + "up.commit=1\nup.on=1")));
    CHECK(rig.config->complete());
    CHECK(
        ok(rig.set(kBle, "up.endpoint=https://two.example.org\nup.commit=1")));
    CHECK(rig.config->complete() &&
          rig.page(8).find("\"key_id_set\":1,\"secret_set\":1") !=
              std::string::npos);
    const auto slots = [&] {
      return std::ranges::count_if(rig.store.nvs, [](const auto &entry) {
        return entry.first.starts_with("s3kid") ||
               entry.first.starts_with("s3sec");
      });
    };
    CHECK(slots() == 2);
    // up.on=1 in the same request would turn on a target with no keys.
    CHECK(invalid(rig.set(kLan, "up.endpoint=https://three.example.org\n"
                                "up.commit=1\nup.on=1"),
                  "up.on"));
    CHECK(rig.config->complete() && slots() == 2);
    for (const conf::Caller &caller : {kLan, kConsole, kBleOpen}) {
      const std::uint32_t gen = rig.config->generation();
      CHECK(ok(rig.set(caller,
                       "up.endpoint=https://three.example.org\nup.commit=1")));
      CHECK(rig.config->generation() == gen + 1 && !rig.config->complete() &&
            rig.config->on() && slots() == 0);
      const std::string page = rig.page(8);
      CHECK(page.find("\"complete\":0") != std::string::npos &&
            page.find("\"key_id_set\":0,\"secret_set\":0") !=
                std::string::npos);
      CHECK(rig.page(9).find("three.example.org") != std::string::npos);
      StoredTarget t;
      CHECK(rig.config->load(t).error() == LoadError::Damaged);
      // With no keys, a commit from that link that keeps the endpoint
      // names the missing key.
      CHECK(invalid(rig.set(caller, "up.s3.bucket=opensensor-two\nup.commit=1"),
                    "up.s3.key_id"));
      // The keys over authenticated BLE complete it again.
      CHECK(ok(rig.set(kBle, keys + "up.commit=1")));
      CHECK(rig.config->complete() && slots() == 2);
      CHECK(ok(rig.set(kBle, "up.endpoint=https://minio.example.org\n"
                             "up.commit=1")));
      CHECK(rig.config->complete());
    }
  }

  // 4. A forget while the flash volume is not mounted answers nvs, as the
  // CA file may still be there. It drops the target all the same.
  {
    Rig rig;
    rig.config->boot();
    CHECK(ok(rig.set(kBle, kAwsBody + "up.ca=" + base64(pem(1, '\x30', 0)) +
                               "\nup.commit=1")));
    CHECK(!rig.store.ca.empty());
    rig.store.flash = false;
    CHECK(invalid(rig.set(kBle, "up.forget=1"), "nvs"));
    CHECK(rig.page(8).find("\"kind\":null") != std::string::npos &&
          !rig.store.ca.empty());
    rig.store.flash = true;
    CHECK(ok(rig.set(kBle, "up.forget=1")) && rig.store.ca.empty());
  }

  // 5. A CA file that no longer matches leaves a target load() calls damaged,
  // so no task starts for it (#297).
  {
    Rig rig;
    rig.config->boot();
    CHECK(ok(rig.set(kBle, kAwsBody + "up.ca=" + base64(pem(1, '\x30', 0)) +
                               "\nup.commit=1")));
    CHECK(rig.config->target_state() == TargetState::Ready);
    for (auto &[slot, bytes] : rig.store.ca)
      bytes.back() ^= 1;
    rig.reboot();
    CHECK(rig.config->target_state() == TargetState::Damaged);
  }
}

void test_config_values_and_worst_pages() {
  CHECK(conf::sc_key_ok(kScKey));
  std::string bad(kScKey);
  bad.back() = bad.back() == '5' ? '6' : '5';
  CHECK(!conf::sc_key_ok(bad) && !conf::sc_key_ok(kScKey.substr(1)) &&
        !conf::sc_key_ok("<sck-key>"));
  CHECK(conf::service_account_ok("example--board") &&
        !conf::service_account_ok("example-board") &&
        !conf::service_account_ok("e--board") &&
        !conf::service_account_ok("example---board") &&
        !conf::service_account_ok("Example--board"));
  CHECK(conf::secret_ok("12345678") && !conf::secret_ok("1234567") &&
        !conf::secret_ok(std::string(129, 'a')) &&
        !conf::secret_ok("1234 5678"));
  CHECK(conf::known_detail("up.s3.secret") && conf::known_detail("up-draft") &&
        !conf::known_detail("up.s3.secretX") && !conf::known_detail("psk"));
  CHECK(conf::slot_key(conf::SecretId::Sas, conf::Slot::B) == "azsas_b" &&
        conf::slot_key(conf::SecretId::KeyId, conf::Slot::None).empty());

  // Worst cases, the protocol doc's numbers.
  Rig rig;
  rig.config->boot();
  const std::string account(kMaxScAccount, 'a');
  const std::string product(kMaxProduct, 'p');
  const std::string service =
      std::string(40, 'o') + "--" + std::string(40, 'n');
  CHECK(ok(rig.set(kBle, "up.kind=sourcecoop\nup.sc.account=" + account +
                             "\nup.sc.product=" + product +
                             "\nup.sc.service_account=" + service)));
  const std::string prefix = std::string(63, 'p') + "/" + std::string(64, 'q');
  CHECK(prefix.size() == kMaxTargetPrefix);
  const std::string url = "https://" + std::string(88, 'u');
  const std::string name(conf::kMaxHostName, '"');
  rig.host.owner = name;
  CHECK(ok(rig.set(kBle, "up.prefix=" + prefix + "\nup.source_url=" + url)));
  CHECK(ok(rig.set(kBle, "up.host_name=" + name + "\nup.host_url=" + url)));
  CHECK(ok(rig.set(kBle, "up.create_only=header\nup.sc.key=" +
                             std::string(kScKey) + "\nup.commit=1")));
  CHECK(rig.page(8).size() < 392 && rig.page(10).size() == 260 &&
        rig.page(12).size() == 261);
  // gen at its widest.
  conf::Record wide{};
  std::array<std::uint8_t, conf::kCfgMax> bytes{};
  const auto cfg = rig.store.nvs["cfg"];
  CHECK(conf::decode_record(cfg, wide));
  wide.gen = 4294967295U;
  wide.on = true;
  const std::size_t n = conf::encode_record(wide, bytes);
  rig.store.nvs["cfg"].assign(bytes.begin(), bytes.begin() + n);
  rig.reboot();
  CHECK(ok(rig.set(kBle, "up.prefix=x")));
  // 392 less the 16 hex of ca_sha256, as only an s3 target takes a CA.
  CHECK(rig.page(8).size() == 392 - 16);
  Rig s3;
  s3.config->boot();
  const std::string endpoint = "https://" + std::string(63, 'e') + "." +
                               std::string(kMaxEndpoint - 72, 'f');
  CHECK(endpoint.size() == kMaxEndpoint);
  const std::string public_endpoint = "https://" + std::string(63, 'e') + "." +
                                      std::string(kMaxPublicEndpoint - 72, 'f');
  CHECK(public_endpoint.size() == kMaxPublicEndpoint);
  CHECK(ok(s3.set(kBle, "up.kind=s3\nup.endpoint=" + endpoint +
                            "\nup.public_endpoint=" + public_endpoint +
                            "\nup.s3.bucket=opensensor\nup.s3.key_id=" +
                            std::string(kKeyId) + "\nup.s3.secret=" +
                            std::string(kSecret) + "\nup.commit=1")));
  CHECK(s3.page(9).size() == 267);
}

// up.public_endpoint on the wire, its commit, its storage and page 9 (#336).
void test_config_public_endpoint() {
  const std::string keys = "up.s3.key_id=" + std::string(kKeyId) +
                           "\nup.s3.secret=" + std::string(kSecret) + "\n";
  const std::string base = "up.kind=s3\nup.endpoint=https://upload.example.org"
                           "\nup.s3.region=us-west-2\nup.s3.bucket=my-org\n"
                           "up.prefix=air/dev\n" +
                           keys;
  const std::string coop = "up.public_endpoint=https://data.source.coop";
  const std::string kName = "up.public_endpoint";

  // Every golden target over the wire. An accepted one publishes the same
  // from the stored target. A refused one names the key.
  int refused = 0;
  for (const Golden &g : golden_targets) {
    std::string endpoint;
    const Target t = g.target(endpoint);
    const std::string value = kName + "=" + std::string(t.public_endpoint);
    const bool generic =
        t.kind == TargetKind::S3 && t.flavor == S3Flavor::Generic;
    Rig rig;
    rig.config->boot();
    if (!generic) {
      if (g.accepted)
        continue;
      if (bad_region(t)) {
        CHECK(invalid(
            rig.set(kBle,
                    "up.kind=s3\nup.s3.flavor=" + std::string(g.get("flavor")) +
                        "\nup.s3.region=" + std::string(t.region)),
            "up.s3.region"));
        ++refused;
        continue;
      }
      // The key belongs to s3 generic alone.
      const std::string kind =
          t.kind == TargetKind::S3
              ? "s3\nup.s3.flavor=" + std::string(g.get("flavor"))
              : std::string(g.get("kind"));
      CHECK(invalid(rig.set(kBle, "up.kind=" + kind + "\n" + value), kName));
      ++refused;
      continue;
    }
    const std::string body =
        "up.kind=s3\n" +
        (endpoint.empty() ? "" : "up.endpoint=" + endpoint + "\n") +
        "up.s3.bucket=" + std::string(t.bucket) + "\nup.s3.region=" +
        std::string(t.region.empty() ? "us-east-1" : t.region) +
        "\nup.prefix=" + std::string(t.prefix) +
        "\nup.s3.http_lan=" + (t.allow_http_lan ? "1" : "0") +
        "\nup.s3.style=" +
        (t.style == AddressStyle::VirtualHost ? "virtual" : "path") + "\n" +
        keys;
    const conf::Reply r = rig.set(kBle, body + value + "\nup.commit=1");
    if (g.accepted) {
      CHECK(ok(r));
      rig.reboot();
      StoredTarget stored;
      CHECK(rig.config->load(stored).has_value());
      CHECK(stored.public_endpoint.view() == t.public_endpoint &&
            published(stored.target()) == published(t));
    } else if (t.region.ends_with('\n') ||
               (!at_source_coop(t) && !bad_region(t) &&
                (t.public_endpoint.empty() ||
                 t.public_endpoint.ends_with('\n')))) {
      // An empty value clears the key and a line break ends the line, so
      // these three texts of the spec cannot be sent.
      CHECK(ok(r));
      ++refused;
    } else {
      CHECK(invalid(r, endpoint.empty()    ? "up.endpoint"
                       : bad_region(t)     ? "up.s3.region"
                       : at_source_coop(t) ? "up.prefix"
                                           : kName));
      CHECK(rig.store.puts == 0);
      ++refused;
    }
  }
  CHECK(refused == 52 - 2);

  Rig rig;
  rig.config->boot();
  CHECK(conf::known_detail(kName));
  // The line check refuses a bad one in a draft, before any commit.
  {
    Rig draft;
    draft.config->boot();
    CHECK(ok(draft.set(kBle, "up.kind=s3")));
    for (const char *bad : {"https://read.example.org/", "http://a.example:80",
                            "https://192.168.1.20", "read.example.org"})
      CHECK(invalid(draft.set(kBle, kName + "=" + bad), kName));
    // A missing product waits for the commit.
    CHECK(ok(draft.set(kBle, coop)));
    CHECK(ok(draft.set(kBle, kName + "=")));
  }
  // A draft with no kind takes only the keys of every target.
  CHECK(invalid(rig.set(kLan, coop), kName));
  // Not required, and a record without it has the bytes it always had.
  CHECK(ok(rig.set(kBle, base + "up.commit=1\nup.on=1")));
  CHECK(rig.config->complete());
  CHECK(rig.page(9) == "{\"up\":{\"endpoint\":\"https://upload.example.org\","
                       "\"public_endpoint\":\"\"}}");
  const auto before = rig.store.nvs["cfg"];
  // No secret and not where the keys sign for, so any link may set it and the
  // stored keys stay.
  for (const conf::Caller &caller : {kLan, kConsole, kBleOpen, kBle}) {
    const std::uint32_t gen = rig.config->generation();
    CHECK(ok(rig.set(caller, coop + "\nup.commit=1")));
    CHECK(rig.config->generation() == gen + 1 && rig.config->complete() &&
          rig.config->on());
    CHECK(rig.page(9) == "{\"up\":{\"endpoint\":\"https://upload.example.org\","
                         "\"public_endpoint\":\"https://data.source.coop\"}}");
    CHECK(rig.store.nvs["cfg"].size() == before.size() + 1 + 24);
    // The same commit again changes nothing.
    const int puts = rig.store.puts;
    CHECK(ok(rig.set(caller, coop + "\nup.commit=1")));
    CHECK(rig.config->generation() == gen + 1 && rig.store.puts == puts);
    // An empty value clears it.
    CHECK(ok(rig.set(caller, kName + "=\nup.commit=1")));
    CHECK(rig.config->generation() == gen + 2 &&
          rig.store.nvs["cfg"].size() == before.size());
  }
  // At source.coop the prefix starts with the product, so it is not empty. The
  // key to fix is up.prefix.
  {
    const std::uint32_t gen = rig.config->generation();
    CHECK(invalid(rig.set(kBle, coop + "\nup.prefix=\nup.commit=1"),
                  "up.prefix"));
    CHECK(rig.config->generation() == gen && rig.config->complete());
    // It comes after up.ca and before up.host_url in the commit order.
    const std::string late = coop + "\nup.prefix=\nup.host_name=Host\n"
                                    "up.host_url=\nup.commit=1";
    CHECK(invalid(rig.set(kBle, late), "up.prefix"));
    CHECK(invalid(rig.set(kBle, "up.ca=AAAA\n" + late), "up.ca"));
    CHECK(ok(rig.set(kBle, "up.public_endpoint=https://read.example.org\n"
                           "up.prefix=\nup.commit=1")));
    CHECK(invalid(rig.set(kBle, coop + "\nup.commit=1"), "up.prefix"));
    CHECK(ok(rig.set(kBle, kName + "=\nup.prefix=air/dev\nup.commit=1")));
  }
  // The commit names it right after up.endpoint and before up.s3.http_lan.
  // The line check refuses a bad one first, so only a stored record gets here.
  {
    conf::Record r{};
    CHECK(conf::decode_record(rig.store.nvs["cfg"], r));
    CHECK(r.plain.public_endpoint.set("https://read.example.org:443") &&
          r.plain.endpoint.set("http://192.168.1.20:9000"));
    std::array<std::uint8_t, conf::kCfgMax> bytes{};
    std::size_t n = conf::encode_record(r, bytes);
    rig.store.nvs["cfg"].assign(bytes.begin(), bytes.begin() + n);
    rig.reboot();
    CHECK(!rig.config->complete());
    CHECK(invalid(rig.set(kBle, "up.prefix=x\nup.commit=1"), kName));
    CHECK(r.plain.endpoint.set("ftp://x"));
    n = conf::encode_record(r, bytes);
    rig.store.nvs["cfg"].assign(bytes.begin(), bytes.begin() + n);
    rig.reboot();
    CHECK(invalid(rig.set(kBle, "up.prefix=x\nup.commit=1"), "up.endpoint"));
  }
  // A new flavour or kind starts without it.
  {
    Rig other;
    other.config->boot();
    CHECK(ok(other.set(kBle, base + coop + "\nup.commit=1")));
    CHECK(ok(other.set(kBle, "up.s3.flavor=aws\nup.s3.bucket=my-org\n" + keys +
                                 "up.commit=1")));
    CHECK(other.page(9) ==
          "{\"up\":{\"endpoint\":\"\",\"public_endpoint\":\"\"}}");
  }
}

// The widest target there is goes through a commit and a restart (#336).
void test_config_widest_target() {
  const auto address = [](std::size_t size, char last) {
    return "https://" + std::string(63, 'e') + "." +
           std::string(size - 72, last);
  };
  const std::string endpoint = address(kMaxEndpoint, 'f');
  const std::string public_endpoint = address(kMaxPublicEndpoint, 'g');
  const std::string region(kMaxRegion, 'r');
  const std::string bucket(kMaxBucket, 'b');
  const std::string prefix =
      std::string(63, 'p') + "/" + std::string(kMaxTargetPrefix - 64, 'q');
  const std::string source_url =
      "https://" + std::string(conf::kMaxSourceUrl - 8, 's');
  const std::string host_name(conf::kMaxHostName, 'h');
  const std::string host_url =
      "https://" + std::string(conf::kMaxHostUrl - 8, 'u');
  const std::string key_id(128, 'K');
  const std::string secret(128, 'S');
  const std::string ca = pem(1, '\x30', 0);

  Rig rig;
  rig.config->boot();
  // A request is at most 511 bytes, so the draft takes several.
  for (const std::string &body :
       {"up.kind=s3\nup.endpoint=" + endpoint +
            "\nup.public_endpoint=" + public_endpoint,
        "up.s3.region=" + region + "\nup.s3.bucket=" + bucket +
            "\nup.s3.style=virtual\nup.s3.http_lan=1\nup.create_only=off\n"
            "up.prefix=" +
            prefix,
        "up.source_url=" + source_url + "\nup.host_name=" + host_name +
            "\nup.host_url=" + host_url,
        "up.s3.key_id=" + key_id + "\nup.s3.secret=" + secret,
        "up.ca=" + base64(ca) + "\nup.commit=1\nup.on=1"}) {
    CHECK(body.size() <= 511);
    CHECK(ok(rig.set(kBle, body)));
  }
  CHECK(rig.store.nvs["cfg"].size() == conf::kCfgMax);
  const std::array pages = {rig.page(8), rig.page(9), rig.page(10),
                            rig.page(12)};
  const auto nvs = rig.store.nvs;

  rig.reboot();
  CHECK(rig.config->complete() && rig.config->on() &&
        rig.config->generation() == 1);
  CHECK(rig.config->target_state() == TargetState::Ready);
  CHECK(pages ==
        (std::array{rig.page(8), rig.page(9), rig.page(10), rig.page(12)}));
  // The start erased nothing of it.
  CHECK(rig.store.nvs == nvs && !rig.store.ca.empty());
  StoredTarget t;
  CHECK(rig.config->load(t).has_value());
  CHECK(t.kind == TargetKind::S3 && t.flavor == S3Flavor::Generic &&
        t.style == AddressStyle::VirtualHost &&
        t.create_only == CreateOnlyMode::Off && t.http_lan);
  CHECK(t.endpoint.view() == endpoint &&
        t.public_endpoint.view() == public_endpoint &&
        t.region.view() == region && t.bucket.view() == bucket &&
        t.prefix.view() == prefix);
  CHECK(t.source_url.view() == source_url && t.host_name.view() == host_name &&
        t.host_url.view() == host_url);
  CHECK(t.key_id.view() == key_id && t.secret.view() == secret &&
        t.ca_pem.view() == ca);
  // It can still be changed and forgotten.
  CHECK(ok(rig.set(kBle, "up.on=0")) && !rig.config->on());
  CHECK(ok(rig.set(kBle, "up.forget=1")) && rig.store.ca.empty());
}

// A target stored by the firmware before up.public_endpoint stays complete.
// These bytes come from encode_record at dc4aa399.
void test_config_record_before_public_endpoint() {
  constexpr std::string_view kStored =
      "4f5355500101070000000108011400e21c27fa02280008600afb00000000000000000000"
      "00000000000000000000000000000000000000000000000000000000001a68747470733a"
      "2f2f75706c6f61642e6578616d706c652e6f72670975732d776573742d32066d792d6f72"
      "67076169722f6465761968747470733a2f2f6578616d706c652e6f72672f7468696e6704"
      "486f73741868747470733a2f2f686f73742e6578616d706c652e6f7267fe29a6de";
  std::vector<std::uint8_t> cfg;
  const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
  for (std::size_t i = 0; i < kStored.size(); i += 2)
    cfg.push_back(static_cast<std::uint8_t>(digit(kStored[i]) * 16 +
                                            digit(kStored[i + 1])));
  Rig rig;
  rig.store.nvs["cfg"] = cfg;
  rig.store.nvs["s3kid_a"] = {kStaticKeyId.begin(), kStaticKeyId.end()};
  rig.store.nvs["s3sec_b"] = {kStaticSecret.begin(), kStaticSecret.end()};
  rig.config->boot();
  CHECK(rig.config->complete() && rig.config->on() &&
        rig.config->generation() == 7 && rig.store.nvs.size() == 3);
  StoredTarget t;
  CHECK(rig.config->load(t).has_value());
  CHECK(t.endpoint.view() == "https://upload.example.org" &&
        t.public_endpoint.view().empty() && t.prefix.view() == "air/dev" &&
        t.create_only == CreateOnlyMode::Header &&
        t.secret.view() == kStaticSecret);
  // Written again without the key it is the same bytes, so the firmware
  // before reads it too.
  conf::Record r{};
  CHECK(conf::decode_record(cfg, r));
  std::array<std::uint8_t, conf::kCfgMax> bytes{};
  const std::size_t n = conf::encode_record(r, bytes);
  CHECK(std::ranges::equal(std::span(bytes).first(n), cfg));
  // With the key it has flag bit 6, which that firmware refuses as damaged,
  // and it erases nothing then.
  constexpr std::size_t kFlags = 11;
  CHECK((bytes[kFlags] & 0xc0) == 0);
  CHECK(r.plain.public_endpoint.set("https://data.source.coop"));
  const std::size_t with = conf::encode_record(r, bytes);
  CHECK(with == n + 25 && (bytes[kFlags] & 0xc0) == 0x40);
  // The bit alone, on another flavour, or with an empty text is damage.
  const auto damaged = [&](std::span<const std::uint8_t> body) {
    std::vector<std::uint8_t> raw(body.begin(), body.end());
    const std::uint32_t sum = opensensor::crc::crc32_finish(
        opensensor::crc::crc32_update(opensensor::crc::kCrc32Init, raw));
    for (int shift = 0; shift < 32; shift += 8)
      raw.push_back(static_cast<std::uint8_t>(sum >> shift));
    conf::Record out{};
    return !conf::decode_record(raw, out);
  };
  std::vector<std::uint8_t> body(bytes.begin(), bytes.begin() + with - 4);
  CHECK(!damaged(body));
  body[kFlags] ^= 0x80;
  CHECK(damaged(body));
  body[kFlags] ^= 0x80 | 0x01; // aws
  CHECK(damaged(body));
  body[kFlags] ^= 0x01;
  const auto at =
      std::ranges::search(body, std::string_view("https://data.source.coop"))
          .begin();
  body.erase(at, at + 24);
  *(at - 1) = 0;
  CHECK(damaged(body));
}

// The ledger id names the destination, never a secret (decision 0006).
void test_ledger_id() {
  const std::uint32_t aws = target_ledger(kAwsTarget);
  CHECK(aws == target_ledger(kAwsTarget));
  Target t = kAwsTarget;
  t.bucket = "opensensor-other";
  CHECK(target_ledger(t) != aws);
  t = kAwsTarget;
  t.prefix = "team";
  CHECK(target_ledger(t) != aws);
  // An AWS bucket name is global, so a region fix keeps the ledger.
  t = kAwsTarget;
  t.region = "us-east-1";
  CHECK(target_ledger(t) == aws);
  CHECK(target_ledger(kMinioTarget) != target_ledger(kGcsTarget));
  t = kMinioTarget;
  t.endpoint = "http://192.168.1.21:9000";
  CHECK(target_ledger(t) != target_ledger(kMinioTarget));
  t = kMinioTarget;
  t.endpoint = "http://192.168.1.20:9001";
  CHECK(target_ledger(t) != target_ledger(kMinioTarget));
  t = kAwsTarget;
  t.create_only = CreateOnlyMode::Off;
  CHECK(target_ledger(t) == aws);
  t = kAwsTarget;
  t.style = AddressStyle::Path;
  CHECK(target_ledger(t) == aws);
  CHECK(target_ledger(kCoopTarget) != target_ledger(kAzureTarget) &&
        target_ledger(kGcsTarget) != aws);
  Target coop = kCoopTarget;
  coop.product = "other";
  CHECK(target_ledger(coop) != target_ledger(kCoopTarget));
}
} // namespace cfgtest

int main(int argc, char **argv) {
  CHECK(argc >= 2);
  read_golden_targets(argv[1]);
  test_header_safe();
  test_scratch_wipe();
  test_sha256_and_hmac();
  test_md5();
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
  test_public_endpoint();
  test_hosted_target();
  test_sas();
  test_requests();
  test_plan();
  test_status();
  test_extent();
  test_item_mobility();
  test_planner();
  test_planner_full_day();
  test_engine_happy_and_rerun();
  test_engine_lost_ledger_is_taken();
  test_sent_put_format();
  test_census_goes_back();
  test_engine_remembered_put();
  test_engine_not_remembered();
  test_engine_remembered_replaced();
  test_engine_lost_answer_first();
  test_engine_collection_mobility();
  test_latest_item_ties();
  test_engine_taken_item();
  test_engine_taken_keeps_range();
  test_engine_all_taken();
  test_engine_old_taken_record();
  test_engine_old_taken_item();
  test_engine_refused_parquet();
  test_engine_offer_refused_again();
  test_engine_offered_item_refused();
  test_engine_retry_before_item_line();
  test_engine_retry_without_refused();
  test_engine_refused_item();
  test_engine_all_refused();
  test_engine_refused_exactly();
  test_engine_refused_faults();
  test_engine_refused_new_target();
  test_engine_refused_mobility();
  test_refused_line_in_v0_1_0();
  test_engine_early_files();
  test_engine_early_random();
  test_engine_early_item();
  test_engine_collection_backoff();
  test_engine_collection_holds_no_file();
  test_engine_early_other_card();
  test_engine_lost_item_other_card();
  test_engine_lost_answer_of_retry();
  test_engine_retry_refuses_lost_answer();
  test_engine_lost_answer_refused_once();
  test_engine_early_cut_reply();
  test_engine_early_after_lost_answer();
  test_engine_early_once();
  test_engine_early_older();
  test_planner_wait_changes();
  test_engine_early_and_others();
  test_engine_early_exactly();
  test_engine_taken_item_faults();
  test_engine_taken_item_does_not_wait();
  test_engine_slot_in_use();
  test_engine_other_names();
  test_engine_cache_control();
  test_engine_digest_errors();
  test_engine_code_is_of_this_error();
  test_engine_gates();
  test_engine_stops_and_retry();
  test_engine_unread_rejection();
  test_engine_backoff();
  test_engine_config_guard();
  test_engine_static_keys();
  test_engine_azure();
  test_engine_items_and_collection();
  test_engine_public_endpoint_change();
  test_engine_render_unavailable();
  test_engine_collection_state();
  test_engine_power_loss();
  test_engine_flash_source();
  test_engine_own_thing_only();
  test_engine_test_probe();
  test_engine_hosted_upload(kSharedTarget);
  test_engine_hosted_upload(kHostedTarget);
  test_engine_hosted_key_ends(true);
  test_engine_hosted_key_ends(false);
  test_engine_hosted_sent_again();
  test_engine_hosted_test_probe(kSharedTarget);
  test_engine_hosted_test_probe(kHostedTarget);
  test_engine_test_refusals();
  test_engine_test_overwrite_refusals();
  test_engine_gateway_requests();
  lifetest::test_when_it_runs();
  lifetest::test_restart();
  lifetest::test_probe();
  lifetest::test_no_memory();
  lifetest::test_settings_clear_error();
  lifetest::test_end_clears_error();
  lifetest::test_failed_start_is_remembered();
  lifetest::test_memory_floor();
  lifetest::test_random_orders();
  lifetest::test_engine_park();
  cfgtest::test_config_empty_and_pages();
  cfgtest::test_config_s3_commit_and_secrets();
  cfgtest::test_config_shapes_and_drafts();
  cfgtest::test_config_hosted(kSharedTarget);
  cfgtest::test_config_hosted(kHostedTarget);
  cfgtest::test_config_generic_az_ca_and_mirror();
  cfgtest::test_config_gcs_page();
  cfgtest::test_config_pem_body();
  cfgtest::test_config_persistence();
  cfgtest::test_config_review_284();
  cfgtest::test_config_public_endpoint();
  cfgtest::test_config_widest_target();
  cfgtest::test_config_record_before_public_endpoint();
  cfgtest::test_config_values_and_worst_pages();
  cfgtest::test_ledger_id();
  std::printf("upload: %d checks passed\n", checks);
  return 0;
}
