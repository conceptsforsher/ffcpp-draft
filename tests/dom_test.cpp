/* MPL 2.0 - tests/dom_test.cpp
 *
 * Комплексные тесты DOM Living Standard, парсера HTML5 (WHATWG),
 * модели событий, Shadow DOM, MutationObserver, Selectors API,
 * Canvas 2D и интеграции с движком стилей Stylo.
 */
#include <cmath>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "dom/a11y_tree.hpp"
#include "dom/dom.hpp"
#include "dom/html_parser.hpp"
#include "style/stylist.hpp"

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
                << " != " #b << " (got '" << _a << "' vs '" << _b << "')\n";  \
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

// 1. Тест декодера HTML5 character references
void TestHtmlEntities() {
  EXPECT_EQ(dom::DecodeHtmlEntities("&lt;div&gt; &amp; &quot;hi&quot; &apos;x&apos;"),
            "<div> & \"hi\" 'x'");
  EXPECT_EQ(dom::DecodeHtmlEntities("&#65;&#x42;&#X43;"), "ABC");
  // Windows-1252 C1 ремаппинг (&#128; -> Евро U+20AC, &#151; -> длинное тире U+2014)
  EXPECT_EQ(dom::DecodeHtmlEntities("&#128;"), "\xE2\x82\xAC");
  EXPECT_EQ(dom::DecodeHtmlEntities("&#151;"), "\xE2\x80\x94");
  // 4-байтовый UTF-8 эмодзи U+1F600
  EXPECT_EQ(dom::DecodeHtmlEntities("&#x1F600;"), "\xF0\x9F\x98\x80");
  // Нулевой и суррогатный кодпоинты заменяются на U+FFFD
  EXPECT_EQ(dom::DecodeHtmlEntities("&#0;"), "\xEF\xBF\xBD");
  EXPECT_EQ(dom::DecodeHtmlEntities("&#xD800;"), "\xEF\xBF\xBD");
  // &nbsp; и &copy;
  EXPECT_EQ(dom::DecodeHtmlEntities("a&nbsp;b&copy;"), "a\xC2\xA0" "b\xC2\xA9");
  // Неизвестная сущность сохраняется буквально
  EXPECT_EQ(dom::DecodeHtmlEntities("&unknownentity;"), "&unknownentity;");
  // В атрибуте &foo=bar не должен разворачиваться
  EXPECT_EQ(dom::DecodeHtmlEntities("?a=1&copy=2", true), "?a=1&copy=2");
}

// 2. Тест токенизатора HTML5 (RawText, RcData, ScriptData, комментарии, DOCTYPE)
void TestHtmlTokenizer() {
  const std::string html =
      "<!DOCTYPE html>"
      "<!-- привет -->"
      "<style>a > b && c < d { color: red; }</style>"
      "<script>if (x < 10 && y > 2) { var s = '<div>'; }</script>"
      "<input type=\"text\" disabled value='a&amp;b' />";

  auto tokens = dom::TokenizeHtml(html);
  bool sawDoctype = false;
  bool sawComment = false;
  bool sawStyleRaw = false;
  bool sawScriptRaw = false;
  bool sawInput = false;

  for (size_t i = 0; i < tokens.size(); ++i) {
    const auto& t = tokens[i];
    if (t.kind == dom::HtmlToken::Kind::Doctype && t.name == "html") {
      sawDoctype = true;
    } else if (t.kind == dom::HtmlToken::Kind::Comment &&
               t.data.find("привет") != std::string::npos) {
      sawComment = true;
    } else if (t.kind == dom::HtmlToken::Kind::StartTag && t.name == "style") {
      if (i + 1 < tokens.size() &&
          tokens[i + 1].kind == dom::HtmlToken::Kind::Character &&
          tokens[i + 1].data.find("a > b && c < d") != std::string::npos) {
        sawStyleRaw = true;
      }
    } else if (t.kind == dom::HtmlToken::Kind::StartTag && t.name == "script") {
      if (i + 1 < tokens.size() &&
          tokens[i + 1].kind == dom::HtmlToken::Kind::Character &&
          tokens[i + 1].data.find("<div>") != std::string::npos) {
        sawScriptRaw = true;
      }
    } else if (t.kind == dom::HtmlToken::Kind::StartTag && t.name == "input") {
      sawInput = true;
      EXPECT_TRUE(t.selfClosing);
      bool foundVal = false;
      bool foundDisabled = false;
      for (const auto& [k, v] : t.attributes) {
        if (k == "value" && v == "a&b") foundVal = true;
        if (k == "disabled") foundDisabled = true;
      }
      EXPECT_TRUE(foundVal);
      EXPECT_TRUE(foundDisabled);
    }
  }
  EXPECT_TRUE(sawDoctype);
  EXPECT_TRUE(sawComment);
  EXPECT_TRUE(sawStyleRaw);
  EXPECT_TRUE(sawScriptRaw);
  EXPECT_TRUE(sawInput);
}

// 3. Тест построения DOM-дерева HTML5 (неявные закрытия, void-теги, <head>/<body>)
void TestHtmlTreeBuilder() {
  const std::string html =
      "<!doctype html>"
      "<html><head><title>Test &amp; Title</title>"
      "<style>.card { color: #ff0000; }</style></head>"
      "<body>"
      "<p>First<p>Second"
      "<ul><li>Item 1<li>Item 2</ul>"
      "<div id='box' class='card active'><br><img src='a.png' alt='pic'><span>Hi</span></div>"
      "<script>window.__ok = 1;</script>"
      "</body></html>";

  auto doc = dom::ParseHtmlDocument(html, "https://example.org/test");
  EXPECT_TRUE(doc != nullptr);
  EXPECT_EQ(doc->url, "https://example.org/test");
  EXPECT_TRUE(doc->documentElement() != nullptr);
  EXPECT_EQ(doc->documentElement()->localName(), "html");
  EXPECT_TRUE(doc->head() != nullptr);
  EXPECT_TRUE(doc->body() != nullptr);
  EXPECT_EQ(doc->title(), "Test & Title");

  // Неявное закрытие <p> и <li>
  auto ps = doc->getElementsByTagName("p");
  EXPECT_EQ(ps.size(), size_t{2});
  EXPECT_EQ(ps[0]->textContent(), "First");
  EXPECT_EQ(ps[1]->textContent(), "Second");

  auto lis = doc->getElementsByTagName("li");
  EXPECT_EQ(lis.size(), size_t{2});
  EXPECT_EQ(lis[0]->textContent(), "Item 1");
  EXPECT_EQ(lis[1]->textContent(), "Item 2");

  // Void-элементы не поглощают последующие теги
  auto* box = doc->getElementById("box");
  EXPECT_TRUE(box != nullptr);
  EXPECT_EQ(box->childElementCount(), size_t{3});  // br, img, span
  EXPECT_EQ(box->lastElementChild()->localName(), "span");
  EXPECT_EQ(box->lastElementChild()->textContent(), "Hi");

  // Сбор <style> и <script>
  auto styles = doc->collectStyleBlocks();
  EXPECT_EQ(styles.size(), size_t{1});
  EXPECT_TRUE(styles[0].find(".card") != std::string::npos);

  auto scripts = doc->collectScriptBlocks();
  EXPECT_EQ(scripts.size(), size_t{1});
  EXPECT_TRUE(scripts[0].find("window.__ok") != std::string::npos);

  // Восстановление документа без явных <html>/<body>
  auto bare = dom::ParseHtmlDocument("<h1>Bare Heading</h1><p>Body text</p>");
  EXPECT_TRUE(bare->documentElement() != nullptr);
  EXPECT_TRUE(bare->body() != nullptr);
  EXPECT_EQ(bare->getElementsByTagName("h1").size(), size_t{1});
}

// 4. Тест DOM манипуляций, innerHTML/outerHTML, cloneNode и classList
void TestDomManipulation() {
  auto doc = dom::ParseHtmlDocument("<!doctype html><html><body><div id='root'></div></body></html>");
  auto* root = doc->getElementById("root");
  EXPECT_TRUE(root != nullptr);

  root->setInnerHTML("<section class='a b'><b>Bold</b><i>Italic</i></section>");
  auto* sec = root->firstElementChild();
  EXPECT_TRUE(sec != nullptr);
  EXPECT_EQ(sec->localName(), "section");
  EXPECT_EQ(sec->childElementCount(), size_t{2});

  // classList
  EXPECT_TRUE(sec->classList().contains("a"));
  EXPECT_TRUE(sec->classList().contains("b"));
  sec->classList().add("c");
  EXPECT_EQ(sec->classList().length(), size_t{3});
  sec->classList().remove("a");
  EXPECT_TRUE(!sec->classList().contains("a"));
  EXPECT_TRUE(sec->classList().toggle("d"));
  EXPECT_TRUE(!sec->classList().toggle("d"));

  // insertBefore, replaceChild, removeChild
  auto em = doc->createElement("em");
  em->setTextContent("Mid");
  auto* emPtr = static_cast<dom::Element*>(sec->insertBefore(std::move(em), sec->lastElementChild()));
  EXPECT_TRUE(emPtr != nullptr);
  EXPECT_EQ(sec->childElementCount(), size_t{3});
  EXPECT_EQ(sec->firstElementChild()->nextElementSibling()->localName(), "em");

  auto strong = doc->createElement("strong");
  strong->setTextContent("Replaced");
  auto oldBold = sec->replaceChild(std::move(strong), sec->firstElementChild());
  EXPECT_TRUE(oldBold != nullptr);
  EXPECT_EQ(sec->firstElementChild()->localName(), "strong");

  auto removed = sec->removeChild(emPtr);
  EXPECT_TRUE(removed != nullptr);
  EXPECT_EQ(sec->childElementCount(), size_t{2});

  // cloneNode(deep)
  auto deepClone = sec->cloneNode(true);
  auto* cloneEl = static_cast<dom::Element*>(deepClone.get());
  EXPECT_EQ(cloneEl->localName(), "section");
  EXPECT_EQ(cloneEl->childElementCount(), size_t{2});
  EXPECT_EQ(cloneEl->textContent(), "ReplacedItalic");

  // Сериализация outerHTML / innerHTML
  std::string out = sec->outerHTML();
  EXPECT_TRUE(out.find("<section") != std::string::npos);
  EXPECT_TRUE(out.find("<strong>Replaced</strong>") != std::string::npos);
  EXPECT_TRUE(out.find("<i>Italic</i>") != std::string::npos);
}

// 5. Тест Selectors API (matches, closest, querySelector, querySelectorAll)
void TestSelectorsApi() {
  auto doc = dom::ParseHtmlDocument(
      "<!doctype html><html><body>"
      "<main id='app' data-role='primary'>"
      "  <ul class='nav'>"
      "    <li class='item active'><a href='/home'>Home</a></li>"
      "    <li class='item'><a href='/about'>About</a></li>"
      "    <li class='item disabled'><a href='/admin'>Admin</a></li>"
      "  </ul>"
      "</main>"
      "</body></html>");

  auto* activeLi = doc->querySelector("main#app > ul.nav > li.active");
  EXPECT_TRUE(activeLi != nullptr);
  EXPECT_TRUE(activeLi->matches("li.item.active"));
  EXPECT_TRUE(!activeLi->matches("li.disabled"));

  auto* link = doc->querySelector("li.active a[href='/home']");
  EXPECT_TRUE(link != nullptr);
  EXPECT_EQ(link->textContent(), "Home");

  auto* foundMain = link->closest("main[data-role='primary']");
  EXPECT_TRUE(foundMain != nullptr);
  EXPECT_EQ(foundMain->id(), "app");

  auto items = doc->querySelectorAll("ul.nav li.item:not(.disabled)");
  EXPECT_EQ(items.size(), size_t{2});

  auto second = doc->querySelector("ul.nav > li:nth-child(2)");
  EXPECT_TRUE(second != nullptr);
  EXPECT_EQ(second->firstElementChild()->textContent(), "About");
}

// 6. Тест DOM Event Dispatch: capture -> target -> bubble, stopPropagation, once, passive, Shadow DOM
void TestEventsAndShadowDom() {
  auto doc = dom::ParseHtmlDocument("<!doctype html><html><body><div id='outer'><button id='btn'>Go</button></div></body></html>");
  auto* outer = doc->getElementById("outer");
  auto* btn = doc->getElementById("btn");
  EXPECT_TRUE(outer != nullptr && btn != nullptr);

  std::vector<std::string> order;
  outer->addEventListener("click", [&](dom::Event& e) {
    order.push_back("outer-capture");
    EXPECT_TRUE(e.eventPhase() == dom::EventPhase::Capturing);
  }, {.capture = true});

  btn->addEventListener("click", [&](dom::Event& e) {
    order.push_back("btn-target");
    EXPECT_TRUE(e.eventPhase() == dom::EventPhase::AtTarget);
    EXPECT_TRUE(e.target() == btn);
  });

  outer->addEventListener("click", [&](dom::Event& e) {
    order.push_back("outer-bubble");
    EXPECT_TRUE(e.eventPhase() == dom::EventPhase::Bubbling);
  });

  dom::Event ev("click", true, true);
  EXPECT_TRUE(btn->dispatchEvent(ev));
  EXPECT_EQ(order.size(), size_t{3});
  EXPECT_EQ(order[0], "outer-capture");
  EXPECT_EQ(order[1], "btn-target");
  EXPECT_EQ(order[2], "outer-bubble");

  // once + preventDefault vs passive
  int onceCount = 0;
  btn->addEventListener("submit", [&](dom::Event& e) {
    ++onceCount;
    e.preventDefault();
  }, {.once = true, .passive = true});
  dom::Event passiveEv("submit", true, true);
  EXPECT_TRUE(btn->dispatchEvent(passiveEv));  // passive не даёт отменить default
  EXPECT_TRUE(!passiveEv.defaultPrevented());
  dom::Event secondEv("submit", true, true);
  btn->dispatchEvent(secondEv);
  EXPECT_EQ(onceCount, 1);

  // stopPropagation блокирует всплытие к родителю
  bool parentCalled = false;
  outer->addEventListener("custom", [&](dom::Event&) { parentCalled = true; });
  btn->addEventListener("custom", [&](dom::Event& e) { e.stopPropagation(); });
  dom::Event customEv("custom", true, false);
  btn->dispatchEvent(customEv);
  EXPECT_TRUE(!parentCalled);

  // Shadow DOM (open vs closed + всплытие через ShadowRoot к host)
  auto* sr = outer->attachShadow(dom::ShadowRoot::Mode::Open);
  EXPECT_TRUE(sr != nullptr);
  EXPECT_TRUE(outer->shadowRoot() == sr);
  auto inner = doc->createElement("span");
  auto* innerPtr = static_cast<dom::Element*>(sr->appendChild(std::move(inner)));
  bool hostGotShadowEvent = false;
  outer->addEventListener("ping", [&](dom::Event&) { hostGotShadowEvent = true; });
  dom::Event ping("ping", true, false);
  innerPtr->dispatchEvent(ping);
  EXPECT_TRUE(hostGotShadowEvent);
}

// 7. Тест MutationObserver (childList, attributes с oldValue, characterData, subtree)
void TestMutationObserver() {
  auto doc = dom::ParseHtmlDocument("<!doctype html><html><body><div id='obs'>hello</div></body></html>");
  auto* obsEl = doc->getElementById("obs");
  EXPECT_TRUE(obsEl != nullptr);

  std::vector<dom::MutationRecord> captured;
  dom::MutationObserver observer([&](const std::vector<dom::MutationRecord>& recs) {
    captured.insert(captured.end(), recs.begin(), recs.end());
  });
  observer.observe(obsEl, {
      .childList = true,
      .attributes = true,
      .characterData = true,
      .subtree = true,
      .attributeOldValue = true,
  });

  obsEl->setAttribute("data-state", "initial");
  obsEl->setAttribute("data-state", "updated");
  auto child = doc->createElement("p");
  obsEl->appendChild(std::move(child));
  static_cast<dom::Text*>(obsEl->firstChild())->setData("world");

  observer.deliverPending();
  EXPECT_EQ(captured.size(), size_t{4});
  EXPECT_EQ(captured[0].type, "attributes");
  EXPECT_EQ(captured[1].type, "attributes");
  EXPECT_EQ(captured[1].attributeName, "data-state");
  EXPECT_EQ(captured[1].oldValue, "initial");
  EXPECT_EQ(captured[2].type, "childList");
  EXPECT_EQ(captured[2].addedNodes.size(), size_t{1});
  EXPECT_EQ(captured[3].type, "characterData");

  observer.disconnect();
}

// 8. Сквозная интеграция HTML5 DOM -> Stylo computeStyles
void TestDomStyloIntegration() {
  const std::string html =
      "<!doctype html><html><head><style>"
      ":root { --brand: #112233; }"
      "body { font-size: 20px; color: var(--brand); }"
      "#hero { display: flex; width: 400px; padding: 10px 20px; background-color: rgb(255, 0, 128); }"
      "#hero > .title { font-weight: 700; margin-top: 2em; }"
      "</style></head><body>"
      "<section id='hero' style='opacity: 0.5'>"
      "  <h1 class='title'>Hello Firefox C++</h1>"
      "</section>"
      "</body></html>";

  auto doc = dom::ParseHtmlDocument(html);
  style::Stylist stylist;
  doc->computeStyles(stylist);

  auto* hero = doc->getElementById("hero");
  auto* title = doc->querySelector("#hero > .title");
  EXPECT_TRUE(hero != nullptr && title != nullptr);

  // inline style побеждает, стили из <style> применены, var(--brand) унаследован
  EXPECT_TRUE(hero->computedStyle.display == style::values::specified::Display::Flex);
  EXPECT_NEAR(hero->computedStyle.width.resolve(1280.0f), 400.0f, 0.5f);
  EXPECT_NEAR(hero->computedStyle.padding.top, 10.0f, 0.5f);
  EXPECT_NEAR(hero->computedStyle.padding.left, 20.0f, 0.5f);
  EXPECT_NEAR(hero->computedStyle.opacity, 0.5f, 0.01f);
  EXPECT_EQ(hero->computedStyle.background_color.r_u8(), 255);
  EXPECT_EQ(hero->computedStyle.background_color.g_u8(), 0);
  EXPECT_EQ(hero->computedStyle.background_color.b_u8(), 128);

  // Наследование color (#112233) и font-size (20px) + вычисление margin-top: 2em
  EXPECT_EQ(title->computedStyle.color.r_u8(), 0x11);
  EXPECT_EQ(title->computedStyle.color.g_u8(), 0x22);
  EXPECT_EQ(title->computedStyle.color.b_u8(), 0x33);
  EXPECT_NEAR(title->computedStyle.font_weight, 700.0f, 1.0f);
}

// 9. Тест Canvas2D, Storage, History, Window
void TestWebApis() {
  dom::Window win;
  win.localStorage.setItem("theme", "dark");
  win.localStorage.setItem("lang", "ru");
  EXPECT_EQ(win.localStorage.length(), size_t{2});
  EXPECT_EQ(*win.localStorage.getItem("theme"), "dark");
  win.localStorage.removeItem("theme");
  EXPECT_TRUE(!win.localStorage.getItem("theme").has_value());

  win.history.pushState("https://example.org/1", "Page 1", "{\"p\":1}");
  win.history.pushState("https://example.org/2", "Page 2", "{\"p\":2}");
  EXPECT_EQ(win.history.currentUrl(), "https://example.org/2");
  EXPECT_TRUE(win.history.back());
  EXPECT_EQ(win.history.currentUrl(), "https://example.org/1");
  EXPECT_TRUE(win.history.forward());
  EXPECT_EQ(win.history.currentUrl(), "https://example.org/2");

  // Canvas 2D рендеринг в RGBA8-буфер
  auto doc = dom::ParseHtmlDocument("<!doctype html><html><body><canvas id='c' width='32' height='32'></canvas></body></html>");
  auto* canvas = doc->getElementById("c");
  EXPECT_TRUE(canvas != nullptr);
  auto* ctx = canvas->getContext2D();
  EXPECT_TRUE(ctx != nullptr);
  EXPECT_EQ(ctx->width(), 32);
  EXPECT_EQ(ctx->height(), 32);

  ctx->fillStyle = "#00ff00";
  ctx->fillRect(4, 4, 10, 10);
  // Пиксель (8, 8) должен быть ярко-зелёным
  size_t idx = static_cast<size_t>((8 * 32 + 8) * 4);
  EXPECT_EQ(ctx->pixels()[idx + 0], 0);
  EXPECT_EQ(ctx->pixels()[idx + 1], 255);
  EXPECT_EQ(ctx->pixels()[idx + 2], 0);
  EXPECT_EQ(ctx->pixels()[idx + 3], 255);

  ctx->clearRect(4, 4, 10, 10);
  EXPECT_EQ(ctx->pixels()[idx + 3], 0);
}

// 10. Тест дерева доступности (Accessibility Tree, W3C HTML-AAM + AccName 1.2)
void TestAccessibilityTree() {
  auto doc = dom::ParseHtmlDocument(
      "<!doctype html><html><head><title>A11y Demo</title></head><body>"
      "<header><nav aria-label='Primary'><a href='/'>Home</a></nav></header>"
      "<main>"
      "  <h1 id='ttl'>Welcome</h1>"
      "  <p>Intro text</p>"
      "  <label for='email'>Email Address</label>"
      "  <input id='email' type='text' required value='user@example.com'/>"
      "  <button aria-labelledby='ttl' aria-expanded='true'>Ignored</button>"
      "  <img src='logo.png' alt='Firefox Logo'/>"
      "  <img src='decor.png' alt=''/>"
      "  <div aria-hidden='true'><button>Secret</button></div>"
      "  <div role='alert'>Saved!</div>"
      "</main>"
      "</body></html>");

  style::Stylist stylist;
  doc->computeStyles(stylist, true);

  auto tree = dom::a11y::BuildAccessibilityTree(*doc);
  EXPECT_TRUE(tree != nullptr);
  EXPECT_EQ(tree->roleName, "document");
  EXPECT_EQ(tree->name, "A11y Demo");

  // Заголовок h1 с level=1
  auto headings = tree->findByRole(dom::a11y::AriaRole::Heading);
  EXPECT_EQ(headings.size(), size_t{1});
  EXPECT_EQ(headings[0]->name, "Welcome");
  EXPECT_EQ(headings[0]->states.headingLevel, 1);

  // Поле ввода связано с <label for="email"> и имеет required=true, value="user@example.com"
  auto textboxes = tree->findByRole(dom::a11y::AriaRole::TextBox);
  EXPECT_EQ(textboxes.size(), size_t{1});
  EXPECT_EQ(textboxes[0]->name, "Email Address");
  EXPECT_EQ(textboxes[0]->value, "user@example.com");
  EXPECT_TRUE(textboxes[0]->states.required);
  EXPECT_TRUE(textboxes[0]->states.focusable);

  // Кнопка: aria-labelledby имеет приоритет над внутренним текстом, aria-hidden кнопка исключена!
  auto buttons = tree->findByRole(dom::a11y::AriaRole::Button);
  EXPECT_EQ(buttons.size(), size_t{1});
  EXPECT_EQ(buttons[0]->name, "Welcome");
  EXPECT_TRUE(buttons[0]->states.hasExpanded && buttons[0]->states.expanded);

  // Декоративное изображение alt="" пропущено, смысловое alt="Firefox Logo" сохранено
  auto imgs = tree->findByRole(dom::a11y::AriaRole::Image);
  EXPECT_EQ(imgs.size(), size_t{1});
  EXPECT_EQ(imgs[0]->name, "Firefox Logo");

  // Явный role="alert"
  auto alerts = tree->findByRole(dom::a11y::AriaRole::Alert);
  EXPECT_EQ(alerts.size(), size_t{1});
  EXPECT_EQ(alerts[0]->name, "Saved!");

  // JSON-сериализация для DevTools Accessibility Inspector
  std::string json = tree->toJson();
  EXPECT_TRUE(json.find("\"role\":\"document\"") != std::string::npos);
  EXPECT_TRUE(json.find("\"name\":\"Email Address\"") != std::string::npos);
  EXPECT_TRUE(json.find("Secret") == std::string::npos);
}

}  // namespace

int main() {
  TestHtmlEntities();
  TestHtmlTokenizer();
  TestHtmlTreeBuilder();
  TestDomManipulation();
  TestSelectorsApi();
  TestEventsAndShadowDom();
  TestMutationObserver();
  TestDomStyloIntegration();
  TestWebApis();
  TestAccessibilityTree();

  std::cout << "[dom_test] Passed: " << gPassed << ", Failed: " << gFailed
            << "\n";
  return gFailed == 0 ? 0 : 1;
}
