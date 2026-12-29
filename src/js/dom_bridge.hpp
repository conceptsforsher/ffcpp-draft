/* MPL 2.0 - js/dom_bridge
 *
 * WebIDL-мост между JS-движком (src/js/) и живым DOM (src/dom/):
 * проецирует window, document, Element, Text, Event, classList, style,
 * Canvas2DContext, localStorage, sessionStorage, history и console в js::Runtime.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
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

class DomBridge {
 public:
  DomBridge(Runtime& rt, dom::Window& window);
  ~DomBridge();

  // Подключение сетевого обработчика для глобальной функции fetch().
  void setFetchHandler(FetchHandler handler) { mFetchHandler = std::move(handler); }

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
  JsObject* BuildDocumentObject();
  JsObject* BuildStorageObject(dom::Storage& storage);
  JsObject* BuildHistoryObject(dom::History& history);
  JsObject* BuildStyleProxy(dom::Element* el);
  JsObject* BuildClassListProxy(dom::Element* el);

  Runtime& mRt;
  dom::Window& mWindow;
  FetchHandler mFetchHandler;
  std::unordered_map<dom::Node*, JsObject*> mNodeCache;
  std::shared_ptr<std::unordered_map<dom::Node*, std::unique_ptr<dom::Node>>>
      mDetachedPool;
  std::vector<std::shared_ptr<dom::MutationObserver>> mOwnedObservers;
  std::shared_ptr<storage::idb::IdbFactory> mIdbFactory;
};

}  // namespace js
