/* MPL 2.0 - js/dom_bridge
 *
 * WebIDL-мост между JS-движком (src/js/) и живым DOM (src/dom/):
 * проецирует window, document, Element, Text, Event, classList, style,
 * Canvas2DContext, localStorage, sessionStorage, history и console в js::Runtime.
 */
#pragma once

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "dom/dom.hpp"
#include "js/vm.hpp"

namespace js {

class DomBridge {
 public:
  DomBridge(Runtime& rt, dom::Window& window);

  // Получить или создать кэшированную JS-обёртку для DOM-узла (сохраняет ===).
  JsObject* wrapNode(dom::Node* node);
  JsObject* wrapElement(dom::Element* el);
  JsObject* wrapEvent(dom::Event& ev);
  JsObject* wrapCanvas2D(dom::Canvas2DContext* ctx);

  // Выполнить все <script>-блоки документа и дренировать микротаски + таймеры.
  std::vector<EvalResult> executeDocumentScripts(bool runTimers = true);

 private:
  void InstallWindowBindings();
  JsObject* BuildDocumentObject();
  JsObject* BuildStorageObject(dom::Storage& storage);
  JsObject* BuildHistoryObject(dom::History& history);
  JsObject* BuildStyleProxy(dom::Element* el);
  JsObject* BuildClassListProxy(dom::Element* el);

  Runtime& mRt;
  dom::Window& mWindow;
  std::unordered_map<dom::Node*, JsObject*> mNodeCache;
  std::shared_ptr<std::unordered_map<dom::Node*, std::unique_ptr<dom::Node>>>
      mDetachedPool;
};

}  // namespace js
