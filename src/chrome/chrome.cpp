/* MPL 2.0 - chrome/chrome
 *
 * Реализация PlacesDatabase, TrackingProtection, BrowserTab, BrowserEngine,
 * встроенных страниц about:*, SessionStore и BrowserChromeWindow.
 */
#include "chrome/chrome.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>

#include "platform/io/path_utils.hpp"
#include "webrender/image_decoder.hpp"

namespace chrome {

namespace {

int64_t NowEpochSec() {
  return static_cast<int64_t>(std::time(nullptr));
}

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string ExtractHost(std::string_view url) {
  auto parsed = network::url::StandardUrl::Parse(url, nullptr);
  if (parsed.IsValid() && parsed.HasAuthority()) {
    return parsed.Host();
  }
  return "";
}

std::string ExtractPath(std::string_view url) {
  auto parsed = network::url::StandardUrl::Parse(url, nullptr);
  if (parsed.IsValid() && !parsed.IsOpaque()) {
    std::string fp = parsed.FilePath();
    return fp.empty() ? "/" : fp;
  }
  return "/";
}

bool IsImageMime(std::string_view mime) noexcept {
  return mime.rfind("image/", 0) == 0;
}

bool IsPlainTextMime(std::string_view mime) noexcept {
  return mime == "text/plain" || mime == "application/json" ||
         mime == "text/css" || mime == "text/javascript" ||
         mime == "application/javascript" || mime == "application/xml" ||
         mime == "text/xml";
}

std::string ReadFileToString(const std::string& path) {
  std::ifstream ifs(path, std::ios::binary);
  if (!ifs) return "";
  std::ostringstream oss;
  oss << ifs.rdbuf();
  return oss.str();
}

}  // namespace

//-----------------------------------------------------------------------------
// PlacesDatabase
//-----------------------------------------------------------------------------

uint64_t PlacesDatabase::addBookmark(std::string title, std::string url,
                                     std::string folder,
                                     std::vector<std::string> tags) {
  uint64_t id = mNextBookmarkId++;
  mBookmarks.push_back({id, std::move(title), std::move(url), std::move(folder),
                        std::move(tags), NowEpochSec()});
  return id;
}

bool PlacesDatabase::removeBookmark(uint64_t id) {
  auto before = mBookmarks.size();
  mBookmarks.erase(
      std::remove_if(mBookmarks.begin(), mBookmarks.end(),
                     [id](const BookmarkEntry& b) { return b.id == id; }),
      mBookmarks.end());
  return mBookmarks.size() != before;
}

std::vector<BookmarkEntry> PlacesDatabase::bookmarksInFolder(
    std::string_view folder) const {
  std::vector<BookmarkEntry> out;
  for (const auto& b : mBookmarks) {
    if (b.folder == folder) out.push_back(b);
  }
  return out;
}

void PlacesDatabase::recordVisit(std::string_view url, std::string_view title,
                                 int64_t nowSec, bool typed) {
  if (url.empty()) return;
  if (nowSec == 0) nowSec = NowEpochSec();
  auto& e = mHistory[std::string(url)];
  e.url.assign(url);
  if (!title.empty()) e.title.assign(title);
  ++e.visitCount;
  e.lastVisitSec = nowSec;
  // Алгоритм frecency Firefox: вес типа визита * базовый бонус давности
  double bonus = typed ? 200.0 : 100.0;
  e.frecency = e.frecency * 0.9 + bonus;
}

std::vector<HistoryEntry> PlacesDatabase::topSites(size_t limit) const {
  std::vector<HistoryEntry> all;
  all.reserve(mHistory.size());
  for (const auto& [_, e] : mHistory) all.push_back(e);
  std::sort(all.begin(), all.end(),
            [](const HistoryEntry& a, const HistoryEntry& b) {
              return a.frecency > b.frecency;
            });
  if (all.size() > limit) all.resize(limit);
  return all;
}

std::vector<UrlbarSuggestion> PlacesDatabase::autocomplete(
    std::string_view query, size_t limit) const {
  std::string q = ToLowerAscii(query);
  std::vector<UrlbarSuggestion> out;

  for (const auto& b : mBookmarks) {
    if (q.empty() || ToLowerAscii(b.url).find(q) != std::string::npos ||
        ToLowerAscii(b.title).find(q) != std::string::npos) {
      out.push_back({b.url, b.title, "bookmark", 300.0});
    }
  }
  for (const auto& [_, h] : mHistory) {
    if (q.empty() || ToLowerAscii(h.url).find(q) != std::string::npos ||
        ToLowerAscii(h.title).find(q) != std::string::npos) {
      out.push_back({h.url, h.title, "history", h.frecency});
    }
  }
  for (const char* about : {"about:home", "about:version", "about:networking",
                            "about:config", "about:memory", "about:blank",
                            "about:privatebrowsing"}) {
    std::string a(about);
    if (!q.empty() && a.find(q) != std::string::npos) {
      out.push_back({a, "Internal Page " + a, "about", 150.0});
    }
  }

  std::sort(out.begin(), out.end(),
            [](const UrlbarSuggestion& a, const UrlbarSuggestion& b) {
              return a.score > b.score;
            });
  if (out.size() > limit) out.resize(limit);
  return out;
}

std::string PlacesDatabase::saveJson() const {
  js::Runtime rt;
  js::JsObject* root = rt.newObject();
  root->defineData("version", js::Value::Number(1));
  root->defineData("nextBookmarkId", js::Value::Number(static_cast<double>(mNextBookmarkId)));

  std::vector<js::Value> bmVals;
  bmVals.reserve(mBookmarks.size());
  for (const auto& b : mBookmarks) {
    js::JsObject* o = rt.newObject();
    o->defineData("id", js::Value::Number(static_cast<double>(b.id)));
    o->defineData("title", js::Value::String(b.title));
    o->defineData("url", js::Value::String(b.url));
    o->defineData("folder", js::Value::String(b.folder));
    o->defineData("createdAtSec", js::Value::Number(static_cast<double>(b.createdAtSec)));
    std::vector<js::Value> tagVals;
    for (const auto& t : b.tags) tagVals.push_back(js::Value::String(t));
    o->defineData("tags", js::Value::Object(rt.newArray(std::move(tagVals))));
    bmVals.push_back(js::Value::Object(o));
  }
  root->defineData("bookmarks", js::Value::Object(rt.newArray(std::move(bmVals))));

  std::vector<js::Value> histVals;
  histVals.reserve(mHistory.size());
  for (const auto& [_, h] : mHistory) {
    js::JsObject* o = rt.newObject();
    o->defineData("url", js::Value::String(h.url));
    o->defineData("title", js::Value::String(h.title));
    o->defineData("visitCount", js::Value::Number(static_cast<double>(h.visitCount)));
    o->defineData("lastVisitSec", js::Value::Number(static_cast<double>(h.lastVisitSec)));
    o->defineData("frecency", js::Value::Number(h.frecency));
    histVals.push_back(js::Value::Object(o));
  }
  root->defineData("history", js::Value::Object(rt.newArray(std::move(histVals))));
  return js::JsonStringify(rt, js::Value::Object(root), 2);
}

bool PlacesDatabase::loadJson(std::string_view json) {
  js::Runtime rt;
  try {
    js::Value rootVal = js::JsonParse(rt, json);
    if (!rootVal.isObject() || !rootVal.objVal) return false;

    mBookmarks.clear();
    mHistory.clear();
    uint64_t maxId = 0;

    js::Value bmArr = rootVal.objVal->get("bookmarks", &rt, rootVal.objVal);
    if (bmArr.isObject() && bmArr.objVal &&
        bmArr.objVal->kind() == js::ObjectKind::Array) {
      for (const auto& bv : bmArr.objVal->elements) {
        if (!bv.isObject() || !bv.objVal) continue;
        BookmarkEntry b;
        b.id = static_cast<uint64_t>(std::max(0.0, bv.objVal->get("id", &rt, bv.objVal).toNumber()));
        if (b.id == 0) b.id = ++maxId;
        if (b.id > maxId) maxId = b.id;
        b.title = bv.objVal->get("title", &rt, bv.objVal).toString();
        b.url = bv.objVal->get("url", &rt, bv.objVal).toString();
        b.folder = bv.objVal->get("folder", &rt, bv.objVal).toString();
        b.createdAtSec = static_cast<int64_t>(bv.objVal->get("createdAtSec", &rt, bv.objVal).toNumber());
        js::Value tagsVal = bv.objVal->get("tags", &rt, bv.objVal);
        if (tagsVal.isObject() && tagsVal.objVal &&
            tagsVal.objVal->kind() == js::ObjectKind::Array) {
          for (const auto& tv : tagsVal.objVal->elements) {
            b.tags.push_back(tv.toString());
          }
        }
        if (!b.url.empty()) mBookmarks.push_back(std::move(b));
      }
    }

    js::Value nextIdVal = rootVal.objVal->get("nextBookmarkId", &rt, rootVal.objVal);
    uint64_t savedNext = nextIdVal.isNumber() ? static_cast<uint64_t>(std::max(1.0, nextIdVal.numVal)) : 1ULL;
    mNextBookmarkId = std::max(savedNext, maxId + 1);

    js::Value histArr = rootVal.objVal->get("history", &rt, rootVal.objVal);
    if (histArr.isObject() && histArr.objVal &&
        histArr.objVal->kind() == js::ObjectKind::Array) {
      for (const auto& hv : histArr.objVal->elements) {
        if (!hv.isObject() || !hv.objVal) continue;
        HistoryEntry h;
        h.url = hv.objVal->get("url", &rt, hv.objVal).toString();
        if (h.url.empty()) continue;
        h.title = hv.objVal->get("title", &rt, hv.objVal).toString();
        h.visitCount = hv.objVal->get("visitCount", &rt, hv.objVal).toUint32();
        h.lastVisitSec = static_cast<int64_t>(hv.objVal->get("lastVisitSec", &rt, hv.objVal).toNumber());
        h.frecency = hv.objVal->get("frecency", &rt, hv.objVal).toNumber();
        mHistory[h.url] = std::move(h);
      }
    }
    return true;
  } catch (...) {
    return false;
  }
}

//-----------------------------------------------------------------------------
// DownloadManager
//-----------------------------------------------------------------------------

DownloadItem DownloadManager::download(
    std::string_view rawUrl, const std::string& targetPath,
    network::http::HttpClient& client,
    network::cookie::CookieService& cookies,
    const TrackingProtection* tracking,
    const security::safebrowsing::UrlClassifierService* safeBrowsing) {
  DownloadItem item;
  item.id = mNextId++;
  item.url.assign(rawUrl);
  item.finalUrl = item.url;
  item.targetPath = targetPath;

  if (safeBrowsing) {
    auto sb = safeBrowsing->classify(rawUrl);
    if (sb.matched) {
      item.state = DownloadState::Cancelled;
      item.error = "Blocked by Safe Browsing (" + sb.listName + ")";
      mItems.push_back(item);
      return item;
    }
  }

  if (tracking && tracking->shouldBlock(rawUrl)) {
    item.state = DownloadState::Cancelled;
    item.error = "Blocked by Tracking Protection";
    mItems.push_back(item);
    return item;
  }

  std::string payload;
  if (rawUrl.rfind("data:", 0) == 0) {
    network::url::DataUrlResult parsed;
    if (!network::url::ParseDataUrl(rawUrl, parsed)) {
      item.state = DownloadState::Failed;
      item.error = "Malformed data: URL";
      mItems.push_back(item);
      return item;
    }
    payload.assign(reinterpret_cast<const char*>(parsed.payload.data()),
                   parsed.payload.size());
    item.httpStatus = 200;
    item.mimeType = parsed.mediaType.empty() ? "application/octet-stream" : parsed.mediaType;
  } else if (rawUrl.rfind("file://", 0) == 0) {
    std::string srcPath(rawUrl.substr(7));
    if (!platform::ReadFileToString(srcPath, payload)) {
      item.state = DownloadState::Failed;
      item.error = "Unable to read source file: " + srcPath;
      mItems.push_back(item);
      return item;
    }
    item.httpStatus = 200;
    item.mimeType = network::mime::SniffMimeType(
        payload, network::mime::GuessMimeTypeFromExtension(srcPath));
  } else if (rawUrl.rfind("http://", 0) == 0 || rawUrl.rfind("https://", 0) == 0) {
    int64_t nowSec = NowEpochSec();
    bool isHttps = rawUrl.rfind("https://", 0) == 0;
    std::string host = ExtractHost(rawUrl);
    std::string path = ExtractPath(rawUrl);
    std::vector<std::pair<std::string, std::string>> extraHeaders;
    std::string cookieHdr =
        cookies.GetCookieHeader(host, path, isHttps, true, true, nowSec, true);
    if (!cookieHdr.empty()) {
      extraHeaders.emplace_back("Cookie", cookieHdr);
    }
    auto resp = client.Get(rawUrl, extraHeaders);
    item.httpStatus = resp.statusCode;
    if (!resp.finalUrl.empty()) item.finalUrl = resp.finalUrl;
    if (!resp.ok || resp.statusCode >= 400) {
      item.state = DownloadState::Failed;
      item.error = resp.error.empty()
                       ? ("HTTP status " + std::to_string(resp.statusCode))
                       : resp.error;
      mItems.push_back(item);
      return item;
    }
    for (const auto& entry : resp.headers.Entries()) {
      if (ToLowerAscii(entry.header.str()) == "set-cookie") {
        std::istringstream iss(entry.value);
        std::string line;
        while (std::getline(iss, line)) {
          if (!line.empty()) {
            cookies.SetCookieFromHeader(host, path, isHttps, line, nowSec);
          }
        }
      }
    }
    payload = std::move(resp.body);
    std::string hintMime = resp.head.ContentType();
    item.mimeType = hintMime.empty()
                        ? network::mime::SniffMimeType(payload, "")
                        : ToLowerAscii(hintMime);
  } else {
    item.state = DownloadState::Failed;
    item.error = "Unsupported download URL scheme";
    mItems.push_back(item);
    return item;
  }

  if (!platform::WriteFileAtomic(targetPath, payload)) {
    item.state = DownloadState::Failed;
    item.error = "Failed to write target file: " + targetPath;
    mItems.push_back(item);
    return item;
  }

  item.bytesReceived = payload.size();
  item.state = DownloadState::Completed;
  mItems.push_back(item);
  return item;
}

std::optional<DownloadItem> DownloadManager::findById(uint64_t id) const {
  for (const auto& it : mItems) {
    if (it.id == id) return it;
  }
  return std::nullopt;
}

bool DownloadManager::removeDownload(uint64_t id) {
  auto before = mItems.size();
  mItems.erase(
      std::remove_if(mItems.begin(), mItems.end(),
                     [id](const DownloadItem& d) { return d.id == id; }),
      mItems.end());
  return mItems.size() != before;
}

void DownloadManager::clearCompleted() {
  mItems.erase(
      std::remove_if(mItems.begin(), mItems.end(),
                     [](const DownloadItem& d) {
                       return d.state == DownloadState::Completed;
                     }),
      mItems.end());
}

//-----------------------------------------------------------------------------
// TrackingProtection & PermissionManager
//-----------------------------------------------------------------------------

TrackingProtection::TrackingProtection() {
  mBlocklist = {
      "doubleclick.net",
      "google-analytics.com",
      "googletagmanager.com",
      "adservice.google.com",
      "connect.facebook.net",
      "mc.yandex.ru",
      "coinhive.com",
      "tracker.example",
  };
}

void TrackingProtection::addBlockedDomain(std::string domain) {
  mBlocklist.push_back(ToLowerAscii(domain));
}

bool TrackingProtection::shouldBlock(std::string_view url,
                                     std::string_view firstPartyHost) const {
  if (!enabled) return false;
  std::string host = ExtractHost(url);
  if (host.empty()) return false;
  if (!firstPartyHost.empty() && host == ToLowerAscii(firstPartyHost)) {
    return false;
  }
  for (const auto& blk : mBlocklist) {
    if (host == blk ||
        (host.size() > blk.size() &&
         host[host.size() - blk.size() - 1] == '.' &&
         host.compare(host.size() - blk.size(), blk.size(), blk) == 0)) {
      ++mBlockedCount;
      return true;
    }
  }
  return false;
}

void PermissionManager::set(std::string_view origin, std::string_view permission,
                            PermissionState state) {
  mPerms[std::string(origin) + "|" + std::string(permission)] = state;
}

PermissionState PermissionManager::get(std::string_view origin,
                                       std::string_view permission) const {
  auto it = mPerms.find(std::string(origin) + "|" + std::string(permission));
  return it != mPerms.end() ? it->second : PermissionState::Prompt;
}

std::string PermissionManager::toW3cStateString(PermissionState state) {
  switch (state) {
    case PermissionState::Allow: return "granted";
    case PermissionState::Deny: return "denied";
    case PermissionState::Prompt: return "prompt";
  }
  return "prompt";
}

std::string PermissionManager::saveJson() const {
  js::Runtime rt;
  js::JsObject* root = rt.newObject();
  root->defineData("version", js::Value::Number(1));
  std::vector<js::Value> items;
  items.reserve(mPerms.size());
  for (const auto& [k, st] : mPerms) {
    auto sep = k.find('|');
    if (sep == std::string::npos) continue;
    js::JsObject* o = rt.newObject();
    o->defineData("origin", js::Value::String(k.substr(0, sep)));
    o->defineData("permission", js::Value::String(k.substr(sep + 1)));
    o->defineData("state", js::Value::String(toW3cStateString(st)));
    items.push_back(js::Value::Object(o));
  }
  root->defineData("permissions", js::Value::Object(rt.newArray(std::move(items))));
  return js::JsonStringify(rt, js::Value::Object(root), 2);
}

bool PermissionManager::loadJson(std::string_view json) {
  js::Runtime rt;
  try {
    js::Value rootVal = js::JsonParse(rt, json);
    if (!rootVal.isObject() || !rootVal.objVal) return false;
    js::Value arr = rootVal.objVal->get("permissions", &rt, rootVal.objVal);
    if (!arr.isObject() || !arr.objVal || arr.objVal->kind() != js::ObjectKind::Array) {
      return false;
    }
    mPerms.clear();
    for (const auto& ev : arr.objVal->elements) {
      if (!ev.isObject() || !ev.objVal) continue;
      std::string origin = ev.objVal->get("origin", &rt, ev.objVal).toString();
      std::string perm = ev.objVal->get("permission", &rt, ev.objVal).toString();
      std::string stStr = ToLowerAscii(ev.objVal->get("state", &rt, ev.objVal).toString());
      if (origin.empty() || perm.empty()) continue;
      PermissionState st = PermissionState::Prompt;
      if (stStr == "granted" || stStr == "allow") st = PermissionState::Allow;
      else if (stStr == "denied" || stStr == "deny") st = PermissionState::Deny;
      set(origin, perm, st);
    }
    return true;
  } catch (...) {
    return false;
  }
}

//-----------------------------------------------------------------------------
// OriginAttributes (Containers, Private Browsing, dFPI)
//-----------------------------------------------------------------------------

std::string OriginAttributes::suffix() const {
  std::vector<std::string> parts;
  if (userContextId != kContainerDefault) {
    parts.push_back("userContextId=" + std::to_string(userContextId));
  }
  if (privateBrowsingId != 0) {
    parts.push_back("privateBrowsingId=" + std::to_string(privateBrowsingId));
  }
  if (!partitionKey.empty()) {
    parts.push_back("partitionKey=" + partitionKey);
  }
  if (parts.empty()) return "";
  std::string out = "^";
  for (size_t i = 0; i < parts.size(); ++i) {
    if (i > 0) out.push_back('&');
    out += parts[i];
  }
  return out;
}

std::string OriginAttributes::cookieStoreId() const {
  if (isPrivate()) return "firefox-private";
  if (userContextId == kContainerDefault) return "firefox-default";
  return "firefox-container-" + std::to_string(userContextId);
}

//-----------------------------------------------------------------------------
// BrowserTab
//-----------------------------------------------------------------------------

BrowserTab::BrowserTab(uint64_t id, int width, int height,
                       OriginAttributes originAttrs)
    : mId(id),
      mWidth(std::max(1, width)),
      mHeight(std::max(1, height)),
      mOriginAttrs(std::move(originAttrs)),
      mCompositor(mWidth, mHeight) {
  mWindow.innerWidth = mWidth;
  mWindow.innerHeight = mHeight;
}

void BrowserTab::resize(int width, int height) {
  mWidth = std::max(1, width);
  mHeight = std::max(1, height);
  mWindow.innerWidth = mWidth;
  mWindow.innerHeight = mHeight;
  mCompositor.resize(mWidth, mHeight);
  updateAndRender();
}

void BrowserTab::setFetchHandler(js::FetchHandler handler) {
  mFetchHandler = std::move(handler);
  if (mDomBridge) {
    mDomBridge->setFetchHandler(mFetchHandler);
  }
}

void BrowserTab::setPermissionQueryHandler(js::PermissionQueryFn handler) {
  mPermissionQueryHandler = std::move(handler);
  if (mDomBridge) {
    mDomBridge->setPermissionQueryHandler(mPermissionQueryHandler);
  }
}

void BrowserTab::loadHtml(std::string_view html, std::string_view url,
                          const std::vector<std::string>& extraCss,
                          bool executeScripts,
                          const std::vector<std::string>& cspHeaders,
                          const std::vector<std::string>& cspReportOnlyHeaders,
                          security::ReferrerPolicy headerReferrerPolicy) {
  auto doc = dom::ParseHtmlDocument(html, url);
  doc->externalStylesheets = extraCss;
  mWindow.consoleLogs.clear();
  mWindow.setDocument(std::move(doc));

  // Инициализация Referrer-Policy (HTTP-заголовок, затем <meta name="referrer">, затем Firefox default)
  mReferrerPolicy =
      (headerReferrerPolicy != security::ReferrerPolicy::Empty)
          ? headerReferrerPolicy
          : security::ReferrerPolicy::StrictOriginWhenCrossOrigin;

  // Инициализация CSP Level 3 из HTTP-заголовков и <meta http-equiv="Content-Security-Policy">
  mCsp = security::csp::CspContext(security::Origin::fromUrl(url), std::string(url));
  for (const auto& hdr : cspHeaders) mCsp.appendPolicyHeader(hdr, false);
  for (const auto& hdr : cspReportOnlyHeaders) mCsp.appendPolicyHeader(hdr, true);
  for (dom::Element* meta : mWindow.document().getElementsByTagName("meta")) {
    if (ToLowerAscii(meta->getAttribute("http-equiv")) == "content-security-policy") {
      std::string content = meta->getAttribute("content");
      if (!content.empty()) mCsp.appendPolicyHeader(content, false);
    }
    if (ToLowerAscii(meta->getAttribute("name")) == "referrer") {
      auto mp = security::ParseReferrerPolicyToken(meta->getAttribute("content"), true);
      if (mp != security::ReferrerPolicy::Empty) {
        mReferrerPolicy = mp;
      }
    }
  }

  mJsRuntime = std::make_unique<js::Runtime>();
  mDomBridge = std::make_unique<js::DomBridge>(*mJsRuntime, mWindow);
  mDomBridge->setCrossOriginIsolated(mIsolation.isCrossOriginIsolated());
  mDomBridge->setPermissionsPolicy(mPermissionsPolicy);
  if (mFetchHandler) {
    mDomBridge->setFetchHandler(mFetchHandler);
  }
  if (mPermissionQueryHandler) {
    mDomBridge->setPermissionQueryHandler(mPermissionQueryHandler);
  }
  mDomBridge->setLayoutRectQuery([this](const dom::Element* el) -> std::optional<std::array<float, 4>> {
    if (!el) return std::nullopt;
    const auto* box = mPresShell.findBoxForElement(el);
    if (!box) {
      updateAndRender();
      box = mPresShell.findBoxForElement(el);
    }
    if (!box) return std::nullopt;
    auto bb = box->borderBox();
    return std::array<float, 4>{bb.x, bb.y, bb.width, bb.height};
  });
  mDomBridge->setPngEncoder([](int w, int h, const std::vector<uint8_t>& rgba) -> std::vector<uint8_t> {
    size_t need = static_cast<size_t>(std::max(0, w)) * static_cast<size_t>(std::max(0, h)) * 4;
    if (w <= 0 || h <= 0 || rgba.size() < need) {
      return {};
    }
    webrender::swgl::Framebuffer fb(w, h);
    std::memcpy(fb.data(), rgba.data(), need);
    return webrender::swgl::EncodePng(fb);
  });
  if (executeScripts) {
    if (!mCsp.hasPolicies()) {
      mDomBridge->executeDocumentScripts(true);
    } else {
      // Выполняем только те встроенные <script>, которые разрешены CSP (nonce / hash / unsafe-inline)
      for (dom::Element* sc : mWindow.document().getElementsByTagName("script")) {
        if (sc->hasAttribute("src")) continue;
        std::string scType = ToLowerAscii(sc->getAttribute("type"));
        if (scType == "importmap" || scType == "application/json") continue;
        std::string code = sc->textContent();
        std::string nonce = sc->getAttribute("nonce");
        if (mCsp.allowsInline(security::ResourceType::Script, code, nonce)) {
          if (scType == "module") {
            mDomBridge->EvaluateEsModule(code, url);
          } else {
            mJsRuntime->evaluate(code);
          }
        }
      }
      mJsRuntime->runAllTimers();
      mJsRuntime->drainMicrotasks();
    }
  }
  // Декодируем встроенные изображения <img src="data:..."> (с проверкой CSP img-src)
  for (dom::Element* img : mWindow.document().getElementsByTagName("img")) {
    std::string src = img->getAttribute("src");
    if (src.rfind("data:", 0) == 0) {
      if (mCsp.hasPolicies() &&
          !mCsp.allowsLoad(security::ResourceType::Image, src)) {
        continue;
      }
      if (auto decoded = webrender::image::DecodeDataUri(src);
          decoded && decoded->valid()) {
        img->decodedImageWidth = decoded->width;
        img->decodedImageHeight = decoded->height;
        img->decodedImageRgba = std::move(decoded->rgba);
      }
    }
  }
  mCompositor.apz().scrollTo(0.0f, 0.0f);
  updateAndRender();
}

compositor::CompositeResult BrowserTab::updateAndRender() {
  style::stylesheets::MediaEvaluationContext mctx;
  mctx.viewport_width = static_cast<float>(mWidth);
  mctx.viewport_height = static_cast<float>(mHeight);
  mStylist.set_media_context(mctx);

  mWindow.document().computeStyles(mStylist, true);
  mPresShell.reflow(mWindow.document(), static_cast<float>(mWidth),
                    static_cast<float>(mHeight));
  return mCompositor.compositeFrame(mPresShell, webrender::ColorF::white());
}

js::Runtime& BrowserTab::ensureJsRuntime() {
  if (!mJsRuntime) {
    mJsRuntime = std::make_unique<js::Runtime>();
    mDomBridge = std::make_unique<js::DomBridge>(*mJsRuntime, mWindow);
    if (mFetchHandler) mDomBridge->setFetchHandler(mFetchHandler);
    if (mPermissionQueryHandler) {
      mDomBridge->setPermissionQueryHandler(mPermissionQueryHandler);
    }
    mDomBridge->setLayoutRectQuery([this](const dom::Element* el) -> std::optional<std::array<float, 4>> {
      if (!el) return std::nullopt;
      const auto* box = mPresShell.findBoxForElement(el);
      if (!box) {
        updateAndRender();
        box = mPresShell.findBoxForElement(el);
      }
      if (!box) return std::nullopt;
      auto bb = box->borderBox();
      return std::array<float, 4>{bb.x, bb.y, bb.width, bb.height};
    });
    mDomBridge->setPngEncoder([](int w, int h, const std::vector<uint8_t>& rgba) -> std::vector<uint8_t> {
      size_t need = static_cast<size_t>(std::max(0, w)) * static_cast<size_t>(std::max(0, h)) * 4;
      if (w <= 0 || h <= 0 || rgba.size() < need) return {};
      webrender::swgl::Framebuffer fb(w, h);
      std::memcpy(fb.data(), rgba.data(), need);
      return webrender::swgl::EncodePng(fb);
    });
  }
  return *mJsRuntime;
}

js::EvalResult BrowserTab::evalJs(std::string_view code, bool rerender) {
  auto& rt = ensureJsRuntime();
  auto res = rt.evaluate(code);
  rt.runAllTimers();
  rt.drainMicrotasks();
  if (rerender) updateAndRender();
  return res;
}

std::optional<std::string> BrowserTab::handleClick(float x, float y) {
  dom::Element* hit = mPresShell.hitTest(x, y, mCompositor.apz().scrollOffset());
  if (!hit) {
    if (mWindow.document().setFocusedElement(nullptr)) updateAndRender();
    return std::nullopt;
  }

  mWindow.document().setFocusedElement(hit);
  dom::Event clickEv("click", true, true);
  clickEv.clientX = x;
  clickEv.clientY = y;
  bool notPrevented = hit->dispatchEvent(clickEv);
  updateAndRender();

  if (notPrevented) {
    if (dom::Element* link = hit->closest("a[href]")) {
      std::string href = link->getAttribute("href");
      if (!href.empty()) return href;
    }
  }
  return std::nullopt;
}

bool BrowserTab::handleMouseMove(float x, float y) {
  dom::Element* hit = mPresShell.hitTest(x, y, mCompositor.apz().scrollOffset());
  std::string linkHref;
  for (dom::Node* cur = hit; cur != nullptr; cur = cur->parentNode()) {
    if (cur->nodeType() == dom::NodeType::Element) {
      auto* el = static_cast<dom::Element*>(cur);
      if (el->localName() == "a" && el->hasAttribute("href")) {
        linkHref = el->getAttribute("href");
        break;
      }
    }
  }
  bool linkChanged = (linkHref != mHoveredLinkUrl);
  mHoveredLinkUrl = std::move(linkHref);
  if (mWindow.document().setHoveredElement(hit)) {
    updateAndRender();
    return true;
  }
  return linkChanged;
}

size_t BrowserTab::tickAnimations(float elapsedSeconds) {
  style::stylesheets::MediaEvaluationContext mctx;
  mctx.viewport_width = static_cast<float>(mWidth);
  mctx.viewport_height = static_cast<float>(mHeight);
  mStylist.set_media_context(mctx);

  mWindow.document().computeStyles(mStylist, true);
  size_t animated = 0;
  auto applyRec = [&](auto& self, dom::Node& node,
                      const style::values::computed::ComputedValues* parentStyle) -> void {
    const style::values::computed::ComputedValues* nextParent = parentStyle;
    if (node.nodeType() == dom::NodeType::Element) {
      auto& el = static_cast<dom::Element&>(node);
      if (mStylist.apply_keyframe_animation(elapsedSeconds, el.computedStyle, parentStyle)) {
        ++animated;
      }
      nextParent = &el.computedStyle;
    }
    for (const auto& ch : node.childNodes()) {
      self(self, *ch, nextParent);
    }
  };
  if (auto* root = mWindow.document().documentElement()) {
    applyRec(applyRec, *root, nullptr);
  }
  mPresShell.reflow(mWindow.document(), static_cast<float>(mWidth),
                    static_cast<float>(mHeight));
  mCompositor.compositeFrame(mPresShell, webrender::ColorF::white());
  return animated;
}

size_t BrowserTab::tickTransitions(float elapsedSeconds) {
  size_t transitioned = 0;
  auto applyRec = [&](auto& self, dom::Node& node) -> void {
    if (node.nodeType() == dom::NodeType::Element) {
      auto& el = static_cast<dom::Element&>(node);
      if (el.previousComputedStyle.has_value() &&
          el.computedStyle.transition_duration_s > 0.0f) {
        style::values::computed::ComputedValues interp;
        if (style::Stylist::apply_transition(*el.previousComputedStyle,
                                             el.computedStyle,
                                             elapsedSeconds, interp)) {
          el.computedStyle = std::move(interp);
          ++transitioned;
        }
      }
    }
    for (const auto& ch : node.childNodes()) {
      self(self, *ch);
    }
  };
  if (auto* root = mWindow.document().documentElement()) {
    applyRec(applyRec, *root);
  }
  mPresShell.reflow(mWindow.document(), static_cast<float>(mWidth),
                    static_cast<float>(mHeight));
  mCompositor.compositeFrame(mPresShell, webrender::ColorF::white());
  return transitioned;
}

void BrowserTab::scrollBy(float dx, float dy) {
  mCompositor.apz().scrollBy(dx, dy);
  auto off = mCompositor.apz().scrollOffset();
  mWindow.scrollTo(off.x, off.y);
  mCompositor.compositeFrame(mPresShell, webrender::ColorF::white());
}

size_t BrowserTab::findInPage(std::string_view needle) const {
  if (needle.empty()) return 0;
  // Собираем только видимый текст страницы (аналог Finder.sys.mjs),
  // исключая содержимое <script>, <style>, <noscript>, <template>, <head>
  // и элементов с display: none.
  std::string visible;
  auto collect = [&](auto& self, const dom::Node& node) -> void {
    if (node.nodeType() == dom::NodeType::Text) {
      visible += static_cast<const dom::Text&>(node).data();
      visible.push_back(' ');
      return;
    }
    if (node.nodeType() == dom::NodeType::Element) {
      const auto& el = static_cast<const dom::Element&>(node);
      const std::string& tag = el.localName();
      if (tag == "script" || tag == "style" || tag == "noscript" ||
          tag == "template" || tag == "head" || tag == "title") {
        return;
      }
      if (el.computedStyle.display == style::values::specified::Display::None) {
        return;
      }
    }
    for (const auto& ch : node.childNodes()) {
      self(self, *ch);
    }
  };
  const dom::Element* root = mWindow.document().body();
  if (root) {
    collect(collect, *root);
  } else {
    collect(collect, mWindow.document());
  }

  std::string text = ToLowerAscii(visible);
  std::string q = ToLowerAscii(needle);
  size_t count = 0;
  size_t pos = 0;
  while ((pos = text.find(q, pos)) != std::string::npos) {
    ++count;
    pos += q.size();
  }
  return count;
}

std::string BrowserTab::dumpDom() const {
  return dom::SerializeHtml(mWindow.document(), true);
}

std::string BrowserTab::dumpAccessibilityTreeJson() const {
  auto tree = dom::a11y::BuildAccessibilityTree(mWindow.document());
  return tree ? tree->toJson() : "{}";
}

std::string BrowserTab::inspectBoxModel(std::string_view selector) const {
  auto* doc = const_cast<dom::Document*>(&mWindow.document());
  dom::Element* el = doc->querySelector(selector);
  if (!el) return "{}";
  const auto* box = mPresShell.findBoxForElement(el);
  if (!box) return "{}";
  std::ostringstream oss;
  oss << "{\"tag\":\"" << el->localName()
      << "\",\"x\":" << box->borderBox().x
      << ",\"y\":" << box->borderBox().y
      << ",\"width\":" << box->borderBox().width
      << ",\"height\":" << box->borderBox().height
      << ",\"contentWidth\":" << box->contentBox.width
      << ",\"contentHeight\":" << box->contentBox.height
      << ",\"color\":\"" << box->style.color.to_hex()
      << "\",\"background\":\"" << box->style.background_color.to_hex()
      << "\"}";
  return oss.str();
}

bool BrowserTab::saveScreenshotPng(const std::string& path) const {
  return webrender::swgl::SavePng(mCompositor.frontBuffer(), path);
}

bool BrowserTab::saveScreenshotPpm(const std::string& path) const {
  return webrender::swgl::SavePpm(mCompositor.frontBuffer(), path);
}

size_t BrowserTab::findInPageDetailed(std::string_view needle,
                                      const FindOptions& opts) {
  return mFinder.search(mWindow.document(), needle, opts, &mPresShell);
}

ReaderArticle BrowserTab::extractReaderArticle() const {
  return ReaderModeExtractor::extract(mWindow.document());
}

webrender::pdf::PdfExportResult BrowserTab::exportPdfBytes(
    const webrender::pdf::PdfPageOptions& opts) const {
  webrender::ResourceStore res;
  auto dl = mPresShell.buildDisplayList(res, {0.0f, 0.0f}, 1);
  webrender::pdf::PdfPageOptions effective = opts;
  if (effective.title.empty()) effective.title = title();
  return webrender::pdf::ExportDisplayListToPdf(dl, res, effective);
}

bool BrowserTab::exportPdf(const std::string& path,
                           const webrender::pdf::PdfPageOptions& opts) const {
  webrender::ResourceStore res;
  auto dl = mPresShell.buildDisplayList(res, {0.0f, 0.0f}, 1);
  webrender::pdf::PdfPageOptions effective = opts;
  if (effective.title.empty()) effective.title = title();
  return webrender::pdf::ExportDisplayListToPdfFile(path, dl, res, effective);
}

//-----------------------------------------------------------------------------
// BrowserEngine
//-----------------------------------------------------------------------------

BrowserEngine::BrowserEngine(int viewportW, int viewportH)
    : mViewportW(std::max(1, viewportW)),
      mViewportH(std::max(1, viewportH)),
      mHttpCache(32U * 1024U * 1024U),
      mPrivateHttpCache(16U * 1024U * 1024U) {
  mPrefs["browser.startup.homepage"] = "about:home";
  mPrefs["privacy.trackingprotection.enabled"] = "true";
  mPrefs["network.cookie.cookieBehavior"] = "5";
  mPrefs["gfx.webrender.software"] = "true";
  mPrefs["javascript.enabled"] = "true";
  mPrefs["network.http.http2.enabled"] = "true";
  mPrefs["network.http.http3.enabled"] = "true";
  mPrefs["browser.safebrowsing.phishing.enabled"] = "true";
  mPrefs["browser.safebrowsing.malware.enabled"] = "true";

  mPlaces.addBookmark("Firefox C++ Home", "about:home");
  mPlaces.addBookmark("Engine Version", "about:version");
  mPlaces.addBookmark("Networking Diagnostics", "about:networking");
}

BrowserTab* BrowserEngine::OpenTabWithAttributes(std::string_view initialUrl,
                                                 OriginAttributes originAttrs) {
  auto tab = std::make_unique<BrowserTab>(mNextTabId++, mViewportW, mViewportH,
                                          std::move(originAttrs));
  BrowserTab* raw = tab.get();
  raw->setFetchHandler([this, raw](const js::FetchRequest& req) {
    return HandleJsFetch(*raw, req);
  });
  raw->setPermissionQueryHandler(
      [this](std::string_view origin, std::string_view perm) {
        return PermissionManager::toW3cStateString(mPermissions.get(origin, perm));
      });
  mTabs.push_back(std::move(tab));
  mActiveIdx = mTabs.size() - 1;
  if (!initialUrl.empty()) {
    navigate(initialUrl, raw);
  }
  return raw;
}

BrowserTab* BrowserEngine::openTab(std::string_view initialUrl) {
  return OpenTabWithAttributes(initialUrl, OriginAttributes{});
}

BrowserTab* BrowserEngine::openPrivateTab(std::string_view initialUrl) {
  OriginAttributes oa;
  oa.privateBrowsingId = 1;
  return OpenTabWithAttributes(initialUrl, std::move(oa));
}

BrowserTab* BrowserEngine::openContainerTab(uint32_t userContextId,
                                            std::string_view initialUrl) {
  OriginAttributes oa;
  oa.userContextId = userContextId;
  return OpenTabWithAttributes(initialUrl, std::move(oa));
}

size_t BrowserEngine::privateTabCount() const noexcept {
  size_t cnt = 0;
  for (const auto& t : mTabs) {
    if (t->isPrivate()) ++cnt;
  }
  return cnt;
}

void BrowserEngine::clearPrivateBrowsingData() {
  mPrivateCookies.ClearAll();
  mPrivatePartitionedCookies.clear();
  mPrivateHttpCache.Clear();
}

network::cookie::CookieService& BrowserEngine::cookiesForOriginAttributes(
    const OriginAttributes& oa) {
  if (oa.isPrivate()) return mPrivateCookies;
  if (oa.userContextId == kContainerDefault) return mCookies;
  return mContainerCookies[oa.userContextId];
}

network::cookie::CookieService& BrowserEngine::cookiesForTab(const BrowserTab& tab) {
  return cookiesForOriginAttributes(tab.originAttributes());
}

network::cookie::CookieService& BrowserEngine::thirdPartyPartitionCookies(
    const OriginAttributes& oa, std::string_view topLevelSite) {
  std::string key = oa.suffix() + "|" + ToLowerAscii(topLevelSite);
  if (oa.isPrivate()) {
    return mPrivatePartitionedCookies[key];
  }
  return mPartitionedCookies[key];
}

network::cache::HttpCacheStorage& BrowserEngine::httpCacheForTab(
    const BrowserTab& tab) noexcept {
  return tab.isPrivate() ? mPrivateHttpCache : mHttpCache;
}

bool BrowserEngine::closeTab(uint64_t tabId) {
  for (size_t i = 0; i < mTabs.size(); ++i) {
    if (mTabs[i]->id() == tabId) {
      bool wasPrivate = mTabs[i]->isPrivate();
      mTabs.erase(mTabs.begin() + static_cast<ptrdiff_t>(i));
      if (mActiveIdx >= mTabs.size() && !mTabs.empty()) {
        mActiveIdx = mTabs.size() - 1;
      }
      if (wasPrivate && privateTabCount() == 0) {
        clearPrivateBrowsingData();
      }
      return true;
    }
  }
  return false;
}

bool BrowserEngine::selectTab(uint64_t tabId) {
  for (size_t i = 0; i < mTabs.size(); ++i) {
    if (mTabs[i]->id() == tabId) {
      mActiveIdx = i;
      return true;
    }
  }
  return false;
}

BrowserTab* BrowserEngine::activeTab() noexcept {
  return mTabs.empty() ? nullptr : mTabs[mActiveIdx].get();
}

const BrowserTab* BrowserEngine::activeTab() const noexcept {
  return mTabs.empty() ? nullptr : mTabs[mActiveIdx].get();
}

void BrowserEngine::resize(int width, int height) {
  mViewportW = std::max(1, width);
  mViewportH = std::max(1, height);
  for (auto& t : mTabs) t->resize(mViewportW, mViewportH);
}

void BrowserEngine::addBeforeRequestHook(BeforeRequestHook hook) {
  if (hook) mBeforeRequestHooks.push_back(std::move(hook));
}

void BrowserEngine::addDocumentLoadedHook(DocumentLoadedHook hook) {
  if (hook) mDocumentLoadedHooks.push_back(std::move(hook));
}

bool BrowserEngine::isJavascriptEnabled() const noexcept {
  if (!mLibPref.GetBool("javascript.enabled", true)) return false;
  auto it = mPrefs.find("javascript.enabled");
  if (it != mPrefs.end() && it->second == "false") return false;
  return true;
}

bool BrowserEngine::isTrackingProtectionEnabled() const noexcept {
  if (mLibPref.HasUserValue("privacy.trackingprotection.enabled")) {
    return mLibPref.GetBool("privacy.trackingprotection.enabled", mTracking.enabled);
  }
  return mTracking.enabled;
}

bool BrowserEngine::isDfpiEnabled() const noexcept {
  if (mLibPref.HasUserValue("network.cookie.cookieBehavior")) {
    return mLibPref.GetInt("network.cookie.cookieBehavior", 5) == 5;
  }
  auto it = mPrefs.find("network.cookie.cookieBehavior");
  if (it != mPrefs.end()) return it->second == "5";
  return true;
}

BeforeRequestDecision BrowserEngine::RunBeforeRequestHooks(
    std::string_view url) const {
  for (const auto& hook : mBeforeRequestHooks) {
    auto dec = hook(url);
    if (dec.cancel || !dec.redirectUrl.empty()) return dec;
  }
  return {};
}

void BrowserEngine::NotifyDocumentLoaded(BrowserTab& tab) {
  for (auto& hook : mDocumentLoadedHooks) {
    hook(tab);
  }
}

std::string BrowserEngine::DecodeTextPayload(
    std::string_view rawBytes, std::string_view charsetHint) const {
  if (auto bom = platform::encoding::Encoding::forBom(rawBytes);
      bom && bom->first != platform::encoding::kUtf8) {
    return bom->first->decode(rawBytes).utf8;
  }
  if (!charsetHint.empty()) {
    if (const auto* enc = platform::encoding::Encoding::forLabel(charsetHint);
        enc && enc != platform::encoding::kUtf8) {
      return enc->decode(rawBytes).utf8;
    }
  }
  return std::string(rawBytes);
}

std::string BrowserEngine::LoadSniffedPayload(
    BrowserTab& tab, std::string_view rawBytes, std::string_view url,
    std::string_view hintMime, std::string_view charsetHint, bool jsEnabled,
    bool fetchSubresources, bool allowSniff,
    const std::vector<std::string>& cspHeaders,
    const std::vector<std::string>& cspReportOnlyHeaders,
    security::ReferrerPolicy headerReferrerPolicy) {
  std::string mime =
      (!allowSniff && !hintMime.empty())
          ? ToLowerAscii(hintMime)
          : network::mime::SniffMimeType(rawBytes, hintMime);

  // 1. ImageDocument (аналог dom/html/ImageDocument.cpp в Mozilla Firefox)
  if (IsImageMime(mime)) {
    if (auto decoded = webrender::image::DecodeImage(rawBytes);
        decoded && decoded->valid()) {
      std::string fname = "Image";
      if (auto parsed = network::url::StandardUrl::Parse(url, nullptr);
          parsed.IsValid() && !parsed.FileName().empty()) {
        fname = parsed.FileName();
      }
      std::ostringstream docHtml;
      docHtml << "<!doctype html><html><head><title>"
              << dom::EscapeHtmlText(fname) << " (" << decoded->width << "x"
              << decoded->height << ")</title>"
              << "<style>body{margin:0;background-color:#222222;display:flex;"
              << "justify-content:center;align-items:center;height:100vh;}"
              << "</style></head><body><img id='ffcpp-image-doc' width='"
              << decoded->width << "' height='" << decoded->height
              << "' alt='" << dom::EscapeHtmlAttribute(fname)
              << "'></body></html>";
      tab.loadHtml(docHtml.str(), url, {}, false, cspHeaders,
                   cspReportOnlyHeaders);
      if (auto* imgEl = tab.window().document().getElementById("ffcpp-image-doc")) {
        imgEl->decodedImageWidth = decoded->width;
        imgEl->decodedImageHeight = decoded->height;
        imgEl->decodedImageRgba = std::move(decoded->rgba);
        tab.updateAndRender();
      }
      return mime;
    }
  }

  std::string decodedText = DecodeTextPayload(rawBytes, charsetHint);

  // 2. TextDocument (аналог dom/html/TextDocument.cpp в Mozilla Firefox)
  if (IsPlainTextMime(mime)) {
    std::ostringstream docHtml;
    docHtml << "<!doctype html><html><head><title>"
            << dom::EscapeHtmlText(url) << "</title>"
            << "<style>body{margin:12px;background-color:#ffffff;color:#111111;}"
            << "pre{white-space:pre-wrap;font-family:monospace;margin:0;}"
            << "</style></head><body><pre id='ffcpp-text-doc'>"
            << dom::EscapeHtmlText(decodedText) << "</pre></body></html>";
    tab.loadHtml(docHtml.str(), url, {}, false, cspHeaders,
                 cspReportOnlyHeaders);
    return mime;
  }

  // 3. HTMLDocument (стандартный парсер HTML5 + внешние CSS + <img>)
  std::vector<std::string> extraCss;
  if (fetchSubresources) {
    security::csp::CspContext preCsp(security::Origin::fromUrl(url),
                                     std::string(url));
    for (const auto& h : cspHeaders) preCsp.appendPolicyHeader(h, false);
    auto preDoc = dom::ParseHtmlDocument(decodedText, url);
    extraCss = FetchLinkedStylesheets(*preDoc, url, &preCsp);
  }
  tab.loadHtml(decodedText, url, extraCss, jsEnabled, cspHeaders,
               cspReportOnlyHeaders, headerReferrerPolicy);
  if (fetchSubresources) {
    FetchAndDecodeImages(tab, url);
  }
  return mime;
}

std::string BrowserEngine::ResolveRelativeUrl(std::string_view baseUrl,
                                              std::string_view rel) const {
  if (rel.rfind("about:", 0) == 0 || rel.rfind("data:", 0) == 0) {
    return std::string(rel);
  }
  auto base = network::url::StandardUrl::Parse(baseUrl, nullptr);
  if (base.IsValid()) {
    std::string resolved = base.Resolve(rel);
    if (!resolved.empty()) return resolved;
  }
  auto direct = network::url::StandardUrl::Parse(rel, nullptr);
  if (direct.IsValid()) return direct.Spec();
  return std::string(rel);
}

js::FetchResponse BrowserEngine::HandleJsFetch(BrowserTab& tab,
                                               const js::FetchRequest& req) {
  js::FetchResponse out;
  std::string baseUrl = tab.url();
  std::string fullUrl = ResolveRelativeUrl(baseUrl, req.url);
  out.url = fullUrl;

  // 1. Проверка Mixed Content, CSP connect-src и Tracking Protection
  security::Origin docOrigin = security::Origin::fromUrl(baseUrl);
  const auto& csp = tab.csp();
  auto mc = security::MixedContentBlocker::check(
      docOrigin, fullUrl, security::ResourceType::Connect,
      csp.upgradeInsecureRequests(), csp.blockAllMixedContent());
  if (mc.action == security::MixedContentAction::Block) {
    out.error = mc.reason;
    return out;
  }
  if (mc.action == security::MixedContentAction::UpgradeToHttps) {
    fullUrl = mc.upgradedUrl;
    out.url = fullUrl;
  }
  if (csp.hasPolicies() &&
      !csp.allowsLoad(security::ResourceType::Connect, fullUrl)) {
    out.error = "Blocked by Content Security Policy (connect-src)";
    return out;
  }
  // Хуки WebExtensions webRequest.onBeforeRequest для fetch()
  for (int hops = 0; hops < 8; ++hops) {
    auto hookDec = RunBeforeRequestHooks(fullUrl);
    if (hookDec.cancel) {
      mNetworkLog.push_back({req.method, fullUrl, 0, 0, false, true, 0.0});
      out.error = "Blocked by WebExtension webRequest";
      return out;
    }
    if (!hookDec.redirectUrl.empty() && hookDec.redirectUrl != fullUrl) {
      fullUrl = hookDec.redirectUrl;
      out.url = fullUrl;
      continue;
    }
    break;
  }
  if (isTrackingProtectionEnabled() &&
      mTracking.shouldBlock(fullUrl, ExtractHost(baseUrl))) {
    mNetworkLog.push_back({req.method, fullUrl, 0, 0, false, true, 0.0});
    out.error = "Blocked by Tracking Protection";
    return out;
  }
  if (auto sb = mSafeBrowsing.classify(fullUrl); sb.matched) {
    mNetworkLog.push_back({req.method, fullUrl, 0, 0, false, true, 0.0});
    out.error = "Blocked by Safe Browsing (" + sb.listName + ")";
    return out;
  }

  // 2. Формируем реальный HTTP-запрос через Necko HttpClient (с CookieService и Referrer Policy)
  network::http::HttpClientRequest hreq;
  hreq.method = req.method.empty() ? "GET" : req.method;
  hreq.url = fullUrl;
  hreq.body = req.body;
  using HV = network::http::HttpHeaderArray::HeaderVariety;
  bool hasManualReferer = false;
  for (const auto& [k, v] : req.headers) {
    if (ToLowerAscii(k) == "referer") hasManualReferer = true;
    (void)hreq.headers.SetHeader(k, v, false, HV::eVarietyRequestOverride);
  }
  if (!hasManualReferer) {
    std::string computedRef =
        security::ComputeReferrer(baseUrl, fullUrl, tab.referrerPolicy());
    if (!computedRef.empty()) {
      (void)hreq.headers.SetHeader("Referer", computedRef, false, HV::eVarietyRequestOverride);
    }
  }
  std::string host = ExtractHost(fullUrl);
  std::string path = ExtractPath(fullUrl);
  std::string firstPartyHost = ExtractHost(baseUrl);
  bool isHttps = (fullUrl.rfind("https://", 0) == 0);
  int64_t nowSec = NowEpochSec();
  // Total Cookie Protection (dFPI): сторонние запросы используют изолированную
  // по top-level сайту банку cookies; same-site — банку контейнера/приватного окна.
  bool isThirdParty = !firstPartyHost.empty() && !host.empty() &&
                      ToLowerAscii(firstPartyHost) != ToLowerAscii(host);
  auto& cookieJar = (isThirdParty && isDfpiEnabled())
                        ? thirdPartyPartitionCookies(tab.originAttributes(),
                                                     firstPartyHost)
                        : cookiesForTab(tab);
  std::string cookieHdr =
      cookieJar.GetCookieHeader(host, path, isHttps, true, true, nowSec);
  if (!cookieHdr.empty()) {
    (void)hreq.headers.SetHeader("Cookie", cookieHdr, false, HV::eVarietyRequestOverride);
  }

  auto t0 = std::chrono::steady_clock::now();
  auto hresp = mHttpClient.Send(hreq);
  double elapsedMs = std::chrono::duration<double, std::milli>(
                         std::chrono::steady_clock::now() - t0)
                         .count();
  mNetworkLog.push_back({hreq.method, fullUrl, hresp.statusCode,
                         hresp.body.size(), false, false, elapsedMs});
  if (!hresp.ok) {
    out.error = hresp.error;
    return out;
  }

  std::vector<std::pair<std::string, std::string>> respHdrs;
  for (const auto& entry : hresp.headers.Entries()) {
    std::string hn = entry.header.str();
    respHdrs.emplace_back(hn, entry.value);
    if (ToLowerAscii(hn) == "set-cookie") {
      cookieJar.SetCookieFromHeader(host, path, isHttps, entry.value, nowSec);
    }
  }

  // 3. Проверка CORS при кросс-доменном запросе
  security::CorsRequestInfo corsReq;
  corsReq.requestOrigin = docOrigin;
  corsReq.targetUrl = fullUrl;
  corsReq.method = hreq.method;
  corsReq.headers = req.headers;
  auto corsCheck = security::ValidateCorsResponse(corsReq, respHdrs);
  if (!corsCheck.allowed) {
    out.error = "CORS error: " + corsCheck.error;
    return out;
  }

  out.ok = (hresp.statusCode >= 200 && hresp.statusCode <= 299);
  out.status = hresp.statusCode;
  out.statusText = hresp.head.StatusText();
  out.url = hresp.finalUrl.empty() ? fullUrl : hresp.finalUrl;
  out.headers = std::move(respHdrs);
  out.body = std::move(hresp.body);
  return out;
}

std::vector<std::string> BrowserEngine::FetchLinkedStylesheets(
    const dom::Document& doc, std::string_view baseUrl,
    const security::csp::CspContext* csp) {
  std::vector<std::string> sheets;
  auto* mutableDoc = const_cast<dom::Document*>(&doc);
  std::string firstHost = ExtractHost(baseUrl);
  security::Origin docOrigin = security::Origin::fromUrl(baseUrl);

  for (dom::Element* link : mutableDoc->getElementsByTagName("link")) {
    if (ToLowerAscii(link->getAttribute("rel")) != "stylesheet") continue;
    std::string href = link->getAttribute("href");
    if (href.empty()) continue;
    std::string fullUrl = ResolveRelativeUrl(baseUrl, href);

    // Проверка Mixed Content и CSP style-src
    auto mc = security::MixedContentBlocker::check(
        docOrigin, fullUrl, security::ResourceType::Style,
        csp ? csp->upgradeInsecureRequests() : false,
        csp ? csp->blockAllMixedContent() : false);
    if (mc.action == security::MixedContentAction::Block) {
      mNetworkLog.push_back({"GET", fullUrl, 0, 0, false, true, 0.0});
      continue;
    }
    if (mc.action == security::MixedContentAction::UpgradeToHttps) {
      fullUrl = mc.upgradedUrl;
    }
    if (csp && csp->hasPolicies() &&
        !csp->allowsLoad(security::ResourceType::Style, fullUrl,
                         link->getAttribute("nonce"))) {
      mNetworkLog.push_back({"GET", fullUrl, 0, 0, false, true, 0.0});
      continue;
    }
    if (mTracking.shouldBlock(fullUrl, firstHost)) {
      mNetworkLog.push_back({"GET", fullUrl, 0, 0, false, true, 0.0});
      continue;
    }
    if (fullUrl.rfind("http://", 0) == 0 || fullUrl.rfind("https://", 0) == 0) {
      auto resp = mHttpClient.Get(fullUrl);
      mNetworkLog.push_back({"GET", fullUrl, resp.statusCode, resp.body.size(),
                             false, false, 0.0});
      if (resp.ok && resp.statusCode >= 200 && resp.statusCode < 300) {
        // Проверка Subresource Integrity (SRI), если задан атрибут integrity="..."
        std::string integrity = link->getAttribute("integrity");
        if (!integrity.empty()) {
          auto sri = security::VerifySubresourceIntegrity(integrity, resp.body);
          if (!sri.valid) continue;
        }
        sheets.push_back(resp.body);
      }
    }
  }
  return sheets;
}

bool BrowserEngine::FetchAndDecodeImages(BrowserTab& tab,
                                         std::string_view baseUrl) {
  bool loadedAny = false;
  std::string firstHost = ExtractHost(baseUrl);
  security::Origin docOrigin = security::Origin::fromUrl(baseUrl);
  const auto& csp = tab.csp();

  for (dom::Element* img : tab.window().document().getElementsByTagName("img")) {
    if (img->decodedImageWidth > 0 && !img->decodedImageRgba.empty()) continue;
    std::string src = img->getAttribute("src");
    if (src.empty() || src.rfind("data:", 0) == 0) continue;

    std::string fullUrl = ResolveRelativeUrl(baseUrl, src);
    auto mc = security::MixedContentBlocker::check(
        docOrigin, fullUrl, security::ResourceType::Image,
        csp.upgradeInsecureRequests(), csp.blockAllMixedContent());
    if (mc.action == security::MixedContentAction::Block) {
      mNetworkLog.push_back({"GET", fullUrl, 0, 0, false, true, 0.0});
      continue;
    }
    if (mc.action == security::MixedContentAction::UpgradeToHttps) {
      fullUrl = mc.upgradedUrl;
    }
    if (csp.hasPolicies() &&
        !csp.allowsLoad(security::ResourceType::Image, fullUrl)) {
      mNetworkLog.push_back({"GET", fullUrl, 0, 0, false, true, 0.0});
      continue;
    }

    if (fullUrl.rfind("http://", 0) == 0 || fullUrl.rfind("https://", 0) == 0) {
      if (mTracking.shouldBlock(fullUrl, firstHost)) {
        mNetworkLog.push_back({"GET", fullUrl, 0, 0, false, true, 0.0});
        continue;
      }
      auto resp = mHttpClient.Get(fullUrl);
      mNetworkLog.push_back({"GET", fullUrl, resp.statusCode, resp.body.size(),
                             false, false, 0.0});
      if (resp.ok && resp.statusCode >= 200 && resp.statusCode < 300) {
        if (auto decoded = webrender::image::DecodeImage(resp.body);
            decoded && decoded->valid()) {
          img->decodedImageWidth = decoded->width;
          img->decodedImageHeight = decoded->height;
          img->decodedImageRgba = std::move(decoded->rgba);
          loadedAny = true;
        }
      }
    } else if (fullUrl.rfind("file://", 0) == 0) {
      std::string bytes = ReadFileToString(fullUrl.substr(7));
      if (!bytes.empty()) {
        if (auto decoded = webrender::image::DecodeImage(bytes);
            decoded && decoded->valid()) {
          img->decodedImageWidth = decoded->width;
          img->decodedImageHeight = decoded->height;
          img->decodedImageRgba = std::move(decoded->rgba);
          loadedAny = true;
        }
      }
    }
  }
  if (loadedAny) {
    tab.updateAndRender();
  }
  return loadedAny;
}

std::string BrowserEngine::renderAboutPage(std::string_view aboutUrl) const {
  if (aboutUrl == "about:blank") {
    return "<!doctype html><html><head><title>about:blank</title></head><body></body></html>";
  }
  if (aboutUrl == "about:version") {
    return R"(<!doctype html><html><head><title>about:version — Firefox C++</title>
<style>
  body { margin: 0; padding: 32px; background-color: #1c1b22; color: #fbfbfe; font-size: 16px; }
  h1 { color: #ff9400; font-size: 28px; margin-bottom: 16px; }
  .card { background-color: #2b2a33; padding: 20px; border-radius: 8px; margin-bottom: 12px; }
</style></head><body>
  <h1>Firefox C++ (Gecko/Stylo/WebRender Native Translation)</h1>
  <div class="card">Subsystems: Necko (URL, HTTP/1.1, HTTP/2, QUIC/HTTP3, QPACK, DNS/DoH, Cache2, Cookie, WebSocket)</div>
  <div class="card">Engines: Stylo CSS4, WHATWG HTML5 DOM, SpiderMonkey-arch JS VM + Mark-Sweep GC, Gecko Layout (Block/Flex/Grid/Table), WebRender + SWGL, APZ Compositor, Linux IPC + seccomp-bpf</div>
</body></html>)";
  }
  if (aboutUrl == "about:networking") {
    std::ostringstream html;
    html << "<!doctype html><html><head><title>about:networking</title>"
         << "<style>body{margin:0;padding:24px;background-color:#1c1b22;color:#fbfbfe;}"
         << "h1{color:#00ddff;} .row{padding:6px;background-color:#2b2a33;margin-bottom:4px;}</style></head><body>"
         << "<h1>about:networking (" << mNetworkLog.size() << " requests, "
         << mTracking.blockedCount() << " trackers blocked)</h1>";
    for (const auto& e : mNetworkLog) {
      html << "<div class='row'>" << e.method << " " << dom::EscapeHtmlText(e.url)
           << " -> HTTP " << e.status << " (" << e.bytesReceived << " bytes"
           << (e.fromCache ? ", CACHED" : "")
           << (e.blockedByTracker ? ", BLOCKED" : "") << ")</div>";
    }
    html << "</body></html>";
    return html.str();
  }
  if (aboutUrl == "about:config") {
    std::ostringstream html;
    html << "<!doctype html><html><head><title>about:config</title>"
         << "<style>body{margin:0;padding:24px;background-color:#1c1b22;color:#fbfbfe;}"
         << ".pref{padding:6px;background-color:#2b2a33;margin-bottom:4px;}</style></head><body>"
         << "<h1>about:config</h1>";
    for (const auto& [k, v] : mPrefs) {
      html << "<div class='pref'>" << dom::EscapeHtmlText(k) << " = "
           << dom::EscapeHtmlText(v) << "</div>";
    }
    for (const auto& name : mLibPref.GetAllPrefNames()) {
      if (mPrefs.find(name) != mPrefs.end()) continue;
      std::string valStr;
      bool bVal = false;
      int32_t iVal = 0;
      if (mLibPref.TryGetBool(name, bVal)) valStr = bVal ? "true" : "false";
      else if (mLibPref.TryGetInt(name, iVal)) valStr = std::to_string(iVal);
      else mLibPref.TryGetString(name, valStr);
      html << "<div class='pref'>" << dom::EscapeHtmlText(name) << " = "
           << dom::EscapeHtmlText(valStr) << "</div>";
    }
    html << "</body></html>";
    return html.str();
  }
  if (aboutUrl == "about:privatebrowsing") {
    return R"(<!doctype html><html><head><title>Private Browsing — Firefox C++</title>
<style>
  body { margin: 0; padding: 40px; background-color: #25003e; color: #fbfbfe; font-size: 16px; }
  h1 { color: #d8a0ff; font-size: 30px; margin-bottom: 16px; }
  .card { background-color: #3a1259; padding: 20px; border-radius: 8px; max-width: 680px; }
</style></head><body>
  <h1>You are in a Private Window</h1>
  <div class="card">Firefox C++ clears your private browsing cookies, partitioned storage, and HTTP cache automatically when all private tabs close, and excludes private tabs from history and session restore.</div>
</body></html>)";
  }
  if (aboutUrl == "about:memory") {
    std::ostringstream html;
    html << "<!doctype html><html><head><title>about:memory</title>"
         << "<style>body{margin:0;padding:24px;background-color:#1c1b22;color:#fbfbfe;}</style></head><body>"
         << "<h1>about:memory</h1>"
         << "<p>Open tabs: " << mTabs.size() << "</p>"
         << "<p>HTTP Cache entries: " << mHttpCache.EntryCount()
         << " (" << mHttpCache.CurrentBytes() << " bytes)</p>"
         << "<p>Cookies stored: " << mCookies.Count() << "</p>"
         << "</body></html>";
    return html.str();
  }

  // about:home / about:newtab
  std::ostringstream html;
  html << R"(<!doctype html><html><head><title>New Tab — Firefox C++</title>
<style>
  body { margin: 0; padding: 40px; background-color: #2b2a33; color: #fbfbfe; }
  h1 { color: #ff7139; font-size: 32px; margin-bottom: 24px; }
  .grid { display: grid; grid-template-columns: 1fr 1fr 1fr; column-gap: 16px; row-gap: 16px; }
  .tile { background-color: #42414d; padding: 16px; border-radius: 8px; color: #ffffff; }
</style></head><body>
  <h1>Firefox C++</h1>
  <div class="grid">)";
  auto tops = mPlaces.topSites(6);
  if (tops.empty()) {
    html << "<div class='tile'><a href='about:version'>about:version</a></div>"
         << "<div class='tile'><a href='about:networking'>about:networking</a></div>"
         << "<div class='tile'><a href='about:config'>about:config</a></div>";
  } else {
    for (const auto& site : tops) {
      html << "<div class='tile'><a href='" << dom::EscapeHtmlAttribute(site.url)
           << "'>" << dom::EscapeHtmlText(site.title.empty() ? site.url : site.title)
           << "</a></div>";
    }
  }
  html << "</div></body></html>";
  return html.str();
}

NavigationResult BrowserEngine::navigate(std::string_view rawUrl,
                                         BrowserTab* targetTab) {
  NavigationResult res;
  BrowserTab* tab = targetTab ? targetTab : activeTab();
  if (!tab) tab = openTab("");

  std::string url(rawUrl);
  if (url.empty()) url = "about:home";
  bool jsEnabled = isJavascriptEnabled();

  // 0. Хуки WebExtensions webRequest.onBeforeRequest (cancel / redirect)
  for (int hops = 0; hops < 8; ++hops) {
    auto hookDec = RunBeforeRequestHooks(url);
    if (hookDec.cancel) {
      mNetworkLog.push_back({"GET", url, 0, 0, false, true, 0.0});
      res.ok = false;
      res.error = "Blocked by WebExtension webRequest: " + url;
      return res;
    }
    if (!hookDec.redirectUrl.empty() && hookDec.redirectUrl != url) {
      url = hookDec.redirectUrl;
      continue;
    }
    break;
  }

  // 1. Встроенные страницы about:*
  if (url.rfind("about:", 0) == 0) {
    std::string html = renderAboutPage(url);
    tab->loadHtml(html, url, {}, jsEnabled);
    NotifyDocumentLoaded(*tab);
    tab->window().history.pushState(url, tab->title(), "");
    res.ok = true;
    res.httpStatus = 200;
    res.finalUrl = url;
    res.title = tab->title();
    res.mimeType = "text/html";
    return res;
  }

  // 2. data:[<mediatype>][;base64],<data> (RFC 2397 + MIME Sniffing + ImageDocument/TextDocument)
  if (url.rfind("data:", 0) == 0) {
    network::url::DataUrlResult parsed;
    if (!network::url::ParseDataUrl(url, parsed)) {
      res.ok = false;
      res.error = "Malformed data: URL";
      return res;
    }
    std::string_view rawPayload(
        reinterpret_cast<const char*>(parsed.payload.data()),
        parsed.payload.size());
    res.mimeType = LoadSniffedPayload(
        *tab, rawPayload, url, parsed.mediaType, parsed.charset, jsEnabled,
        false, /*allowSniff=*/false);
    NotifyDocumentLoaded(*tab);
    tab->window().history.pushState(url, tab->title(), "");
    res.ok = true;
    res.httpStatus = 200;
    res.finalUrl = url;
    res.title = tab->title();
    return res;
  }

  // 3. file:// (MIME по расширению + байтовый сниффер + ImageDocument/TextDocument)
  if (url.rfind("file://", 0) == 0) {
    std::string path = url.substr(7);
    std::string body = ReadFileToString(path);
    if (body.empty()) {
      res.ok = false;
      res.error = "Unable to read local file: " + path;
      return res;
    }
    std::string hintMime = network::mime::GuessMimeTypeFromExtension(path);
    res.mimeType = LoadSniffedPayload(*tab, body, url, hintMime, "", jsEnabled,
                                      true);
    NotifyDocumentLoaded(*tab);
    tab->window().history.pushState(url, tab->title(), "");
    if (!tab->isPrivate()) {
      mPlaces.recordVisit(url, tab->title(), NowEpochSec(), true);
    }
    res.ok = true;
    res.httpStatus = 200;
    res.finalUrl = url;
    res.title = tab->title();
    return res;
  }

  // 4. http:// и https:// через полный стек Necko (StandardUrl IDNA + TrackingProtection + CookieService + HttpCache + HttpClient!)
  if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) {
    url = "https://" + url;
  }
  if (auto canon = network::url::StandardUrl::Parse(url, nullptr);
      canon.IsValid()) {
    url = canon.Spec();
  }
  // HSTS (RFC 6797): автоматический upgrade http:// -> https:// для HSTS-хостов
  bool hstsEnabled = true;
  (void)mLibPref.TryGetBool("security.hsts.enabled", hstsEnabled);
  if (hstsEnabled && url.rfind("http://", 0) == 0) {
    url = mHsts.upgradeUrlIfNeeded(url, NowEpochSec());
  }

  // Safe Browsing v4 / URL Classifier (browser.safebrowsing.{phishing,malware}.enabled)
  bool sbPhish = true;
  bool sbMalware = true;
  (void)mLibPref.TryGetBool("browser.safebrowsing.phishing.enabled", sbPhish);
  (void)mLibPref.TryGetBool("browser.safebrowsing.malware.enabled", sbMalware);
  {
    auto sbMatch = mSafeBrowsing.classify(url);
    bool shouldBlockThreat =
        sbMatch.matched &&
        ((sbMatch.list == security::safebrowsing::ThreatList::Phishing && sbPhish) ||
         (sbMatch.list == security::safebrowsing::ThreatList::Malware && sbMalware) ||
         (sbMatch.list == security::safebrowsing::ThreatList::UnwantedSoftware && sbMalware) ||
         (sbMatch.list == security::safebrowsing::ThreatList::HarmfulApplication && sbMalware));
    if (shouldBlockThreat) {
      std::ostringstream warnHtml;
      warnHtml << "<!doctype html><html><head><title>Deceptive Site Blocked — Firefox C++</title>"
               << "<style>body{margin:0;padding:40px;background-color:#7c0000;color:#ffffff;}"
               << ".box{background-color:#a4000f;padding:24px;border-radius:8px;max-width:720px;}"
               << "</style></head><body><div class='box'><h1>Firefox Safe Browsing Blocked This Page</h1>"
               << "<p>Threat list: " << dom::EscapeHtmlText(sbMatch.listName) << "</p>"
               << "<p>Blocked URL: " << dom::EscapeHtmlText(url) << "</p>"
               << "</div></body></html>";
      tab->loadHtml(warnHtml.str(), "about:blocked", {}, false);
      mNetworkLog.push_back({"GET", url, 0, 0, false, true, 0.0});
      res.ok = false;
      res.finalUrl = "about:blocked";
      res.title = tab->title();
      res.error = "Blocked by Safe Browsing (" + sbMatch.listName + "): " + url;
      return res;
    }
  }

  if (isTrackingProtectionEnabled() && mTracking.shouldBlock(url)) {
    mNetworkLog.push_back({"GET", url, 0, 0, false, true, 0.0});
    res.ok = false;
    res.error = "Blocked by Tracking Protection: " + url;
    return res;
  }

  std::string prevUrl = tab->url();
  security::ReferrerPolicy prevRefPolicy = tab->referrerPolicy();

  auto t0 = std::chrono::steady_clock::now();
  std::string host = ExtractHost(url);
  std::string path = ExtractPath(url);
  bool isHttps = (url.rfind("https://", 0) == 0);
  int64_t nowSec = NowEpochSec();

  // Проверяем свежий HTTP-кэш (изолирован для приватных вкладок) и Cookie Jar контейнера
  auto& cookieJar = cookiesForTab(*tab);
  auto& httpCacheRef = httpCacheForTab(*tab);
  network::cache::HeaderList reqHeaderList;
  std::vector<std::pair<std::string, std::string>> extraHeaders;
  std::string computedReferer = security::ComputeReferrer(prevUrl, url, prevRefPolicy);
  if (!computedReferer.empty()) {
    reqHeaderList.emplace_back("Referer", computedReferer);
    extraHeaders.emplace_back("Referer", computedReferer);
  }
  std::string cookieHdr =
      cookieJar.GetCookieHeader(host, path, isHttps, true, true, nowSec);
  if (!cookieHdr.empty()) {
    reqHeaderList.emplace_back("Cookie", cookieHdr);
    extraHeaders.emplace_back("Cookie", cookieHdr);
  }
  auto cacheLookup = httpCacheRef.Lookup(url, reqHeaderList, nowSec);
  if (cacheLookup.kind == network::cache::CacheLookupKind::FreshHit &&
      cacheLookup.entry) {
    std::string cachedMime = "text/html";
    for (const auto& [hk, hv] : cacheLookup.entry->responseHeaders) {
      if (ToLowerAscii(hk) == "content-type") {
        auto sc = hv.find(';');
        cachedMime = ToLowerAscii(sc == std::string::npos ? hv : hv.substr(0, sc));
        break;
      }
    }
    res.mimeType = LoadSniffedPayload(
        *tab, cacheLookup.entry->body, url, cachedMime, "", jsEnabled, true);
    NotifyDocumentLoaded(*tab);
    tab->window().history.pushState(url, tab->title(), "");
    if (!tab->isPrivate()) {
      mPlaces.recordVisit(url, tab->title(), nowSec, true);
    }
    mNetworkLog.push_back({"GET", url, cacheLookup.entry->statusCode,
                           cacheLookup.entry->body.size(), true, false, 0.0});
    res.ok = true;
    res.httpStatus = cacheLookup.entry->statusCode;
    res.finalUrl = url;
    res.title = tab->title();
    return res;
  }

  auto httpResp = mHttpClient.Get(url, extraHeaders);
  auto t1 = std::chrono::steady_clock::now();
  double elapsedMs =
      std::chrono::duration<double, std::milli>(t1 - t0).count();

  mNetworkLog.push_back({"GET", url, httpResp.statusCode, httpResp.body.size(),
                         false, false, elapsedMs});
  if (!httpResp.ok) {
    res.ok = false;
    res.error = httpResp.error;
    return res;
  }

  // Сохраняем Set-Cookie, извлекаем CSP, HSTS, Referrer-Policy и заголовки для кэша
  network::cache::HeaderList respHeaderList;
  std::vector<std::string> cspHeaders;
  std::vector<std::string> cspReportOnlyHeaders;
  security::ReferrerPolicy respRefPolicy = security::ReferrerPolicy::Empty;
  security::CrossOriginIsolationState respIsolation;
  security::PermissionsPolicy respPermissions;
  for (const auto& entry : httpResp.headers.Entries()) {
    std::string hName = entry.header.str();
    std::string hLow = ToLowerAscii(hName);
    respHeaderList.emplace_back(hName, entry.value);
    if (hLow == "content-security-policy") {
      cspHeaders.push_back(entry.value);
    } else if (hLow == "content-security-policy-report-only") {
      cspReportOnlyHeaders.push_back(entry.value);
    } else if (hLow == "cross-origin-opener-policy") {
      respIsolation.coop = security::ParseCoopHeader(entry.value);
    } else if (hLow == "cross-origin-embedder-policy") {
      respIsolation.coep = security::ParseCoepHeader(entry.value);
    } else if (hLow == "permissions-policy") {
      respPermissions.parseHeader(entry.value);
    } else if (hLow == "referrer-policy") {
      auto parsedPolicy = security::ParseReferrerPolicyHeader(entry.value);
      if (parsedPolicy != security::ReferrerPolicy::Empty) {
        respRefPolicy = parsedPolicy;
      }
    } else if (hLow == "strict-transport-security" && isHttps && !tab->isPrivate()) {
      mHsts.processHeader(host, entry.value, nowSec);
    } else if (hLow == "set-cookie") {
      std::istringstream iss(entry.value);
      std::string line;
      while (std::getline(iss, line)) {
        if (!line.empty()) {
          cookieJar.SetCookieFromHeader(host, path, isHttps, line, nowSec);
        }
      }
    }
  }

  std::string hintMime = httpResp.head.ContentType();
  std::string charsetHint = httpResp.head.Charset();
  std::string cto;
  bool allowSniff = true;
  if (httpResp.head.GetContentTypeOptionsHeader(cto) &&
      ToLowerAscii(cto).find("nosniff") != std::string::npos) {
    allowSniff = false;
  }

  // Кэшируем сырой ответ в соответствующий HttpCacheStorage (приватный или обычный)
  std::string effectiveMime =
      (!allowSniff && !hintMime.empty())
          ? ToLowerAscii(hintMime)
          : network::mime::SniffMimeType(httpResp.body, hintMime);
  std::string cacheBody =
      IsImageMime(effectiveMime)
          ? httpResp.body
          : DecodeTextPayload(httpResp.body, charsetHint);
  httpCacheRef.Store(url, httpResp.statusCode, reqHeaderList, respHeaderList,
                     cacheBody, nowSec);

  tab->setIsolationState(respIsolation);
  tab->setPermissionsPolicy(respPermissions);
  res.mimeType = LoadSniffedPayload(*tab, httpResp.body, url, hintMime,
                                    charsetHint, jsEnabled, true, allowSniff,
                                    cspHeaders, cspReportOnlyHeaders, respRefPolicy);
  NotifyDocumentLoaded(*tab);
  tab->window().history.pushState(url, tab->title(), "");
  if (!tab->isPrivate()) {
    mPlaces.recordVisit(url, tab->title(), nowSec, true);
  }

  res.ok = true;
  res.httpStatus = httpResp.statusCode;
  res.finalUrl = httpResp.finalUrl.empty() ? url : httpResp.finalUrl;
  res.title = tab->title();
  return res;
}

NavigationResult BrowserEngine::goBack(BrowserTab* targetTab) {
  BrowserTab* tab = targetTab ? targetTab : activeTab();
  if (!tab || !tab->window().history.back()) return {};
  return navigate(tab->window().history.currentUrl(), tab);
}

NavigationResult BrowserEngine::goForward(BrowserTab* targetTab) {
  BrowserTab* tab = targetTab ? targetTab : activeTab();
  if (!tab || !tab->window().history.forward()) return {};
  return navigate(tab->window().history.currentUrl(), tab);
}

NavigationResult BrowserEngine::reload(BrowserTab* targetTab) {
  BrowserTab* tab = targetTab ? targetTab : activeTab();
  if (!tab) return {};
  return navigate(tab->url(), tab);
}

std::string BrowserEngine::saveSessionJson() const {
  js::Runtime rt;
  js::JsObject* root = rt.newObject();
  std::vector<js::Value> tabVals;
  size_t savedActiveIdx = 0;
  for (size_t i = 0; i < mTabs.size(); ++i) {
    const auto& t = mTabs[i];
    // Приватные вкладки никогда не сохраняются в sessionstore.json
    if (t->isPrivate()) continue;
    if (i == mActiveIdx) savedActiveIdx = tabVals.size();
    js::JsObject* o = rt.newObject();
    o->defineData("url", js::Value::String(t->url()));
    o->defineData("title", js::Value::String(t->title()));
    o->defineData("userContextId",
                  js::Value::Number(static_cast<double>(t->userContextId())));
    tabVals.push_back(js::Value::Object(o));
  }
  root->defineData("activeIndex",
                   js::Value::Number(static_cast<double>(savedActiveIdx)));
  root->defineData("tabs", js::Value::Object(rt.newArray(std::move(tabVals))));
  return js::JsonStringify(rt, js::Value::Object(root), 2);
}

bool BrowserEngine::restoreSessionJson(std::string_view json) {
  js::Runtime rt;
  try {
    js::Value v = js::JsonParse(rt, json);
    if (!v.isObject()) return false;
    js::Value tabsVal = v.objVal->get("tabs", &rt, v.objVal);
    if (!tabsVal.isObject() || tabsVal.objVal->kind() != js::ObjectKind::Array) {
      return false;
    }
    mTabs.clear();
    for (const auto& tv : tabsVal.objVal->elements) {
      if (!tv.isObject()) continue;
      std::string url = tv.objVal->get("url", &rt, tv.objVal).toString();
      uint32_t ucid = tv.objVal->get("userContextId", &rt, tv.objVal).toUint32();
      if (ucid != kContainerDefault) {
        openContainerTab(ucid, url);
      } else {
        openTab(url);
      }
    }
    size_t idx = static_cast<size_t>(v.objVal->get("activeIndex", &rt, v.objVal).toUint32());
    if (idx < mTabs.size()) mActiveIdx = idx;
    return !mTabs.empty();
  } catch (...) {
    return false;
  }
}

bool BrowserEngine::loadProfile(const std::string& profileDir) {
  if (profileDir.empty()) return false;
  if (!platform::EnsureDirectory(profileDir)) return false;

  bool loadedAny = false;
  // 1. Настройки libpref (prefs.js)
  if (mLibPref.LoadPrefsFile(platform::JoinPath(profileDir, "prefs.js"))) {
    loadedAny = true;
  }
  // 2. Закладки и история (places.json)
  std::string placesJson;
  if (platform::ReadFileToString(platform::JoinPath(profileDir, "places.json"),
                                 placesJson) &&
      mPlaces.loadJson(placesJson)) {
    loadedAny = true;
  }
  // 3. Персистентные cookies (cookies.json)
  std::string cookiesJson;
  if (platform::ReadFileToString(platform::JoinPath(profileDir, "cookies.json"),
                                 cookiesJson)) {
    mCookies.DeserializeJson(cookiesJson, NowEpochSec());
    loadedAny = true;
  }
  // 4. Состояние HSTS (SiteSecurityServiceState.txt)
  std::string hstsState;
  if (platform::ReadFileToString(
          platform::JoinPath(profileDir, "SiteSecurityServiceState.txt"),
          hstsState)) {
    mHsts.deserializeState(hstsState, NowEpochSec());
    loadedAny = true;
  }
  // 5. Разрешения сайтов (permissions.json)
  std::string permsJson;
  if (platform::ReadFileToString(platform::JoinPath(profileDir, "permissions.json"),
                                 permsJson) &&
      mPermissions.loadJson(permsJson)) {
    loadedAny = true;
  }
  // 6. Восстановление открытых вкладок (sessionstore.json)
  std::string sessionJson;
  if (platform::ReadFileToString(platform::JoinPath(profileDir, "sessionstore.json"),
                                 sessionJson) &&
      restoreSessionJson(sessionJson)) {
    loadedAny = true;
  }
  return loadedAny;
}

bool BrowserEngine::saveProfile(const std::string& profileDir) const {
  if (profileDir.empty()) return false;
  if (!platform::EnsureDirectory(profileDir)) return false;

  bool ok = true;
  if (!platform::WriteFileAtomic(platform::JoinPath(profileDir, "prefs.js"),
                                 mLibPref.SerializeUserPrefs())) {
    ok = false;
  }
  if (!platform::WriteFileAtomic(platform::JoinPath(profileDir, "sessionstore.json"),
                                 saveSessionJson())) {
    ok = false;
  }
  if (!platform::WriteFileAtomic(platform::JoinPath(profileDir, "places.json"),
                                 mPlaces.saveJson())) {
    ok = false;
  }
  if (!platform::WriteFileAtomic(platform::JoinPath(profileDir, "cookies.json"),
                                 mCookies.SerializeJson(false))) {
    ok = false;
  }
  if (!platform::WriteFileAtomic(
          platform::JoinPath(profileDir, "SiteSecurityServiceState.txt"),
          mHsts.serializeState(NowEpochSec()))) {
    ok = false;
  }
  if (!platform::WriteFileAtomic(platform::JoinPath(profileDir, "permissions.json"),
                                 mPermissions.saveJson())) {
    ok = false;
  }
  return ok;
}

DownloadItem BrowserEngine::downloadUrl(std::string_view url,
                                        const std::string& targetPath) {
  auto item = mDownloads.download(
      url, targetPath, mHttpClient, mCookies,
      isTrackingProtectionEnabled() ? &mTracking : nullptr, &mSafeBrowsing);
  mNetworkLog.push_back({"GET", item.finalUrl, item.httpStatus, item.bytesReceived,
                         false, item.state == DownloadState::Cancelled, 0.0});
  return item;
}

//-----------------------------------------------------------------------------
// BrowserChromeWindow
//-----------------------------------------------------------------------------

BrowserChromeWindow::BrowserChromeWindow(int width, int height,
                                         bool preferHeadless)
    : mWidth(std::max(320, width)),
      mHeight(std::max(240, height)),
      mEngine(mWidth, std::max(100, mHeight - kChromeHeight)),
      mWindow(widget::CreatePlatformWindow(preferHeadless)),
      mWindowFb(mWidth, mHeight) {
  mBackBtn.label = "<";
  mFwdBtn.label = ">";
  mReloadBtn.label = "R";
  mUrlBar.placeholder = "Enter URL or about:home ...";
  mFindInput.placeholder = "Find in page...";
  mFindInput.visible = false;

  mBackBtn.onClick = [this]() { mEngine.goBack(); SyncChromeState(); };
  mFwdBtn.onClick = [this]() { mEngine.goForward(); SyncChromeState(); };
  mReloadBtn.onClick = [this]() { mEngine.reload(); SyncChromeState(); };
  mUrlBar.onSubmit = [this](const std::string& url) {
    mReaderModeActive = false;
    mEngine.navigate(url);
    mUrlBar.focused = false;
    SyncChromeState();
  };
  mFindInput.onChange = [this](const std::string& q) {
    if (auto* act = mEngine.activeTab()) {
      act->findInPageDetailed(q);
    }
  };
  mFindInput.onSubmit = [this](const std::string& q) {
    if (auto* act = mEngine.activeTab()) {
      if (act->finder().matches().empty() && !q.empty()) {
        act->findInPageDetailed(q);
      } else {
        act->finder().nextMatch();
      }
    }
  };
  mTabStrip.onSelectTab = [this](uint64_t id) {
    mEngine.selectTab(id);
    SyncChromeState();
  };
  mTabStrip.onCloseTab = [this](uint64_t id) {
    mEngine.closeTab(id);
    if (mEngine.tabs().empty()) mEngine.openTab("about:home");
    SyncChromeState();
  };
  mTabStrip.onNewTab = [this]() {
    mEngine.openTab("about:home");
    SyncChromeState();
  };

  LayoutChromeWidgets();
}

void BrowserChromeWindow::LayoutChromeWidgets() {
  mTabStrip.bounds = {0.0f, 0.0f, static_cast<float>(mWidth), 34.0f};
  mBackBtn.bounds = {8.0f, 40.0f, 30.0f, 30.0f};
  mFwdBtn.bounds = {42.0f, 40.0f, 30.0f, 30.0f};
  mReloadBtn.bounds = {76.0f, 40.0f, 30.0f, 30.0f};
  mUrlBar.bounds = {114.0f, 40.0f, std::max(100.0f, static_cast<float>(mWidth) - 124.0f), 30.0f};
  mFindInput.bounds = {12.0f, static_cast<float>(mHeight) - 34.0f,
                       std::min(320.0f, static_cast<float>(mWidth) - 140.0f), 26.0f};
}

void BrowserChromeWindow::SyncChromeState() {
  mTabStrip.tabs.clear();
  BrowserTab* active = mEngine.activeTab();
  for (const auto& t : mEngine.tabs()) {
    mTabStrip.tabs.push_back(
        {t->id(), t->title(), t.get() == active, false, t->isPrivate(), t->userContextId()});
  }
  if (active) {
    if (!mUrlBar.focused) mUrlBar.setText(active->url());
    mBackBtn.enabled = active->window().history.canGoBack();
    mFwdBtn.enabled = active->window().history.canGoForward();
    if (mWindow) {
      std::string prefix = active->isPrivate() ? "[Private] " : "";
      mWindow->setTitle(prefix + active->title() + " — Firefox C++");
    }
  }
}

void BrowserChromeWindow::openFindBar() {
  mFindBarVisible = true;
  mFindInput.visible = true;
  mFindInput.focused = true;
  mUrlBar.focused = false;
  if (auto* act = mEngine.activeTab(); act && !mFindInput.text.empty()) {
    act->findInPageDetailed(mFindInput.text);
  }
}

void BrowserChromeWindow::closeFindBar() {
  mFindBarVisible = false;
  mFindInput.visible = false;
  mFindInput.focused = false;
  if (auto* act = mEngine.activeTab()) {
    act->finder().clear();
  }
}

std::string BrowserChromeWindow::findStatusText() const {
  const BrowserTab* act = mEngine.activeTab();
  if (!act || mFindInput.text.empty()) return "";
  size_t total = act->finder().matches().size();
  if (total == 0) return "Phrase not found";
  return std::to_string(act->finder().currentIndex() + 1) + " of " + std::to_string(total);
}

bool BrowserChromeWindow::toggleReaderMode() {
  BrowserTab* act = mEngine.activeTab();
  if (!act) return false;
  if (!mReaderModeActive) {
    auto art = act->extractReaderArticle();
    if (!art.isReadable && art.textContent.empty()) return false;
    mReaderOriginUrl = act->url();
    mReaderOriginHtml = act->dumpDom();
    std::string html = ReaderModeExtractor::renderAboutReaderHtml(art, mReaderOriginUrl);
    act->loadHtml(html, "about:reader?url=" + mReaderOriginUrl, {}, false);
    mReaderModeActive = true;
    SyncChromeState();
    return true;
  }
  if (!mReaderOriginHtml.empty()) {
    act->loadHtml(mReaderOriginHtml, mReaderOriginUrl, {}, false);
  }
  mReaderModeActive = false;
  SyncChromeState();
  return true;
}

bool BrowserChromeWindow::exportActiveTabPdf(const std::string& path) const {
  const BrowserTab* act = mEngine.activeTab();
  return act && act->exportPdf(path);
}

std::string BrowserChromeWindow::statusBarText() const {
  const BrowserTab* act = mEngine.activeTab();
  return act ? act->hoveredLinkUrl() : "";
}

bool BrowserChromeWindow::open(std::string_view title) {
  if (mEngine.tabs().empty()) mEngine.openTab("about:home");
  bool ok = mWindow->open(mWidth, mHeight, title);
  SyncChromeState();
  if (ok) renderFrame();
  return ok;
}

void BrowserChromeWindow::close() {
  if (mWindow) mWindow->close();
}

bool BrowserChromeWindow::isOpen() const noexcept {
  return mWindow && mWindow->isOpen();
}

void BrowserChromeWindow::renderFrame() {
  SyncChromeState();
  webrender::DisplayListBuilder dl({0, 1}, {static_cast<float>(mWidth),
                                            static_cast<float>(kChromeHeight)});
  dl.pushRect({0, 0, static_cast<float>(mWidth), static_cast<float>(kChromeHeight)},
              webrender::ColorF::fromU8(43, 42, 51));
  mTabStrip.paint(dl);
  mBackBtn.paint(dl);
  mFwdBtn.paint(dl);
  mReloadBtn.paint(dl);
  mUrlBar.paint(dl);

  webrender::swgl::Framebuffer chromeFb(mWidth, kChromeHeight);
  mChromeRenderer.render(dl.finalize(1), chromeFb, webrender::ColorF::fromU8(43, 42, 51));

  // Композитим Chrome сверху + активный контент снизу в единый Framebuffer окна
  mWindowFb.clear(webrender::ColorF::white());
  webrender::swgl::BlitRgba(
      mWindowFb, {0, 0, static_cast<float>(mWidth), static_cast<float>(kChromeHeight)},
      chromeFb.data(), chromeFb.width(), chromeFb.height(), {}, 1.0f, {});
  if (BrowserTab* active = mEngine.activeTab()) {
    const auto& contentFb = active->framebuffer();
    webrender::swgl::BlitRgba(
        mWindowFb,
        {0, static_cast<float>(kChromeHeight),
         static_cast<float>(contentFb.width()),
         static_cast<float>(contentFb.height())},
        contentFb.data(), contentFb.width(), contentFb.height(), {}, 1.0f, {});
  }

  // Нижняя наложенная панель Find-in-Page (Ctrl+F) или статус-бар ссылки при наведении
  if (mFindBarVisible) {
    const int barH = 40;
    webrender::DisplayListBuilder fdl({0, 2}, {static_cast<float>(mWidth), static_cast<float>(barH)});
    fdl.pushRect({0, 0, static_cast<float>(mWidth), static_cast<float>(barH)},
                 webrender::ColorF::fromU8(43, 42, 51));
    widget::UiTextInput localFind = mFindInput;
    localFind.bounds = {12.0f, 7.0f, std::min(320.0f, static_cast<float>(mWidth) - 180.0f), 26.0f};
    localFind.paint(fdl);
    std::string st = findStatusText();
    if (!st.empty()) {
      fdl.pushText({localFind.bounds.right() + 12.0f, 13.0f}, st, 12.0f,
                   webrender::ColorF::fromU8(220, 220, 235));
    }
    webrender::swgl::Framebuffer findFb(mWidth, barH);
    mChromeRenderer.render(fdl.finalize(1), findFb, webrender::ColorF::fromU8(43, 42, 51));
    webrender::swgl::BlitRgba(
        mWindowFb,
        {0, static_cast<float>(mHeight - barH), static_cast<float>(mWidth), static_cast<float>(barH)},
        findFb.data(), findFb.width(), findFb.height(), {}, 1.0f, {});
  } else if (std::string hoverUrl = statusBarText(); !hoverUrl.empty()) {
    const int sbH = 22;
    const int sbW = std::min(mWidth, std::max(120, static_cast<int>(hoverUrl.size() * 8 + 20)));
    webrender::DisplayListBuilder sdl({0, 3}, {static_cast<float>(sbW), static_cast<float>(sbH)});
    sdl.pushRect({0, 0, static_cast<float>(sbW), static_cast<float>(sbH)},
                 webrender::ColorF::fromU8(34, 34, 42));
    sdl.pushText({6.0f, 5.0f}, hoverUrl, 11.0f, webrender::ColorF::fromU8(215, 215, 230));
    webrender::swgl::Framebuffer sbFb(sbW, sbH);
    mChromeRenderer.render(sdl.finalize(1), sbFb, webrender::ColorF::fromU8(34, 34, 42));
    webrender::swgl::BlitRgba(
        mWindowFb,
        {0, static_cast<float>(mHeight - sbH), static_cast<float>(sbW), static_cast<float>(sbH)},
        sbFb.data(), sbFb.width(), sbFb.height(), {}, 0.95f, {});
  }

  if (mWindow) mWindow->present(mWindowFb);
}

void BrowserChromeWindow::HandleMouse(const widget::MouseEvent& ev) {
  if (ev.y < static_cast<float>(kChromeHeight)) {
    if (mTabStrip.handleMouse(ev)) return;
    if (mBackBtn.handleMouse(ev)) return;
    if (mFwdBtn.handleMouse(ev)) return;
    if (mReloadBtn.handleMouse(ev)) return;
    mUrlBar.handleMouse(ev);
    return;
  }
  mUrlBar.focused = false;
  BrowserTab* active = mEngine.activeTab();
  if (!active) return;

  float contentY = ev.y - static_cast<float>(kChromeHeight);
  if (ev.kind == widget::MouseEventKind::Move) {
    active->handleMouseMove(ev.x, contentY);
  } else if (ev.kind == widget::MouseEventKind::Wheel) {
    active->scrollBy(ev.wheelDeltaX, ev.wheelDeltaY);
  } else if (ev.kind == widget::MouseEventKind::Up && ev.button == 0) {
    if (auto href = active->handleClick(ev.x, contentY); href.has_value()) {
      mEngine.navigate(*href, active);
    }
  }
}

void BrowserChromeWindow::HandleKey(const widget::KeyEvent& ev) {
  // Стандартные горячие клавиши Mozilla Firefox (Ctrl+T/W/L/R/F/P/Shift+P/Alt+R/+/-/0, Alt+Left/Right)
  if (ev.pressed && ev.ctrl && ev.code == widget::KeyCode::Character && !ev.text.empty()) {
    char ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ev.text[0])));
    if (ch == 'f') {
      openFindBar();
      return;
    }
    if (ch == 'p' && ev.shift) {
      mEngine.openPrivateTab("about:privatebrowsing");
      mUrlBar.focused = true;
      SyncChromeState();
      return;
    }
    if (ch == 'r' && ev.alt) {
      toggleReaderMode();
      return;
    }
    if (ch == 't') {
      mEngine.openTab("about:home");
      mUrlBar.focused = true;
      SyncChromeState();
      return;
    }
    if (ch == 'w') {
      if (auto* act = mEngine.activeTab()) {
        mEngine.closeTab(act->id());
        if (mEngine.tabs().empty()) mEngine.openTab("about:home");
        SyncChromeState();
      }
      return;
    }
    if (ch == 'l') {
      mUrlBar.focused = true;
      return;
    }
    if (ch == 'r') {
      mEngine.reload();
      SyncChromeState();
      return;
    }
    if (ch == '+' || ch == '=') {
      if (auto* act = mEngine.activeTab()) {
        float curZoom = act->compositor().apz().zoom();
        act->compositor().apz().setZoom(curZoom * 1.1f);
      }
      return;
    }
    if (ch == '-') {
      if (auto* act = mEngine.activeTab()) {
        float curZoom = act->compositor().apz().zoom();
        act->compositor().apz().setZoom(curZoom / 1.1f);
      }
      return;
    }
    if (ch == '0') {
      if (auto* act = mEngine.activeTab()) {
        act->compositor().apz().setZoom(1.0f);
      }
      return;
    }
  }
  if (ev.pressed && ev.alt && ev.code == widget::KeyCode::ArrowLeft) {
    mEngine.goBack();
    SyncChromeState();
    return;
  }
  if (ev.pressed && ev.alt && ev.code == widget::KeyCode::ArrowRight) {
    mEngine.goForward();
    SyncChromeState();
    return;
  }

  if (mFindBarVisible) {
    if (ev.pressed && ev.code == widget::KeyCode::Escape) {
      closeFindBar();
      return;
    }
    if (ev.pressed && ev.code == widget::KeyCode::Enter && ev.shift && mEngine.activeTab()) {
      mEngine.activeTab()->finder().prevMatch();
      return;
    }
    if (mFindInput.handleKey(ev)) return;
  }

  if (mUrlBar.handleKey(ev)) return;
  if (ev.code == widget::KeyCode::PageDown && mEngine.activeTab()) {
    mEngine.activeTab()->scrollBy(0.0f, 300.0f);
  } else if (ev.code == widget::KeyCode::PageUp && mEngine.activeTab()) {
    mEngine.activeTab()->scrollBy(0.0f, -300.0f);
  }
}

bool BrowserChromeWindow::stepEvents() {
  if (!mWindow || !mWindow->isOpen()) return false;
  bool alive = mWindow->pollEvents(
      [this](const widget::MouseEvent& ev) { HandleMouse(ev); },
      [this](const widget::KeyEvent& ev) { HandleKey(ev); });
  if (alive) renderFrame();
  return alive;
}

}  // namespace chrome
