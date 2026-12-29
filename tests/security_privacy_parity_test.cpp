/* MPL 2.0 - tests/security_privacy_parity_test
 *
 * Комплексная проверка подсистем безопасности и приватности Firefox-CPP:
 *   1. Google Safe Browsing v4 / URL Classifier (канонизация, IPv4, host/path,
 *      Rice-Golomb кодирование/декодирование, индекс префиксов, сериализация,
 *      интеграция с BrowserEngine::navigate, about:blocked и DownloadManager)
 *   2. W3C Referrer Policy (все 8 политик, заголовок Referrer-Policy §8.1,
 *      <meta name="referrer">, реальная передача Referer в loopback HTTP тесте)
 *   3. X.509 CertVerifier (OpenSSL), сопоставление имён RFC 6125 и HPKP Pinning
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <ctime>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "chrome/chrome.hpp"
#include "security/cert_verifier.hpp"
#include "security/referrer_policy.hpp"
#include "security/url_classifier.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

void Expect(bool cond, const char* expr, int line) {
  if (cond) {
    ++gPassed;
  } else {
    ++gFailed;
    std::cerr << "[FAIL] line " << line << ": " << expr << "\n";
  }
}

#define EXPECT_TRUE(x) Expect((x), #x, __LINE__)
#define EXPECT_EQ(a, b) Expect(((a) == (b)), #a " == " #b, __LINE__)

void TestSafeBrowsingAndUrlClassifier() {
  using namespace security::safebrowsing;

  // 1. Канонизация URL и нормализация IPv4 (dec / hex / oct) + схлопывание пути
  EXPECT_EQ(CanonicalizeUrl("http://2130706433/a/../b//c#frag"), "http://127.0.0.1/b/c");
  EXPECT_EQ(CanonicalizeUrl("https://0x7f.0.0.1:8443/path/%61%62"), "https://127.0.0.1/path/ab");
  EXPECT_EQ(CanonicalizeUrl("http://0177.0.0.1/test"), "http://127.0.0.1/test");
  EXPECT_EQ(CanonicalizeUrl("http://..Example..COM.:80/a/./b/?q=1#x"), "http://example.com/a/b/?q=1");

  // 2. Генерация выражений суффиксов хоста и префиксов пути
  auto exprs = GenerateHostPathExpressions("https://a.b.c.example.org/p1/p2/p3?x=1");
  EXPECT_TRUE(exprs.size() >= 6 && exprs.size() <= 30);
  bool hasFull = false;
  bool hasParentRoot = false;
  for (const auto& e : exprs) {
    if (e == "a.b.c.example.org/p1/p2/p3?x=1") hasFull = true;
    if (e == "example.org/") hasParentRoot = true;
  }
  EXPECT_TRUE(hasFull);
  EXPECT_TRUE(hasParentRoot);

  // 3. Rice-Golomb кодирование и декодирование дельт (round-trip)
  std::vector<uint32_t> sortedPrefixes = {
      100, 105, 112, 250, 260, 1024, 2048, 4096, 4097, 9999, 50000, 123456};
  auto encoded = EncodeRiceGolombDeltas(sortedPrefixes, 4);
  EXPECT_TRUE(!encoded.empty());
  auto decoded = DecodeRiceGolombDeltas(encoded.data(), encoded.size(),
                                        sortedPrefixes.front(), 4,
                                        sortedPrefixes.size());
  EXPECT_EQ(decoded.size(), sortedPrefixes.size());
  for (size_t i = 0; i < sortedPrefixes.size() && i < decoded.size(); ++i) {
    EXPECT_EQ(decoded[i], sortedPrefixes[i]);
  }

  // 4. UrlClassifierService (встроенные тестовые URL Firefox + Rice + сериализация)
  UrlClassifierService svc;
  size_t loadedRice = svc.loadRiceEncodedPrefixes(
      ThreatList::HarmfulApplication, encoded.data(), encoded.size(),
      sortedPrefixes.front(), 4, sortedPrefixes.size());
  EXPECT_EQ(loadedRice, sortedPrefixes.size());
  EXPECT_TRUE(svc.hasPrefixMatch(ThreatList::HarmfulApplication, 4097));
  EXPECT_TRUE(!svc.hasPrefixMatch(ThreatList::HarmfulApplication, 4098));

  auto phish = svc.classify("http://itisatrap.org/firefox/its-a-trap.html");
  EXPECT_TRUE(phish.matched);
  EXPECT_EQ(phish.list, ThreatList::Phishing);
  EXPECT_EQ(phish.listName, "goog-phish-proto");

  auto mal = svc.classify("http://testsafebrowsing.appspot.com/s/malware.html");
  EXPECT_TRUE(mal.matched);
  EXPECT_EQ(mal.list, ThreatList::Malware);
  EXPECT_EQ(mal.listName, "goog-malware-proto");

  auto benign = svc.classify("https://www.mozilla.org/en-US/firefox/");
  EXPECT_TRUE(!benign.matched);

  svc.addThreatUrl(ThreatList::Phishing, "https://phish-demo.invalid/login");
  EXPECT_TRUE(svc.classify("https://phish-demo.invalid/login?next=1").matched);

  std::string serialized = svc.serializeDatabase();
  UrlClassifierService svc2;
  EXPECT_TRUE(svc2.deserializeDatabase(serialized) > 0);
  EXPECT_TRUE(svc2.classify("https://phish-demo.invalid/login").matched);

  // 5. Интеграция с BrowserEngine::navigate() (about:blocked) и DownloadManager
  chrome::BrowserEngine engine(800, 600);
  auto* tab = engine.openTab("about:home");
  auto blockedNav = engine.navigate("http://itisatrap.org/firefox/its-a-trap.html", tab);
  EXPECT_TRUE(!blockedNav.ok);
  EXPECT_EQ(blockedNav.finalUrl, "about:blocked");
  EXPECT_TRUE(blockedNav.error.find("Safe Browsing") != std::string::npos);
  EXPECT_TRUE(tab->dumpDom().find("goog-phish-proto") != std::string::npos);

  auto dlBlocked = engine.downloadUrl(
      "http://testsafebrowsing.appspot.com/s/malware.html", "/tmp/ffcpp_sb_blocked.bin");
  EXPECT_EQ(dlBlocked.state, chrome::DownloadState::Cancelled);
  EXPECT_TRUE(dlBlocked.error.find("Safe Browsing") != std::string::npos);
}

void TestReferrerPolicyAndLoopbackHeader() {
  using security::ReferrerPolicy;

  // 1. Парсинг заголовка Referrer-Policy (последний валидный токен по §8.1)
  EXPECT_EQ(security::ParseReferrerPolicyHeader("no-referrer, invalid-xyz, origin"),
            ReferrerPolicy::Origin);
  EXPECT_EQ(security::ParseReferrerPolicyHeader("strict-origin-when-cross-origin, unknown"),
            ReferrerPolicy::StrictOriginWhenCrossOrigin);
  EXPECT_EQ(security::ParseReferrerPolicyToken("never", true), ReferrerPolicy::NoReferrer);
  EXPECT_EQ(security::ParseReferrerPolicyToken("always", true), ReferrerPolicy::UnsafeUrl);

  // 2. Все 8 политик W3C Referrer Policy
  const std::string docHttps = "https://user:pass@site.example/dir/page.html?q=1#secret";
  const std::string sameOriginHttps = "https://site.example/next";
  const std::string crossOriginHttps = "https://other.example/api";
  const std::string downgradeHttp = "http://other.example/plain";

  EXPECT_EQ(security::ComputeReferrer(docHttps, sameOriginHttps, ReferrerPolicy::NoReferrer), "");
  EXPECT_EQ(security::ComputeReferrer(docHttps, sameOriginHttps, ReferrerPolicy::Origin),
            "https://site.example/");
  EXPECT_EQ(security::ComputeReferrer(docHttps, sameOriginHttps, ReferrerPolicy::SameOrigin),
            "https://site.example/dir/page.html?q=1");
  EXPECT_EQ(security::ComputeReferrer(docHttps, crossOriginHttps, ReferrerPolicy::SameOrigin), "");
  EXPECT_EQ(security::ComputeReferrer(docHttps, crossOriginHttps, ReferrerPolicy::StrictOriginWhenCrossOrigin),
            "https://site.example/");
  EXPECT_EQ(security::ComputeReferrer(docHttps, downgradeHttp, ReferrerPolicy::StrictOriginWhenCrossOrigin), "");
  EXPECT_EQ(security::ComputeReferrer(docHttps, downgradeHttp, ReferrerPolicy::NoReferrerWhenDowngrade), "");
  EXPECT_EQ(security::ComputeReferrer(docHttps, downgradeHttp, ReferrerPolicy::StrictOrigin), "");
  EXPECT_EQ(security::ComputeReferrer(docHttps, downgradeHttp, ReferrerPolicy::OriginWhenCrossOrigin),
            "https://site.example/");
  EXPECT_EQ(security::ComputeReferrer(docHttps, downgradeHttp, ReferrerPolicy::UnsafeUrl),
            "https://site.example/dir/page.html?q=1");
  EXPECT_EQ(security::ComputeReferrer("about:home", crossOriginHttps, ReferrerPolicy::UnsafeUrl), "");

  // 3. Реальный loopback HTTP-сервер: проверяем заголовок Referer и Referrer-Policy из ответа!
  int srvFd = ::socket(AF_INET, SOCK_STREAM, 0);
  EXPECT_TRUE(srvFd >= 0);
  int opt = 1;
  ::setsockopt(srvFd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  EXPECT_TRUE(::bind(srvFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
  EXPECT_TRUE(::listen(srvFd, 8) == 0);
  socklen_t alen = sizeof(addr);
  EXPECT_TRUE(::getsockname(srvFd, reinterpret_cast<sockaddr*>(&addr), &alen) == 0);
  uint16_t port = ntohs(addr.sin_port);

  std::mutex mtx;
  std::vector<std::string> seenRequests;
  std::thread srvThread([&]() {
    for (int i = 0; i < 2; ++i) {
      int cfd = ::accept(srvFd, nullptr, nullptr);
      if (cfd < 0) break;
      char buf[4096];
      ssize_t n = ::recv(cfd, buf, sizeof(buf) - 1, 0);
      std::string req(n > 0 ? buf : "", n > 0 ? static_cast<size_t>(n) : 0);
      {
        std::lock_guard<std::mutex> lk(mtx);
        seenRequests.push_back(req);
      }
      std::string resp;
      if (req.find("GET /page1 ") != std::string::npos) {
        std::string body = "<!doctype html><html><head><title>P1</title></head><body>Hi</body></html>";
        resp = "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nReferrer-Policy: origin\r\n"
               "Content-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
      } else {
        std::string body = "<!doctype html><html><head><title>P2</title></head><body>Next</body></html>";
        resp = "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n"
               "Content-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
      }
      (void)::send(cfd, resp.data(), resp.size(), MSG_NOSIGNAL);
      ::close(cfd);
    }
    ::close(srvFd);
  });

  chrome::BrowserEngine engine(640, 480);
  auto* tab = engine.openTab("about:blank");
  std::string base = "http://127.0.0.1:" + std::to_string(port);
  auto nav1 = engine.navigate(base + "/page1?secret=42", tab);
  EXPECT_TRUE(nav1.ok);
  EXPECT_EQ(tab->referrerPolicy(), ReferrerPolicy::Origin);

  auto nav2 = engine.navigate(base + "/page2", tab);
  EXPECT_TRUE(nav2.ok);
  srvThread.join();

  EXPECT_EQ(seenRequests.size(), 2u);
  if (seenRequests.size() >= 2) {
    // Из-за Referrer-Policy: origin, запрос /page2 должен нести ТОЛЬКО origin без /page1?secret=42!
    EXPECT_TRUE(seenRequests[1].find("Referer: " + base + "/") != std::string::npos);
    EXPECT_TRUE(seenRequests[1].find("secret=42") == std::string::npos);
  }
}

void TestX509CertVerifierAndPinning() {
  using namespace security::certs;

  // 1. RFC 6125 hostname matching
  EXPECT_TRUE(MatchesHostnameRfc6125("example.com", "EXAMPLE.COM."));
  EXPECT_TRUE(MatchesHostnameRfc6125("*.example.com", "api.example.com"));
  EXPECT_TRUE(!MatchesHostnameRfc6125("*.example.com", "a.b.example.com"));
  EXPECT_TRUE(!MatchesHostnameRfc6125("*.example.com", "example.com"));
  EXPECT_TRUE(!MatchesHostnameRfc6125("*.com", "example.com"));
  EXPECT_TRUE(!MatchesHostnameRfc6125("a*.example.com", "ab.example.com"));
  EXPECT_TRUE(MatchesHostnameRfc6125("127.0.0.1", "127.0.0.1"));
  EXPECT_TRUE(!MatchesHostnameRfc6125("*.0.0.1", "127.0.0.1"));

  // 2. Генерация реального Root CA и подписанного Leaf X.509 v3 сертификата (OpenSSL)
  auto ca = GenerateTestCertificatePem("Firefox-CPP Test Root CA", {}, 365, nullptr, true);
  EXPECT_TRUE(ca.has_value());
  if (!ca) return;

  auto leaf = GenerateTestCertificatePem(
      "api.secure.example", {"*.secure.example", "secure.example"}, 30, &(*ca), false);
  EXPECT_TRUE(leaf.has_value());
  if (!leaf) return;
  EXPECT_TRUE(!leaf->spkiSha256Base64.empty());
  EXPECT_TRUE(leaf->spkiSha256Base64 != ca->spkiSha256Base64);

  int64_t nowSec = static_cast<int64_t>(std::time(nullptr));

  // Успешная проверка цепочки, срока и wildcard SAN
  auto okRes = VerifyX509CertificatePem(leaf->certPem, "sub.secure.example", nowSec, {ca->certPem});
  EXPECT_TRUE(okRes.ok);
  EXPECT_TRUE(okRes.chainValid);
  EXPECT_TRUE(okRes.hostnameValid);
  EXPECT_TRUE(okRes.timeValid);
  EXPECT_TRUE(okRes.pinValid);
  EXPECT_EQ(okRes.spkiSha256Base64, leaf->spkiSha256Base64);

  // Ошибка имени хоста (не совпадает с SAN/CN)
  auto badHost = VerifyX509CertificatePem(leaf->certPem, "evil.example", nowSec, {ca->certPem});
  EXPECT_TRUE(!badHost.ok);
  EXPECT_TRUE(!badHost.hostnameValid);

  // Ошибка недоверенного CA (другой CA)
  auto otherCa = GenerateTestCertificatePem("Untrusted CA", {}, 365, nullptr, true);
  EXPECT_TRUE(otherCa.has_value());
  auto badChain = VerifyX509CertificatePem(leaf->certPem, "sub.secure.example", nowSec, {otherCa->certPem});
  EXPECT_TRUE(!badChain.ok);
  EXPECT_TRUE(!badChain.chainValid);

  // Ошибка просроченного сертификата (проверка через 90 дней при сроке 30 дней)
  auto expired = VerifyX509CertificatePem(
      leaf->certPem, "sub.secure.example", nowSec + 90 * 86400, {ca->certPem});
  EXPECT_TRUE(!expired.ok);
  EXPECT_TRUE(!expired.timeValid);

  // HPKP Pinning: совпадение и отклонение при неверном пине
  CertPinningService pins;
  std::string hpkpOk = "pin-sha256=\"" + leaf->spkiSha256Base64 +
                       "\"; max-age=3600; includeSubDomains";
  EXPECT_TRUE(pins.processHeader("secure.example", hpkpOk, nowSec));
  EXPECT_TRUE(pins.hasPinForHost("sub.secure.example", nowSec));
  auto pinPass = VerifyX509CertificatePem(
      leaf->certPem, "sub.secure.example", nowSec, {ca->certPem}, &pins);
  EXPECT_TRUE(pinPass.ok && pinPass.pinValid);

  CertPinningService wrongPins;
  wrongPins.addPin("secure.example", {"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA="},
                   3600, true, nowSec);
  auto pinFail = VerifyX509CertificatePem(
      leaf->certPem, "sub.secure.example", nowSec, {ca->certPem}, &wrongPins);
  EXPECT_TRUE(!pinFail.ok);
  EXPECT_TRUE(!pinFail.pinValid);
}

}  // namespace

int main() {
  TestSafeBrowsingAndUrlClassifier();
  TestReferrerPolicyAndLoopbackHeader();
  TestX509CertVerifierAndPinning();

  std::cout << "[security_privacy_parity_test] Passed: " << gPassed
            << ", Failed: " << gFailed << "\n";
  return gFailed == 0 ? 0 : 1;
}
