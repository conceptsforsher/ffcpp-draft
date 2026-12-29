/* MPL 2.0 - extensions/extension_manager
 *
 * Менеджер расширений WebExtensions (архитектурный перевод
 * toolkit/components/extensions/WebExtensionPolicy.cpp и Extension.sys.mjs):
 *   - Парсинг и валидация manifest.json (Manifest V2 и V3)
 *   - Регистрация content_scripts (CSS + JS + run_at + MatchPatternSet)
 *   - Автоматическая инъекция content_scripts в chrome::BrowserTab
 *   - webRequest.onBeforeRequest (блокировка cancel / перенаправление redirectUrl)
 *   - Изолированное хранилище browser.storage.local per-extension
 *   - Межкомпонентная шина сообщений browser.runtime.sendMessage / onMessage
 */
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "chrome/chrome.hpp"
#include "extensions/match_pattern.hpp"

namespace extensions {

enum class RunAt : uint8_t {
  DocumentStart = 0,
  DocumentEnd,
  DocumentIdle,
};

struct ContentScriptSpec {
  MatchPatternSet matchPatterns;
  std::vector<std::string> jsFiles;
  std::vector<std::string> cssFiles;
  RunAt runAt{RunAt::DocumentIdle};
  bool allFrames{false};
};

// Правило Manifest V3 declarativeNetRequest (аналог ExtensionDNR.sys.mjs).
struct DnrRule {
  int id{0};
  int priority{1};
  std::string actionType;   // "block", "allow", "redirect", "upgradeScheme"
  std::string redirectUrl;  // Для actionType == "redirect"
  std::string urlFilter;    // Фильтр URL: подстрока, wildcard '*' или доменный якорь '||'
  std::vector<std::string> requestDomains;
  std::vector<std::string> excludedDomains;
};

struct DnrRulesetSpec {
  std::string id;
  bool enabled{true};
  std::string path;
};

struct ExtensionManifest {
  int manifestVersion{3};
  std::string id;
  std::string name;
  std::string version;
  std::string description;
  std::vector<std::string> permissions;
  MatchPatternSet hostPermissions;
  std::vector<ContentScriptSpec> contentScripts;
  std::vector<DnrRulesetSpec> dnrRulesets;
  std::vector<DnrRule> dnrRules;
};

struct WebRequestDecision {
  bool cancel{false};
  std::string redirectUrl;
  std::string matchedExtensionId;
};

using WebRequestListener = std::function<WebRequestDecision(std::string_view url)>;
using MessageListener = std::function<std::string(std::string_view senderExtId,
                                                  std::string_view payloadJson)>;

struct LoadedExtension {
  ExtensionManifest manifest;
  bool enabled{true};
  // Виртуальные файлы расширения (имя файла из manifest -> исходный код JS/CSS)
  std::unordered_map<std::string, std::string> files;
  // Изолированное хранилище browser.storage.local
  std::unordered_map<std::string, std::string> localStorage;
  // Динамические правила declarativeNetRequest (updateDynamicRules)
  std::vector<DnrRule> dynamicDnrRules;
};

// Парсинг массива правил MV3 declarativeNetRequest из JSON.
std::vector<DnrRule> ParseDnrRulesJson(std::string_view rulesJson);

// Парсинг и валидация manifest.json (MV2/MV3) через встроенный JSON-парсер JS.
std::optional<ExtensionManifest> ParseExtensionManifestJson(
    std::string_view manifestJson, std::string* outError = nullptr);

// Менеджер установленных расширений WebExtensions.
class ExtensionManager {
 public:
  // Установка расширения из manifest.json и карты его файлов (js/css).
  std::optional<std::string> installFromJson(
      std::string_view manifestJson,
      std::unordered_map<std::string, std::string> files = {},
      std::string* outError = nullptr);

  bool uninstall(std::string_view extId);
  bool setEnabled(std::string_view extId, bool enabled);
  LoadedExtension* find(std::string_view extId);
  const LoadedExtension* find(std::string_view extId) const;
  size_t installedCount() const noexcept { return mExtensions.size(); }

  // Проверка разрешения (например "storage", "webRequest", "tabs").
  bool hasPermission(std::string_view extId, std::string_view perm) const;

  // Регистрация webRequest.onBeforeRequest фильтра и правил MV3 declarativeNetRequest.
  bool registerWebRequestFilter(std::string_view extId,
                                MatchPatternSet filter,
                                WebRequestListener listener);
  bool addDnrRule(std::string_view extId, DnrRule rule);
  bool removeDnrRule(std::string_view extId, int ruleId);
  std::vector<DnrRule> getDnrRules(std::string_view extId) const;
  WebRequestDecision evaluateWebRequest(std::string_view url) const;

  // Инъекция всех подходящих content_scripts (CSS и JS) в открытую вкладку.
  // Возвращает количество применённых скриптов/стилей.
  size_t injectContentScripts(chrome::BrowserTab& tab,
                              RunAt phase = RunAt::DocumentIdle);

  // Подключение менеджера расширений к BrowserEngine: автоматическая
  // фильтрация запросов webRequest.onBeforeRequest и автоинъекция
  // content_scripts (document_start / document_end / document_idle) при каждой навигации.
  void attachToEngine(chrome::BrowserEngine& engine);

  // browser.storage.local API.
  bool storageLocalSet(std::string_view extId, std::string key, std::string valueJson);
  std::optional<std::string> storageLocalGet(std::string_view extId,
                                             std::string_view key) const;
  bool storageLocalRemove(std::string_view extId, std::string_view key);

  // browser.runtime.onMessage / sendMessage шина.
  void registerMessageListener(std::string_view extId, MessageListener listener);
  std::optional<std::string> sendMessage(std::string_view targetExtId,
                                         std::string_view senderExtId,
                                         std::string_view payloadJson) const;

 private:
  void InstallExtensionJsApi(chrome::BrowserTab& tab, const LoadedExtension& ext);

  struct WebRequestHook {
    std::string extId;
    MatchPatternSet filter;
    WebRequestListener listener;
  };

  std::unordered_map<std::string, std::unique_ptr<LoadedExtension>> mExtensions;
  std::vector<WebRequestHook> mWebRequestHooks;
  std::unordered_map<std::string, MessageListener> mMessageListeners;
  chrome::BrowserEngine* mEngine{nullptr};
  uint64_t mNextAutoId{1};
};

}  // namespace extensions
