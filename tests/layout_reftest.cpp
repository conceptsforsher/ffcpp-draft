/* MPL 2.0 - tests/layout_reftest
 *
 * Пиксельные и геометрические рефтесты CSS/Stylo/Layout/WebRender (аналог
 * layout/reftests/ из Mozilla Firefox):
 *   1. 2D CSS Transforms: scale(2), rotate(90deg), translate(), skewX()
 *   2. CSS position: sticky с зажатием внутри содержащего блока и position: fixed
 *   3. CSS @keyframes анимации (opacity, background-color, transform) + tickAnimations()
 *   4. Flexbox: definite cross-size centering, wrap-reverse, align-content, scaled flex-shrink
 *   5. CSS Grid: grid-template-rows (px + fr), grid-column: span 2, grid-row: 1 / span 2, minmax()
 *   6. Интерактивные псевдоклассы :hover (handleMouseMove) и :focus (handleClick)
 *   7. Маркеры списков <ul>/<ol>/<li>
 */
#include <cmath>
#include <iostream>
#include <string>

#include "chrome/chrome.hpp"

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

#define EXPECT_NEAR(a, b, eps)                                             \
  do {                                                                     \
    if (std::fabs((a) - (b)) <= (eps)) {                                   \
      ++gPassed;                                                           \
    } else {                                                               \
      ++gFailed;                                                           \
      std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " " #a      \
                << " !~= " #b << " (" << (a) << " vs " << (b) << ")\n";    \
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

void TestCss2dTransformsRasterization() {
  chrome::BrowserTab tab(1, 300, 200);

  // Горизонтальная полоска 80x20 в позиции (60, 90) (центр 100, 100), повёрнутая на 90deg ->
  // должна стать вертикальной полоской 20x80: [90..110] x [60..140]!
  tab.loadHtml(R"(<!doctype html><html><head><style>
    body { margin: 0; background-color: #ffffff; }
    #rot {
      position: absolute; left: 60px; top: 90px; width: 80px; height: 20px;
      background-color: #ff0000;
      transform: rotate(90deg);
    }
    #scaled {
      position: absolute; left: 200px; top: 80px; width: 20px; height: 20px;
      background-color: #0000ff;
      transform: scale(2);
    }
  </style></head><body><div id="rot"></div><div id="scaled"></div></body></html>)",
               "https://reftest.local/transforms");

  // После поворота на 90deg пиксель (100, 70) и (100, 130) должны быть красными,
  // а (70, 100) и (130, 100) — белыми!
  auto pTop = tab.framebuffer().getPixel(100, 70);
  auto pBot = tab.framebuffer().getPixel(100, 130);
  auto pLeft = tab.framebuffer().getPixel(70, 100);
  EXPECT_TRUE(pTop.r > 230 && pTop.g < 25 && pTop.b < 25);
  EXPECT_TRUE(pBot.r > 230 && pBot.g < 25 && pBot.b < 25);
  EXPECT_TRUE(pLeft.r > 230 && pLeft.g > 230 && pLeft.b > 230);

  // После scale(2) квадрат 20x20 с центром (210, 90) расширяется до [190..230] x [70..110]!
  auto pScaleEdge = tab.framebuffer().getPixel(194, 90);
  auto pScaleOut = tab.framebuffer().getPixel(184, 90);
  EXPECT_TRUE(pScaleEdge.b > 230 && pScaleEdge.r < 25);
  EXPECT_TRUE(pScaleOut.r > 230 && pScaleOut.g > 230 && pScaleOut.b > 230);
}

void TestPositionStickyAndFixed() {
  chrome::BrowserTab tab(2, 200, 200);
  tab.loadHtml(R"(<!doctype html><html><head><style>
    body { margin: 0; background-color: #ffffff; }
    #container { height: 240px; padding-top: 40px; }
    #sticky { position: sticky; top: 10px; height: 30px; background-color: #00aa00; }
    #fixed { position: fixed; top: 0; left: 150px; width: 40px; height: 20px; background-color: #0000cc; }
    #spacer { height: 400px; }
  </style></head><body>
    <div id="container"><div id="sticky"></div></div>
    <div id="fixed"></div>
    <div id="spacer"></div>
  </body></html>)",
               "https://reftest.local/sticky");

  // При scrollY = 0 sticky находится на y = 40..70
  EXPECT_TRUE(tab.framebuffer().getPixel(50, 55).g > 150);
  EXPECT_TRUE(tab.framebuffer().getPixel(50, 15).r > 230);

  // Прокручиваем на 100px: sticky должен прилипнуть к y = 10..40 вьюпорта!
  tab.scrollBy(0.0f, 100.0f);
  auto pxSticky = tab.framebuffer().getPixel(50, 20);
  EXPECT_TRUE(pxSticky.g > 150 && pxSticky.r < 30);

  // Fixed должен оставаться на y = 0..20 (x = 170) при любой прокрутке!
  auto pxFixed = tab.framebuffer().getPixel(170, 10);
  EXPECT_TRUE(pxFixed.b > 180 && pxFixed.r < 30);

  // Прокручиваем на ещё 200px (scrollY = 300 > container bottom 280): sticky уезжает вверх вместе с контейнером!
  tab.scrollBy(0.0f, 200.0f);
  auto pxAfter = tab.framebuffer().getPixel(50, 20);
  EXPECT_TRUE(pxAfter.r > 230 && pxAfter.g > 230 && pxAfter.b > 230);
}

void TestCssKeyframeAnimations() {
  chrome::BrowserTab tab(3, 200, 100);
  tab.loadHtml(R"(<!doctype html><html><head><style>
    @keyframes fadeSlide {
      from { background-color: #ff0000; transform: translateX(0px); opacity: 1; }
      to   { background-color: #0000ff; transform: translateX(100px); opacity: 1; }
    }
    body { margin: 0; background-color: #ffffff; }
    #anim {
      width: 40px; height: 40px;
      animation: fadeSlide 2s linear 0s 1;
    }
  </style></head><body><div id="anim"></div></body></html>)",
               "https://reftest.local/anim");

  // t = 0.0s -> x = 0..40, цвет красный (#ff0000)
  EXPECT_EQ(tab.tickAnimations(0.0f), size_t{1});
  auto p0 = tab.framebuffer().getPixel(20, 20);
  EXPECT_TRUE(p0.r > 230 && p0.b < 20);

  // t = 1.0s (50% linear) -> x = 50..90, цвет фиолетовый (~128, 0, 128)
  EXPECT_EQ(tab.tickAnimations(1.0f), size_t{1});
  auto pMid = tab.framebuffer().getPixel(70, 20);
  EXPECT_TRUE(pMid.r > 100 && pMid.r < 160);
  EXPECT_TRUE(pMid.b > 100 && pMid.b < 160);

  // t = 2.0s (100%) -> x = 100..140, цвет синий (#0000ff)
  EXPECT_EQ(tab.tickAnimations(2.0f), size_t{1});
  auto pEnd = tab.framebuffer().getPixel(120, 20);
  EXPECT_TRUE(pEnd.b > 230 && pEnd.r < 20);
}

void TestFlexWrapReverseAlignContentAndGridSpan() {
  chrome::BrowserTab tab(4, 400, 300);
  tab.loadHtml(R"(<!doctype html><html><head><style>
    body { margin: 0; }
    #flex {
      display: flex; flex-wrap: wrap-reverse; align-content: center;
      width: 200px; height: 120px;
    }
    .fi { width: 120px; height: 30px; }
    #grid {
      display: grid; width: 300px; height: 100px;
      grid-template-columns: repeat(3, minmax(50px, 1fr));
      grid-template-rows: 40px 1fr;
    }
    #g1 { grid-column: span 2; }
    #g2 { grid-row: 1 / span 2; }
  </style></head><body>
    <div id="flex"><div id="f1" class="fi"></div><div id="f2" class="fi"></div></div>
    <div id="grid"><div id="g1"></div><div id="g2"></div><div id="g3"></div><div id="g4"></div></div>
  </body></html>)",
               "https://reftest.local/flexgrid");

  auto* f1 = tab.presShell().findBoxForElement(tab.window().document().getElementById("f1"));
  auto* f2 = tab.presShell().findBoxForElement(tab.window().document().getElementById("f2"));
  EXPECT_TRUE(f1 != nullptr && f2 != nullptr);
  if (f1 && f2) {
    // wrap-reverse ставит 2-ю линию (f2) ВЫШЕ 1-й линии (f1), и обе центрируются в 120px:
    // суммарная высота = 60px -> y = 30 (f2) и y = 60 (f1)!
    EXPECT_NEAR(f2->borderBox().y, 30.0f, 1.5f);
    EXPECT_NEAR(f1->borderBox().y, 60.0f, 1.5f);
  }

  auto* g1 = tab.presShell().findBoxForElement(tab.window().document().getElementById("g1"));
  auto* g2 = tab.presShell().findBoxForElement(tab.window().document().getElementById("g2"));
  EXPECT_TRUE(g1 != nullptr && g2 != nullptr);
  if (g1 && g2) {
    // g1 занимает 2 колонки из 3 (200px из 300px)
    EXPECT_NEAR(g1->borderBox().width, 200.0f, 1.5f);
    // g2 занимает 2 строки (40px + 60px = 100px)
    EXPECT_NEAR(g2->borderBox().height, 100.0f, 1.5f);
  }
}

void TestInteractiveHoverFocusAndLists() {
  chrome::BrowserTab tab(5, 300, 200);
  tab.loadHtml(R"(<!doctype html><html><head><style>
    body { margin: 0; background-color: #ffffff; }
    #btn { width: 100px; height: 40px; background-color: #cccccc; }
    #btn:hover { background-color: #00cc44; }
    #btn:focus { background-color: #ff6600; }
  </style></head><body>
    <button id="btn">Go</button>
    <ol id="olist"><li id="li1">First</li><li id="li2">Second</li></ol>
  </body></html>)",
               "https://reftest.local/interactive");

  // До наведения: серый (#cccccc)
  EXPECT_EQ(static_cast<int>(tab.framebuffer().getPixel(50, 20).r), 0xCC);

  // Наведение мыши -> срабатывает :hover (#00cc44)
  EXPECT_TRUE(tab.handleMouseMove(50.0f, 20.0f));
  auto pxHover = tab.framebuffer().getPixel(50, 20);
  EXPECT_EQ(static_cast<int>(pxHover.r), 0x00);
  EXPECT_EQ(static_cast<int>(pxHover.g), 0xCC);
  EXPECT_EQ(static_cast<int>(pxHover.b), 0x44);

  // Клик -> устанавливается :focus (#ff6600, выше в порядке исходного кода при той же специфичности!)
  tab.handleClick(50.0f, 20.0f);
  auto pxFocus = tab.framebuffer().getPixel(50, 20);
  EXPECT_EQ(static_cast<int>(pxFocus.r), 0xFF);
  EXPECT_EQ(static_cast<int>(pxFocus.g), 0x66);
  EXPECT_EQ(static_cast<int>(pxFocus.b), 0x00);

  // Проверка маркеров нумерованного списка <ol><li>
  auto* li1 = tab.presShell().findBoxForElement(tab.window().document().getElementById("li1"));
  auto* li2 = tab.presShell().findBoxForElement(tab.window().document().getElementById("li2"));
  EXPECT_TRUE(li1 != nullptr && li2 != nullptr);
  if (li1 && li2) {
    EXPECT_EQ(li1->listMarker, "1.");
    EXPECT_EQ(li2->listMarker, "2.");
  }
}

}  // namespace

int main() {
  TestCss2dTransformsRasterization();
  TestPositionStickyAndFixed();
  TestCssKeyframeAnimations();
  TestFlexWrapReverseAlignContentAndGridSpan();
  TestInteractiveHoverFocusAndLists();

  std::cout << "[layout_reftest] Passed: " << gPassed << ", Failed: " << gFailed
            << "\n";
  return gFailed == 0 ? 0 : 1;
}
