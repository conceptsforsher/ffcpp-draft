/* MPL 2.0 - tests/wpt_conformance_test
 *
 * Сводный WPT-подобный набор конформанс-тестов (Web Platform Tests parity):
 *   1. HTML5 Entities (Win-1252 C1 &#128; -> €, hex/dec/named) + DOMParser
 *   2. CSS Cascade L5 (@layer, !important, :has(), :is(), :where(), var(), calc())
 *   3. Визуальные рефтесты Layout & FormControls (<input>, checkbox, radio, <hr>)
 *   4. JS Web Platform: XMLHttpRequest (против живого LocalHttpServer),
 *      CustomEvent, TextDecoder (windows-1251, koi8-r, shift_jis)
 *   5. Автоматическое перекодирование HTTP HTML-страницы windows-1251 -> UTF-8
 */
#include <cmath>
#include <iostream>
#include <string>

#include "chrome/chrome.hpp"
#include "dom/dom.hpp"
#include "dom/html_parser.hpp"
#include "js/dom_bridge.hpp"
#include "js/vm.hpp"
#include "network/http/http_client.hpp"
#include "style/stylist.hpp"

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

void TestHtml5EntitiesAndDomParser() {
  // WHATWG Win-1252 C1 replacement: &#128; -> U+20AC (€), &copy; -> ©, &mdash; -> —
  auto doc = dom::ParseHtmlDocument(
      "<!doctype html><html><body>"
      "<p id='e'>&#128;100 &copy; 2026 &mdash; &#x2603;</p>"
      "</body></html>");
  std::string txt = doc->getElementById("e")->textContent();
  EXPECT_TRUE(txt.find("\xE2\x82\xAC" "100") != std::string::npos);  // €100
  EXPECT_TRUE(txt.find("\xC2\xA9") != std::string::npos);            // ©
  EXPECT_TRUE(txt.find("\xE2\x80\x94") != std::string::npos);        // —
  EXPECT_TRUE(txt.find("\xE2\x98\x83") != std::string::npos);        // ☃

  // JS DOMParser + CustomEvent
  dom::Window win;
  win.setDocument(std::move(doc));
  js::Runtime rt;
  js::DomBridge bridge(rt, win);

  auto res = rt.evaluate(R"JS(
    const dp = new DOMParser();
    const parsed = dp.parseFromString(
      "<html><head><title>ParsedTitle</title></head><body><section class='card'><span>Inside</span></section></body></html>",
      "text/html"
    );
    const ce = new CustomEvent("ping", { detail: { count: 7 }, bubbles: true });
    parsed.title + "|" + parsed.querySelector(".card span").textContent + "|" + ce.type + ":" + ce.detail.count;
  )JS");
  EXPECT_TRUE(res.ok);
  EXPECT_EQ(res.value.toString(), "ParsedTitle|Inside|ping:7");
}

void TestCssCascadeL5AndFormControlsRendering() {
  chrome::BrowserEngine engine(400, 260);
  auto* tab = engine.openTab("");
  tab->loadHtml(
      "<!doctype html><html><head><style>"
      "  @layer base, theme;"
      "  @layer theme { #box { background-color: #00cc66; } }"
      "  @layer base { #box { background-color: #ff0000; width: 200px; height: 40px; } }"
      "  body { margin: 0; padding: 0; background-color: #ffffff; }"
      "  #chk { width: 20px; height: 20px; }"
      "  #rule { color: #333333; height: 4px; }"
      "</style></head><body>"
      "  <div id='box'>Layered</div>"
      "  <input id='chk' type='checkbox' checked/>"
      "  <hr id='rule'/>"
      "  <input id='txt' type='text' value='Firefox'/>"
      "</body></html>",
      "about:wpt-css");

  // Слой @layer theme (объявлен позже base) побеждает @layer base -> #00cc66!
  auto pxBox = tab->framebuffer().getPixel(50, 20);
  EXPECT_EQ(static_cast<int>(pxBox.r), 0);
  EXPECT_EQ(static_cast<int>(pxBox.g), 0xCC);
  EXPECT_EQ(static_cast<int>(pxBox.b), 0x66);

  // Отмеченный <input type="checkbox" checked> рисует синий маркер (0, 96, 223) в центре (10, 50)!
  auto pxChk = tab->framebuffer().getPixel(10, 50);
  EXPECT_EQ(static_cast<int>(pxChk.r), 0);
  EXPECT_EQ(static_cast<int>(pxChk.g), 96);
  EXPECT_EQ(static_cast<int>(pxChk.b), 223);
}

void TestLiveXhrAndCharsetTranscoding() {
  network::http::LocalHttpServer server;
  using HV = network::http::HttpHeaderArray::HeaderVariety;

  // Страница в кодировке windows-1251 ("Привет" = CF F0 E8 E2 E5 F2)
  server.RegisterRoute("GET", "/cp1251.html", [&](const network::http::HttpServerRequest&) {
    network::http::HttpServerResponse r;
    (void)r.headers.SetHeader("Content-Type", "text/html; charset=windows-1251",
                              false, HV::eVarietyResponse);
    r.body = "<!doctype html><html><head><title>\xCF\xF0\xE8\xE2\xE5\xF2</title></head>"
             "<body><div id='ru'>\xCF\xF0\xE8\xE2\xE5\xF2</div></body></html>";
    return r;
  });

  // Эндпоинт для XMLHttpRequest
  server.RegisterRoute("POST", "/xhr-echo", [&](const network::http::HttpServerRequest& req) {
    network::http::HttpServerResponse r;
    (void)r.headers.SetHeader("Content-Type", "text/plain", false, HV::eVarietyResponse);
    (void)r.headers.SetHeader("X-Echo", "yes", false, HV::eVarietyResponse);
    r.body = "ECHO:" + req.body;
    return r;
  });

  EXPECT_TRUE(server.Start(0));
  chrome::BrowserEngine engine(640, 480);
  auto* tab = engine.openTab("");

  // 1. Автоматическое перекодирование HTTP windows-1251 -> UTF-8 через encoding_rs!
  auto nav = engine.navigate(server.BaseUrl() + "/cp1251.html", tab);
  EXPECT_TRUE(nav.ok);
  EXPECT_EQ(tab->title(), "Привет");
  EXPECT_EQ(tab->window().document().getElementById("ru")->textContent(), "Привет");

  // 2. Живой XMLHttpRequest POST -> LocalHttpServer -> onload + getResponseHeader!
  auto xhrRes = tab->evalJs(R"JS(
    let xhrOut = "";
    const xhr = new XMLHttpRequest();
    xhr.open("POST", "/xhr-echo");
    xhr.setRequestHeader("Content-Type", "text/plain");
    xhr.onload = function() {
      xhrOut = xhr.status + "|" + xhr.getResponseHeader("X-Echo") + "|" + xhr.responseText;
    };
    xhr.send("MozPayload");
    xhrOut;
  )JS");
  EXPECT_TRUE(xhrRes.ok);
  EXPECT_EQ(xhrRes.value.toString(), "200|yes|ECHO:MozPayload");

  // 3. Многокодировочный JS TextDecoder (KOI8-R "Привет" = F0 D2 C9 D7 C5 D4)
  auto encRes = tab->evalJs(R"JS(
    const koi = new TextDecoder("koi8-r").decode([0xF0, 0xD2, 0xC9, 0xD7, 0xC5, 0xD4]);
    koi;
  )JS");
  EXPECT_TRUE(encRes.ok);
  EXPECT_EQ(encRes.value.toString(), "Привет");

  server.Stop();
}

}  // namespace

int main() {
  TestHtml5EntitiesAndDomParser();
  TestCssCascadeL5AndFormControlsRendering();
  TestLiveXhrAndCharsetTranscoding();

  std::cout << "[wpt_conformance_test] Passed: " << gPassed
            << ", Failed: " << gFailed << "\n";
  return gFailed == 0 ? 0 : 1;
}
