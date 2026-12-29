/* MPL 2.0 - extensions/extension_manager
 *
 * Реализация менеджера WebExtensions (парсинг MV2/MV3 manifest.json,
 * инъекция content_scripts в BrowserTab, webRequest.onBeforeRequest,
 * browser.storage.local и шина сообщений browser.runtime).
 */
#include "extensions/extension_manager.hpp"

#include <algorithm>

#include "js/vm.hpp"

namespace extensions {

namespace {

std::string GetStringField(js::Runtime& rt, js::JsObject* obj, const char* key) {
  if (!obj) return "";
  auto v = obj->get(key, &rt, obj);
  return (v.isUndefined() || v.isNull()) ? "" : v.toString();
}

std::vector<std::string> GetStringArrayField(js::Runtime& rt, js::JsObject* obj,
                                             const char* key) {
  std::vector<std::string> out;
  if (!obj) return out;
  auto v = obj->get(key, &rt, obj);
  if (!v.isObject() || !v.objVal || v.objVal->kind() != js::ObjectKind::Array) {
    return out;
  }
  for (const auto& el : v.objVal->elements) {
    out.push_back(el.toString());
  }
  return out;
}

RunAt ParseRunAt(std::string_view s) noexcept {
  if (s == "document_start") return RunAt::DocumentStart;
  if (s == "document_end") return RunAt::DocumentEnd;
  return RunAt::DocumentIdle;
}

}  // namespace

std::optional<ExtensionManifest> ParseExtensionManifestJson(
    std::string_view manifestJson, std::string* outError) {
  js::Runtime rt;
  js::Value rootVal;
  try {
    rootVal = js::JsonParse(rt, manifestJson);
  } catch (const std::exception& e) {
    if (outError) *outError = std::string("Invalid manifest JSON: ") + e.what();
    return std::nullopt;
  }

  if (!rootVal.isObject() || !rootVal.objVal) {
    if (outError) *outError = "Manifest root must be a JSON object";
    return std::nullopt;
  }
  js::JsObject* root = rootVal.objVal;

  ExtensionManifest m;
  auto mvVal = root->get("manifest_version", &rt, root);
  m.manifestVersion = mvVal.isNumber() ? static_cast<int>(mvVal.toNumber()) : 0;
  if (m.manifestVersion != 2 && m.manifestVersion != 3) {
    if (outError) *outError = "manifest_version must be 2 or 3";
    return std::nullopt;
  }

  m.name = GetStringField(rt, root, "name");
  m.version = GetStringField(rt, root, "version");
  m.description = GetStringField(rt, root, "description");
  if (m.name.empty() || m.version.empty()) {
    if (outError) *outError = "Manifest requires non-empty name and version";
    return std::nullopt;
  }

  // Извлечение явного Gecko ID: browser_specific_settings.gecko.id
  auto bssVal = root->get("browser_specific_settings", &rt, root);
  if (bssVal.isObject() && bssVal.objVal) {
    auto geckoVal = bssVal.objVal->get("gecko", &rt, bssVal.objVal);
    if (geckoVal.isObject() && geckoVal.objVal) {
      m.id = GetStringField(rt, geckoVal.objVal, "id");
    }
  }
  if (m.id.empty()) {
    m.id = GetStringField(rt, root, "id");
  }

  // permissions и host_permissions (в MV2 паттерны URL могут быть внутри permissions)
  for (const auto& p : GetStringArrayField(rt, root, "permissions")) {
    if (p == "<all_urls>" || p.find("://") != std::string::npos) {
      m.hostPermissions.addPattern(p);
    } else {
      m.permissions.push_back(p);
    }
  }
  for (const auto& hp : GetStringArrayField(rt, root, "host_permissions")) {
    m.hostPermissions.addPattern(hp);
  }

  // content_scripts
  auto csVal = root->get("content_scripts", &rt, root);
  if (csVal.isObject() && csVal.objVal && csVal.objVal->kind() == js::ObjectKind::Array) {
    for (const auto& item : csVal.objVal->elements) {
      if (!item.isObject() || !item.objVal) continue;
      ContentScriptSpec spec;
      for (const auto& pat : GetStringArrayField(rt, item.objVal, "matches")) {
        spec.matchPatterns.addPattern(pat);
      }
      for (const auto& ex : GetStringArrayField(rt, item.objVal, "exclude_matches")) {
        spec.matchPatterns.addExcludePattern(ex);
      }
      spec.jsFiles = GetStringArrayField(rt, item.objVal, "js");
      spec.cssFiles = GetStringArrayField(rt, item.objVal, "css");
      spec.runAt = ParseRunAt(GetStringField(rt, item.objVal, "run_at"));
      spec.allFrames = item.objVal->get("all_frames", &rt, item.objVal).toBoolean();
      if (!spec.matchPatterns.empty()) {
        m.contentScripts.push_back(std::move(spec));
      }
    }
  }

  return m;
}

std::optional<std::string> ExtensionManager::installFromJson(
    std::string_view manifestJson,
    std::unordered_map<std::string, std::string> files,
    std::string* outError) {
  auto parsed = ParseExtensionManifestJson(manifestJson, outError);
  if (!parsed) return std::nullopt;

  if (parsed->id.empty()) {
    parsed->id = "ext-" + std::to_string(mNextAutoId++) + "@ffcpp.local";
  }
  std::string extId = parsed->id;

  auto loaded = std::make_unique<LoadedExtension>();
  loaded->manifest = std::move(*parsed);
  loaded->files = std::move(files);
  mExtensions[extId] = std::move(loaded);
  return extId;
}

bool ExtensionManager::uninstall(std::string_view extId) {
  std::string key(extId);
  mWebRequestHooks.erase(
      std::remove_if(mWebRequestHooks.begin(), mWebRequestHooks.end(),
                     [&](const WebRequestHook& h) { return h.extId == key; }),
      mWebRequestHooks.end());
  mMessageListeners.erase(key);
  return mExtensions.erase(key) > 0;
}

bool ExtensionManager::setEnabled(std::string_view extId, bool enabled) {
  auto* ext = find(extId);
  if (!ext) return false;
  ext->enabled = enabled;
  return true;
}

LoadedExtension* ExtensionManager::find(std::string_view extId) {
  auto it = mExtensions.find(std::string(extId));
  return it != mExtensions.end() ? it->second.get() : nullptr;
}

const LoadedExtension* ExtensionManager::find(std::string_view extId) const {
  auto it = mExtensions.find(std::string(extId));
  return it != mExtensions.end() ? it->second.get() : nullptr;
}

bool ExtensionManager::hasPermission(std::string_view extId,
                                     std::string_view perm) const {
  const auto* ext = find(extId);
  if (!ext || !ext->enabled) return false;
  return std::find(ext->manifest.permissions.begin(),
                   ext->manifest.permissions.end(),
                   std::string(perm)) != ext->manifest.permissions.end();
}

bool ExtensionManager::registerWebRequestFilter(std::string_view extId,
                                                MatchPatternSet filter,
                                                WebRequestListener listener) {
  if (!hasPermission(extId, "webRequest") || !listener) return false;
  mWebRequestHooks.push_back({std::string(extId), std::move(filter), std::move(listener)});
  return true;
}

WebRequestDecision ExtensionManager::evaluateWebRequest(std::string_view url) const {
  for (const auto& hook : mWebRequestHooks) {
    const auto* ext = find(hook.extId);
    if (!ext || !ext->enabled) continue;
    if (!hook.filter.matches(url)) continue;
    auto dec = hook.listener(url);
    if (dec.cancel || !dec.redirectUrl.empty()) {
      dec.matchedExtensionId = hook.extId;
      return dec;
    }
  }
  return {};
}

size_t ExtensionManager::injectContentScripts(chrome::BrowserTab& tab,
                                              RunAt phase) {
  const std::string& url = tab.url();
  size_t injected = 0;
  bool cssAdded = false;

  for (const auto& [extId, ext] : mExtensions) {
    if (!ext->enabled) continue;
    for (const auto& cs : ext->manifest.contentScripts) {
      if (cs.runAt != phase) continue;
      if (!cs.matchPatterns.matches(url)) continue;

      for (const auto& cssPath : cs.cssFiles) {
        auto fit = ext->files.find(cssPath);
        if (fit != ext->files.end() && !fit->second.empty()) {
          tab.window().document().externalStylesheets.push_back(fit->second);
          cssAdded = true;
          ++injected;
        }
      }
      for (const auto& jsPath : cs.jsFiles) {
        auto fit = ext->files.find(jsPath);
        if (fit != ext->files.end() && !fit->second.empty()) {
          tab.evalJs(fit->second, false);
          ++injected;
        }
      }
    }
  }

  if (injected > 0 || cssAdded) {
    tab.updateAndRender();
  }
  return injected;
}

void ExtensionManager::attachToEngine(chrome::BrowserEngine& engine) {
  engine.addBeforeRequestHook([this](std::string_view url) -> chrome::BeforeRequestDecision {
    auto dec = evaluateWebRequest(url);
    return {dec.cancel, dec.redirectUrl};
  });
  engine.addDocumentLoadedHook([this](chrome::BrowserTab& tab) {
    if (installedCount() == 0) return;
    injectContentScripts(tab, RunAt::DocumentStart);
    injectContentScripts(tab, RunAt::DocumentEnd);
    injectContentScripts(tab, RunAt::DocumentIdle);
  });
}

bool ExtensionManager::storageLocalSet(std::string_view extId, std::string key,
                                       std::string valueJson) {
  auto* ext = find(extId);
  if (!ext || !ext->enabled || !hasPermission(extId, "storage")) return false;
  ext->localStorage[std::move(key)] = std::move(valueJson);
  return true;
}

std::optional<std::string> ExtensionManager::storageLocalGet(
    std::string_view extId, std::string_view key) const {
  const auto* ext = find(extId);
  if (!ext || !ext->enabled || !hasPermission(extId, "storage")) {
    return std::nullopt;
  }
  auto it = ext->localStorage.find(std::string(key));
  return it != ext->localStorage.end() ? std::optional<std::string>(it->second)
                                       : std::nullopt;
}

void ExtensionManager::registerMessageListener(std::string_view extId,
                                               MessageListener listener) {
  mMessageListeners[std::string(extId)] = std::move(listener);
}

std::optional<std::string> ExtensionManager::sendMessage(
    std::string_view targetExtId, std::string_view senderExtId,
    std::string_view payloadJson) const {
  const auto* target = find(targetExtId);
  if (!target || !target->enabled) return std::nullopt;
  auto it = mMessageListeners.find(std::string(targetExtId));
  if (it == mMessageListeners.end() || !it->second) return std::nullopt;
  return it->second(senderExtId, payloadJson);
}

}  // namespace extensions
