/* MPL 2.0 - tests/devtools_sync_ui_e2e_test
 *
 * Комплексный сквозной набор тестов Волны H (финальный паритет Firefox 130):
 *   1. H1: DevTools RDP — DebuggerActor (breakpoints, condition, pause/stepOver/resume/frames),
 *      StyleEditorActor (live edit + add stylesheet), MemoryActor (heap stats + forceGC),
 *      проверка по живому TCP через DevToolsTcpServer
 *   2. H2: Firefox Sync 1.5 E2EE (PBKDF2 + HKDF-SHA256 + AES-256-GCM + AAD,
 *      zero-knowledge SyncStorageServer over HTTP, двусторонняя синхронизация
 *      двух BrowserEngine, разрешение конфликтов LWW, tombstones, tamper-detection)
 *   3. H3: BrowserChromeWindow UI (Ctrl+F Find bar + Enter/Shift+Enter/Escape,
 *      Ctrl+Shift+P Private Tab с фиолетовым рендерингом, Ctrl+Alt+R Reader Mode,
 *      статус-бар наведения на ссылку, экспорт PDF 1.4)
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include "chrome/chrome.hpp"
#include "chrome/sync_engine.hpp"
#include "devtools/devtools_server.hpp"
#include "network/http/http_client.hpp"
#include "security/webcrypto.hpp"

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

//-----------------------------------------------------------------------------
// H1: DevTools DebuggerActor, StyleEditorActor, MemoryActor (+ TCP RDP)
//-----------------------------------------------------------------------------
void TestDevToolsDebuggerStyleAndMemory() {
  chrome::BrowserEngine eng(640, 480);
  auto* tab = eng.openTab("about:blank");
  tab->loadHtml(R"HTML(
    <!doctype html><html><head>
      <style>body { margin: 0; } #box { width: 100px; height: 60px; background-color: #ff0000; }</style>
      <script>window.__initVal = 1;</script>
    </head><body>
      <div id="box">Debug Target</div>
    </body></html>
  )HTML", "https://devtools.mozilla.org/");

  devtools::DevToolsServer rdp(eng);

  // 1. RootActor объявляет все новые акторы
  std::string rootResp = rdp.handleJsonPacket(R"({"to":"root","type":"getRoot"})");
  EXPECT_TRUE(rootResp.find("\"debugger\":\"debugger\"") != std::string::npos);
  EXPECT_TRUE(rootResp.find("\"styleEditor\":\"styleEditor\"") != std::string::npos);
  EXPECT_TRUE(rootResp.find("\"memory\":\"memory\"") != std::string::npos);

  // 2. DebuggerActor: getSources, setBreakpoint (обычный + условный), pause, frames, stepOver, resume
  std::string srcs = rdp.handleJsonPacket(R"({"to":"debugger","type":"getSources"})");
  EXPECT_TRUE(srcs.find("source-0") != std::string::npos);

  std::string bp1 = rdp.handleJsonPacket(
      R"({"to":"debugger","type":"setBreakpoint","sourceId":"app.js","line":2})");
  EXPECT_TRUE(bp1.find("\"ok\":true") != std::string::npos);
  std::string bp2 = rdp.handleJsonPacket(
      R"({"to":"debugger","type":"setBreakpoint","sourceId":"app.js","line":4,"condition":"x > 10"})");
  EXPECT_TRUE(bp2.find("\"ok\":true") != std::string::npos);

  // Выполняем 4-строчный скрипт с точками останова на строках 2 и 4
  std::string run1 = rdp.handleJsonPacket(
      R"({"to":"debugger","type":"runWithBreakpoints","sourceId":"app.js","code":"var x = 5;\nx = x + 7;\nx = x * 2;\nx = x + 1;"})");
  EXPECT_TRUE(run1.find("\"paused\":true") != std::string::npos);
  EXPECT_TRUE(run1.find("\"line\":2") != std::string::npos);

  // Инспектируем стек кадров и вычисляем значение x в точке останова (должно быть 5)
  std::string frames = rdp.handleJsonPacket(R"({"to":"debugger","type":"getFrames"})");
  EXPECT_TRUE(frames.find("\"line\":2") != std::string::npos);
  std::string evalPaused = rdp.handleJsonPacket(
      R"({"to":"debugger","type":"evaluateInFrame","text":"x"})");
  EXPECT_TRUE(evalPaused.find("\"result\":\"5\"") != std::string::npos);

  // stepOver выполняет строку 2 (x = 12) и останавливается на строке 3
  std::string step1 = rdp.handleJsonPacket(R"({"to":"debugger","type":"stepOver"})");
  EXPECT_TRUE(step1.find("\"paused\":true") != std::string::npos);
  EXPECT_TRUE(step1.find("\"reason\":\"step\"") != std::string::npos);
  EXPECT_TRUE(step1.find("\"line\":3") != std::string::npos);
  std::string evalAfterStep = rdp.handleJsonPacket(
      R"({"to":"debugger","type":"evaluateInFrame","text":"x"})");
  EXPECT_TRUE(evalAfterStep.find("\"result\":\"12\"") != std::string::npos);

  // resume выполняет строку 3 (x = 24) и срабатывает условный breakpoint на строке 4 (x > 10)
  std::string res1 = rdp.handleJsonPacket(R"({"to":"debugger","type":"resume"})");
  EXPECT_TRUE(res1.find("\"paused\":true") != std::string::npos);
  EXPECT_TRUE(res1.find("\"line\":4") != std::string::npos);

  // Финальный resume завершает скрипт (x = 25)
  std::string res2 = rdp.handleJsonPacket(R"({"to":"debugger","type":"resume"})");
  EXPECT_TRUE(res2.find("\"finished\":true") != std::string::npos);
  EXPECT_EQ(tab->evalJs("x").value.toNumber(), 25.0);

  std::string rem = rdp.handleJsonPacket(R"({"to":"debugger","type":"removeBreakpoint","id":1})");
  EXPECT_TRUE(rem.find("\"ok\":true") != std::string::npos);

  // 3. StyleEditorActor: getStyleSheets, updateStyleSheet, addStyleSheet (реальный reflow!)
  std::string sheets = rdp.handleJsonPacket(R"({"to":"styleEditor","type":"getStyleSheets"})");
  EXPECT_TRUE(sheets.find("#ff0000") != std::string::npos);
  std::string upd = rdp.handleJsonPacket(
      R"({"to":"styleEditor","type":"updateStyleSheet","index":0,"text":"body{margin:0;} #box{width:250px;height:80px;background-color:#00ff00;}"})");
  EXPECT_TRUE(upd.find("\"ok\":true") != std::string::npos);
  auto* boxEl = tab->window().document().getElementById("box");
  EXPECT_TRUE(boxEl != nullptr);
  EXPECT_TRUE(boxEl->computedStyle.background_color.green > 0.9f);
  EXPECT_TRUE(tab->presShell().findBoxForElement(boxEl)->borderBox().width > 240.0f);

  std::string addS = rdp.handleJsonPacket(
      R"({"to":"styleEditor","type":"addStyleSheet","text":"#box{opacity:0.5;}"})");
  EXPECT_TRUE(addS.find("\"ok\":true") != std::string::npos);
  EXPECT_TRUE(boxEl->computedStyle.opacity < 0.6f);

  // 4. MemoryActor: getStats + аллокация мусора + forceGC
  (void)tab->evalJs("for (var i = 0; i < 300; ++i) { ({ a: i, b: [1,2,3] }); }");
  std::string memBefore = rdp.handleJsonPacket(R"({"to":"memory","type":"getStats"})");
  EXPECT_TRUE(memBefore.find("\"jsCells\":") != std::string::npos);
  EXPECT_TRUE(memBefore.find("\"domNodes\":") != std::string::npos);
  std::string gcResp = rdp.handleJsonPacket(R"({"to":"memory","type":"forceGC"})");
  EXPECT_TRUE(gcResp.find("\"ok\":true") != std::string::npos);
  EXPECT_TRUE(gcResp.find("\"freedCells\":0") == std::string::npos);

  // 5. Проверка нового MemoryActor через реальный TCP сокет DevToolsTcpServer
  devtools::DevToolsTcpServer tcp(rdp);
  EXPECT_TRUE(tcp.start(0, "127.0.0.1"));
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  EXPECT_TRUE(fd >= 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(tcp.port());
  ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
  EXPECT_EQ(::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);
  char gbuf[1024];
  ssize_t gn = ::recv(fd, gbuf, sizeof(gbuf) - 1, 0);
  EXPECT_TRUE(gn > 0);
  if (gn > 0) {
    gbuf[gn] = '\0';
    EXPECT_TRUE(std::string(gbuf).find("\"debugger\":true") != std::string::npos);
  }
  std::string reqPkt = devtools::FrameRdpPacket(R"({"to":"memory","type":"getStats"})");
  EXPECT_TRUE(::send(fd, reqPkt.data(), reqPkt.size(), 0) == static_cast<ssize_t>(reqPkt.size()));
  ssize_t rn = ::recv(fd, gbuf, sizeof(gbuf) - 1, 0);
  EXPECT_TRUE(rn > 0);
  if (rn > 0) {
    gbuf[rn] = '\0';
    EXPECT_TRUE(std::string(gbuf).find("\"from\":\"memory\"") != std::string::npos);
  }
  ::close(fd);
  tcp.stop();
}

//-----------------------------------------------------------------------------
// H2: Firefox Sync 1.5 E2EE (AES-256-GCM + Zero-Knowledge HTTP + 3-way Merge)
//-----------------------------------------------------------------------------
void TestFirefoxSyncE2ee() {
  using namespace chrome::sync;

  auto keysA = SyncKeyBundle::deriveFromCredentials("alice@mozilla.org", "MasterSyncPass#2026", 5000);
  auto keysB = SyncKeyBundle::deriveFromCredentials("alice@mozilla.org", "MasterSyncPass#2026", 5000);
  auto wrongKeys = SyncKeyBundle::deriveFromCredentials("alice@mozilla.org", "WrongPassword", 5000);
  EXPECT_TRUE(keysA.has_value() && keysB.has_value() && wrongKeys.has_value());
  EXPECT_TRUE(keysA->encryptionKey == keysB->encryptionKey);
  EXPECT_TRUE(keysA->encryptionKey != wrongKeys->encryptionKey);

  // Проверка шифрования/расшифровки и защиты целостности (GCM Tag + AAD)
  SyncRecord sample{"bm_1", "bookmarks", 1000, false, R"({"title":"MDN","url":"https://developer.mozilla.org/"})"};
  auto env = EncryptSyncRecord(*keysA, sample);
  EXPECT_TRUE(env.has_value());
  auto decOk = DecryptSyncRecord(*keysB, *env);
  EXPECT_TRUE(decOk.has_value() && decOk->payloadJson.find("developer.mozilla.org") != std::string::npos);
  // Чужой ключ отклоняется
  EXPECT_TRUE(!DecryptSyncRecord(*wrongKeys, *env).has_value());
  // Подмена коллекции (AAD mismatch) отклоняется
  auto badAad = *env;
  badAad.collection = "history";
  EXPECT_TRUE(!DecryptSyncRecord(*keysB, badAad).has_value());
  // Подмена 1 символа в шифротексте отклоняется
  auto badCt = *env;
  badCt.ciphertextB64[0] = (badCt.ciphertextB64[0] == 'A') ? 'B' : 'A';
  EXPECT_TRUE(!DecryptSyncRecord(*keysB, badCt).has_value());

  // Сквозная HTTP-синхронизация двух независимых BrowserEngine через zero-knowledge сервер
  SyncStorageServer storageSrv;
  network::http::LocalHttpServer httpSrv;
  storageSrv.attachToHttpServer(httpSrv);
  EXPECT_TRUE(httpSrv.Start(0));
  network::http::HttpClient httpClient;

  chrome::BrowserEngine devA(400, 300);
  chrome::BrowserEngine devB(400, 300);

  // Устройство A создаёт закладку, историю, пароль и настройку
  devA.places().addBookmark("Bank Portal", "https://secret.bank.example/login", "Finance");
  devA.places().recordVisit("https://docs.firefox.dev/guide", "Firefox Guide", 1000, true);
  security::LoginEntry login;
  login.origin = "https://secret.bank.example";
  login.username = "alice";
  login.password = "SuperSecretPass99!";
  login.createdAtSec = 1000;
  login.lastUsedAtSec = 1000;
  devA.passwords().addLogin(login);
  devA.preferences()["ui.theme"] = "dark";

  SyncEngine syncA(*keysA);
  SyncEngine syncB(*keysB);

  auto repA1 = syncA.syncOverHttp(devA, httpClient, httpSrv.BaseUrl(), 1000);
  EXPECT_TRUE(repA1.ok);
  EXPECT_TRUE(repA1.uploaded >= 4);

  // Zero-Knowledge проверка: на сервере ТОЛЬКО шифротекст, ни одного plaintext секрета!
  std::string rawServer = storageSrv.dumpAllRawCiphertext();
  EXPECT_TRUE(rawServer.find("SuperSecretPass99!") == std::string::npos);
  EXPECT_TRUE(rawServer.find("secret.bank.example") == std::string::npos);
  EXPECT_TRUE(rawServer.find("Firefox Guide") == std::string::npos);

  // Устройство B синхронизируется с сервером и получает все 4 коллекции
  auto repB1 = syncB.syncOverHttp(devB, httpClient, httpSrv.BaseUrl(), 1010);
  EXPECT_TRUE(repB1.ok);
  EXPECT_EQ(repB1.decryptionFailures, size_t{0});
  EXPECT_TRUE(repB1.appliedBookmarks >= 1);
  EXPECT_TRUE(repB1.appliedHistory >= 1);
  EXPECT_TRUE(repB1.appliedPasswords >= 1);
  EXPECT_TRUE(repB1.appliedPrefs >= 1);
  auto bLogins = devB.passwords().findLoginsForOrigin("https://secret.bank.example");
  EXPECT_EQ(bLogins.size(), size_t{1});
  if (!bLogins.empty()) EXPECT_EQ(bLogins[0].password, "SuperSecretPass99!");
  EXPECT_EQ(devB.preferences()["ui.theme"], "dark");

  // Конфликт LWW: Устройство B меняет пароль с более свежим timestamp (1200) -> sync -> A получает новый пароль!
  if (!bLogins.empty()) {
    devB.passwords().updatePassword(bLogins[0].id, "RotatedPass2026!", 1200);
  }
  auto repB2 = syncB.syncOverHttp(devB, httpClient, httpSrv.BaseUrl(), 1200);
  EXPECT_TRUE(repB2.ok);
  auto repA2 = syncA.syncOverHttp(devA, httpClient, httpSrv.BaseUrl(), 1210);
  EXPECT_TRUE(repA2.ok);
  EXPECT_TRUE(repA2.conflictsResolved >= 1);
  auto aLogins = devA.passwords().findLoginsForOrigin("https://secret.bank.example");
  EXPECT_EQ(aLogins.size(), size_t{1});
  if (!aLogins.empty()) EXPECT_EQ(aLogins[0].password, "RotatedPass2026!");

  // Tombstone deletion: Устройство A удаляет закладку -> Устройство B после sync также удаляет её
  auto bmListA = devA.places().allBookmarks();
  EXPECT_TRUE(!bmListA.empty());
  if (!bmListA.empty()) {
    // Вычисляем id для tombstone тем же способом (или удаляем через recordTombstone по url-хэшу)
    auto bmHash = security::crypto::Digest(security::crypto::HashAlgorithm::Sha256,
                                           "bm:https://secret.bank.example/login");
    std::string bmSyncId = "bm_" + security::crypto::HexEncode(bmHash.data(), 8);
    devA.places().removeBookmark(bmListA[0].id);
    syncA.recordTombstone("bookmarks", bmSyncId, 1500);
    EXPECT_TRUE(syncA.syncOverHttp(devA, httpClient, httpSrv.BaseUrl(), 1500).ok);
    EXPECT_TRUE(syncB.syncOverHttp(devB, httpClient, httpSrv.BaseUrl(), 1510).ok);
    bool stillHasBank = false;
    for (const auto& bm : devB.places().allBookmarks()) {
      if (bm.url == "https://secret.bank.example/login") stillHasBank = true;
    }
    EXPECT_TRUE(!stillHasBank);
  }

  httpSrv.Stop();
}

//-----------------------------------------------------------------------------
// H3: BrowserChromeWindow UI (Ctrl+F, Ctrl+Shift+P, Ctrl+Alt+R, Hover Link, PDF)
//-----------------------------------------------------------------------------
void TestChromeWindowUiFeatures() {
  chrome::BrowserChromeWindow win(800, 600, /*preferHeadless=*/true);
  EXPECT_TRUE(win.open("Firefox C++ E2E"));

  auto* hw = dynamic_cast<widget::HeadlessWindow*>(&win.platformWindow());
  EXPECT_TRUE(hw != nullptr);

  auto* tab = win.engine().activeTab();
  EXPECT_TRUE(tab != nullptr);
  tab->loadHtml(R"HTML(
    <!doctype html><html><head><title>Article Page</title><style>
      body { margin: 0; font-size: 16px; }
      a { display: block; width: 200px; height: 40px; }
    </style></head><body>
      <a href="https://example.org/target">Visit Target Link</a>
      <article>
        <h1>Mozilla Firefox Architecture</h1>
        <p>Firefox uses Gecko and Stylo and WebRender to render Firefox pages fast and securely.
        This paragraph has enough words to satisfy the Reader Mode heuristics and verify that
        Firefox reader view extraction works cleanly end to end across multiple sentences.</p>
      </article>
    </body></html>
  )HTML", "https://news.mozilla.org/story");
  win.renderFrame();

  // 1. Наведение мыши на ссылку -> статус-бар отображает URL ссылки
  widget::MouseEvent mv;
  mv.kind = widget::MouseEventKind::Move;
  mv.x = 50.0f;
  mv.y = static_cast<float>(chrome::BrowserChromeWindow::kChromeHeight) + 15.0f;
  hw->injectMouse(mv);
  EXPECT_TRUE(win.stepEvents());
  EXPECT_EQ(win.statusBarText(), "https://example.org/target");

  // 2. Ctrl+F -> открывает панель Find-in-Page, ввод "Firefox", Enter -> nextMatch, Escape -> закрытие
  widget::KeyEvent ctrlF{widget::KeyCode::Character, "f", true, false, false, true};
  hw->injectKey(ctrlF);
  EXPECT_TRUE(win.stepEvents());
  EXPECT_TRUE(win.isFindBarVisible());

  for (char c : std::string("Firefox")) {
    hw->injectKey({widget::KeyCode::Character, std::string(1, c), false, false, false, true});
  }
  EXPECT_TRUE(win.stepEvents());
  EXPECT_EQ(win.findQuery(), "Firefox");
  EXPECT_TRUE(win.findStatusText().find("1 of ") == 0);

  hw->injectKey({widget::KeyCode::Enter, "", false, false, false, true});
  EXPECT_TRUE(win.stepEvents());
  EXPECT_TRUE(win.findStatusText().find("2 of ") == 0);

  hw->injectKey({widget::KeyCode::Escape, "", false, false, false, true});
  EXPECT_TRUE(win.stepEvents());
  EXPECT_TRUE(!win.isFindBarVisible());

  // 3. Ctrl+Alt+R -> Reader Mode включается и выключается обратно
  widget::KeyEvent ctrlAltR{widget::KeyCode::Character, "r", true, false, true, true};
  hw->injectKey(ctrlAltR);
  EXPECT_TRUE(win.stepEvents());
  EXPECT_TRUE(win.isReaderModeActive());
  EXPECT_TRUE(win.engine().activeTab()->url().find("about:reader") == 0);
  hw->injectKey(ctrlAltR);
  EXPECT_TRUE(win.stepEvents());
  EXPECT_TRUE(!win.isReaderModeActive());

  // 4. Экспорт PDF из окна
  auto tmpPdf = (std::filesystem::temp_directory_path() / "ffcpp_ui_h3_test.pdf").string();
  EXPECT_TRUE(win.exportActiveTabPdf(tmpPdf));
  {
    std::ifstream ifs(tmpPdf, std::ios::binary);
    std::string head(8, '\0');
    ifs.read(head.data(), 8);
    EXPECT_TRUE(head.rfind("%PDF-1.4", 0) == 0);
  }
  std::remove(tmpPdf.c_str());

  // 5. Ctrl+Shift+P -> открывает приватную вкладку (фиолетовый стиль в TabStrip)
  widget::KeyEvent ctrlShiftP{widget::KeyCode::Character, "p", true, true, false, true};
  hw->injectKey(ctrlShiftP);
  EXPECT_TRUE(win.stepEvents());
  EXPECT_TRUE(win.engine().activeTab()->isPrivate());
  EXPECT_TRUE(hw->title().find("[Private]") == 0);
  // Проверяем, что в верхней части представленного буфера (вкладки) есть фиолетовый пиксель приватной вкладки
  const auto& fb = hw->lastPresented();
  bool foundPurple = false;
  for (int y = 6; y < 28 && !foundPurple; ++y) {
    for (int x = 10; x < fb.width() - 10; ++x) {
      size_t off = (static_cast<size_t>(y) * static_cast<size_t>(fb.width()) + static_cast<size_t>(x)) * 4;
      uint8_t r = fb.data()[off], g = fb.data()[off + 1], b = fb.data()[off + 2];
      if (b > 140 && r > 90 && g < 70) {
        foundPurple = true;
        break;
      }
    }
  }
  EXPECT_TRUE(foundPurple);

  win.close();
}

}  // namespace

int main() {
  TestDevToolsDebuggerStyleAndMemory();
  TestFirefoxSyncE2ee();
  TestChromeWindowUiFeatures();

  std::cout << "[devtools_sync_ui_e2e_test] Passed: " << gPassed
            << ", Failed: " << gFailed << "\n";
  return gFailed == 0 ? 0 : 1;
}
