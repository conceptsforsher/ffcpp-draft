/* MPL 2.0 - tests/security_crypto_test
 *
 * Комплексный набор тестов для подсистемы src/security/:
 *   1. Origin, Same-Origin Policy, Same-Site (eTLD+1), Potentially Trustworthy
 *   2. MixedContentBlocker (активный блок, пассивный апгрейд, upgrade-insecure-requests)
 *   3. WebCrypto (NIST SHA-1/256/384/512, HMAC, AES-256-GCM с проверкой подделки,
 *      AES-CBC, AES-CTR, PBKDF2, RFC 5869 HKDF, CSPRNG и UUID v4)
 *   4. Content Security Policy Level 3 (nonce, sha256-hash, strict-dynamic,
 *      wildcard, host/port/path, report-only, JSON violation reports)
 *   5. CORS (simple vs preflight, credentials: include запрет '*', кэш preflight)
 *   6. Subresource Integrity (sha256/sha384/sha512, приоритет сильнейшего алгоритма)
 */
#include <iostream>
#include <string>
#include <vector>

#include "security/cors_sri.hpp"
#include "security/csp.hpp"
#include "security/origin.hpp"
#include "security/webcrypto.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

#define EXPECT_TRUE(cond)                                                  \
  do {                                                                     \
    if (cond) {                                                            \
      ++gPassed;                                                           \
    } else {                                                               \
      ++gFailed;                                                           \
      std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " " #cond   \
                << "\n";                                                   \
    }                                                                      \
  } while (0)

#define EXPECT_EQ(a, b)                                                    \
  do {                                                                     \
    if ((a) == (b)) {                                                      \
      ++gPassed;                                                           \
    } else {                                                               \
      ++gFailed;                                                           \
      std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " " #a      \
                << " != " #b << " (" << (a) << " vs " << (b) << ")\n";     \
    }                                                                      \
  } while (0)

void TestOriginAndMixedContent() {
  using namespace security;

  Origin o1 = Origin::fromUrl("https://Example.COM:443/path?q=1");
  Origin o2 = Origin::fromUrl("https://example.com/other");
  Origin o3 = Origin::fromUrl("https://sub.example.com/page");
  Origin o4 = Origin::fromUrl("http://example.com/");
  Origin o5 = Origin::fromUrl("http://127.0.0.1:8080/api");
  Origin op1 = Origin::fromUrl("data:text/html,<h1>Hi</h1>");
  Origin op2 = Origin::fromUrl("data:text/html,<h1>Hi</h1>");

  EXPECT_EQ(o1.serialize(), "https://example.com");
  EXPECT_TRUE(o1.isSameOrigin(o2));
  EXPECT_TRUE(!o1.isSameOrigin(o3));
  EXPECT_TRUE(o1.isSameSite(o3));
  EXPECT_TRUE(!o1.isSameSite(o4));
  EXPECT_TRUE(o1.isPotentiallyTrustworthy());
  EXPECT_TRUE(!o4.isPotentiallyTrustworthy());
  EXPECT_TRUE(o5.isPotentiallyTrustworthy());
  EXPECT_TRUE(op1.opaque);
  EXPECT_EQ(op1.serialize(), "null");
  EXPECT_TRUE(!op1.isSameOrigin(op2));  // два разных opaque origin никогда не равны

  // eTLD+1 с co.uk: a.site1.co.uk и b.site2.co.uk — РАЗНЫЕ сайты!
  Origin uk1 = Origin::fromUrl("https://a.site1.co.uk/");
  Origin uk2 = Origin::fromUrl("https://b.site2.co.uk/");
  Origin uk3 = Origin::fromUrl("https://c.site1.co.uk/");
  EXPECT_TRUE(!uk1.isSameSite(uk2));
  EXPECT_TRUE(uk1.isSameSite(uk3));

  // MixedContentBlocker
  auto active = MixedContentBlocker::check(
      o1, "http://cdn.example.net/app.js", ResourceType::Script);
  EXPECT_EQ(static_cast<int>(active.action),
            static_cast<int>(MixedContentAction::Block));

  auto passive = MixedContentBlocker::check(
      o1, "http://cdn.example.net/pic.png", ResourceType::Image);
  EXPECT_EQ(static_cast<int>(passive.action),
            static_cast<int>(MixedContentAction::UpgradeToHttps));
  EXPECT_EQ(passive.upgradedUrl, "https://cdn.example.net/pic.png");

  auto passiveBlocked = MixedContentBlocker::check(
      o1, "http://cdn.example.net/pic.png", ResourceType::Image,
      /*upgrade=*/false, /*blockAll=*/true);
  EXPECT_EQ(static_cast<int>(passiveBlocked.action),
            static_cast<int>(MixedContentAction::Block));

  auto upgradedActive = MixedContentBlocker::check(
      o1, "http://cdn.example.net/app.js", ResourceType::Script,
      /*upgrade=*/true, /*blockAll=*/false);
  EXPECT_EQ(static_cast<int>(upgradedActive.action),
            static_cast<int>(MixedContentAction::UpgradeToHttps));
  EXPECT_EQ(upgradedActive.upgradedUrl, "https://cdn.example.net/app.js");

  // Loopback разрешён даже на HTTPS-странице (Secure Contexts)
  auto loopback = MixedContentBlocker::check(
      o1, "http://127.0.0.1:9000/dev.js", ResourceType::Script);
  EXPECT_EQ(static_cast<int>(loopback.action),
            static_cast<int>(MixedContentAction::Allow));
}

void TestWebCrypto() {
  using namespace security::crypto;

  // NIST FIPS 180-4 эталонный вектор SHA-256("abc")
  auto sha256Abc = Digest(HashAlgorithm::Sha256, "abc");
  EXPECT_EQ(HexEncode(sha256Abc),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

  // Эталонный вектор SHA-1("abc")
  auto sha1Abc = Digest(HashAlgorithm::Sha1, "abc");
  EXPECT_EQ(HexEncode(sha1Abc), "a9993e364706816aba3e25717850c26c9cd0d89d");

  // SHA-384 и SHA-512 длины
  EXPECT_EQ(Digest(HashAlgorithm::Sha384, "firefox").size(), size_t{48});
  EXPECT_EQ(Digest(HashAlgorithm::Sha512, "firefox").size(), size_t{64});

  // HMAC-SHA256 RFC 4231 Test Case 2: key="Jefe", data="what do ya want for nothing?"
  std::string keyStr = "Jefe";
  std::vector<uint8_t> key(keyStr.begin(), keyStr.end());
  auto mac = HmacSign(HashAlgorithm::Sha256, key, "what do ya want for nothing?");
  EXPECT_EQ(HexEncode(mac),
            "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
  EXPECT_TRUE(HmacVerify(HashAlgorithm::Sha256, key,
                         "what do ya want for nothing?", mac));
  mac[0] ^= 0x01;
  EXPECT_TRUE(!HmacVerify(HashAlgorithm::Sha256, key,
                          "what do ya want for nothing?", mac));

  // AES-256-GCM шифрование, расшифровка и обнаружение подделки AAD/тега
  std::vector<uint8_t> aesKey = RandomBytes(32);
  std::vector<uint8_t> iv = RandomBytes(12);
  std::string msg = "Mozilla Firefox WebCrypto AES-256-GCM payload!";
  std::vector<uint8_t> pt(msg.begin(), msg.end());
  std::vector<uint8_t> aad = {'h', 'd', 'r'};

  auto enc = AesGcmEncrypt(aesKey, iv, pt, aad);
  EXPECT_TRUE(enc.has_value());
  EXPECT_EQ(enc->ciphertext.size(), pt.size());
  EXPECT_EQ(enc->tag.size(), size_t{16});

  auto dec = AesGcmDecrypt(aesKey, iv, enc->ciphertext, enc->tag, aad);
  EXPECT_TRUE(dec.has_value());
  EXPECT_TRUE(*dec == pt);

  // Подделка AAD должна быть отклонена!
  std::vector<uint8_t> badAad = {'h', 'd', 'x'};
  EXPECT_TRUE(!AesGcmDecrypt(aesKey, iv, enc->ciphertext, enc->tag, badAad).has_value());

  // Подделка 1 бита в шифртексте должна быть отклонена!
  auto badCt = enc->ciphertext;
  badCt[3] ^= 0x80;
  EXPECT_TRUE(!AesGcmDecrypt(aesKey, iv, badCt, enc->tag, aad).has_value());

  // AES-128-CBC round-trip
  std::vector<uint8_t> key128 = RandomBytes(16);
  std::vector<uint8_t> iv16 = RandomBytes(16);
  auto cbcEnc = AesCbcEncrypt(key128, iv16, pt);
  EXPECT_TRUE(cbcEnc.has_value());
  auto cbcDec = AesCbcDecrypt(key128, iv16, *cbcEnc);
  EXPECT_TRUE(cbcDec.has_value() && *cbcDec == pt);

  // AES-256-CTR round-trip (симетричная потоковая операция)
  auto ctrEnc = AesCtrCrypt(aesKey, iv16, pt);
  EXPECT_TRUE(ctrEnc.has_value());
  auto ctrDec = AesCtrCrypt(aesKey, iv16, *ctrEnc);
  EXPECT_TRUE(ctrDec.has_value() && *ctrDec == pt);

  // PBKDF2-HMAC-SHA256 (RFC 6070 / test vector: password="password", salt="salt", c=1, dkLen=32)
  std::vector<uint8_t> salt = {'s', 'a', 'l', 't'};
  auto dk = DerivePbkdf2(HashAlgorithm::Sha256, "password", salt, 1, 32);
  EXPECT_TRUE(dk.has_value());
  EXPECT_EQ(HexEncode(*dk),
            "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b");

  // HKDF-SHA256 RFC 5869 Test Case 1
  std::vector<uint8_t> ikm(22, 0x0b);
  std::vector<uint8_t> hkdfSalt = {0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c};
  std::vector<uint8_t> info = {0xf0,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9};
  auto okm = DeriveHkdf(HashAlgorithm::Sha256, ikm, hkdfSalt, info, 42);
  EXPECT_TRUE(okm.has_value());
  EXPECT_EQ(HexEncode(*okm),
            "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865");

  // UUID v4 формат и версия/вариант RFC 4122
  std::string u1 = RandomUuidV4();
  std::string u2 = RandomUuidV4();
  EXPECT_EQ(u1.size(), size_t{36});
  EXPECT_EQ(u1[8], '-');
  EXPECT_EQ(u1[13], '-');
  EXPECT_EQ(u1[14], '4');  // версия 4
  EXPECT_EQ(u1[18], '-');
  EXPECT_TRUE(u1[19] == '8' || u1[19] == '9' || u1[19] == 'a' || u1[19] == 'b');
  EXPECT_TRUE(u1 != u2);
}

void TestCspLevel3() {
  using namespace security;
  using namespace security::csp;

  Origin docOrigin = Origin::fromUrl("https://app.example.com/dashboard");
  CspContext csp(docOrigin, "https://app.example.com/dashboard");

  // Inline-скрипт + sha256 хеш
  std::string inlineCode = "console.log('ok');";
  std::string hashB64 = crypto::Base64Encode(
      crypto::Digest(crypto::HashAlgorithm::Sha256, inlineCode));

  csp.appendPolicyHeader(
      "default-src 'self'; "
      "script-src 'self' https://cdn.example.com/js/ 'nonce-abc123' 'sha256-" + hashB64 + "'; "
      "img-src 'self' data: *.images.example.org; "
      "style-src 'self' 'unsafe-inline'; "
      "object-src 'none'; "
      "upgrade-insecure-requests");

  EXPECT_TRUE(csp.upgradeInsecureRequests());
  EXPECT_TRUE(!csp.blockAllMixedContent());

  // script-src: self и точный префикс пути CDN разрешены, чужой путь/домен запрещены
  EXPECT_TRUE(csp.allowsLoad(ResourceType::Script, "https://app.example.com/main.js"));
  EXPECT_TRUE(csp.allowsLoad(ResourceType::Script, "https://cdn.example.com/js/lib.js"));
  EXPECT_TRUE(!csp.allowsLoad(ResourceType::Script, "https://cdn.example.com/other/evil.js"));
  EXPECT_TRUE(!csp.allowsLoad(ResourceType::Script, "https://evil.test/x.js"));
  // Совпадающий nonce разрешает даже сторонний URL скрипта
  EXPECT_TRUE(csp.allowsLoad(ResourceType::Script, "https://evil.test/x.js", "abc123"));

  // Inline-скрипты: разрешены только по nonce или sha256, произвольный inline запрещён
  EXPECT_TRUE(csp.allowsInline(ResourceType::Script, inlineCode));
  EXPECT_TRUE(csp.allowsInline(ResourceType::Script, "alert(1)", "abc123"));
  EXPECT_TRUE(!csp.allowsInline(ResourceType::Script, "alert(1)"));

  // Inline-стили: разрешены через 'unsafe-inline'
  EXPECT_TRUE(csp.allowsInline(ResourceType::Style, "body { color: red; }"));

  // img-src: data:, self и wildcard субдомены разрешены
  EXPECT_TRUE(csp.allowsLoad(ResourceType::Image, "data:image/png;base64,AAA"));
  EXPECT_TRUE(csp.allowsLoad(ResourceType::Image, "https://eu.images.example.org/a.png"));
  EXPECT_TRUE(!csp.allowsLoad(ResourceType::Image, "https://images.example.org/a.png"));

  // object-src 'none' и eval() запрещены
  EXPECT_TRUE(!csp.allowsLoad(ResourceType::Object, "https://app.example.com/plugin.swf"));
  EXPECT_TRUE(!csp.allowsEval());

  // Отчёты о нарушениях зафиксированы и сериализуются в валидный JSON
  EXPECT_TRUE(csp.violations().size() >= 4);
  std::string jsonRep = csp.violations().front().toJson();
  EXPECT_TRUE(jsonRep.find("\"csp-report\"") != std::string::npos);
  EXPECT_TRUE(jsonRep.find("\"disposition\":\"enforce\"") != std::string::npos);

  // Report-Only политика НЕ блокирует загрузку, но записывает violation report
  CspContext roCsp(docOrigin, "https://app.example.com/");
  roCsp.appendPolicyHeader("default-src 'none'", /*reportOnly=*/true);
  EXPECT_TRUE(roCsp.allowsLoad(ResourceType::Connect, "https://api.example.com/v1"));
  EXPECT_EQ(roCsp.violations().size(), size_t{1});
  EXPECT_TRUE(roCsp.violations()[0].reportOnly);
}

void TestCorsAndSri() {
  using namespace security;

  // CORS simple GET vs preflight PUT + custom header
  CorsRequestInfo simpleReq;
  simpleReq.requestOrigin = Origin::fromUrl("https://client.example.com");
  simpleReq.targetUrl = "https://api.example.org/data";
  simpleReq.method = "GET";
  EXPECT_TRUE(!NeedsCorsPreflight(simpleReq));

  CorsRequestInfo complexReq = simpleReq;
  complexReq.method = "PUT";
  complexReq.credentials = CredentialsMode::Include;
  complexReq.headers = {{"Content-Type", "application/json"},
                        {"X-Custom-Token", "secret"}};
  EXPECT_TRUE(NeedsCorsPreflight(complexReq));

  // Wildcard '*' с credentials: include ОБЯЗАН быть отклонён!
  auto badCreds = ValidateCorsResponse(
      complexReq, {{"Access-Control-Allow-Origin", "*"},
                   {"Access-Control-Allow-Credentials", "true"}});
  EXPECT_TRUE(!badCreds.allowed);

  // Явный origin + ACAC: true — разрешён!
  auto goodCreds = ValidateCorsResponse(
      complexReq, {{"Access-Control-Allow-Origin", "https://client.example.com"},
                   {"Access-Control-Allow-Credentials", "true"},
                   {"Access-Control-Expose-Headers", "X-Request-Id, ETag"}});
  EXPECT_TRUE(goodCreds.allowed);
  EXPECT_EQ(goodCreds.exposedHeaders.size(), size_t{2});

  // Preflight validation + Cache
  auto pf = ValidateCorsPreflightResponse(
      complexReq, 204,
      {{"Access-Control-Allow-Origin", "https://client.example.com"},
       {"Access-Control-Allow-Credentials", "true"},
       {"Access-Control-Allow-Methods", "GET, PUT, DELETE"},
       {"Access-Control-Allow-Headers", "Content-Type, X-Custom-Token"},
       {"Access-Control-Max-Age", "600"}});
  EXPECT_TRUE(pf.allowed);
  EXPECT_EQ(pf.maxAgeSeconds, 600);

  CorsPreflightCache cache;
  cache.put(complexReq.requestOrigin, complexReq.targetUrl, complexReq.credentials,
            {"GET", "PUT"}, {"content-type", "x-custom-token"}, 1000, pf.maxAgeSeconds);
  EXPECT_TRUE(cache.matches(complexReq, 1500));
  EXPECT_TRUE(!cache.matches(complexReq, 1700));  // истёк TTL

  // Subresource Integrity (SRI)
  std::string jsBody = "window.__verified = true;";
  std::string sri256 = ComputeIntegrityAttribute(crypto::HashAlgorithm::Sha256, jsBody);
  std::string sri512 = ComputeIntegrityAttribute(crypto::HashAlgorithm::Sha512, jsBody);

  EXPECT_TRUE(VerifySubresourceIntegrity(sri256, jsBody).valid);
  EXPECT_TRUE(!VerifySubresourceIntegrity(sri256, jsBody + " ").valid);

  // Приоритет сильнейшего алгоритма (W3C SRI §3.3):
  // верный sha256 + НЕВЕРНЫЙ sha512 ДОЛЖЕН быть отклонён, так как sha512 сильнее!
  std::string mixedBad = sri256 + " sha512-AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA==";
  EXPECT_TRUE(!VerifySubresourceIntegrity(mixedBad, jsBody).valid);

  // Верный sha512 + неверный sha256 ДОЛЖЕН пройти!
  std::string mixedGood = "sha256-invalid " + sri512;
  auto okMixed = VerifySubresourceIntegrity(mixedGood, jsBody);
  EXPECT_TRUE(okMixed.valid);
  EXPECT_EQ(okMixed.matchedAlgorithm, "sha512");
}

}  // namespace

int main() {
  TestOriginAndMixedContent();
  TestWebCrypto();
  TestCspLevel3();
  TestCorsAndSri();

  std::cout << "[security_crypto_test] Passed: " << gPassed
            << ", Failed: " << gFailed << "\n";
  return gFailed == 0 ? 0 : 1;
}
