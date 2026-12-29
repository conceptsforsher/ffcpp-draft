/* MPL 2.0 - tests/style_full_test.cpp
 *
 * Глубокие поведенческие тесты движка Stylo (CSS Syntax L3, Selectors L4,
 * CSS Color 4, calc/min/max/clamp, Cascade Layers @layer, CSS Nesting,
 * Custom Properties --* / var() с детектором циклов, UA-стили, @media, @supports).
 */

#include <cmath>
#include <cstdio>
#include <iostream>
#include <memory>
#include <string>

#include "style/color/convert.hpp"
#include "style/cssparser/tokenizer.hpp"
#include "style/properties/properties.hpp"
#include "style/selectors/selector.hpp"
#include "style/stylesheets/stylesheets.hpp"
#include "style/stylist.hpp"
#include "style/values/animated/transform.hpp"
#include "style/values/generics/calc.hpp"

namespace {

int gChecks = 0;
int gFailures = 0;

void CheckImpl(bool ok, const char* expr, const char* file, int line) {
  ++gChecks;
  if (!ok) {
    ++gFailures;
    std::cerr << "FAIL: " << expr << " (" << file << ":" << line << ")\n";
  }
}

#define CHECK(cond) CheckImpl((cond), #cond, __FILE__, __LINE__)
#define CHECK_EQ(a, b) CheckImpl((a) == (b), #a " == " #b, __FILE__, __LINE__)
#define CHECK_NEAR(a, b, eps) CheckImpl(std::fabs((a) - (b)) <= (eps), #a " ~= " #b, __FILE__, __LINE__)

using style::gecko::GeckoNode;

GeckoNode* AddEl(GeckoNode& parent, std::string tag, std::string id = "",
                 std::vector<std::string> classes = {}) {
  auto el = std::make_unique<GeckoNode>();
  el->tag_name_ = std::move(tag);
  el->id_ = std::move(id);
  el->class_list_ = std::move(classes);
  el->parent_ = &parent;
  GeckoNode* raw = el.get();
  parent.children_.push_back(std::move(el));
  return raw;
}

void TestCssParser() {
  using namespace style::cssparser;
  Tokenizer tok("/* c */ div#main.btn:hover { width: 12.5rem; background: url(img/a.png); content: \"hi\\21 \"; }");
  auto tokens = tok.TokenizeAll();
  bool sawIdentDiv = false, sawIdMain = false, sawDim = false, sawUrl = false, sawStr = false;
  for (const auto& t : tokens) {
    if (t.type == TokenType::Ident && t.text == "div") sawIdentDiv = true;
    if (t.type == TokenType::IdHash && t.text == "main") sawIdMain = true;
    if (t.type == TokenType::Dimension && t.unit == "rem" && std::fabs(t.numericValue - 12.5) < 1e-4)
      sawDim = true;
    if (t.type == TokenType::UnquotedUrl && t.text == "img/a.png") sawUrl = true;
    if (t.type == TokenType::QuotedString && t.text == "hi!") sawStr = true;
  }
  CHECK(sawIdentDiv && sawIdMain && sawDim && sawUrl && sawStr);

  // An+B microsyntax
  auto odd = ParseAnPlusB("odd");
  CHECK(odd && odd->Matches(1) && !odd->Matches(2) && odd->Matches(3));
  auto even = ParseAnPlusB("even");
  CHECK(even && !even->Matches(1) && even->Matches(2) && even->Matches(4));
  auto firstThree = ParseAnPlusB("-n + 3");
  CHECK(firstThree && firstThree->Matches(1) && firstThree->Matches(3) &&
        !firstThree->Matches(4));
  auto everyThird = ParseAnPlusB("3n+2");
  CHECK(everyThird && !everyThird->Matches(1) && everyThird->Matches(2) &&
        everyThird->Matches(5));
}

void TestCssColor4() {
  using namespace style::color;
  auto c1 = parse_css_color("#0f8");
  CHECK(c1 && c1->r_u8() == 0 && c1->g_u8() == 255 && c1->b_u8() == 136);

  auto c2 = parse_css_color("rgb(255 128 0 / 50%)");
  CHECK(c2 && c2->r_u8() == 255 && c2->g_u8() == 128 && c2->b_u8() == 0);
  CHECK_NEAR(c2->alpha, 0.5f, 0.02f);

  auto c3 = parse_css_color("hsl(120deg 100% 50%)");
  CHECK(c3 && c3->r_u8() == 0 && c3->g_u8() == 255 && c3->b_u8() == 0);

  auto c4 = parse_css_color("hwb(0 0% 0%)");
  CHECK(c4 && c4->r_u8() == 255 && c4->g_u8() == 0 && c4->b_u8() == 0);

  // Oklab roundtrip
  auto oklab = rgb_to_oklab(RGBAColor::from_u8(66, 135, 245));
  auto back = oklab_to_rgb(oklab);
  CHECK_NEAR(back.red, 66.0f / 255.0f, 0.01f);
  CHECK_NEAR(back.green, 135.0f / 255.0f, 0.01f);
  CHECK_NEAR(back.blue, 245.0f / 255.0f, 0.01f);

  // color-mix(in srgb, red 50%, blue 50%) -> purple (128, 0, 128)
  auto mixed = parse_css_color("color-mix(in srgb, red 50%, blue 50%)");
  CHECK(mixed && mixed->r_u8() == 128 && mixed->g_u8() == 0 && mixed->b_u8() == 128);
}

void TestCalcAndTransforms() {
  using namespace style::values::generics::calc;
  auto v1 = evaluate_calc_px("calc(100px + 2 * 25px)");
  CHECK(v1 && std::fabs(*v1 - 150.0f) < 0.01f);

  auto v2 = evaluate_calc_px("calc(50% - 20px)", 400.0f);
  CHECK(v2 && std::fabs(*v2 - 180.0f) < 0.01f);

  auto v3 = evaluate_calc_px("clamp(100px, 50vw, 400px)", 0.0f, 16.0f, 16.0f, 1000.0f);
  CHECK(v3 && std::fabs(*v3 - 400.0f) < 0.01f);

  auto v4 = evaluate_calc_px("min(200px, max(50px, 10rem))");
  CHECK(v4 && std::fabs(*v4 - 160.0f) < 0.01f);

  // Cubic-bezier easing (monotonic 0 -> 1)
  auto ease = style::animation::ComputedEasing::ease();
  CHECK_NEAR(style::animation::apply_easing(0.0f, ease), 0.0f, 1e-4f);
  CHECK_NEAR(style::animation::apply_easing(1.0f, ease), 1.0f, 1e-4f);
  float mid = style::animation::apply_easing(0.5f, ease);
  CHECK(mid > 0.7f && mid < 0.9f);  // CSS ease(0.5) ~= 0.802
}

void TestSelectorsLevel4() {
  using namespace style::selectors;

  GeckoNode html;
  html.tag_name_ = "html";
  GeckoNode* body = AddEl(html, "body");
  GeckoNode* nav = AddEl(*body, "nav", "top-nav", {"bar", "sticky"});
  GeckoNode* ul = AddEl(*nav, "ul");
  GeckoNode* li1 = AddEl(*ul, "li", "", {"item", "active"});
  li1->attributes_["data-role"] = "primary-link";
  GeckoNode* li2 = AddEl(*ul, "li", "", {"item"});
  li2->attributes_["data-role"] = "secondary";
  GeckoNode* li3 = AddEl(*ul, "li", "", {"item", "last"});
  GeckoNode* badge = AddEl(*li2, "span", "", {"badge"});
  (void)badge;

  // Базовые комбинаторы и атрибуты
  CHECK(matches_selector_list(parse_selector_list("nav#top-nav > ul > li.item"), *li1));
  CHECK(!matches_selector_list(parse_selector_list("nav > li"), *li1));
  CHECK(matches_selector_list(parse_selector_list("li.active + li"), *li2));
  CHECK(!matches_selector_list(parse_selector_list("li.active + li"), *li3));
  CHECK(matches_selector_list(parse_selector_list("li.active ~ li.last"), *li3));
  CHECK(matches_selector_list(parse_selector_list("[data-role|=\"primary\"]"), *li1));
  CHECK(matches_selector_list(parse_selector_list("[data-role^=\"SEC\" i]"), *li2));
  CHECK(matches_selector_list(parse_selector_list("[data-role$=\"link\"]"), *li1));

  // Структурные псевдоклассы
  CHECK(matches_selector_list(parse_selector_list("li:first-child"), *li1));
  CHECK(matches_selector_list(parse_selector_list("li:nth-child(2)"), *li2));
  CHECK(matches_selector_list(parse_selector_list("li:last-child"), *li3));
  CHECK(matches_selector_list(parse_selector_list(":root"), html));
  CHECK(matches_selector_list(parse_selector_list("li:empty"), *li3));
  CHECK(!matches_selector_list(parse_selector_list("li:empty"), *li2));

  // :is(), :where(), :not(), :has() и правила специфичности
  CHECK(matches_selector_list(parse_selector_list("li:not(.active)"), *li2));
  CHECK(!matches_selector_list(parse_selector_list("li:not(.active)"), *li1));
  CHECK(matches_selector_list(parse_selector_list(":is(section, nav) li.last"), *li3));
  CHECK(matches_selector_list(parse_selector_list("li:has(span.badge)"), *li2));
  CHECK(!matches_selector_list(parse_selector_list("li:has(span.badge)"), *li1));

  auto spWhere = compute_specificity_string(":where(#top-nav.bar)");
  CHECK_EQ(spWhere.to_u32(), uint32_t(0));
  auto spIs = compute_specificity_string(":is(div, #top-nav)");
  CHECK_EQ(spIs.a, uint16_t(1));
  CHECK_EQ(spIs.c, uint16_t(0));
}

void TestCascadeLayersVarsAndNesting() {
  using namespace style;

  Stylist stylist;
  stylist.install_default_ua_stylesheet();
  stylist.add_css(R"CSS(
    @layer base, theme;

    :root {
      --primary: #112233;
      --gap-size: 12px;
      --cyc-a: var(--cyc-b);
      --cyc-b: var(--cyc-a);
    }

    @layer theme {
      .card { color: green; padding: 10px 20px; }
    }
    @layer base {
      /* Более высокая специфичность, но слой base ниже слоя theme! */
      div#hero.card { color: red; }
    }

    .card {
      background-color: var(--primary);
      gap: var(--gap-size);
      display: flex;
      border: 2px solid #ff0000;
      & > .title {
        font-size: 2em;
        color: var(--missing, #abcdef);
      }
    }

    @media (prefers-color-scheme: dark) {
      .card { opacity: 0.9; }
    }

    @supports (display: grid) {
      .grid-box {
        display: grid;
        grid-template-columns: repeat(3, 1fr);
      }
    }
  )CSS");

  GeckoNode html;
  html.tag_name_ = "html";
  GeckoNode* body = AddEl(html, "body");
  GeckoNode* card = AddEl(*body, "div", "hero", {"card"});
  GeckoNode* title = AddEl(*card, "h2", "", {"title"});
  GeckoNode* grid = AddEl(*body, "div", "", {"grid-box"});

  // Проверка тёмной темы через @media
  auto ctx = stylist.media_context();
  ctx.prefers_dark_mode = true;
  stylist.set_media_context(ctx);
  stylist.style_tree(html);

  // @layer theme (green) побеждает @layer base (red) даже при более высокой специфичности #hero!
  CHECK_EQ(card->computed_style_.color.to_hex(), "#008000");
  // Переменная --primary подставилась в background-color
  CHECK_EQ(card->computed_style_.background_color.to_hex(), "#112233");
  // Шортхэнды padding, gap, border раскрыты
  CHECK_NEAR(card->computed_style_.padding.top, 10.0f, 0.01f);
  CHECK_NEAR(card->computed_style_.padding.left, 20.0f, 0.01f);
  CHECK_NEAR(card->computed_style_.row_gap, 12.0f, 0.01f);
  CHECK_NEAR(card->computed_style_.border_top.width, 2.0f, 0.01f);
  CHECK_EQ(card->computed_style_.border_top.color.to_hex(), "#ff0000");
  CHECK_NEAR(card->computed_style_.opacity, 0.9f, 0.01f);
  CHECK(card->computed_style_.display == values::specified::Display::Flex);

  // Циклические переменные --cyc-a / --cyc-b отброшены (не зациклились!)
  CHECK(card->computed_style_.custom_properties.find("--cyc-a") ==
        card->computed_style_.custom_properties.end());

  // CSS Nesting (& > .title) + fallback в var(--missing, #abcdef) + 2em от 16px = 32px
  CHECK_EQ(title->computed_style_.color.to_hex(), "#abcdef");
  CHECK_NEAR(title->computed_style_.font_size, 32.0f, 0.01f);

  // @supports (display: grid) + repeat(3, 1fr)
  CHECK(grid->computed_style_.display == values::specified::Display::Grid);
  CHECK_EQ(grid->computed_style_.grid_template_columns.size(), size_t(3));
}

}  // namespace

int main() {
  TestCssParser();
  TestCssColor4();
  TestCalcAndTransforms();
  TestSelectorsLevel4();
  TestCascadeLayersVarsAndNesting();

  if (gFailures > 0) {
    std::fprintf(stderr, "style_full_test: %d FAILURES out of %d checks\n",
                 gFailures, gChecks);
    return 1;
  }
  std::printf("style_full_test: all %d checks passed.\n", gChecks);
  return 0;
}
