/* MPL 2.0 - tests/security_proxy_wasm_media_test
 *
 * Комплексный сквозной набор тестов Волны G (паритет Firefox 130):
 *   1. G1: COOP / COEP / CORP, Permissions-Policy и WebAuthn / FIDO2 (ECDSA P-256 + CBOR)
 *   2. G2: Necko HTTP/1.1 Keep-Alive Pool, HTTP Forward Proxy, SOCKS5 (RFC 1928/1929)
 *   3. G3: WebAssembly Bulk Memory, Sign-Extension, Sat-Trunc, Multi-value, RefTypes + WAT
 *   4. G4: ISO BMFF/MP4, fMP4, Ogg/Opus CRC-32, FLAC, DynamicsCompressorNode, MSE & OfflineAudioContext JS API
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include "chrome/chrome.hpp"
#include "media/containers.hpp"
#include "media/web_audio.hpp"
#include "network/http/http_client.hpp"
#include "security/isolation_and_webauthn.hpp"
#include "wasm/wasm_engine.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

#define EXPECT_TRUE(cond)                                                    \
  do {                                                                       \
    if (cond) {                                                              \
      ++gPassed;                                                             \
    } else {                                                                 \
      ++gFailed;                                                             \
      std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " (" #cond    \
                << ")\n";                                                    \
    }                                                                        \
  } while (0)

#define EXPECT_EQ(a, b)                                                      \
  do {                                                                       \
    const auto _va = (a);                                                    \
    const auto _vb = (b);                                                    \
    if (_va == _vb) {                                                        \
      ++gPassed;                                                             \
    } else {                                                                 \
      ++gFailed;                                                             \
      std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " expected [" \
                << _vb << "] got [" << _va << "]\n";                         \
    }                                                                        \
  } while (0)

#define EXPECT_NEAR(a, b, eps)                                               \
  do {                                                                       \
    const double _va = static_cast<double>(a);                               \
    const double _vb = static_cast<double>(b);                               \
    if (std::fabs(_va - _vb) <= (eps)) {                                     \
      ++gPassed;                                                             \
    } else {                                                                 \
      ++gFailed;                                                             \
      std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " expected ~" \
                << _vb << " got " << _va << "\n";                            \
    }                                                                        \
  } while (0)

//-----------------------------------------------------------------------------
// G1: COOP / COEP / CORP, Permissions-Policy и WebAuthn (ECDSA P-256 + CBOR)
//-----------------------------------------------------------------------------
void TestCoopCoepPermissionsAndWebAuthn() {
  using namespace security;

  // 1. COOP + COEP + CORP матрица решений
  CrossOriginIsolationState iso;
  iso.coop = ParseCoopHeader("same-origin; report-to=\"default\"");
  iso.coep = ParseCoepHeader("require-corp");
  EXPECT_TRUE(iso.isCrossOriginIsolated());

  Origin docOrig = Origin::fromUrl("https://app.example.com");
  Origin subOrig = Origin::fromUrl("https://cdn.example.com");
  Origin otherOrig = Origin::fromUrl("https://thirdparty.net");

  EXPECT_TRUE(IsSameSiteOrigin(docOrig, subOrig));
  EXPECT_TRUE(!IsSameSiteOrigin(docOrig, otherOrig));
  // При COEP: require-corp кросс-оригин без CORP и без CORS блокируется
  EXPECT_TRUE(!iso.allowsSubresource(docOrig, otherOrig, CrossOriginResourcePolicy::None, false));
  // Но с CORP: cross-origin или валидным CORS разрешается
  EXPECT_TRUE(iso.allowsSubresource(docOrig, otherOrig, CrossOriginResourcePolicy::CrossOrigin, false));
  EXPECT_TRUE(iso.allowsSubresource(docOrig, otherOrig, CrossOriginResourcePolicy::None, true));
  // CORP: same-site разрешает поддомен того же сайта, но блокирует чужой сайт
  EXPECT_TRUE(iso.allowsSubresource(docOrig, subOrig, CrossOriginResourcePolicy::SameSite, false));
  EXPECT_TRUE(!iso.allowsSubresource(docOrig, otherOrig, CrossOriginResourcePolicy::SameSite, true));
  // CORP: same-origin блокирует даже поддомен
  EXPECT_TRUE(!iso.allowsSubresource(docOrig, subOrig, CrossOriginResourcePolicy::SameOrigin, true));
  // COOP swap browsing context group
  EXPECT_TRUE(CrossOriginIsolationState::shouldSwapBrowsingContextGroup(
      CrossOriginOpenerPolicy::SameOrigin, docOrig,
      CrossOriginOpenerPolicy::SameOrigin, otherOrig));
  EXPECT_TRUE(!CrossOriginIsolationState::shouldSwapBrowsingContextGroup(
      CrossOriginOpenerPolicy::SameOrigin, docOrig,
      CrossOriginOpenerPolicy::SameOrigin, docOrig));

  // 2. Permissions-Policy
  PermissionsPolicy pp;
  pp.parseHeader("camera=(), microphone=(self), geolocation=(self \"https://maps.example\"), fullscreen=*");
  EXPECT_TRUE(!pp.isFeatureAllowed("camera", docOrig, docOrig));
  EXPECT_TRUE(pp.isFeatureAllowed("microphone", docOrig, docOrig));
  EXPECT_TRUE(!pp.isFeatureAllowed("microphone", docOrig, otherOrig));
  EXPECT_TRUE(pp.isFeatureAllowed("geolocation", docOrig, Origin::fromUrl("https://maps.example")));
  EXPECT_TRUE(!pp.isFeatureAllowed("geolocation", docOrig, otherOrig));
  EXPECT_TRUE(pp.isFeatureAllowed("fullscreen", docOrig, otherOrig));

  // 3. Сквозная проверка через LocalHttpServer + BrowserEngine::navigate()
  network::http::LocalHttpServer srv;
  srv.RegisterRoute("GET", "/isolated", [](const network::http::HttpServerRequest&) {
    network::http::HttpServerResponse r;
    r.statusCode = 200;
    r.body = "<!doctype html><html><body><script>"
             "window.__iso = window.crossOriginIsolated;"
             "window.__cam = document.permissionsPolicy.allowsFeature('camera');"
             "window.__geo = document.permissionsPolicy.allowsFeature('geolocation');"
             "</script></body></html>";
    (void)r.headers.SetHeader("Content-Type", "text/html", false,
                              network::http::HttpHeaderArray::HeaderVariety::eVarietyResponse);
    (void)r.headers.SetHeader("Cross-Origin-Opener-Policy", "same-origin", false,
                              network::http::HttpHeaderArray::HeaderVariety::eVarietyResponse);
    (void)r.headers.SetHeader("Cross-Origin-Embedder-Policy", "require-corp", false,
                              network::http::HttpHeaderArray::HeaderVariety::eVarietyResponse);
    (void)r.headers.SetHeader("Permissions-Policy", "camera=(), geolocation=(self)", false,
                              network::http::HttpHeaderArray::HeaderVariety::eVarietyResponse);
    return r;
  });
  EXPECT_TRUE(srv.Start(0));

  chrome::BrowserEngine eng(400, 300);
  auto* tab = eng.openTab("about:blank");
  auto nav = eng.navigate(srv.BaseUrl() + "/isolated", tab);
  EXPECT_TRUE(nav.ok);
  EXPECT_TRUE(tab->isCrossOriginIsolated());
  auto jsCheck = tab->evalJs("({ iso: window.__iso, cam: window.__cam, geo: window.__geo })");
  EXPECT_TRUE(jsCheck.ok);
  auto& rt = tab->ensureJsRuntime();
  EXPECT_TRUE(jsCheck.value.objVal->get("iso", &rt, jsCheck.value.objVal).toBoolean());
  EXPECT_TRUE(!jsCheck.value.objVal->get("cam", &rt, jsCheck.value.objVal).toBoolean());
  EXPECT_TRUE(jsCheck.value.objVal->get("geo", &rt, jsCheck.value.objVal).toBoolean());
  srv.Stop();

  // 4. WebAuthn / FIDO2 (ECDSA P-256 + CBOR) на уровне C++ и через JS navigator.credentials
  webauthn::WebAuthnAuthenticator auth;
  std::vector<uint8_t> chal1 = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  auto att = auth.makeCredential({"example.com", "https://example.com", chal1, {42, 43}, "alice", true});
  EXPECT_TRUE(att.ok);
  EXPECT_EQ(att.credentialId.size(), size_t{32});
  EXPECT_TRUE(att.attestationObject.size() > 80);
  EXPECT_TRUE(att.publicKeyPem.find("BEGIN PUBLIC KEY") != std::string::npos);

  std::vector<uint8_t> chal2 = {99, 98, 97, 96, 95, 94, 93, 92};
  auto asrt1 = auth.getAssertion({"example.com", "https://example.com", chal2, {att.credentialId}, true});
  EXPECT_TRUE(asrt1.ok);
  EXPECT_EQ(asrt1.signCount, 1u);
  EXPECT_TRUE(webauthn::WebAuthnAuthenticator::verifyAssertion(
      att.publicKeyPem, "example.com", "https://example.com", chal2,
      asrt1.clientDataJson, asrt1.authenticatorData, asrt1.signatureDer));

  // Подделка challenge или подписи обязана проваливать верификацию
  EXPECT_TRUE(!webauthn::WebAuthnAuthenticator::verifyAssertion(
      att.publicKeyPem, "example.com", "https://example.com", chal1,
      asrt1.clientDataJson, asrt1.authenticatorData, asrt1.signatureDer));
  auto badSig = asrt1.signatureDer;
  badSig.back() ^= 0xFFu;
  EXPECT_TRUE(!webauthn::WebAuthnAuthenticator::verifyAssertion(
      att.publicKeyPem, "example.com", "https://example.com", chal2,
      asrt1.clientDataJson, asrt1.authenticatorData, badSig));

  // Второй getAssertion должен увеличить signCount до 2
  auto asrt2 = auth.getAssertion({"example.com", "https://example.com", chal2, {att.credentialId}, true});
  EXPECT_TRUE(asrt2.ok);
  EXPECT_EQ(asrt2.signCount, 2u);

  // Сквозной JS WebAuthn: navigator.credentials.create + get
  chrome::BrowserTab wtab(20, 400, 300);
  wtab.loadHtml("<!doctype html><html><body>WebAuthn</body></html>", "https://passkey.mozilla.org/");
  auto wjs = wtab.evalJs(R"JS(
    let out = { ok: false };
    navigator.credentials.create({
      publicKey: {
        rp: { id: "passkey.mozilla.org", name: "Mozilla" },
        user: { id: new Uint8Array([7, 8, 9]), name: "bob@mozilla.org" },
        challenge: new Uint8Array([10, 20, 30, 40])
      }
    }).then((cred) => {
      out.createdIdLen = cred.rawId.length;
      out.attLen = cred.response.attestationObject.length;
      out.pubPem = cred.response.publicKeyPem;
      return navigator.credentials.get({
        publicKey: {
          rpId: "passkey.mozilla.org",
          challenge: new Uint8Array([50, 60, 70, 80]),
          allowCredentials: [{ id: cred.rawId, type: "public-key" }]
        }
      });
    }).then((assertion) => {
      out.sigLen = assertion.response.signature.length;
      out.authLen = assertion.response.authenticatorData.length;
      out.ok = true;
    });
    out;
  )JS");
  EXPECT_TRUE(wjs.ok);
  auto& wrt = wtab.ensureJsRuntime();
  EXPECT_TRUE(wjs.value.objVal->get("ok", &wrt, wjs.value.objVal).toBoolean());
  EXPECT_EQ(wjs.value.objVal->get("createdIdLen", &wrt, wjs.value.objVal).toNumber(), 32.0);
  EXPECT_TRUE(wjs.value.objVal->get("sigLen", &wrt, wjs.value.objVal).toNumber() >= 64.0);
  EXPECT_TRUE(wjs.value.objVal->get("authLen", &wrt, wjs.value.objVal).toNumber() >= 37.0);
}

//-----------------------------------------------------------------------------
// G2: HTTP/1.1 Keep-Alive Connection Pool, HTTP Proxy и SOCKS5 Proxy (RFC 1928/1929)
//-----------------------------------------------------------------------------
void TestKeepAlivePoolAndProxies() {
  using namespace network::http;

  // 1. Keep-Alive Connection Pool reuse: 3 запроса -> 1 TCP accept, hits >= 2!
  LocalHttpServer kaSrv;
  std::atomic<int> reqCounter{0};
  kaSrv.RegisterRoute("GET", "/ka", [&](const HttpServerRequest&) {
    HttpServerResponse r;
    r.statusCode = 200;
    r.closeConnection = false;  // Оставляем соединение открытым!
    r.body = "ka-resp-" + std::to_string(++reqCounter);
    return r;
  });
  EXPECT_TRUE(kaSrv.Start(0));

  HttpClientOptions kaOpts;
  kaOpts.enableKeepAlive = true;
  HttpClient kaClient(kaOpts);

  auto r1 = kaClient.Get(kaSrv.BaseUrl() + "/ka");
  auto r2 = kaClient.Get(kaSrv.BaseUrl() + "/ka");
  auto r3 = kaClient.Get(kaSrv.BaseUrl() + "/ka");
  EXPECT_TRUE(r1.ok && r2.ok && r3.ok);
  EXPECT_EQ(r1.body, "ka-resp-1");
  EXPECT_EQ(r2.body, "ka-resp-2");
  EXPECT_EQ(r3.body, "ka-resp-3");
  EXPECT_EQ(kaSrv.AcceptedConnections(), uint64_t{1});
  auto pstats = kaClient.PoolStats();
  EXPECT_TRUE(pstats.hits >= 2);
  EXPECT_TRUE(pstats.returned >= 3);
  kaClient.ClearConnectionPool();

  // 2. Реальный локальный HTTP Forward Proxy + проверка noProxyHosts bypass
  ProxyConfig bypassCfg;
  bypassCfg.type = ProxyType::Http;
  bypassCfg.host = "127.0.0.1";
  bypassCfg.port = 8080;
  bypassCfg.noProxyHosts = {"localhost", ".internal.corp"};
  EXPECT_TRUE(bypassCfg.shouldBypass("localhost"));
  EXPECT_TRUE(bypassCfg.shouldBypass("api.internal.corp"));
  EXPECT_TRUE(!bypassCfg.shouldBypass("mozilla.org"));

  int httpProxyListen = ::socket(AF_INET, SOCK_STREAM, 0);
  EXPECT_TRUE(httpProxyListen >= 0);
  int yes = 1;
  ::setsockopt(httpProxyListen, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
  sockaddr_in pa{};
  pa.sin_family = AF_INET;
  pa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  pa.sin_port = 0;
  EXPECT_EQ(::bind(httpProxyListen, reinterpret_cast<sockaddr*>(&pa), sizeof(pa)), 0);
  EXPECT_EQ(::listen(httpProxyListen, 4), 0);
  socklen_t palen = sizeof(pa);
  ::getsockname(httpProxyListen, reinterpret_cast<sockaddr*>(&pa), &palen);
  uint16_t httpProxyPort = ntohs(pa.sin_port);

  std::string capturedRequestLine;
  std::thread httpProxyThread([&]() {
    int cfd = ::accept(httpProxyListen, nullptr, nullptr);
    if (cfd >= 0) {
      char buf[2048];
      ssize_t n = ::recv(cfd, buf, sizeof(buf) - 1, 0);
      if (n > 0) {
        buf[n] = '\0';
        std::string raw(buf, static_cast<size_t>(n));
        auto crlf = raw.find("\r\n");
        if (crlf != std::string::npos) capturedRequestLine = raw.substr(0, crlf);
        std::string resp = "HTTP/1.1 200 OK\r\nContent-Length: 10\r\nConnection: close\r\n\r\nVIA-HPROXY";
        (void)::send(cfd, resp.data(), resp.size(), 0);
      }
      ::close(cfd);
    }
    ::close(httpProxyListen);
  });

  HttpClientOptions hpOpts;
  hpOpts.enableKeepAlive = false;
  hpOpts.proxy.type = ProxyType::Http;
  hpOpts.proxy.host = "127.0.0.1";
  hpOpts.proxy.port = httpProxyPort;
  HttpClient hpClient(hpOpts);
  auto hpResp = hpClient.Get("http://upstream.example/proxy-test");
  httpProxyThread.join();
  EXPECT_TRUE(hpResp.ok);
  EXPECT_EQ(hpResp.body, "VIA-HPROXY");
  EXPECT_EQ(capturedRequestLine, "GET http://upstream.example/proxy-test HTTP/1.1");

  // 3. Реальный локальный SOCKS5 (RFC 1928 + RFC 1929 Username/Password) прокси-туннель к kaSrv!
  int socksListen = ::socket(AF_INET, SOCK_STREAM, 0);
  EXPECT_TRUE(socksListen >= 0);
  ::setsockopt(socksListen, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
  sockaddr_in sa{};
  sa.sin_family = AF_INET;
  sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  sa.sin_port = 0;
  EXPECT_EQ(::bind(socksListen, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)), 0);
  EXPECT_EQ(::listen(socksListen, 4), 0);
  socklen_t salen = sizeof(sa);
  ::getsockname(socksListen, reinterpret_cast<sockaddr*>(&sa), &salen);
  uint16_t socksPort = ntohs(sa.sin_port);

  std::atomic<bool> socksAuthOk{false};
  std::thread socksThread([&]() {
    int cfd = ::accept(socksListen, nullptr, nullptr);
    if (cfd >= 0) {
      uint8_t buf[512];
      // 1. Greeting: VER(5) NMETHODS METHODS...
      if (::recv(cfd, buf, 4, MSG_WAITALL) == 4 && buf[0] == 0x05) {
        // Выбираем метод 0x02 (RFC 1929 Username/Password)
        uint8_t sel[2] = {0x05, 0x02};
        (void)::send(cfd, sel, 2, 0);
        // 2. Auth subnegotiation: 0x01 ULEN USER PLEN PASS
        uint8_t ah[2];
        if (::recv(cfd, ah, 2, MSG_WAITALL) == 2 && ah[0] == 0x01) {
          std::string u(ah[1], '\0');
          (void)::recv(cfd, u.data(), ah[1], MSG_WAITALL);
          uint8_t plen = 0;
          (void)::recv(cfd, &plen, 1, MSG_WAITALL);
          std::string p(plen, '\0');
          (void)::recv(cfd, p.data(), plen, MSG_WAITALL);
          bool ok = (u == "ffuser" && p == "ffpass");
          socksAuthOk.store(ok);
          uint8_t arep[2] = {0x01, static_cast<uint8_t>(ok ? 0x00 : 0x01)};
          (void)::send(cfd, arep, 2, 0);

          // 3. CONNECT request: VER(5) CMD(1) RSV(0) ATYP(1=IPv4) IP(4) PORT(2)
          uint8_t creq[10];
          if (ok && ::recv(cfd, creq, 10, MSG_WAITALL) == 10 &&
              creq[0] == 0x05 && creq[1] == 0x01 && creq[3] == 0x01) {
            uint16_t dstPort = static_cast<uint16_t>((creq[8] << 8) | creq[9]);
            int upFd = ::socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in upAddr{};
            upAddr.sin_family = AF_INET;
            std::memcpy(&upAddr.sin_addr.s_addr, creq + 4, 4);
            upAddr.sin_port = htons(dstPort);
            if (::connect(upFd, reinterpret_cast<sockaddr*>(&upAddr), sizeof(upAddr)) == 0) {
              uint8_t crep[10] = {0x05, 0x00, 0x00, 0x01, 127, 0, 0, 1, 0, 0};
              (void)::send(cfd, crep, 10, 0);
              // Пересылаем запрос и весь ответ между клиентом и kaSrv
              ssize_t rn = ::recv(cfd, buf, sizeof(buf), 0);
              if (rn > 0) {
                (void)::send(upFd, buf, static_cast<size_t>(rn), 0);
                ssize_t un = 0;
                while ((un = ::recv(upFd, buf, sizeof(buf), 0)) > 0) {
                  (void)::send(cfd, buf, static_cast<size_t>(un), 0);
                }
              }
            }
            ::close(upFd);
          }
        }
      }
      ::close(cfd);
    }
    ::close(socksListen);
  });

  HttpClientOptions s5Opts;
  s5Opts.enableKeepAlive = false;
  s5Opts.proxy.type = ProxyType::Socks5;
  s5Opts.proxy.host = "127.0.0.1";
  s5Opts.proxy.port = socksPort;
  s5Opts.proxy.username = "ffuser";
  s5Opts.proxy.password = "ffpass";
  HttpClient s5Client(s5Opts);
  auto s5Resp = s5Client.Get(kaSrv.BaseUrl() + "/ka");
  socksThread.join();
  EXPECT_TRUE(socksAuthOk.load());
  EXPECT_TRUE(s5Resp.ok);
  EXPECT_EQ(s5Resp.body, "ka-resp-4");

  kaSrv.Stop();
}

//-----------------------------------------------------------------------------
// G3: WebAssembly Bulk Memory, Sign-Extension, Sat-Trunc, Multi-value, RefTypes + WAT
//-----------------------------------------------------------------------------
void TestWasmModernAndWatAssembler() {
  const char* watSrc = R"WAT(
    (module
      ;; Память (1 страница) + пассивный data-сегмент для bulk memory.init / data.drop
      (memory (export "mem") 1 4)
      (data "Mozilla Firefox!")

      ;; Таблица funcref (размер 2, макс 8)
      (table 2 8 funcref)
      (elem (i32.const 0) func $double)

      (func $double (param $x i32) (result i32)
        (i32.mul (local.get $x) (i32.const 2))
      )

      ;; 1. Multi-value return: (a, b) -> (b + 1, a * 10)
      (func $swapScale (export "swapScale") (param $a i32) (param $b i32) (result i32 i32)
        (i32.add (local.get $b) (i32.const 1))
        (i32.mul (local.get $a) (i32.const 10))
      )

      ;; 2. Sign-extension ops
      (func (export "sext8") (param $x i32) (result i32)
        (i32.extend8_s (local.get $x))
      )
      (func (export "sext16") (param $x i32) (result i32)
        (i32.extend16_s (local.get $x))
      )
      (func (export "sext64_32") (param $x i64) (result i64)
        (i64.extend32_s (local.get $x))
      )

      ;; 3. Non-trapping saturating float-to-int truncation
      (func (export "satS") (param $x f64) (result i32)
        (i32.trunc_sat_f64_s (local.get $x))
      )
      (func (export "satU") (param $x f64) (result i32)
        (i32.trunc_sat_f64_u (local.get $x))
      )

      ;; 4. Bulk Memory: memory.init, memory.copy (overlap), memory.fill, data.drop
      (func (export "bulkTest") (result i32)
        ;; Копируем "Mozilla Firefox!" (16 байт) из пассивного сегмента 0 в адрес 0
        (memory.init 0 (i32.const 0) (i32.const 0) (i32.const 16))
        ;; Копируем с перекрытием [0..7) ("Mozilla") в [2..9)
        (memory.copy (i32.const 2) (i32.const 0) (i32.const 7))
        ;; Заполняем [32..40) байтом 0x5A ('Z')
        (memory.fill (i32.const 32) (i32.const 90) (i32.const 8))
        ;; Помечаем сегмент 0 как удалённый
        (data.drop 0)
        (i32.load8_u (i32.const 35))
      )
      (func (export "initAfterDrop")
        (memory.init 0 (i32.const 0) (i32.const 0) (i32.const 4))
      )

      ;; 5. Reference types & table ops (table.size, table.grow, ref.null, ref.is_null, ref.func, table.set/get)
      (func (export "tableOps") (result i32)
        (local $oldSz i32)
        (local.set $oldSz (table.grow 0 (ref.null func) (i32.const 2)))
        (table.set 0 (i32.const 3) (ref.func $double))
        ;; Вернём (oldSz * 100) + (table.size * 10) + is_null(slot 2) * 2 + is_null(slot 3)
        (i32.add
          (i32.add
            (i32.mul (local.get $oldSz) (i32.const 100))
            (i32.mul (table.size 0) (i32.const 10)))
          (i32.add
            (i32.mul (ref.is_null (table.get 0 (i32.const 2))) (i32.const 2))
            (ref.is_null (table.get 0 (i32.const 3)))))
      )
    )
  )WAT";

  auto wat = wasm::AssembleWat(watSrc);
  if (!wat.ok) {
    std::cerr << "WAT assemble error: " << wat.error << "\n";
  }
  EXPECT_TRUE(wat.ok);
  EXPECT_TRUE(wasm::ValidateModule(wat.wasmBytes));

  auto dec = wasm::DecodeModule(wat.wasmBytes);
  EXPECT_TRUE(dec.ok);
  auto [inst, err] = wasm::Instance::Instantiate(dec.module);
  EXPECT_TRUE(inst != nullptr);

  // Multi-value return
  auto mv = inst->callExport("swapScale", {wasm::Value::I32(7), wasm::Value::I32(41)});
  EXPECT_TRUE(mv.ok);
  EXPECT_EQ(mv.results.size(), size_t{2});
  if (mv.results.size() == 2) {
    EXPECT_EQ(mv.results[0].v.i32, 42);
    EXPECT_EQ(mv.results[1].v.i32, 70);
  }

  // Sign-extension
  EXPECT_EQ(inst->callExport("sext8", {wasm::Value::I32(0xFF)}).results[0].v.i32, -1);
  EXPECT_EQ(inst->callExport("sext16", {wasm::Value::I32(0x8000)}).results[0].v.i32, -32768);
  EXPECT_EQ(inst->callExport("sext64_32", {wasm::Value::I64(0x80000000LL)}).results[0].v.i64, -2147483648LL);

  // Saturating truncation (без trap на NaN и +/-Inf!)
  EXPECT_EQ(inst->callExport("satS", {wasm::Value::F64(std::numeric_limits<double>::quiet_NaN())}).results[0].v.i32, 0);
  EXPECT_EQ(inst->callExport("satS", {wasm::Value::F64(std::numeric_limits<double>::infinity())}).results[0].v.i32,
            std::numeric_limits<int32_t>::max());
  EXPECT_EQ(inst->callExport("satS", {wasm::Value::F64(-std::numeric_limits<double>::infinity())}).results[0].v.i32,
            std::numeric_limits<int32_t>::min());
  EXPECT_EQ(inst->callExport("satU", {wasm::Value::F64(-12.5)}).results[0].v.i32, 0);

  // Bulk memory
  auto bt = inst->callExport("bulkTest");
  EXPECT_TRUE(bt.ok);
  EXPECT_EQ(bt.results[0].v.i32, 90);
  std::string copied(reinterpret_cast<const char*>(inst->memory().data()), 9);
  EXPECT_EQ(copied, "MoMozilla");
  // Повторный memory.init после data.drop обязан вызвать trap!
  auto afterDrop = inst->callExport("initAfterDrop");
  EXPECT_TRUE(!afterDrop.ok);

  // Reference types & table.*: oldSz=2, newSize=4, slot2=null(1), slot3=func(0) -> 200 + 40 + 2 + 0 = 242
  auto to = inst->callExport("tableOps");
  EXPECT_TRUE(to.ok);
  EXPECT_EQ(to.results[0].v.i32, 242);
}

//-----------------------------------------------------------------------------
// G4: MP4/fMP4, Ogg/Opus, FLAC, DynamicsCompressorNode, JS OfflineAudioContext & MSE
//-----------------------------------------------------------------------------
void TestMediaContainersMseAndWebAudio() {
  // 1. ISO BMFF / MP4
  auto mp4Bytes = media::BuildMinimalMp4(1920, 1080, 90000, 450000, "avc1", {1, 2, 3, 4, 5});
  auto mp4 = media::ParseMp4Container(mp4Bytes);
  EXPECT_TRUE(mp4.has_value());
  EXPECT_EQ(mp4->majorBrand, "isom");
  EXPECT_NEAR(mp4->durationSeconds(), 5.0, 0.001);
  EXPECT_EQ(mp4->tracks.size(), size_t{1});
  EXPECT_EQ(mp4->tracks[0].width, 1920u);
  EXPECT_EQ(mp4->tracks[0].height, 1080u);
  EXPECT_EQ(mp4->tracks[0].codecFourCC, "avc1");
  EXPECT_EQ(mp4->totalMdatBytes, size_t{5});

  // 2. Fragmented MP4 (fMP4)
  auto fmp4Bytes = media::BuildMinimalFmp4Segment(1, 1, 2000, 4, 500, std::vector<uint8_t>(64, 0xAB));
  auto fmp4 = media::ParseMp4Container(fmp4Bytes);
  EXPECT_TRUE(fmp4.has_value());
  EXPECT_TRUE(fmp4->isFragmented);
  EXPECT_EQ(fmp4->fragments.size(), size_t{1});
  EXPECT_EQ(fmp4->fragments[0].sequenceNumber, 1u);
  EXPECT_EQ(fmp4->fragments[0].baseMediaDecodeTime, uint64_t{2000});
  EXPECT_EQ(fmp4->fragments[0].sampleCount, 4u);
  EXPECT_EQ(fmp4->fragments[0].totalSampleDuration, uint64_t{2000});
  EXPECT_EQ(fmp4->fragments[0].mdatPayloadBytes, size_t{64});

  // 3. Ogg Opus + CRC-32 проверка и детектирование битого байта
  std::vector<uint8_t> opusHead = {'O','p','u','s','H','e','a','d', 1, 2, 0x38, 0x01, 0x80, 0xBB, 0x00, 0x00, 0, 0, 0};
  auto oggBytes = media::BuildOggOpusPage(0x12345678u, 0, 0x02, 0, opusHead);
  auto ogg = media::ParseOggContainer(oggBytes);
  EXPECT_TRUE(ogg.has_value());
  EXPECT_TRUE(ogg->allCrcValid);
  EXPECT_EQ(ogg->codec, "opus");
  EXPECT_EQ(ogg->channels, uint8_t{2});
  EXPECT_EQ(ogg->sampleRate, 48000u);
  auto badOgg = oggBytes;
  badOgg.back() ^= 0x01u;
  auto oggCorrupt = media::ParseOggContainer(badOgg);
  EXPECT_TRUE(oggCorrupt.has_value() && !oggCorrupt->allCrcValid);

  // 4. FLAC STREAMINFO
  auto flacBytes = media::BuildMinimalFlacHeader(48000, 2, 24, 96000);
  auto flac = media::ParseFlacHeader(flacBytes);
  EXPECT_TRUE(flac.has_value());
  EXPECT_EQ(flac->sampleRate, 48000u);
  EXPECT_EQ(flac->channels, uint8_t{2});
  EXPECT_EQ(flac->bitsPerSample, uint8_t{24});
  EXPECT_NEAR(flac->durationSeconds(), 2.0, 0.001);

  // 5. WebAudio DynamicsCompressorNode: сжимает громкую синусоиду
  media::OfflineAudioContext rawCtx(1, 2048, 44100);
  auto* rawOsc = rawCtx.createOscillator(media::OscillatorType::Sine, 440.0);
  rawOsc->connect(rawCtx.destination());
  auto uncomp = rawCtx.startRendering();

  media::OfflineAudioContext compCtx(1, 2048, 44100);
  auto* cOsc = compCtx.createOscillator(media::OscillatorType::Sine, 440.0);
  auto* comp = compCtx.createDynamicsCompressor(-20.0f, 6.0f, 10.0f, 0.001f, 0.1f);
  cOsc->connect(comp);
  comp->connect(compCtx.destination());
  auto compressed = compCtx.startRendering();

  double rmsIn = 0.0, rmsOut = 0.0;
  for (size_t i = 512; i < 2048; ++i) {
    rmsIn += uncomp.channelData[0][i] * uncomp.channelData[0][i];
    rmsOut += compressed.channelData[0][i] * compressed.channelData[0][i];
  }
  rmsIn = std::sqrt(rmsIn / 1536.0);
  rmsOut = std::sqrt(rmsOut / 1536.0);
  EXPECT_TRUE(rmsOut < rmsIn * 0.5);
  EXPECT_TRUE(comp->reductionDb() < -5.0f);

  // 6. Сквозной JS-тест OfflineAudioContext и MediaSource/SourceBuffer
  chrome::BrowserTab mtab(21, 400, 300);
  mtab.loadHtml("<!doctype html><html><body>Media</body></html>", "https://media.mozilla.org/");

  // Передаём байты fMP4 сегмента (0..2.0s) в JS как Uint8Array
  auto initSeg = media::BuildMinimalMp4(640, 360, 1000, 0, "avc1", {});
  auto seg1 = media::BuildMinimalFmp4Segment(1, 1, 0, 2, 1000, {1, 2, 3, 4});
  auto& mrt = mtab.ensureJsRuntime();
  auto* taInit = mrt.newTypedArray(js::TypedArrayKind::Uint8, initSeg.size());
  taInit->rawBytes = initSeg;
  auto* taSeg1 = mrt.newTypedArray(js::TypedArrayKind::Uint8, seg1.size());
  taSeg1->rawBytes = seg1;
  mrt.globalObject()->defineData("__initSeg", js::Value::Object(taInit));
  mrt.globalObject()->defineData("__seg1", js::Value::Object(taSeg1));

  auto mjs = mtab.evalJs(R"JS(
    let res = { audioOk: false, mseUpdates: 0 };
    const ac = new OfflineAudioContext(2, 512, 44100);
    const osc = ac.createOscillator();
    osc.frequency.value = 880;
    const comp = ac.createDynamicsCompressor();
    comp.threshold.value = -18;
    comp.ratio.value = 8;
    const pan = ac.createStereoPanner();
    pan.pan.value = 1.0; // полностью правый канал
    const delay = ac.createDelay(0.5);
    delay.delayTime.value = 0.0;
    osc.connect(comp).connect(pan).connect(delay).connect(ac.destination);
    osc.start();
    ac.startRendering().then((buf) => {
      const chL = buf.getChannelData(0);
      const chR = buf.getChannelData(1);
      let eL = 0, eR = 0;
      for (let i = 0; i < buf.length; ++i) { eL += chL[i]*chL[i]; eR += chR[i]*chR[i]; }
      res.audioOk = (buf.numberOfChannels === 2 && buf.length === 512 && eR > eL * 10);
      res.reduction = comp.reduction;
    });

    res.mp4Supported = MediaSource.isTypeSupported('video/mp4; codecs="avc1.42E01E"');
    res.bogusSupported = MediaSource.isTypeSupported('application/x-unknown');
    const ms = new MediaSource();
    const sb = ms.addSourceBuffer('video/mp4; codecs="avc1.42E01E"');
    sb.addEventListener('updateend', () => { res.mseUpdates++; });
    sb.appendBuffer(__initSeg);
    sb.appendBuffer(__seg1);
    res.bufLen = sb.buffered.length;
    res.bufStart = sb.buffered.start(0);
    res.bufEnd = sb.buffered.end(0);
    ms.endOfStream();
    res.readyState = ms.readyState;
    res;
  )JS");
  EXPECT_TRUE(mjs.ok);
  EXPECT_TRUE(mjs.value.objVal->get("audioOk", &mrt, mjs.value.objVal).toBoolean());
  EXPECT_TRUE(mjs.value.objVal->get("reduction", &mrt, mjs.value.objVal).toNumber() < -1.0);
  EXPECT_TRUE(mjs.value.objVal->get("mp4Supported", &mrt, mjs.value.objVal).toBoolean());
  EXPECT_TRUE(!mjs.value.objVal->get("bogusSupported", &mrt, mjs.value.objVal).toBoolean());
  EXPECT_EQ(mjs.value.objVal->get("mseUpdates", &mrt, mjs.value.objVal).toNumber(), 2.0);
  EXPECT_EQ(mjs.value.objVal->get("bufLen", &mrt, mjs.value.objVal).toNumber(), 1.0);
  EXPECT_NEAR(mjs.value.objVal->get("bufStart", &mrt, mjs.value.objVal).toNumber(), 0.0, 0.01);
  EXPECT_NEAR(mjs.value.objVal->get("bufEnd", &mrt, mjs.value.objVal).toNumber(), 2.0, 0.01);
  EXPECT_EQ(mjs.value.objVal->get("readyState", &mrt, mjs.value.objVal).toString(), "ended");
}

}  // namespace

int main() {
  TestCoopCoepPermissionsAndWebAuthn();
  TestKeepAlivePoolAndProxies();
  TestWasmModernAndWatAssembler();
  TestMediaContainersMseAndWebAudio();

  std::cout << "[security_proxy_wasm_media_test] Passed: " << gPassed
            << ", Failed: " << gFailed << "\n";
  return gFailed == 0 ? 0 : 1;
}
