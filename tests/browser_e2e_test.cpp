/* MPL 2.0 - tests/browser_e2e_test.cpp
 *
 * Полноценный сквозной E2E-тест всего браузера Firefox C++:
 *   LocalHttpServer (TCP HTTP/1.1) -> Necko (HttpClient + CookieService + HttpCache)
 *   -> <link rel="stylesheet"> -> HTML5 Parser -> DOM -> JS Engine (<script> + Canvas2D + click)
 *   -> Stylo CSS4 Cascade -> Gecko Layout (Flex/Grid/Block) -> Compositor/WebRender/SWGL
 *   -> точная проверка пикселей, PNG-файла на диске, переходов по ссылкам,
 *      Places/AwesomeBar, Tracking Protection, SessionStore и BrowserChromeWindow!
 */
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "chrome/chrome.hpp"
#include "network/http/http_client.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

#define EXPECT_TRUE(cond)                                                     \
  do {                                                                        \
    if (cond) {                                                               \
      ++gPassed;                                                              \
    } else {                                                                  \
      ++gFailed;                                                              \
      std::cerr << "FAIL [" << __func__ << ":" << __LINE__ << "]: " #cond     \
                << "\n";                                                      \
    }                                                                         \
  } while (0)

#define EXPECT_EQ(a, b)                                                       \
  do {                                                                        \
    auto _a = (a);                                                            \
    auto _b = (b);                                                            \
    if (_a == _b) {                                                           \
      ++gPassed;                                                              \
    } else {                                                                  \
      ++gFailed;                                                              \
      std::cerr << "FAIL [" << __func__ << ":" << __LINE__ << "]: " #a        \
                << " != " #b << " (" << _a << " vs " << _b << ")\n";          \
    }                                                                         \
  } while (0)

// 1. Сквозной тест полного браузера поверх живого локального HTTP-сервера!
void TestFullEndToEndHttpBrowser() {
  network::http::LocalHttpServer server;

  std::string observedCookieOnPage2;

  using HV = network::http::HttpHeaderArray::HeaderVariety;

  server.RegisterRoute("GET", "/theme.css", [](const network::http::HttpServerRequest&) {
    network::http::HttpServerResponse r;
    (void)r.headers.SetHeader("Content-Type", "text/css", false, HV::eVarietyResponse);
    (void)r.headers.SetHeader("Cache-Control", "max-age=600", false, HV::eVarietyResponse);
    r.body = R"(
      body { margin: 0; background-color: #f0f0f0; }
      #banner { height: 80px; background-color: #1144aa; color: #ffffff; }
      #banner.js-active { background-color: #00aa44; }
      #nav-link { display: block; width: 200px; height: 40px; background-color: #ff6600; }
    )";
    return r;
  });

  server.RegisterRoute("GET", "/index.html", [](const network::http::HttpServerRequest&) {
    network::http::HttpServerResponse r;
    (void)r.headers.SetHeader("Content-Type", "text/html; charset=utf-8", false, HV::eVarietyResponse);
    (void)r.headers.SetHeader("Set-Cookie", "session=ffcpp42; Path=/", true, HV::eVarietyResponse);
    (void)r.headers.SetHeader("Cache-Control", "max-age=300", false, HV::eVarietyResponse);
    r.body = R"(<!doctype html>
<html>
<head>
  <title>E2E Start</title>
  <link rel="stylesheet" href="/theme.css">
</head>
<body>
  <div id="banner">Welcome</div>
  <a id="nav-link" href="/page2">Go Page 2</a>
  <canvas id="art" width="60" height="60"></canvas>
  <script>
    document.title = 'E2E Loaded by JS';
    const b = document.getElementById('banner');
    b.classList.add('js-active');
    b.textContent = 'Activated';
    const ctx = document.getElementById('art').getContext('2d');
    ctx.fillStyle = '#cc00ff';
    ctx.fillRect(0, 0, 60, 60);
    console.log('e2e-ready');
  </script>
</body>
</html>)";
    return r;
  });

  server.RegisterRoute("GET", "/api/info", [&](const network::http::HttpServerRequest&) {
    network::http::HttpServerResponse r;
    (void)r.headers.SetHeader("Content-Type", "application/json", false, HV::eVarietyResponse);
    r.body = R"({"engine":"FirefoxCpp","status":"live"})";
    return r;
  });

  server.RegisterRoute("GET", "/page2", [&](const network::http::HttpServerRequest& req) {
    observedCookieOnPage2 = std::string(req.headers.PeekHeader(network::http::headers::Cookie));
    network::http::HttpServerResponse r;
    (void)r.headers.SetHeader("Content-Type", "text/html", false, HV::eVarietyResponse);
    r.body = "<!doctype html><html><head><title>Page Two</title>"
             "<style>body{margin:0;background-color:#222222;}</style></head>"
             "<body><h1>Reached Page 2</h1></body></html>";
    return r;
  });

  EXPECT_TRUE(server.Start(0));
  std::string base = server.BaseUrl();

  chrome::BrowserEngine engine(640, 480);
  auto* tab = engine.openTab("");

  // Шаг 1: Загружаем /index.html через настоящий TCP HTTP/1.1 клиент
  auto nav1 = engine.navigate(base + "/index.html", tab);
  EXPECT_TRUE(nav1.ok);
  EXPECT_EQ(nav1.httpStatus, 200u);
  EXPECT_EQ(tab->title(), "E2E Loaded by JS");
  EXPECT_EQ(tab->window().consoleLogs.size(), size_t{1});
  EXPECT_EQ(tab->window().consoleLogs[0], "e2e-ready");

  // Проверяем точные пиксели отрендеренного кадра!
  // 1) #banner получил зелёный цвет (#00aa44) благодаря внешнему /theme.css + JS classList.add!
  auto pxBanner = tab->framebuffer().getPixel(100, 40);
  EXPECT_EQ(static_cast<int>(pxBanner.r), 0);
  EXPECT_EQ(static_cast<int>(pxBanner.g), 0xAA);
  EXPECT_EQ(static_cast<int>(pxBanner.b), 0x44);

  // 2) #nav-link оранжевый (#ff6600) ниже баннера (y = 80..120)
  auto pxLink = tab->framebuffer().getPixel(50, 100);
  EXPECT_EQ(static_cast<int>(pxLink.r), 0xFF);
  EXPECT_EQ(static_cast<int>(pxLink.g), 0x66);
  EXPECT_EQ(static_cast<int>(pxLink.b), 0x00);

  // 3) <canvas id="art"> фиолетовый (#cc00ff) нарисован из JS (y = 120..180)
  auto pxCanvas = tab->framebuffer().getPixel(30, 150);
  EXPECT_EQ(static_cast<int>(pxCanvas.r), 0xCC);
  EXPECT_EQ(static_cast<int>(pxCanvas.g), 0x00);
  EXPECT_EQ(static_cast<int>(pxCanvas.b), 0xFF);

  // Шаг 2: Сохраняем настоящий PNG на диск и проверяем сигнатуру
  std::string pngPath = "/tmp/ffcpp_e2e_test_frame.png";
  EXPECT_TRUE(tab->saveScreenshotPng(pngPath));
  {
    std::ifstream ifs(pngPath, std::ios::binary);
    char sig[4] = {};
    ifs.read(sig, 4);
    EXPECT_TRUE(ifs.good());
    EXPECT_EQ(static_cast<unsigned char>(sig[0]), 137u);
    EXPECT_EQ(sig[1], 'P');
    EXPECT_EQ(sig[2], 'N');
    EXPECT_EQ(sig[3], 'G');
  }
  std::remove(pngPath.c_str());

  // Шаг 3: Интерактивный клик по ссылке #nav-link -> переход на /page2 с передачей Cookie!
  auto href = tab->handleClick(50.0f, 100.0f);
  EXPECT_TRUE(href.has_value());
  EXPECT_EQ(*href, "/page2");
  auto nav2 = engine.navigate(base + *href, tab);
  EXPECT_TRUE(nav2.ok);
  EXPECT_EQ(tab->title(), "Page Two");
  EXPECT_TRUE(observedCookieOnPage2.find("session=ffcpp42") != std::string::npos);

  // Шаг 4: Повторный запрос /index.html должен прийти из HTTP Cache (FreshHit)!
  auto navCached = engine.navigate(base + "/index.html", tab);
  EXPECT_TRUE(navCached.ok);
  bool sawCacheHit = false;
  for (const auto& entry : engine.networkLog()) {
    if (entry.url == base + "/index.html" && entry.fromCache) sawCacheHit = true;
  }
  EXPECT_TRUE(sawCacheHit);

  // Шаг 5: FindBar, <img> декодирование и DevTools Box Model Inspector
  EXPECT_EQ(tab->findInPage("Activated"), size_t{1});
  std::string boxJson = tab->inspectBoxModel("#banner");
  EXPECT_TRUE(boxJson.find("\"width\":640") != std::string::npos);
  EXPECT_TRUE(boxJson.find("\"height\":80") != std::string::npos);

  // Шаг 6: Проверка реального рендеринга <img> (data:image/svg+xml) через image_decoder + PresShell
  tab->loadHtml(
      "<!doctype html><html><body style='margin:0;padding:0;background:#ffffff;'>"
      "<img id='badge' width='60' height='60' "
      "src='data:image/svg+xml,<svg width=\"60\" height=\"60\">"
      "<rect x=\"0\" y=\"0\" width=\"60\" height=\"60\" fill=\"#ff5500\"/></svg>'/>"
      "</body></html>",
      "about:img-test");
  auto imgPx = tab->framebuffer().getPixel(30, 30);
  EXPECT_EQ(imgPx.r, 255);
  EXPECT_EQ(imgPx.g, 0x55);
  EXPECT_EQ(imgPx.b, 0);

  // Шаг 7: Интеграция CSP Level 3 (<meta http-equiv>) и Accessibility Tree Inspector
  tab->loadHtml(
      "<!doctype html><html><head><title>CSP Secure</title>"
      "<meta http-equiv='Content-Security-Policy' content=\"script-src 'nonce-ok42'\">"
      "</head><body>"
      "<main><h1 id='status'>Safe</h1><button>Launch</button></main>"
      "<script>document.getElementById('status').textContent = 'HACKED';</script>"
      "<script nonce='ok42'>document.getElementById('status').textContent = 'Trusted';</script>"
      "</body></html>",
      "https://secure.example.test/");
  EXPECT_EQ(tab->window().document().getElementById("status")->textContent(), "Trusted");
  EXPECT_TRUE(!tab->csp().violations().empty());
  std::string a11yJson = tab->dumpAccessibilityTreeJson();
  EXPECT_TRUE(a11yJson.find("\"role\":\"heading\"") != std::string::npos);
  EXPECT_TRUE(a11yJson.find("\"name\":\"Launch\"") != std::string::npos);

  // Шаг 8: Сквозной живой сетевой fetch('/api/info') через JS Promise -> Necko HttpClient -> DOM!
  auto navApi = engine.navigate(base + "/index.html");
  EXPECT_TRUE(navApi.ok);
  auto fetchRes = engine.activeTab()->evalJs(
      "fetch('/api/info')"
      "  .then(r => r.json())"
      "  .then(d => { document.getElementById('banner').textContent = d.engine + ':' + d.status; });",
      true);
  EXPECT_TRUE(fetchRes.ok);
  EXPECT_EQ(engine.activeTab()->window().document().getElementById("banner")->textContent(),
            "FirefoxCpp:live");

  server.Stop();
}

// 2. Тест Places/AwesomeBar, Tracking Protection, SessionStore, about:* и BrowserChromeWindow
void TestChromeSubsystems() {
  chrome::BrowserChromeWindow win(800, 600, /*preferHeadless=*/true);
  EXPECT_TRUE(win.open("Firefox C++ Test"));

  auto& eng = win.engine();
  EXPECT_TRUE(eng.navigate("about:version").ok);
  EXPECT_TRUE(eng.activeTab()->title().find("about:version") != std::string::npos);

  EXPECT_TRUE(eng.navigate("about:networking").ok);
  EXPECT_TRUE(eng.navigate("about:config").ok);
  EXPECT_TRUE(eng.navigate("about:memory").ok);

  // Tracking Protection блокирует известные трекеры
  auto blockedNav = eng.navigate("https://google-analytics.com/collect");
  EXPECT_TRUE(!blockedNav.ok);
  EXPECT_TRUE(eng.trackingProtection().blockedCount() >= 1);

  // Places / AwesomeBar autocomplete
  eng.places().recordVisit("https://mozilla.org/firefox", "Mozilla Firefox", 1000, true);
  eng.places().recordVisit("https://mozilla.org/firefox", "Mozilla Firefox", 1100, true);
  auto sugg = eng.places().autocomplete("mozilla");
  EXPECT_TRUE(!sugg.empty());
  EXPECT_EQ(sugg[0].url, "https://mozilla.org/firefox");

  // SessionStore JSON save & restore нескольких вкладок
  eng.openTab("about:home");
  eng.openTab("about:version");
  std::string sessionJson = eng.saveSessionJson();
  EXPECT_TRUE(sessionJson.find("about:version") != std::string::npos);

  chrome::BrowserEngine restored(800, 600);
  EXPECT_TRUE(restored.restoreSessionJson(sessionJson));
  EXPECT_EQ(restored.tabs().size(), eng.tabs().size());

  // Рендеринг полноценного окна Chrome + Контент
  win.renderFrame();
  auto* headlessWin = dynamic_cast<widget::HeadlessWindow*>(&win.platformWindow());
  EXPECT_TRUE(headlessWin != nullptr);
  EXPECT_TRUE(headlessWin->presentedFrames() >= 2);
}

}  // namespace

int main() {
  TestFullEndToEndHttpBrowser();
  TestChromeSubsystems();

  std::cout << "[browser_e2e_test] Passed: " << gPassed << ", Failed: " << gFailed
            << "\n";
  return gFailed == 0 ? 0 : 1;
}
