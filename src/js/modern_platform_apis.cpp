/* MPL 2.0 - js/modern_platform_apis
 *
 * Реализация современных веб-платформенных API Firefox 130:
 *   1. HTMLDialogElement (show(), showModal(), close(returnValue), open, returnValue)
 *   2. HTML Popover API (popover, showPopover(), hidePopover(), togglePopover(force))
 *   3. W3C DOM Range и Selection API (document.createRange(), window.getSelection())
 *   4. window.location (href, protocol, host, hostname, port, pathname, search, hash, origin)
 *      и расширенный window.history (pushState, replaceState, go, state, popstate)
 *   5. ES Modules загрузчик (<script type="module">, <script type="importmap">,
 *      import/export трансляция, граф модулей с кэшированием и import.meta.url)
 */
#include <algorithm>
#include <cctype>
#include <cstring>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "js/dom_bridge.hpp"
#include "media/containers.hpp"
#include "media/wav_codec.hpp"
#include "media/web_audio.hpp"
#include "network/url/standard_url.hpp"
#include "security/origin.hpp"

namespace js {

namespace {

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string TrimAscii(std::string_view s) {
  size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return std::string(s.substr(a, b - a));
}

std::string JsQuoteString(std::string_view s) {
  std::string out = "\"";
  for (char c : s) {
    if (c == '\\') out += "\\\\";
    else if (c == '"') out += "\\\"";
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else out.push_back(c);
  }
  out.push_back('"');
  return out;
}

// Собираем линейный список всех текстовых узлов поддерева в порядке документа.
void CollectTextNodes(dom::Node* root, std::vector<dom::Text*>& out) {
  if (!root) return;
  if (root->nodeType() == dom::NodeType::Text) {
    out.push_back(static_cast<dom::Text*>(root));
    return;
  }
  for (const auto& ch : root->childNodes()) {
    CollectTextNodes(ch.get(), out);
  }
}

bool IsAncestorOrSelf(const dom::Node* anc, const dom::Node* node) {
  for (const dom::Node* cur = node; cur != nullptr; cur = cur->parentNode()) {
    if (cur == anc) return true;
  }
  return false;
}

dom::Node* FindCommonAncestor(dom::Node* a, dom::Node* b) {
  if (!a || !b) return nullptr;
  for (dom::Node* cur = a; cur != nullptr; cur = cur->parentNode()) {
    if (IsAncestorOrSelf(cur, b)) return cur;
  }
  return a->ownerDocument();
}

//-----------------------------------------------------------------------------
// Транслятор ES Modules (import / export / import.meta) -> замыкание VM
//-----------------------------------------------------------------------------

std::string TranspileEsModule(std::string_view src, std::string_view moduleUrl) {
  std::string out;
  out += "const __meta = { url: " + JsQuoteString(moduleUrl) + " };\n";

  // Построчная разборка директив import / export верхнего уровня
  std::istringstream iss{std::string(src)};
  std::string line;
  int importCounter = 0;

  auto replaceImportMeta = [](std::string s) {
    size_t pos = 0;
    while ((pos = s.find("import.meta", pos)) != std::string::npos) {
      s.replace(pos, 11, "__meta");
      pos += 6;
    }
    return s;
  };

  while (std::getline(iss, line)) {
    std::string trimmed = TrimAscii(line);
    if (trimmed.rfind("import ", 0) == 0 || trimmed.rfind("import\"", 0) == 0 ||
        trimmed.rfind("import'", 0) == 0) {
      // Ищем спецификатор в кавычках в конце строки
      size_t qEnd = trimmed.find_last_of("\"'");
      if (qEnd != std::string::npos && qEnd > 0) {
        char qChar = trimmed[qEnd];
        size_t qStart = trimmed.rfind(qChar, qEnd - 1);
        if (qStart != std::string::npos) {
          std::string spec = trimmed.substr(qStart + 1, qEnd - qStart - 1);
          std::string modVar = "__imp_" + std::to_string(importCounter++);
          std::string beforeFrom = trimmed.substr(6, qStart - 6);
          if (auto fromPos = beforeFrom.rfind("from"); fromPos != std::string::npos) {
            beforeFrom = TrimAscii(beforeFrom.substr(0, fromPos));
          } else {
            beforeFrom = TrimAscii(beforeFrom);
          }

          out += "const " + modVar + " = __ffcpp_require(" + JsQuoteString(spec) + ");\n";
          if (beforeFrom.empty()) {
            // side-effect import "url";
          } else if (beforeFrom.rfind("* as ", 0) == 0) {
            std::string ns = TrimAscii(beforeFrom.substr(5));
            out += "const " + ns + " = " + modVar + ";\n";
          } else {
            // Может быть: def, { a, b as c } или { a, b as c } или def
            size_t lb = beforeFrom.find('{');
            size_t rb = beforeFrom.find('}');
            if (lb != std::string::npos && rb != std::string::npos && rb > lb) {
              std::string defPart = TrimAscii(beforeFrom.substr(0, lb));
              if (!defPart.empty() && defPart.back() == ',') defPart.pop_back();
              defPart = TrimAscii(defPart);
              if (!defPart.empty()) {
                out += "const " + defPart + " = " + modVar + "[\"default\"];\n";
              }
              std::string inside = beforeFrom.substr(lb + 1, rb - lb - 1);
              std::istringstream parts(inside);
              std::string tok;
              while (std::getline(parts, tok, ',')) {
                tok = TrimAscii(tok);
                if (tok.empty()) continue;
                size_t asPos = tok.find(" as ");
                if (asPos != std::string::npos) {
                  std::string orig = TrimAscii(tok.substr(0, asPos));
                  std::string alias = TrimAscii(tok.substr(asPos + 4));
                  out += "const " + alias + " = " + modVar + "[" + JsQuoteString(orig) + "];\n";
                } else {
                  out += "const " + tok + " = " + modVar + "[" + JsQuoteString(tok) + "];\n";
                }
              }
            } else {
              out += "const " + beforeFrom + " = " + modVar + "[\"default\"];\n";
            }
          }
          continue;
        }
      }
    }

    if (trimmed.rfind("export default ", 0) == 0) {
      std::string expr = replaceImportMeta(trimmed.substr(15));
      out += "__exports[\"default\"] = " + expr + "\n";
      continue;
    }

    if (trimmed.rfind("export ", 0) == 0) {
      std::string rest = TrimAscii(trimmed.substr(7));
      if (!rest.empty() && rest[0] == '{') {
        // Поддержка export { a, b as c } from "spec"; и локального export { a, b as c };
        size_t rb = rest.find('}');
        if (rb != std::string::npos) {
          std::string inside = rest.substr(1, rb - 1);
          std::string afterBrace = TrimAscii(rest.substr(rb + 1));
          std::string sourceVar;
          if (afterBrace.rfind("from", 0) == 0) {
            size_t qEnd = afterBrace.find_last_of("\"'");
            if (qEnd != std::string::npos && qEnd > 0) {
              char qChar = afterBrace[qEnd];
              size_t qStart = afterBrace.rfind(qChar, qEnd - 1);
              if (qStart != std::string::npos) {
                std::string spec = afterBrace.substr(qStart + 1, qEnd - qStart - 1);
                sourceVar = "__reexp_" + std::to_string(importCounter++);
                out += "const " + sourceVar + " = __ffcpp_require(" + JsQuoteString(spec) + ");\n";
              }
            }
          }
          std::istringstream parts(inside);
          std::string tok;
          while (std::getline(parts, tok, ',')) {
            tok = TrimAscii(tok);
            if (tok.empty()) continue;
            size_t asPos = tok.find(" as ");
            std::string local = (asPos != std::string::npos) ? TrimAscii(tok.substr(0, asPos)) : tok;
            std::string exported = (asPos != std::string::npos) ? TrimAscii(tok.substr(asPos + 4)) : tok;
            if (!sourceVar.empty()) {
              out += "__exports[" + JsQuoteString(exported) + "] = " + sourceVar +
                     "[" + JsQuoteString(local) + "];\n";
            } else {
              out += "__exports[" + JsQuoteString(exported) + "] = " + local + ";\n";
            }
          }
          continue;
        }
      }
      // export const/let/var/function/class NAME ...
      out += replaceImportMeta(rest) + "\n";
      // Извлекаем имя объявления после ключевого слова
      size_t sp = rest.find_first_of(" \t");
      if (sp != std::string::npos) {
        std::string kw = rest.substr(0, sp);
        std::string afterKw = TrimAscii(rest.substr(sp + 1));
        if (kw == "async" && afterKw.rfind("function", 0) == 0) {
          afterKw = TrimAscii(afterKw.substr(8));
        }
        if (!afterKw.empty() && afterKw[0] == '*') {
          afterKw = TrimAscii(afterKw.substr(1));
        }
        size_t nameEnd = 0;
        while (nameEnd < afterKw.size() &&
               (std::isalnum(static_cast<unsigned char>(afterKw[nameEnd])) ||
                afterKw[nameEnd] == '_' || afterKw[nameEnd] == '$')) {
          ++nameEnd;
        }
        if (nameEnd > 0) {
          std::string sym = afterKw.substr(0, nameEnd);
          out += "__exports[" + JsQuoteString(sym) + "] = " + sym + ";\n";
        }
      }
      continue;
    }

    out += replaceImportMeta(line) + "\n";
  }
  return out;
}

}  // namespace

//-----------------------------------------------------------------------------
// HTMLDialogElement и Popover API на DOM-элементах
//-----------------------------------------------------------------------------
void DomBridge::InstallDialogAndPopoverMethods(JsObject* obj, dom::Element* el) {
  if (!obj || !el) return;

  // Popover API (HTML Standard §6.12) доступен на любом HTMLElement
  obj->defineData("showPopover", Value::Object(mRt.newNativeFunction(
      "showPopover", [el](Runtime& rt, Value, const std::vector<Value>&) {
        if (!el->hasAttribute("popover")) {
          rt.throwError("NotSupportedError", "Element does not have a popover attribute");
        }
        if (el->popoverOpen) return Value::Undefined();
        std::string mode = ToLowerAscii(el->getAttribute("popover"));
        bool isAuto = mode.empty() || mode == "auto";
        if (isAuto && el->ownerDocument()) {
          // Режим auto автоматически закрывает другие открытые auto-поповеры
          for (dom::Element* other : el->ownerDocument()->querySelectorAll("[popover]")) {
            if (other != el && other->popoverOpen) {
              std::string om = ToLowerAscii(other->getAttribute("popover"));
              if (om.empty() || om == "auto") {
                other->popoverOpen = false;
                dom::Event tg("toggle", false, false);
                other->dispatchEvent(tg);
              }
            }
          }
        }
        dom::Event bt("beforetoggle", false, true);
        if (!el->dispatchEvent(bt)) return Value::Undefined();
        el->popoverOpen = true;
        dom::Event tg("toggle", false, false);
        el->dispatchEvent(tg);
        return Value::Undefined();
      })));

  obj->defineData("hidePopover", Value::Object(mRt.newNativeFunction(
      "hidePopover", [el](Runtime& rt, Value, const std::vector<Value>&) {
        if (!el->hasAttribute("popover")) {
          rt.throwError("NotSupportedError", "Element does not have a popover attribute");
        }
        if (!el->popoverOpen) return Value::Undefined();
        dom::Event bt("beforetoggle", false, false);
        el->dispatchEvent(bt);
        el->popoverOpen = false;
        dom::Event tg("toggle", false, false);
        el->dispatchEvent(tg);
        return Value::Undefined();
      })));

  obj->defineData("togglePopover", Value::Object(mRt.newNativeFunction(
      "togglePopover", [el, obj](Runtime& rt, Value, const std::vector<Value>& a) {
        if (!el->hasAttribute("popover")) {
          rt.throwError("NotSupportedError", "Element does not have a popover attribute");
        }
        bool wantOpen = (!a.empty() && !a[0].isUndefined()) ? a[0].toBoolean() : !el->popoverOpen;
        if (wantOpen && !el->popoverOpen) {
          Value fn = obj->get("showPopover", &rt, obj);
          rt.call(fn, Value::Object(obj), {});
        } else if (!wantOpen && el->popoverOpen) {
          Value fn = obj->get("hidePopover", &rt, obj);
          rt.call(fn, Value::Object(obj), {});
        }
        return Value::Bool(el->popoverOpen);
      })));

  // HTMLDialogElement (show(), showModal(), close(returnValue))
  if (el->localName() == "dialog") {
    obj->defineData("show", Value::Object(mRt.newNativeFunction(
        "show", [el](Runtime&, Value, const std::vector<Value>&) {
          if (!el->hasAttribute("open")) {
            el->isModalDialog = false;
            el->setAttribute("open", "");
            dom::Event tg("toggle", false, false);
            el->dispatchEvent(tg);
          }
          return Value::Undefined();
        })));

    obj->defineData("showModal", Value::Object(mRt.newNativeFunction(
        "showModal", [el](Runtime& rt, Value, const std::vector<Value>&) {
          if (el->hasAttribute("open")) {
            rt.throwError("InvalidStateError", "Dialog is already open");
          }
          el->isModalDialog = true;
          el->setAttribute("open", "");
          dom::Event tg("toggle", false, false);
          el->dispatchEvent(tg);
          return Value::Undefined();
        })));

    obj->defineData("close", Value::Object(mRt.newNativeFunction(
        "close", [el](Runtime&, Value, const std::vector<Value>& a) {
          if (!el->hasAttribute("open")) return Value::Undefined();
          if (!a.empty() && !a[0].isUndefined()) {
            el->dialogReturnValue = a[0].toString();
          }
          el->isModalDialog = false;
          el->removeAttribute("open");
          dom::Event ev("close", false, false);
          el->dispatchEvent(ev);
          return Value::Undefined();
        })));
  }
}

//-----------------------------------------------------------------------------
// Range, Selection, window.location, расширенный history и ES Modules
//-----------------------------------------------------------------------------
void DomBridge::InstallModernPlatformApis() {
  auto defGlobal = [&](const std::string& name, Value v) {
    mRt.globalObject()->defineData(name, v);
    mRt.globalEnv()->define(name, std::move(v), false, true);
  };

  //===========================================================================
  // 1. window.location (WHATWG HTML §7.1.3 поверх network::url::StandardUrl)
  //===========================================================================
  auto* locObj = mRt.heap().allocate<JsObject>(ObjectKind::Host, mRt.objectProto());
  locObj->hostTag = "Location";
  locObj->hostGetter = [this](Runtime&, const std::string& key) -> std::optional<Value> {
    const std::string& href = mWindow.document().url;
    auto u = network::url::StandardUrl::Parse(href, nullptr);
    if (key == "href") return Value::String(href);
    if (key == "protocol") return Value::String(u.IsValid() ? (u.Scheme() + ":") : "");
    if (key == "hostname") return Value::String(u.IsValid() ? u.Host() : "");
    if (key == "port") return Value::String((u.IsValid() && u.Port() >= 0) ? std::to_string(u.Port()) : "");
    if (key == "host") {
      if (!u.IsValid()) return Value::String("");
      std::string h = u.Host();
      if (u.Port() >= 0) h += ":" + std::to_string(u.Port());
      return Value::String(h);
    }
    if (key == "pathname") {
      if (!u.IsValid()) return Value::String("");
      std::string p = u.FilePath();
      return Value::String(p.empty() ? "/" : p);
    }
    if (key == "search") {
      if (!u.IsValid() || u.Query().empty()) return Value::String("");
      return Value::String("?" + u.Query());
    }
    if (key == "hash") {
      if (!u.IsValid() || u.Ref().empty()) return Value::String("");
      return Value::String("#" + u.Ref());
    }
    if (key == "origin") return Value::String(u.IsValid() ? u.Origin() : "null");
    return std::nullopt;
  };
  locObj->hostSetter = [this](Runtime&, const std::string& key, const Value& v) -> bool {
    if (key == "href") {
      mWindow.document().url = v.toString();
      return true;
    }
    if (key == "hash") {
      std::string h = v.toString();
      if (!h.empty() && h[0] != '#') h.insert(h.begin(), '#');
      std::string& cur = mWindow.document().url;
      auto pos = cur.find('#');
      if (pos != std::string::npos) cur.erase(pos);
      cur += h;
      return true;
    }
    return false;
  };
  locObj->defineData("toString", Value::Object(mRt.newNativeFunction(
      "toString", [this](Runtime&, Value, const std::vector<Value>&) {
        return Value::String(mWindow.document().url);
      })));
  locObj->defineData("assign", Value::Object(mRt.newNativeFunction(
      "assign", [this](Runtime&, Value, const std::vector<Value>& a) {
        if (!a.empty()) {
          auto base = network::url::StandardUrl::Parse(mWindow.document().url, nullptr);
          std::string next = base.IsValid() ? base.Resolve(a[0].toString()) : a[0].toString();
          if (!next.empty()) {
            mWindow.document().url = next;
            mWindow.history.pushState(next, mWindow.document().title(), "");
          }
        }
        return Value::Undefined();
      })));
  locObj->defineData("replace", Value::Object(mRt.newNativeFunction(
      "replace", [this](Runtime&, Value, const std::vector<Value>& a) {
        if (!a.empty()) {
          auto base = network::url::StandardUrl::Parse(mWindow.document().url, nullptr);
          std::string next = base.IsValid() ? base.Resolve(a[0].toString()) : a[0].toString();
          if (!next.empty()) {
            mWindow.document().url = next;
            mWindow.history.replaceState(next, mWindow.document().title(), "");
          }
        }
        return Value::Undefined();
      })));
  defGlobal("location", Value::Object(locObj));

  // Прикрепляем document.location -> window.location
  Value docVal = mRt.globalObject()->get("document", &mRt, mRt.globalObject());
  if (docVal.isObject() && docVal.objVal) {
    docVal.objVal->defineData("location", Value::Object(locObj));
  }

  //===========================================================================
  // 2. W3C DOM Range & Selection API
  //===========================================================================
  struct RangeState {
    dom::Node* startContainer{nullptr};
    size_t startOffset{0};
    dom::Node* endContainer{nullptr};
    size_t endOffset{0};
  };

  auto rangeToString = [](const RangeState& st) -> std::string {
    if (!st.startContainer || !st.endContainer) return "";
    if (st.startContainer == st.endContainer) {
      if (st.startContainer->nodeType() == dom::NodeType::Text) {
        const std::string& data = static_cast<dom::Text*>(st.startContainer)->data();
        size_t s = std::min(st.startOffset, data.size());
        size_t e = std::min(st.endOffset, data.size());
        if (e <= s) return "";
        return data.substr(s, e - s);
      }
      std::string out;
      const auto& ch = st.startContainer->childNodes();
      size_t s = std::min(st.startOffset, ch.size());
      size_t e = std::min(st.endOffset, ch.size());
      for (size_t i = s; i < e; ++i) out += ch[i]->textContent();
      return out;
    }
    dom::Node* root = FindCommonAncestor(st.startContainer, st.endContainer);
    std::vector<dom::Text*> texts;
    CollectTextNodes(root, texts);
    bool inside = false;
    std::string out;
    for (dom::Text* tn : texts) {
      if (tn == st.startContainer || IsAncestorOrSelf(st.startContainer, tn)) {
        inside = true;
        const std::string& d = tn->data();
        size_t s = (tn == st.startContainer) ? std::min(st.startOffset, d.size()) : 0;
        if (tn == st.endContainer) {
          size_t e = std::min(st.endOffset, d.size());
          if (e > s) out += d.substr(s, e - s);
          break;
        }
        out += d.substr(s);
        continue;
      }
      if (!inside) continue;
      if (tn == st.endContainer || IsAncestorOrSelf(st.endContainer, tn)) {
        const std::string& d = tn->data();
        size_t e = (tn == st.endContainer) ? std::min(st.endOffset, d.size()) : d.size();
        out += d.substr(0, e);
        break;
      }
      out += tn->data();
    }
    return out;
  };

  auto makeRangeObj = [this, rangeToString](std::shared_ptr<RangeState> st) -> JsObject* {
    auto* r = mRt.heap().allocate<JsObject>(ObjectKind::Host, mRt.objectProto());
    r->hostTag = "Range";
    r->hostPtr = st.get();
    auto unwrapNode = [](const Value& v) -> dom::Node* {
      if (v.isObject() && v.objVal &&
          (v.objVal->hostTag == "Element" || v.objVal->hostTag == "Text" ||
           v.objVal->hostTag == "DocumentFragment" || v.objVal->hostTag == "Document")) {
        return static_cast<dom::Node*>(v.objVal->hostPtr);
      }
      return nullptr;
    };
    r->hostGetter = [this, st](Runtime&, const std::string& k) -> std::optional<Value> {
      if (k == "startContainer") return st->startContainer ? Value::Object(wrapNode(st->startContainer)) : Value::Null();
      if (k == "endContainer") return st->endContainer ? Value::Object(wrapNode(st->endContainer)) : Value::Null();
      if (k == "startOffset") return Value::Number(static_cast<double>(st->startOffset));
      if (k == "endOffset") return Value::Number(static_cast<double>(st->endOffset));
      if (k == "collapsed") {
        return Value::Bool(st->startContainer == st->endContainer &&
                           st->startOffset == st->endOffset);
      }
      if (k == "commonAncestorContainer") {
        auto* anc = FindCommonAncestor(st->startContainer, st->endContainer);
        return anc ? Value::Object(wrapNode(anc)) : Value::Null();
      }
      return std::nullopt;
    };
    r->defineData("setStart", Value::Object(mRt.newNativeFunction(
        "setStart", [st, unwrapNode](Runtime&, Value, const std::vector<Value>& a) {
          if (a.size() >= 2) {
            st->startContainer = unwrapNode(a[0]);
            st->startOffset = static_cast<size_t>(std::max(0, a[1].toInt32()));
          }
          return Value::Undefined();
        })));
    r->defineData("setEnd", Value::Object(mRt.newNativeFunction(
        "setEnd", [st, unwrapNode](Runtime&, Value, const std::vector<Value>& a) {
          if (a.size() >= 2) {
            st->endContainer = unwrapNode(a[0]);
            st->endOffset = static_cast<size_t>(std::max(0, a[1].toInt32()));
          }
          return Value::Undefined();
        })));
    r->defineData("selectNode", Value::Object(mRt.newNativeFunction(
        "selectNode", [st, unwrapNode](Runtime&, Value, const std::vector<Value>& a) {
          if (!a.empty()) {
            if (auto* n = unwrapNode(a[0]); n && n->parentNode()) {
              auto* p = n->parentNode();
              size_t idx = 0;
              for (size_t i = 0; i < p->childNodes().size(); ++i) {
                if (p->childNodes()[i].get() == n) { idx = i; break; }
              }
              st->startContainer = p;
              st->startOffset = idx;
              st->endContainer = p;
              st->endOffset = idx + 1;
            }
          }
          return Value::Undefined();
        })));
    r->defineData("selectNodeContents", Value::Object(mRt.newNativeFunction(
        "selectNodeContents", [st, unwrapNode](Runtime&, Value, const std::vector<Value>& a) {
          if (!a.empty()) {
            if (auto* n = unwrapNode(a[0])) {
              st->startContainer = n;
              st->startOffset = 0;
              st->endContainer = n;
              st->endOffset = (n->nodeType() == dom::NodeType::Text)
                                  ? static_cast<dom::Text*>(n)->data().size()
                                  : n->childNodes().size();
            }
          }
          return Value::Undefined();
        })));
    r->defineData("collapse", Value::Object(mRt.newNativeFunction(
        "collapse", [st](Runtime&, Value, const std::vector<Value>& a) {
          bool toStart = !a.empty() && a[0].toBoolean();
          if (toStart) {
            st->endContainer = st->startContainer;
            st->endOffset = st->startOffset;
          } else {
            st->startContainer = st->endContainer;
            st->startOffset = st->endOffset;
          }
          return Value::Undefined();
        })));
    r->defineData("toString", Value::Object(mRt.newNativeFunction(
        "toString", [st, rangeToString](Runtime&, Value, const std::vector<Value>&) {
          return Value::String(rangeToString(*st));
        })));
    r->defineData("deleteContents", Value::Object(mRt.newNativeFunction(
        "deleteContents", [st](Runtime&, Value, const std::vector<Value>&) {
          if (st->startContainer && st->startContainer == st->endContainer &&
              st->startContainer->nodeType() == dom::NodeType::Text) {
            auto* tn = static_cast<dom::Text*>(st->startContainer);
            std::string d = tn->data();
            size_t s = std::min(st->startOffset, d.size());
            size_t e = std::min(st->endOffset, d.size());
            if (e > s) {
              d.erase(s, e - s);
              tn->setData(d);
              st->endOffset = s;
            }
          }
          return Value::Undefined();
        })));
    r->defineData("extractContents", Value::Object(mRt.newNativeFunction(
        "extractContents", [this, st, rangeToString](Runtime&, Value, const std::vector<Value>&) {
          std::string extracted = rangeToString(*st);
          if (st->startContainer && st->startContainer == st->endContainer &&
              st->startContainer->nodeType() == dom::NodeType::Text) {
            auto* tn = static_cast<dom::Text*>(st->startContainer);
            std::string d = tn->data();
            size_t s = std::min(st->startOffset, d.size());
            size_t e = std::min(st->endOffset, d.size());
            if (e > s) {
              d.erase(s, e - s);
              tn->setData(d);
              st->endOffset = s;
            }
          }
          auto frag = mWindow.document().createDocumentFragment();
          if (!extracted.empty()) {
            frag->appendChild(mWindow.document().createTextNode(extracted));
          }
          dom::Node* raw = frag.get();
          (*mDetachedPool)[raw] = std::move(frag);
          return Value::Object(wrapNode(raw));
        })));
    r->defineData("cloneContents", Value::Object(mRt.newNativeFunction(
        "cloneContents", [this, st, rangeToString](Runtime&, Value, const std::vector<Value>&) {
          std::string copied = rangeToString(*st);
          auto frag = mWindow.document().createDocumentFragment();
          if (!copied.empty()) {
            frag->appendChild(mWindow.document().createTextNode(copied));
          }
          dom::Node* raw = frag.get();
          (*mDetachedPool)[raw] = std::move(frag);
          return Value::Object(wrapNode(raw));
        })));
    r->defineData("cloneRange", Value::Object(mRt.newNativeFunction(
        "cloneRange", [st](Runtime& rt, Value, const std::vector<Value>&) {
          auto copy = std::make_shared<RangeState>(*st);
          // Делегируем создание через document.createRange() и копируем границы
          Value docV = rt.globalObject()->get("document", &rt, rt.globalObject());
          Value createFn = docV.objVal->get("createRange", &rt, docV.objVal);
          Value nr = rt.call(createFn, docV, {});
          if (nr.isObject() && nr.objVal && nr.objVal->hostPtr) {
            *static_cast<RangeState*>(nr.objVal->hostPtr) = *copy;
          }
          return nr;
        })));
    // Держим shared_ptr живым на объекте через замыкание hostGetter
    return r;
  };

  if (docVal.isObject() && docVal.objVal) {
    docVal.objVal->defineData("createRange", Value::Object(mRt.newNativeFunction(
        "createRange", [this, makeRangeObj](Runtime&, Value, const std::vector<Value>&) {
          auto st = std::make_shared<RangeState>();
          st->startContainer = &mWindow.document();
          st->endContainer = &mWindow.document();
          return Value::Object(makeRangeObj(st));
        })));
  }

  // Selection singleton
  auto selRanges = std::make_shared<std::vector<JsObject*>>();
  auto* selPinArr = mRt.newArray();
  auto* selObj = mRt.heap().allocate<JsObject>(ObjectKind::Host, mRt.objectProto());
  selObj->hostTag = "Selection";
  selObj->defineData("__ranges", Value::Object(selPinArr), false, false, false);
  selObj->hostGetter = [selRanges](Runtime& r, const std::string& k) -> std::optional<Value> {
    if (k == "rangeCount") return Value::Number(static_cast<double>(selRanges->size()));
    if (k == "isCollapsed") {
      if (selRanges->empty()) return Value::Bool(true);
      return (*selRanges)[0]->get("collapsed", &r, (*selRanges)[0]);
    }
    if (k == "anchorNode" && !selRanges->empty()) {
      return (*selRanges)[0]->get("startContainer", &r, (*selRanges)[0]);
    }
    if (k == "focusNode" && !selRanges->empty()) {
      return (*selRanges)[0]->get("endContainer", &r, (*selRanges)[0]);
    }
    if (k == "anchorOffset") {
      return selRanges->empty() ? Value::Number(0)
                                : (*selRanges)[0]->get("startOffset", &r, (*selRanges)[0]);
    }
    if (k == "focusOffset") {
      return selRanges->empty() ? Value::Number(0)
                                : (*selRanges)[0]->get("endOffset", &r, (*selRanges)[0]);
    }
    return std::nullopt;
  };
  selObj->defineData("addRange", Value::Object(mRt.newNativeFunction(
      "addRange", [selRanges, selPinArr](Runtime&, Value, const std::vector<Value>& a) {
        if (!a.empty() && a[0].isObject() && a[0].objVal && a[0].objVal->hostTag == "Range") {
          selRanges->push_back(a[0].objVal);
          selPinArr->elements.push_back(a[0]);
        }
        return Value::Undefined();
      })));
  selObj->defineData("getRangeAt", Value::Object(mRt.newNativeFunction(
      "getRangeAt", [selRanges](Runtime& r, Value, const std::vector<Value>& a) {
        int idx = a.empty() ? 0 : a[0].toInt32();
        if (idx < 0 || static_cast<size_t>(idx) >= selRanges->size()) {
          r.throwError("IndexSizeError", "Selection range index out of bounds");
        }
        return Value::Object((*selRanges)[static_cast<size_t>(idx)]);
      })));
  selObj->defineData("removeAllRanges", Value::Object(mRt.newNativeFunction(
      "removeAllRanges", [selRanges, selPinArr](Runtime&, Value, const std::vector<Value>&) {
        selRanges->clear();
        selPinArr->elements.clear();
        return Value::Undefined();
      })));
  selObj->defineData("selectAllChildren", Value::Object(mRt.newNativeFunction(
      "selectAllChildren", [selRanges, selPinArr](Runtime& r, Value, const std::vector<Value>& a) {
        if (a.empty()) return Value::Undefined();
        selRanges->clear();
        selPinArr->elements.clear();
        Value docV = r.globalObject()->get("document", &r, r.globalObject());
        Value nr = r.call(docV.objVal->get("createRange", &r, docV.objVal), docV, {});
        if (nr.isObject() && nr.objVal) {
          r.call(nr.objVal->get("selectNodeContents", &r, nr.objVal), nr, {a[0]});
          selRanges->push_back(nr.objVal);
          selPinArr->elements.push_back(nr);
        }
        return Value::Undefined();
      })));
  selObj->defineData("toString", Value::Object(mRt.newNativeFunction(
      "toString", [selRanges](Runtime& r, Value, const std::vector<Value>&) {
        std::string out;
        for (JsObject* rg : *selRanges) {
          Value fn = rg->get("toString", &r, rg);
          if (fn.isCallable()) out += r.call(fn, Value::Object(rg), {}).toString();
        }
        return Value::String(out);
      })));
  mSelectionObj = selObj;
  mRt.globalObject()->defineData("__ffcpp_selection", Value::Object(selObj), false, false, false);

  auto getSelFn = mRt.newNativeFunction(
      "getSelection", [this](Runtime&, Value, const std::vector<Value>&) {
        return Value::Object(mSelectionObj);
      });
  defGlobal("getSelection", Value::Object(getSelFn));
  if (docVal.isObject() && docVal.objVal) {
    docVal.objVal->defineData("getSelection", Value::Object(getSelFn));
  }

  //===========================================================================
  // 3. Cross-Origin Isolation (window.crossOriginIsolated) и Permissions-Policy
  //===========================================================================
  defGlobal("crossOriginIsolated", Value::Bool(mCrossOriginIsolated));
  if (docVal.isObject() && docVal.objVal) {
    auto* ppObj = mRt.newObject();
    ppObj->defineData("allowsFeature", Value::Object(mRt.newNativeFunction(
        "allowsFeature", [this](Runtime&, Value, const std::vector<Value>& a) {
          if (a.empty()) return Value::Bool(false);
          auto docOrig = security::Origin::fromUrl(mWindow.document().url);
          auto targetOrig = (a.size() >= 2 && !a[1].isNullish())
                                ? security::Origin::fromUrl(a[1].toString())
                                : docOrig;
          return Value::Bool(mPermissionsPolicy.isFeatureAllowed(
              a[0].toString(), docOrig, targetOrig));
        })));
    ppObj->defineData("features", Value::Object(mRt.newNativeFunction(
        "features", [this](Runtime& rt, Value, const std::vector<Value>&) {
          std::vector<Value> arr;
          for (const auto& f : mPermissionsPolicy.declaredFeatures()) {
            arr.push_back(Value::String(f));
          }
          return Value::Object(rt.newArray(std::move(arr)));
        })));
    docVal.objVal->defineData("permissionsPolicy", Value::Object(ppObj));
    docVal.objVal->defineData("featurePolicy", Value::Object(ppObj));
  }

  //===========================================================================
  // 4. WebAuthn / FIDO2 (navigator.credentials.create / get)
  //===========================================================================
  if (!mWebAuthn) {
    mWebAuthn = std::make_shared<security::webauthn::WebAuthnAuthenticator>();
  }
  auto extractBytes = [](const Value& v) -> std::vector<uint8_t> {
    if (v.isObject() && v.objVal) {
      if (v.objVal->kind() == ObjectKind::TypedArray) return v.objVal->rawBytes;
      if (v.objVal->kind() == ObjectKind::Array) {
        std::vector<uint8_t> out;
        out.reserve(v.objVal->elements.size());
        for (const auto& el : v.objVal->elements) {
          out.push_back(static_cast<uint8_t>(el.toInt32() & 0xFF));
        }
        return out;
      }
    }
    if (v.isString()) {
      const std::string s = v.toString();
      return std::vector<uint8_t>(s.begin(), s.end());
    }
    return {};
  };
  auto makeUint8Array = [](Runtime& rt, const std::vector<uint8_t>& bytes) -> Value {
    auto* ta = rt.newTypedArray(TypedArrayKind::Uint8, bytes.size());
    ta->rawBytes = bytes;
    return Value::Object(ta);
  };

  Value navVal = mRt.globalObject()->get("navigator", &mRt, mRt.globalObject());
  if (navVal.isObject() && navVal.objVal) {
    auto* credsObj = mRt.newObject();
    credsObj->defineData("create", Value::Object(mRt.newNativeFunction(
        "create", [this, extractBytes, makeUint8Array](
                      Runtime& rt, Value, const std::vector<Value>& a) {
          auto* prom = rt.newPromise();
          if (a.empty() || !a[0].isObject() || !a[0].objVal) {
            rt.rejectPromise(prom, Value::Object(rt.newError("TypeError", "Missing options")));
            return Value::Object(prom);
          }
          Value pkVal = a[0].objVal->get("publicKey", &rt, a[0].objVal);
          if (!pkVal.isObject() || !pkVal.objVal) {
            rt.rejectPromise(prom, Value::Object(rt.newError("NotSupportedError", "publicKey required")));
            return Value::Object(prom);
          }
          auto docOrig = security::Origin::fromUrl(mWindow.document().url);
          security::webauthn::CreateOptions opts;
          opts.origin = docOrig.serialize();
          opts.rpId = docOrig.host;
          Value rpVal = pkVal.objVal->get("rp", &rt, pkVal.objVal);
          if (rpVal.isObject() && rpVal.objVal) {
            Value idV = rpVal.objVal->get("id", &rt, rpVal.objVal);
            if (idV.isString() && !idV.toString().empty()) opts.rpId = idV.toString();
          }
          opts.challenge = extractBytes(pkVal.objVal->get("challenge", &rt, pkVal.objVal));
          Value userVal = pkVal.objVal->get("user", &rt, pkVal.objVal);
          if (userVal.isObject() && userVal.objVal) {
            opts.userId = extractBytes(userVal.objVal->get("id", &rt, userVal.objVal));
            opts.userName = userVal.objVal->get("name", &rt, userVal.objVal).toString();
          }
          auto att = mWebAuthn->makeCredential(opts);
          if (!att.ok) {
            rt.rejectPromise(prom, Value::Object(rt.newError("NotAllowedError", att.error)));
            return Value::Object(prom);
          }
          auto* credObj = rt.newObject();
          credObj->defineData("type", Value::String("public-key"));
          credObj->defineData("id", Value::String(security::webauthn::Base64UrlEncode(att.credentialId)));
          credObj->defineData("rawId", makeUint8Array(rt, att.credentialId));
          auto* respObj = rt.newObject();
          std::vector<uint8_t> cdBytes(att.clientDataJson.begin(), att.clientDataJson.end());
          respObj->defineData("clientDataJSON", makeUint8Array(rt, cdBytes));
          respObj->defineData("attestationObject", makeUint8Array(rt, att.attestationObject));
          respObj->defineData("authenticatorData", makeUint8Array(rt, att.authenticatorData));
          respObj->defineData("publicKeyPem", Value::String(att.publicKeyPem));
          credObj->defineData("response", Value::Object(respObj));
          rt.resolvePromise(prom, Value::Object(credObj));
          return Value::Object(prom);
        })));

    credsObj->defineData("get", Value::Object(mRt.newNativeFunction(
        "get", [this, extractBytes, makeUint8Array](
                   Runtime& rt, Value, const std::vector<Value>& a) {
          auto* prom = rt.newPromise();
          if (a.empty() || !a[0].isObject() || !a[0].objVal) {
            rt.rejectPromise(prom, Value::Object(rt.newError("TypeError", "Missing options")));
            return Value::Object(prom);
          }
          Value pkVal = a[0].objVal->get("publicKey", &rt, a[0].objVal);
          if (!pkVal.isObject() || !pkVal.objVal) {
            rt.rejectPromise(prom, Value::Object(rt.newError("NotSupportedError", "publicKey required")));
            return Value::Object(prom);
          }
          auto docOrig = security::Origin::fromUrl(mWindow.document().url);
          security::webauthn::GetOptions opts;
          opts.origin = docOrig.serialize();
          opts.rpId = docOrig.host;
          Value rpIdV = pkVal.objVal->get("rpId", &rt, pkVal.objVal);
          if (rpIdV.isString() && !rpIdV.toString().empty()) opts.rpId = rpIdV.toString();
          opts.challenge = extractBytes(pkVal.objVal->get("challenge", &rt, pkVal.objVal));
          Value allowV = pkVal.objVal->get("allowCredentials", &rt, pkVal.objVal);
          if (allowV.isObject() && allowV.objVal && allowV.objVal->kind() == ObjectKind::Array) {
            for (const auto& entry : allowV.objVal->elements) {
              if (entry.isObject() && entry.objVal) {
                auto cid = extractBytes(entry.objVal->get("id", &rt, entry.objVal));
                if (!cid.empty()) opts.allowCredentialIds.push_back(std::move(cid));
              }
            }
          }
          auto asrt = mWebAuthn->getAssertion(opts);
          if (!asrt.ok) {
            rt.rejectPromise(prom, Value::Object(rt.newError("NotAllowedError", asrt.error)));
            return Value::Object(prom);
          }
          auto* credObj = rt.newObject();
          credObj->defineData("type", Value::String("public-key"));
          credObj->defineData("id", Value::String(security::webauthn::Base64UrlEncode(asrt.credentialId)));
          credObj->defineData("rawId", makeUint8Array(rt, asrt.credentialId));
          auto* respObj = rt.newObject();
          std::vector<uint8_t> cdBytes(asrt.clientDataJson.begin(), asrt.clientDataJson.end());
          respObj->defineData("clientDataJSON", makeUint8Array(rt, cdBytes));
          respObj->defineData("authenticatorData", makeUint8Array(rt, asrt.authenticatorData));
          respObj->defineData("signature", makeUint8Array(rt, asrt.signatureDer));
          respObj->defineData("userHandle", makeUint8Array(rt, asrt.userHandle));
          credObj->defineData("response", Value::Object(respObj));
          rt.resolvePromise(prom, Value::Object(credObj));
          return Value::Object(prom);
        })));
    navVal.objVal->defineData("credentials", Value::Object(credsObj));
  }

  //===========================================================================
  // 5. OfflineAudioContext (W3C Web Audio API поверх media::OfflineAudioContext)
  //===========================================================================
  defGlobal("OfflineAudioContext", Value::Object(mRt.newNativeFunction(
      "OfflineAudioContext", [](Runtime& rt, Value, const std::vector<Value>& a) {
        uint32_t ch = a.size() > 0 ? static_cast<uint32_t>(std::max(1, a[0].toInt32())) : 2;
        size_t len = a.size() > 1 ? static_cast<size_t>(std::max(1, a[1].toInt32())) : 44100;
        uint32_t sr = a.size() > 2 ? static_cast<uint32_t>(std::max(8000, a[2].toInt32())) : 44100;
        auto ctx = std::make_shared<media::OfflineAudioContext>(ch, len, sr);
        auto* ctxObj = rt.newObject();
        ctxObj->defineData("sampleRate", Value::Number(static_cast<double>(sr)));
        ctxObj->defineData("length", Value::Number(static_cast<double>(len)));

        auto wrapAudioNode = [ctx](Runtime& r, media::AudioNode* raw) -> JsObject* {
          auto* n = r.heap().allocate<JsObject>(ObjectKind::Host, r.objectProto());
          n->hostTag = "AudioNode";
          n->hostPtr = raw;
          n->defineData("connect", Value::Object(r.newNativeFunction(
              "connect", [ctx, raw](Runtime&, Value, const std::vector<Value>& ca) {
                if (!ca.empty() && ca[0].isObject() && ca[0].objVal &&
                    ca[0].objVal->hostTag == "AudioNode" && ca[0].objVal->hostPtr) {
                  raw->connect(static_cast<media::AudioNode*>(ca[0].objVal->hostPtr));
                  return ca[0];
                }
                return Value::Undefined();
              })));
          return n;
        };

        auto* destObj = wrapAudioNode(rt, ctx->destination());
        ctxObj->defineData("destination", Value::Object(destObj));

        ctxObj->defineData("createOscillator", Value::Object(rt.newNativeFunction(
            "createOscillator", [ctx, wrapAudioNode](Runtime& r, Value, const std::vector<Value>&) {
              auto* osc = ctx->createOscillator(media::OscillatorType::Sine, 440.0);
              auto* o = wrapAudioNode(r, osc);
              auto* freqParam = r.heap().allocate<JsObject>(ObjectKind::Host, r.objectProto());
              freqParam->hostGetter = [ctx, osc](Runtime&, const std::string& k) -> std::optional<Value> {
                if (k == "value") return Value::Number(osc->frequencyHz);
                return std::nullopt;
              };
              freqParam->hostSetter = [ctx, osc](Runtime&, const std::string& k, const Value& v) -> bool {
                if (k == "value") { osc->frequencyHz = v.toNumber(); return true; }
                return false;
              };
              o->defineData("frequency", Value::Object(freqParam));
              o->defineData("start", Value::Object(r.newNativeFunction(
                  "start", [](Runtime&, Value, const std::vector<Value>&) { return Value::Undefined(); })));
              o->defineData("stop", Value::Object(r.newNativeFunction(
                  "stop", [](Runtime&, Value, const std::vector<Value>&) { return Value::Undefined(); })));
              return Value::Object(o);
            })));

        ctxObj->defineData("createGain", Value::Object(rt.newNativeFunction(
            "createGain", [ctx, wrapAudioNode](Runtime& r, Value, const std::vector<Value>&) {
              auto* g = ctx->createGain(1.0f);
              auto* o = wrapAudioNode(r, g);
              auto* gp = r.heap().allocate<JsObject>(ObjectKind::Host, r.objectProto());
              gp->hostGetter = [ctx, g](Runtime&, const std::string& k) -> std::optional<Value> {
                if (k == "value") return Value::Number(g->gain);
                return std::nullopt;
              };
              gp->hostSetter = [ctx, g](Runtime&, const std::string& k, const Value& v) -> bool {
                if (k == "value") { g->gain = static_cast<float>(v.toNumber()); return true; }
                return false;
              };
              o->defineData("gain", Value::Object(gp));
              return Value::Object(o);
            })));

        ctxObj->defineData("createDelay", Value::Object(rt.newNativeFunction(
            "createDelay", [ctx, wrapAudioNode](Runtime& r, Value, const std::vector<Value>& da) {
              double maxD = (!da.empty() && da[0].toNumber() > 0.0) ? da[0].toNumber() : 1.0;
              auto* d = ctx->createDelay(0.0, maxD);
              auto* o = wrapAudioNode(r, d);
              auto* dp = r.heap().allocate<JsObject>(ObjectKind::Host, r.objectProto());
              dp->hostGetter = [ctx, d](Runtime&, const std::string& k) -> std::optional<Value> {
                if (k == "value") return Value::Number(d->delaySeconds);
                return std::nullopt;
              };
              dp->hostSetter = [ctx, d](Runtime&, const std::string& k, const Value& v) -> bool {
                if (k == "value") { d->delaySeconds = std::max(0.0, v.toNumber()); return true; }
                return false;
              };
              o->defineData("delayTime", Value::Object(dp));
              return Value::Object(o);
            })));

        ctxObj->defineData("createStereoPanner", Value::Object(rt.newNativeFunction(
            "createStereoPanner", [ctx, wrapAudioNode](Runtime& r, Value, const std::vector<Value>&) {
              auto* sp = ctx->createStereoPanner(0.0f);
              auto* o = wrapAudioNode(r, sp);
              auto* pp = r.heap().allocate<JsObject>(ObjectKind::Host, r.objectProto());
              pp->hostGetter = [ctx, sp](Runtime&, const std::string& k) -> std::optional<Value> {
                if (k == "value") return Value::Number(sp->pan);
                return std::nullopt;
              };
              pp->hostSetter = [ctx, sp](Runtime&, const std::string& k, const Value& v) -> bool {
                if (k == "value") { sp->pan = static_cast<float>(v.toNumber()); return true; }
                return false;
              };
              o->defineData("pan", Value::Object(pp));
              return Value::Object(o);
            })));

        ctxObj->defineData("createDynamicsCompressor", Value::Object(rt.newNativeFunction(
            "createDynamicsCompressor", [ctx, wrapAudioNode](Runtime& r, Value, const std::vector<Value>&) {
              auto* dc = ctx->createDynamicsCompressor();
              auto* o = wrapAudioNode(r, dc);
              auto mkParam = [ctx](Runtime& r2, float* field) -> JsObject* {
                auto* p = r2.heap().allocate<JsObject>(ObjectKind::Host, r2.objectProto());
                p->hostGetter = [ctx, field](Runtime&, const std::string& k) -> std::optional<Value> {
                  if (k == "value") return Value::Number(*field);
                  return std::nullopt;
                };
                p->hostSetter = [ctx, field](Runtime&, const std::string& k, const Value& v) -> bool {
                  if (k == "value") { *field = static_cast<float>(v.toNumber()); return true; }
                  return false;
                };
                return p;
              };
              o->defineData("threshold", Value::Object(mkParam(r, &dc->thresholdDb)));
              o->defineData("knee", Value::Object(mkParam(r, &dc->kneeDb)));
              o->defineData("ratio", Value::Object(mkParam(r, &dc->ratio)));
              o->defineData("attack", Value::Object(mkParam(r, &dc->attackSec)));
              o->defineData("release", Value::Object(mkParam(r, &dc->releaseSec)));
              o->hostGetter = [ctx, dc](Runtime&, const std::string& k) -> std::optional<Value> {
                if (k == "reduction") return Value::Number(dc->reductionDb());
                return std::nullopt;
              };
              return Value::Object(o);
            })));

        ctxObj->defineData("startRendering", Value::Object(rt.newNativeFunction(
            "startRendering", [ctx](Runtime& r, Value, const std::vector<Value>&) {
              auto rendered = std::make_shared<media::AudioBuffer>(ctx->startRendering());
              auto* bufObj = r.newObject();
              bufObj->defineData("numberOfChannels", Value::Number(static_cast<double>(rendered->channels)));
              bufObj->defineData("length", Value::Number(static_cast<double>(rendered->frameCount())));
              bufObj->defineData("sampleRate", Value::Number(static_cast<double>(rendered->sampleRate)));
              bufObj->defineData("duration", Value::Number(rendered->durationSeconds()));
              bufObj->defineData("getChannelData", Value::Object(r.newNativeFunction(
                  "getChannelData", [rendered](Runtime& r2, Value, const std::vector<Value>& ga) {
                    size_t chIdx = ga.empty() ? 0 : static_cast<size_t>(std::max(0, ga[0].toInt32()));
                    size_t frames = rendered->frameCount();
                    auto* ta = r2.newTypedArray(TypedArrayKind::Float32, frames);
                    if (chIdx < rendered->channels && frames > 0) {
                      for (size_t i = 0; i < frames; ++i) {
                        float sample = rendered->samples[i * rendered->channels + chIdx];
                        std::memcpy(ta->rawBytes.data() + i * 4, &sample, 4);
                      }
                    }
                    return Value::Object(ta);
                  })));
              auto* prom = r.newPromise();
              r.resolvePromise(prom, Value::Object(bufObj));
              return Value::Object(prom);
            })));

        return Value::Object(ctxObj);
      })));

  //===========================================================================
  // 6. MediaSource Extensions (MSE: MediaSource + SourceBuffer)
  //===========================================================================
  auto* msCtor = mRt.newNativeFunction(
      "MediaSource", [extractBytes](Runtime& rt, Value, const std::vector<Value>&) {
        struct MseState {
          std::string readyState{"open"};
          double duration{0.0};
          uint32_t timescale{1000};
          double nextCursor{0.0};
          media::MediaPlaybackController ctrl;
        };
        auto st = std::make_shared<MseState>();
        auto* msObj = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
        msObj->hostTag = "MediaSource";
        msObj->hostGetter = [st](Runtime&, const std::string& k) -> std::optional<Value> {
          if (k == "readyState") return Value::String(st->readyState);
          if (k == "duration") return Value::Number(st->duration);
          return std::nullopt;
        };
        msObj->hostSetter = [st](Runtime&, const std::string& k, const Value& v) -> bool {
          if (k == "duration") {
            st->duration = std::max(0.0, v.toNumber());
            st->ctrl.setDuration(st->duration);
            return true;
          }
          return false;
        };
        msObj->defineData("addSourceBuffer", Value::Object(rt.newNativeFunction(
            "addSourceBuffer", [st, extractBytes](Runtime& r, Value, const std::vector<Value>& a) {
              if (a.empty()) r.throwError("TypeError", "MIME type required");
              auto* sb = r.heap().allocate<JsObject>(ObjectKind::Host, r.objectProto());
              sb->hostTag = "SourceBuffer";
              sb->defineData("mimeType", Value::String(a[0].toString()));
              sb->defineData("updating", Value::Bool(false));
              auto listeners = std::make_shared<std::unordered_map<std::string, std::vector<Value>>>();
              sb->defineData("addEventListener", Value::Object(r.newNativeFunction(
                  "addEventListener", [listeners](Runtime&, Value, const std::vector<Value>& la) {
                    if (la.size() >= 2 && la[1].isCallable()) {
                      (*listeners)[la[0].toString()].push_back(la[1]);
                    }
                    return Value::Undefined();
                  })));
              sb->hostGetter = [st](Runtime& r2, const std::string& k) -> std::optional<Value> {
                if (k == "buffered") {
                  auto* tr = r2.newObject();
                  const auto& ranges = st->ctrl.buffered().ranges();
                  tr->defineData("length", Value::Number(static_cast<double>(ranges.size())));
                  tr->defineData("start", Value::Object(r2.newNativeFunction(
                      "start", [st](Runtime& r3, Value, const std::vector<Value>& ia) {
                        size_t idx = ia.empty() ? 0 : static_cast<size_t>(std::max(0, ia[0].toInt32()));
                        const auto& rs = st->ctrl.buffered().ranges();
                        if (idx >= rs.size()) r3.throwError("IndexSizeError", "Range index out of bounds");
                        return Value::Number(rs[idx].start);
                      })));
                  tr->defineData("end", Value::Object(r2.newNativeFunction(
                      "end", [st](Runtime& r3, Value, const std::vector<Value>& ia) {
                        size_t idx = ia.empty() ? 0 : static_cast<size_t>(std::max(0, ia[0].toInt32()));
                        const auto& rs = st->ctrl.buffered().ranges();
                        if (idx >= rs.size()) r3.throwError("IndexSizeError", "Range index out of bounds");
                        return Value::Number(rs[idx].end);
                      })));
                  return Value::Object(tr);
                }
                return std::nullopt;
              };
              sb->defineData("appendBuffer", Value::Object(r.newNativeFunction(
                  "appendBuffer", [st, extractBytes, listeners, sb](
                                      Runtime& r2, Value, const std::vector<Value>& ba) {
                    if (ba.empty()) return Value::Undefined();
                    auto bytes = extractBytes(ba[0]);
                    if (!bytes.empty()) {
                      double segStart = st->nextCursor;
                      double segDur = 0.0;
                      if (auto mp4 = media::ParseMp4Container(bytes)) {
                        if (mp4->movieTimescale > 0) st->timescale = mp4->movieTimescale;
                        if (!mp4->tracks.empty() && mp4->tracks[0].timescale > 0) {
                          st->timescale = mp4->tracks[0].timescale;
                        }
                        if (mp4->isFragmented && !mp4->fragments.empty()) {
                          const auto& f = mp4->fragments.back();
                          segStart = static_cast<double>(f.baseMediaDecodeTime) /
                                     static_cast<double>(std::max<uint32_t>(1, st->timescale));
                          segDur = static_cast<double>(f.totalSampleDuration) /
                                   static_cast<double>(std::max<uint32_t>(1, st->timescale));
                        } else if (mp4->durationSeconds() > 0.0) {
                          segDur = mp4->durationSeconds();
                        }
                      } else if (auto wav = media::DecodeWav(bytes)) {
                        segDur = wav->durationSeconds();
                      } else if (auto flac = media::ParseFlacHeader(bytes)) {
                        segDur = flac->durationSeconds();
                      }
                      if (segDur > 0.0) {
                        st->ctrl.appendMediaSegment(segStart, segStart + segDur, bytes.size());
                        st->nextCursor = segStart + segDur;
                        if (st->nextCursor > st->duration) {
                          st->duration = st->nextCursor;
                          st->ctrl.setDuration(st->duration);
                        }
                      }
                    }
                    auto it = listeners->find("updateend");
                    if (it != listeners->end()) {
                      auto* ev = r2.newObject();
                      ev->defineData("type", Value::String("updateend"));
                      for (const auto& cb : it->second) {
                        r2.call(cb, Value::Object(sb), {Value::Object(ev)});
                      }
                    }
                    return Value::Undefined();
                  })));
              return Value::Object(sb);
            })));
        msObj->defineData("endOfStream", Value::Object(rt.newNativeFunction(
            "endOfStream", [st](Runtime&, Value, const std::vector<Value>&) {
              st->readyState = "ended";
              return Value::Undefined();
            })));
        return Value::Object(msObj);
      });
  msCtor->defineData("isTypeSupported", Value::Object(mRt.newNativeFunction(
      "isTypeSupported", [](Runtime&, Value, const std::vector<Value>& a) {
        if (a.empty()) return Value::Bool(false);
        std::string m = ToLowerAscii(a[0].toString());
        bool ok = m.find("video/mp4") != std::string::npos ||
                  m.find("audio/mp4") != std::string::npos ||
                  m.find("audio/ogg") != std::string::npos ||
                  m.find("audio/flac") != std::string::npos ||
                  m.find("audio/wav") != std::string::npos;
        return Value::Bool(ok);
      })));
  defGlobal("MediaSource", Value::Object(msCtor));
}

void DomBridge::setCrossOriginIsolated(bool isolated) {
  mCrossOriginIsolated = isolated;
  mRt.globalObject()->defineData("crossOriginIsolated", Value::Bool(isolated));
  mRt.globalEnv()->define("crossOriginIsolated", Value::Bool(isolated), false, true);
}

//-----------------------------------------------------------------------------
// ES Modules (<script type="module">, importmap, import/export, кэш модулей)
//-----------------------------------------------------------------------------
EvalResult DomBridge::EvaluateEsModule(std::string_view code,
                                       std::string_view moduleUrl) {
  std::string modUrlStr = moduleUrl.empty() ? mWindow.document().url : std::string(moduleUrl);

  // Регистрируем глобальную функцию __ffcpp_require для резолвинга import-ов
  auto* modsPinObj = mRt.globalObject()->get("__ffcpp_mod_cache", &mRt, mRt.globalObject()).objVal;
  if (!modsPinObj) {
    modsPinObj = mRt.newObject();
    mRt.globalObject()->defineData("__ffcpp_mod_cache", Value::Object(modsPinObj),
                                   false, false, false);
  }

  mRt.globalObject()->defineData(
      "__ffcpp_require",
      Value::Object(mRt.newNativeFunction(
          "__ffcpp_require",
          [this, modsPinObj](Runtime& rt, Value, const std::vector<Value>& a) -> Value {
            if (a.empty()) rt.throwError("TypeError", "Missing module specifier");
            std::string spec = a[0].toString();
            std::string resolved = spec;
            if (auto it = mImportMap.find(spec); it != mImportMap.end()) {
              resolved = it->second;
            } else {
              // Проверка префиксных отображений importmap (например "lib/")
              for (const auto& [k, v] : mImportMap) {
                if (!k.empty() && k.back() == '/' && spec.rfind(k, 0) == 0) {
                  resolved = v + spec.substr(k.size());
                  break;
                }
              }
            }
            // Разрешаем относительные пути относительно URL документа
            if (resolved.rfind("data:", 0) != 0 &&
                resolved.rfind("http://", 0) != 0 &&
                resolved.rfind("https://", 0) != 0) {
              auto base = network::url::StandardUrl::Parse(mWindow.document().url, nullptr);
              if (base.IsValid()) {
                std::string full = base.Resolve(resolved);
                if (!full.empty()) resolved = full;
              }
            }

            if (auto cit = mModuleCache.find(resolved); cit != mModuleCache.end()) {
              return Value::Object(cit->second);
            }

            auto modSrc = ResolveScriptSource(resolved);
            if (!modSrc.has_value()) {
              rt.throwError("TypeError", "Failed to load ES module: " + resolved);
            }
            auto* ns = rt.newObject();
            mModuleCache[resolved] = ns;
            modsPinObj->defineData(resolved, Value::Object(ns), true, false, true);

            std::string wrapped = "(function(__exports){\n" +
                                  TranspileEsModule(*modSrc, resolved) +
                                  "\n})";
            auto fnRes = rt.evaluate(wrapped);
            if (!fnRes.ok || !fnRes.value.isCallable()) {
              rt.throwError("SyntaxError", "Module compile error (" + resolved + "): " + fnRes.error);
            }
            rt.call(fnRes.value, Value::Undefined(), {Value::Object(ns)});
            return Value::Object(ns);
          })));

  auto* ns = mRt.newObject();
  if (!modUrlStr.empty()) {
    mModuleCache[modUrlStr] = ns;
    modsPinObj->defineData(modUrlStr, Value::Object(ns), true, false, true);
  }
  std::string wrapped = "(function(__exports){\n" +
                        TranspileEsModule(code, modUrlStr) +
                        "\n})";
  auto fnRes = mRt.evaluate(wrapped);
  if (!fnRes.ok) return fnRes;
  EvalResult out;
  try {
    if (fnRes.value.isCallable()) {
      mRt.call(fnRes.value, Value::Undefined(), {Value::Object(ns)});
    }
    out.ok = true;
    out.value = Value::Object(ns);
  } catch (const JsException& ex) {
    out.ok = false;
    out.error = ex.thrown.toString();
  }
  return out;
}

}  // namespace js
