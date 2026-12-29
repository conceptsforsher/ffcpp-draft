/* MPL 2.0 - tests/web_platform_workers_security_test
 *
 * Комплексная проверка ключевых подсистем Firefox и современных Web Platform API:
 *   1. HSTS (RFC 6797 Strict-Transport-Security, includeSubDomains, preload,
 *      авто-апгрейд http -> https, персистентность SiteSecurityServiceState.txt)
 *   2. PasswordManager (AES-256-GCM + PBKDF2-HMAC-SHA256, проверка AAD и отказа
 *      при неверном мастер-пароле или порче шифротекста)
 *   3. Расширенный Canvas2D (save/restore/translate/scale/arc/fill/getImageData/
 *      putImageData/toDataURL PNG), Element.getBoundingClientRect(), matchMedia()
 *   4. WebCrypto Subtle (HMAC-SHA256 sign/verify, AES-GCM encrypt/decrypt + AAD,
 *      PBKDF2 deriveBits)
 *   5. Blob + URL.createObjectURL/revokeObjectURL + fetch(blob:)
 *   6. BroadcastChannel + изолированный Web Worker (postMessage в обе стороны)
 *   7. CacheStorage (window.caches) + navigator.serviceWorker перехват fetch()
 *   8. Реальный RFC 6455 WebSocket поверх loopback TCP-сервера прямо из JS!
 */
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "chrome/chrome.hpp"
#include "network/websocket/websocket.hpp"
#include "security/site_security.hpp"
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
      std::cerr << "[FAIL] web_platform_workers_security_test.cpp:"        \
                << __LINE__ << " " #cond << "\n";                          \
    }                                                                      \
  } while (0)

#define EXPECT_EQ(a, b)                                                    \
  do {                                                                     \
    auto _a = (a);                                                         \
    auto _b = (b);                                                         \
    if (_a == _b) {                                                        \
      ++gPassed;                                                           \
    } else {                                                               \
      ++gFailed;                                                           \
      std::cerr << "[FAIL] web_platform_workers_security_test.cpp:"        \
                << __LINE__ << " " #a " != " #b << " (" << _a << " vs "    \
                << _b << ")\n";                                            \
    }                                                                      \
  } while (0)

void TestHstsServiceAndProfilePersistence() {
  security::HstsService hsts(true);
  const int64_t now = 1750000000;

  // 1. Встроенный preload
  EXPECT_TRUE(hsts.isSecureHost("mozilla.org", now));
  EXPECT_TRUE(hsts.isSecureHost("wiki.mozilla.org", now));
  EXPECT_EQ(hsts.upgradeUrlIfNeeded("http://mozilla.org:80/en-US/", now),
            "https://mozilla.org/en-US/");

  // 2. Динамический заголовок Strict-Transport-Security
  EXPECT_TRUE(hsts.processHeader("secure.example.test",
                                 "max-age=3600; includeSubDomains; preload", now));
  EXPECT_TRUE(hsts.isSecureHost("secure.example.test", now + 10));
  EXPECT_TRUE(hsts.isSecureHost("api.secure.example.test", now + 10));
  EXPECT_TRUE(!hsts.isSecureHost("secure.example.test", now + 3601));
  EXPECT_EQ(hsts.upgradeUrlIfNeeded("http://api.secure.example.test/v1?q=1", now + 10),
            "https://api.secure.example.test/v1?q=1");

  // 3. IP-литералы не подлежат HSTS (RFC 6797 §8.3)
  EXPECT_TRUE(!hsts.processHeader("127.0.0.1", "max-age=3600", now));
  EXPECT_EQ(hsts.upgradeUrlIfNeeded("http://127.0.0.1:8080/a", now),
            "http://127.0.0.1:8080/a");

  // 4. Сериализация и восстановление через профиль BrowserEngine
  namespace fs = std::filesystem;
  std::string profDir = (fs::temp_directory_path() / "ffcpp_hsts_profile_test").string();
  std::error_code ec;
  fs::remove_all(profDir, ec);
  {
    chrome::BrowserEngine eng(640, 480);
    eng.hsts().setHost("hsts-persisted.example", 86400, true,
                       static_cast<int64_t>(std::time(nullptr)));
    eng.openTab("about:blank");
    EXPECT_TRUE(eng.saveProfile(profDir));
  }
  {
    chrome::BrowserEngine eng2(640, 480);
    EXPECT_TRUE(eng2.loadProfile(profDir));
    int64_t cur = static_cast<int64_t>(std::time(nullptr));
    EXPECT_TRUE(eng2.hsts().isSecureHost("sub.hsts-persisted.example", cur));
  }
  fs::remove_all(profDir, ec);

  // 5. max-age=0 удаляет динамическую запись
  EXPECT_TRUE(hsts.processHeader("secure.example.test", "max-age=0", now + 10));
  EXPECT_TRUE(!hsts.isSecureHost("secure.example.test", now + 10));
}

void TestEncryptedPasswordManager() {
  security::PasswordManager pm;
  security::LoginEntry e1;
  e1.origin = "https://accounts.example.org";
  e1.username = "ada@example.org";
  e1.password = "SuperSecret!Pass#2026";
  uint64_t id1 = pm.addLogin(e1);
  EXPECT_TRUE(id1 > 0);

  auto found = pm.findLoginsForOrigin("https://accounts.example.org");
  EXPECT_EQ(found.size(), size_t{1});
  EXPECT_EQ(found[0].password, "SuperSecret!Pass#2026");

  // Шифрованный экспорт (PBKDF2 + AES-256-GCM)
  auto exported = pm.exportEncryptedJson("MasterKey#99", 5000);
  EXPECT_TRUE(exported.has_value());
  // Открытый пароль НЕ должен светиться в JSON!
  EXPECT_TRUE(exported->find("SuperSecret!Pass#2026") == std::string::npos);
  EXPECT_TRUE(exported->find("\"ciphertext\":") != std::string::npos);

  // Успешный импорт с верным мастер-паролем
  security::PasswordManager pm2;
  EXPECT_TRUE(pm2.importEncryptedJson(*exported, "MasterKey#99"));
  EXPECT_EQ(pm2.allLogins().size(), size_t{1});
  EXPECT_EQ(pm2.allLogins()[0].password, "SuperSecret!Pass#2026");

  // Неверный мастер-пароль -> отказ GCM-аутентификации
  security::PasswordManager pmBad;
  EXPECT_TRUE(!pmBad.importEncryptedJson(*exported, "WrongPassword"));

  // Подмена AAD (origin) -> отказ GCM-аутентификации
  std::string tampered = *exported;
  auto pos = tampered.find("accounts.example.org");
  EXPECT_TRUE(pos != std::string::npos);
  tampered[pos] = 'X';
  EXPECT_TRUE(!pmBad.importEncryptedJson(tampered, "MasterKey#99"));
}

void TestCanvas2DAdvancedAndLayoutRect() {
  chrome::BrowserEngine eng(800, 600);
  auto* tab = eng.openTab("");
  tab->loadHtml(R"HTML(
    <!doctype html><html><head><style>
      body { margin: 0; padding: 0; }
      #box { margin-left: 40px; margin-top: 30px; width: 180px; height: 75px; background: #eee; }
    </style></head><body>
      <div id="box">Box</div>
      <canvas id="cv" width="64" height="64"></canvas>
    </body></html>
  )HTML", "https://canvas.example/");

  auto res = tab->evalJs(R"JS(
    // 1. Element.getBoundingClientRect() поверх живого Gecko PresShell
    const r = document.getElementById("box").getBoundingClientRect();
    const rectInfo = [Math.round(r.x), Math.round(r.y), Math.round(r.width), Math.round(r.height)].join(",");

    // 2. window.matchMedia()
    const mm1 = window.matchMedia("(min-width: 600px) and (max-width: 1000px)").matches;
    const mm2 = window.matchMedia("(max-width: 400px)").matches;
    const mm3 = window.matchMedia("(orientation: landscape)").matches;

    // 3. Canvas2D save/restore, translate, scale, arc, fill, getImageData, putImageData, toDataURL
    const cv = document.getElementById("cv");
    const ctx = cv.getContext("2d");
    ctx.save();
    ctx.translate(32, 32);
    ctx.fillStyle = "#ff2244";
    ctx.beginPath();
    ctx.arc(0, 0, 20, 0, Math.PI * 2);
    ctx.closePath();
    ctx.fill();
    ctx.restore();

    // После restore() координаты снова без сдвига
    const img = ctx.getImageData(32, 32, 1, 1);
    const centerRgba = [img.data[0], img.data[1], img.data[2], img.data[3]].join(",");
    const dataUrl = cv.toDataURL("image/png");
    const hasPngPrefix = dataUrl.indexOf("data:image/png;base64,") === 0;

    // Base64 btoa/atob round-trip
    const b64ok = atob(btoa("Firefox-CPP 130")) === "Firefox-CPP 130";

    [rectInfo, mm1, mm2, mm3, centerRgba, hasPngPrefix, b64ok].join("|");
  )JS");
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.value.toString(), "40,30,180,75|true|false|true|255,34,68,255|true|true");

  // Проверяем, что toDataURL вернул валидный PNG с сигнатурой \x89PNG
  auto urlVal = tab->evalJs("document.getElementById('cv').toDataURL();", false);
  EXPECT_TRUE(urlVal.ok);
  std::string du = urlVal.value.toString();
  auto comma = du.find(',');
  EXPECT_TRUE(comma != std::string::npos);
  auto pngBytes = security::crypto::Base64Decode(du.substr(comma + 1));
  EXPECT_TRUE(pngBytes.has_value() && pngBytes->size() > 32);
  EXPECT_EQ((*pngBytes)[0], uint8_t{0x89});
  EXPECT_EQ((*pngBytes)[1], uint8_t{'P'});
  EXPECT_EQ((*pngBytes)[2], uint8_t{'N'});
  EXPECT_EQ((*pngBytes)[3], uint8_t{'G'});
}

void TestWebCryptoSubtleFull() {
  dom::Window win;
  win.setDocument(dom::ParseHtmlDocument("<html><body></body></html>", "https://crypto.example/"));
  js::Runtime rt;
  js::DomBridge bridge(rt, win);

  auto r = rt.evaluate(R"JS(
    let hmacOk = false, hmacBad = true, gcmText = "", gcmTamperRejected = false, pbkLen = 0;
    const enc = new TextEncoder();
    const dec = new TextDecoder();

    // 1. HMAC-SHA256 sign & verify
    crypto.subtle.importKey("raw", enc.encode("secret-hmac-key"), { name: "HMAC", hash: "SHA-256" }, true, ["sign", "verify"])
      .then((key) => {
        const msg = enc.encode("authenticated-message");
        return crypto.subtle.sign("HMAC", key, msg).then((sig) => {
          crypto.subtle.verify("HMAC", key, sig, msg).then((ok) => { hmacOk = ok; });
          crypto.subtle.verify("HMAC", key, sig, enc.encode("tampered-message")).then((ok) => { hmacBad = ok; });
        });
      });

    // 2. AES-256-GCM encrypt & decrypt с AAD + проверка отклонения при подмене AAD
    const rawAesKey = new Uint8Array(32);
    for (let i = 0; i < 32; i++) rawAesKey[i] = i + 1;
    const iv = new Uint8Array([1,2,3,4,5,6,7,8,9,10,11,12]);
    const aad = enc.encode("header-v1");
    crypto.subtle.importKey("raw", rawAesKey, { name: "AES-GCM" }, true, ["encrypt", "decrypt"])
      .then((key) => {
        return crypto.subtle.encrypt({ name: "AES-GCM", iv: iv, additionalData: aad }, key, enc.encode("GeckoSecret"))
          .then((ct) => {
            crypto.subtle.decrypt({ name: "AES-GCM", iv: iv, additionalData: aad }, key, ct)
              .then((pt) => { gcmText = dec.decode(pt); });
            crypto.subtle.decrypt({ name: "AES-GCM", iv: iv, additionalData: enc.encode("wrong-aad") }, key, ct)
              .catch(() => { gcmTamperRejected = true; });
          });
      });

    // 3. PBKDF2 deriveBits
    crypto.subtle.importKey("raw", enc.encode("passphrase"), "PBKDF2", false, ["deriveBits"])
      .then((bk) => crypto.subtle.deriveBits({ name: "PBKDF2", hash: "SHA-256", salt: enc.encode("salt1234"), iterations: 2000 }, bk, 256))
      .then((bits) => { pbkLen = bits.length; });
  )JS");
  rt.drainMicrotasks();
  EXPECT_TRUE(r.ok);

  auto check = rt.evaluate("[hmacOk, hmacBad, gcmText, gcmTamperRejected, pbkLen].join('|');");
  EXPECT_TRUE(check.ok);
  EXPECT_EQ(check.value.toString(), "true|false|GeckoSecret|true|32");
}

void TestBlobBroadcastChannelWorkerAndServiceWorker() {
  dom::Window win;
  win.setDocument(dom::ParseHtmlDocument("<html><body></body></html>", "https://pwa.example/"));
  js::Runtime rt;
  js::DomBridge bridge(rt, win);

  auto r = rt.evaluate(R"JS(
    let blobText = "", blobRevokedErr = false;
    let bcReceived = "", bcSelfGot = false;
    let workerReply = "";
    let cacheHit = "", swIntercepted = "";

    // 1. Blob + URL.createObjectURL + fetch(blob:) + revokeObjectURL
    const b = new Blob(["Hello ", "Blob!"], { type: "text/plain" });
    const burl = URL.createObjectURL(b);
    fetch(burl).then(resp => resp.text()).then(t => {
      blobText = t + ":" + b.size + ":" + b.type;
      URL.revokeObjectURL(burl);
      fetch(burl).catch(() => { blobRevokedErr = true; });
    });

    // 2. BroadcastChannel
    const ch1 = new BroadcastChannel("ff-sync");
    const ch2 = new BroadcastChannel("ff-sync");
    ch1.onmessage = () => { bcSelfGot = true; };
    ch2.onmessage = (ev) => { bcReceived = ev.data.msg + "#" + ev.data.n; };
    ch1.postMessage({ msg: "ping", n: 7 });

    // 3. Изолированный Web Worker из Blob URL
    const wBlob = new Blob([`
      self.onmessage = (ev) => {
        self.postMessage({ doubled: ev.data.x * 2, label: "worker-ok" });
      };
    `], { type: "application/javascript" });
    const worker = new Worker(URL.createObjectURL(wBlob));
    worker.onmessage = (ev) => {
      workerReply = ev.data.label + ":" + ev.data.doubled;
      worker.terminate();
    };
    worker.postMessage({ x: 21 });

    // 4. CacheStorage (window.caches)
    caches.open("app-v1").then((cache) => {
      return cache.put("/static/app.json", new Response('{"v":130}'))
        .then(() => caches.match("/static/app.json"))
        .then((resp) => resp.json())
        .then((obj) => { cacheHit = "v=" + obj.v; });
    });

    // 5. ServiceWorker registration + перехват fetch() через event.respondWith()
    const swBlob = new Blob([`
      self.addEventListener("fetch", (ev) => {
        if (ev.request.url.indexOf("/offline/") === 0) {
          ev.respondWith(new Response("SW-INTERCEPTED:" + ev.request.url, { status: 200 }));
        }
      });
    `], { type: "application/javascript" });
    navigator.serviceWorker.register(URL.createObjectURL(swBlob), { scope: "/offline/" })
      .then((reg) => {
        return fetch("/offline/data.txt")
          .then((resp) => resp.text())
          .then((txt) => { swIntercepted = reg.active.state + "|" + txt; });
      });
  )JS");
  rt.drainMicrotasks();
  EXPECT_TRUE(r.ok);

  auto check = rt.evaluate(
      "[blobText, blobRevokedErr, bcReceived, bcSelfGot, workerReply, cacheHit, swIntercepted].join('::');");
  EXPECT_TRUE(check.ok);
  EXPECT_EQ(check.value.toString(),
            "Hello Blob!:11:text/plain::true::ping#7::false::worker-ok:42::v=130::activated|SW-INTERCEPTED:/offline/data.txt");
}

void TestLiveWebSocketLoopbackInJs() {
  // Поднимаем реальный loopback RFC 6455 WebSocket-сервер на 127.0.0.1:0
  int srvFd = ::socket(AF_INET, SOCK_STREAM, 0);
  EXPECT_TRUE(srvFd >= 0);
  int one = 1;
  ::setsockopt(srvFd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = 0;
  ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
  EXPECT_EQ(::bind(srvFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);
  EXPECT_EQ(::listen(srvFd, 2), 0);
  sockaddr_in bound{};
  socklen_t blen = sizeof(bound);
  EXPECT_EQ(::getsockname(srvFd, reinterpret_cast<sockaddr*>(&bound), &blen), 0);
  uint16_t port = ntohs(bound.sin_port);

  std::atomic<bool> serverSawPong{false};
  std::thread srvThread([srvFd, &serverSawPong]() {
    int cfd = ::accept(srvFd, nullptr, nullptr);
    if (cfd < 0) return;

    // 1. Читаем HTTP Upgrade запрос
    std::string req;
    char buf[1024];
    while (req.find("\r\n\r\n") == std::string::npos) {
      ssize_t n = ::recv(cfd, buf, sizeof(buf), 0);
      if (n <= 0) break;
      req.append(buf, static_cast<size_t>(n));
    }
    std::string clientKey;
    auto kp = req.find("Sec-WebSocket-Key:");
    if (kp != std::string::npos) {
      size_t vs = kp + 18;
      while (vs < req.size() && req[vs] == ' ') ++vs;
      size_t ve = req.find("\r\n", vs);
      clientKey = req.substr(vs, ve - vs);
    }
    std::string resp;
    network::websocket::BuildHandshakeResponse(clientKey, "chat.v1", resp);
    (void)::send(cfd, resp.data(), resp.size(), MSG_NOSIGNAL);

    // 2. Обслуживаем фреймы RFC 6455 (echo + ping -> ждём auto-pong)
    network::websocket::FrameDecoder dec(true);
    for (int iter = 0; iter < 40; ++iter) {
      pollfd pfd{cfd, POLLIN, 0};
      if (::poll(&pfd, 1, 100) <= 0) continue;
      ssize_t n = ::recv(cfd, buf, sizeof(buf), 0);
      if (n <= 0) break;
      std::vector<network::websocket::DecodedMessage> msgs;
      std::string pongs;
      auto err = dec.Feed(std::string_view(buf, static_cast<size_t>(n)), msgs, pongs);
      if (err != network::websocket::FrameError::None) break;
      for (const auto& m : msgs) {
        if (m.kind == network::websocket::DecodedMessage::Kind::Text) {
          std::string outFrames;
          network::websocket::EncodePingFrame("hb", true, outFrames);
          network::websocket::EncodeTextFrame("ECHO:" + m.payload, true, outFrames);
          (void)::send(cfd, outFrames.data(), outFrames.size(), MSG_NOSIGNAL);
        } else if (m.kind == network::websocket::DecodedMessage::Kind::Pong) {
          if (m.payload == "hb") serverSawPong.store(true);
        } else if (m.kind == network::websocket::DecodedMessage::Kind::Close) {
          ::close(cfd);
          return;
        }
      }
    }
    ::close(cfd);
  });

  dom::Window win;
  win.setDocument(dom::ParseHtmlDocument("<html><body></body></html>", "http://127.0.0.1/"));
  js::Runtime rt;
  js::DomBridge bridge(rt, win);

  std::string jsCode =
      "let opened = false, got = '', closedCode = 0, proto = '';\n"
      "const ws = new WebSocket('ws://127.0.0.1:" + std::to_string(port) + "/chat', 'chat.v1');\n"
      "ws.onopen = () => { opened = true; proto = ws.protocol; ws.send('hello-ffcpp'); };\n"
      "ws.onmessage = (ev) => { got = ev.data; };\n"
      "ws.onclose = (ev) => { closedCode = ev.code; };\n";

  auto r = rt.evaluate(jsCode);
  rt.drainMicrotasks();
  EXPECT_TRUE(r.ok);

  // Дочитываем echo и закрываем соединение
  auto r2 = rt.evaluate("if (!got) ws.poll(200); ws.close(1000, 'done');");
  rt.drainMicrotasks();
  EXPECT_TRUE(r2.ok);

  srvThread.join();
  ::close(srvFd);

  auto check = rt.evaluate("[opened, proto, got, closedCode].join('|');");
  EXPECT_TRUE(check.ok);
  EXPECT_EQ(check.value.toString(), "true|chat.v1|ECHO:hello-ffcpp|1000");
  EXPECT_TRUE(serverSawPong.load());
}

}  // namespace

int main() {
  TestHstsServiceAndProfilePersistence();
  TestEncryptedPasswordManager();
  TestCanvas2DAdvancedAndLayoutRect();
  TestWebCryptoSubtleFull();
  TestBlobBroadcastChannelWorkerAndServiceWorker();
  TestLiveWebSocketLoopbackInJs();

  std::cout << "[web_platform_workers_security_test] Passed: " << gPassed
            << ", Failed: " << gFailed << "\n";
  return gFailed == 0 ? 0 : 1;
}
