/* MPL 2.0 - tests/css_modern_dom_platform_test
 *
 * Комплексный сквозной набор тестов Волны F (паритет Firefox 130):
 *   1. CSS Transitions Level 1 (linear, cubic-bezier, steps, delay, width/opacity/color)
 *   2. CSS @container Queries (container-type/container-name, именованные и безымянные контейнеры)
 *   3. CSS min()/max()/clamp(), radial-gradient(), clip-path: inset()/circle()
 *   4. HTML <dialog> (show, showModal, close(returnValue), open, события, layout)
 *   5. HTML Popover API (auto light-dismiss, manual, togglePopover, beforetoggle preventDefault)
 *   6. W3C DOM Range и Selection API
 *   7. window.location и расширенный window.history (pushState, replaceState, go, popstate)
 *   8. ES Modules (<script type="importmap">, <script type="module">, import/export, кэш, import.meta)
 */
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>

#include "chrome/chrome.hpp"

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

void GetPixelRgb(const webrender::swgl::Framebuffer& fb, int x, int y,
                 uint8_t& r, uint8_t& g, uint8_t& b) {
  if (x < 0 || y < 0 || x >= fb.width() || y >= fb.height()) {
    r = g = b = 0;
    return;
  }
  size_t off = (static_cast<size_t>(y) * static_cast<size_t>(fb.width()) +
                static_cast<size_t>(x)) * 4;
  r = fb.data()[off];
  g = fb.data()[off + 1];
  b = fb.data()[off + 2];
}

//-----------------------------------------------------------------------------
// 1. CSS Transitions Level 1
//-----------------------------------------------------------------------------
void TestCssTransitions() {
  chrome::BrowserTab tab(1, 600, 400);
  tab.loadHtml(R"HTML(
    <!doctype html><html><head><style>
      body { margin: 0; }
      #box {
        width: 100px; height: 40px; opacity: 0;
        background-color: #ff0000;
        transition: opacity 1s linear, width 1s linear;
      }
      #box.active {
        width: 200px; opacity: 1;
        background-color: #0000ff;
      }
      #stepBox {
        width: 0px; height: 20px;
        transition: width 1s steps(4, end);
      }
      #stepBox.go {
        width: 200px;
      }
      #delayedBox {
        opacity: 0;
        transition-property: opacity;
        transition-duration: 1s;
        transition-delay: 0.5s;
        transition-timing-function: cubic-bezier(0, 0, 1, 1);
      }
      #delayedBox.show {
        opacity: 1;
      }
    </style></head><body>
      <div id="box"></div>
      <div id="stepBox"></div>
      <div id="delayedBox"></div>
    </body></html>
  )HTML", "https://transitions.test/");

  // Переводим элементы в конечное состояние и пересчитываем стили (фиксируя previousComputedStyle)
  auto r = tab.evalJs(R"JS(
    document.getElementById("box").classList.add("active");
    document.getElementById("stepBox").classList.add("go");
    document.getElementById("delayedBox").classList.add("show");
  )JS", false);
  EXPECT_TRUE(r.ok);
  tab.updateAndRender();

  // Интерполяция на середине t = 0.5s
  size_t count = tab.tickTransitions(0.5f);
  EXPECT_TRUE(count >= 2);

  auto* box = tab.window().document().getElementById("box");
  EXPECT_TRUE(box != nullptr);
  EXPECT_NEAR(box->computedStyle.opacity, 0.5, 0.05);
  EXPECT_NEAR(box->computedStyle.width.resolve(0.0f), 150.0, 2.0);
  // Проверка, что layout box действительно получил промежуточную ширину 150px
  const auto* lbox = tab.presShell().findBoxForElement(box);
  EXPECT_TRUE(lbox != nullptr);
  if (lbox) {
    EXPECT_NEAR(lbox->borderBox().width, 150.0, 2.0);
  }

  // На t = 0.5s steps(4, end): floor(0.5 * 4) / 4 = 2/4 = 0.5 -> width = 100px
  auto* stepBox = tab.window().document().getElementById("stepBox");
  EXPECT_TRUE(stepBox != nullptr);
  EXPECT_NEAR(stepBox->computedStyle.width.resolve(0.0f), 100.0, 2.0);

  // У delayedBox задержка 0.5s: на t = 0.5s активное время 0 -> opacity == 0
  auto* delayedBox = tab.window().document().getElementById("delayedBox");
  EXPECT_TRUE(delayedBox != nullptr);
  EXPECT_NEAR(delayedBox->computedStyle.opacity, 0.0, 0.05);

  // После повторного updateAndRender -> проверим t = 1.0s для delayedBox (activeTime = 0.5s -> opacity ~ 0.5)
  style::values::computed::ComputedValues fromS;
  fromS.opacity = 0.0f;
  style::values::computed::ComputedValues toS;
  toS.opacity = 1.0f;
  toS.transition_property = "opacity";
  toS.transition_duration_s = 1.0f;
  toS.transition_delay_s = 0.5f;
  toS.transition_timing_function = "cubic-bezier(0, 0, 1, 1)";
  style::values::computed::ComputedValues midS;
  EXPECT_TRUE(style::Stylist::apply_transition(fromS, toS, 1.0f, midS));
  EXPECT_NEAR(midS.opacity, 0.5, 0.03);
}

//-----------------------------------------------------------------------------
// 2. CSS @container Queries
//-----------------------------------------------------------------------------
void TestContainerQueries() {
  chrome::BrowserTab tab(2, 640, 320);
  tab.loadHtml(R"HTML(
    <!doctype html><html><head><style>
      body { margin: 0; background-color: #ffffff; }
      .wide-card {
        container: card / inline-size;
        width: 500px; height: 80px;
      }
      .narrow-card {
        container: card / inline-size;
        width: 200px; height: 80px;
      }
      .badge {
        width: 100px; height: 60px;
        background-color: #ff0000;
      }
      @container card (min-width: 400px) {
        .badge {
          width: 300px;
          background-color: #00ff00;
        }
      }
    </style></head><body>
      <div class="wide-card"><div id="b1" class="badge"></div></div>
      <div class="narrow-card"><div id="b2" class="badge"></div></div>
    </body></html>
  )HTML", "https://container.test/");

  auto* b1 = tab.window().document().getElementById("b1");
  auto* b2 = tab.window().document().getElementById("b2");
  EXPECT_TRUE(b1 != nullptr && b2 != nullptr);
  EXPECT_NEAR(b1->computedStyle.width.resolve(0.0f), 300.0, 1.0);
  EXPECT_NEAR(b2->computedStyle.width.resolve(0.0f), 100.0, 1.0);
  EXPECT_TRUE(b1->computedStyle.background_color.green > 0.9f);
  EXPECT_TRUE(b2->computedStyle.background_color.red > 0.9f);

  const auto& fb = tab.framebuffer();
  uint8_t r1 = 0, g1 = 0, bl1 = 0;
  uint8_t r2 = 0, g2 = 0, bl2 = 0;
  GetPixelRgb(fb, 50, 30, r1, g1, bl1);    // b1 (зелёный)
  GetPixelRgb(fb, 50, 110, r2, g2, bl2);   // b2 (красный)
  EXPECT_TRUE(g1 > 220 && r1 < 30);
  EXPECT_TRUE(r2 > 220 && g2 < 30);
}

//-----------------------------------------------------------------------------
// 3. CSS min()/max()/clamp(), radial-gradient(), clip-path
//-----------------------------------------------------------------------------
void TestModernCssGeometryAndVisuals() {
  chrome::BrowserTab tab(3, 600, 400);
  tab.loadHtml(R"HTML(
    <!doctype html><html><head><style>
      body { margin: 0; background-color: #ffffff; }
      #clampBox { width: clamp(120px, 50%, 240px); height: 20px; }
      #minBox { width: min(180px, 400px); height: 20px; }
      #maxBox { width: max(90px, 140px); height: 20px; }
      #rad {
        position: absolute; left: 0px; top: 80px; width: 100px; height: 100px;
        background-image: radial-gradient(circle, #ff0000, #0000ff);
      }
      #clipInset {
        position: absolute; left: 120px; top: 80px; width: 100px; height: 100px;
        background-color: #00aa00;
        clip-path: inset(20px);
      }
      #clipCircle {
        position: absolute; left: 240px; top: 80px; width: 100px; height: 100px;
        background-color: #0000cc;
        clip-path: circle(25px at 50px 50px);
      }
    </style></head><body>
      <div id="clampBox"></div>
      <div id="minBox"></div>
      <div id="maxBox"></div>
      <div id="rad"></div>
      <div id="clipInset"></div>
      <div id="clipCircle"></div>
    </body></html>
  )HTML", "https://css4.test/");

  auto* clampEl = tab.window().document().getElementById("clampBox");
  auto* minEl = tab.window().document().getElementById("minBox");
  auto* maxEl = tab.window().document().getElementById("maxBox");
  const auto* cb = tab.presShell().findBoxForElement(clampEl);
  const auto* mnb = tab.presShell().findBoxForElement(minEl);
  const auto* mxb = tab.presShell().findBoxForElement(maxEl);
  EXPECT_TRUE(cb && mnb && mxb);
  if (cb && mnb && mxb) {
    // 50% от 600px = 300px -> clamp(120, 300, 240) = 240px
    EXPECT_NEAR(cb->borderBox().width, 240.0, 2.0);
    EXPECT_NEAR(mnb->borderBox().width, 180.0, 2.0);
    EXPECT_NEAR(mxb->borderBox().width, 140.0, 2.0);
  }

  const auto& fb = tab.framebuffer();
  // radial-gradient: центр (50, 130) ближе к красному, угол (5, 85) ближе к синему
  uint8_t rc = 0, gc = 0, bc = 0, re = 0, ge = 0, be = 0;
  GetPixelRgb(fb, 50, 130, rc, gc, bc);
  GetPixelRgb(fb, 5, 85, re, ge, be);
  EXPECT_TRUE(rc > 200 && bc < 60);
  EXPECT_TRUE(be > 160 && re < 100);

  // clip-path: inset(20px) в (120..220, 80..180): угол (125, 85) белый, центр (170, 130) зелёный
  uint8_t riOut = 0, giOut = 0, biOut = 0, riIn = 0, giIn = 0, biIn = 0;
  GetPixelRgb(fb, 125, 85, riOut, giOut, biOut);
  GetPixelRgb(fb, 170, 130, riIn, giIn, biIn);
  EXPECT_TRUE(riOut > 240 && giOut > 240 && biOut > 240);
  EXPECT_TRUE(giIn > 140 && riIn < 30);

  // clip-path: circle(25px at 50px 50px) в (240..340, 80..180): угол (245, 85) белый, центр (290, 130) синий
  uint8_t rcOut = 0, gcOut = 0, bcOut = 0, rcIn = 0, gcIn = 0, bcIn = 0;
  GetPixelRgb(fb, 245, 85, rcOut, gcOut, bcOut);
  GetPixelRgb(fb, 290, 130, rcIn, gcIn, bcIn);
  EXPECT_TRUE(rcOut > 240 && gcOut > 240 && bcOut > 240);
  EXPECT_TRUE(bcIn > 160 && rcIn < 30);
}

//-----------------------------------------------------------------------------
// 4 & 5. HTML <dialog> и Popover API
//-----------------------------------------------------------------------------
void TestDialogAndPopoverApi() {
  chrome::BrowserTab tab(4, 600, 400);
  tab.loadHtml(R"HTML(
    <!doctype html><html><head><style>
      dialog { width: 200px; height: 100px; background-color: #eeeeee; }
      [popover] { width: 150px; height: 60px; background-color: #dddddd; }
    </style></head><body>
      <dialog id="dlg">Confirm?</dialog>
      <div id="p1" popover="auto">Pop 1</div>
      <div id="p2" popover="auto">Pop 2</div>
      <div id="pm" popover="manual">Manual Pop</div>
      <div id="pc" popover="auto">Cancelable Pop</div>
    </body></html>
  )HTML", "https://dialog-popover.test/");

  auto* dlg = tab.window().document().getElementById("dlg");
  auto* p1 = tab.window().document().getElementById("p1");
  auto* p2 = tab.window().document().getElementById("p2");
  auto* pm = tab.window().document().getElementById("pm");
  EXPECT_TRUE(dlg && p1 && p2 && pm);

  // По умолчанию закрыты (UA-правило display: none -> боксов в layout нет)
  EXPECT_TRUE(dlg->computedStyle.display == style::values::specified::Display::None);
  EXPECT_TRUE(p1->computedStyle.display == style::values::specified::Display::None);
  EXPECT_TRUE(tab.presShell().findBoxForElement(dlg) == nullptr);

  auto res = tab.evalJs(R"JS(
    let log = [];
    const dlg = document.getElementById("dlg");
    dlg.addEventListener("close", () => log.push("dlg-close:" + dlg.returnValue));
    dlg.showModal();
    let openAfterModal = dlg.open;
    let doubleModalErr = "";
    try { dlg.showModal(); } catch (e) { doubleModalErr = e.name || String(e); }

    const p1 = document.getElementById("p1");
    const p2 = document.getElementById("p2");
    const pm = document.getElementById("pm");
    const pc = document.getElementById("pc");
    p1.addEventListener("toggle", () => log.push("p1-toggle"));
    pc.addEventListener("beforetoggle", (e) => { e.preventDefault(); log.push("pc-cancelled"); });

    pm.showPopover();
    p1.showPopover();
    let p1WasOpen = true;
    p2.showPopover(); // Должен закрыть auto-поповер p1, но оставить manual pm открытым!
    let t2 = p2.togglePopover(); // Закрывает p2 -> false
    pc.showPopover(); // Отменено через beforetoggle preventDefault()

    ({ openAfterModal, doubleModalErr, t2, log: log.join("|"), popAttr: p1.popover });
  )JS");
  EXPECT_TRUE(res.ok);
  EXPECT_TRUE(res.value.isObject());
  auto getS = [&](const char* k) { return res.value.objVal->get(k, &tab.ensureJsRuntime(), res.value.objVal).toString(); };
  auto getB = [&](const char* k) { return res.value.objVal->get(k, &tab.ensureJsRuntime(), res.value.objVal).toBoolean(); };

  EXPECT_TRUE(getB("openAfterModal"));
  EXPECT_TRUE(getS("doubleModalErr").find("InvalidStateError") != std::string::npos);
  EXPECT_TRUE(!getB("t2"));
  EXPECT_EQ(getS("popAttr"), "auto");
  EXPECT_TRUE(getS("log").find("p1-toggle|p1-toggle") != std::string::npos);
  EXPECT_TRUE(getS("log").find("pc-cancelled") != std::string::npos);

  // После открытия dlg и pm -> перерисовываем и проверяем layout!
  tab.updateAndRender();
  EXPECT_TRUE(dlg->isModalDialog);
  EXPECT_TRUE(!p1->popoverOpen);
  EXPECT_TRUE(!p2->popoverOpen);
  EXPECT_TRUE(pm->popoverOpen);
  EXPECT_TRUE(tab.presShell().findBoxForElement(dlg) != nullptr);
  EXPECT_TRUE(tab.presShell().findBoxForElement(pm) != nullptr);
  EXPECT_TRUE(tab.presShell().findBoxForElement(p1) == nullptr);

  // Закрываем диалог с returnValue
  auto res2 = tab.evalJs(R"JS(
    const dlg = document.getElementById("dlg");
    dlg.close("accepted");
    ({ open: dlg.open, rv: dlg.returnValue });
  )JS");
  EXPECT_TRUE(res2.ok);
  EXPECT_TRUE(!res2.value.objVal->get("open", &tab.ensureJsRuntime(), res2.value.objVal).toBoolean());
  EXPECT_EQ(res2.value.objVal->get("rv", &tab.ensureJsRuntime(), res2.value.objVal).toString(), "accepted");
  tab.updateAndRender();
  EXPECT_TRUE(tab.presShell().findBoxForElement(dlg) == nullptr);
}

//-----------------------------------------------------------------------------
// 6. W3C DOM Range & Selection API
//-----------------------------------------------------------------------------
void TestRangeAndSelection() {
  chrome::BrowserTab tab(5, 600, 400);
  tab.loadHtml(R"HTML(
    <!doctype html><html><body>
      <p id="para">Hello <b>Mozilla</b> Firefox!</p>
      <div id="edit">ABCDEFGH</div>
    </body></html>
  )HTML", "https://selection.test/");

  auto res = tab.evalJs(R"JS(
    const para = document.getElementById("para");
    const edit = document.getElementById("edit");
    const r1 = document.createRange();
    r1.selectNodeContents(para);
    const fullText = r1.toString();

    const r2 = document.createRange();
    r2.setStart(edit.firstChild, 2);
    r2.setEnd(edit.firstChild, 6);
    const subText = r2.toString();
    const cloned = r2.cloneContents().textContent;
    const rCopy = r2.cloneRange();
    const extracted = r2.extractContents().textContent;
    const remaining = edit.textContent;
    const collapsedAfter = r2.collapsed;

    const sel = window.getSelection();
    sel.selectAllChildren(para);
    const selStr = sel.toString();
    const selCount1 = sel.rangeCount;
    const firstRangeText = sel.getRangeAt(0).toString();
    sel.removeAllRanges();
    const selCount0 = sel.rangeCount;
    sel.addRange(rCopy);
    const selCountAfterAdd = sel.rangeCount;

    ({ fullText, subText, cloned, extracted, remaining, collapsedAfter,
       selStr, selCount1, firstRangeText, selCount0, selCountAfterAdd });
  )JS");
  EXPECT_TRUE(res.ok);
  auto getS = [&](const char* k) { return res.value.objVal->get(k, &tab.ensureJsRuntime(), res.value.objVal).toString(); };
  auto getN = [&](const char* k) { return res.value.objVal->get(k, &tab.ensureJsRuntime(), res.value.objVal).toNumber(); };
  auto getB = [&](const char* k) { return res.value.objVal->get(k, &tab.ensureJsRuntime(), res.value.objVal).toBoolean(); };

  EXPECT_EQ(getS("fullText"), "Hello Mozilla Firefox!");
  EXPECT_EQ(getS("subText"), "CDEF");
  EXPECT_EQ(getS("cloned"), "CDEF");
  EXPECT_EQ(getS("extracted"), "CDEF");
  EXPECT_EQ(getS("remaining"), "ABGH");
  EXPECT_TRUE(getB("collapsedAfter"));
  EXPECT_EQ(getS("selStr"), "Hello Mozilla Firefox!");
  EXPECT_EQ(getN("selCount1"), 1.0);
  EXPECT_EQ(getS("firstRangeText"), "Hello Mozilla Firefox!");
  EXPECT_EQ(getN("selCount0"), 0.0);
  EXPECT_EQ(getN("selCountAfterAdd"), 1.0);
}

//-----------------------------------------------------------------------------
// 7. window.location и расширенный window.history + popstate
//-----------------------------------------------------------------------------
void TestLocationAndHistory() {
  chrome::BrowserTab tab(6, 600, 400);
  tab.loadHtml("<!doctype html><html><body>SPA</body></html>",
               "https://app.mozilla.org:8443/docs/intro?lang=ru#start");

  auto res = tab.evalJs(R"JS(
    let pops = [];
    window.addEventListener("popstate", (ev) => {
      pops.push((ev.state ? ev.state.step : "none") + "@" + location.pathname);
    });
    const initProto = location.protocol;
    const initHost = location.host;
    const initHostname = location.hostname;
    const initPort = location.port;
    const initPath = location.pathname;
    const initSearch = location.search;
    const initHash = location.hash;
    const initOrigin = location.origin;
    const sameDocLoc = (document.location === window.location);

    history.pushState({ step: 1 }, "Step 1", "/docs/step1?a=1");
    history.pushState({ step: 2 }, "Step 2", "/docs/step2");
    history.replaceState({ step: 20 }, "Step 2 Edited", "/docs/step2-v2#sec");
    const afterReplacePath = location.pathname;
    const afterReplaceHash = location.hash;
    const afterReplaceStep = history.state.step;

    history.back();
    const afterBackPath = location.pathname;
    const afterBackStep = history.state.step;

    history.forward();
    const afterFwdPath = location.pathname;
    const afterFwdStep = history.state.step;

    history.go(-1);
    const afterGoPath = location.pathname;

    ({ initProto, initHost, initHostname, initPort, initPath, initSearch, initHash,
       initOrigin, sameDocLoc, afterReplacePath, afterReplaceHash, afterReplaceStep,
       afterBackPath, afterBackStep, afterFwdPath, afterFwdStep, afterGoPath,
       pops: pops.join("|") });
  )JS");
  EXPECT_TRUE(res.ok);
  auto getS = [&](const char* k) { return res.value.objVal->get(k, &tab.ensureJsRuntime(), res.value.objVal).toString(); };
  auto getN = [&](const char* k) { return res.value.objVal->get(k, &tab.ensureJsRuntime(), res.value.objVal).toNumber(); };
  auto getB = [&](const char* k) { return res.value.objVal->get(k, &tab.ensureJsRuntime(), res.value.objVal).toBoolean(); };

  EXPECT_EQ(getS("initProto"), "https:");
  EXPECT_EQ(getS("initHost"), "app.mozilla.org:8443");
  EXPECT_EQ(getS("initHostname"), "app.mozilla.org");
  EXPECT_EQ(getS("initPort"), "8443");
  EXPECT_EQ(getS("initPath"), "/docs/intro");
  EXPECT_EQ(getS("initSearch"), "?lang=ru");
  EXPECT_EQ(getS("initHash"), "#start");
  EXPECT_EQ(getS("initOrigin"), "https://app.mozilla.org:8443");
  EXPECT_TRUE(getB("sameDocLoc"));
  EXPECT_EQ(getS("afterReplacePath"), "/docs/step2-v2");
  EXPECT_EQ(getS("afterReplaceHash"), "#sec");
  EXPECT_EQ(getN("afterReplaceStep"), 20.0);
  EXPECT_EQ(getS("afterBackPath"), "/docs/step1");
  EXPECT_EQ(getN("afterBackStep"), 1.0);
  EXPECT_EQ(getS("afterFwdPath"), "/docs/step2-v2");
  EXPECT_EQ(getN("afterFwdStep"), 20.0);
  EXPECT_EQ(getS("afterGoPath"), "/docs/step1");
  EXPECT_EQ(getS("pops"), "1@/docs/step1|20@/docs/step2-v2|1@/docs/step1");
}

//-----------------------------------------------------------------------------
// 8. ES Modules (<script type="importmap"> + <script type="module">)
//-----------------------------------------------------------------------------
void TestEsModules() {
  chrome::BrowserTab tab(7, 600, 400);
  // Подключаем локальный обработчик модулей для проверки загрузки внешних ES-модулей по URL
  tab.setFetchHandler([](const js::FetchRequest& req) {
    js::FetchResponse resp;
    resp.url = req.url;
    if (req.url == "https://esm.test/lib/counter.js") {
      resp.ok = true;
      resp.status = 200;
      resp.body =
          "window.__counterLoads = (window.__counterLoads || 0) + 1;\n"
          "export const BASE = 100;\n"
          "export function inc(x) { return x + BASE; }\n"
          "export default 'counter-default';\n";
    } else if (req.url == "https://esm.test/lib/facade.js") {
      resp.ok = true;
      resp.status = 200;
      resp.body =
          "import defName, { inc as bump } from 'counter';\n"
          "export { BASE } from 'counter';\n"
          "export const label = defName + ':' + bump(23) + '@' + import.meta.url;\n";
    } else {
      resp.ok = false;
      resp.status = 404;
    }
    return resp;
  });

  tab.loadHtml(R"HTML(
    <!doctype html><html><head>
      <script type="importmap">
      {
        "imports": {
          "counter": "https://esm.test/lib/counter.js",
          "lib/": "https://esm.test/lib/"
        }
      }
      </script>
      <script type="application/json">{"ignored": true}</script>
      <script type="module">
        import * as cNs from "counter";
        import { BASE, label } from "lib/facade.js";
        window.__esmResult = {
          loads: window.__counterLoads,
          base: BASE,
          incVal: cNs.inc(7),
          defVal: cNs["default"],
          label: label,
          selfMeta: import.meta.url
        };
      </script>
    </head><body>ESM</body></html>
  )HTML", "https://esm.test/index.html");

  auto res = tab.evalJs("window.__esmResult");
  EXPECT_TRUE(res.ok);
  EXPECT_TRUE(res.value.isObject());
  auto getS = [&](const char* k) { return res.value.objVal->get(k, &tab.ensureJsRuntime(), res.value.objVal).toString(); };
  auto getN = [&](const char* k) { return res.value.objVal->get(k, &tab.ensureJsRuntime(), res.value.objVal).toNumber(); };

  // Модуль counter импортирован и напрямую, и из facade.js -> обязан выполниться строго 1 раз (кэш графа)!
  EXPECT_EQ(getN("loads"), 1.0);
  EXPECT_EQ(getN("base"), 100.0);
  EXPECT_EQ(getN("incVal"), 107.0);
  EXPECT_EQ(getS("defVal"), "counter-default");
  EXPECT_EQ(getS("label"), "counter-default:123@https://esm.test/lib/facade.js");
  EXPECT_EQ(getS("selfMeta"), "https://esm.test/index.html");
}

}  // namespace

int main() {
  TestCssTransitions();
  TestContainerQueries();
  TestModernCssGeometryAndVisuals();
  TestDialogAndPopoverApi();
  TestRangeAndSelection();
  TestLocationAndHistory();
  TestEsModules();

  std::cout << "[css_modern_dom_platform_test] Passed: " << gPassed
            << ", Failed: " << gFailed << "\n";
  return gFailed == 0 ? 0 : 1;
}
