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

  // Получить или создать кэшированную JS-обёртку для DOM-узла (сохраняет ===).
  JsObject* wrapNode(dom::Node* node);
  JsObject* wrapElement(dom::Element* el);
  JsObject* wrapEvent(dom::Event& ev);
  JsObject* wrapCanvas2D(dom::Canvas2DContext* ctx);

  // Выполнить все <script>-блоки документа и дренировать микротаски + таймеры.
  std::vector<EvalResult> executeDocumentScripts(bool runTimers = true);

 private:
  void InstallWindowBindings();
  void InstallWebPlatformApis();
  void InstallWorkersAndRealtimeApis();
  std::optional<FetchResponse> TryServiceWorkerFetch(const FetchRequest& req);
  std::optional<std::string> ResolveScriptSource(std::string_view url);
  JsObject* BuildDocumentObject();
  JsObject* BuildStorageObject(dom::Storage& storage);
  JsObject* BuildHistoryObject(dom::History& history);
  JsObject* BuildStyleProxy(dom::Element* el);
  JsObject* BuildClassListProxy(dom::Element* el);

  Runtime& mRt;
  dom::Window& mWindow;
  FetchHandler mFetchHandler;
  LayoutRectQuery mLayoutRectQuery;
  PngEncoderFn mPngEncoder;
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
  std::vector<std::function<void()>> mCleanupHooks;
};

}  // namespace js
