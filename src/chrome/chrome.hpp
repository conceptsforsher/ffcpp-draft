/* MPL 2.0 - chrome/chrome
 *
 * Верхний слой браузера Firefox Chrome (архитектурный аналог browser/components/,
 * toolkit/components/places/, toolkit/components/antitracking/, devtools/):
 *   - PlacesDatabase (закладки, история, визиты, алгоритм frecency, AwesomeBar)
 *   - TrackingProtection & PermissionManager
 *   - DevToolsInspector (DOM, Box Model, Computed Styles, Console, Network Log)
 *   - Встроенные страницы about:home, about:blank, about:version, about:networking, about:config, about:memory
 *   - BrowserTab, BrowserEngine (TabBrowser + SessionStore JSON) — полный конвейер
 *     Necko HTTP/Cookie/Cache -> HTML5 DOM -> JS -> Stylo -> Layout -> Compositor/WebRender
 *   - BrowserChromeWindow (панель вкладок + адресная строка + навигация + контент)
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "chrome/reader_and_find.hpp"
#include "compositor/compositor.hpp"
#include "dom/a11y_tree.hpp"
#include "dom/dom.hpp"
#include "dom/html_parser.hpp"
#include "js/dom_bridge.hpp"
#include "js/vm.hpp"
#include "layout/layout_engine.hpp"
#include "network/cache/http_cache.hpp"
#include "network/cookie/cookie_service.hpp"
#include "network/http/http_client.hpp"
#include "network/mime/mime_sniffer.hpp"
#include "network/url/standard_url.hpp"
#include "platform/encoding/encoding_rs.hpp"
#include "platform/prefs/preferences.hpp"
#include "security/cors_sri.hpp"
#include "security/csp.hpp"
#include "security/isolation_and_webauthn.hpp"
#include "security/referrer_policy.hpp"
#include "security/site_security.hpp"
#include "security/url_classifier.hpp"
#include "style/stylist.hpp"
#include "webrender/pdf_export.hpp"
#include "widget/widget.hpp"

namespace chrome {

//-----------------------------------------------------------------------------
// PlacesDatabase (закладки, история, frecency, AwesomeBar)
//-----------------------------------------------------------------------------

struct BookmarkEntry {
  uint64_t id{0};
  std::string title;
  std::string url;
  std::string folder{"Bookmarks Toolbar"};
  std::vector<std::string> tags;
  int64_t createdAtSec{0};
};

struct HistoryEntry {
  std::string url;
  std::string title;
  uint32_t visitCount{0};
  int64_t lastVisitSec{0};
  double frecency{0.0};
};

struct UrlbarSuggestion {
  std::string url;
  std::string title;
  std::string source;  // "history", "bookmark", "about"
  double score{0.0};
};

class PlacesDatabase {
 public:
  uint64_t addBookmark(std::string title, std::string url,
                       std::string folder = "Bookmarks Toolbar",
                       std::vector<std::string> tags = {});
  bool removeBookmark(uint64_t id);
  std::vector<BookmarkEntry> bookmarksInFolder(std::string_view folder) const;
  const std::vector<BookmarkEntry>& allBookmarks() const noexcept { return mBookmarks; }

  void recordVisit(std::string_view url, std::string_view title,
                   int64_t nowSec = 0, bool typed = false);
  std::vector<HistoryEntry> topSites(size_t limit = 8) const;
  const std::unordered_map<std::string, HistoryEntry>& history() const noexcept {
    return mHistory;
  }

  // Автодополнение AwesomeBar с ранжированием по frecency.
  std::vector<UrlbarSuggestion> autocomplete(std::string_view query,
                                             size_t limit = 8) const;

  // Персистентная сериализация/загрузка закладок и истории в JSON (places.json).
  std::string saveJson() const;
  bool loadJson(std::string_view json);

 private:
  uint64_t mNextBookmarkId{1};
  std::vector<BookmarkEntry> mBookmarks;
  std::unordered_map<std::string, HistoryEntry> mHistory;
};

//-----------------------------------------------------------------------------
// TrackingProtection, PermissionManager, NetworkLog, DevTools
//-----------------------------------------------------------------------------

class TrackingProtection {
 public:
  TrackingProtection();
  bool enabled{true};
  bool shouldBlock(std::string_view url, std::string_view firstPartyHost = "") const;
  void addBlockedDomain(std::string domain);
  uint64_t blockedCount() const noexcept { return mBlockedCount; }

 private:
  std::vector<std::string> mBlocklist;
  mutable uint64_t mBlockedCount{0};
};

enum class PermissionState : uint8_t { Prompt = 0, Allow, Deny };

class PermissionManager {
 public:
  void set(std::string_view origin, std::string_view permission, PermissionState state);
  PermissionState get(std::string_view origin, std::string_view permission) const;
  static std::string toW3cStateString(PermissionState state);

  // Персистентная сериализация/загрузка разрешений в JSON (permissions.json).
  std::string saveJson() const;
  bool loadJson(std::string_view json);

 private:
  std::unordered_map<std::string, PermissionState> mPerms;
};

struct NetworkLogEntry {
  std::string method{"GET"};
  std::string url;
  uint16_t status{0};
  size_t bytesReceived{0};
  bool fromCache{false};
  bool blockedByTracker{false};
  double durationMs{0.0};
};

//-----------------------------------------------------------------------------
// DownloadManager (аналог toolkit/components/downloads/ в Mozilla Firefox)
//-----------------------------------------------------------------------------

enum class DownloadState : uint8_t {
  InProgress = 0,
  Completed,
  Failed,
  Cancelled,
};

struct DownloadItem {
  uint64_t id{0};
  std::string url;
  std::string finalUrl;
  std::string targetPath;
  std::string mimeType;
  uint16_t httpStatus{0};
  size_t bytesReceived{0};
  DownloadState state{DownloadState::InProgress};
  std::string error;
};

class DownloadManager {
 public:
  DownloadItem download(
      std::string_view url, const std::string& targetPath,
      network::http::HttpClient& client,
      network::cookie::CookieService& cookies,
      const TrackingProtection* tracking = nullptr,
      const security::safebrowsing::UrlClassifierService* safeBrowsing = nullptr);

  const std::vector<DownloadItem>& downloads() const noexcept { return mItems; }
  std::optional<DownloadItem> findById(uint64_t id) const;
  bool removeDownload(uint64_t id);
  void clearCompleted();

 private:
  uint64_t mNextId{1};
  std::vector<DownloadItem> mItems;
};

//-----------------------------------------------------------------------------
// OriginAttributes — Multi-Account Containers, Private Browsing и dFPI
// (архитектурный перевод caps/OriginAttributes.h из Mozilla Firefox)
//-----------------------------------------------------------------------------

inline constexpr uint32_t kContainerDefault = 0;
inline constexpr uint32_t kContainerPersonal = 1;
inline constexpr uint32_t kContainerWork = 2;
inline constexpr uint32_t kContainerBanking = 3;
inline constexpr uint32_t kContainerShopping = 4;

struct OriginAttributes {
  uint32_t userContextId{kContainerDefault};
  uint32_t privateBrowsingId{0};
  std::string partitionKey;  // Total Cookie Protection (dFPI), напр. "(https,example.com)"

  bool isPrivate() const noexcept { return privateBrowsingId > 0; }
  bool operator==(const OriginAttributes&) const = default;
  std::string suffix() const;
  std::string cookieStoreId() const;
};

//-----------------------------------------------------------------------------
// Вкладка браузера (BrowserTab) и контроллер (BrowserEngine)
//-----------------------------------------------------------------------------

struct NavigationResult {
  bool ok{false};
  uint16_t httpStatus{0};
  std::string finalUrl;
  std::string title;
  std::string mimeType;
  std::string error;
};

// Точки расширения BrowserEngine для WebExtensions (webRequest и content_scripts).
struct BeforeRequestDecision {
  bool cancel{false};
  std::string redirectUrl;
};
using BeforeRequestHook = std::function<BeforeRequestDecision(std::string_view url)>;
using DocumentLoadedHook = std::function<void(class BrowserTab& tab)>;

class BrowserTab {
 public:
  BrowserTab(uint64_t id, int width, int height,
             OriginAttributes originAttrs = {});

  uint64_t id() const noexcept { return mId; }
  const OriginAttributes& originAttributes() const noexcept { return mOriginAttrs; }
  bool isPrivate() const noexcept { return mOriginAttrs.isPrivate(); }
  uint32_t userContextId() const noexcept { return mOriginAttrs.userContextId; }
  const std::string& url() const noexcept { return mWindow.document().url; }
  std::string title() const { return mWindow.document().title(); }

  void resize(int width, int height);
  void setFetchHandler(js::FetchHandler handler);
  void setPermissionQueryHandler(js::PermissionQueryFn handler);
  void loadHtml(std::string_view html, std::string_view url,
                const std::vector<std::string>& extraCss = {},
                bool executeScripts = true,
                const std::vector<std::string>& cspHeaders = {},
                const std::vector<std::string>& cspReportOnlyHeaders = {},
                security::ReferrerPolicy headerReferrerPolicy = security::ReferrerPolicy::Empty);

  // Пересчёт стилей, раскладки и композитинг кадра в Swapchain.
  compositor::CompositeResult updateAndRender();

  // Выполнение произвольного JS в контексте вкладки с обновлением экрана.
  js::Runtime& ensureJsRuntime();
  js::EvalResult evalJs(std::string_view code, bool rerender = true);

  // Интерактивность: клик (фокус + переход по <a>), движение мыши (:hover), прокрутка, анимации.
  std::optional<std::string> handleClick(float x, float y);
  bool handleMouseMove(float x, float y);
  const std::string& hoveredLinkUrl() const noexcept { return mHoveredLinkUrl; }
  size_t tickAnimations(float elapsedSeconds);
  size_t tickTransitions(float elapsedSeconds);
  void scrollBy(float dx, float dy);
  size_t findInPage(std::string_view needle) const;
  size_t findInPageDetailed(std::string_view needle, const FindOptions& opts = {});
  FindInPageController& finder() noexcept { return mFinder; }
  const FindInPageController& finder() const noexcept { return mFinder; }
  ReaderArticle extractReaderArticle() const;

  // Инспекция (DevTools / --dump-dom / --screenshot / --print-to-pdf / Accessibility Inspector).
  std::string dumpDom() const;
  std::string dumpAccessibilityTreeJson() const;
  std::string inspectBoxModel(std::string_view selector) const;
  bool saveScreenshotPng(const std::string& path) const;
  bool saveScreenshotPpm(const std::string& path) const;
  webrender::pdf::PdfExportResult exportPdfBytes(
      const webrender::pdf::PdfPageOptions& opts = {}) const;
  bool exportPdf(const std::string& path,
                 const webrender::pdf::PdfPageOptions& opts = {}) const;

  security::csp::CspContext& csp() noexcept { return mCsp; }
  const security::csp::CspContext& csp() const noexcept { return mCsp; }
  security::ReferrerPolicy referrerPolicy() const noexcept { return mReferrerPolicy; }
  void setReferrerPolicy(security::ReferrerPolicy p) noexcept { mReferrerPolicy = p; }
  const security::CrossOriginIsolationState& isolationState() const noexcept {
    return mIsolation;
  }
  void setIsolationState(const security::CrossOriginIsolationState& st) {
    mIsolation = st;
    if (mDomBridge) mDomBridge->setCrossOriginIsolated(mIsolation.isCrossOriginIsolated());
  }
  bool isCrossOriginIsolated() const noexcept { return mIsolation.isCrossOriginIsolated(); }
  const security::PermissionsPolicy& permissionsPolicy() const noexcept {
    return mPermissionsPolicy;
  }
  void setPermissionsPolicy(const security::PermissionsPolicy& pp) {
    mPermissionsPolicy = pp;
    if (mDomBridge) mDomBridge->setPermissionsPolicy(mPermissionsPolicy);
  }

  dom::Window& window() noexcept { return mWindow; }
  const dom::Window& window() const noexcept { return mWindow; }
  layout::PresShell& presShell() noexcept { return mPresShell; }
  const layout::PresShell& presShell() const noexcept { return mPresShell; }
  compositor::CompositorBridge& compositor() noexcept { return mCompositor; }
  const compositor::CompositorBridge& compositor() const noexcept { return mCompositor; }
  const webrender::swgl::Framebuffer& framebuffer() const noexcept {
    return mCompositor.frontBuffer();
  }

 private:
  uint64_t mId{0};
  int mWidth{1280};
  int mHeight{720};
  OriginAttributes mOriginAttrs;
  dom::Window mWindow;
  std::unique_ptr<js::Runtime> mJsRuntime;
  std::unique_ptr<js::DomBridge> mDomBridge;
  style::Stylist mStylist;
  layout::PresShell mPresShell;
  compositor::CompositorBridge mCompositor;
  security::csp::CspContext mCsp;
  security::ReferrerPolicy mReferrerPolicy{
      security::ReferrerPolicy::StrictOriginWhenCrossOrigin};
  security::CrossOriginIsolationState mIsolation;
  security::PermissionsPolicy mPermissionsPolicy;
  js::FetchHandler mFetchHandler;
  js::PermissionQueryFn mPermissionQueryHandler;
  FindInPageController mFinder;
  std::string mHoveredLinkUrl;
};

class BrowserEngine {
 public:
  BrowserEngine(int viewportW = 1280, int viewportH = 720);

  // Управление вкладками (TabBrowser: обычные, приватные и контейнерные вкладки).
  BrowserTab* openTab(std::string_view initialUrl = "about:home");
  BrowserTab* openPrivateTab(std::string_view initialUrl = "about:privatebrowsing");
  BrowserTab* openContainerTab(uint32_t userContextId,
                               std::string_view initialUrl = "about:home");
  bool closeTab(uint64_t tabId);
  bool selectTab(uint64_t tabId);
  BrowserTab* activeTab() noexcept;
  const BrowserTab* activeTab() const noexcept;
  const std::vector<std::unique_ptr<BrowserTab>>& tabs() const noexcept { return mTabs; }
  size_t privateTabCount() const noexcept;
  void clearPrivateBrowsingData();

  // Полная загрузка URL в активную или указанную вкладку (http/https/file/data/about).
  NavigationResult navigate(std::string_view url, BrowserTab* targetTab = nullptr);
  NavigationResult goBack(BrowserTab* targetTab = nullptr);
  NavigationResult goForward(BrowserTab* targetTab = nullptr);
  NavigationResult reload(BrowserTab* targetTab = nullptr);

  void resize(int width, int height);

  // SessionStore (сериализация и восстановление всех вкладок в JSON).
  std::string saveSessionJson() const;
  bool restoreSessionJson(std::string_view json);

  // Полная персистентность профиля (prefs.js, sessionstore.json, places.json, cookies.json).
  bool loadProfile(const std::string& profileDir);
  bool saveProfile(const std::string& profileDir) const;

  // Загрузка файла по URL (http/https/data/file) через DownloadManager.
  DownloadItem downloadUrl(std::string_view url, const std::string& targetPath);

  // Генератор встроенных страниц about:*.
  std::string renderAboutPage(std::string_view aboutUrl) const;

  // Подсистемы браузера.
  PlacesDatabase& places() noexcept { return mPlaces; }
  const PlacesDatabase& places() const noexcept { return mPlaces; }
  TrackingProtection& trackingProtection() noexcept { return mTracking; }
  PermissionManager& permissions() noexcept { return mPermissions; }
  network::cookie::CookieService& cookies() noexcept { return mCookies; }
  network::cookie::CookieService& cookiesForTab(const BrowserTab& tab);
  network::cookie::CookieService& cookiesForOriginAttributes(const OriginAttributes& oa);
  network::cookie::CookieService& thirdPartyPartitionCookies(
      const OriginAttributes& oa, std::string_view topLevelSite);
  network::cache::HttpCacheStorage& httpCache() noexcept { return mHttpCache; }
  network::cache::HttpCacheStorage& httpCacheForTab(const BrowserTab& tab) noexcept;
  network::http::HttpClient& httpClient() noexcept { return mHttpClient; }
  const network::http::HttpClient& httpClient() const noexcept { return mHttpClient; }
  DownloadManager& downloads() noexcept { return mDownloads; }
  const DownloadManager& downloads() const noexcept { return mDownloads; }
  security::HstsService& hsts() noexcept { return mHsts; }
  const security::HstsService& hsts() const noexcept { return mHsts; }
  security::PasswordManager& passwords() noexcept { return mPasswords; }
  const security::PasswordManager& passwords() const noexcept { return mPasswords; }
  security::safebrowsing::UrlClassifierService& safeBrowsing() noexcept {
    return mSafeBrowsing;
  }
  const security::safebrowsing::UrlClassifierService& safeBrowsing() const noexcept {
    return mSafeBrowsing;
  }
  const std::vector<NetworkLogEntry>& networkLog() const noexcept { return mNetworkLog; }
  std::unordered_map<std::string, std::string>& preferences() noexcept { return mPrefs; }
  const std::unordered_map<std::string, std::string>& preferences() const noexcept {
    return mPrefs;
  }
  void setProxyConfig(const network::http::ProxyConfig& proxy) {
    auto opts = mHttpClient.Options();
    opts.proxy = proxy;
    mHttpClient.SetOptions(opts);
  }
  platform::Preferences& libpref() noexcept { return mLibPref; }
  const platform::Preferences& libpref() const noexcept { return mLibPref; }

  // Регистрация хуков перехвата запросов и пост-загрузки документа (WebExtensions).
  void addBeforeRequestHook(BeforeRequestHook hook);
  void addDocumentLoadedHook(DocumentLoadedHook hook);
  bool isJavascriptEnabled() const noexcept;
  bool isTrackingProtectionEnabled() const noexcept;
  bool isDfpiEnabled() const noexcept;

 private:
  BrowserTab* OpenTabWithAttributes(std::string_view initialUrl,
                                    OriginAttributes originAttrs);
  std::string ResolveRelativeUrl(std::string_view baseUrl, std::string_view rel) const;
  BeforeRequestDecision RunBeforeRequestHooks(std::string_view url) const;
  void NotifyDocumentLoaded(BrowserTab& tab);
  std::string DecodeTextPayload(std::string_view rawBytes,
                                std::string_view charsetHint) const;
  std::string LoadSniffedPayload(
      BrowserTab& tab, std::string_view rawBytes, std::string_view url,
      std::string_view hintMime, std::string_view charsetHint, bool jsEnabled,
      bool fetchSubresources, bool allowSniff = true,
      const std::vector<std::string>& cspHeaders = {},
      const std::vector<std::string>& cspReportOnlyHeaders = {},
      security::ReferrerPolicy headerReferrerPolicy = security::ReferrerPolicy::Empty);
  js::FetchResponse HandleJsFetch(BrowserTab& tab, const js::FetchRequest& req);
  std::vector<std::string> FetchLinkedStylesheets(
      const dom::Document& doc, std::string_view baseUrl,
      const security::csp::CspContext* csp = nullptr);
  bool FetchAndDecodeImages(BrowserTab& tab, std::string_view baseUrl);

  int mViewportW{1280};
  int mViewportH{720};
  uint64_t mNextTabId{1};
  size_t mActiveIdx{0};
  std::vector<std::unique_ptr<BrowserTab>> mTabs;

  PlacesDatabase mPlaces;
  TrackingProtection mTracking;
  PermissionManager mPermissions;
  network::cookie::CookieService mCookies;
  std::unordered_map<uint32_t, network::cookie::CookieService> mContainerCookies;
  network::cookie::CookieService mPrivateCookies;
  std::unordered_map<std::string, network::cookie::CookieService> mPartitionedCookies;
  std::unordered_map<std::string, network::cookie::CookieService> mPrivatePartitionedCookies;
  network::cache::HttpCacheStorage mHttpCache;
  network::cache::HttpCacheStorage mPrivateHttpCache;
  network::http::HttpClient mHttpClient;
  DownloadManager mDownloads;
  security::HstsService mHsts;
  security::PasswordManager mPasswords;
  security::safebrowsing::UrlClassifierService mSafeBrowsing;
  std::vector<NetworkLogEntry> mNetworkLog;
  std::unordered_map<std::string, std::string> mPrefs;
  platform::Preferences mLibPref;
  std::vector<BeforeRequestHook> mBeforeRequestHooks;
  std::vector<DocumentLoadedHook> mDocumentLoadedHooks;
};

//-----------------------------------------------------------------------------
// BrowserChromeWindow — полноценное окно браузера (вкладки + URL bar + контент)
//-----------------------------------------------------------------------------

class BrowserChromeWindow {
 public:
  static constexpr int kChromeHeight = 76;

  BrowserChromeWindow(int width = 1280, int height = 720,
                      bool preferHeadless = false);

  bool open(std::string_view title = "Firefox C++");
  void close();
  bool isOpen() const noexcept;

  BrowserEngine& engine() noexcept { return mEngine; }
  widget::PlatformWindow& platformWindow() noexcept { return *mWindow; }

  // Интерактивные функции Firefox Chrome UI (Find-in-Page, Reader Mode, PDF, Status Bar).
  void openFindBar();
  void closeFindBar();
  bool isFindBarVisible() const noexcept { return mFindBarVisible; }
  std::string findQuery() const { return mFindInput.text; }
  std::string findStatusText() const;
  bool toggleReaderMode();
  bool isReaderModeActive() const noexcept { return mReaderModeActive; }
  bool exportActiveTabPdf(const std::string& path) const;
  std::string statusBarText() const;

  void renderFrame();
  bool stepEvents();

 private:
  void LayoutChromeWidgets();
  void SyncChromeState();
  void HandleMouse(const widget::MouseEvent& ev);
  void HandleKey(const widget::KeyEvent& ev);

  int mWidth{1280};
  int mHeight{720};
  BrowserEngine mEngine;
  std::unique_ptr<widget::PlatformWindow> mWindow;
  webrender::Renderer mChromeRenderer;
  webrender::swgl::Framebuffer mWindowFb;

  widget::UiTabStrip mTabStrip;
  widget::UiButton mBackBtn;
  widget::UiButton mFwdBtn;
  widget::UiButton mReloadBtn;
  widget::UiTextInput mUrlBar;
  widget::UiTextInput mFindInput;
  bool mFindBarVisible{false};
  bool mReaderModeActive{false};
  std::string mReaderOriginUrl;
  std::string mReaderOriginHtml;
};

}  // namespace chrome
