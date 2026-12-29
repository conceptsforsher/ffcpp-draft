/* MPL 2.0 - dom
 *
 * Реализация DOM Living Standard, модели событий, Shadow DOM, Selectors API,
 * MutationObserver, Canvas2D и WebIDL-объектов (Window/Location/History/Storage)
 * (перевод архитектуры dom/base/, dom/html/, dom/events/, dom/canvas/ из Gecko).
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

#include "style/stylist.hpp"
#include "style/values/computed/types.hpp"

namespace dom {

class Node;
class Element;
class Document;
class ShadowRoot;
class EventTarget;

//-----------------------------------------------------------------------------
// События DOM (dom/events/Event.cpp, EventDispatcher.cpp)
//-----------------------------------------------------------------------------

enum class EventPhase : uint8_t {
  None = 0,
  Capturing = 1,
  AtTarget = 2,
  Bubbling = 3,
};

struct EventListenerOptions {
  bool capture{false};
  bool once{false};
  bool passive{false};
};

class Event {
 public:
  explicit Event(std::string type, bool bubbles = false, bool cancelable = false)
      : mType(std::move(type)), mBubbles(bubbles), mCancelable(cancelable) {}
  virtual ~Event() = default;

  const std::string& type() const noexcept { return mType; }
  bool bubbles() const noexcept { return mBubbles; }
  bool cancelable() const noexcept { return mCancelable; }
  bool defaultPrevented() const noexcept { return mDefaultPrevented; }
  bool propagationStopped() const noexcept { return mStopPropagation; }
  bool immediatePropagationStopped() const noexcept {
    return mStopImmediatePropagation;
  }

  EventPhase eventPhase() const noexcept { return mPhase; }
  EventTarget* target() const noexcept { return mTarget; }
  EventTarget* currentTarget() const noexcept { return mCurrentTarget; }

  void stopPropagation() noexcept { mStopPropagation = true; }
  void stopImmediatePropagation() noexcept {
    mStopPropagation = true;
    mStopImmediatePropagation = true;
  }
  void preventDefault() noexcept {
    if (mCancelable && !mInPassiveListener) mDefaultPrevented = true;
  }

  // Поля для MouseEvent / KeyboardEvent / CustomEvent
  double clientX{0.0};
  double clientY{0.0};
  int button{0};
  std::string key;
  std::string code;
  std::string detail;

 private:
  friend class EventTarget;
  std::string mType;
  bool mBubbles{false};
  bool mCancelable{false};
  bool mDefaultPrevented{false};
  bool mStopPropagation{false};
  bool mStopImmediatePropagation{false};
  bool mInPassiveListener{false};
  EventPhase mPhase{EventPhase::None};
  EventTarget* mTarget{nullptr};
  EventTarget* mCurrentTarget{nullptr};
};

using EventCallback = std::function<void(Event&)>;

class EventTarget {
 public:
  virtual ~EventTarget() = default;

  uint64_t addEventListener(std::string_view type, EventCallback callback,
                            EventListenerOptions opts = {});
  bool removeEventListener(std::string_view type, uint64_t listenerId);
  void removeAllEventListeners(std::string_view type);

  // Полный алгоритм DOM Event Dispatch: путь (capture) -> target -> bubble.
  bool dispatchEvent(Event& event);

 protected:
  virtual EventTarget* eventParent() const noexcept { return nullptr; }

 private:
  struct ListenerEntry {
    uint64_t id{0};
    EventCallback cb;
    EventListenerOptions opts;
  };
  void InvokeListeners(Event& event, bool capturingPhase);

  uint64_t mNextListenerId{1};
  std::unordered_map<std::string, std::vector<ListenerEntry>> mListeners;
};

//-----------------------------------------------------------------------------
// MutationObserver (dom/base/nsDOMMutationObserver.cpp)
//-----------------------------------------------------------------------------

struct MutationObserverInit {
  bool childList{false};
  bool attributes{false};
  bool characterData{false};
  bool subtree{false};
  bool attributeOldValue{false};
};

struct MutationRecord {
  std::string type;  // "childList", "attributes", "characterData"
  Node* target{nullptr};
  std::string attributeName;
  std::string oldValue;
  std::vector<Node*> addedNodes;
  std::vector<Node*> removedNodes;
};

class MutationObserver {
 public:
  using Callback = std::function<void(const std::vector<MutationRecord>&)>;

  explicit MutationObserver(Callback cb) : mCallback(std::move(cb)) {}
  ~MutationObserver();

  void observe(Node* target, MutationObserverInit options);
  void disconnect();
  std::vector<MutationRecord> takeRecords();
  void deliverPending();

  void setOnEnqueue(std::function<void()> hook) { mOnEnqueue = std::move(hook); }
  void detachDocument(Document* doc);

  void enqueue(MutationRecord rec);
  bool matchesTarget(const Node* node, std::string_view mutationType) const;

 private:
  struct Registration {
    Node* target{nullptr};
    MutationObserverInit options;
  };
  Callback mCallback;
  std::function<void()> mOnEnqueue;
  std::vector<Registration> mRegistrations;
  std::vector<MutationRecord> mQueue;
};

//-----------------------------------------------------------------------------
// Иерархия узлов DOM Core (dom/base/nsINode.h, Element.h, Document.h)
//-----------------------------------------------------------------------------

enum class NodeType : uint16_t {
  Element = 1,
  Text = 3,
  Comment = 8,
  Document = 9,
  DocumentType = 10,
  DocumentFragment = 11,
};

class Node : public EventTarget {
 public:
  explicit Node(NodeType type, Document* owner = nullptr)
      : mType(type), mOwnerDoc(owner) {}
  ~Node() override = default;

  NodeType nodeType() const noexcept { return mType; }
  virtual std::string nodeName() const = 0;

  Node* parentNode() const noexcept { return mParent; }
  Element* parentElement() const noexcept;
  Document* ownerDocument() const noexcept { return mOwnerDoc; }

  const std::vector<std::unique_ptr<Node>>& childNodes() const noexcept {
    return mChildren;
  }
  Node* firstChild() const noexcept {
    return mChildren.empty() ? nullptr : mChildren.front().get();
  }
  Node* lastChild() const noexcept {
    return mChildren.empty() ? nullptr : mChildren.back().get();
  }
  Node* nextSibling() const noexcept;
  Node* previousSibling() const noexcept;
  Element* firstElementChild() const noexcept;
  Element* lastElementChild() const noexcept;
  Element* nextElementSibling() const noexcept;
  Element* previousElementSibling() const noexcept;
  size_t childElementCount() const noexcept;

  bool hasChildNodes() const noexcept { return !mChildren.empty(); }
  bool contains(const Node* other) const noexcept;

  Node* appendChild(std::unique_ptr<Node> child);
  Node* insertBefore(std::unique_ptr<Node> newNode, Node* refNode);
  std::unique_ptr<Node> removeChild(Node* child);
  std::unique_ptr<Node> replaceChild(std::unique_ptr<Node> newNode, Node* oldNode);
  void removeAllChildren();

  virtual std::string textContent() const;
  virtual void setTextContent(std::string_view text);
  virtual std::unique_ptr<Node> cloneNode(bool deep) const = 0;

  void setOwnerDocumentRecursive(Document* doc);

 protected:
  EventTarget* eventParent() const noexcept override { return mParent; }
  void notifyMutation(MutationRecord rec);

  NodeType mType;
  Node* mParent{nullptr};
  Document* mOwnerDoc{nullptr};
  std::vector<std::unique_ptr<Node>> mChildren;
};

class Text : public Node {
 public:
  explicit Text(std::string data, Document* owner = nullptr)
      : Node(NodeType::Text, owner), mData(std::move(data)) {}

  std::string nodeName() const override { return "#text"; }
  const std::string& data() const noexcept { return mData; }
  void setData(std::string_view d);
  std::string textContent() const override { return mData; }
  void setTextContent(std::string_view text) override { setData(text); }
  std::unique_ptr<Node> cloneNode(bool deep) const override;

 private:
  std::string mData;
};

class Comment : public Node {
 public:
  explicit Comment(std::string data, Document* owner = nullptr)
      : Node(NodeType::Comment, owner), mData(std::move(data)) {}

  std::string nodeName() const override { return "#comment"; }
  const std::string& data() const noexcept { return mData; }
  std::string textContent() const override { return mData; }
  std::unique_ptr<Node> cloneNode(bool deep) const override;

 private:
  std::string mData;
};

class DocumentType : public Node {
 public:
  explicit DocumentType(std::string name, std::string publicId = "",
                        std::string systemId = "", Document* owner = nullptr)
      : Node(NodeType::DocumentType, owner),
        mName(std::move(name)),
        mPublicId(std::move(publicId)),
        mSystemId(std::move(systemId)) {}

  std::string nodeName() const override { return mName; }
  const std::string& name() const noexcept { return mName; }
  const std::string& publicId() const noexcept { return mPublicId; }
  const std::string& systemId() const noexcept { return mSystemId; }
  std::unique_ptr<Node> cloneNode(bool deep) const override;

 private:
  std::string mName;
  std::string mPublicId;
  std::string mSystemId;
};

class DocumentFragment : public Node {
 public:
  explicit DocumentFragment(Document* owner = nullptr)
      : Node(NodeType::DocumentFragment, owner) {}
  std::string nodeName() const override { return "#document-fragment"; }
  std::unique_ptr<Node> cloneNode(bool deep) const override;
};

class ShadowRoot : public DocumentFragment {
 public:
  enum class Mode : uint8_t { Open, Closed };
  ShadowRoot(Element* host, Mode mode, Document* owner = nullptr)
      : DocumentFragment(owner), mHost(host), mMode(mode) {}
  Element* host() const noexcept { return mHost; }
  Mode mode() const noexcept { return mMode; }

 protected:
  EventTarget* eventParent() const noexcept override;

 private:
  Element* mHost{nullptr};
  Mode mMode{Mode::Open};
};

// Программный контекст Canvas 2D (RGBA8 пиксельный буфер, dom/canvas/CanvasRenderingContext2D.cpp).
class Canvas2DContext {
 public:
  Canvas2DContext(int width = 300, int height = 150);

  void resize(int width, int height);
  int width() const noexcept { return mWidth; }
  int height() const noexcept { return mHeight; }
  const std::vector<uint8_t>& pixels() const noexcept { return mPixels; }

  std::string fillStyle{"#000000"};
  std::string strokeStyle{"#000000"};
  float lineWidth{1.0f};
  float globalAlpha{1.0f};

  void clearRect(float x, float y, float w, float h);
  void fillRect(float x, float y, float w, float h);
  void strokeRect(float x, float y, float w, float h);
  void beginPath();
  void moveTo(float x, float y);
  void lineTo(float x, float y);
  void arc(float cx, float cy, float radius, float startAngle, float endAngle,
           bool counterclockwise = false);
  void closePath();
  void stroke();
  void fill();
  void save();
  void restore();
  void translate(float dx, float dy);
  void scale(float sx, float sy);
  void resetTransform();
  std::vector<uint8_t> getImageData(int x, int y, int w, int h) const;
  void putImageData(const std::vector<uint8_t>& rgba, int dx, int dy, int w, int h);
  void drawPixel(int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a);

 private:
  struct SavedState {
    std::string fillStyle;
    std::string strokeStyle;
    float lineWidth{1.0f};
    float globalAlpha{1.0f};
    float tx{0.0f};
    float ty{0.0f};
    float sx{1.0f};
    float sy{1.0f};
  };
  void ParseColor(std::string_view css, uint8_t& r, uint8_t& g, uint8_t& b,
                  uint8_t& a) const;
  void DrawLine(int x0, int y0, int x1, int y1, uint8_t r, uint8_t g,
                uint8_t b, uint8_t a);

  int mWidth;
  int mHeight;
  float mTx{0.0f};
  float mTy{0.0f};
  float mSx{1.0f};
  float mSy{1.0f};
  std::vector<SavedState> mStateStack;
  std::vector<uint8_t> mPixels;  // RGBA8
  std::vector<std::pair<float, float>> mPath;
};

// DOMTokenList (Element.classList)
class ClassListView {
 public:
  explicit ClassListView(Element& el) noexcept : mEl(el) {}
  bool contains(std::string_view token) const;
  void add(std::string_view token);
  void remove(std::string_view token);
  bool toggle(std::string_view token);
  size_t length() const;
  std::vector<std::string> tokens() const;

 private:
  Element& mEl;
};

class Element : public Node {
 public:
  explicit Element(std::string tagName, Document* owner = nullptr);

  std::string nodeName() const override;
  const std::string& localName() const noexcept { return mTagName; }
  std::string tagName() const;

  // Атрибуты
  bool hasAttribute(std::string_view name) const;
  std::string getAttribute(std::string_view name) const;
  void setAttribute(std::string_view name, std::string_view value);
  void removeAttribute(std::string_view name);
  const std::unordered_map<std::string, std::string>& attributes() const noexcept {
    return mAttrs;
  }

  std::string id() const { return getAttribute("id"); }
  void setId(std::string_view v) { setAttribute("id", v); }
  std::string className() const { return getAttribute("class"); }
  void setClassName(std::string_view v) { setAttribute("class", v); }
  ClassListView classList() noexcept { return ClassListView(*this); }

  // Inline-стили (element.style)
  std::string getInlineStyle(std::string_view prop) const;
  void setInlineStyle(std::string_view prop, std::string_view val);

  // innerHTML / outerHTML
  std::string innerHTML() const;
  void setInnerHTML(std::string_view html);
  std::string outerHTML() const;

  // Shadow DOM
  ShadowRoot* attachShadow(ShadowRoot::Mode mode = ShadowRoot::Mode::Open);
  ShadowRoot* shadowRoot() const noexcept {
    return (mShadowRoot && mShadowRoot->mode() == ShadowRoot::Mode::Open)
               ? mShadowRoot.get()
               : nullptr;
  }
  ShadowRoot* internalShadowRoot() const noexcept { return mShadowRoot.get(); }

  // Selectors API Level 2 (поверх нашего движка style::selectors!)
  bool matches(std::string_view selector) const;
  Element* closest(std::string_view selector);
  Element* querySelector(std::string_view selector);
  std::vector<Element*> querySelectorAll(std::string_view selector);
  std::vector<Element*> getElementsByTagName(std::string_view tag);
  std::vector<Element*> getElementsByClassName(std::string_view cls);

  // Динамическое состояние (:hover, :focus, :active, :checked, :disabled)
  uint32_t stateFlags() const noexcept { return mStateFlags; }
  void setStateFlag(uint32_t flag, bool on) noexcept {
    if (on) mStateFlags |= flag;
    else mStateFlags &= ~flag;
  }

  // Вычисленные стили Stylo (заполняются при Document::computeStyles)
  style::values::computed::ComputedValues computedStyle;
  bool hasComputedStyle{false};
  std::optional<style::values::computed::ComputedValues> previousComputedStyle;
  std::optional<style::values::computed::ComputedValues> beforeStyle;
  std::optional<style::values::computed::ComputedValues> afterStyle;

  // HTML <dialog> и Popover API состояния (Top Layer)
  bool isModalDialog{false};
  std::string dialogReturnValue;
  bool popoverOpen{false};

  // Значение формы (<input>/<textarea>), Canvas 2D (<canvas>) и декодированный растр (<img>)
  std::string inputValue;
  bool checked{false};
  Canvas2DContext* getContext2D();
  int decodedImageWidth{0};
  int decodedImageHeight{0};
  std::vector<uint8_t> decodedImageRgba;

  std::unique_ptr<Node> cloneNode(bool deep) const override;

 private:
  std::string mTagName;
  std::unordered_map<std::string, std::string> mAttrs;
  std::unordered_map<std::string, std::string> mInlineStyleMap;
  std::unique_ptr<ShadowRoot> mShadowRoot;
  std::unique_ptr<Canvas2DContext> mCanvas2D;
  uint32_t mStateFlags{0};
};

//-----------------------------------------------------------------------------
// Document, Storage, History, Location, Window
//-----------------------------------------------------------------------------

class Document : public Node {
 public:
  Document();
  ~Document() override;

  std::string nodeName() const override { return "#document"; }
  std::unique_ptr<Node> cloneNode(bool deep) const override;

  std::unique_ptr<Element> createElement(std::string_view tag);
  std::unique_ptr<Text> createTextNode(std::string_view text);
  std::unique_ptr<Comment> createComment(std::string_view text);
  std::unique_ptr<DocumentFragment> createDocumentFragment();

  Element* documentElement() const noexcept;
  Element* head() const noexcept;
  Element* body() const noexcept;
  std::string title() const;
  void setTitle(std::string_view t);

  Element* getElementById(std::string_view id);
  std::vector<Element*> getElementsByTagName(std::string_view tag);
  std::vector<Element*> getElementsByClassName(std::string_view cls);
  Element* querySelector(std::string_view selector);
  std::vector<Element*> querySelectorAll(std::string_view selector);

  // Сбор всех блоков <style> и <script> в порядке документа.
  std::vector<std::string> collectStyleBlocks() const;
  std::vector<std::string> collectScriptBlocks() const;

  // Полный расчёт стилей Stylo для всего дерева DOM (заполняет Element::computedStyle).
  // Автоматически загружает externalStylesheets и теги <style> документа.
  void computeStyles(style::Stylist& stylist, bool loadDocumentStyles = true);

  // Интерактивные состояния документа (:hover, :focus, :focus-within).
  bool setHoveredElement(Element* el);
  bool setFocusedElement(Element* el);
  Element* hoveredElement() const noexcept { return mHoveredEl; }
  Element* activeElement() const noexcept { return mFocusedEl; }

  // Регистрация MutationObserver.
  void registerObserver(MutationObserver* obs);
  void unregisterObserver(MutationObserver* obs);
  void dispatchMutation(const MutationRecord& rec);

  std::string url{"about:blank"};
  std::vector<std::string> externalStylesheets;

 private:
  Element* mHoveredEl{nullptr};
  Element* mFocusedEl{nullptr};
  std::vector<MutationObserver*> mObservers;
};

class Storage {
 public:
  size_t length() const noexcept { return mData.size(); }
  std::optional<std::string> getItem(std::string_view key) const;
  void setItem(std::string_view key, std::string_view value);
  void removeItem(std::string_view key);
  void clear();
  std::optional<std::string> key(size_t index) const;

 private:
  std::vector<std::pair<std::string, std::string>> mData;
};

class History {
 public:
  void pushState(std::string url, std::string title = "", std::string stateJson = "");
  void replaceState(std::string url, std::string title = "", std::string stateJson = "");
  bool back();
  bool forward();
  bool go(int delta);
  bool canGoBack() const noexcept { return mIndex > 0; }
  bool canGoForward() const noexcept {
    return mIndex + 1 < static_cast<int>(mEntries.size());
  }
  size_t length() const noexcept { return mEntries.size(); }
  std::string currentUrl() const;
  std::string currentState() const;

 private:
  struct Entry {
    std::string url;
    std::string title;
    std::string stateJson;
  };
  std::vector<Entry> mEntries;
  int mIndex{-1};
};

class Window : public EventTarget {
 public:
  Window();

  Document& document() noexcept { return *mDocument; }
  const Document& document() const noexcept { return *mDocument; }
  void setDocument(std::unique_ptr<Document> doc);

  Storage localStorage;
  Storage sessionStorage;
  History history;

  int innerWidth{1280};
  int innerHeight{720};
  double scrollX{0.0};
  double scrollY{0.0};
  std::vector<std::string> consoleLogs;

  void scrollTo(double x, double y) noexcept {
    scrollX = x < 0.0 ? 0.0 : x;
    scrollY = y < 0.0 ? 0.0 : y;
  }

 private:
  std::unique_ptr<Document> mDocument;
};

}  // namespace dom
