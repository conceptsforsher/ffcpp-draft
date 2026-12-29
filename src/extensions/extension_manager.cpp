/* MPL 2.0 - extensions/extension_manager
 *
 * Реализация менеджера WebExtensions (парсинг MV2/MV3 manifest.json,
 * инъекция content_scripts в BrowserTab, webRequest.onBeforeRequest,
 * browser.storage.local и шина сообщений browser.runtime).
 */
#include "extensions/extension_manager.hpp"

#include <algorithm>
#include <cctype>

#include "js/vm.hpp"
#include "network/url/standard_url.hpp"

namespace extensions {

namespace {

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

bool HostMatchesDomain(std::string_view host, std::string_view domain) {
  std::string h = ToLowerAscii(host);
  std::string d = ToLowerAscii(domain);
  if (h == d) return true;
  if (h.size() > d.size() && h[h.size() - d.size() - 1] == '.' &&
      h.compare(h.size() - d.size(), d.size(), d) == 0) {
    return true;
  }
  return false;
}

bool WildcardMatch(std::string_view pattern, std::string_view text) {
  size_t pi = 0, ti = 0;
  size_t starIdx = std::string_view::npos;
  size_t matchIdx = 0;
  while (ti < text.size()) {
    if (pi < pattern.size() && pattern[pi] == '^') {
      char c = text[ti];
      bool isSep = !(std::isalnum(static_cast<unsigned char>(c)) ||
                     c == '_' || c == '-' || c == '.' || c == '%');
      if (isSep) {
        ++pi;
        ++ti;
        continue;
      }
    }
    if (pi < pattern.size() && pattern[pi] == text[ti]) {
      ++pi;
      ++ti;
    } else if (pi < pattern.size() && pattern[pi] == '*') {
      starIdx = pi++;
      matchIdx = ti;
    } else if (starIdx != std::string_view::npos) {
      pi = starIdx + 1;
      ti = ++matchIdx;
    } else {
      return false;
    }
  }
  while (pi < pattern.size() && (pattern[pi] == '*' || pattern[pi] == '^')) {
    ++pi;
  }
  return pi == pattern.size();
}

bool MatchesDnrRule(const DnrRule& rule, std::string_view url) {
  auto parsed = network::url::StandardUrl::Parse(url, nullptr);
  std::string host = (parsed.IsValid() && parsed.HasAuthority())
                         ? ToLowerAscii(parsed.Host())
                         : "";

  if (!rule.requestDomains.empty()) {
    bool ok = false;
    for (const auto& d : rule.requestDomains) {
      if (HostMatchesDomain(host, d)) {
        ok = true;
        break;
      }
    }
    if (!ok) return false;
  }
  for (const auto& ex : rule.excludedDomains) {
    if (HostMatchesDomain(host, ex)) return false;
  }

  if (rule.urlFilter.empty()) return true;

  std::string lowUrl = ToLowerAscii(url);
  std::string flt = ToLowerAscii(rule.urlFilter);
  if (flt.rfind("||", 0) == 0) {
    std::string rest = flt.substr(2);
    // Доменный якорь '||' совпадает с хостом/поддоменом + последующим путём
    size_t slash = rest.find_first_of("/^");
    std::string domPart = (slash == std::string::npos) ? rest : rest.substr(0, slash);
    if (!HostMatchesDomain(host, domPart)) return false;
    if (slash == std::string::npos) return true;
    std::string tailPattern = rest.substr(slash);
    if (!tailPattern.empty() && tailPattern[0] == '^') {
      // '^' сразу после домена совпадает с '/' или портом или концом хоста
      std::string pathAndQuery = parsed.IsValid() ? parsed.PathQueryRef() : "";
      if (tailPattern.size() == 1) return true;
      return WildcardMatch(tailPattern.substr(1) + "*", pathAndQuery);
    }
    std::string pathAndQuery = parsed.IsValid() ? parsed.PathQueryRef() : "";
    return WildcardMatch(tailPattern + "*", pathAndQuery);
  }
  if (flt.find('*') != std::string::npos || flt.find('^') != std::string::npos) {
    return WildcardMatch("*" + flt + "*", lowUrl);
  }
  return lowUrl.find(flt) != std::string::npos;
}

int DnrActionOrder(std::string_view type) noexcept {
  if (type == "allow") return 4;
  if (type == "block") return 3;
  if (type == "redirect") return 2;
  if (type == "upgradeScheme") return 1;
  return 0;
}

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

void ParseDnrRuleArray(js::Runtime& rt, js::JsObject* arrObj,
                       std::vector<DnrRule>& out) {
  if (!arrObj || arrObj->kind() != js::ObjectKind::Array) return;
  for (const auto& item : arrObj->elements) {
    if (!item.isObject() || !item.objVal) continue;
    DnrRule r;
    auto idVal = item.objVal->get("id", &rt, item.objVal);
    r.id = idVal.isNumber() ? static_cast<int>(idVal.toNumber()) : 0;
    auto prioVal = item.objVal->get("priority", &rt, item.objVal);
    r.priority = prioVal.isNumber() ? static_cast<int>(prioVal.toNumber()) : 1;

    auto actVal = item.objVal->get("action", &rt, item.objVal);
    if (actVal.isObject() && actVal.objVal) {
      r.actionType = GetStringField(rt, actVal.objVal, "type");
      auto redirVal = actVal.objVal->get("redirect", &rt, actVal.objVal);
      if (redirVal.isObject() && redirVal.objVal) {
        r.redirectUrl = GetStringField(rt, redirVal.objVal, "url");
      }
    }
    auto condVal = item.objVal->get("condition", &rt, item.objVal);
    if (condVal.isObject() && condVal.objVal) {
      r.urlFilter = GetStringField(rt, condVal.objVal, "urlFilter");
      r.requestDomains = GetStringArrayField(rt, condVal.objVal, "requestDomains");
      r.excludedDomains = GetStringArrayField(rt, condVal.objVal, "excludedDomains");
    }
    if (r.id > 0 && !r.actionType.empty()) {
      out.push_back(std::move(r));
    }
  }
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

  // declarative_net_request (MV3 rule_resources + встроенные rules)
  auto dnrVal = root->get("declarative_net_request", &rt, root);
  if (dnrVal.isObject() && dnrVal.objVal) {
    auto rrVal = dnrVal.objVal->get("rule_resources", &rt, dnrVal.objVal);
    if (rrVal.isObject() && rrVal.objVal &&
        rrVal.objVal->kind() == js::ObjectKind::Array) {
      for (const auto& item : rrVal.objVal->elements) {
        if (!item.isObject() || !item.objVal) continue;
        DnrRulesetSpec rs;
        rs.id = GetStringField(rt, item.objVal, "id");
        auto enVal = item.objVal->get("enabled", &rt, item.objVal);
        rs.enabled = enVal.isUndefined() ? true : enVal.toBoolean();
        rs.path = GetStringField(rt, item.objVal, "path");
        if (!rs.path.empty()) m.dnrRulesets.push_back(std::move(rs));
      }
    }
    auto inlineRules = dnrVal.objVal->get("rules", &rt, dnrVal.objVal);
    if (inlineRules.isObject() && inlineRules.objVal) {
      ParseDnrRuleArray(rt, inlineRules.objVal, m.dnrRules);
    }
  }

  return m;
}

std::vector<DnrRule> ParseDnrRulesJson(std::string_view rulesJson) {
  std::vector<DnrRule> out;
  js::Runtime rt;
  try {
    js::Value rootVal = js::JsonParse(rt, rulesJson);
    if (rootVal.isObject() && rootVal.objVal) {
      ParseDnrRuleArray(rt, rootVal.objVal, out);
    }
  } catch (...) {
  }
  return out;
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

  // Загружаем статические DNR-правила из указанных rule_resources файлов
  for (const auto& rs : parsed->dnrRulesets) {
    if (!rs.enabled) continue;
    auto fit = files.find(rs.path);
    if (fit != files.end() && !fit->second.empty()) {
      auto rules = ParseDnrRulesJson(fit->second);
      parsed->dnrRules.insert(parsed->dnrRules.end(),
                              std::make_move_iterator(rules.begin()),
                              std::make_move_iterator(rules.end()));
    }
  }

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

bool ExtensionManager::addDnrRule(std::string_view extId, DnrRule rule) {
  auto* ext = find(extId);
  if (!ext || !ext->enabled || rule.id <= 0 || rule.actionType.empty()) return false;
  if (!hasPermission(extId, "declarativeNetRequest") &&
      !hasPermission(extId, "declarativeNetRequestWithHostAccess")) {
    return false;
  }
  removeDnrRule(extId, rule.id);
  ext->dynamicDnrRules.push_back(std::move(rule));
  return true;
}

bool ExtensionManager::removeDnrRule(std::string_view extId, int ruleId) {
  auto* ext = find(extId);
  if (!ext) return false;
  auto before = ext->dynamicDnrRules.size();
  ext->dynamicDnrRules.erase(
      std::remove_if(ext->dynamicDnrRules.begin(), ext->dynamicDnrRules.end(),
                     [ruleId](const DnrRule& r) { return r.id == ruleId; }),
      ext->dynamicDnrRules.end());
  return ext->dynamicDnrRules.size() != before;
}

std::vector<DnrRule> ExtensionManager::getDnrRules(std::string_view extId) const {
  std::vector<DnrRule> out;
  const auto* ext = find(extId);
  if (!ext) return out;
  out.insert(out.end(), ext->manifest.dnrRules.begin(), ext->manifest.dnrRules.end());
  out.insert(out.end(), ext->dynamicDnrRules.begin(), ext->dynamicDnrRules.end());
  return out;
}

WebRequestDecision ExtensionManager::evaluateWebRequest(std::string_view url) const {
  // 1. Оценка MV3 declarativeNetRequest правил по убыванию priority (и allow > block > redirect)
  struct Candidate {
    std::string extId;
    const DnrRule* rule;
  };
  std::vector<Candidate> matched;
  for (const auto& [extId, ext] : mExtensions) {
    if (!ext->enabled) continue;
    if (!hasPermission(extId, "declarativeNetRequest") &&
        !hasPermission(extId, "declarativeNetRequestWithHostAccess")) {
      continue;
    }
    for (const auto& r : ext->manifest.dnrRules) {
      if (MatchesDnrRule(r, url)) matched.push_back({extId, &r});
    }
    for (const auto& r : ext->dynamicDnrRules) {
      if (MatchesDnrRule(r, url)) matched.push_back({extId, &r});
    }
  }
  std::stable_sort(matched.begin(), matched.end(),
                   [](const Candidate& a, const Candidate& b) {
                     if (a.rule->priority != b.rule->priority) {
                       return a.rule->priority > b.rule->priority;
                     }
                     return DnrActionOrder(a.rule->actionType) >
                            DnrActionOrder(b.rule->actionType);
                   });
  for (const auto& cand : matched) {
    const std::string& act = cand.rule->actionType;
    if (act == "allow") {
      // Правило allow с максимальным приоритетом разрешает запрос без блокировки
      return {false, "", cand.extId};
    }
    if (act == "block") {
      return {true, "", cand.extId};
    }
    if (act == "redirect" && !cand.rule->redirectUrl.empty()) {
      return {false, cand.rule->redirectUrl, cand.extId};
    }
    if (act == "upgradeScheme" && url.rfind("http://", 0) == 0) {
      return {false, "https://" + std::string(url.substr(7)), cand.extId};
    }
  }

  // 2. Императивные обработчики webRequest.onBeforeRequest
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

void ExtensionManager::InstallExtensionJsApi(chrome::BrowserTab& tab,
                                             const LoadedExtension& ext) {
  auto& rt = tab.ensureJsRuntime();
  std::string extId = ext.manifest.id;
  std::string extName = ext.manifest.name;
  std::string extVer = ext.manifest.version;
  int mv = ext.manifest.manifestVersion;

  auto* apiObj = rt.newObject();

  // browser.runtime
  auto* runtimeObj = rt.newObject();
  runtimeObj->defineData("id", js::Value::String(extId));
  runtimeObj->defineData("getManifest", js::Value::Object(rt.newNativeFunction(
      "getManifest", [extName, extVer, mv](js::Runtime& r, js::Value, const std::vector<js::Value>&) {
        auto* m = r.newObject();
        m->defineData("name", js::Value::String(extName));
        m->defineData("version", js::Value::String(extVer));
        m->defineData("manifest_version", js::Value::Number(mv));
        return js::Value::Object(m);
      })));
  runtimeObj->defineData("sendMessage", js::Value::Object(rt.newNativeFunction(
      "sendMessage", [this, extId](js::Runtime& r, js::Value, const std::vector<js::Value>& a) {
        js::JsObject* prom = r.newPromise();
        std::string targetId = extId;
        std::string payloadJson = "null";
        if (a.size() >= 2 && a[0].isString()) {
          targetId = a[0].toString();
          payloadJson = js::JsonStringify(r, a[1], 0);
        } else if (!a.empty()) {
          payloadJson = js::JsonStringify(r, a[0], 0);
        }
        auto reply = sendMessage(targetId, extId, payloadJson);
        if (!reply.has_value()) {
          r.resolvePromise(prom, js::Value::Undefined());
        } else {
          try {
            r.resolvePromise(prom, js::JsonParse(r, *reply));
          } catch (...) {
            r.resolvePromise(prom, js::Value::String(*reply));
          }
        }
        return js::Value::Object(prom);
      })));
  apiObj->defineData("runtime", js::Value::Object(runtimeObj));

  // browser.storage.local
  auto* storageObj = rt.newObject();
  auto* localObj = rt.newObject();
  localObj->defineData("set", js::Value::Object(rt.newNativeFunction(
      "set", [this, extId](js::Runtime& r, js::Value, const std::vector<js::Value>& a) {
        js::JsObject* prom = r.newPromise();
        if (!hasPermission(extId, "storage")) {
          r.rejectPromise(prom, js::Value::Object(r.newError("Error", "Missing storage permission")));
          return js::Value::Object(prom);
        }
        if (!a.empty() && a[0].isObject() && a[0].objVal) {
          for (const auto& k : a[0].objVal->ownEnumerableKeys()) {
            js::Value val = a[0].objVal->get(k, &r, a[0].objVal);
            storageLocalSet(extId, k, js::JsonStringify(r, val, 0));
          }
        }
        r.resolvePromise(prom, js::Value::Undefined());
        return js::Value::Object(prom);
      })));
  localObj->defineData("get", js::Value::Object(rt.newNativeFunction(
      "get", [this, extId](js::Runtime& r, js::Value, const std::vector<js::Value>& a) {
        js::JsObject* prom = r.newPromise();
        if (!hasPermission(extId, "storage")) {
          r.rejectPromise(prom, js::Value::Object(r.newError("Error", "Missing storage permission")));
          return js::Value::Object(prom);
        }
        auto* out = r.newObject();
        auto addKey = [&](const std::string& k) {
          if (auto val = storageLocalGet(extId, k)) {
            try {
              out->defineData(k, js::JsonParse(r, *val));
            } catch (...) {
              out->defineData(k, js::Value::String(*val));
            }
          }
        };
        if (a.empty() || a[0].isNullish()) {
          if (const auto* e = find(extId)) {
            for (const auto& [k, _] : e->localStorage) addKey(k);
          }
        } else if (a[0].isString()) {
          addKey(a[0].toString());
        } else if (a[0].isObject() && a[0].objVal &&
                   a[0].objVal->kind() == js::ObjectKind::Array) {
          for (const auto& el : a[0].objVal->elements) addKey(el.toString());
        }
        r.resolvePromise(prom, js::Value::Object(out));
        return js::Value::Object(prom);
      })));
  localObj->defineData("remove", js::Value::Object(rt.newNativeFunction(
      "remove", [this, extId](js::Runtime& r, js::Value, const std::vector<js::Value>& a) {
        js::JsObject* prom = r.newPromise();
        if (!a.empty()) {
          if (a[0].isString()) {
            storageLocalRemove(extId, a[0].toString());
          } else if (a[0].isObject() && a[0].objVal &&
                     a[0].objVal->kind() == js::ObjectKind::Array) {
            for (const auto& el : a[0].objVal->elements) {
              storageLocalRemove(extId, el.toString());
            }
          }
        }
        r.resolvePromise(prom, js::Value::Undefined());
        return js::Value::Object(prom);
      })));
  storageObj->defineData("local", js::Value::Object(localObj));
  apiObj->defineData("storage", js::Value::Object(storageObj));

  // browser.tabs.query
  auto* tabsObj = rt.newObject();
  tabsObj->defineData("query", js::Value::Object(rt.newNativeFunction(
      "query", [this, &tab](js::Runtime& r, js::Value, const std::vector<js::Value>& a) {
        js::JsObject* prom = r.newPromise();
        bool filterActive = false;
        bool wantActive = false;
        if (!a.empty() && a[0].isObject() && a[0].objVal) {
          auto av = a[0].objVal->get("active", &r, a[0].objVal);
          if (av.isBool()) {
            filterActive = true;
            wantActive = av.boolVal;
          }
        }
        std::vector<js::Value> items;
        auto pushTab = [&](const chrome::BrowserTab& t, bool isActive) {
          if (filterActive && isActive != wantActive) return;
          auto* o = r.newObject();
          o->defineData("id", js::Value::Number(static_cast<double>(t.id())));
          o->defineData("url", js::Value::String(t.url()));
          o->defineData("title", js::Value::String(t.title()));
          o->defineData("active", js::Value::Bool(isActive));
          o->defineData("incognito", js::Value::Bool(t.isPrivate()));
          o->defineData("cookieStoreId", js::Value::String(t.originAttributes().cookieStoreId()));
          items.push_back(js::Value::Object(o));
        };
        if (mEngine) {
          const auto* act = mEngine->activeTab();
          for (const auto& t : mEngine->tabs()) {
            pushTab(*t, t.get() == act);
          }
        } else {
          pushTab(tab, true);
        }
        r.resolvePromise(prom, js::Value::Object(r.newArray(std::move(items))));
        return js::Value::Object(prom);
      })));
  apiObj->defineData("tabs", js::Value::Object(tabsObj));

  // browser.declarativeNetRequest.getDynamicRules
  auto* dnrObj = rt.newObject();
  dnrObj->defineData("getDynamicRules", js::Value::Object(rt.newNativeFunction(
      "getDynamicRules", [this, extId](js::Runtime& r, js::Value, const std::vector<js::Value>&) {
        js::JsObject* prom = r.newPromise();
        std::vector<js::Value> items;
        for (const auto& rule : getDnrRules(extId)) {
          auto* o = r.newObject();
          o->defineData("id", js::Value::Number(rule.id));
          o->defineData("priority", js::Value::Number(rule.priority));
          o->defineData("actionType", js::Value::String(rule.actionType));
          o->defineData("urlFilter", js::Value::String(rule.urlFilter));
          items.push_back(js::Value::Object(o));
        }
        r.resolvePromise(prom, js::Value::Object(r.newArray(std::move(items))));
        return js::Value::Object(prom);
      })));
  apiObj->defineData("declarativeNetRequest", js::Value::Object(dnrObj));

  rt.globalObject()->defineData("browser", js::Value::Object(apiObj));
  rt.globalEnv()->define("browser", js::Value::Object(apiObj), false, true);
  rt.globalObject()->defineData("chrome", js::Value::Object(apiObj));
  rt.globalEnv()->define("chrome", js::Value::Object(apiObj), false, true);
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
      if (!cs.jsFiles.empty()) {
        InstallExtensionJsApi(tab, *ext);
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
  mEngine = &engine;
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

bool ExtensionManager::storageLocalRemove(std::string_view extId,
                                          std::string_view key) {
  auto* ext = find(extId);
  if (!ext || !ext->enabled || !hasPermission(extId, "storage")) return false;
  return ext->localStorage.erase(std::string(key)) > 0;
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
