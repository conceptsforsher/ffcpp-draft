/* MPL 2.0 - tests/streams_containers_extensions_test
 *
 * Сквозная проверка подсистем Волны D:
 *   1. Firefox Multi-Account Containers (userContextId), Private Browsing
 *      и Total Cookie Protection / dFPI (изоляция cookies/cache/history/sessionstore)
 *   2. WHATWG Streams API (ReadableStream/WritableStream/TransformStream/tee/pipeThrough),
 *      W3C CompressionStream / DecompressionStream (zlib gzip/deflate/deflate-raw),
 *      XMLHttpRequest и Server-Sent Events (EventSource) поверх живого HTTP-сервера
 *   3. CSS Filter Effects (invert, grayscale), mix-blend-mode (multiply),
 *      aspect-ratio и text-overflow: ellipsis с проверкой пикселей и раскладки
 *   4. WebExtensions MV3 declarativeNetRequest (приоритеты, allow/block/redirect/upgradeScheme)
 *      и живая инъекция JS API browser.{runtime, storage.local, tabs, declarativeNetRequest}
 */
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "chrome/chrome.hpp"
#include "extensions/extension_manager.hpp"
#include "network/http/http_client.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

void ExpectTrue(bool cond, const char* expr, int line) {
  if (cond) {
    ++gPassed;
  } else {
    ++gFailed;
    std::cerr << "[FAIL] line " << line << ": " << expr << "\n";
  }
}

#define EXPECT_TRUE(x) ExpectTrue(static_cast<bool>(x), #x, __LINE__)

//-----------------------------------------------------------------------------
// 1. Multi-Account Containers, Private Browsing и dFPI Total Cookie Protection
//-----------------------------------------------------------------------------
void TestContainersPrivateBrowsingAndDfpi() {
  network::http::LocalHttpServer server;
  server.RegisterRoute("GET", "/set-cookie", [](const network::http::HttpServerRequest& req) {
    network::http::HttpServerResponse r;
    std::string val = "none";
    if (auto p = req.query.find("val="); p != std::string::npos) {
      val = req.query.substr(p + 4);
    }
    using HV = network::http::HttpHeaderArray::HeaderVariety;
    (void)r.headers.SetHeader("Content-Type", "text/html; charset=utf-8", false, HV::eVarietyResponse);
    (void)r.headers.SetHeader("Set-Cookie", "sid=" + val + "; Path=/", false, HV::eVarietyResponse);
    (void)r.headers.SetHeader("Cache-Control", "no-store", false, HV::eVarietyResponse);
    r.body = "<!doctype html><html><head><title>Set " + val + "</title></head><body>ok</body></html>";
    return r;
  });

  server.RegisterRoute("GET", "/echo-cookie", [](const network::http::HttpServerRequest& req) {
    network::http::HttpServerResponse r;
    std::string ck;
    (void)req.headers.GetHeader(network::http::HeaderAtom("Cookie"), ck);
    using HV = network::http::HttpHeaderArray::HeaderVariety;
    (void)r.headers.SetHeader("Content-Type", "text/html; charset=utf-8", false, HV::eVarietyResponse);
    (void)r.headers.SetHeader("Cache-Control", "no-store", false, HV::eVarietyResponse);
    r.body = "<!doctype html><html><head><title>Echo</title></head><body><div id='ck'>" +
             ck + "</div></body></html>";
    return r;
  });

  server.RegisterRoute("GET", "/tp-set", [](const network::http::HttpServerRequest& req) {
    network::http::HttpServerResponse r;
    std::string val = "v";
    if (auto p = req.query.find("v="); p != std::string::npos) {
      val = req.query.substr(p + 2);
    }
    using HV = network::http::HttpHeaderArray::HeaderVariety;
    (void)r.headers.SetHeader("Content-Type", "text/plain", false, HV::eVarietyResponse);
    (void)r.headers.SetHeader("Access-Control-Allow-Origin", "*", false, HV::eVarietyResponse);
    (void)r.headers.SetHeader("Set-Cookie", "tp=" + val + "; Path=/", false, HV::eVarietyResponse);
    r.body = "set:" + val;
    return r;
  });

  server.RegisterRoute("GET", "/tp-echo", [](const network::http::HttpServerRequest& req) {
    network::http::HttpServerResponse r;
    std::string ck;
    (void)req.headers.GetHeader(network::http::HeaderAtom("Cookie"), ck);
    using HV = network::http::HttpHeaderArray::HeaderVariety;
    (void)r.headers.SetHeader("Content-Type", "text/plain", false, HV::eVarietyResponse);
    (void)r.headers.SetHeader("Access-Control-Allow-Origin", "*", false, HV::eVarietyResponse);
    r.body = ck;
    return r;
  });

  EXPECT_TRUE(server.Start(0));
  std::string base = server.BaseUrl();

  chrome::BrowserEngine eng(640, 480);
  auto* tabPersonal = eng.openContainerTab(chrome::kContainerPersonal, base + "/set-cookie?val=personal_111");
  auto* tabWork = eng.openContainerTab(chrome::kContainerWork, base + "/set-cookie?val=work_222");
  auto* tabPrivate = eng.openPrivateTab(base + "/set-cookie?val=secret_999");

  EXPECT_TRUE(tabPersonal != nullptr && tabPersonal->userContextId() == chrome::kContainerPersonal);
  EXPECT_TRUE(tabWork != nullptr && tabWork->userContextId() == chrome::kContainerWork);
  EXPECT_TRUE(tabPrivate != nullptr && tabPrivate->isPrivate());
  EXPECT_TRUE(tabPersonal->originAttributes().cookieStoreId() == "firefox-container-1");
  EXPECT_TRUE(tabWork->originAttributes().cookieStoreId() == "firefox-container-2");
  EXPECT_TRUE(tabPrivate->originAttributes().cookieStoreId() == "firefox-private");
  EXPECT_TRUE(eng.privateTabCount() == 1);

  // Каждая вкладка видит строго свою изолированную банку cookies
  EXPECT_TRUE(eng.navigate(base + "/echo-cookie", tabPersonal).ok);
  EXPECT_TRUE(eng.navigate(base + "/echo-cookie", tabWork).ok);
  EXPECT_TRUE(eng.navigate(base + "/echo-cookie", tabPrivate).ok);

  auto ckPersonal = tabPersonal->window().document().getElementById("ck")->textContent();
  auto ckWork = tabWork->window().document().getElementById("ck")->textContent();
  auto ckPrivate = tabPrivate->window().document().getElementById("ck")->textContent();
  EXPECT_TRUE(ckPersonal == "sid=personal_111");
  EXPECT_TRUE(ckWork == "sid=work_222");
  EXPECT_TRUE(ckPrivate == "sid=secret_999");

  // Приватный URL не попал в PlacesDatabase (историю), а обычные/контейнерные попали
  EXPECT_TRUE(eng.places().history().find(base + "/set-cookie?val=personal_111") !=
              eng.places().history().end());
  EXPECT_TRUE(eng.places().history().find(base + "/set-cookie?val=secret_999") ==
              eng.places().history().end());

  // SessionStore исключает приватные вкладки и сохраняет userContextId контейнерных вкладок
  std::string sess = eng.saveSessionJson();
  EXPECT_TRUE(sess.find("secret_999") == std::string::npos);
  chrome::BrowserEngine restored(640, 480);
  EXPECT_TRUE(restored.restoreSessionJson(sess));
  EXPECT_TRUE(restored.tabs().size() == 2);
  EXPECT_TRUE(restored.privateTabCount() == 0);
  EXPECT_TRUE(restored.tabs()[0]->userContextId() == chrome::kContainerPersonal);
  EXPECT_TRUE(restored.tabs()[1]->userContextId() == chrome::kContainerWork);

  // Закрытие последней приватной вкладки автоматически стирает приватные cookies
  EXPECT_TRUE(eng.closeTab(tabPrivate->id()));
  EXPECT_TRUE(eng.privateTabCount() == 0);
  auto* tabPrivate2 = eng.openPrivateTab("about:privatebrowsing");
  EXPECT_TRUE(tabPrivate2->title().find("Private Browsing") != std::string::npos);
  EXPECT_TRUE(eng.navigate(base + "/echo-cookie", tabPrivate2).ok);
  EXPECT_TRUE(tabPrivate2->window().document().getElementById("ck")->textContent().empty());

  // Total Cookie Protection (dFPI): сторонние fetch-запросы к 127.0.0.1
  // с двух разных top-level сайтов имеют раздельные партиции cookies
  EXPECT_TRUE(eng.isDfpiEnabled());
  auto* siteA = eng.openTab("");
  siteA->loadHtml("<!doctype html><html><body>A</body></html>", "http://site-a.test/index.html");
  auto* siteB = eng.openTab("");
  siteB->loadHtml("<!doctype html><html><body>B</body></html>", "http://site-b.test/index.html");

  auto rA1 = siteA->evalJs(
      "var outA = '';"
      "fetch('" + base + "/tp-set?v=fromA')"
      ".then(function(){ return fetch('" + base + "/tp-echo'); })"
      ".then(function(r){ return r.text(); })"
      ".then(function(t){ outA = t; });");
  EXPECT_TRUE(rA1.ok);
  EXPECT_TRUE(siteA->evalJs("outA").value.toString() == "tp=fromA");

  auto rB1 = siteB->evalJs(
      "var beforeB = 'x', afterB = 'x';"
      "fetch('" + base + "/tp-echo')"
      ".then(function(r){ return r.text(); })"
      ".then(function(t){ beforeB = t; return fetch('" + base + "/tp-set?v=fromB'); })"
      ".then(function(){ return fetch('" + base + "/tp-echo'); })"
      ".then(function(r){ return r.text(); })"
      ".then(function(t){ afterB = t; });");
  EXPECT_TRUE(rB1.ok);
  EXPECT_TRUE(siteB->evalJs("beforeB").value.toString().empty());
  EXPECT_TRUE(siteB->evalJs("afterB").value.toString() == "tp=fromB");

  // Сайт A по-прежнему видит только свою партицию fromA
  auto rA2 = siteA->evalJs(
      "var checkA = '';"
      "fetch('" + base + "/tp-echo').then(function(r){ return r.text(); }).then(function(t){ checkA = t; });");
  EXPECT_TRUE(rA2.ok);
  EXPECT_TRUE(siteA->evalJs("checkA").value.toString() == "tp=fromA");

  server.Stop();
}

//-----------------------------------------------------------------------------
// 2. WHATWG Streams + zlib CompressionStream + XMLHttpRequest + EventSource
//-----------------------------------------------------------------------------
void TestStreamsCompressionXhrAndSse() {
  network::http::LocalHttpServer server;
  server.RegisterRoute("POST", "/xhr-api", [](const network::http::HttpServerRequest& req) {
    network::http::HttpServerResponse r;
    std::string customHdr;
    (void)req.headers.GetHeader(network::http::HeaderAtom("X-Test-Hdr"), customHdr);
    using HV = network::http::HttpHeaderArray::HeaderVariety;
    (void)r.headers.SetHeader("Content-Type", "application/json", false, HV::eVarietyResponse);
    (void)r.headers.SetHeader("X-Echo-Hdr", customHdr, false, HV::eVarietyResponse);
    (void)r.headers.SetHeader("Access-Control-Allow-Origin", "*", false, HV::eVarietyResponse);
    r.body = "{\"received\":\"" + req.body + "\",\"hdr\":\"" + customHdr + "\"}";
    return r;
  });

  server.RegisterRoute("GET", "/sse-stream", [](const network::http::HttpServerRequest&) {
    network::http::HttpServerResponse r;
    using HV = network::http::HttpHeaderArray::HeaderVariety;
    (void)r.headers.SetHeader("Content-Type", "text/event-stream", false, HV::eVarietyResponse);
    (void)r.headers.SetHeader("Cache-Control", "no-cache", false, HV::eVarietyResponse);
    (void)r.headers.SetHeader("Access-Control-Allow-Origin", "*", false, HV::eVarietyResponse);
    r.body =
        ": keepalive comment\n"
        "id: 42\n"
        "data: line1\n"
        "data: line2\n"
        "\n"
        "event: ticker\n"
        "id: 43\n"
        "data: {\"price\":99}\n"
        "\n";
    return r;
  });

  EXPECT_TRUE(server.Start(0));
  std::string base = server.BaseUrl();

  chrome::BrowserEngine eng(640, 480);
  auto* tab = eng.openTab("");
  tab->loadHtml("<!doctype html><html><body>Streams & XHR</body></html>", base + "/app");

  // 2a. ReadableStream, tee, TransformStream, pipeThrough, WritableStream
  auto rStreams = tab->evalJs(R"JS(
    var collected = [];
    var rs = new ReadableStream({
      start: function(c) { c.enqueue('alpha'); c.enqueue('beta'); c.close(); }
    });
    var pair = rs.tee();
    var upper = new TransformStream({
      transform: function(chunk, ctrl) { ctrl.enqueue(chunk.toUpperCase()); },
      flush: function(ctrl) { ctrl.enqueue('END'); }
    });
    var ws = new WritableStream({
      write: function(ch) { collected.push(ch); }
    });
    pair[0].pipeThrough(upper).pipeTo(ws);

    var teeRead = [];
    var rdr = pair[1].getReader();
    var lockedWhileReading = pair[1].locked;
    rdr.read().then(function(x){ if (!x.done) teeRead.push(x.value); return rdr.read(); })
              .then(function(x){ if (!x.done) teeRead.push(x.value); return rdr.read(); })
              .then(function(x){ teeRead.push(x.done ? 'DONE' : 'MORE'); rdr.releaseLock(); });
  )JS");
  EXPECT_TRUE(rStreams.ok);
  EXPECT_TRUE(tab->evalJs("collected.join(',')").value.toString() == "ALPHA,BETA,END");
  EXPECT_TRUE(tab->evalJs("lockedWhileReading").value.toBoolean());
  EXPECT_TRUE(!tab->evalJs("pair[1].locked").value.toBoolean());
  EXPECT_TRUE(tab->evalJs("teeRead.join(',')").value.toString() == "alpha,beta,DONE");

  // 2b. Реальное zlib-сжатие и декомпрессия (gzip + deflate + deflate-raw)
  auto rComp = tab->evalJs(R"JS(
    var origText = 'Mozilla Firefox C++20 CompressionStream payload! '.repeat(20);
    var gzipBytes = null;
    var gzipRoundTrip = '';
    var rawRoundTrip = '';
    var badFmtThrew = false;
    var corruptRejected = false;

    try { new CompressionStream('unknown-codec'); } catch (e) { badFmtThrew = true; }

    var src = new ReadableStream({
      start: function(c) { c.enqueue(origText); c.close(); }
    });
    var compressed = src.pipeThrough(new TextEncoderStream())
                        .pipeThrough(new CompressionStream('gzip'));
    var cr = compressed.getReader();
    cr.read().then(function(res) {
      gzipBytes = res.value;
      var decompSrc = new ReadableStream({
        start: function(c) { c.enqueue(gzipBytes); c.close(); }
      });
      var out = decompSrc.pipeThrough(new DecompressionStream('gzip'))
                         .pipeThrough(new TextDecoderStream());
      return out.getReader().read();
    }).then(function(res2) {
      gzipRoundTrip = res2.value;
    });

    // Проверка deflate-raw
    var srcRaw = new ReadableStream({
      start: function(c) { c.enqueue('hello-deflate-raw-1234567890'); c.close(); }
    });
    srcRaw.pipeThrough(new TextEncoderStream())
          .pipeThrough(new CompressionStream('deflate-raw'))
          .pipeThrough(new DecompressionStream('deflate-raw'))
          .pipeThrough(new TextDecoderStream())
          .getReader().read().then(function(x) { rawRoundTrip = x.value; });

    // Проверка отклонения битого gzip-потока
    var badSrc = new ReadableStream({
      start: function(c) { c.enqueue(new Uint8Array([1, 2, 3, 4, 5])); c.close(); }
    });
    var ds = new DecompressionStream('gzip');
    badSrc.pipeTo(ds.writable).catch(function() { corruptRejected = true; });
  )JS");
  EXPECT_TRUE(rComp.ok);
  EXPECT_TRUE(tab->evalJs("badFmtThrew").value.toBoolean());
  EXPECT_TRUE(tab->evalJs("corruptRejected").value.toBoolean());
  // Gzip magic bytes: 0x1f 0x8b и сжатие > 2x
  EXPECT_TRUE(tab->evalJs("gzipBytes[0] === 0x1f && gzipBytes[1] === 0x8b").value.toBoolean());
  EXPECT_TRUE(tab->evalJs("gzipBytes.length < origText.length / 2").value.toBoolean());
  EXPECT_TRUE(tab->evalJs("gzipRoundTrip === origText").value.toBoolean());
  EXPECT_TRUE(tab->evalJs("rawRoundTrip === 'hello-deflate-raw-1234567890'").value.toBoolean());

  // 2c. Живой XMLHttpRequest к LocalHttpServer
  auto rXhr = tab->evalJs(
      "var xhrStates = []; var xhrDone = false; var xhrBody = ''; var xhrHdr = ''; var xhrStatus = 0;"
      "var xhr = new XMLHttpRequest();"
      "xhr.onreadystatechange = function() { xhrStates.push(xhr.readyState); };"
      "xhr.onload = function() {"
      "  xhrDone = true; xhrStatus = xhr.status; xhrBody = xhr.responseText;"
      "  xhrHdr = xhr.getResponseHeader('X-Echo-Hdr');"
      "};"
      "xhr.open('POST', '" + base + "/xhr-api');"
      "xhr.setRequestHeader('X-Test-Hdr', 'ffcpp-2026');"
      "xhr.send('hello-xhr');");
  EXPECT_TRUE(rXhr.ok);
  EXPECT_TRUE(tab->evalJs("xhrDone").value.toBoolean());
  EXPECT_TRUE(tab->evalJs("xhrStatus").value.toNumber() == 200.0);
  EXPECT_TRUE(tab->evalJs("xhrStates.join(',')").value.toString() == "1,2,3,4");
  EXPECT_TRUE(tab->evalJs("xhrHdr").value.toString() == "ffcpp-2026");
  EXPECT_TRUE(tab->evalJs("JSON.parse(xhrBody).received").value.toString() == "hello-xhr");

  // 2d. Живой EventSource (SSE text/event-stream)
  auto rSse = tab->evalJs(
      "var sseOpened = false; var sseMsg = ''; var sseMsgId = '';"
      "var sseTicker = ''; var sseTickerId = '';"
      "var es = new EventSource('" + base + "/sse-stream');"
      "es.onopen = function() { sseOpened = true; };"
      "es.onmessage = function(e) { sseMsg = e.data; sseMsgId = e.lastEventId; };"
      "es.addEventListener('ticker', function(e) { sseTicker = e.data; sseTickerId = e.lastEventId; });");
  EXPECT_TRUE(rSse.ok);
  EXPECT_TRUE(tab->evalJs("sseOpened").value.toBoolean());
  EXPECT_TRUE(tab->evalJs("sseMsg").value.toString() == "line1\nline2");
  EXPECT_TRUE(tab->evalJs("sseMsgId").value.toString() == "42");
  EXPECT_TRUE(tab->evalJs("JSON.parse(sseTicker).price").value.toNumber() == 99.0);
  EXPECT_TRUE(tab->evalJs("sseTickerId").value.toString() == "43");

  server.Stop();
}

//-----------------------------------------------------------------------------
// 3. CSS filter, mix-blend-mode, aspect-ratio, text-overflow: ellipsis
//-----------------------------------------------------------------------------
void TestCssFiltersBlendAspectRatioEllipsis() {
  chrome::BrowserTab tab(1, 400, 320);
  tab.loadHtml(R"HTML(<!doctype html><html><head><style>
    body { margin: 0; padding: 0; background-color: #ffffff; }
    #inv { position: absolute; left: 10px; top: 10px; width: 60px; height: 60px;
           background-color: #ff0000; filter: invert(1); }
    #gray { position: absolute; left: 90px; top: 10px; width: 60px; height: 60px;
            background-color: #ff0000; filter: grayscale(1); }
    #blendBg { position: absolute; left: 170px; top: 10px; width: 60px; height: 60px;
               background-color: #ffff00; }
    #blendFg { position: absolute; left: 170px; top: 10px; width: 60px; height: 60px;
               background-color: #00ffff; mix-blend-mode: multiply; }
    #ratio { position: absolute; left: 10px; top: 100px; width: 200px; aspect-ratio: 2 / 1;
             background-color: #00aa00; }
    #ellip { position: absolute; left: 10px; top: 220px; width: 90px;
             white-space: nowrap; overflow: hidden; text-overflow: ellipsis; font-size: 16px; }
  </style></head><body>
    <div id="inv"></div>
    <div id="gray"></div>
    <div id="blendBg"></div>
    <div id="blendFg"></div>
    <div id="ratio"></div>
    <div id="ellip">Supercalifragilisticexpialidocious</div>
  </body></html>)HTML", "https://css-test.local/");

  const auto& fb = tab.framebuffer();
  auto pixelAt = [&](int x, int y) {
    size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(fb.width()) +
                  static_cast<size_t>(x)) * 4;
    return std::array<uint8_t, 4>{fb.data()[idx], fb.data()[idx + 1],
                                  fb.data()[idx + 2], fb.data()[idx + 3]};
  };

  // #inv: invert(#ff0000) -> #00ffff (cyan)
  auto pInv = pixelAt(40, 40);
  EXPECT_TRUE(pInv[0] <= 15 && pInv[1] >= 240 && pInv[2] >= 240);

  // #gray: grayscale(#ff0000) -> нейтральный серый (R == G == B)
  auto pGray = pixelAt(120, 40);
  EXPECT_TRUE(std::abs(static_cast<int>(pGray[0]) - static_cast<int>(pGray[1])) <= 3);
  EXPECT_TRUE(std::abs(static_cast<int>(pGray[1]) - static_cast<int>(pGray[2])) <= 3);
  EXPECT_TRUE(pGray[0] > 30 && pGray[0] < 200);

  // #blendFg: multiply(#ffff00, #00ffff) -> #00ff00 (чистый зелёный)
  auto pBlend = pixelAt(200, 40);
  EXPECT_TRUE(pBlend[0] <= 15 && pBlend[1] >= 240 && pBlend[2] <= 15);

  // #ratio: width 200px, aspect-ratio 2/1 -> height 100px
  auto* ratioEl = tab.window().document().getElementById("ratio");
  const auto* ratioBox = tab.presShell().findBoxForElement(ratioEl);
  EXPECT_TRUE(ratioBox != nullptr);
  if (ratioBox) {
    EXPECT_TRUE(std::fabs(ratioBox->contentBox.width - 200.0f) < 1.5f);
    EXPECT_TRUE(std::fabs(ratioBox->contentBox.height - 100.0f) < 1.5f);
  }

  // #ellip: текст должен быть обрезан многоточием "..."
  auto* ellipEl = tab.window().document().getElementById("ellip");
  const auto* ellipBox = tab.presShell().findBoxForElement(ellipEl);
  EXPECT_TRUE(ellipBox != nullptr && !ellipBox->children.empty());
  if (ellipBox && !ellipBox->children.empty() && !ellipBox->children[0]->lines.empty()) {
    const std::string& rendered = ellipBox->children[0]->lines[0].text;
    EXPECT_TRUE(rendered.size() >= 3 &&
                rendered.compare(rendered.size() - 3, 3, "...") == 0);
    EXPECT_TRUE(rendered.size() < std::string("Supercalifragilisticexpialidocious").size());
  }
}

//-----------------------------------------------------------------------------
// 4. WebExtensions MV3 declarativeNetRequest + живые JS API browser.*
//-----------------------------------------------------------------------------
void TestWebExtensionsMv3DnrAndJsApis() {
  network::http::LocalHttpServer server;
  server.RegisterRoute("GET", "/redirected", [](const network::http::HttpServerRequest&) {
    network::http::HttpServerResponse r;
    using HV = network::http::HttpHeaderArray::HeaderVariety;
    (void)r.headers.SetHeader("Content-Type", "text/html; charset=utf-8", false, HV::eVarietyResponse);
    r.body = "<!doctype html><html><head><title>DNR Target</title></head>"
             "<body><div id='ext-out'>pending</div></body></html>";
    return r;
  });
  EXPECT_TRUE(server.Start(0));
  std::string base = server.BaseUrl();

  chrome::BrowserEngine eng(640, 480);
  extensions::ExtensionManager extMgr;

  std::string manifestJson = R"JSON({
    "manifest_version": 3,
    "name": "FFCPP Shield MV3",
    "version": "1.2.0",
    "browser_specific_settings": { "gecko": { "id": "shield-mv3@ffcpp.test" } },
    "permissions": ["declarativeNetRequest", "storage", "tabs"],
    "declarative_net_request": {
      "rule_resources": [
        { "id": "ruleset_1", "enabled": true, "path": "rules.json" }
      ]
    },
    "content_scripts": [
      {
        "matches": ["http://127.0.0.1/*"],
        "js": ["content.js"],
        "run_at": "document_idle"
      }
    ]
  })JSON";

  std::string rulesJson =
      "["
      "  {\"id\": 1, \"priority\": 1, \"action\": {\"type\": \"block\"}, \"condition\": {\"urlFilter\": \"||blocked.example^\"}},"
      "  {\"id\": 2, \"priority\": 10, \"action\": {\"type\": \"allow\"}, \"condition\": {\"urlFilter\": \"||blocked.example/allowed\"}},"
      "  {\"id\": 3, \"priority\": 5, \"action\": {\"type\": \"redirect\", \"redirect\": {\"url\": \"" + base + "/redirected\"}}, \"condition\": {\"urlFilter\": \"||old.example/page\"}},"
      "  {\"id\": 4, \"priority\": 2, \"action\": {\"type\": \"upgradeScheme\"}, \"condition\": {\"urlFilter\": \"||upgrade.example^\"}}"
      "]";

  std::string contentJs = R"JS(
    var out = document.getElementById('ext-out');
    var info = [];
    info.push('id=' + browser.runtime.id);
    info.push('ver=' + chrome.runtime.getManifest().version);
    browser.storage.local.set({ count: 7, tag: 'mv3-ok' })
      .then(function() { return browser.storage.local.get(['count', 'tag']); })
      .then(function(res) {
        info.push('st=' + res.count + ':' + res.tag);
        return browser.runtime.sendMessage({ ping: 'hello' });
      })
      .then(function(reply) {
        info.push('msg=' + reply.pong);
        return browser.tabs.query({ active: true });
      })
      .then(function(tabs) {
        info.push('tabs=' + tabs.length + ':' + tabs[0].cookieStoreId);
        return browser.declarativeNetRequest.getDynamicRules();
      })
      .then(function(rules) {
        info.push('rules=' + rules.length);
        out.textContent = info.join('|');
      });
  )JS";

  std::string err;
  auto extIdOpt = extMgr.installFromJson(
      manifestJson,
      {{"rules.json", rulesJson}, {"content.js", contentJs}},
      &err);
  EXPECT_TRUE(extIdOpt.has_value());
  std::string extId = *extIdOpt;

  // Динамическое правило + фоновый слушатель сообщений
  extensions::DnrRule dynRule;
  dynRule.id = 99;
  dynRule.priority = 3;
  dynRule.actionType = "block";
  dynRule.urlFilter = "||dynamic-ad.example^";
  EXPECT_TRUE(extMgr.addDnrRule(extId, dynRule));

  extMgr.registerMessageListener(
      extId, [](std::string_view, std::string_view payloadJson) -> std::string {
        return std::string("{\"pong\":true,\"echo\":") + std::string(payloadJson) + "}";
      });

  // Проверка приоритетов MV3 declarativeNetRequest
  auto decBlock = extMgr.evaluateWebRequest("https://blocked.example/banner.js");
  EXPECT_TRUE(decBlock.cancel && decBlock.matchedExtensionId == extId);

  auto decAllow = extMgr.evaluateWebRequest("https://blocked.example/allowed");
  EXPECT_TRUE(!decAllow.cancel && decAllow.redirectUrl.empty());

  auto decUpgrade = extMgr.evaluateWebRequest("http://upgrade.example/index.html");
  EXPECT_TRUE(!decUpgrade.cancel &&
              decUpgrade.redirectUrl == "https://upgrade.example/index.html");

  auto decDyn = extMgr.evaluateWebRequest("https://sub.dynamic-ad.example/track");
  EXPECT_TRUE(decDyn.cancel);

  // Сквозная интеграция с BrowserEngine: DNR redirect -> загрузка страницы ->
  // автоматическая инъекция content_script с живым API browser.*
  extMgr.attachToEngine(eng);
  auto* tab = eng.openTab("");
  auto nav = eng.navigate("http://old.example/page", tab);
  EXPECT_TRUE(nav.ok);
  EXPECT_TRUE(nav.finalUrl == base + "/redirected");
  EXPECT_TRUE(tab->title() == "DNR Target");

  std::string extOut = tab->window().document().getElementById("ext-out")->textContent();
  EXPECT_TRUE(extOut.find("id=shield-mv3@ffcpp.test") != std::string::npos);
  EXPECT_TRUE(extOut.find("ver=1.2.0") != std::string::npos);
  EXPECT_TRUE(extOut.find("st=7:mv3-ok") != std::string::npos);
  EXPECT_TRUE(extOut.find("msg=true") != std::string::npos);
  EXPECT_TRUE(extOut.find("tabs=1:firefox-default") != std::string::npos);
  EXPECT_TRUE(extOut.find("rules=5") != std::string::npos);

  // Проверяем, что данные из JS browser.storage.local реально сохранились в C++ ExtensionManager
  auto savedCount = extMgr.storageLocalGet(extId, "count");
  EXPECT_TRUE(savedCount.has_value() && *savedCount == "7");
  EXPECT_TRUE(extMgr.storageLocalRemove(extId, "count"));
  EXPECT_TRUE(!extMgr.storageLocalGet(extId, "count").has_value());

  server.Stop();
}

}  // namespace

int main() {
  TestContainersPrivateBrowsingAndDfpi();
  TestStreamsCompressionXhrAndSse();
  TestCssFiltersBlendAspectRatioEllipsis();
  TestWebExtensionsMv3DnrAndJsApis();

  std::cout << "[streams_containers_extensions_test] Passed: " << gPassed
            << ", Failed: " << gFailed << "\n";
  return gFailed == 0 ? 0 : 1;
}
