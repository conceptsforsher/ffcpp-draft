/* MPL 2.0 - dom
 *
 * Реализация DOM Core, EventTarget (Capture/Target/Bubble), Selectors API
 * поверх Stylo, Shadow DOM, MutationObserver, Canvas2D, Storage, History, Window.
 */
#include "dom/dom.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <sstream>

#include "dom/html_parser.hpp"
#include "style/color/convert.hpp"
#include "style/gecko/wrapper.hpp"
#include "style/selectors/selector.hpp"

namespace dom {

namespace {

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string ToUpperAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::toupper(c)));
  return out;
}

std::vector<std::string> SplitClasses(std::string_view s) {
  std::vector<std::string> out;
  size_t i = 0;
  while (i < s.size()) {
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    size_t start = i;
    while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    if (i > start) out.emplace_back(s.substr(start, i - start));
  }
  return out;
}

// Построение временного зеркала GeckoNode для селекторного матчинга и Stylo.
struct GeckoMirror {
  std::unique_ptr<style::gecko::GeckoNode> root;
  std::unordered_map<const Element*, style::gecko::GeckoNode*> elToGecko;
};

std::unique_ptr<style::gecko::GeckoNode> BuildGeckoSubtree(
    const Node& domNode, style::gecko::GeckoNode* parentGecko,
    std::unordered_map<const Element*, style::gecko::GeckoNode*>& map) {
  auto g = std::make_unique<style::gecko::GeckoNode>();
  g->parent_ = parentGecko;
  if (domNode.nodeType() == NodeType::Element) {
    const auto& el = static_cast<const Element&>(domNode);
    g->tag_name_ = el.localName();
    g->id_ = el.id();
    g->class_list_ = SplitClasses(el.className());
    g->attributes_ = el.attributes();
    g->inline_style_ = el.getAttribute("style");
    uint32_t flags = el.stateFlags();
    if (el.checked || el.hasAttribute("checked")) {
      flags |= style::gecko::STATE_CHECKED;
    }
    if (el.hasAttribute("disabled")) {
      flags |= style::gecko::STATE_DISABLED;
    } else if (g->tag_name_ == "input" || g->tag_name_ == "button" ||
               g->tag_name_ == "select" || g->tag_name_ == "textarea") {
      flags |= style::gecko::STATE_ENABLED;
    }
    if (g->tag_name_ == "a" && el.hasAttribute("href")) {
      flags |= style::gecko::STATE_LINK;
    }
    if (el.hasAttribute("required")) {
      flags |= style::gecko::STATE_REQUIRED;
    }
    g->state_flags_ = flags;
    g->is_text_ = false;
    map[&el] = g.get();
  } else if (domNode.nodeType() == NodeType::Text) {
    g->is_text_ = true;
    g->text_content_ = static_cast<const Text&>(domNode).data();
  } else {
    g->is_text_ = false;
  }
  for (const auto& ch : domNode.childNodes()) {
    if (ch->nodeType() == NodeType::Element || ch->nodeType() == NodeType::Text) {
      g->children_.push_back(BuildGeckoSubtree(*ch, g.get(), map));
    }
  }
  return g;
}

const Node* FindTreeRoot(const Node* n) noexcept {
  const Node* cur = n;
  while (cur->parentNode()) cur = cur->parentNode();
  return cur;
}

}  // namespace

//-----------------------------------------------------------------------------
// EventTarget
//-----------------------------------------------------------------------------

uint64_t EventTarget::addEventListener(std::string_view type,
                                       EventCallback callback,
                                       EventListenerOptions opts) {
  uint64_t id = mNextListenerId++;
  mListeners[std::string(type)].push_back({id, std::move(callback), opts});
  return id;
}

bool EventTarget::removeEventListener(std::string_view type,
                                      uint64_t listenerId) {
  auto it = mListeners.find(std::string(type));
  if (it == mListeners.end()) return false;
  auto& vec = it->second;
  auto before = vec.size();
  vec.erase(std::remove_if(vec.begin(), vec.end(),
                           [listenerId](const ListenerEntry& e) {
                             return e.id == listenerId;
                           }),
            vec.end());
  return vec.size() != before;
}

void EventTarget::removeAllEventListeners(std::string_view type) {
  mListeners.erase(std::string(type));
}

void EventTarget::InvokeListeners(Event& event, bool capturingPhase) {
  auto it = mListeners.find(event.type());
  if (it == mListeners.end()) return;

  // Снимаем копию списка на случай модификации внутри обработчиков.
  auto snapshot = it->second;
  std::vector<uint64_t> onceToRemove;

  for (auto& entry : snapshot) {
    if (event.immediatePropagationStopped()) break;
    bool matchesPhase =
        (event.eventPhase() == EventPhase::AtTarget) ||
        (capturingPhase ? entry.opts.capture : !entry.opts.capture);
    if (!matchesPhase) continue;

    if (entry.opts.once) {
      onceToRemove.push_back(entry.id);
    }
    bool prevPassive = event.mInPassiveListener;
    event.mInPassiveListener = entry.opts.passive;
    if (entry.cb) entry.cb(event);
    event.mInPassiveListener = prevPassive;
  }

  for (uint64_t id : onceToRemove) {
    removeEventListener(event.type(), id);
  }
}

bool EventTarget::dispatchEvent(Event& event) {
  // Строим путь от корня к целевому узлу (DOM Living Standard §2.9).
  std::vector<EventTarget*> path;
  for (EventTarget* cur = this; cur != nullptr; cur = cur->eventParent()) {
    path.push_back(cur);
  }

  event.mTarget = this;

  // Фаза 1: Capturing (от корня вниз к родителю цели).
  event.mPhase = EventPhase::Capturing;
  for (size_t i = path.size(); i > 1; --i) {
    if (event.propagationStopped()) break;
    event.mCurrentTarget = path[i - 1];
    path[i - 1]->InvokeListeners(event, true);
  }

  // Фаза 2: At Target.
  if (!event.propagationStopped()) {
    event.mPhase = EventPhase::AtTarget;
    event.mCurrentTarget = this;
    InvokeListeners(event, false);
  }

  // Фаза 3: Bubbling (от родителя цели вверх к корню).
  if (event.bubbles() && !event.propagationStopped()) {
    event.mPhase = EventPhase::Bubbling;
    for (size_t i = 1; i < path.size(); ++i) {
      if (event.propagationStopped()) break;
      event.mCurrentTarget = path[i];
      path[i]->InvokeListeners(event, false);
    }
  }

  event.mPhase = EventPhase::None;
  event.mCurrentTarget = nullptr;
  return !event.defaultPrevented();
}

//-----------------------------------------------------------------------------
// MutationObserver
//-----------------------------------------------------------------------------

MutationObserver::~MutationObserver() {
  disconnect();
}

void MutationObserver::observe(Node* target, MutationObserverInit options) {
  if (!target) return;
  for (auto& reg : mRegistrations) {
    if (reg.target == target) {
      reg.options = options;
      return;
    }
  }
  mRegistrations.push_back({target, options});
  if (target->ownerDocument()) {
    target->ownerDocument()->registerObserver(this);
  } else if (target->nodeType() == NodeType::Document) {
    static_cast<Document*>(target)->registerObserver(this);
  }
}

void MutationObserver::disconnect() {
  for (const auto& reg : mRegistrations) {
    if (reg.target && reg.target->ownerDocument()) {
      reg.target->ownerDocument()->unregisterObserver(this);
    } else if (reg.target && reg.target->nodeType() == NodeType::Document) {
      static_cast<Document*>(reg.target)->unregisterObserver(this);
    }
  }
  mRegistrations.clear();
  mQueue.clear();
}

std::vector<MutationRecord> MutationObserver::takeRecords() {
  auto out = std::move(mQueue);
  mQueue.clear();
  return out;
}

void MutationObserver::deliverPending() {
  if (mQueue.empty()) return;
  auto recs = takeRecords();
  if (mCallback) mCallback(recs);
}

void MutationObserver::detachDocument(Document* doc) {
  if (!doc) return;
  mRegistrations.erase(
      std::remove_if(mRegistrations.begin(), mRegistrations.end(),
                     [doc](const Registration& reg) {
                       return reg.target == doc ||
                              (reg.target && reg.target->ownerDocument() == doc);
                     }),
      mRegistrations.end());
  mQueue.clear();
}

void MutationObserver::enqueue(MutationRecord rec) {
  bool wasEmpty = mQueue.empty();
  mQueue.push_back(std::move(rec));
  if (wasEmpty && mOnEnqueue) {
    mOnEnqueue();
  }
}

bool MutationObserver::matchesTarget(const Node* node,
                                     std::string_view mutationType) const {
  for (const auto& reg : mRegistrations) {
    bool typeOk =
        (mutationType == "childList" && reg.options.childList) ||
        (mutationType == "attributes" && reg.options.attributes) ||
        (mutationType == "characterData" && reg.options.characterData);
    if (!typeOk) continue;
    if (reg.target == node) return true;
    if (reg.options.subtree && reg.target && reg.target->contains(node)) {
      return true;
    }
  }
  return false;
}

//-----------------------------------------------------------------------------
// Node
//-----------------------------------------------------------------------------

Element* Node::parentElement() const noexcept {
  return (mParent && mParent->nodeType() == NodeType::Element)
             ? static_cast<Element*>(mParent)
             : nullptr;
}

Node* Node::nextSibling() const noexcept {
  if (!mParent) return nullptr;
  const auto& sibs = mParent->mChildren;
  for (size_t i = 0; i + 1 < sibs.size(); ++i) {
    if (sibs[i].get() == this) return sibs[i + 1].get();
  }
  return nullptr;
}

Node* Node::previousSibling() const noexcept {
  if (!mParent) return nullptr;
  const auto& sibs = mParent->mChildren;
  for (size_t i = 1; i < sibs.size(); ++i) {
    if (sibs[i].get() == this) return sibs[i - 1].get();
  }
  return nullptr;
}

Element* Node::firstElementChild() const noexcept {
  for (const auto& c : mChildren) {
    if (c->nodeType() == NodeType::Element) return static_cast<Element*>(c.get());
  }
  return nullptr;
}

Element* Node::lastElementChild() const noexcept {
  for (size_t i = mChildren.size(); i > 0; --i) {
    if (mChildren[i - 1]->nodeType() == NodeType::Element) {
      return static_cast<Element*>(mChildren[i - 1].get());
    }
  }
  return nullptr;
}

Element* Node::nextElementSibling() const noexcept {
  Node* n = nextSibling();
  while (n && n->nodeType() != NodeType::Element) n = n->nextSibling();
  return static_cast<Element*>(n);
}

Element* Node::previousElementSibling() const noexcept {
  Node* n = previousSibling();
  while (n && n->nodeType() != NodeType::Element) n = n->previousSibling();
  return static_cast<Element*>(n);
}

size_t Node::childElementCount() const noexcept {
  size_t cnt = 0;
  for (const auto& c : mChildren) {
    if (c->nodeType() == NodeType::Element) ++cnt;
  }
  return cnt;
}

bool Node::contains(const Node* other) const noexcept {
  while (other) {
    if (other == this) return true;
    other = other->mParent;
  }
  return false;
}

void Node::setOwnerDocumentRecursive(Document* doc) {
  mOwnerDoc = doc;
  for (auto& ch : mChildren) {
    ch->setOwnerDocumentRecursive(doc);
  }
}

void Node::notifyMutation(MutationRecord rec) {
  Document* doc = (mType == NodeType::Document)
                      ? static_cast<Document*>(this)
                      : mOwnerDoc;
  if (doc) doc->dispatchMutation(rec);
}

Node* Node::appendChild(std::unique_ptr<Node> child) {
  return insertBefore(std::move(child), nullptr);
}

Node* Node::insertBefore(std::unique_ptr<Node> newNode, Node* refNode) {
  if (!newNode) return nullptr;
  Document* targetDoc =
      (mType == NodeType::Document) ? static_cast<Document*>(this) : mOwnerDoc;

  // DocumentFragment вставляет всех своих детей.
  if (newNode->nodeType() == NodeType::DocumentFragment) {
    Node* lastInserted = nullptr;
    while (newNode->firstChild()) {
      auto ch = newNode->removeChild(newNode->firstChild());
      lastInserted = insertBefore(std::move(ch), refNode);
    }
    return lastInserted;
  }

  newNode->mParent = this;
  if (targetDoc) newNode->setOwnerDocumentRecursive(targetDoc);
  Node* raw = newNode.get();

  if (!refNode) {
    mChildren.push_back(std::move(newNode));
  } else {
    auto it = std::find_if(mChildren.begin(), mChildren.end(),
                           [refNode](const auto& p) { return p.get() == refNode; });
    mChildren.insert(it, std::move(newNode));
  }

  MutationRecord rec;
  rec.type = "childList";
  rec.target = this;
  rec.addedNodes.push_back(raw);
  notifyMutation(std::move(rec));
  return raw;
}

std::unique_ptr<Node> Node::removeChild(Node* child) {
  for (auto it = mChildren.begin(); it != mChildren.end(); ++it) {
    if (it->get() == child) {
      std::unique_ptr<Node> owned = std::move(*it);
      mChildren.erase(it);
      owned->mParent = nullptr;
      MutationRecord rec;
      rec.type = "childList";
      rec.target = this;
      rec.removedNodes.push_back(owned.get());
      notifyMutation(std::move(rec));
      return owned;
    }
  }
  return nullptr;
}

std::unique_ptr<Node> Node::replaceChild(std::unique_ptr<Node> newNode,
                                         Node* oldNode) {
  insertBefore(std::move(newNode), oldNode);
  return removeChild(oldNode);
}

void Node::removeAllChildren() {
  while (!mChildren.empty()) {
    (void)removeChild(mChildren.back().get());
  }
}

std::string Node::textContent() const {
  std::string out;
  for (const auto& ch : mChildren) {
    if (ch->nodeType() == NodeType::Text || ch->nodeType() == NodeType::Element) {
      out.append(ch->textContent());
    }
  }
  return out;
}

void Node::setTextContent(std::string_view text) {
  removeAllChildren();
  if (!text.empty()) {
    Document* doc = (mType == NodeType::Document)
                        ? static_cast<Document*>(this)
                        : mOwnerDoc;
    appendChild(std::make_unique<Text>(std::string(text), doc));
  }
}

//-----------------------------------------------------------------------------
// Text / Comment / DocumentType / DocumentFragment / ShadowRoot
//-----------------------------------------------------------------------------

void Text::setData(std::string_view d) {
  std::string old = mData;
  mData.assign(d);
  MutationRecord rec;
  rec.type = "characterData";
  rec.target = this;
  rec.oldValue = std::move(old);
  notifyMutation(std::move(rec));
}

std::unique_ptr<Node> Text::cloneNode(bool) const {
  return std::make_unique<Text>(mData, mOwnerDoc);
}

std::unique_ptr<Node> Comment::cloneNode(bool) const {
  return std::make_unique<Comment>(mData, mOwnerDoc);
}

std::unique_ptr<Node> DocumentType::cloneNode(bool) const {
  return std::make_unique<DocumentType>(mName, mPublicId, mSystemId, mOwnerDoc);
}

std::unique_ptr<Node> DocumentFragment::cloneNode(bool deep) const {
  auto f = std::make_unique<DocumentFragment>(mOwnerDoc);
  if (deep) {
    for (const auto& ch : mChildren) f->appendChild(ch->cloneNode(true));
  }
  return f;
}

EventTarget* ShadowRoot::eventParent() const noexcept { return mHost; }

//-----------------------------------------------------------------------------
// Canvas2DContext
//-----------------------------------------------------------------------------

Canvas2DContext::Canvas2DContext(int width, int height)
    : mWidth(std::max(1, width)),
      mHeight(std::max(1, height)),
      mPixels(static_cast<size_t>(mWidth) * static_cast<size_t>(mHeight) * 4, 0) {}

void Canvas2DContext::resize(int width, int height) {
  mWidth = std::max(1, width);
  mHeight = std::max(1, height);
  mPixels.assign(static_cast<size_t>(mWidth) * static_cast<size_t>(mHeight) * 4, 0);
}

void Canvas2DContext::ParseColor(std::string_view css, uint8_t& r, uint8_t& g,
                                 uint8_t& b, uint8_t& a) const {
  auto c = style::color::parse_css_color(css);
  if (!c) {
    r = g = b = 0;
    a = static_cast<uint8_t>(std::round(std::clamp(globalAlpha, 0.0f, 1.0f) * 255.0f));
    return;
  }
  r = c->r_u8();
  g = c->g_u8();
  b = c->b_u8();
  a = static_cast<uint8_t>(
      std::round(std::clamp(c->alpha * globalAlpha, 0.0f, 1.0f) * 255.0f));
}

void Canvas2DContext::drawPixel(int x, int y, uint8_t r, uint8_t g, uint8_t b,
                                uint8_t a) {
  if (x < 0 || y < 0 || x >= mWidth || y >= mHeight || a == 0) return;
  size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(mWidth) +
                static_cast<size_t>(x)) * 4;
  if (a == 255) {
    mPixels[idx] = r;
    mPixels[idx + 1] = g;
    mPixels[idx + 2] = b;
    mPixels[idx + 3] = 255;
    return;
  }
  float sa = a / 255.0f;
  float da = mPixels[idx + 3] / 255.0f;
  float oa = sa + da * (1.0f - sa);
  if (oa <= 0.0f) return;
  mPixels[idx] = static_cast<uint8_t>((r * sa + mPixels[idx] * da * (1.0f - sa)) / oa);
  mPixels[idx + 1] = static_cast<uint8_t>((g * sa + mPixels[idx + 1] * da * (1.0f - sa)) / oa);
  mPixels[idx + 2] = static_cast<uint8_t>((b * sa + mPixels[idx + 2] * da * (1.0f - sa)) / oa);
  mPixels[idx + 3] = static_cast<uint8_t>(std::round(oa * 255.0f));
}

void Canvas2DContext::clearRect(float x, float y, float w, float h) {
  int x0 = std::max(0, static_cast<int>(std::floor(x)));
  int y0 = std::max(0, static_cast<int>(std::floor(y)));
  int x1 = std::min(mWidth, static_cast<int>(std::ceil(x + w)));
  int y1 = std::min(mHeight, static_cast<int>(std::ceil(y + h)));
  for (int py = y0; py < y1; ++py) {
    for (int px = x0; px < x1; ++px) {
      size_t idx = (static_cast<size_t>(py) * static_cast<size_t>(mWidth) +
                    static_cast<size_t>(px)) * 4;
      mPixels[idx] = mPixels[idx + 1] = mPixels[idx + 2] = mPixels[idx + 3] = 0;
    }
  }
}

void Canvas2DContext::fillRect(float x, float y, float w, float h) {
  uint8_t r, g, b, a;
  ParseColor(fillStyle, r, g, b, a);
  float tx0 = x * mSx + mTx;
  float ty0 = y * mSy + mTy;
  float tx1 = (x + w) * mSx + mTx;
  float ty1 = (y + h) * mSy + mTy;
  if (tx0 > tx1) std::swap(tx0, tx1);
  if (ty0 > ty1) std::swap(ty0, ty1);
  int x0 = std::max(0, static_cast<int>(std::floor(tx0)));
  int y0 = std::max(0, static_cast<int>(std::floor(ty0)));
  int x1 = std::min(mWidth, static_cast<int>(std::ceil(tx1)));
  int y1 = std::min(mHeight, static_cast<int>(std::ceil(ty1)));
  for (int py = y0; py < y1; ++py) {
    for (int px = x0; px < x1; ++px) {
      drawPixel(px, py, r, g, b, a);
    }
  }
}

void Canvas2DContext::DrawLine(int x0, int y0, int x1, int y1, uint8_t r,
                               uint8_t g, uint8_t b, uint8_t a) {
  int dx = std::abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
  int dy = -std::abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
  int err = dx + dy;
  while (true) {
    drawPixel(x0, y0, r, g, b, a);
    if (x0 == x1 && y0 == y1) break;
    int e2 = 2 * err;
    if (e2 >= dy) { err += dy; x0 += sx; }
    if (e2 <= dx) { err += dx; y0 += sy; }
  }
}

void Canvas2DContext::strokeRect(float x, float y, float w, float h) {
  uint8_t r, g, b, a;
  ParseColor(strokeStyle, r, g, b, a);
  float tx0 = x * mSx + mTx;
  float ty0 = y * mSy + mTy;
  float tx1 = (x + w) * mSx + mTx;
  float ty1 = (y + h) * mSy + mTy;
  if (tx0 > tx1) std::swap(tx0, tx1);
  if (ty0 > ty1) std::swap(ty0, ty1);
  int x0 = static_cast<int>(std::round(tx0));
  int y0 = static_cast<int>(std::round(ty0));
  int x1 = static_cast<int>(std::round(tx1 - 1.0f));
  int y1 = static_cast<int>(std::round(ty1 - 1.0f));
  DrawLine(x0, y0, x1, y0, r, g, b, a);
  DrawLine(x1, y0, x1, y1, r, g, b, a);
  DrawLine(x1, y1, x0, y1, r, g, b, a);
  DrawLine(x0, y1, x0, y0, r, g, b, a);
}

void Canvas2DContext::beginPath() { mPath.clear(); }
void Canvas2DContext::moveTo(float x, float y) {
  mPath.emplace_back(x * mSx + mTx, y * mSy + mTy);
}
void Canvas2DContext::lineTo(float x, float y) {
  mPath.emplace_back(x * mSx + mTx, y * mSy + mTy);
}
void Canvas2DContext::arc(float cx, float cy, float radius, float startAngle,
                          float endAngle, bool counterclockwise) {
  if (radius <= 0.0f) return;
  constexpr float kTwoPi = 6.28318530717958647692f;
  float sweep = endAngle - startAngle;
  if (counterclockwise) {
    if (sweep >= 0.0f) sweep -= kTwoPi;
  } else {
    if (sweep <= 0.0f) sweep += kTwoPi;
  }
  int steps = std::max(16, static_cast<int>(std::ceil(std::abs(sweep) * radius * 0.5f)));
  steps = std::min(steps, 256);
  for (int i = 0; i <= steps; ++i) {
    float ang = startAngle + sweep * (static_cast<float>(i) / static_cast<float>(steps));
    float px = cx + std::cos(ang) * radius;
    float py = cy + std::sin(ang) * radius;
    mPath.emplace_back(px * mSx + mTx, py * mSy + mTy);
  }
}
void Canvas2DContext::closePath() {
  if (mPath.size() >= 2) mPath.push_back(mPath.front());
}

void Canvas2DContext::stroke() {
  if (mPath.size() < 2) return;
  uint8_t r, g, b, a;
  ParseColor(strokeStyle, r, g, b, a);
  for (size_t i = 0; i + 1 < mPath.size(); ++i) {
    DrawLine(static_cast<int>(std::round(mPath[i].first)),
             static_cast<int>(std::round(mPath[i].second)),
             static_cast<int>(std::round(mPath[i + 1].first)),
             static_cast<int>(std::round(mPath[i + 1].second)), r, g, b, a);
  }
}

void Canvas2DContext::fill() {
  if (mPath.size() < 3) return;
  uint8_t r, g, b, a;
  ParseColor(fillStyle, r, g, b, a);

  float minY = mPath[0].second, maxY = mPath[0].second;
  for (const auto& pt : mPath) {
    minY = std::min(minY, pt.second);
    maxY = std::max(maxY, pt.second);
  }
  int yStart = std::max(0, static_cast<int>(std::floor(minY)));
  int yEnd = std::min(mHeight - 1, static_cast<int>(std::ceil(maxY)));

  // Scanline even-odd полигональный растризатор
  std::vector<float> nodes;
  const size_t n = mPath.size();
  for (int py = yStart; py <= yEnd; ++py) {
    float scanY = static_cast<float>(py) + 0.5f;
    nodes.clear();
    for (size_t i = 0; i < n; ++i) {
      const auto& p1 = mPath[i];
      const auto& p2 = mPath[(i + 1) % n];
      if ((p1.second <= scanY && p2.second > scanY) ||
          (p2.second <= scanY && p1.second > scanY)) {
        float t = (scanY - p1.second) / (p2.second - p1.second);
        nodes.push_back(p1.first + t * (p2.first - p1.first));
      }
    }
    std::sort(nodes.begin(), nodes.end());
    for (size_t k = 0; k + 1 < nodes.size(); k += 2) {
      int x0 = std::max(0, static_cast<int>(std::floor(nodes[k])));
      int x1 = std::min(mWidth, static_cast<int>(std::ceil(nodes[k + 1])));
      for (int px = x0; px < x1; ++px) {
        drawPixel(px, py, r, g, b, a);
      }
    }
  }
}

void Canvas2DContext::save() {
  mStateStack.push_back(
      {fillStyle, strokeStyle, lineWidth, globalAlpha, mTx, mTy, mSx, mSy});
}

void Canvas2DContext::restore() {
  if (mStateStack.empty()) return;
  auto st = std::move(mStateStack.back());
  mStateStack.pop_back();
  fillStyle = std::move(st.fillStyle);
  strokeStyle = std::move(st.strokeStyle);
  lineWidth = st.lineWidth;
  globalAlpha = st.globalAlpha;
  mTx = st.tx;
  mTy = st.ty;
  mSx = st.sx;
  mSy = st.sy;
}

void Canvas2DContext::translate(float dx, float dy) {
  mTx += dx * mSx;
  mTy += dy * mSy;
}

void Canvas2DContext::scale(float sx, float sy) {
  mSx *= sx;
  mSy *= sy;
}

void Canvas2DContext::resetTransform() {
  mTx = 0.0f;
  mTy = 0.0f;
  mSx = 1.0f;
  mSy = 1.0f;
}

std::vector<uint8_t> Canvas2DContext::getImageData(int x, int y, int w, int h) const {
  if (w <= 0 || h <= 0) return {};
  std::vector<uint8_t> out(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 0);
  for (int row = 0; row < h; ++row) {
    int sy = y + row;
    if (sy < 0 || sy >= mHeight) continue;
    for (int col = 0; col < w; ++col) {
      int sx = x + col;
      if (sx < 0 || sx >= mWidth) continue;
      size_t srcIdx = (static_cast<size_t>(sy) * static_cast<size_t>(mWidth) +
                       static_cast<size_t>(sx)) * 4;
      size_t dstIdx = (static_cast<size_t>(row) * static_cast<size_t>(w) +
                       static_cast<size_t>(col)) * 4;
      out[dstIdx] = mPixels[srcIdx];
      out[dstIdx + 1] = mPixels[srcIdx + 1];
      out[dstIdx + 2] = mPixels[srcIdx + 2];
      out[dstIdx + 3] = mPixels[srcIdx + 3];
    }
  }
  return out;
}

void Canvas2DContext::putImageData(const std::vector<uint8_t>& rgba, int dx,
                                   int dy, int w, int h) {
  if (w <= 0 || h <= 0) return;
  size_t need = static_cast<size_t>(w) * static_cast<size_t>(h) * 4;
  if (rgba.size() < need) return;
  for (int row = 0; row < h; ++row) {
    int ty = dy + row;
    if (ty < 0 || ty >= mHeight) continue;
    for (int col = 0; col < w; ++col) {
      int tx = dx + col;
      if (tx < 0 || tx >= mWidth) continue;
      size_t srcIdx = (static_cast<size_t>(row) * static_cast<size_t>(w) +
                       static_cast<size_t>(col)) * 4;
      size_t dstIdx = (static_cast<size_t>(ty) * static_cast<size_t>(mWidth) +
                       static_cast<size_t>(tx)) * 4;
      mPixels[dstIdx] = rgba[srcIdx];
      mPixels[dstIdx + 1] = rgba[srcIdx + 1];
      mPixels[dstIdx + 2] = rgba[srcIdx + 2];
      mPixels[dstIdx + 3] = rgba[srcIdx + 3];
    }
  }
}

//-----------------------------------------------------------------------------
// ClassListView
//-----------------------------------------------------------------------------

std::vector<std::string> ClassListView::tokens() const {
  return SplitClasses(mEl.className());
}

bool ClassListView::contains(std::string_view token) const {
  auto t = tokens();
  return std::find(t.begin(), t.end(), token) != t.end();
}

void ClassListView::add(std::string_view token) {
  if (token.empty() || contains(token)) return;
  std::string cur = mEl.className();
  if (!cur.empty()) cur.push_back(' ');
  cur.append(token);
  mEl.setClassName(cur);
}

void ClassListView::remove(std::string_view token) {
  auto t = tokens();
  t.erase(std::remove(t.begin(), t.end(), token), t.end());
  std::string joined;
  for (size_t i = 0; i < t.size(); ++i) {
    if (i > 0) joined.push_back(' ');
    joined.append(t[i]);
  }
  mEl.setClassName(joined);
}

bool ClassListView::toggle(std::string_view token) {
  if (contains(token)) {
    remove(token);
    return false;
  }
  add(token);
  return true;
}

size_t ClassListView::length() const { return tokens().size(); }

//-----------------------------------------------------------------------------
// Element
//-----------------------------------------------------------------------------

Element::Element(std::string tagName, Document* owner)
    : Node(NodeType::Element, owner), mTagName(ToLowerAscii(tagName)) {}

std::string Element::nodeName() const { return ToUpperAscii(mTagName); }
std::string Element::tagName() const { return ToUpperAscii(mTagName); }

bool Element::hasAttribute(std::string_view name) const {
  return mAttrs.find(ToLowerAscii(name)) != mAttrs.end();
}

std::string Element::getAttribute(std::string_view name) const {
  auto it = mAttrs.find(ToLowerAscii(name));
  return it != mAttrs.end() ? it->second : std::string{};
}

void Element::setAttribute(std::string_view name, std::string_view value) {
  std::string key = ToLowerAscii(name);
  std::string oldVal;
  auto it = mAttrs.find(key);
  if (it != mAttrs.end()) oldVal = it->second;
  mAttrs[key] = std::string(value);

  if (key == "value") inputValue.assign(value);
  if (key == "checked") checked = true;

  MutationRecord rec;
  rec.type = "attributes";
  rec.target = this;
  rec.attributeName = key;
  rec.oldValue = std::move(oldVal);
  notifyMutation(std::move(rec));
}

void Element::removeAttribute(std::string_view name) {
  std::string key = ToLowerAscii(name);
  auto it = mAttrs.find(key);
  if (it == mAttrs.end()) return;
  std::string oldVal = it->second;
  mAttrs.erase(it);
  if (key == "checked") checked = false;

  MutationRecord rec;
  rec.type = "attributes";
  rec.target = this;
  rec.attributeName = key;
  rec.oldValue = std::move(oldVal);
  notifyMutation(std::move(rec));
}

std::string Element::getInlineStyle(std::string_view prop) const {
  auto it = mInlineStyleMap.find(ToLowerAscii(prop));
  return it != mInlineStyleMap.end() ? it->second : std::string{};
}

void Element::setInlineStyle(std::string_view prop, std::string_view val) {
  mInlineStyleMap[ToLowerAscii(prop)] = std::string(val);
  std::string serialized;
  for (const auto& [k, v] : mInlineStyleMap) {
    serialized.append(k);
    serialized.append(": ");
    serialized.append(v);
    serialized.append("; ");
  }
  setAttribute("style", serialized);
}

std::string Element::innerHTML() const { return SerializeHtml(*this, false); }
std::string Element::outerHTML() const { return SerializeHtml(*this, true); }

void Element::setInnerHTML(std::string_view html) {
  removeAllChildren();
  auto nodes = ParseHtmlFragment(html, mOwnerDoc);
  for (auto& n : nodes) {
    appendChild(std::move(n));
  }
}

ShadowRoot* Element::attachShadow(ShadowRoot::Mode mode) {
  if (mShadowRoot) return mShadowRoot.get();
  mShadowRoot = std::make_unique<ShadowRoot>(this, mode, mOwnerDoc);
  return mShadowRoot.get();
}

Canvas2DContext* Element::getContext2D() {
  if (!mCanvas2D) {
    int w = 300, h = 150;
    if (hasAttribute("width")) w = std::atoi(getAttribute("width").c_str());
    if (hasAttribute("height")) h = std::atoi(getAttribute("height").c_str());
    mCanvas2D = std::make_unique<Canvas2DContext>(w > 0 ? w : 300, h > 0 ? h : 150);
  }
  return mCanvas2D.get();
}

bool Element::matches(std::string_view selector) const {
  auto list = style::selectors::parse_selector_list(selector);
  if (list.empty()) return false;
  const Node* root = FindTreeRoot(this);
  std::unordered_map<const Element*, style::gecko::GeckoNode*> map;
  auto mirror = BuildGeckoSubtree(*root, nullptr, map);
  auto it = map.find(this);
  if (it == map.end()) return false;
  return style::selectors::matches_selector_list(list, *it->second);
}

Element* Element::closest(std::string_view selector) {
  auto list = style::selectors::parse_selector_list(selector);
  if (list.empty()) return nullptr;
  const Node* root = FindTreeRoot(this);
  std::unordered_map<const Element*, style::gecko::GeckoNode*> map;
  auto mirror = BuildGeckoSubtree(*root, nullptr, map);
  for (Element* cur = this; cur != nullptr; cur = cur->parentElement()) {
    auto it = map.find(cur);
    if (it != map.end() &&
        style::selectors::matches_selector_list(list, *it->second)) {
      return cur;
    }
  }
  return nullptr;
}

std::vector<Element*> Element::querySelectorAll(std::string_view selector) {
  std::vector<Element*> results;
  auto list = style::selectors::parse_selector_list(selector);
  if (list.empty()) return results;

  const Node* root = FindTreeRoot(this);
  std::unordered_map<const Element*, style::gecko::GeckoNode*> map;
  auto mirror = BuildGeckoSubtree(*root, nullptr, map);

  auto walk = [&](auto& self, Node& cur) -> void {
    for (auto& ch : cur.childNodes()) {
      if (ch->nodeType() == NodeType::Element) {
        auto* el = static_cast<Element*>(ch.get());
        auto it = map.find(el);
        if (it != map.end() &&
            style::selectors::matches_selector_list(list, *it->second)) {
          results.push_back(el);
        }
        self(self, *el);
      }
    }
  };
  walk(walk, *this);
  return results;
}

Element* Element::querySelector(std::string_view selector) {
  auto all = querySelectorAll(selector);
  return all.empty() ? nullptr : all.front();
}

std::vector<Element*> Element::getElementsByTagName(std::string_view tag) {
  std::vector<Element*> out;
  std::string lower = ToLowerAscii(tag);
  bool wildcard = (lower == "*");
  auto walk = [&](auto& self, Node& cur) -> void {
    for (auto& ch : cur.childNodes()) {
      if (ch->nodeType() == NodeType::Element) {
        auto* el = static_cast<Element*>(ch.get());
        if (wildcard || el->localName() == lower) out.push_back(el);
        self(self, *el);
      }
    }
  };
  walk(walk, *this);
  return out;
}

std::vector<Element*> Element::getElementsByClassName(std::string_view cls) {
  std::vector<Element*> out;
  auto needed = SplitClasses(cls);
  if (needed.empty()) return out;
  auto walk = [&](auto& self, Node& cur) -> void {
    for (auto& ch : cur.childNodes()) {
      if (ch->nodeType() == NodeType::Element) {
        auto* el = static_cast<Element*>(ch.get());
        bool allMatch = true;
        for (const auto& c : needed) {
          if (!el->classList().contains(c)) {
            allMatch = false;
            break;
          }
        }
        if (allMatch) out.push_back(el);
        self(self, *el);
      }
    }
  };
  walk(walk, *this);
  return out;
}

std::unique_ptr<Node> Element::cloneNode(bool deep) const {
  auto copy = std::make_unique<Element>(mTagName, mOwnerDoc);
  copy->mAttrs = mAttrs;
  copy->mInlineStyleMap = mInlineStyleMap;
  copy->inputValue = inputValue;
  copy->checked = checked;
  if (deep) {
    for (const auto& ch : mChildren) copy->appendChild(ch->cloneNode(true));
  }
  return copy;
}

//-----------------------------------------------------------------------------
// Document
//-----------------------------------------------------------------------------

Document::Document() : Node(NodeType::Document, nullptr) {}

Document::~Document() {
  // Безопасно отсоединяем все живые MutationObserver перед освобождением дерева узлов
  auto observers = std::move(mObservers);
  mObservers.clear();
  for (MutationObserver* obs : observers) {
    if (obs) obs->detachDocument(this);
  }
}

std::unique_ptr<Node> Document::cloneNode(bool deep) const {
  auto d = std::make_unique<Document>();
  d->url = url;
  if (deep) {
    for (const auto& ch : mChildren) d->appendChild(ch->cloneNode(true));
  }
  return d;
}

std::unique_ptr<Element> Document::createElement(std::string_view tag) {
  return std::make_unique<Element>(std::string(tag), this);
}

std::unique_ptr<Text> Document::createTextNode(std::string_view text) {
  return std::make_unique<Text>(std::string(text), this);
}

std::unique_ptr<Comment> Document::createComment(std::string_view text) {
  return std::make_unique<Comment>(std::string(text), this);
}

std::unique_ptr<DocumentFragment> Document::createDocumentFragment() {
  return std::make_unique<DocumentFragment>(this);
}

Element* Document::documentElement() const noexcept {
  return firstElementChild();
}

Element* Document::head() const noexcept {
  Element* html = documentElement();
  if (!html) return nullptr;
  for (const auto& ch : html->childNodes()) {
    if (ch->nodeType() == NodeType::Element &&
        static_cast<const Element*>(ch.get())->localName() == "head") {
      return static_cast<Element*>(ch.get());
    }
  }
  return nullptr;
}

Element* Document::body() const noexcept {
  Element* html = documentElement();
  if (!html) return nullptr;
  for (const auto& ch : html->childNodes()) {
    if (ch->nodeType() == NodeType::Element &&
        static_cast<const Element*>(ch.get())->localName() == "body") {
      return static_cast<Element*>(ch.get());
    }
  }
  return nullptr;
}

std::string Document::title() const {
  if (Element* hd = head()) {
    auto titles = hd->getElementsByTagName("title");
    if (!titles.empty()) return titles[0]->textContent();
  }
  return {};
}

void Document::setTitle(std::string_view t) {
  Element* hd = head();
  if (!hd) return;
  auto titles = hd->getElementsByTagName("title");
  if (!titles.empty()) {
    titles[0]->setTextContent(t);
  } else {
    auto el = createElement("title");
    el->setTextContent(t);
    hd->appendChild(std::move(el));
  }
}

Element* Document::getElementById(std::string_view id) {
  Element* found = nullptr;
  auto walk = [&](auto& self, Node& cur) -> void {
    if (found) return;
    for (auto& ch : cur.childNodes()) {
      if (ch->nodeType() == NodeType::Element) {
        auto* el = static_cast<Element*>(ch.get());
        if (el->id() == id) {
          found = el;
          return;
        }
        self(self, *el);
      }
    }
  };
  walk(walk, *this);
  return found;
}

std::vector<Element*> Document::getElementsByTagName(std::string_view tag) {
  Element* root = documentElement();
  if (!root) return {};
  std::vector<Element*> out;
  std::string lower = ToLowerAscii(tag);
  if (lower == "*" || root->localName() == lower) out.push_back(root);
  auto sub = root->getElementsByTagName(tag);
  out.insert(out.end(), sub.begin(), sub.end());
  return out;
}

std::vector<Element*> Document::getElementsByClassName(std::string_view cls) {
  Element* root = documentElement();
  return root ? root->getElementsByClassName(cls) : std::vector<Element*>{};
}

std::vector<Element*> Document::querySelectorAll(std::string_view selector) {
  Element* root = documentElement();
  if (!root) return {};
  std::vector<Element*> out;
  auto list = style::selectors::parse_selector_list(selector);
  if (list.empty()) return out;

  std::unordered_map<const Element*, style::gecko::GeckoNode*> map;
  auto mirror = BuildGeckoSubtree(*root, nullptr, map);

  auto walk = [&](auto& self, Element& el) -> void {
    auto it = map.find(&el);
    if (it != map.end() &&
        style::selectors::matches_selector_list(list, *it->second)) {
      out.push_back(&el);
    }
    for (auto& ch : el.childNodes()) {
      if (ch->nodeType() == NodeType::Element) {
        self(self, *static_cast<Element*>(ch.get()));
      }
    }
  };
  walk(walk, *root);
  return out;
}

Element* Document::querySelector(std::string_view selector) {
  auto all = querySelectorAll(selector);
  return all.empty() ? nullptr : all.front();
}

std::vector<std::string> Document::collectStyleBlocks() const {
  std::vector<std::string> out;
  auto walk = [&](auto& self, const Node& n) -> void {
    for (const auto& ch : n.childNodes()) {
      if (ch->nodeType() == NodeType::Element) {
        const auto* el = static_cast<const Element*>(ch.get());
        if (el->localName() == "style") {
          out.push_back(el->textContent());
        } else {
          self(self, *el);
        }
      }
    }
  };
  walk(walk, *this);
  return out;
}

std::vector<std::string> Document::collectScriptBlocks() const {
  std::vector<std::string> out;
  auto walk = [&](auto& self, const Node& n) -> void {
    for (const auto& ch : n.childNodes()) {
      if (ch->nodeType() == NodeType::Element) {
        const auto* el = static_cast<const Element*>(ch.get());
        if (el->localName() == "script" && !el->hasAttribute("src")) {
          out.push_back(el->textContent());
        } else {
          self(self, *el);
        }
      }
    }
  };
  walk(walk, *this);
  return out;
}

void Document::computeStyles(style::Stylist& stylist, bool loadDocumentStyles) {
  Element* root = documentElement();
  if (!root) return;

  if (loadDocumentStyles) {
    stylist.install_default_ua_stylesheet();
    stylist.clear_author_stylesheets();
    for (const auto& css : externalStylesheets) {
      stylist.add_css(css, style::stylesheets::Origin::Author);
    }
    for (const auto& css : collectStyleBlocks()) {
      stylist.add_css(css, style::stylesheets::Origin::Author);
    }
  }

  std::unordered_map<const Element*, style::gecko::GeckoNode*> map;
  auto mirror = BuildGeckoSubtree(*root, nullptr, map);
  stylist.style_tree(*mirror);

  for (auto& [domEl, gNode] : map) {
    auto* el = const_cast<Element*>(domEl);
    if (el->hasComputedStyle) {
      el->previousComputedStyle = el->computedStyle;
    }
    el->computedStyle = gNode->computed_style_;
    // HTML UA-правила видимости для <dialog> без [open] и закрытого [popover]
    if ((el->localName() == "dialog" && !el->hasAttribute("open")) ||
        (el->hasAttribute("popover") && !el->popoverOpen)) {
      el->computedStyle.display = style::values::specified::Display::None;
    }
    el->hasComputedStyle = true;
    el->beforeStyle = stylist.compute_pseudo_style(*gNode, "before", el->computedStyle);
    el->afterStyle = stylist.compute_pseudo_style(*gNode, "after", el->computedStyle);
  }
}

bool Document::setHoveredElement(Element* el) {
  if (mHoveredEl == el) return false;
  // Снимаем STATE_HOVER со старой цепочки предков и ставим на новую (CSS Selectors L4)
  for (Element* cur = mHoveredEl; cur != nullptr; cur = cur->parentElement()) {
    cur->setStateFlag(style::gecko::STATE_HOVER, false);
  }
  mHoveredEl = el;
  for (Element* cur = mHoveredEl; cur != nullptr; cur = cur->parentElement()) {
    cur->setStateFlag(style::gecko::STATE_HOVER, true);
  }
  return true;
}

bool Document::setFocusedElement(Element* el) {
  if (mFocusedEl == el) return false;
  if (mFocusedEl) {
    mFocusedEl->setStateFlag(style::gecko::STATE_FOCUS, false);
    mFocusedEl->setStateFlag(style::gecko::STATE_FOCUS_VISIBLE, false);
    for (Element* cur = mFocusedEl; cur != nullptr; cur = cur->parentElement()) {
      cur->setStateFlag(style::gecko::STATE_FOCUS_WITHIN, false);
    }
  }
  mFocusedEl = el;
  if (mFocusedEl) {
    mFocusedEl->setStateFlag(style::gecko::STATE_FOCUS, true);
    mFocusedEl->setStateFlag(style::gecko::STATE_FOCUS_VISIBLE, true);
    for (Element* cur = mFocusedEl; cur != nullptr; cur = cur->parentElement()) {
      cur->setStateFlag(style::gecko::STATE_FOCUS_WITHIN, true);
    }
  }
  return true;
}

void Document::registerObserver(MutationObserver* obs) {
  if (std::find(mObservers.begin(), mObservers.end(), obs) == mObservers.end()) {
    mObservers.push_back(obs);
  }
}

void Document::unregisterObserver(MutationObserver* obs) {
  mObservers.erase(std::remove(mObservers.begin(), mObservers.end(), obs),
                   mObservers.end());
}

void Document::dispatchMutation(const MutationRecord& rec) {
  for (MutationObserver* obs : mObservers) {
    if (obs && obs->matchesTarget(rec.target, rec.type)) {
      obs->enqueue(rec);
    }
  }
}

//-----------------------------------------------------------------------------
// Storage / History / Window
//-----------------------------------------------------------------------------

std::optional<std::string> Storage::getItem(std::string_view key) const {
  for (const auto& [k, v] : mData) {
    if (k == key) return v;
  }
  return std::nullopt;
}

void Storage::setItem(std::string_view key, std::string_view value) {
  for (auto& [k, v] : mData) {
    if (k == key) {
      v.assign(value);
      return;
    }
  }
  mData.emplace_back(std::string(key), std::string(value));
}

void Storage::removeItem(std::string_view key) {
  mData.erase(std::remove_if(mData.begin(), mData.end(),
                             [key](const auto& kv) { return kv.first == key; }),
              mData.end());
}

void Storage::clear() { mData.clear(); }

std::optional<std::string> Storage::key(size_t index) const {
  if (index >= mData.size()) return std::nullopt;
  return mData[index].first;
}

void History::pushState(std::string url, std::string title,
                        std::string stateJson) {
  if (mIndex + 1 < static_cast<int>(mEntries.size())) {
    mEntries.resize(static_cast<size_t>(mIndex + 1));
  }
  mEntries.push_back({std::move(url), std::move(title), std::move(stateJson)});
  mIndex = static_cast<int>(mEntries.size()) - 1;
}

void History::replaceState(std::string url, std::string title,
                           std::string stateJson) {
  if (mIndex < 0) {
    pushState(std::move(url), std::move(title), std::move(stateJson));
    return;
  }
  mEntries[static_cast<size_t>(mIndex)] = {std::move(url), std::move(title),
                                           std::move(stateJson)};
}

bool History::back() { return go(-1); }
bool History::forward() { return go(1); }

bool History::go(int delta) {
  int next = mIndex + delta;
  if (next < 0 || next >= static_cast<int>(mEntries.size())) return false;
  mIndex = next;
  return true;
}

std::string History::currentUrl() const {
  return (mIndex >= 0 && mIndex < static_cast<int>(mEntries.size()))
             ? mEntries[static_cast<size_t>(mIndex)].url
             : std::string{};
}

std::string History::currentState() const {
  return (mIndex >= 0 && mIndex < static_cast<int>(mEntries.size()))
             ? mEntries[static_cast<size_t>(mIndex)].stateJson
             : std::string{};
}

Window::Window() : mDocument(std::make_unique<Document>()) {}

void Window::setDocument(std::unique_ptr<Document> doc) {
  mDocument = doc ? std::move(doc) : std::make_unique<Document>();
}

}  // namespace dom
