/* MPL 2.0 - js/dom_bridge
 *
 * WebIDL-мост между JS-движком (src/js/) и живым DOM (src/dom/):
 * проецирует window, document, Element, Text, Event, classList, style,
 * Canvas2DContext, localStorage, sessionStorage, history и console в js::Runtime.
 */
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "dom/dom.hpp"
#include "js/vm.hpp"
#include "media/web_audio.hpp"
#include "security/isolation_and_webauthn.hpp"
#include "storage/indexed_db.hpp"

namespace js {

struct FetchRequest {
  std::string url;
  std::string method{"GET"};
  std::vector<std::pair<std::string, std::string>> headers;
  std::string body;
};

struct FetchResponse {
  bool ok{false};
  uint16_t status{0};
  std::string statusText;
  std::string url;
  std::vector<std::pair<std::string, std::string>> headers;
  std::string body;
  std::string error;
};

using FetchHandler = std::function<FetchResponse(const FetchRequest&)>;
using LayoutRectQuery =
    std::function<std::optional<std::array<float, 4>>(const dom::Element*)>;
using PngEncoderFn = std::function<std::vector<uint8_t>(
    int width, int height, const std::vector<uint8_t>& rgba)>;
using PermissionQueryFn =
    std::function<std::string(std::string_view origin, std::string_view permission)>;

struct BlobRecord {
  std::string type;
  std::vector<uint8_t> bytes;
};

struct ServiceWorkerRegistrationState {
  std::string scope;
  std::string scriptUrl;
  bool active{false};
  std::shared_ptr<Runtime> workerRuntime;
  JsObject* fetchHandler{nullptr};
};

class DomBridge {
 public:
  DomBridge(Runtime& rt, dom::Window& window);
  ~DomBridge();

  // Подключение сетевого обработчика для глобальной функции fetch().
  void setFetchHandler(FetchHandler handler) { mFetchHandler = std::move(handler); }
  // Подключение запроса геометрии Gecko Layout для Element.getBoundingClientRect().
  void setLayoutRectQuery(LayoutRectQuery query) { mLayoutRectQuery = std::move(query); }
  // Подключение PNG-кодера для HTMLCanvasElement.toDataURL().
  void setPngEncoder(PngEncoderFn encoder) { mPngEncoder = std::move(encoder); }
  // Подключение проверки разрешений браузера для navigator.permissions / clipboard.
  void setPermissionQueryHandler(PermissionQueryFn fn) {
    mPermissionQuery = std::move(fn);
  }
  // Установка Cross-Origin Isolation (COOP+COEP) и Permissions-Policy документа.
  void setCrossOriginIsolated(bool isolated);
  void setPermissionsPolicy(const security::PermissionsPolicy& policy) {
    mPermissionsPolicy = policy;
  }
  security::webauthn::WebAuthnAuthenticator& webAuthn() { return *mWebAuthn; }

  // Получить или создать кэшированную JS-обёртку для DOM-узла (сохраняет ===).
  JsObject* wrapNode(dom::Node* node);
  JsObject* wrapElement(dom::Element* el);
  JsObject* wrapEvent(dom::Event& ev);
  JsObject* wrapCanvas2D(dom::Canvas2DContext* ctx);

  // Выполнить все <script>-блоки документа (classic, importmap, module) и дренировать микротаски + таймеры.
  std::vector<EvalResult> executeDocumentScripts(bool runTimers = true);
  // Выполнить ES-модуль (<script type="module">) с резолвингом import/export и кэшированием графа.
  EvalResult EvaluateEsModule(std::string_view code, std::string_view moduleUrl = "");

 private:
  void InstallWindowBindings();
  void InstallWebPlatformApis();
  void InstallWorkersAndRealtimeApis();
  void InstallStreamsXhrAndSseApis();
  void InstallModernPlatformApis();
  void InstallDialogAndPopoverMethods(JsObject* obj, dom::Element* el);
  std::optional<FetchResponse> TryServiceWorkerFetch(const FetchRequest& req);
  std::optional<std::string> ResolveScriptSource(std::string_view url);
  JsObject* BuildDocumentObject();
  JsObject* BuildStorageObject(dom::Storage& storage);
  JsObject* BuildHistoryObject(dom::History& history);
  JsObject* BuildStyleProxy(dom::Element* el);
  JsObject* BuildClassListProxy(dom::Element* el);
  JsObject* BuildDatasetProxy(dom::Element* el);
  std::shared_ptr<media::MediaPlaybackController> GetOrCreateMediaController(
      dom::Element* el);
  void LoadMediaSourceForElement(dom::Element* el);

  Runtime& mRt;
  dom::Window& mWindow;
  FetchHandler mFetchHandler;
  LayoutRectQuery mLayoutRectQuery;
  PngEncoderFn mPngEncoder;
  PermissionQueryFn mPermissionQuery;
  std::unordered_map<dom::Node*, JsObject*> mNodeCache;
  std::shared_ptr<std::unordered_map<dom::Node*, std::unique_ptr<dom::Node>>>
      mDetachedPool;
  std::vector<std::shared_ptr<dom::MutationObserver>> mOwnedObservers;
  std::shared_ptr<storage::idb::IdbFactory> mIdbFactory;
  std::shared_ptr<std::unordered_map<std::string, BlobRecord>> mBlobRegistry;
  std::shared_ptr<std::unordered_map<std::string, std::unordered_map<std::string, FetchResponse>>>
      mCacheStorage;
  std::shared_ptr<std::vector<std::shared_ptr<ServiceWorkerRegistrationState>>>
      mServiceWorkers;
  std::unordered_map<const dom::Element*, std::shared_ptr<media::MediaPlaybackController>>
      mMediaControllers;
  std::shared_ptr<std::string> mClipboardText;
  bool mCrossOriginIsolated{false};
  security::PermissionsPolicy mPermissionsPolicy;
  std::shared_ptr<security::webauthn::WebAuthnAuthenticator> mWebAuthn;
  std::unordered_map<std::string, std::string> mImportMap;
  std::unordered_map<std::string, JsObject*> mModuleCache;
  JsObject* mSelectionObj{nullptr};
  std::vector<std::function<void()>> mCleanupHooks;
};

}  // namespace js
