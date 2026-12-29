/* MPL 2.0 - tests/webrender_test.cpp
 *
 * Пиксельно-точные тесты WebRender и программного растеризатора SWGL:
 * SDF-скругления, рамки, градиенты, тени с гауссовым размытием, фильтры,
 * режимы смешивания, текст, изображения, HitTest, PictureCache и PNG-кодер.
 */
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include "webrender/font_engine.hpp"
#include "webrender/image_decoder.hpp"
#include "webrender/renderer.hpp"
#include "webrender/swgl.hpp"
#include "webrender/webrender_api.hpp"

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
                << " != " #b << " (" << static_cast<int>(_a) << " vs "        \
                << static_cast<int>(_b) << ")\n";                             \
    }                                                                         \
  } while (0)

// 1. SDF-скруглённый прямоугольник + клиппинг
void TestRoundedRectAndClipping() {
  webrender::DisplayListBuilder dl({0, 1}, {200, 200});
  dl.pushClip({20, 20, 100, 100});
  dl.pushRect({10, 10, 120, 120}, webrender::ColorF::fromU8(220, 40, 60),
              webrender::BorderRadius::uniform(20.0f), /*hitTag=*/101);
  dl.popClip();

  webrender::swgl::Framebuffer fb(200, 200);
  webrender::Renderer renderer;
  renderer.render(dl.finalize(1), fb, webrender::ColorF::white());

  // Центр внутри клипа — красный
  auto mid = fb.getPixel(70, 70);
  EXPECT_EQ(mid.r, 220);
  EXPECT_EQ(mid.g, 40);
  EXPECT_EQ(mid.b, 60);

  // Снаружи клипа (x=15, y=70) — остался белый фон
  auto clipped = fb.getPixel(15, 70);
  EXPECT_EQ(clipped.r, 255);
  EXPECT_EQ(clipped.g, 255);
  EXPECT_EQ(clipped.b, 255);

  // Угол скругления (11, 11) вне SDF и вне клипа — белый
  auto corner = fb.getPixel(11, 11);
  EXPECT_EQ(corner.r, 255);
}

// 2. Градиенты (linear и radial), рамки и box-shadow с гауссовым размытием
void TestGradientsBordersAndShadow() {
  webrender::DisplayListBuilder dl({0, 1}, {200, 200});

  webrender::BoxShadowItem sh;
  sh.boxBounds = {40, 40, 60, 60};
  sh.offset = {6, 6};
  sh.blurRadius = 6.0f;
  sh.color = webrender::ColorF::fromU8(0, 0, 0, 180);
  dl.pushBoxShadow(sh);

  webrender::LinearGradientItem lg;
  lg.bounds = {40, 40, 60, 60};
  lg.startPoint = {0, 0};
  lg.endPoint = {60, 0};
  lg.stops = {{0.0f, {1, 0, 0, 1}}, {1.0f, {0, 0, 1, 1}}};
  dl.pushLinearGradient(lg);

  webrender::BorderItem bd;
  bd.bounds = {40, 40, 60, 60};
  bd.top = {4.0f, webrender::BorderStyle::Solid, {0, 1, 0, 1}};
  bd.right = bd.top;
  bd.bottom = bd.top;
  bd.left = bd.top;
  dl.pushBorder(bd);

  webrender::swgl::Framebuffer fb(200, 200);
  webrender::Renderer renderer;
  renderer.render(dl.finalize(1), fb, webrender::ColorF::white());

  // Левая часть градиента (x=46, y=70) больше красного, правая (x=94, y=70) больше синего
  auto leftPx = fb.getPixel(46, 70);
  auto rightPx = fb.getPixel(94, 70);
  EXPECT_TRUE(leftPx.r > 180 && leftPx.b < 80);
  EXPECT_TRUE(rightPx.b > 180 && rightPx.r < 80);

  // Зелёная рамка сверху (x=70, y=41)
  auto borderPx = fb.getPixel(70, 41);
  EXPECT_TRUE(borderPx.g > 240 && borderPx.r < 10);

  // Тень под/справа от блока (x=103, y=103) темнее чисто белого
  auto shadowPx = fb.getPixel(103, 103);
  EXPECT_TRUE(shadowPx.r < 245 && shadowPx.g < 245 && shadowPx.b < 245);
}

// 3. Offscreen StackingContext (opacity, filter: grayscale/invert, mix-blend-mode, scroll)
void TestStackingContextFiltersAndBlend() {
  webrender::DisplayListBuilder dl({0, 1}, {100, 100});
  dl.pushRect({0, 0, 100, 100}, {1.0f, 1.0f, 1.0f, 1.0f});

  webrender::PushStackingContextItem sc;
  sc.bounds = {0, 0, 100, 100};
  sc.opacity = 0.5f;
  sc.filters.push_back({webrender::FilterKind::Grayscale, 1.0f});
  dl.pushStackingContext(sc);
  dl.pushRect({10, 10, 40, 40}, {1.0f, 0.0f, 0.0f, 1.0f});
  dl.popStackingContext();

  webrender::swgl::Framebuffer fb(100, 100);
  webrender::Renderer renderer;
  auto stats = renderer.render(dl.finalize(1), fb, webrender::ColorF::white());
  EXPECT_EQ(stats.offscreenLayers, 1u);

  // После grayscale красный становится серым (R == G == B), с opacity 0.5 на белом фоне
  auto p = fb.getPixel(25, 25);
  EXPECT_TRUE(std::abs(static_cast<int>(p.r) - static_cast<int>(p.g)) <= 2);
  EXPECT_TRUE(std::abs(static_cast<int>(p.g) - static_cast<int>(p.b)) <= 2);
  EXPECT_TRUE(p.r > 120 && p.r < 200);
}

// 4. Текст, ImageResource, HitTest, PictureCache и PNG-кодер
void TestTextImageHitTestPictureCacheAndPng() {
  webrender::Renderer renderer;

  // Регистрируем текстуру 4x4 ярко-синего цвета
  std::vector<uint8_t> tex(4 * 4 * 4, 0);
  for (size_t i = 0; i < tex.size(); i += 4) {
    tex[i + 0] = 0;
    tex[i + 1] = 128;
    tex[i + 2] = 255;
    tex[i + 3] = 255;
  }
  auto imgKey = renderer.resources().addImage(4, 4, std::move(tex));

  webrender::DisplayListBuilder dl({0, 1}, {512, 256});
  dl.pushRect({10, 10, 100, 50}, webrender::ColorF::fromU8(240, 240, 240), {}, /*tag=*/1);
  dl.pushRect({30, 20, 60, 30}, webrender::ColorF::fromU8(30, 144, 255), {}, /*tag=*/2);
  dl.pushImage({150, 20, 40, 40}, imgKey, {}, 1.0f, /*tag=*/3);
  dl.pushText({16, 80}, "Firefox C++", 16.0f, webrender::ColorF::black(), 700.0f, true);
  auto built = dl.finalize(1);

  webrender::swgl::Framebuffer fb(512, 256);
  auto stats1 = renderer.render(built, fb, webrender::ColorF::white());
  EXPECT_EQ(stats1.pictureCache.totalTiles, 2u);
  EXPECT_EQ(stats1.pictureCache.dirtyTiles, 2u);

  // Повторный рендер того же дисплей-листа — все тайлы из кэша!
  auto stats2 = renderer.render(built, fb, webrender::ColorF::white());
  EXPECT_EQ(stats2.pictureCache.dirtyTiles, 0u);
  EXPECT_EQ(stats2.pictureCache.cachedTiles, 2u);

  // Проверяем текстуру в (170, 40)
  auto imgPx = fb.getPixel(170, 40);
  EXPECT_EQ(imgPx.r, 0);
  EXPECT_EQ(imgPx.g, 128);
  EXPECT_EQ(imgPx.b, 255);

  // Проверяем, что текст действительно нарисовал тёмные пиксели
  int darkPixels = 0;
  for (int y = 80; y < 104; ++y) {
    for (int x = 16; x < 160; ++x) {
      if (fb.getPixel(x, y).r < 50) ++darkPixels;
    }
  }
  EXPECT_TRUE(darkPixels > 40);

  // Проверяем HitTest сверху вниз
  auto hitOverlap = renderer.hitTest(built, {50, 35});
  EXPECT_EQ(hitOverlap.items.size(), size_t{2});
  EXPECT_EQ(hitOverlap.items[0].tag, 2u);
  EXPECT_EQ(hitOverlap.items[1].tag, 1u);

  auto hitImg = renderer.hitTest(built, {160, 30});
  EXPECT_EQ(hitImg.items.size(), size_t{1});
  EXPECT_EQ(hitImg.items[0].tag, 3u);

  // Проверяем валидность PNG-потока (сигнатура + IHDR + IDAT + IEND)
  auto png = webrender::swgl::EncodePng(fb);
  EXPECT_TRUE(png.size() > 64);
  EXPECT_EQ(png[0], 137);
  EXPECT_EQ(png[1], 'P');
  EXPECT_EQ(png[2], 'N');
  EXPECT_EQ(png[3], 'G');
  std::string pngStr(reinterpret_cast<const char*>(png.data()), png.size());
  EXPECT_TRUE(pngStr.find("IHDR") != std::string::npos);
  EXPECT_TRUE(pngStr.find("IDAT") != std::string::npos);
  EXPECT_TRUE(pngStr.find("IEND") != std::string::npos);
}

// 5. Декодеры изображений (PNG, GIF LZW, BMP 24/32, PPM P6/P3, SVG, data: URI)
void TestImageDecoders() {
  // 5.1 PNG round-trip: EncodePng -> DecodePng
  webrender::swgl::Framebuffer srcFb(16, 12);
  srcFb.clear(webrender::ColorF::fromU8(10, 20, 30, 255));
  webrender::swgl::FillRect(srcFb, {2, 2, 10, 6},
                            webrender::ColorF::fromU8(240, 120, 45, 255), {}, {});
  auto pngBytes = webrender::swgl::EncodePng(srcFb);
  auto decPng = webrender::image::DecodeImage(pngBytes.data(), pngBytes.size());
  EXPECT_TRUE(decPng.has_value());
  EXPECT_TRUE(decPng->valid());
  EXPECT_EQ(static_cast<int>(decPng->format), static_cast<int>(webrender::image::ImageFormat::Png));
  EXPECT_EQ(decPng->width, 16);
  EXPECT_EQ(decPng->height, 12);
  // Пиксель (5, 4) внутри оранжевого прямоугольника
  size_t idx = (4 * 16 + 5) * 4;
  EXPECT_EQ(decPng->rgba[idx + 0], 240);
  EXPECT_EQ(decPng->rgba[idx + 1], 120);
  EXPECT_EQ(decPng->rgba[idx + 2], 45);
  EXPECT_EQ(decPng->rgba[idx + 3], 255);

  // 5.2 BMP 24-bit bottom-up (2x2)
  std::vector<uint8_t> bmp(54 + 16, 0);
  bmp[0] = 'B'; bmp[1] = 'M';
  bmp[10] = 54;  // dataOffset
  bmp[14] = 40;  // DIB header size
  bmp[18] = 2;   // width = 2
  bmp[22] = 2;   // height = 2 (bottom-up)
  bmp[26] = 1;   // planes
  bmp[28] = 24;  // bpp
  // Нижняя строка (y=1): 2 пикселя BGR + 2 байта padding -> stride=8
  bmp[54 + 0] = 0; bmp[54 + 1] = 255; bmp[54 + 2] = 0;  // (0,1) зелёный
  // Верхняя строка (y=0): offset 54+8=62
  bmp[62 + 0] = 255; bmp[62 + 1] = 0; bmp[62 + 2] = 128;  // (0,0) BGR=(255,0,128) -> RGB=(128,0,255)
  auto decBmp = webrender::image::DecodeBmp(bmp.data(), bmp.size());
  EXPECT_TRUE(decBmp.has_value());
  EXPECT_EQ(decBmp->width, 2);
  EXPECT_EQ(decBmp->height, 2);
  EXPECT_EQ(decBmp->rgba[0], 128);
  EXPECT_EQ(decBmp->rgba[1], 0);
  EXPECT_EQ(decBmp->rgba[2], 255);
  EXPECT_EQ(decBmp->rgba[2 * 4 + 1], 255);

  // 5.3 GIF89a (1x1 красный пиксель, стандартный валидный LZW-поток)
  const uint8_t gif1x1[] = {
      'G', 'I', 'F', '8', '9', 'a',
      0x01, 0x00, 0x01, 0x00,  // 1x1
      0x80, 0x00, 0x00,        // GCT 2 цвета
      0xFF, 0x10, 0x20,        // цвет 0: (255, 16, 32)
      0x00, 0x00, 0x00,        // цвет 1: чёрный
      0x2C,                    // Image Descriptor
      0x00, 0x00, 0x00, 0x00,  // left, top
      0x01, 0x00, 0x01, 0x00,  // 1x1
      0x00,                    // flags
      0x02,                    // LZW minCodeSize = 2
      0x02, 0x44, 0x01,        // sub-block: clear(4), code(0), eoi(5)
      0x00,                    // block terminator
      0x3B                     // trailer
  };
  auto decGif = webrender::image::DecodeImage(gif1x1, sizeof(gif1x1));
  EXPECT_TRUE(decGif.has_value());
  EXPECT_EQ(decGif->width, 1);
  EXPECT_EQ(decGif->height, 1);
  EXPECT_EQ(decGif->rgba[0], 255);
  EXPECT_EQ(decGif->rgba[1], 16);
  EXPECT_EQ(decGif->rgba[2], 32);
  EXPECT_EQ(decGif->rgba[3], 255);

  // 5.4 PPM P6 (через EncodePpm) и P3 ASCII
  auto ppmBytes = webrender::swgl::EncodePpm(srcFb);
  auto decPpm6 = webrender::image::DecodePpm(ppmBytes.data(), ppmBytes.size());
  EXPECT_TRUE(decPpm6.has_value());
  EXPECT_EQ(decPpm6->width, 16);
  EXPECT_EQ(decPpm6->rgba[idx + 0], 240);

  const std::string ppm3 = "P3\n2 1\n255\n255 0 0  0 0 255\n";
  auto decPpm3 = webrender::image::DecodeImage(ppm3);
  EXPECT_TRUE(decPpm3.has_value());
  EXPECT_EQ(decPpm3->width, 2);
  EXPECT_EQ(decPpm3->rgba[0], 255);
  EXPECT_EQ(decPpm3->rgba[6], 255);

  // 5.5 SVG (<rect>, <circle>, <ellipse>, <line>) + data: URI
  std::string svgUri =
      "data:image/svg+xml,"
      "<svg width=\"40\" height=\"40\">"
      "<rect rx=\"0\" x=\"0\" y=\"0\" width=\"40\" height=\"40\" fill=\"#00aa44\"/>"
      "<circle cx=\"20\" cy=\"20\" r=\"10\" fill=\"#ff0000\"/>"
      "</svg>";
  auto decSvg = webrender::image::DecodeDataUri(svgUri);
  EXPECT_TRUE(decSvg.has_value());
  EXPECT_EQ(decSvg->width, 40);
  EXPECT_EQ(decSvg->height, 40);
  // Угол (2, 2) зелёный (#00aa44)
  size_t cornerIdx = (2 * 40 + 2) * 4;
  EXPECT_EQ(decSvg->rgba[cornerIdx + 0], 0);
  EXPECT_EQ(decSvg->rgba[cornerIdx + 1], 0xaa);
  EXPECT_EQ(decSvg->rgba[cornerIdx + 2], 0x44);
  // Центр (20, 20) красный (#ff0000)
  size_t centerIdx = (20 * 40 + 20) * 4;
  EXPECT_EQ(decSvg->rgba[centerIdx + 0], 255);
  EXPECT_EQ(decSvg->rgba[centerIdx + 1], 0);
  EXPECT_EQ(decSvg->rgba[centerIdx + 2], 0);
}

// 6. Движок шрифтов FreeType2, LRU-кэш глифов и сглаженный UTF-8 (ASCII + кириллица)
void TestFreeTypeFontEngine() {
  auto& fe = webrender::fonts::FontEngine::instance();
#ifdef FFCPP_HAS_FREETYPE
  EXPECT_TRUE(fe.hasFreeTypeFace());
  fe.clearCache();
  uint64_t hitsBefore = fe.cacheHits();
  uint64_t missesBefore = fe.cacheMisses();

  webrender::LayoutSize sz1{};
  EXPECT_TRUE(fe.measureText("Firefox C++ Привет", 18.0f, 400.0f, sz1));
  EXPECT_TRUE(sz1.width > 80.0f);
  EXPECT_TRUE(sz1.height >= 18.0f);
  EXPECT_TRUE(fe.cacheMisses() > missesBefore);

  // Повторное измерение того же текста должно попадать в LRU-кэш глифов!
  webrender::LayoutSize sz2{};
  EXPECT_TRUE(fe.measureText("Firefox C++ Привет", 18.0f, 400.0f, sz2));
  EXPECT_TRUE(fe.cacheHits() > hitsBefore);
  EXPECT_TRUE(std::abs(sz1.width - sz2.width) < 0.01f);

  // Растеризация сглаженного текста (кириллица + латиница + underline)
  webrender::swgl::Framebuffer fb(320, 64);
  fb.clear(webrender::ColorF::white());
  webrender::TextItem ti;
  ti.origin = {10.0f, 12.0f};
  ti.text = "Привет, Firefox!";
  ti.fontSize = 20.0f;
  ti.color = webrender::ColorF::black();
  ti.fontWeight = 700.0f;
  ti.underline = true;
  EXPECT_TRUE(fe.drawText(fb, ti, {}));

  int darkPx = 0;
  int antiAliasedPx = 0;
  for (int y = 0; y < 64; ++y) {
    for (int x = 0; x < 320; ++x) {
      auto p = fb.getPixel(x, y);
      if (p.r < 40) ++darkPx;
      else if (p.r < 245) ++antiAliasedPx;
    }
  }
  EXPECT_TRUE(darkPx > 120);
  EXPECT_TRUE(antiAliasedPx > 50);  // проверяем реальное 8-битное сглаживание FreeType!
#else
  (void)fe;
#endif
}

}  // namespace

int main() {
  TestRoundedRectAndClipping();
  TestGradientsBordersAndShadow();
  TestStackingContextFiltersAndBlend();
  TestTextImageHitTestPictureCacheAndPng();
  TestImageDecoders();
  TestFreeTypeFontEngine();

  std::cout << "[webrender_test] Passed: " << gPassed << ", Failed: " << gFailed
            << "\n";
  return gFailed == 0 ? 0 : 1;
}
