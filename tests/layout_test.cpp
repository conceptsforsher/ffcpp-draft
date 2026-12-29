/* MPL 2.0 - tests/layout_test.cpp
 *
 * Комплексные тесты движка раскладки Gecko Layout (PresShell):
 * Block Formatting Context (box-sizing, margin collapsing, margin: auto),
 * перенос текста, CSS Flexbox, CSS Grid, Table, position/z-index,
 * HitTest и сквозной рендеринг HTML5 + CSS3 + JS + Canvas -> WebRender -> SWGL.
 */
#include <cmath>
#include <iostream>
#include <string>

#include "dom/dom.hpp"
#include "dom/html_parser.hpp"
#include "js/dom_bridge.hpp"
#include "js/vm.hpp"
#include "layout/layout_engine.hpp"
#include "style/stylist.hpp"
#include "webrender/renderer.hpp"
#include "webrender/swgl.hpp"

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

#define EXPECT_NEAR(a, b, eps)                                                \
  do {                                                                        \
    double _a = static_cast<double>(a);                                       \
    double _b = static_cast<double>(b);                                       \
    if (std::fabs(_a - _b) <= (eps)) {                                        \
      ++gPassed;                                                              \
    } else {                                                                  \
      ++gFailed;                                                              \
      std::cerr << "FAIL [" << __func__ << ":" << __LINE__ << "]: " #a        \
                << " (" << _a << ") != " #b << " (" << _b << ")\n";           \
    }                                                                         \
  } while (0)

// 1. Блочная модель, box-sizing: border-box, margin: auto и margin collapsing
void TestBlockModelAndMarginCollapsing() {
  const std::string html = R"(<!doctype html>
<html><head><style>
  body { margin: 0; }
  #centered { width: 400px; height: 100px; padding: 20px; border: 5px solid #000; box-sizing: border-box; margin: 0 auto; }
  #p1 { height: 30px; margin-top: 10px; margin-bottom: 25px; }
  #p2 { height: 30px; margin-top: 15px; }
</style></head><body>
  <div id="centered"></div>
  <div id="p1"></div>
  <div id="p2"></div>
</body></html>)";

  auto doc = dom::ParseHtmlDocument(html);
  style::Stylist stylist;
  doc->computeStyles(stylist);

  layout::PresShell shell;
  shell.reflow(*doc, 800.0f, 600.0f);

  const auto* cBox = shell.findBoxForElement(doc->getElementById("centered"));
  const auto* p1Box = shell.findBoxForElement(doc->getElementById("p1"));
  const auto* p2Box = shell.findBoxForElement(doc->getElementById("p2"));
  EXPECT_TRUE(cBox && p1Box && p2Box);

  // border-box: общая ширина 400 -> content = 400 - 40 - 10 = 350; margin auto -> x = 200
  EXPECT_NEAR(cBox->borderBox().width, 400.0f, 0.5f);
  EXPECT_NEAR(cBox->contentBox.width, 350.0f, 0.5f);
  EXPECT_NEAR(cBox->borderBox().x, 200.0f, 0.5f);

  // Margin collapsing: между p1 (mb=25) и p2 (mt=15) расстояние = max(25, 15) = 25, а не 40!
  float gap = p2Box->borderBox().y - p1Box->borderBox().bottom();
  EXPECT_NEAR(gap, 25.0f, 0.5f);
}

// 2. CSS Flexbox (flex-grow, gap, order, align-items)
void TestFlexboxLayout() {
  const std::string html = R"(<!doctype html>
<html><head><style>
  body { margin: 0; }
  #row { display: flex; width: 620px; height: 100px; gap: 20px; }
  #a { flex-grow: 1; height: 40px; }
  #b { flex-grow: 2; height: 60px; }
  #c { width: 100px; height: 50px; order: -1; }
</style></head><body>
  <div id="row">
    <div id="a"></div>
    <div id="b"></div>
    <div id="c"></div>
  </div>
</body></html>)";

  auto doc = dom::ParseHtmlDocument(html);
  style::Stylist stylist;
  doc->computeStyles(stylist);

  layout::PresShell shell;
  shell.reflow(*doc, 800.0f, 600.0f);

  const auto* a = shell.findBoxForElement(doc->getElementById("a"));
  const auto* b = shell.findBoxForElement(doc->getElementById("b"));
  const auto* c = shell.findBoxForElement(doc->getElementById("c"));
  EXPECT_TRUE(a && b && c);

  // order: -1 ставит #c первым (x=0, w=100)
  EXPECT_NEAR(c->borderBox().x, 0.0f, 1.0f);
  EXPECT_NEAR(c->borderBox().width, 100.0f, 1.0f);

  // Оставшееся место: 620 - 100 - 2*20 = 480; a = 1/3 = 160, b = 2/3 = 320
  EXPECT_NEAR(a->borderBox().width, 160.0f, 1.5f);
  EXPECT_NEAR(b->borderBox().width, 320.0f, 1.5f);
  EXPECT_NEAR(a->borderBox().x, 120.0f, 1.5f);
  EXPECT_NEAR(b->borderBox().x, 300.0f, 1.5f);
}

// 3. CSS Grid (px + fr + gap)
void TestGridLayout() {
  const std::string html = R"(<!doctype html>
<html><head><style>
  body { margin: 0; }
  #grid { display: grid; width: 520px; grid-template-columns: 100px 1fr 2fr; column-gap: 10px; row-gap: 10px; }
  .cell { height: 40px; }
</style></head><body>
  <div id="grid">
    <div id="g1" class="cell"></div>
    <div id="g2" class="cell"></div>
    <div id="g3" class="cell"></div>
    <div id="g4" class="cell"></div>
  </div>
</body></html>)";

  auto doc = dom::ParseHtmlDocument(html);
  style::Stylist stylist;
  doc->computeStyles(stylist);

  layout::PresShell shell;
  shell.reflow(*doc, 800.0f, 600.0f);

  const auto* g1 = shell.findBoxForElement(doc->getElementById("g1"));
  const auto* g2 = shell.findBoxForElement(doc->getElementById("g2"));
  const auto* g3 = shell.findBoxForElement(doc->getElementById("g3"));
  const auto* g4 = shell.findBoxForElement(doc->getElementById("g4"));
  EXPECT_TRUE(g1 && g2 && g3 && g4);

  // Колонки: 100px, оставшиеся (520 - 100 - 20 = 400) -> 1fr=133.3, 2fr=266.7
  EXPECT_NEAR(g1->borderBox().width, 100.0f, 1.0f);
  EXPECT_NEAR(g2->borderBox().width, 133.3f, 1.5f);
  EXPECT_NEAR(g3->borderBox().width, 266.7f, 1.5f);
  // Вторая строка y = 40 + 10 = 50
  EXPECT_NEAR(g4->borderBox().y, 50.0f, 1.0f);
  EXPECT_NEAR(g4->borderBox().x, 0.0f, 1.0f);
}

// 4. Перенос текста, position: absolute + z-index + HitTest + сквозной рендер в SWGL!
void TestPositionedZIndexCanvasAndFullRender() {
  const std::string html = R"(<!doctype html>
<html><head><style>
  body { margin: 0; background-color: #ffffff; }
  #back { position: absolute; left: 20px; top: 20px; width: 100px; height: 100px; background-color: #ff0000; z-index: 1; }
  #front { position: absolute; left: 40px; top: 40px; width: 100px; height: 100px; background-color: #0000ff; z-index: 10; }
  #under { position: absolute; left: 60px; top: 60px; width: 100px; height: 100px; background-color: #00ff00; z-index: 2; }
  #wrap { position: absolute; left: 200px; top: 20px; width: 120px; font-size: 16px; color: #111111; }
  #cv { position: absolute; left: 200px; top: 140px; }
</style></head><body>
  <div id="front"></div>
  <div id="under"></div>
  <div id="back"></div>
  <div id="wrap">Firefox C++ layout engine wraps long paragraphs cleanly across multiple lines</div>
  <canvas id="cv" width="40" height="40"></canvas>
  <script>
    const ctx = document.getElementById('cv').getContext('2d');
    ctx.fillStyle = '#ffaa00';
    ctx.fillRect(0, 0, 40, 40);
  </script>
</body></html>)";

  dom::Window win;
  win.setDocument(dom::ParseHtmlDocument(html));
  js::Runtime rt;
  js::DomBridge bridge(rt, win);
  bridge.executeDocumentScripts(true);

  style::Stylist stylist;
  win.document().computeStyles(stylist);

  layout::PresShell shell;
  shell.reflow(win.document(), 400.0f, 300.0f);

  // Перенос длинного текста в узком контейнере 120px -> больше 2 строк
  const auto* wrapBox = shell.findBoxForElement(win.document().getElementById("wrap"));
  EXPECT_TRUE(wrapBox != nullptr);
  EXPECT_TRUE(wrapBox->contentBox.height > 40.0f);

  // Рендерим всю страницу через WebRender -> SWGL!
  webrender::Renderer renderer;
  auto dl = shell.buildDisplayList(renderer.resources());
  webrender::swgl::Framebuffer fb(400, 300);
  renderer.render(dl, fb, webrender::ColorF::white());

  // В точке (75, 75) пересекаются все 3 блока, но z-index: 10 (#front синий) обязан быть сверху!
  auto pxFront = fb.getPixel(75, 75);
  EXPECT_EQ(static_cast<int>(pxFront.r), 0);
  EXPECT_EQ(static_cast<int>(pxFront.g), 0);
  EXPECT_EQ(static_cast<int>(pxFront.b), 255);

  // В точке (150, 100) виден только #under (зелёный)
  auto pxUnder = fb.getPixel(150, 100);
  EXPECT_EQ(static_cast<int>(pxUnder.g), 255);

  // В точке (220, 160) виден оранжевый <canvas>, нарисованный из JavaScript!
  auto pxCanvas = fb.getPixel(220, 160);
  EXPECT_EQ(static_cast<int>(pxCanvas.r), 255);
  EXPECT_EQ(static_cast<int>(pxCanvas.g), 170);
  EXPECT_EQ(static_cast<int>(pxCanvas.b), 0);

  // HitTest в (75, 75) обязан вернуть #front!
  auto* hit = shell.hitTest(75.0f, 75.0f);
  EXPECT_TRUE(hit != nullptr);
  EXPECT_EQ(hit->id(), "front");
}

}  // namespace

int main() {
  TestBlockModelAndMarginCollapsing();
  TestFlexboxLayout();
  TestGridLayout();
  TestPositionedZIndexCanvasAndFullRender();

  std::cout << "[layout_test] Passed: " << gPassed << ", Failed: " << gFailed
            << "\n";
  return gFailed == 0 ? 0 : 1;
}
