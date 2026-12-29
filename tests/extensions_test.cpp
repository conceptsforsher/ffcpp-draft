/* MPL 2.0 - tests/extensions_test
 *
 * Тесты движка расширений WebExtensions (src/extensions/):
 *   1. MatchPattern & MatchPatternSet (<all_urls>, *.domain, glob paths, exclude_matches)
 *   2. Парсинг Manifest V3 (gecko id, permissions, host_permissions, content_scripts)
 *   3. Живая инъекция CSS + JS content_scripts в chrome::BrowserTab с проверкой пикселей!
 *   4. webRequest.onBeforeRequest (cancel / redirectUrl)
 *   5. browser.storage.local и browser.runtime.sendMessage / onMessage
 */
#include <iostream>
#include <string>

#include "extensions/extension_manager.hpp"
#include "extensions/match_pattern.hpp"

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

void TestMatchPatterns() {
  using namespace extensions;

  auto all = MatchPattern::parse("<all_urls>");
  EXPECT_TRUE(all.has_value());
  EXPECT_TRUE(all->matches("https://mozilla.org/firefox"));
  EXPECT_TRUE(all->matches("http://127.0.0.1:8080/a"));
  EXPECT_TRUE(!all->matches("about:config"));

  auto sub = MatchPattern::parse("https://*.mozilla.org/docs/*");
  EXPECT_TRUE(sub.has_value());
  EXPECT_TRUE(sub->matches("https://mozilla.org/docs/en/index.html#top"));
  EXPECT_TRUE(sub->matches("https://developer.mozilla.org/docs/Web/API"));
  EXPECT_TRUE(!sub->matches("http://developer.mozilla.org/docs/Web/API"));
  EXPECT_TRUE(!sub->matches("https://evilmozilla.org/docs/x"));

  MatchPatternSet set;
  EXPECT_TRUE(set.addPattern("*://*.example.com/*"));
  EXPECT_TRUE(set.addExcludePattern("https://admin.example.com/*"));
  EXPECT_TRUE(set.matches("https://app.example.com/home"));
  EXPECT_TRUE(!set.matches("https://admin.example.com/panel"));
}

void TestExtensionLifecycleInjectionAndWebRequest() {
  using namespace extensions;

  const std::string manifest = R"({
    "manifest_version": 3,
    "name": "Dark Reader & Blocker",
    "version": "1.2.0",
    "browser_specific_settings": {
      "gecko": { "id": "dark-blocker@ffcpp.org" }
    },
    "permissions": ["storage", "webRequest", "tabs"],
    "host_permissions": ["https://*.example.org/*"],
    "content_scripts": [
      {
        "matches": ["https://*.example.org/*"],
        "exclude_matches": ["https://plain.example.org/*"],
        "css": ["dark.css"],
        "js": ["inject.js"],
        "run_at": "document_end"
      }
    ]
  })";

  ExtensionManager mgr;
  std::string err;
  auto extId = mgr.installFromJson(
      manifest,
      {
          {"dark.css", "body { background-color: #102030 !important; }"},
          {"inject.js", "document.getElementById('tag').textContent = 'InjectedByExt';"},
      },
      &err);
  EXPECT_TRUE(extId.has_value() && err.empty());
  EXPECT_EQ(*extId, "dark-blocker@ffcpp.org");
  EXPECT_TRUE(mgr.hasPermission(*extId, "storage"));
  EXPECT_TRUE(mgr.hasPermission(*extId, "webRequest"));

  // Загружаем страницу в BrowserTab и применяем content_scripts!
  chrome::BrowserEngine engine(320, 200);
  auto* tab = engine.openTab("");
  tab->loadHtml(
      "<!doctype html><html><body style='margin:0;height:200px;background:#ffffff;'>"
      "<div id='tag'>Original</div></body></html>",
      "https://news.example.org/article");

  // До инъекции фон белый (#ffffff)
  auto pxBefore = tab->framebuffer().getPixel(160, 100);
  EXPECT_EQ(pxBefore.r, 255);

  size_t count = mgr.injectContentScripts(*tab, RunAt::DocumentEnd);
  EXPECT_EQ(count, size_t{2});  // 1 CSS + 1 JS
  EXPECT_EQ(tab->window().document().getElementById("tag")->textContent(), "InjectedByExt");

  // После инъекции dark.css фон стал #102030!
  auto pxAfter = tab->framebuffer().getPixel(160, 100);
  EXPECT_EQ(pxAfter.r, 0x10);
  EXPECT_EQ(pxAfter.g, 0x20);
  EXPECT_EQ(pxAfter.b, 0x30);

  // Страница из exclude_matches НЕ получает инъекцию
  tab->loadHtml("<!doctype html><html><body><div id='tag'>Plain</div></body></html>",
                "https://plain.example.org/page");
  EXPECT_EQ(mgr.injectContentScripts(*tab, RunAt::DocumentEnd), size_t{0});
  EXPECT_EQ(tab->window().document().getElementById("tag")->textContent(), "Plain");

  // webRequest.onBeforeRequest фильтр
  MatchPatternSet blockFilter;
  blockFilter.addPattern("*://*.ads.example/*");
  EXPECT_TRUE(mgr.registerWebRequestFilter(
      *extId, std::move(blockFilter),
      [](std::string_view) -> WebRequestDecision { return {true, "", ""}; }));

  auto blocked = mgr.evaluateWebRequest("https://banner.ads.example/pixel.js");
  EXPECT_TRUE(blocked.cancel);
  EXPECT_EQ(blocked.matchedExtensionId, *extId);
  EXPECT_TRUE(!mgr.evaluateWebRequest("https://news.example.org/app.js").cancel);

  // browser.storage.local & runtime.sendMessage
  EXPECT_TRUE(mgr.storageLocalSet(*extId, "mode", "\"amoled\""));
  auto val = mgr.storageLocalGet(*extId, "mode");
  EXPECT_TRUE(val.has_value() && *val == "\"amoled\"");

  mgr.registerMessageListener(*extId, [](std::string_view sender, std::string_view msg) {
    return std::string("pong:") + std::string(sender) + ":" + std::string(msg);
  });
  auto reply = mgr.sendMessage(*extId, "content", "hello");
  EXPECT_TRUE(reply.has_value() && *reply == "pong:content:hello");

  // Выключение расширения отключает и webRequest, и storage
  EXPECT_TRUE(mgr.setEnabled(*extId, false));
  EXPECT_TRUE(!mgr.evaluateWebRequest("https://banner.ads.example/pixel.js").cancel);
}

}  // namespace

int main() {
  TestMatchPatterns();
  TestExtensionLifecycleInjectionAndWebRequest();

  std::cout << "[extensions_test] Passed: " << gPassed << ", Failed: " << gFailed
            << "\n";
  return gFailed == 0 ? 0 : 1;
}
