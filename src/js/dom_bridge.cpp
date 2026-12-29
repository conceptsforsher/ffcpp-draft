/* MPL 2.0 - js/dom_bridge
 *
 * Реализация живых WebIDL-привязок DOM <-> JS (аналог dom/bindings/).
 */
#include "js/dom_bridge.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>

#include "dom/html_parser.hpp"
#include "media/wav_codec.hpp"
#include "network/url/standard_url.hpp"
#include "security/webcrypto.hpp"

namespace js {

namespace {

// Конвертация CSS camelCase (backgroundColor) -> kebab-case (background-color).
std::string CamelToKebab(std::string_view prop) {
  std::string out;
  out.reserve(prop.size() + 4);
  for (char c : prop) {
    if (std::isupper(static_cast<unsigned char>(c))) {
      out.push_back('-');
      out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    } else {
      out.push_back(c);
    }
  }
  return out;
}

dom::Node* UnwrapNode(const Value& v) {
  if (!v.isObject() || v.objVal->kind() != ObjectKind::Host) return nullptr;
  if (v.objVal->hostTag == "Element" || v.objVal->hostTag == "Text" ||
      v.objVal->hostTag == "Node" || v.objVal->hostTag == "DocumentFragment") {
    return static_cast<dom::Node*>(v.objVal->hostPtr);
  }
  return nullptr;
}

}  // namespace

DomBridge::DomBridge(Runtime& rt, dom::Window& window)
    : mRt(rt),
      mWindow(window),
      mIdbFactory(std::make_shared<storage::idb::IdbFactory>()),
      mBlobRegistry(std::make_shared<std::unordered_map<std::string, BlobRecord>>()),
      mCacheStorage(std::make_shared<std::unordered_map<
                        std::string, std::unordered_map<std::string, FetchResponse>>>()),
      mServiceWorkers(std::make_shared<
                      std::vector<std::shared_ptr<ServiceWorkerRegistrationState>>>()),
      mClipboardText(std::make_shared<std::string>()) {
  InstallWindowBindings();
}

DomBridge::~DomBridge() {
  // Гарантированно закрываем активные ресурсы (WebSocket, Workers) и MutationObserver
  for (auto& hook : mCleanupHooks) {
    if (hook) hook();
  }
  mCleanupHooks.clear();
  for (auto& obs : mOwnedObservers) {
    if (obs) {
      obs->setOnEnqueue(nullptr);
      obs->disconnect();
    }
  }
  mOwnedObservers.clear();
}

void DomBridge::InstallWindowBindings() {
  auto defGlobal = [&](const std::string& name, Value v) {
    mRt.globalObject()->defineData(name, v);
    mRt.globalEnv()->define(name, std::move(v), false, true);
  };

  JsObject* docObj = BuildDocumentObject();
  JsObject* localSt = BuildStorageObject(mWindow.localStorage);
  JsObject* sessionSt = BuildStorageObject(mWindow.sessionStorage);
  JsObject* histObj = BuildHistoryObject(mWindow.history);

  defGlobal("window", Value::Object(mRt.globalObject()));
  defGlobal("self", Value::Object(mRt.globalObject()));
  defGlobal("document", Value::Object(docObj));
  defGlobal("localStorage", Value::Object(localSt));
  defGlobal("sessionStorage", Value::Object(sessionSt));
  defGlobal("history", Value::Object(histObj));
  defGlobal("innerWidth", Value::Number(mWindow.innerWidth));
  defGlobal("innerHeight", Value::Number(mWindow.innerHeight));
  defGlobal("scrollX", Value::Number(mWindow.scrollX));
  defGlobal("scrollY", Value::Number(mWindow.scrollY));

  defGlobal("scrollTo", Value::Object(mRt.newNativeFunction(
      "scrollTo", [this](Runtime&, Value, const std::vector<Value>& a) {
        double x = a.size() > 0 ? a[0].toNumber() : 0.0;
        double y = a.size() > 1 ? a[1].toNumber() : 0.0;
        mWindow.scrollTo(x, y);
        mRt.globalObject()->set("scrollX", Value::Number(mWindow.scrollX));
        mRt.globalObject()->set("scrollY", Value::Number(mWindow.scrollY));
        return Value::Undefined();
      })));

  defGlobal("requestAnimationFrame", Value::Object(mRt.newNativeFunction(
      "requestAnimationFrame", [](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty() || !a[0].isCallable()) return Value::Number(0);
        return Value::Number(static_cast<double>(
            rt.setTimeout(a[0].objVal, 16, {Value::Number(16.0)})));
      })));

  // Перенаправляем console.* прямо в window.consoleLogs
  JsObject* consoleObj = mRt.newObject();
  for (const char* lvl : {"log", "info", "warn", "error"}) {
    std::string level(lvl);
    consoleObj->defineData(
        level,
        Value::Object(mRt.newNativeFunction(
            level, [this, level](Runtime& rt, Value, const std::vector<Value>& a) {
              std::string line;
              for (size_t i = 0; i < a.size(); ++i) {
                if (i > 0) line.push_back(' ');
                line.append(a[i].toString());
              }
              std::string formatted =
                  (level == "log") ? line : ("[" + level + "] " + line);
              mWindow.consoleLogs.push_back(formatted);
              rt.consoleOutput.push_back(std::move(formatted));
              return Value::Undefined();
            })));
  }
  defGlobal("console", Value::Object(consoleObj));

  // Конструктор new Event(type, { bubbles, cancelable })
  defGlobal("Event", Value::Object(mRt.newNativeFunction(
      "Event", [this](Runtime& rt, Value, const std::vector<Value>& a) {
        std::string type = a.empty() ? "" : a[0].toString();
        bool bubbles = false;
        bool cancelable = false;
        if (a.size() > 1 && a[1].isObject()) {
          bubbles = a[1].objVal->get("bubbles", &rt, a[1].objVal).toBoolean();
          cancelable = a[1].objVal->get("cancelable", &rt, a[1].objVal).toBoolean();
        }
        auto ev = std::make_shared<dom::Event>(type, bubbles, cancelable);
        auto* obj = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
        obj->hostTag = "OwnedEvent";
        obj->defineData("type", Value::String(type));
        obj->defineData("bubbles", Value::Bool(bubbles));
        obj->defineData("cancelable", Value::Bool(cancelable));
        obj->defineData("defaultPrevented", Value::Bool(false));
        obj->defineData("stopPropagation", Value::Object(rt.newNativeFunction(
            "stopPropagation", [ev](Runtime&, Value, const std::vector<Value>&) {
              ev->stopPropagation();
              return Value::Undefined();
            })));
        obj->defineData("preventDefault", Value::Object(rt.newNativeFunction(
            "preventDefault", [ev, obj](Runtime&, Value, const std::vector<Value>&) {
              ev->preventDefault();
              obj->set("defaultPrevented", Value::Bool(ev->defaultPrevented()));
              return Value::Undefined();
            })));
        (void)this;
        return Value::Object(obj);
      })));

  // Событийная система на window (addEventListener / dispatchEvent)
  defGlobal("addEventListener", Value::Object(mRt.newNativeFunction(
      "addEventListener", [this](Runtime&, Value, const std::vector<Value>& a) {
        if (a.size() < 2 || !a[1].isCallable()) return Value::Undefined();
        std::string type = a[0].toString();
        JsObject* cb = a[1].objVal;
        dom::EventListenerOptions opts;
        if (a.size() > 2 && a[2].isBool()) opts.capture = a[2].boolVal;
        mWindow.addEventListener(type, [this, cb](dom::Event& ev) {
          JsObject* jsEv = wrapEvent(ev);
          mRt.call(Value::Object(cb), Value::Object(mRt.globalObject()),
                   {Value::Object(jsEv)});
        }, opts);
        return Value::Undefined();
      })));
  defGlobal("dispatchEvent", Value::Object(mRt.newNativeFunction(
      "dispatchEvent", [this](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty() || !a[0].isObject() || !a[0].objVal) return Value::Bool(false);
        std::string type = a[0].objVal->get("type", &rt, a[0].objVal).toString();
        bool bubbles = a[0].objVal->get("bubbles", &rt, a[0].objVal).toBoolean();
        bool cancelable = a[0].objVal->get("cancelable", &rt, a[0].objVal).toBoolean();
        dom::Event ev(type, bubbles, cancelable);
        return Value::Bool(mWindow.dispatchEvent(ev));
      })));

  InstallWebPlatformApis();
}

JsObject* DomBridge::BuildDocumentObject() {
  auto* docObj = mRt.heap().allocate<JsObject>(ObjectKind::Host, mRt.objectProto());
  docObj->hostPtr = &mWindow.document();
  docObj->hostTag = "Document";

  docObj->hostGetter = [this](Runtime&, const std::string& key) -> std::optional<Value> {
    dom::Document& doc = mWindow.document();
    if (key == "title") return Value::String(doc.title());
    if (key == "URL" || key == "url") return Value::String(doc.url);
    if (key == "documentElement") return Value::Object(wrapElement(doc.documentElement()));
    if (key == "head") return Value::Object(wrapElement(doc.head()));
    if (key == "body") return Value::Object(wrapElement(doc.body()));
    if (key == "activeElement") return Value::Object(wrapElement(doc.activeElement()));
    return std::nullopt;
  };
  docObj->hostSetter = [this](Runtime&, const std::string& key, const Value& v) -> bool {
    if (key == "title") {
      mWindow.document().setTitle(v.toString());
      return true;
    }
    return false;
  };

  auto defDocFn = [&](const std::string& nm, NativeCallback fn) {
    docObj->defineData(nm, Value::Object(mRt.newNativeFunction(nm, std::move(fn))));
  };

  defDocFn("getElementById", [this](Runtime&, Value, const std::vector<Value>& a) {
    if (a.empty()) return Value::Null();
    return Value::Object(wrapElement(mWindow.document().getElementById(a[0].toString())));
  });
  defDocFn("querySelector", [this](Runtime&, Value, const std::vector<Value>& a) {
    if (a.empty()) return Value::Null();
    return Value::Object(wrapElement(mWindow.document().querySelector(a[0].toString())));
  });
  defDocFn("querySelectorAll", [this](Runtime& rt, Value, const std::vector<Value>& a) {
    std::vector<Value> out;
    if (!a.empty()) {
      for (auto* el : mWindow.document().querySelectorAll(a[0].toString())) {
        out.push_back(Value::Object(wrapElement(el)));
      }
    }
    return Value::Object(rt.newArray(std::move(out)));
  });
  defDocFn("getElementsByTagName", [this](Runtime& rt, Value, const std::vector<Value>& a) {
    std::vector<Value> out;
    if (!a.empty()) {
      for (auto* el : mWindow.document().getElementsByTagName(a[0].toString())) {
        out.push_back(Value::Object(wrapElement(el)));
      }
    }
    return Value::Object(rt.newArray(std::move(out)));
  });
  defDocFn("getElementsByClassName", [this](Runtime& rt, Value, const std::vector<Value>& a) {
    std::vector<Value> out;
    if (!a.empty()) {
      for (auto* el : mWindow.document().getElementsByClassName(a[0].toString())) {
        out.push_back(Value::Object(wrapElement(el)));
      }
    }
    return Value::Object(rt.newArray(std::move(out)));
  });

  // Неподвешенные созданные узлы держим во владении до appendChild/insertBefore
  auto detachedPool = std::make_shared<std::unordered_map<dom::Node*, std::unique_ptr<dom::Node>>>();
  defDocFn("createElement", [this, detachedPool](Runtime&, Value, const std::vector<Value>& a) {
    auto el = mWindow.document().createElement(a.empty() ? "div" : a[0].toString());
    dom::Element* raw = el.get();
    (*detachedPool)[raw] = std::move(el);
    JsObject* wrapped = wrapElement(raw);
    wrapped->defineData("__poolOwner", Value::Bool(true), true, false, true);
    return Value::Object(wrapped);
  });
  defDocFn("createTextNode", [this, detachedPool](Runtime&, Value, const std::vector<Value>& a) {
    auto txt = mWindow.document().createTextNode(a.empty() ? "" : a[0].toString());
    dom::Node* raw = txt.get();
    (*detachedPool)[raw] = std::move(txt);
    return Value::Object(wrapNode(raw));
  });
  defDocFn("createDocumentFragment", [this, detachedPool](Runtime&, Value, const std::vector<Value>&) {
    auto frag = mWindow.document().createDocumentFragment();
    dom::Node* raw = frag.get();
    (*detachedPool)[raw] = std::move(frag);
    return Value::Object(wrapNode(raw));
  });
  defDocFn("createComment", [this, detachedPool](Runtime&, Value, const std::vector<Value>& a) {
    auto cmt = mWindow.document().createComment(a.empty() ? "" : a[0].toString());
    dom::Node* raw = cmt.get();
    (*detachedPool)[raw] = std::move(cmt);
    return Value::Object(wrapNode(raw));
  });

  // Сохраняем detachedPool в свойстве документа (через замыкание метода __takeDetached)
  docObj->defineData("__takeDetached", Value::Object(mRt.newNativeFunction(
      "__takeDetached", [detachedPool](Runtime&, Value, const std::vector<Value>&) {
        return Value::Number(static_cast<double>(detachedPool->size()));
      })), false, false, false);

  // Сохраним указатель на пул в mGlobalObj через фабрику в wrapElement
  mDetachedPool = detachedPool;
  return docObj;
}

JsObject* DomBridge::BuildStorageObject(dom::Storage& storage) {
  auto* obj = mRt.heap().allocate<JsObject>(ObjectKind::Host, mRt.objectProto());
  obj->hostTag = "Storage";
  obj->hostGetter = [&storage](Runtime&, const std::string& key) -> std::optional<Value> {
    if (key == "length") return Value::Number(static_cast<double>(storage.length()));
    return std::nullopt;
  };
  obj->defineData("getItem", Value::Object(mRt.newNativeFunction(
      "getItem", [&storage](Runtime&, Value, const std::vector<Value>& a) {
        if (a.empty()) return Value::Null();
        auto v = storage.getItem(a[0].toString());
        return v ? Value::String(*v) : Value::Null();
      })));
  obj->defineData("setItem", Value::Object(mRt.newNativeFunction(
      "setItem", [&storage](Runtime&, Value, const std::vector<Value>& a) {
        if (a.size() >= 2) storage.setItem(a[0].toString(), a[1].toString());
        return Value::Undefined();
      })));
  obj->defineData("removeItem", Value::Object(mRt.newNativeFunction(
      "removeItem", [&storage](Runtime&, Value, const std::vector<Value>& a) {
        if (!a.empty()) storage.removeItem(a[0].toString());
        return Value::Undefined();
      })));
  obj->defineData("clear", Value::Object(mRt.newNativeFunction(
      "clear", [&storage](Runtime&, Value, const std::vector<Value>&) {
        storage.clear();
        return Value::Undefined();
      })));
  return obj;
}

JsObject* DomBridge::BuildHistoryObject(dom::History& history) {
  auto* obj = mRt.heap().allocate<JsObject>(ObjectKind::Host, mRt.objectProto());
  obj->hostTag = "History";
  obj->hostGetter = [&history](Runtime& rt, const std::string& key) -> std::optional<Value> {
    if (key == "length") return Value::Number(static_cast<double>(history.length()));
    if (key == "state") {
      std::string st = history.currentState();
      if (st.empty()) return Value::Null();
      try {
        return JsonParse(rt, st);
      } catch (const JsException&) {
        return Value::Null();
      }
    }
    return std::nullopt;
  };
  auto resolveHistoryUrl = [this](const std::string& rawUrl) -> std::string {
    if (rawUrl.empty()) return mWindow.document().url;
    auto base = network::url::StandardUrl::Parse(mWindow.document().url, nullptr);
    if (base.IsValid()) {
      std::string resolved = base.Resolve(rawUrl);
      if (!resolved.empty()) return resolved;
    }
    return rawUrl;
  };
  auto dispatchPopState = [this, &history]() {
    std::string curUrl = history.currentUrl();
    if (!curUrl.empty()) {
      mWindow.document().url = curUrl;
    }
    dom::Event popEv("popstate", false, false);
    popEv.detail = history.currentState();
    mWindow.dispatchEvent(popEv);
    Value onPop = mRt.globalObject()->get("onpopstate", &mRt, mRt.globalObject());
    if (onPop.isCallable()) {
      JsObject* jsEv = wrapEvent(popEv);
      mRt.call(onPop, Value::Object(mRt.globalObject()), {Value::Object(jsEv)});
    }
  };
  obj->defineData("pushState", Value::Object(mRt.newNativeFunction(
      "pushState", [this, &history, resolveHistoryUrl](Runtime& rt, Value, const std::vector<Value>& a) {
        std::string st = a.size() > 0 ? JsonStringify(rt, a[0]) : "null";
        std::string title = a.size() > 1 ? a[1].toString() : "";
        std::string url = a.size() > 2 && !a[2].isNullish() ? resolveHistoryUrl(a[2].toString())
                                                            : mWindow.document().url;
        history.pushState(url, std::move(title), std::move(st));
        mWindow.document().url = url;
        return Value::Undefined();
      })));
  obj->defineData("replaceState", Value::Object(mRt.newNativeFunction(
      "replaceState", [this, &history, resolveHistoryUrl](Runtime& rt, Value, const std::vector<Value>& a) {
        std::string st = a.size() > 0 ? JsonStringify(rt, a[0]) : "null";
        std::string title = a.size() > 1 ? a[1].toString() : "";
        std::string url = a.size() > 2 && !a[2].isNullish() ? resolveHistoryUrl(a[2].toString())
                                                            : mWindow.document().url;
        history.replaceState(url, std::move(title), std::move(st));
        mWindow.document().url = url;
        return Value::Undefined();
      })));
  obj->defineData("back", Value::Object(mRt.newNativeFunction(
      "back", [&history, dispatchPopState](Runtime&, Value, const std::vector<Value>&) {
        if (history.back()) dispatchPopState();
        return Value::Undefined();
      })));
  obj->defineData("forward", Value::Object(mRt.newNativeFunction(
      "forward", [&history, dispatchPopState](Runtime&, Value, const std::vector<Value>&) {
        if (history.forward()) dispatchPopState();
        return Value::Undefined();
      })));
  obj->defineData("go", Value::Object(mRt.newNativeFunction(
      "go", [&history, dispatchPopState](Runtime&, Value, const std::vector<Value>& a) {
        int delta = a.empty() ? 0 : a[0].toInt32();
        if (delta != 0 && history.go(delta)) dispatchPopState();
        return Value::Undefined();
      })));
  return obj;
}

JsObject* DomBridge::BuildStyleProxy(dom::Element* el) {
  auto* obj = mRt.heap().allocate<JsObject>(ObjectKind::Host, mRt.objectProto());
  obj->hostTag = "CSSStyleDeclaration";
  obj->hostGetter = [el](Runtime&, const std::string& key) -> std::optional<Value> {
    if (key == "setProperty" || key == "getPropertyValue") return std::nullopt;
    return Value::String(el->getInlineStyle(CamelToKebab(key)));
  };
  obj->hostSetter = [el](Runtime&, const std::string& key, const Value& v) -> bool {
    el->setInlineStyle(CamelToKebab(key), v.toString());
    return true;
  };
  obj->defineData("setProperty", Value::Object(mRt.newNativeFunction(
      "setProperty", [el](Runtime&, Value, const std::vector<Value>& a) {
        if (a.size() >= 2) el->setInlineStyle(a[0].toString(), a[1].toString());
        return Value::Undefined();
      })));
  obj->defineData("getPropertyValue", Value::Object(mRt.newNativeFunction(
      "getPropertyValue", [el](Runtime&, Value, const std::vector<Value>& a) {
        return Value::String(a.empty() ? "" : el->getInlineStyle(a[0].toString()));
      })));
  return obj;
}

JsObject* DomBridge::BuildClassListProxy(dom::Element* el) {
  auto* obj = mRt.heap().allocate<JsObject>(ObjectKind::Host, mRt.objectProto());
  obj->hostTag = "DOMTokenList";
  obj->hostGetter = [el](Runtime&, const std::string& key) -> std::optional<Value> {
    if (key == "length") return Value::Number(static_cast<double>(el->classList().length()));
    return std::nullopt;
  };
  obj->defineData("add", Value::Object(mRt.newNativeFunction(
      "add", [el](Runtime&, Value, const std::vector<Value>& a) {
        for (const auto& v : a) el->classList().add(v.toString());
        return Value::Undefined();
      })));
  obj->defineData("remove", Value::Object(mRt.newNativeFunction(
      "remove", [el](Runtime&, Value, const std::vector<Value>& a) {
        for (const auto& v : a) el->classList().remove(v.toString());
        return Value::Undefined();
      })));
  obj->defineData("toggle", Value::Object(mRt.newNativeFunction(
      "toggle", [el](Runtime&, Value, const std::vector<Value>& a) {
        return Value::Bool(!a.empty() && el->classList().toggle(a[0].toString()));
      })));
  obj->defineData("contains", Value::Object(mRt.newNativeFunction(
      "contains", [el](Runtime&, Value, const std::vector<Value>& a) {
        return Value::Bool(!a.empty() && el->classList().contains(a[0].toString()));
      })));
  return obj;
}

JsObject* DomBridge::BuildDatasetProxy(dom::Element* el) {
  auto* obj = mRt.heap().allocate<JsObject>(ObjectKind::Host, mRt.objectProto());
  obj->hostTag = "DOMStringMap";
  obj->hostGetter = [el](Runtime&, const std::string& key) -> std::optional<Value> {
    std::string attrName = "data-" + CamelToKebab(key);
    if (!el->hasAttribute(attrName)) return Value::Undefined();
    return Value::String(el->getAttribute(attrName));
  };
  obj->hostSetter = [el](Runtime&, const std::string& key, const Value& v) -> bool {
    std::string attrName = "data-" + CamelToKebab(key);
    el->setAttribute(attrName, v.toString());
    return true;
  };
  return obj;
}

std::shared_ptr<media::MediaPlaybackController> DomBridge::GetOrCreateMediaController(
    dom::Element* el) {
  auto it = mMediaControllers.find(el);
  if (it != mMediaControllers.end()) return it->second;
  auto ctrl = std::make_shared<media::MediaPlaybackController>();
  mMediaControllers[el] = ctrl;
  return ctrl;
}

void DomBridge::LoadMediaSourceForElement(dom::Element* el) {
  if (!el) return;
  auto ctrl = GetOrCreateMediaController(el);
  std::string src = el->getAttribute("src");
  if (src.empty()) return;

  std::vector<uint8_t> rawBytes;
  if (src.rfind("data:", 0) == 0) {
    network::url::DataUrlResult parsed;
    if (network::url::ParseDataUrl(src, parsed)) {
      rawBytes = std::move(parsed.payload);
    }
  } else if (src.rfind("blob:", 0) == 0) {
    if (auto bit = mBlobRegistry->find(src); bit != mBlobRegistry->end()) {
      rawBytes = bit->second.bytes;
    }
  } else if (mFetchHandler) {
    FetchRequest req;
    req.url = src;
    req.method = "GET";
    auto resp = mFetchHandler(req);
    if (resp.ok) {
      rawBytes.assign(resp.body.begin(), resp.body.end());
    }
  }

  if (!rawBytes.empty()) {
    if (auto decoded = media::DecodeWav(rawBytes)) {
      double dur = decoded->durationSeconds();
      ctrl->setDuration(dur);
      ctrl->appendMediaSegment(0.0, dur, rawBytes.size());
      dom::Event metaEv("loadedmetadata", false, false);
      el->dispatchEvent(metaEv);
      dom::Event canPlayEv("canplay", false, false);
      el->dispatchEvent(canPlayEv);
    }
  }
}

JsObject* DomBridge::wrapCanvas2D(dom::Canvas2DContext* ctx) {
  if (!ctx) return nullptr;
  auto* obj = mRt.heap().allocate<JsObject>(ObjectKind::Host, mRt.objectProto());
  obj->hostPtr = ctx;
  obj->hostTag = "CanvasRenderingContext2D";
  obj->hostGetter = [ctx](Runtime&, const std::string& key) -> std::optional<Value> {
    if (key == "fillStyle") return Value::String(ctx->fillStyle);
    if (key == "strokeStyle") return Value::String(ctx->strokeStyle);
    if (key == "lineWidth") return Value::Number(ctx->lineWidth);
    if (key == "globalAlpha") return Value::Number(ctx->globalAlpha);
    return std::nullopt;
  };
  obj->hostSetter = [ctx](Runtime&, const std::string& key, const Value& v) -> bool {
    if (key == "fillStyle") { ctx->fillStyle = v.toString(); return true; }
    if (key == "strokeStyle") { ctx->strokeStyle = v.toString(); return true; }
    if (key == "lineWidth") { ctx->lineWidth = static_cast<float>(v.toNumber()); return true; }
    if (key == "globalAlpha") { ctx->globalAlpha = static_cast<float>(v.toNumber()); return true; }
    return false;
  };
  obj->defineData("fillRect", Value::Object(mRt.newNativeFunction(
      "fillRect", [ctx](Runtime&, Value, const std::vector<Value>& a) {
        if (a.size() >= 4) {
          ctx->fillRect(static_cast<float>(a[0].toNumber()),
                        static_cast<float>(a[1].toNumber()),
                        static_cast<float>(a[2].toNumber()),
                        static_cast<float>(a[3].toNumber()));
        }
        return Value::Undefined();
      })));
  obj->defineData("strokeRect", Value::Object(mRt.newNativeFunction(
      "strokeRect", [ctx](Runtime&, Value, const std::vector<Value>& a) {
        if (a.size() >= 4) {
          ctx->strokeRect(static_cast<float>(a[0].toNumber()),
                          static_cast<float>(a[1].toNumber()),
                          static_cast<float>(a[2].toNumber()),
                          static_cast<float>(a[3].toNumber()));
        }
        return Value::Undefined();
      })));
  obj->defineData("clearRect", Value::Object(mRt.newNativeFunction(
      "clearRect", [ctx](Runtime&, Value, const std::vector<Value>& a) {
        if (a.size() >= 4) {
          ctx->clearRect(static_cast<float>(a[0].toNumber()),
                         static_cast<float>(a[1].toNumber()),
                         static_cast<float>(a[2].toNumber()),
                         static_cast<float>(a[3].toNumber()));
        }
        return Value::Undefined();
      })));
  obj->defineData("beginPath", Value::Object(mRt.newNativeFunction(
      "beginPath", [ctx](Runtime&, Value, const std::vector<Value>&) {
        ctx->beginPath();
        return Value::Undefined();
      })));
  obj->defineData("moveTo", Value::Object(mRt.newNativeFunction(
      "moveTo", [ctx](Runtime&, Value, const std::vector<Value>& a) {
        if (a.size() >= 2) {
          ctx->moveTo(static_cast<float>(a[0].toNumber()),
                      static_cast<float>(a[1].toNumber()));
        }
        return Value::Undefined();
      })));
  obj->defineData("lineTo", Value::Object(mRt.newNativeFunction(
      "lineTo", [ctx](Runtime&, Value, const std::vector<Value>& a) {
        if (a.size() >= 2) {
          ctx->lineTo(static_cast<float>(a[0].toNumber()),
                      static_cast<float>(a[1].toNumber()));
        }
        return Value::Undefined();
      })));
  obj->defineData("closePath", Value::Object(mRt.newNativeFunction(
      "closePath", [ctx](Runtime&, Value, const std::vector<Value>&) {
        ctx->closePath();
        return Value::Undefined();
      })));
  obj->defineData("arc", Value::Object(mRt.newNativeFunction(
      "arc", [ctx](Runtime&, Value, const std::vector<Value>& a) {
        if (a.size() >= 5) {
          bool ccw = a.size() >= 6 && a[5].toBoolean();
          ctx->arc(static_cast<float>(a[0].toNumber()),
                   static_cast<float>(a[1].toNumber()),
                   static_cast<float>(a[2].toNumber()),
                   static_cast<float>(a[3].toNumber()),
                   static_cast<float>(a[4].toNumber()), ccw);
        }
        return Value::Undefined();
      })));
  obj->defineData("stroke", Value::Object(mRt.newNativeFunction(
      "stroke", [ctx](Runtime&, Value, const std::vector<Value>&) {
        ctx->stroke();
        return Value::Undefined();
      })));
  obj->defineData("fill", Value::Object(mRt.newNativeFunction(
      "fill", [ctx](Runtime&, Value, const std::vector<Value>&) {
        ctx->fill();
        return Value::Undefined();
      })));
  obj->defineData("save", Value::Object(mRt.newNativeFunction(
      "save", [ctx](Runtime&, Value, const std::vector<Value>&) {
        ctx->save();
        return Value::Undefined();
      })));
  obj->defineData("restore", Value::Object(mRt.newNativeFunction(
      "restore", [ctx](Runtime&, Value, const std::vector<Value>&) {
        ctx->restore();
        return Value::Undefined();
      })));
  obj->defineData("translate", Value::Object(mRt.newNativeFunction(
      "translate", [ctx](Runtime&, Value, const std::vector<Value>& a) {
        if (a.size() >= 2) {
          ctx->translate(static_cast<float>(a[0].toNumber()),
                         static_cast<float>(a[1].toNumber()));
        }
        return Value::Undefined();
      })));
  obj->defineData("scale", Value::Object(mRt.newNativeFunction(
      "scale", [ctx](Runtime&, Value, const std::vector<Value>& a) {
        if (a.size() >= 2) {
          ctx->scale(static_cast<float>(a[0].toNumber()),
                     static_cast<float>(a[1].toNumber()));
        }
        return Value::Undefined();
      })));
  obj->defineData("resetTransform", Value::Object(mRt.newNativeFunction(
      "resetTransform", [ctx](Runtime&, Value, const std::vector<Value>&) {
        ctx->resetTransform();
        return Value::Undefined();
      })));
  obj->defineData("getImageData", Value::Object(mRt.newNativeFunction(
      "getImageData", [ctx](Runtime& r, Value, const std::vector<Value>& a) {
        int x = a.size() > 0 ? a[0].toInt32() : 0;
        int y = a.size() > 1 ? a[1].toInt32() : 0;
        int w = a.size() > 2 ? std::max(1, a[2].toInt32()) : ctx->width();
        int h = a.size() > 3 ? std::max(1, a[3].toInt32()) : ctx->height();
        auto bytes = ctx->getImageData(x, y, w, h);
        auto* ta = r.newTypedArray(TypedArrayKind::Uint8Clamped, bytes.size());
        ta->rawBytes = std::move(bytes);
        auto* img = r.newObject();
        img->defineData("width", Value::Number(w));
        img->defineData("height", Value::Number(h));
        img->defineData("data", Value::Object(ta));
        return Value::Object(img);
      })));
  obj->defineData("putImageData", Value::Object(mRt.newNativeFunction(
      "putImageData", [ctx](Runtime& r, Value, const std::vector<Value>& a) {
        if (a.size() < 3 || !a[0].isObject() || !a[0].objVal) return Value::Undefined();
        int w = a[0].objVal->get("width", &r, a[0].objVal).toInt32();
        int h = a[0].objVal->get("height", &r, a[0].objVal).toInt32();
        Value dataVal = a[0].objVal->get("data", &r, a[0].objVal);
        if (dataVal.isObject() && dataVal.objVal &&
            dataVal.objVal->kind() == ObjectKind::TypedArray) {
          ctx->putImageData(dataVal.objVal->rawBytes, a[1].toInt32(), a[2].toInt32(), w, h);
        }
        return Value::Undefined();
      })));
  return obj;
}

JsObject* DomBridge::wrapEvent(dom::Event& ev) {
  auto* obj = mRt.heap().allocate<JsObject>(ObjectKind::Host, mRt.objectProto());
  obj->hostPtr = &ev;
  obj->hostTag = "Event";
  obj->defineData("type", Value::String(ev.type()));
  obj->defineData("bubbles", Value::Bool(ev.bubbles()));
  obj->defineData("cancelable", Value::Bool(ev.cancelable()));
  obj->defineData("clientX", Value::Number(ev.clientX));
  obj->defineData("clientY", Value::Number(ev.clientY));
  obj->defineData("key", Value::String(ev.key));
  obj->defineData("code", Value::String(ev.code));
  obj->defineData("detail", Value::String(ev.detail));
  if (ev.type() == "popstate") {
    Value stVal = Value::Null();
    if (!ev.detail.empty()) {
      try {
        stVal = JsonParse(mRt, ev.detail);
      } catch (const JsException&) {
        stVal = Value::Null();
      }
    }
    obj->defineData("state", stVal);
  }
  obj->hostGetter = [this, &ev](Runtime&, const std::string& k) -> std::optional<Value> {
    if (k == "defaultPrevented") return Value::Bool(ev.defaultPrevented());
    if (k == "target") {
      if (auto* n = dynamic_cast<dom::Node*>(ev.target())) {
        return Value::Object(wrapNode(n));
      }
      return Value::Null();
    }
    if (k == "currentTarget") {
      if (auto* n = dynamic_cast<dom::Node*>(ev.currentTarget())) {
        return Value::Object(wrapNode(n));
      }
      return Value::Null();
    }
    return std::nullopt;
  };
  obj->defineData("stopPropagation", Value::Object(mRt.newNativeFunction(
      "stopPropagation", [&ev](Runtime&, Value, const std::vector<Value>&) {
        ev.stopPropagation();
        return Value::Undefined();
      })));
  obj->defineData("stopImmediatePropagation", Value::Object(mRt.newNativeFunction(
      "stopImmediatePropagation", [&ev](Runtime&, Value, const std::vector<Value>&) {
        ev.stopImmediatePropagation();
        return Value::Undefined();
      })));
  obj->defineData("preventDefault", Value::Object(mRt.newNativeFunction(
      "preventDefault", [&ev](Runtime&, Value, const std::vector<Value>&) {
        ev.preventDefault();
        return Value::Undefined();
      })));
  return obj;
}

JsObject* DomBridge::wrapNode(dom::Node* node) {
  if (!node) return nullptr;
  if (node->nodeType() == dom::NodeType::Element) {
    return wrapElement(static_cast<dom::Element*>(node));
  }
  auto it = mNodeCache.find(node);
  if (it != mNodeCache.end()) return it->second;

  auto* obj = mRt.heap().allocate<JsObject>(ObjectKind::Host, mRt.objectProto());
  obj->hostPtr = node;
  if (node->nodeType() == dom::NodeType::Text) {
    obj->hostTag = "Text";
  } else if (node->nodeType() == dom::NodeType::DocumentFragment) {
    obj->hostTag = "DocumentFragment";
  } else {
    obj->hostTag = "Node";
  }
  obj->hostGetter = [this, node](Runtime& rt, const std::string& key) -> std::optional<Value> {
    if (key == "nodeType") return Value::Number(static_cast<double>(node->nodeType()));
    if (key == "nodeName") return Value::String(node->nodeName());
    if (key == "textContent" || key == "data") return Value::String(node->textContent());
    if (key == "parentNode") return Value::Object(wrapNode(node->parentNode()));
    if (key == "firstChild") return Value::Object(wrapNode(node->firstChild()));
    if (key == "lastChild") return Value::Object(wrapNode(node->lastChild()));
    if (key == "childElementCount") return Value::Number(static_cast<double>(node->childElementCount()));
    if (key == "childNodes") {
      std::vector<Value> kids;
      for (const auto& ch : node->childNodes()) kids.push_back(Value::Object(wrapNode(ch.get())));
      return Value::Object(rt.newArray(std::move(kids)));
    }
    if (key == "children") {
      std::vector<Value> kids;
      for (const auto& ch : node->childNodes()) {
        if (ch->nodeType() == dom::NodeType::Element) {
          kids.push_back(Value::Object(wrapElement(static_cast<dom::Element*>(ch.get()))));
        }
      }
      return Value::Object(rt.newArray(std::move(kids)));
    }
    return std::nullopt;
  };
  obj->hostSetter = [node](Runtime&, const std::string& key, const Value& v) -> bool {
    if (key == "textContent" || key == "data") {
      node->setTextContent(v.toString());
      return true;
    }
    return false;
  };
  if (node->nodeType() == dom::NodeType::DocumentFragment) {
    auto takeOwned = [this](dom::Node* child) -> std::unique_ptr<dom::Node> {
      if (!child) return nullptr;
      if (mDetachedPool) {
        auto it = mDetachedPool->find(child);
        if (it != mDetachedPool->end()) {
          auto owned = std::move(it->second);
          mDetachedPool->erase(it);
          return owned;
        }
      }
      if (child->parentNode()) return child->parentNode()->removeChild(child);
      return nullptr;
    };
    obj->defineData("appendChild", Value::Object(mRt.newNativeFunction(
        "appendChild", [node, takeOwned](Runtime&, Value, const std::vector<Value>& a) {
          if (a.empty()) return Value::Null();
          dom::Node* child = UnwrapNode(a[0]);
          if (!child) return Value::Null();
          if (child->nodeType() == dom::NodeType::DocumentFragment) {
            while (child->firstChild()) {
              node->appendChild(child->removeChild(child->firstChild()));
            }
            return a[0];
          }
          if (auto owned = takeOwned(child)) node->appendChild(std::move(owned));
          return a[0];
        })));
    obj->defineData("querySelector", Value::Object(mRt.newNativeFunction(
        "querySelector", [this, node](Runtime&, Value, const std::vector<Value>& a) {
          if (a.empty()) return Value::Null();
          std::string sel = a[0].toString();
          for (const auto& ch : node->childNodes()) {
            if (ch->nodeType() == dom::NodeType::Element) {
              auto* e = static_cast<dom::Element*>(ch.get());
              if (e->matches(sel)) return Value::Object(wrapElement(e));
              if (auto* sub = e->querySelector(sel)) return Value::Object(wrapElement(sub));
            }
          }
          return Value::Null();
        })));
  }
  obj->defineData("cloneNode", Value::Object(mRt.newNativeFunction(
      "cloneNode", [this, node](Runtime&, Value, const std::vector<Value>& a) {
        bool deep = !a.empty() && a[0].toBoolean();
        auto cloned = node->cloneNode(deep);
        dom::Node* raw = cloned.get();
        if (mDetachedPool) (*mDetachedPool)[raw] = std::move(cloned);
        return Value::Object(wrapNode(raw));
      })));
  mNodeCache[node] = obj;
  return obj;
}

JsObject* DomBridge::wrapElement(dom::Element* el) {
  if (!el) return nullptr;
  auto it = mNodeCache.find(el);
  if (it != mNodeCache.end()) return it->second;

  auto* obj = mRt.heap().allocate<JsObject>(ObjectKind::Host, mRt.objectProto());
  obj->hostPtr = el;
  obj->hostTag = "Element";
  JsObject* styleProxy = BuildStyleProxy(el);
  JsObject* classListProxy = BuildClassListProxy(el);
  JsObject* datasetProxy = BuildDatasetProxy(el);
  bool isMediaEl = (el->localName() == "audio" || el->localName() == "video");

  obj->hostGetter = [this, el, styleProxy, classListProxy, datasetProxy, isMediaEl](
                        Runtime& rt, const std::string& key) -> std::optional<Value> {
    if (key == "tagName" || key == "nodeName") return Value::String(el->tagName());
    if (key == "localName") return Value::String(el->localName());
    if (key == "nodeType") return Value::Number(1);
    if (key == "id") return Value::String(el->id());
    if (key == "className") return Value::String(el->className());
    if (key == "textContent") return Value::String(el->textContent());
    if (key == "innerHTML") return Value::String(el->innerHTML());
    if (key == "outerHTML") return Value::String(el->outerHTML());
    if (key == "value") return Value::String(el->inputValue);
    if (key == "checked") return Value::Bool(el->checked);
    if (key == "open") return Value::Bool(el->hasAttribute("open"));
    if (key == "returnValue") return Value::String(el->dialogReturnValue);
    if (key == "popover") {
      return el->hasAttribute("popover") ? Value::String(el->getAttribute("popover"))
                                         : Value::Null();
    }
    if (key == "style") return Value::Object(styleProxy);
    if (key == "classList") return Value::Object(classListProxy);
    if (key == "dataset") return Value::Object(datasetProxy);
    if (key == "parentNode") return Value::Object(wrapNode(el->parentNode()));
    if (key == "parentElement") return Value::Object(wrapElement(el->parentElement()));
    if (key == "firstChild") return Value::Object(wrapNode(el->firstChild()));
    if (key == "lastChild") return Value::Object(wrapNode(el->lastChild()));
    if (key == "firstElementChild") return Value::Object(wrapElement(el->firstElementChild()));
    if (key == "lastElementChild") return Value::Object(wrapElement(el->lastElementChild()));
    if (key == "nextSibling") return Value::Object(wrapNode(el->nextSibling()));
    if (key == "previousSibling") return Value::Object(wrapNode(el->previousSibling()));
    if (key == "nextElementSibling") return Value::Object(wrapElement(el->nextElementSibling()));
    if (key == "previousElementSibling") return Value::Object(wrapElement(el->previousElementSibling()));
    if (key == "childElementCount") return Value::Number(static_cast<double>(el->childElementCount()));
    if (key == "childNodes") {
      std::vector<Value> kids;
      for (const auto& ch : el->childNodes()) {
        kids.push_back(Value::Object(wrapNode(ch.get())));
      }
      return Value::Object(rt.newArray(std::move(kids)));
    }
    if (key == "children") {
      std::vector<Value> kids;
      for (const auto& ch : el->childNodes()) {
        if (ch->nodeType() == dom::NodeType::Element) {
          kids.push_back(Value::Object(wrapElement(static_cast<dom::Element*>(ch.get()))));
        }
      }
      return Value::Object(rt.newArray(std::move(kids)));
    }
    // CSSOM View геометрические метрики (из живого PresShell)
    if (key == "offsetLeft" || key == "offsetTop" || key == "offsetWidth" ||
        key == "offsetHeight" || key == "clientWidth" || key == "clientHeight" ||
        key == "scrollWidth" || key == "scrollHeight") {
      float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
      if (mLayoutRectQuery) {
        if (auto r = mLayoutRectQuery(el)) {
          x = (*r)[0]; y = (*r)[1]; w = (*r)[2]; h = (*r)[3];
        }
      }
      if (key == "offsetLeft") return Value::Number(std::round(x));
      if (key == "offsetTop") return Value::Number(std::round(y));
      if (key == "offsetWidth" || key == "clientWidth" || key == "scrollWidth") {
        return Value::Number(std::round(w));
      }
      return Value::Number(std::round(h));
    }
    if (isMediaEl) {
      auto ctrl = GetOrCreateMediaController(el);
      if (key == "src") return Value::String(el->getAttribute("src"));
      if (key == "paused") return Value::Bool(ctrl->paused());
      if (key == "ended") return Value::Bool(ctrl->ended());
      if (key == "currentTime") return Value::Number(ctrl->currentTime());
      if (key == "duration") {
        double d = ctrl->duration();
        return Value::Number(d > 0.0 ? d : std::numeric_limits<double>::quiet_NaN());
      }
      if (key == "volume") return Value::Number(ctrl->volume);
      if (key == "muted") return Value::Bool(ctrl->muted);
      if (key == "loop") return Value::Bool(ctrl->loop);
      if (key == "playbackRate") return Value::Number(ctrl->playbackRate);
      if (key == "readyState") return Value::Number(static_cast<double>(ctrl->readyState()));
    }
    return std::nullopt;
  };
  obj->hostSetter = [this, el, isMediaEl](Runtime&, const std::string& key, const Value& v) -> bool {
    if (key == "id") { el->setId(v.toString()); return true; }
    if (key == "className") { el->setClassName(v.toString()); return true; }
    if (key == "textContent") { el->setTextContent(v.toString()); return true; }
    if (key == "innerHTML") { el->setInnerHTML(v.toString()); return true; }
    if (key == "value") { el->inputValue = v.toString(); return true; }
    if (key == "checked") { el->checked = v.toBoolean(); return true; }
    if (key == "open") {
      if (v.toBoolean()) {
        el->setAttribute("open", "");
      } else {
        el->removeAttribute("open");
        el->isModalDialog = false;
      }
      return true;
    }
    if (key == "returnValue") { el->dialogReturnValue = v.toString(); return true; }
    if (key == "popover") {
      if (v.isNullish()) el->removeAttribute("popover");
      else el->setAttribute("popover", v.toString());
      return true;
    }
    if (isMediaEl) {
      auto ctrl = GetOrCreateMediaController(el);
      if (key == "src") {
        el->setAttribute("src", v.toString());
        LoadMediaSourceForElement(el);
        return true;
      }
      if (key == "currentTime") { ctrl->seek(v.toNumber()); return true; }
      if (key == "volume") {
        ctrl->volume = static_cast<float>(std::clamp(v.toNumber(), 0.0, 1.0));
        return true;
      }
      if (key == "muted") { ctrl->muted = v.toBoolean(); return true; }
      if (key == "loop") { ctrl->loop = v.toBoolean(); return true; }
      if (key == "playbackRate") { ctrl->playbackRate = std::max(0.1, v.toNumber()); return true; }
    }
    return false;
  };

  auto defElFn = [&](const std::string& nm, NativeCallback fn) {
    obj->defineData(nm, Value::Object(mRt.newNativeFunction(nm, std::move(fn))));
  };

  defElFn("getAttribute", [el](Runtime&, Value, const std::vector<Value>& a) {
    if (a.empty() || !el->hasAttribute(a[0].toString())) return Value::Null();
    return Value::String(el->getAttribute(a[0].toString()));
  });
  defElFn("setAttribute", [el](Runtime&, Value, const std::vector<Value>& a) {
    if (a.size() >= 2) el->setAttribute(a[0].toString(), a[1].toString());
    return Value::Undefined();
  });
  defElFn("removeAttribute", [el](Runtime&, Value, const std::vector<Value>& a) {
    if (!a.empty()) el->removeAttribute(a[0].toString());
    return Value::Undefined();
  });
  defElFn("hasAttribute", [el](Runtime&, Value, const std::vector<Value>& a) {
    return Value::Bool(!a.empty() && el->hasAttribute(a[0].toString()));
  });
  defElFn("matches", [el](Runtime&, Value, const std::vector<Value>& a) {
    return Value::Bool(!a.empty() && el->matches(a[0].toString()));
  });
  defElFn("closest", [this, el](Runtime&, Value, const std::vector<Value>& a) {
    if (a.empty()) return Value::Null();
    return Value::Object(wrapElement(el->closest(a[0].toString())));
  });
  defElFn("querySelector", [this, el](Runtime&, Value, const std::vector<Value>& a) {
    if (a.empty()) return Value::Null();
    return Value::Object(wrapElement(el->querySelector(a[0].toString())));
  });
  defElFn("querySelectorAll", [this, el](Runtime& rt, Value, const std::vector<Value>& a) {
    std::vector<Value> out;
    if (!a.empty()) {
      for (auto* c : el->querySelectorAll(a[0].toString())) {
        out.push_back(Value::Object(wrapElement(c)));
      }
    }
    return Value::Object(rt.newArray(std::move(out)));
  });
  auto takeNodeOwned = [this](dom::Node* child) -> std::unique_ptr<dom::Node> {
    if (!child) return nullptr;
    if (mDetachedPool) {
      auto it = mDetachedPool->find(child);
      if (it != mDetachedPool->end()) {
        auto owned = std::move(it->second);
        mDetachedPool->erase(it);
        return owned;
      }
    }
    if (child->parentNode()) {
      return child->parentNode()->removeChild(child);
    }
    return nullptr;
  };

  defElFn("appendChild", [el, takeNodeOwned](Runtime&, Value, const std::vector<Value>& a) {
    if (a.empty()) return Value::Null();
    dom::Node* child = UnwrapNode(a[0]);
    if (!child) return Value::Null();
    if (child->nodeType() == dom::NodeType::DocumentFragment) {
      while (child->firstChild()) {
        el->appendChild(child->removeChild(child->firstChild()));
      }
      return a[0];
    }
    if (auto owned = takeNodeOwned(child)) el->appendChild(std::move(owned));
    return a[0];
  });
  defElFn("insertBefore", [el, takeNodeOwned](Runtime&, Value, const std::vector<Value>& a) {
    if (a.empty()) return Value::Null();
    dom::Node* child = UnwrapNode(a[0]);
    if (!child) return Value::Null();
    dom::Node* ref = (a.size() >= 2 && !a[1].isNullish()) ? UnwrapNode(a[1]) : nullptr;
    if (child->nodeType() == dom::NodeType::DocumentFragment) {
      while (child->firstChild()) {
        el->insertBefore(child->removeChild(child->firstChild()), ref);
      }
      return a[0];
    }
    if (auto owned = takeNodeOwned(child)) el->insertBefore(std::move(owned), ref);
    return a[0];
  });
  defElFn("replaceChild", [this, el, takeNodeOwned](Runtime&, Value, const std::vector<Value>& a) {
    if (a.size() < 2) return Value::Null();
    dom::Node* newNode = UnwrapNode(a[0]);
    dom::Node* oldNode = UnwrapNode(a[1]);
    if (!newNode || !oldNode) return Value::Null();
    if (newNode->nodeType() == dom::NodeType::DocumentFragment) {
      while (newNode->firstChild()) {
        el->insertBefore(newNode->removeChild(newNode->firstChild()), oldNode);
      }
      auto removed = el->removeChild(oldNode);
      if (removed && mDetachedPool) (*mDetachedPool)[removed.get()] = std::move(removed);
      return a[1];
    }
    auto owned = takeNodeOwned(newNode);
    if (!owned) return Value::Null();
    auto removed = el->replaceChild(std::move(owned), oldNode);
    if (removed && mDetachedPool) (*mDetachedPool)[removed.get()] = std::move(removed);
    return a[1];
  });
  defElFn("removeChild", [this, el](Runtime&, Value, const std::vector<Value>& a) {
    if (a.empty()) return Value::Null();
    dom::Node* child = UnwrapNode(a[0]);
    if (!child) return Value::Null();
    auto removed = el->removeChild(child);
    if (removed && mDetachedPool) {
      (*mDetachedPool)[removed.get()] = std::move(removed);
    }
    return a[0];
  });
  defElFn("remove", [this, el](Runtime&, Value, const std::vector<Value>&) {
    if (el->parentNode()) {
      auto removed = el->parentNode()->removeChild(el);
      if (removed && mDetachedPool) (*mDetachedPool)[removed.get()] = std::move(removed);
    }
    return Value::Undefined();
  });
  defElFn("cloneNode", [this, el](Runtime&, Value, const std::vector<Value>& a) {
    bool deep = !a.empty() && a[0].toBoolean();
    auto cloned = el->cloneNode(deep);
    dom::Node* raw = cloned.get();
    if (mDetachedPool) (*mDetachedPool)[raw] = std::move(cloned);
    return Value::Object(wrapNode(raw));
  });
  defElFn("contains", [el](Runtime&, Value, const std::vector<Value>& a) {
    if (a.empty()) return Value::Bool(false);
    dom::Node* other = UnwrapNode(a[0]);
    return Value::Bool(other && el->contains(other));
  });
  defElFn("append", [this, el, takeNodeOwned](Runtime&, Value, const std::vector<Value>& a) {
    for (const auto& arg : a) {
      if (dom::Node* n = UnwrapNode(arg)) {
        if (n->nodeType() == dom::NodeType::DocumentFragment) {
          while (n->firstChild()) el->appendChild(n->removeChild(n->firstChild()));
        } else if (auto owned = takeNodeOwned(n)) {
          el->appendChild(std::move(owned));
        }
      } else {
        el->appendChild(mWindow.document().createTextNode(arg.toString()));
      }
    }
    return Value::Undefined();
  });
  defElFn("prepend", [this, el, takeNodeOwned](Runtime&, Value, const std::vector<Value>& a) {
    dom::Node* ref = el->firstChild();
    for (const auto& arg : a) {
      if (dom::Node* n = UnwrapNode(arg)) {
        if (n->nodeType() == dom::NodeType::DocumentFragment) {
          while (n->firstChild()) el->insertBefore(n->removeChild(n->firstChild()), ref);
        } else if (auto owned = takeNodeOwned(n)) {
          el->insertBefore(std::move(owned), ref);
        }
      } else {
        el->insertBefore(mWindow.document().createTextNode(arg.toString()), ref);
      }
    }
    return Value::Undefined();
  });
  defElFn("insertAdjacentHTML", [this, el](Runtime&, Value, const std::vector<Value>& a) {
    if (a.size() < 2) return Value::Undefined();
    std::string pos = a[0].toString();
    for (char& c : pos) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    auto nodes = dom::ParseHtmlFragment(a[1].toString(), &mWindow.document());
    if (pos == "afterbegin") {
      dom::Node* ref = el->firstChild();
      for (auto& n : nodes) el->insertBefore(std::move(n), ref);
    } else if (pos == "beforeend") {
      for (auto& n : nodes) el->appendChild(std::move(n));
    } else if (pos == "beforebegin" && el->parentNode()) {
      for (auto& n : nodes) el->parentNode()->insertBefore(std::move(n), el);
    } else if (pos == "afterend" && el->parentNode()) {
      dom::Node* ref = el->nextSibling();
      for (auto& n : nodes) el->parentNode()->insertBefore(std::move(n), ref);
    }
    return Value::Undefined();
  });
  if (isMediaEl) {
    defElFn("load", [this, el](Runtime&, Value, const std::vector<Value>&) {
      LoadMediaSourceForElement(el);
      return Value::Undefined();
    });
    defElFn("play", [this, el](Runtime& rt, Value, const std::vector<Value>&) {
      auto ctrl = GetOrCreateMediaController(el);
      if (ctrl->duration() <= 0.0 && !el->getAttribute("src").empty()) {
        LoadMediaSourceForElement(el);
      }
      ctrl->play();
      dom::Event playEv("play", false, false);
      el->dispatchEvent(playEv);
      JsObject* p = rt.newPromise();
      rt.resolvePromise(p, Value::Undefined());
      return Value::Object(p);
    });
    defElFn("pause", [this, el](Runtime&, Value, const std::vector<Value>&) {
      auto ctrl = GetOrCreateMediaController(el);
      ctrl->pause();
      dom::Event pauseEv("pause", false, false);
      el->dispatchEvent(pauseEv);
      return Value::Undefined();
    });
    defElFn("canPlayType", [](Runtime&, Value, const std::vector<Value>& a) {
      if (a.empty()) return Value::String("");
      std::string mime = a[0].toString();
      for (char& c : mime) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      if (mime.find("audio/wav") != std::string::npos ||
          mime.find("audio/x-wav") != std::string::npos ||
          mime.find("audio/wave") != std::string::npos) {
        return Value::String("probably");
      }
      if (mime.find("audio/") == 0 || mime.find("video/") == 0) {
        return Value::String("maybe");
      }
      return Value::String("");
    });
  }
  defElFn("addEventListener", [this, el](Runtime&, Value, const std::vector<Value>& a) {
    if (a.size() < 2 || !a[1].isCallable()) return Value::Undefined();
    std::string type = a[0].toString();
    JsObject* cb = a[1].objVal;
    dom::EventListenerOptions opts;
    if (a.size() > 2 && a[2].isBool()) opts.capture = a[2].boolVal;
    el->addEventListener(type, [this, el, cb](dom::Event& ev) {
      JsObject* jsEv = wrapEvent(ev);
      mRt.call(Value::Object(cb), Value::Object(wrapElement(el)),
               {Value::Object(jsEv)});
    }, opts);
    return Value::Undefined();
  });
  defElFn("dispatchEvent", [el](Runtime& rt, Value, const std::vector<Value>& a) {
    if (a.empty() || !a[0].isObject()) return Value::Bool(false);
    std::string type = a[0].objVal->get("type", &rt, a[0].objVal).toString();
    bool bubbles = a[0].objVal->get("bubbles", &rt, a[0].objVal).toBoolean();
    bool cancelable = a[0].objVal->get("cancelable", &rt, a[0].objVal).toBoolean();
    dom::Event ev(type, bubbles, cancelable);
    return Value::Bool(el->dispatchEvent(ev));
  });
  defElFn("click", [el](Runtime&, Value, const std::vector<Value>&) {
    dom::Event ev("click", true, true);
    el->dispatchEvent(ev);
    return Value::Undefined();
  });
  defElFn("focus", [this, el](Runtime&, Value, const std::vector<Value>&) {
    mWindow.document().setFocusedElement(el);
    return Value::Undefined();
  });
  defElFn("blur", [this, el](Runtime&, Value, const std::vector<Value>&) {
    if (mWindow.document().activeElement() == el) {
      mWindow.document().setFocusedElement(nullptr);
    }
    return Value::Undefined();
  });
  defElFn("getContext", [this, el](Runtime&, Value, const std::vector<Value>& a) {
    if (!a.empty() && a[0].toString() == "2d") {
      return Value::Object(wrapCanvas2D(el->getContext2D()));
    }
    return Value::Null();
  });
  defElFn("toDataURL", [this, el](Runtime&, Value, const std::vector<Value>&) {
    auto* ctx = el->getContext2D();
    if (!ctx || !mPngEncoder) return Value::String("data:,");
    auto png = mPngEncoder(ctx->width(), ctx->height(), ctx->pixels());
    if (png.empty()) return Value::String("data:,");
    return Value::String("data:image/png;base64," + security::crypto::Base64Encode(png));
  });
  defElFn("getBoundingClientRect", [this, el](Runtime& rt, Value, const std::vector<Value>&) {
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    if (mLayoutRectQuery) {
      if (auto r = mLayoutRectQuery(el)) {
        x = (*r)[0];
        y = (*r)[1];
        w = (*r)[2];
        h = (*r)[3];
      }
    }
    auto* rect = rt.newObject();
    rect->defineData("x", Value::Number(x));
    rect->defineData("y", Value::Number(y));
    rect->defineData("left", Value::Number(x));
    rect->defineData("top", Value::Number(y));
    rect->defineData("width", Value::Number(w));
    rect->defineData("height", Value::Number(h));
    rect->defineData("right", Value::Number(x + w));
    rect->defineData("bottom", Value::Number(y + h));
    return Value::Object(rect);
  });

  InstallDialogAndPopoverMethods(obj, el);
  mNodeCache[el] = obj;
  return obj;
}

std::vector<EvalResult> DomBridge::executeDocumentScripts(bool runTimers) {
  std::vector<EvalResult> results;
  auto toLower = [](std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
  };
  for (dom::Element* sc : mWindow.document().getElementsByTagName("script")) {
    std::string type = toLower(sc->getAttribute("type"));
    // Убираем параметры вроде "; charset=utf-8"
    if (auto semi = type.find(';'); semi != std::string::npos) {
      type.erase(semi);
    }
    while (!type.empty() && std::isspace(static_cast<unsigned char>(type.back()))) {
      type.pop_back();
    }
    while (!type.empty() && std::isspace(static_cast<unsigned char>(type.front()))) {
      type.erase(type.begin());
    }

    if (type == "importmap") {
      try {
        Value parsed = JsonParse(mRt, sc->textContent());
        if (parsed.isObject() && parsed.objVal) {
          Value imps = parsed.objVal->get("imports", &mRt, parsed.objVal);
          if (imps.isObject() && imps.objVal) {
            for (const auto& k : imps.objVal->ownEnumerableKeys()) {
              Value v = imps.objVal->get(k, &mRt, imps.objVal);
              if (v.isString()) {
                mImportMap[k] = v.toString();
              }
            }
          }
        }
      } catch (const JsException&) {
        // Некорректный JSON в importmap игнорируется согласно HTML Standard
      }
      continue;
    }

    if (type == "module") {
      std::string srcAttr = sc->getAttribute("src");
      std::string modUrl = mWindow.document().url;
      std::string code;
      if (!srcAttr.empty()) {
        auto base = network::url::StandardUrl::Parse(mWindow.document().url, nullptr);
        modUrl = (base.IsValid() && srcAttr.rfind("data:", 0) != 0 &&
                  srcAttr.rfind("http://", 0) != 0 && srcAttr.rfind("https://", 0) != 0)
                     ? base.Resolve(srcAttr)
                     : srcAttr;
        if (auto fetched = ResolveScriptSource(modUrl)) {
          code = std::move(*fetched);
        }
      } else {
        code = sc->textContent();
      }
      if (!code.empty()) {
        results.push_back(EvaluateEsModule(code, modUrl));
      }
      continue;
    }

    // Классический JavaScript: пустой type или стандартный JS MIME-тип
    bool isClassicJs = type.empty() || type == "text/javascript" ||
                       type == "application/javascript" ||
                       type == "application/ecmascript" ||
                       type == "text/ecmascript" ||
                       type == "text/jscript";
    if (!isClassicJs) continue;

    std::string code = sc->textContent();
    std::string srcAttr = sc->getAttribute("src");
    if (code.empty() && !srcAttr.empty()) {
      auto base = network::url::StandardUrl::Parse(mWindow.document().url, nullptr);
      std::string scriptUrl = (base.IsValid() && srcAttr.rfind("data:", 0) != 0 &&
                               srcAttr.rfind("http://", 0) != 0 &&
                               srcAttr.rfind("https://", 0) != 0)
                                  ? base.Resolve(srcAttr)
                                  : srcAttr;
      if (auto fetched = ResolveScriptSource(scriptUrl)) {
        code = std::move(*fetched);
      }
    }
    if (!code.empty()) {
      results.push_back(mRt.evaluate(code));
    }
  }
  if (runTimers) {
    mRt.runAllTimers();
  }
  mRt.drainMicrotasks();
  return results;
}

}  // namespace js
