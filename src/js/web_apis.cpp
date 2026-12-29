/* MPL 2.0 - js/web_apis
 *
 * Реализация современных Web Platform API для глобального объекта Window
 * (архитектурный аналог dom/fetch/, dom/url/, dom/encoding/, dom/crypto/,
 * dom/performance/, dom/abort/, dom/base/Navigator.cpp в Mozilla Firefox):
 *   - fetch(input, init) -> Promise<Response> + Headers
 *   - URL и URLSearchParams (WHATWG URL Standard)
 *   - TextEncoder и TextDecoder (UTF-8 / UTF-16LE / UTF-16BE / Latin-1)
 *   - crypto.randomUUID(), crypto.getRandomValues(), crypto.subtle.digest()
 *   - performance.now()
 *   - AbortController / AbortSignal
 *   - queueMicrotask(), cancelAnimationFrame(), structuredClone()
 *   - getComputedStyle(element) поверх живого Stylo ComputedValues
 *   - navigator и location
 */
#include "js/dom_bridge.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <thread>
#include <unordered_map>

#include "dom/forms.hpp"
#include "dom/html_parser.hpp"
#include "media/web_audio.hpp"
#include "network/url/standard_url.hpp"
#include "platform/encoding/encoding_rs.hpp"
#include "security/origin.hpp"
#include "security/webcrypto.hpp"
#include "storage/indexed_db.hpp"
#include "wasm/wasm_engine.hpp"

namespace js {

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

std::string PercentDecodeQuery(std::string_view s) {
  auto hex = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '+') {
      out.push_back(' ');
    } else if (s[i] == '%' && i + 2 < s.size()) {
      int hi = hex(s[i + 1]), lo = hex(s[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
      out.push_back(s[i]);
    } else {
      out.push_back(s[i]);
    }
  }
  return out;
}

std::string PercentEncodeQuery(std::string_view s) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '*') {
      out.push_back(static_cast<char>(c));
    } else if (c == ' ') {
      out.push_back('+');
    } else {
      out.push_back('%');
      out.push_back(kHex[(c >> 4) & 0xF]);
      out.push_back(kHex[c & 0xF]);
    }
  }
  return out;
}

struct ParsedJsUrl {
  bool valid{false};
  bool opaque{false};
  std::string protocol;  // "https:"
  std::string username;
  std::string password;
  std::string hostname;  // "example.com" (включая IDNA Punycode / IPv4 / IPv6)
  std::string port;      // "8080" или ""
  std::string pathname{"/"};
  std::string search;    // "?a=1" или ""
  std::string hash;      // "#top" или ""
  std::string cachedOrigin{"null"};

  std::string host() const {
    return port.empty() ? hostname : (hostname + ":" + port);
  }
  std::string origin() const {
    if (protocol == "http:" || protocol == "https:" || protocol == "ws:" ||
        protocol == "wss:" || protocol == "ftp:") {
      return protocol + "//" + host();
    }
    return cachedOrigin;
  }
  std::string href() const {
    if (opaque || protocol == "about:" || protocol == "data:" ||
        protocol == "javascript:") {
      return protocol + pathname + search + hash;
    }
    std::string auth;
    if (!username.empty() || !password.empty()) {
      auth = username;
      if (!password.empty()) {
        auth.push_back(':');
        auth += password;
      }
      auth.push_back('@');
    }
    return protocol + "//" + auth + host() + pathname + search + hash;
  }
};

ParsedJsUrl ParseJsUrl(std::string_view input, std::string_view base = "") {
  ParsedJsUrl out;
  network::url::StandardUrl u =
      base.empty() ? network::url::StandardUrl::Parse(input, nullptr)
                   : network::url::StandardUrl::Parse(input, base);
  if (!u.IsValid()) return out;

  out.valid = true;
  out.opaque = u.IsOpaque();
  out.protocol = u.Scheme() + ":";
  out.username = u.Username();
  out.password = u.Password();
  out.hostname = u.Host();
  if (u.Port() >= 0) {
    out.port = std::to_string(u.Port());
  }
  if (u.IsOpaque()) {
    // Извлекаем opaque-путь без query и fragment
    std::string pqr = u.PathQueryRef();
    size_t cut = pqr.find_first_of("?#");
    out.pathname = (cut == std::string::npos) ? pqr : pqr.substr(0, cut);
  } else {
    out.pathname = u.FilePath();
    if (out.pathname.empty()) out.pathname = "/";
  }
  if (!u.Query().empty()) out.search = "?" + u.Query();
  if (!u.Ref().empty()) out.hash = "#" + u.Ref();
  out.cachedOrigin = u.Origin();
  return out;
}

using QueryList = std::vector<std::pair<std::string, std::string>>;

QueryList ParseQueryParams(std::string_view qs) {
  QueryList out;
  if (!qs.empty() && qs[0] == '?') qs.remove_prefix(1);
  size_t pos = 0;
  while (pos < qs.size()) {
    size_t amp = qs.find('&', pos);
    std::string_view part = (amp == std::string_view::npos)
                                ? qs.substr(pos)
                                : qs.substr(pos, amp - pos);
    if (!part.empty()) {
      auto eq = part.find('=');
      if (eq == std::string_view::npos) {
        out.emplace_back(PercentDecodeQuery(part), "");
      } else {
        out.emplace_back(PercentDecodeQuery(part.substr(0, eq)),
                         PercentDecodeQuery(part.substr(eq + 1)));
      }
    }
    if (amp == std::string_view::npos) break;
    pos = amp + 1;
  }
  return out;
}

std::string SerializeQueryParams(const QueryList& list) {
  std::string out;
  for (size_t i = 0; i < list.size(); ++i) {
    if (i > 0) out.push_back('&');
    out += PercentEncodeQuery(list[i].first);
    out.push_back('=');
    out += PercentEncodeQuery(list[i].second);
  }
  return out;
}

JsObject* MakeUrlSearchParamsObject(
    Runtime& rt, std::shared_ptr<QueryList> params,
    std::function<void()> onChange = nullptr) {
  auto* obj = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
  obj->hostTag = "URLSearchParams";

  auto notify = [onChange]() {
    if (onChange) onChange();
  };

  obj->hostGetter = [params](Runtime&, const std::string& key) -> std::optional<Value> {
    if (key == "size") return Value::Number(static_cast<double>(params->size()));
    return std::nullopt;
  };

  auto defFn = [&](const std::string& nm, NativeCallback fn) {
    obj->defineData(nm, Value::Object(rt.newNativeFunction(nm, std::move(fn))));
  };

  defFn("get", [params](Runtime&, Value, const std::vector<Value>& a) {
    if (a.empty()) return Value::Null();
    std::string k = a[0].toString();
    for (const auto& [pk, pv] : *params) {
      if (pk == k) return Value::String(pv);
    }
    return Value::Null();
  });
  defFn("getAll", [params](Runtime& r, Value, const std::vector<Value>& a) {
    std::vector<Value> res;
    if (!a.empty()) {
      std::string k = a[0].toString();
      for (const auto& [pk, pv] : *params) {
        if (pk == k) res.push_back(Value::String(pv));
      }
    }
    return Value::Object(r.newArray(std::move(res)));
  });
  defFn("has", [params](Runtime&, Value, const std::vector<Value>& a) {
    if (a.empty()) return Value::Bool(false);
    std::string k = a[0].toString();
    for (const auto& [pk, pv] : *params) {
      if (pk == k) {
        if (a.size() < 2 || pv == a[1].toString()) return Value::Bool(true);
      }
    }
    return Value::Bool(false);
  });
  defFn("append", [params, notify](Runtime&, Value, const std::vector<Value>& a) {
    if (a.size() >= 2) {
      params->emplace_back(a[0].toString(), a[1].toString());
      notify();
    }
    return Value::Undefined();
  });
  defFn("set", [params, notify](Runtime&, Value, const std::vector<Value>& a) {
    if (a.size() >= 2) {
      std::string k = a[0].toString();
      std::string v = a[1].toString();
      bool replaced = false;
      QueryList next;
      for (auto& [pk, pv] : *params) {
        if (pk == k) {
          if (!replaced) {
            next.emplace_back(k, v);
            replaced = true;
          }
        } else {
          next.emplace_back(pk, pv);
        }
      }
      if (!replaced) next.emplace_back(k, v);
      *params = std::move(next);
      notify();
    }
    return Value::Undefined();
  });
  defFn("delete", [params, notify](Runtime&, Value, const std::vector<Value>& a) {
    if (!a.empty()) {
      std::string k = a[0].toString();
      params->erase(std::remove_if(params->begin(), params->end(),
                                   [&](const auto& kv) { return kv.first == k; }),
                    params->end());
      notify();
    }
    return Value::Undefined();
  });
  defFn("toString", [params](Runtime&, Value, const std::vector<Value>&) {
    return Value::String(SerializeQueryParams(*params));
  });
  defFn("forEach", [params](Runtime& r, Value, const std::vector<Value>& a) {
    if (a.empty() || !a[0].isCallable()) return Value::Undefined();
    for (const auto& [pk, pv] : *params) {
      r.call(a[0], Value::Undefined(), {Value::String(pv), Value::String(pk)});
    }
    return Value::Undefined();
  });
  return obj;
}

using HeaderMap = std::vector<std::pair<std::string, std::string>>;

JsObject* MakeHeadersObject(Runtime& rt, std::shared_ptr<HeaderMap> hdrs) {
  auto* obj = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
  obj->hostTag = "Headers";

  auto defFn = [&](const std::string& nm, NativeCallback fn) {
    obj->defineData(nm, Value::Object(rt.newNativeFunction(nm, std::move(fn))));
  };

  defFn("get", [hdrs](Runtime&, Value, const std::vector<Value>& a) {
    if (a.empty()) return Value::Null();
    std::string k = ToLowerAscii(a[0].toString());
    std::string joined;
    bool found = false;
    for (const auto& [hk, hv] : *hdrs) {
      if (ToLowerAscii(hk) == k) {
        if (found) joined += ", ";
        joined += hv;
        found = true;
      }
    }
    return found ? Value::String(joined) : Value::Null();
  });
  defFn("has", [hdrs](Runtime&, Value, const std::vector<Value>& a) {
    if (a.empty()) return Value::Bool(false);
    std::string k = ToLowerAscii(a[0].toString());
    for (const auto& [hk, hv] : *hdrs) {
      if (ToLowerAscii(hk) == k) return Value::Bool(true);
    }
    return Value::Bool(false);
  });
  defFn("set", [hdrs](Runtime&, Value, const std::vector<Value>& a) {
    if (a.size() < 2) return Value::Undefined();
    std::string k = ToLowerAscii(a[0].toString());
    std::string v = a[1].toString();
    hdrs->erase(std::remove_if(hdrs->begin(), hdrs->end(),
                               [&](const auto& kv) { return ToLowerAscii(kv.first) == k; }),
                hdrs->end());
    hdrs->emplace_back(std::move(k), std::move(v));
    return Value::Undefined();
  });
  defFn("append", [hdrs](Runtime&, Value, const std::vector<Value>& a) {
    if (a.size() >= 2) {
      hdrs->emplace_back(ToLowerAscii(a[0].toString()), a[1].toString());
    }
    return Value::Undefined();
  });
  defFn("delete", [hdrs](Runtime&, Value, const std::vector<Value>& a) {
    if (a.empty()) return Value::Undefined();
    std::string k = ToLowerAscii(a[0].toString());
    hdrs->erase(std::remove_if(hdrs->begin(), hdrs->end(),
                               [&](const auto& kv) { return ToLowerAscii(kv.first) == k; }),
                hdrs->end());
    return Value::Undefined();
  });
  defFn("forEach", [hdrs](Runtime& r, Value, const std::vector<Value>& a) {
    if (a.empty() || !a[0].isCallable()) return Value::Undefined();
    for (const auto& [hk, hv] : *hdrs) {
      r.call(a[0], Value::Undefined(), {Value::String(hv), Value::String(hk)});
    }
    return Value::Undefined();
  });
  return obj;
}

Value StructuredCloneRec(Runtime& rt, const Value& v,
                         std::unordered_map<JsObject*, JsObject*>& seen) {
  if (!v.isObject() || !v.objVal) return v;
  JsObject* src = v.objVal;
  if (auto it = seen.find(src); it != seen.end()) {
    return Value::Object(it->second);
  }
  switch (src->kind()) {
    case ObjectKind::Array: {
      auto* arr = rt.newArray();
      seen[src] = arr;
      arr->elements.reserve(src->elements.size());
      for (const auto& el : src->elements) {
        arr->elements.push_back(StructuredCloneRec(rt, el, seen));
      }
      return Value::Object(arr);
    }
    case ObjectKind::Date: {
      auto* d = rt.heap().allocate<JsObject>(ObjectKind::Date, rt.dateProto());
      d->timestampMs = src->timestampMs;
      seen[src] = d;
      return Value::Object(d);
    }
    case ObjectKind::RegExp: {
      auto* re = rt.newRegExp(src->regexPattern, src->regexFlags);
      seen[src] = re;
      return Value::Object(re);
    }
    case ObjectKind::TypedArray: {
      auto* ta = rt.heap().allocate<JsObject>(ObjectKind::TypedArray, rt.typedArrayProto());
      ta->typedArrayKind = src->typedArrayKind;
      ta->rawBytes = src->rawBytes;
      seen[src] = ta;
      return Value::Object(ta);
    }
    case ObjectKind::Map: {
      auto* m = rt.heap().allocate<JsObject>(ObjectKind::Map, rt.mapProto());
      seen[src] = m;
      for (const auto& [k, mv] : src->mapEntries) {
        m->mapEntries.emplace_back(StructuredCloneRec(rt, k, seen),
                                   StructuredCloneRec(rt, mv, seen));
      }
      return Value::Object(m);
    }
    case ObjectKind::Set: {
      auto* s = rt.heap().allocate<JsObject>(ObjectKind::Set, rt.setProto());
      seen[src] = s;
      for (const auto& sv : src->setEntries) {
        s->setEntries.push_back(StructuredCloneRec(rt, sv, seen));
      }
      return Value::Object(s);
    }
    default: {
      auto* obj = rt.newObject();
      seen[src] = obj;
      for (const auto& k : src->ownEnumerableKeys()) {
        obj->defineData(k, StructuredCloneRec(rt, src->get(k, &rt, src), seen));
      }
      return Value::Object(obj);
    }
  }
}

std::string DisplayToCss(style::values::specified::Display d) {
  using D = style::values::specified::Display;
  switch (d) {
    case D::None: return "none";
    case D::Block: return "block";
    case D::Inline: return "inline";
    case D::InlineBlock: return "inline-block";
    case D::Flex: return "flex";
    case D::InlineFlex: return "inline-flex";
    case D::Grid: return "grid";
    case D::InlineGrid: return "inline-grid";
    case D::Table: return "table";
    case D::TableRowGroup: return "table-row-group";
    case D::TableHeaderGroup: return "table-header-group";
    case D::TableFooterGroup: return "table-footer-group";
    case D::TableRow: return "table-row";
    case D::TableCell: return "table-cell";
    case D::ListItem: return "list-item";
    case D::Contents: return "contents";
  }
  return "block";
}

std::string PositionToCss(style::values::specified::Position p) {
  using P = style::values::specified::Position;
  switch (p) {
    case P::Static: return "static";
    case P::Relative: return "relative";
    case P::Absolute: return "absolute";
    case P::Fixed: return "fixed";
    case P::Sticky: return "sticky";
  }
  return "static";
}

std::string FormatPx(float v) {
  std::ostringstream oss;
  oss << v << "px";
  return oss.str();
}

//-----------------------------------------------------------------------------
// Вспомогательные конвертеры для IndexedDB (JS Value <-> storage::idb::IdbKey)
//-----------------------------------------------------------------------------

std::optional<storage::idb::IdbKey> JsValueToIdbKey(const Value& v) {
  if (v.isNumber()) {
    if (std::isnan(v.numVal)) return std::nullopt;
    return storage::idb::IdbKey::Number(v.numVal);
  }
  if (v.isString()) {
    return storage::idb::IdbKey::String(v.strVal);
  }
  if (v.isObject() && v.objVal) {
    if (v.objVal->kind() == ObjectKind::Date) {
      if (std::isnan(v.objVal->timestampMs)) return std::nullopt;
      return storage::idb::IdbKey::Date(v.objVal->timestampMs);
    }
    if (v.objVal->kind() == ObjectKind::TypedArray) {
      return storage::idb::IdbKey::Binary(v.objVal->rawBytes);
    }
    if (v.objVal->kind() == ObjectKind::Array) {
      std::vector<storage::idb::IdbKey> elems;
      elems.reserve(v.objVal->elements.size());
      for (const auto& el : v.objVal->elements) {
        auto sub = JsValueToIdbKey(el);
        if (!sub) return std::nullopt;
        elems.push_back(std::move(*sub));
      }
      return storage::idb::IdbKey::Array(std::move(elems));
    }
  }
  return std::nullopt;
}

Value IdbKeyToJsValue(Runtime& rt, const storage::idb::IdbKey& k) {
  switch (k.type) {
    case storage::idb::KeyType::Number:
      return Value::Number(k.numVal);
    case storage::idb::KeyType::Date: {
      auto* d = rt.heap().allocate<JsObject>(ObjectKind::Date, rt.dateProto());
      d->timestampMs = k.numVal;
      return Value::Object(d);
    }
    case storage::idb::KeyType::String:
      return Value::String(k.strVal);
    case storage::idb::KeyType::Binary: {
      auto* ta = rt.newTypedArray(TypedArrayKind::Uint8, k.binVal.size());
      ta->rawBytes = k.binVal;
      return Value::Object(ta);
    }
    case storage::idb::KeyType::Array: {
      std::vector<Value> elems;
      elems.reserve(k.arrayVal.size());
      for (const auto& el : k.arrayVal) {
        elems.push_back(IdbKeyToJsValue(rt, el));
      }
      return Value::Object(rt.newArray(std::move(elems)));
    }
  }
  return Value::Undefined();
}

JsObject* MakeKeyRangeObject(Runtime& rt, storage::idb::KeyRange range) {
  auto rangePtr = std::make_shared<storage::idb::KeyRange>(std::move(range));
  auto* obj = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
  obj->hostTag = "IDBKeyRange";
  obj->hostPtr = rangePtr.get();
  obj->hostGetter = [rangePtr](Runtime& r, const std::string& k) -> std::optional<Value> {
    if (k == "lower") {
      return rangePtr->lower ? IdbKeyToJsValue(r, *rangePtr->lower) : Value::Undefined();
    }
    if (k == "upper") {
      return rangePtr->upper ? IdbKeyToJsValue(r, *rangePtr->upper) : Value::Undefined();
    }
    if (k == "lowerOpen") return Value::Bool(rangePtr->lowerOpen);
    if (k == "upperOpen") return Value::Bool(rangePtr->upperOpen);
    return std::nullopt;
  };
  obj->defineData("includes", Value::Object(rt.newNativeFunction(
      "includes", [rangePtr](Runtime&, Value, const std::vector<Value>& a) {
        if (a.empty()) return Value::Bool(false);
        auto key = JsValueToIdbKey(a[0]);
        return Value::Bool(key.has_value() && rangePtr->includes(*key));
      })));
  return obj;
}

std::optional<storage::idb::KeyRange> ExtractIdbQueryRange(const Value& v) {
  if (v.isUndefined() || v.isNull()) return std::nullopt;
  if (v.isObject() && v.objVal && v.objVal->kind() == ObjectKind::Host &&
      v.objVal->hostTag == "IDBKeyRange" && v.objVal->hostPtr) {
    return *static_cast<const storage::idb::KeyRange*>(v.objVal->hostPtr);
  }
  if (auto k = JsValueToIdbKey(v)) {
    return storage::idb::KeyRange::only(*k);
  }
  return std::nullopt;
}

Value ParseStoredJsonOrString(Runtime& rt, const std::string& jsonStr) {
  try {
    return JsonParse(rt, jsonStr);
  } catch (const std::exception&) {
    return Value::String(jsonStr);
  }
}

JsObject* MakeIdbRequestObject(Runtime& rt) {
  auto* req = rt.newObject();
  req->defineData("result", Value::Undefined());
  req->defineData("error", Value::Null());
  req->defineData("readyState", Value::String("pending"));
  req->defineData("onsuccess", Value::Null());
  req->defineData("onerror", Value::Null());
  return req;
}

void FireIdbRequestEvent(Runtime& rt, JsObject* req, const std::string& handlerProp) {
  Value cb = req->get(handlerProp, &rt, req);
  if (cb.isCallable()) {
    auto* ev = rt.newObject();
    ev->defineData("type", Value::String(handlerProp == "onsuccess" ? "success" : "error"));
    ev->defineData("target", Value::Object(req));
    rt.call(cb, Value::Object(req), {Value::Object(ev)});
  }
}

//-----------------------------------------------------------------------------
// Вспомогательная обёртка AudioParam для Web Audio API
//-----------------------------------------------------------------------------

JsObject* MakeAudioParam(Runtime& rt,
                         std::shared_ptr<media::OfflineAudioContext> ctxKeepAlive,
                         std::function<double()> getter,
                         std::function<void(double)> setter) {
  auto* param = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
  param->hostTag = "AudioParam";
  param->hostGetter = [ctxKeepAlive, getter](Runtime&, const std::string& k) -> std::optional<Value> {
    if (k == "value") return Value::Number(getter());
    return std::nullopt;
  };
  param->hostSetter = [ctxKeepAlive, setter](Runtime&, const std::string& k, const Value& v) -> bool {
    if (k == "value") {
      setter(v.toNumber());
      return true;
    }
    return false;
  };
  param->defineData("setValueAtTime", Value::Object(rt.newNativeFunction(
      "setValueAtTime", [ctxKeepAlive, setter, param](Runtime&, Value, const std::vector<Value>& a) {
        if (!a.empty()) setter(a[0].toNumber());
        return Value::Object(param);
      })));
  return param;
}

}  // namespace

void DomBridge::InstallWebPlatformApis() {
  auto defGlobal = [&](const std::string& name, Value v) {
    mRt.globalObject()->defineData(name, v);
    mRt.globalEnv()->define(name, std::move(v), false, true);
  };

  auto originTime = std::chrono::steady_clock::now();

  // 1. performance (High Resolution Time + User Timing Level 3: mark/measure/getEntries)
  struct PerfEntry {
    std::string name;
    std::string entryType;  // "mark" | "measure"
    double startTime{0.0};
    double duration{0.0};
  };
  auto perfEntries = std::make_shared<std::vector<PerfEntry>>();
  auto perfNowMs = [originTime]() -> double {
    auto dt = std::chrono::steady_clock::now() - originTime;
    return std::chrono::duration<double, std::milli>(dt).count();
  };
  auto makePerfEntryObj = [](Runtime& rt, const PerfEntry& e) -> JsObject* {
    auto* o = rt.newObject();
    o->defineData("name", Value::String(e.name));
    o->defineData("entryType", Value::String(e.entryType));
    o->defineData("startTime", Value::Number(e.startTime));
    o->defineData("duration", Value::Number(e.duration));
    return o;
  };
  JsObject* perfObj = mRt.newObject();
  perfObj->defineData("now", Value::Object(mRt.newNativeFunction(
      "now", [perfNowMs](Runtime&, Value, const std::vector<Value>&) {
        return Value::Number(perfNowMs());
      })));
  perfObj->defineData("mark", Value::Object(mRt.newNativeFunction(
      "mark", [perfEntries, perfNowMs, makePerfEntryObj](
                  Runtime& rt, Value, const std::vector<Value>& a) {
        std::string name = a.empty() ? "" : a[0].toString();
        double t = perfNowMs();
        if (a.size() >= 2 && a[1].isObject() && a[1].objVal) {
          Value st = a[1].objVal->get("startTime", &rt, a[1].objVal);
          if (st.isNumber()) t = st.toNumber();
        }
        PerfEntry e{name, "mark", t, 0.0};
        perfEntries->push_back(e);
        return Value::Object(makePerfEntryObj(rt, e));
      })));
  perfObj->defineData("measure", Value::Object(mRt.newNativeFunction(
      "measure", [perfEntries, perfNowMs, makePerfEntryObj](
                     Runtime& rt, Value, const std::vector<Value>& a) {
        std::string name = a.empty() ? "" : a[0].toString();
        auto findMark = [&](const std::string& m) -> double {
          for (auto it = perfEntries->rbegin(); it != perfEntries->rend(); ++it) {
            if (it->entryType == "mark" && it->name == m) return it->startTime;
          }
          return 0.0;
        };
        double startT = (a.size() >= 2 && !a[1].isNullish())
                            ? (a[1].isNumber() ? a[1].toNumber() : findMark(a[1].toString()))
                            : 0.0;
        double endT = (a.size() >= 3 && !a[2].isNullish())
                          ? (a[2].isNumber() ? a[2].toNumber() : findMark(a[2].toString()))
                          : perfNowMs();
        PerfEntry e{name, "measure", startT, std::max(0.0, endT - startT)};
        perfEntries->push_back(e);
        return Value::Object(makePerfEntryObj(rt, e));
      })));
  perfObj->defineData("getEntries", Value::Object(mRt.newNativeFunction(
      "getEntries", [perfEntries, makePerfEntryObj](Runtime& rt, Value, const std::vector<Value>&) {
        std::vector<Value> arr;
        for (const auto& e : *perfEntries) arr.push_back(Value::Object(makePerfEntryObj(rt, e)));
        return Value::Object(rt.newArray(std::move(arr)));
      })));
  perfObj->defineData("getEntriesByName", Value::Object(mRt.newNativeFunction(
      "getEntriesByName", [perfEntries, makePerfEntryObj](Runtime& rt, Value, const std::vector<Value>& a) {
        std::string nm = a.empty() ? "" : a[0].toString();
        std::string typeFilter = (a.size() >= 2 && !a[1].isNullish()) ? a[1].toString() : "";
        std::vector<Value> arr;
        for (const auto& e : *perfEntries) {
          if (e.name == nm && (typeFilter.empty() || e.entryType == typeFilter)) {
            arr.push_back(Value::Object(makePerfEntryObj(rt, e)));
          }
        }
        return Value::Object(rt.newArray(std::move(arr)));
      })));
  perfObj->defineData("getEntriesByType", Value::Object(mRt.newNativeFunction(
      "getEntriesByType", [perfEntries, makePerfEntryObj](Runtime& rt, Value, const std::vector<Value>& a) {
        std::string tp = a.empty() ? "" : a[0].toString();
        std::vector<Value> arr;
        for (const auto& e : *perfEntries) {
          if (e.entryType == tp) arr.push_back(Value::Object(makePerfEntryObj(rt, e)));
        }
        return Value::Object(rt.newArray(std::move(arr)));
      })));
  perfObj->defineData("clearMarks", Value::Object(mRt.newNativeFunction(
      "clearMarks", [perfEntries](Runtime&, Value, const std::vector<Value>& a) {
        std::string nm = a.empty() ? "" : a[0].toString();
        perfEntries->erase(std::remove_if(perfEntries->begin(), perfEntries->end(),
            [&](const PerfEntry& e) {
              return e.entryType == "mark" && (nm.empty() || e.name == nm);
            }), perfEntries->end());
        return Value::Undefined();
      })));
  perfObj->defineData("clearMeasures", Value::Object(mRt.newNativeFunction(
      "clearMeasures", [perfEntries](Runtime&, Value, const std::vector<Value>& a) {
        std::string nm = a.empty() ? "" : a[0].toString();
        perfEntries->erase(std::remove_if(perfEntries->begin(), perfEntries->end(),
            [&](const PerfEntry& e) {
              return e.entryType == "measure" && (nm.empty() || e.name == nm);
            }), perfEntries->end());
        return Value::Undefined();
      })));
  defGlobal("performance", Value::Object(perfObj));

  // 2. queueMicrotask(fn) и cancelAnimationFrame(id)
  defGlobal("queueMicrotask", Value::Object(mRt.newNativeFunction(
      "queueMicrotask", [](Runtime& rt, Value, const std::vector<Value>& a) {
        if (!a.empty() && a[0].isCallable()) {
          Value fn = a[0];
          rt.enqueueMicrotask([&rt, fn]() {
            rt.call(fn, Value::Undefined(), {});
          });
        }
        return Value::Undefined();
      })));
  defGlobal("cancelAnimationFrame", Value::Object(mRt.newNativeFunction(
      "cancelAnimationFrame", [](Runtime& rt, Value, const std::vector<Value>& a) {
        if (!a.empty()) {
          rt.clearTimeout(static_cast<uint64_t>(a[0].toNumber()));
        }
        return Value::Undefined();
      })));

  // 3. structuredClone(val)
  defGlobal("structuredClone", Value::Object(mRt.newNativeFunction(
      "structuredClone", [](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty()) return Value::Undefined();
        std::unordered_map<JsObject*, JsObject*> seen;
        return StructuredCloneRec(rt, a[0], seen);
      })));

  // 4. Headers
  defGlobal("Headers", Value::Object(mRt.newNativeFunction(
      "Headers", [](Runtime& rt, Value, const std::vector<Value>& a) {
        auto hdrs = std::make_shared<HeaderMap>();
        if (!a.empty() && a[0].isObject() && a[0].objVal) {
          for (const auto& k : a[0].objVal->ownEnumerableKeys()) {
            hdrs->emplace_back(ToLowerAscii(k),
                               a[0].objVal->get(k, &rt, a[0].objVal).toString());
          }
        }
        return Value::Object(MakeHeadersObject(rt, std::move(hdrs)));
      })));

  // 5. URLSearchParams
  defGlobal("URLSearchParams", Value::Object(mRt.newNativeFunction(
      "URLSearchParams", [](Runtime& rt, Value, const std::vector<Value>& a) {
        auto params = std::make_shared<QueryList>();
        if (!a.empty()) {
          if (a[0].isObject() && a[0].objVal && a[0].objVal->kind() == ObjectKind::Ordinary) {
            for (const auto& k : a[0].objVal->ownEnumerableKeys()) {
              params->emplace_back(k, a[0].objVal->get(k, &rt, a[0].objVal).toString());
            }
          } else {
            *params = ParseQueryParams(a[0].toString());
          }
        }
        return Value::Object(MakeUrlSearchParamsObject(rt, std::move(params)));
      })));

  // 6. URL (new URL(url, base?) + URL.createObjectURL / revokeObjectURL)
  JsObject* urlCtor = mRt.newNativeFunction(
      "URL", [](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty()) rt.throwError("TypeError", "URL constructor requires 1 argument");
        std::string raw = a[0].toString();
        std::string base = a.size() >= 2 && !a[1].isUndefined() ? a[1].toString() : "";
        auto state = std::make_shared<ParsedJsUrl>(ParseJsUrl(raw, base));
        if (!state->valid) {
          rt.throwError("TypeError", "Invalid URL: " + raw);
        }
        auto qParams = std::make_shared<QueryList>(ParseQueryParams(state->search));
        JsObject* spObj = MakeUrlSearchParamsObject(rt, qParams, [state, qParams]() {
          std::string s = SerializeQueryParams(*qParams);
          state->search = s.empty() ? "" : ("?" + s);
        });

        auto* obj = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
        obj->hostTag = "URL";
        obj->hostGetter = [state, spObj](Runtime&, const std::string& key) -> std::optional<Value> {
          if (key == "href") return Value::String(state->href());
          if (key == "protocol") return Value::String(state->protocol);
          if (key == "username") return Value::String(state->username);
          if (key == "password") return Value::String(state->password);
          if (key == "origin") return Value::String(state->origin());
          if (key == "host") return Value::String(state->host());
          if (key == "hostname") return Value::String(state->hostname);
          if (key == "port") return Value::String(state->port);
          if (key == "pathname") return Value::String(state->pathname);
          if (key == "search") return Value::String(state->search);
          if (key == "hash") return Value::String(state->hash);
          if (key == "searchParams") return Value::Object(spObj);
          return std::nullopt;
        };
        obj->hostSetter = [state, qParams](Runtime&, const std::string& key, const Value& v) -> bool {
          if (key == "pathname") {
            std::string p = v.toString();
            state->pathname = (!p.empty() && p[0] == '/') ? p : ("/" + p);
            return true;
          }
          if (key == "search") {
            std::string s = v.toString();
            state->search = s.empty() ? "" : (s[0] == '?' ? s : ("?" + s));
            *qParams = ParseQueryParams(state->search);
            return true;
          }
          if (key == "hash") {
            std::string h = v.toString();
            state->hash = h.empty() ? "" : (h[0] == '#' ? h : ("#" + h));
            return true;
          }
          if (key == "port") { state->port = v.toString(); return true; }
          if (key == "hostname") { state->hostname = ToLowerAscii(v.toString()); return true; }
          if (key == "username") { state->username = v.toString(); return true; }
          if (key == "password") { state->password = v.toString(); return true; }
          return false;
        };
        obj->defineData("toString", Value::Object(rt.newNativeFunction(
            "toString", [state](Runtime&, Value, const std::vector<Value>&) {
              return Value::String(state->href());
            })));
        return Value::Object(obj);
      });
  auto blobReg = mBlobRegistry;
  urlCtor->defineData("createObjectURL", Value::Object(mRt.newNativeFunction(
      "createObjectURL", [this, blobReg](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty() || !a[0].isObject() || !a[0].objVal ||
            a[0].objVal->hostTag != "Blob" || !a[0].objVal->hostPtr) {
          rt.throwError("TypeError", "URL.createObjectURL requires a Blob");
        }
        const auto* rec = static_cast<const BlobRecord*>(a[0].objVal->hostPtr);
        std::string origin = ParseJsUrl(mWindow.document().url).origin();
        if (origin.empty()) origin = "null";
        std::string blobUrl = "blob:" + origin + "/" + security::crypto::RandomUuidV4();
        (*blobReg)[blobUrl] = *rec;
        return Value::String(blobUrl);
      })));
  urlCtor->defineData("revokeObjectURL", Value::Object(mRt.newNativeFunction(
      "revokeObjectURL", [blobReg](Runtime&, Value, const std::vector<Value>& a) {
        if (!a.empty()) blobReg->erase(a[0].toString());
        return Value::Undefined();
      })));
  defGlobal("URL", Value::Object(urlCtor));

  // 7. TextEncoder & TextDecoder
  defGlobal("TextEncoder", Value::Object(mRt.newNativeFunction(
      "TextEncoder", [](Runtime& rt, Value, const std::vector<Value>&) {
        auto* enc = rt.newObject();
        enc->defineData("encoding", Value::String("utf-8"));
        enc->defineData("encode", Value::Object(rt.newNativeFunction(
            "encode", [](Runtime& r, Value, const std::vector<Value>& a) {
              std::string s = a.empty() ? "" : a[0].toString();
              auto* ta = r.newTypedArray(TypedArrayKind::Uint8, s.size());
              std::copy(s.begin(), s.end(), ta->rawBytes.begin());
              return Value::Object(ta);
            })));
        return Value::Object(enc);
      })));

  defGlobal("TextDecoder", Value::Object(mRt.newNativeFunction(
      "TextDecoder", [](Runtime& rt, Value, const std::vector<Value>& a) {
        std::string label = a.empty() ? "utf-8" : a[0].toString();
        const auto* enc = platform::encoding::Encoding::forLabel(label);
        if (!enc) {
          rt.throwError("RangeError", "Unsupported TextDecoder encoding: " + label);
        }
        auto* dec = rt.newObject();
        dec->defineData("encoding", Value::String(std::string(enc->name())));
        dec->defineData("decode", Value::Object(rt.newNativeFunction(
            "decode", [enc](Runtime&, Value, const std::vector<Value>& args) {
              if (args.empty() || !args[0].isObject() || !args[0].objVal) {
                return Value::String("");
              }
              JsObject* src = args[0].objVal;
              std::string raw;
              if (src->kind() == ObjectKind::TypedArray) {
                raw.assign(reinterpret_cast<const char*>(src->rawBytes.data()),
                           src->rawBytes.size());
              } else if (src->kind() == ObjectKind::Array) {
                raw.reserve(src->elements.size());
                for (const auto& el : src->elements) {
                  raw.push_back(static_cast<char>(static_cast<uint8_t>(el.toNumber())));
                }
              } else {
                return Value::String("");
              }
              auto decoded = enc->decode(raw);
              return Value::String(std::move(decoded.utf8));
            })));
        return Value::Object(dec);
      })));

  // 8. WebCrypto: crypto.randomUUID(), crypto.getRandomValues(), crypto.subtle.*
  auto extractBytes = [](const Value& v) -> std::vector<uint8_t> {
    if (v.isObject() && v.objVal) {
      if (v.objVal->kind() == ObjectKind::TypedArray) return v.objVal->rawBytes;
      if (v.objVal->kind() == ObjectKind::Array) {
        std::vector<uint8_t> out;
        out.reserve(v.objVal->elements.size());
        for (const auto& el : v.objVal->elements) {
          out.push_back(static_cast<uint8_t>(el.toUint32() & 0xFFu));
        }
        return out;
      }
    }
    std::string s = v.toString();
    return std::vector<uint8_t>(s.begin(), s.end());
  };
  auto parseHashAlg = [](Runtime& rt, const Value& v,
                         security::crypto::HashAlgorithm& out) -> bool {
    std::string nm;
    if (v.isObject() && v.objVal) {
      nm = ToUpperAscii(v.objVal->get("name", &rt, v.objVal).toString());
    } else {
      nm = ToUpperAscii(v.toString());
    }
    if (nm == "SHA-1") { out = security::crypto::HashAlgorithm::Sha1; return true; }
    if (nm == "SHA-256") { out = security::crypto::HashAlgorithm::Sha256; return true; }
    if (nm == "SHA-384") { out = security::crypto::HashAlgorithm::Sha384; return true; }
    if (nm == "SHA-512") { out = security::crypto::HashAlgorithm::Sha512; return true; }
    return false;
  };
  struct SubtleKeyData {
    std::string algName;
    security::crypto::HashAlgorithm hashAlg{security::crypto::HashAlgorithm::Sha256};
    std::vector<uint8_t> rawKey;
  };

  JsObject* subtleObj = mRt.newObject();
  subtleObj->defineData("digest", Value::Object(mRt.newNativeFunction(
      "digest", [extractBytes, parseHashAlg](Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* prom = rt.newPromise();
        if (a.size() < 2) {
          rt.rejectPromise(prom, Value::Object(rt.newError("TypeError", "subtle.digest requires 2 arguments")));
          return Value::Object(prom);
        }
        security::crypto::HashAlgorithm alg = security::crypto::HashAlgorithm::Sha256;
        if (!parseHashAlg(rt, a[0], alg)) {
          rt.rejectPromise(prom, Value::Object(rt.newError("NotSupportedError", "Unsupported digest algorithm")));
          return Value::Object(prom);
        }
        auto bytes = extractBytes(a[1]);
        auto digest = security::crypto::Digest(alg, bytes.data(), bytes.size());
        auto* outTa = rt.newTypedArray(TypedArrayKind::Uint8, digest.size());
        outTa->rawBytes = std::move(digest);
        rt.resolvePromise(prom, Value::Object(outTa));
        return Value::Object(prom);
      })));

  subtleObj->defineData("importKey", Value::Object(mRt.newNativeFunction(
      "importKey", [extractBytes, parseHashAlg](Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* prom = rt.newPromise();
        if (a.size() < 3) {
          rt.rejectPromise(prom, Value::Object(rt.newError("TypeError", "subtle.importKey requires format, keyData, algorithm")));
          return Value::Object(prom);
        }
        auto kd = std::make_shared<SubtleKeyData>();
        kd->rawKey = extractBytes(a[1]);
        if (a[2].isObject() && a[2].objVal) {
          kd->algName = ToUpperAscii(a[2].objVal->get("name", &rt, a[2].objVal).toString());
          Value hVal = a[2].objVal->get("hash", &rt, a[2].objVal);
          if (!hVal.isUndefined()) parseHashAlg(rt, hVal, kd->hashAlg);
        } else {
          kd->algName = ToUpperAscii(a[2].toString());
        }
        auto* keyObj = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
        keyObj->hostTag = "CryptoKey";
        keyObj->hostPtr = kd.get();
        keyObj->hostGetter = [kd](Runtime&, const std::string& k) -> std::optional<Value> {
          if (k == "type") return Value::String("secret");
          if (k == "extractable") return Value::Bool(true);
          return std::nullopt;
        };
        auto* algMeta = rt.newObject();
        algMeta->defineData("name", Value::String(kd->algName));
        keyObj->defineData("algorithm", Value::Object(algMeta));
        rt.resolvePromise(prom, Value::Object(keyObj));
        return Value::Object(prom);
      })));

  subtleObj->defineData("sign", Value::Object(mRt.newNativeFunction(
      "sign", [extractBytes](Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* prom = rt.newPromise();
        if (a.size() < 3 || !a[1].isObject() || !a[1].objVal ||
            a[1].objVal->hostTag != "CryptoKey" || !a[1].objVal->hostPtr) {
          rt.rejectPromise(prom, Value::Object(rt.newError("TypeError", "subtle.sign requires valid CryptoKey")));
          return Value::Object(prom);
        }
        const auto* kd = static_cast<const SubtleKeyData*>(a[1].objVal->hostPtr);
        auto data = extractBytes(a[2]);
        auto mac = security::crypto::HmacSign(kd->hashAlg, kd->rawKey, data.data(), data.size());
        auto* outTa = rt.newTypedArray(TypedArrayKind::Uint8, mac.size());
        outTa->rawBytes = std::move(mac);
        rt.resolvePromise(prom, Value::Object(outTa));
        return Value::Object(prom);
      })));

  subtleObj->defineData("verify", Value::Object(mRt.newNativeFunction(
      "verify", [extractBytes](Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* prom = rt.newPromise();
        if (a.size() < 4 || !a[1].isObject() || !a[1].objVal ||
            a[1].objVal->hostTag != "CryptoKey" || !a[1].objVal->hostPtr) {
          rt.rejectPromise(prom, Value::Object(rt.newError("TypeError", "subtle.verify requires valid CryptoKey")));
          return Value::Object(prom);
        }
        const auto* kd = static_cast<const SubtleKeyData*>(a[1].objVal->hostPtr);
        auto sig = extractBytes(a[2]);
        auto data = extractBytes(a[3]);
        std::string_view sv(reinterpret_cast<const char*>(data.data()), data.size());
        bool valid = security::crypto::HmacVerify(kd->hashAlg, kd->rawKey, sv, sig);
        rt.resolvePromise(prom, Value::Bool(valid));
        return Value::Object(prom);
      })));

  subtleObj->defineData("encrypt", Value::Object(mRt.newNativeFunction(
      "encrypt", [extractBytes](Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* prom = rt.newPromise();
        if (a.size() < 3 || !a[0].isObject() || !a[0].objVal ||
            !a[1].isObject() || !a[1].objVal ||
            a[1].objVal->hostTag != "CryptoKey" || !a[1].objVal->hostPtr) {
          rt.rejectPromise(prom, Value::Object(rt.newError("TypeError", "subtle.encrypt invalid arguments")));
          return Value::Object(prom);
        }
        const auto* kd = static_cast<const SubtleKeyData*>(a[1].objVal->hostPtr);
        std::string algName = ToUpperAscii(a[0].objVal->get("name", &rt, a[0].objVal).toString());
        auto iv = extractBytes(a[0].objVal->get("iv", &rt, a[0].objVal));
        auto pt = extractBytes(a[2]);
        if (algName == "AES-GCM") {
          std::vector<uint8_t> aad;
          Value aadV = a[0].objVal->get("additionalData", &rt, a[0].objVal);
          if (!aadV.isUndefined() && !aadV.isNull()) aad = extractBytes(aadV);
          auto enc = security::crypto::AesGcmEncrypt(kd->rawKey, iv, pt, aad, 16);
          if (!enc) {
            rt.rejectPromise(prom, Value::Object(rt.newError("OperationError", "AES-GCM encrypt failed")));
            return Value::Object(prom);
          }
          // По W3C WebCrypto AES-GCM возвращает ciphertext || 16-byte tag
          std::vector<uint8_t> combined = std::move(enc->ciphertext);
          combined.insert(combined.end(), enc->tag.begin(), enc->tag.end());
          auto* ta = rt.newTypedArray(TypedArrayKind::Uint8, combined.size());
          ta->rawBytes = std::move(combined);
          rt.resolvePromise(prom, Value::Object(ta));
          return Value::Object(prom);
        }
        if (algName == "AES-CBC") {
          auto enc = security::crypto::AesCbcEncrypt(kd->rawKey, iv, pt);
          if (!enc) {
            rt.rejectPromise(prom, Value::Object(rt.newError("OperationError", "AES-CBC encrypt failed")));
            return Value::Object(prom);
          }
          auto* ta = rt.newTypedArray(TypedArrayKind::Uint8, enc->size());
          ta->rawBytes = std::move(*enc);
          rt.resolvePromise(prom, Value::Object(ta));
          return Value::Object(prom);
        }
        rt.rejectPromise(prom, Value::Object(rt.newError("NotSupportedError", "Unsupported cipher: " + algName)));
        return Value::Object(prom);
      })));

  subtleObj->defineData("decrypt", Value::Object(mRt.newNativeFunction(
      "decrypt", [extractBytes](Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* prom = rt.newPromise();
        if (a.size() < 3 || !a[0].isObject() || !a[0].objVal ||
            !a[1].isObject() || !a[1].objVal ||
            a[1].objVal->hostTag != "CryptoKey" || !a[1].objVal->hostPtr) {
          rt.rejectPromise(prom, Value::Object(rt.newError("TypeError", "subtle.decrypt invalid arguments")));
          return Value::Object(prom);
        }
        const auto* kd = static_cast<const SubtleKeyData*>(a[1].objVal->hostPtr);
        std::string algName = ToUpperAscii(a[0].objVal->get("name", &rt, a[0].objVal).toString());
        auto iv = extractBytes(a[0].objVal->get("iv", &rt, a[0].objVal));
        auto ctFull = extractBytes(a[2]);
        if (algName == "AES-GCM") {
          if (ctFull.size() < 16) {
            rt.rejectPromise(prom, Value::Object(rt.newError("OperationError", "AES-GCM ciphertext shorter than tag")));
            return Value::Object(prom);
          }
          std::vector<uint8_t> aad;
          Value aadV = a[0].objVal->get("additionalData", &rt, a[0].objVal);
          if (!aadV.isUndefined() && !aadV.isNull()) aad = extractBytes(aadV);
          std::vector<uint8_t> ct(ctFull.begin(), ctFull.end() - 16);
          std::vector<uint8_t> tag(ctFull.end() - 16, ctFull.end());
          auto dec = security::crypto::AesGcmDecrypt(kd->rawKey, iv, ct, tag, aad);
          if (!dec) {
            rt.rejectPromise(prom, Value::Object(rt.newError("OperationError", "AES-GCM authentication failed")));
            return Value::Object(prom);
          }
          auto* ta = rt.newTypedArray(TypedArrayKind::Uint8, dec->size());
          ta->rawBytes = std::move(*dec);
          rt.resolvePromise(prom, Value::Object(ta));
          return Value::Object(prom);
        }
        if (algName == "AES-CBC") {
          auto dec = security::crypto::AesCbcDecrypt(kd->rawKey, iv, ctFull);
          if (!dec) {
            rt.rejectPromise(prom, Value::Object(rt.newError("OperationError", "AES-CBC decrypt failed")));
            return Value::Object(prom);
          }
          auto* ta = rt.newTypedArray(TypedArrayKind::Uint8, dec->size());
          ta->rawBytes = std::move(*dec);
          rt.resolvePromise(prom, Value::Object(ta));
          return Value::Object(prom);
        }
        rt.rejectPromise(prom, Value::Object(rt.newError("NotSupportedError", "Unsupported cipher: " + algName)));
        return Value::Object(prom);
      })));

  subtleObj->defineData("deriveBits", Value::Object(mRt.newNativeFunction(
      "deriveBits", [extractBytes, parseHashAlg](Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* prom = rt.newPromise();
        if (a.size() < 3 || !a[0].isObject() || !a[0].objVal ||
            !a[1].isObject() || !a[1].objVal ||
            a[1].objVal->hostTag != "CryptoKey" || !a[1].objVal->hostPtr) {
          rt.rejectPromise(prom, Value::Object(rt.newError("TypeError", "subtle.deriveBits invalid arguments")));
          return Value::Object(prom);
        }
        const auto* kd = static_cast<const SubtleKeyData*>(a[1].objVal->hostPtr);
        std::string algName = ToUpperAscii(a[0].objVal->get("name", &rt, a[0].objVal).toString());
        size_t outBytes = static_cast<size_t>(std::max(1, a[2].toInt32() / 8));
        security::crypto::HashAlgorithm hashAlg = security::crypto::HashAlgorithm::Sha256;
        Value hVal = a[0].objVal->get("hash", &rt, a[0].objVal);
        if (!hVal.isUndefined()) parseHashAlg(rt, hVal, hashAlg);
        auto salt = extractBytes(a[0].objVal->get("salt", &rt, a[0].objVal));
        if (algName == "PBKDF2") {
          uint32_t iters = std::max(1u, a[0].objVal->get("iterations", &rt, a[0].objVal).toUint32());
          std::string_view pwd(reinterpret_cast<const char*>(kd->rawKey.data()), kd->rawKey.size());
          auto derived = security::crypto::DerivePbkdf2(hashAlg, pwd, salt, iters, outBytes);
          if (!derived) {
            rt.rejectPromise(prom, Value::Object(rt.newError("OperationError", "PBKDF2 failed")));
            return Value::Object(prom);
          }
          auto* ta = rt.newTypedArray(TypedArrayKind::Uint8, derived->size());
          ta->rawBytes = std::move(*derived);
          rt.resolvePromise(prom, Value::Object(ta));
          return Value::Object(prom);
        }
        if (algName == "HKDF") {
          auto info = extractBytes(a[0].objVal->get("info", &rt, a[0].objVal));
          auto derived = security::crypto::DeriveHkdf(hashAlg, kd->rawKey, salt, info, outBytes);
          if (!derived) {
            rt.rejectPromise(prom, Value::Object(rt.newError("OperationError", "HKDF failed")));
            return Value::Object(prom);
          }
          auto* ta = rt.newTypedArray(TypedArrayKind::Uint8, derived->size());
          ta->rawBytes = std::move(*derived);
          rt.resolvePromise(prom, Value::Object(ta));
          return Value::Object(prom);
        }
        rt.rejectPromise(prom, Value::Object(rt.newError("NotSupportedError", "Unsupported KDF: " + algName)));
        return Value::Object(prom);
      })));

  JsObject* cryptoObj = mRt.newObject();
  cryptoObj->defineData("subtle", Value::Object(subtleObj));
  cryptoObj->defineData("randomUUID", Value::Object(mRt.newNativeFunction(
      "randomUUID", [](Runtime&, Value, const std::vector<Value>&) {
        return Value::String(security::crypto::RandomUuidV4());
      })));
  cryptoObj->defineData("getRandomValues", Value::Object(mRt.newNativeFunction(
      "getRandomValues", [](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty() || !a[0].isObject() || !a[0].objVal ||
            a[0].objVal->kind() != ObjectKind::TypedArray) {
          rt.throwError("TypeError", "getRandomValues requires a TypedArray");
        }
        auto* ta = a[0].objVal;
        if (ta->rawBytes.size() > 65536) {
          rt.throwError("QuotaExceededError", "getRandomValues max 65536 bytes");
        }
        security::crypto::FillRandomBytes(ta->rawBytes.data(), ta->rawBytes.size());
        return a[0];
      })));
  defGlobal("crypto", Value::Object(cryptoObj));

  // 9. AbortController & AbortSignal
  defGlobal("AbortController", Value::Object(mRt.newNativeFunction(
      "AbortController", [](Runtime& rt, Value, const std::vector<Value>&) {
        auto aborted = std::make_shared<bool>(false);
        auto reason = std::make_shared<Value>(Value::Undefined());
        auto listeners = std::make_shared<std::vector<Value>>();

        auto* signal = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
        signal->hostTag = "AbortSignal";
        signal->hostGetter = [aborted, reason](Runtime&, const std::string& k) -> std::optional<Value> {
          if (k == "aborted") return Value::Bool(*aborted);
          if (k == "reason") return *reason;
          return std::nullopt;
        };
        signal->defineData("addEventListener", Value::Object(rt.newNativeFunction(
            "addEventListener", [listeners](Runtime&, Value, const std::vector<Value>& a) {
              if (a.size() >= 2 && a[0].toString() == "abort" && a[1].isCallable()) {
                listeners->push_back(a[1]);
              }
              return Value::Undefined();
            })));

        auto* ctrl = rt.newObject();
        ctrl->defineData("signal", Value::Object(signal));
        ctrl->defineData("abort", Value::Object(rt.newNativeFunction(
            "abort", [aborted, reason, listeners, signal](Runtime& r, Value, const std::vector<Value>& a) {
              if (*aborted) return Value::Undefined();
              *aborted = true;
              *reason = a.empty() ? Value::Object(r.newError("AbortError", "The operation was aborted")) : a[0];
              auto* ev = r.newObject();
              ev->defineData("type", Value::String("abort"));
              ev->defineData("target", Value::Object(signal));
              for (const auto& fn : *listeners) {
                r.call(fn, Value::Object(signal), {Value::Object(ev)});
              }
              return Value::Undefined();
            })));
        return Value::Object(ctrl);
      })));

  // 10. fetch(url, init?) -> Promise<Response>
  defGlobal("fetch", Value::Object(mRt.newNativeFunction(
      "fetch", [this](Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* prom = rt.newPromise();
        if (a.empty()) {
          rt.rejectPromise(prom, Value::Object(rt.newError("TypeError", "fetch requires a URL")));
          return Value::Object(prom);
        }

        FetchRequest req;
        req.url = a[0].toString();
        if (a.size() >= 2 && a[1].isObject() && a[1].objVal) {
          JsObject* init = a[1].objVal;
          Value sig = init->get("signal", &rt, init);
          if (sig.isObject() && sig.objVal &&
              sig.objVal->get("aborted", &rt, sig.objVal).toBoolean()) {
            rt.rejectPromise(prom, Value::Object(rt.newError("AbortError", "Fetch aborted")));
            return Value::Object(prom);
          }
          Value m = init->get("method", &rt, init);
          if (!m.isUndefined()) req.method = ToUpperAscii(m.toString());
          Value b = init->get("body", &rt, init);
          if (!b.isUndefined() && !b.isNull()) req.body = b.toString();
          Value h = init->get("headers", &rt, init);
          if (h.isObject() && h.objVal) {
            for (const auto& k : h.objVal->ownEnumerableKeys()) {
              req.headers.emplace_back(k, h.objVal->get(k, &rt, h.objVal).toString());
            }
          }
        }

        FetchResponse resp;
        if (auto swResp = TryServiceWorkerFetch(req)) {
          resp = std::move(*swResp);
        } else if (req.url.rfind("blob:", 0) == 0) {
          auto bit = mBlobRegistry->find(req.url);
          if (bit != mBlobRegistry->end()) {
            resp.ok = true;
            resp.status = 200;
            resp.statusText = "OK";
            resp.url = req.url;
            resp.body.assign(reinterpret_cast<const char*>(bit->second.bytes.data()),
                             bit->second.bytes.size());
            if (!bit->second.type.empty()) {
              resp.headers.emplace_back("content-type", bit->second.type);
            }
          } else {
            resp.ok = false;
            resp.error = "Blob URL not found or revoked";
          }
        } else if (mFetchHandler) {
          resp = mFetchHandler(req);
        } else if (req.url.rfind("data:", 0) == 0) {
          network::url::DataUrlResult parsed;
          resp.ok = network::url::ParseDataUrl(req.url, parsed);
          resp.status = resp.ok ? 200 : 400;
          resp.statusText = resp.ok ? "OK" : "Bad Request";
          resp.url = req.url;
          if (resp.ok) {
            resp.body.assign(reinterpret_cast<const char*>(parsed.payload.data()),
                             parsed.payload.size());
            if (!parsed.mediaType.empty()) {
              resp.headers.emplace_back("content-type", parsed.mediaType);
            }
          }
        } else {
          resp.ok = false;
          resp.error = "Network fetch handler is not attached";
        }

        if (!resp.ok && resp.status == 0) {
          rt.rejectPromise(prom, Value::Object(rt.newError(
              "TypeError", resp.error.empty() ? "Failed to fetch" : resp.error)));
          return Value::Object(prom);
        }

        auto bodyStr = std::make_shared<std::string>(std::move(resp.body));
        auto respHdrs = std::make_shared<HeaderMap>(std::move(resp.headers));

        JsObject* respObj = rt.newObject();
        bool isHttpOk = (resp.status >= 200 && resp.status <= 299);
        respObj->defineData("ok", Value::Bool(isHttpOk));
        respObj->defineData("status", Value::Number(resp.status));
        respObj->defineData("statusText", Value::String(resp.statusText.empty() ? (isHttpOk ? "OK" : "") : resp.statusText));
        respObj->defineData("url", Value::String(resp.url.empty() ? req.url : resp.url));
        respObj->defineData("headers", Value::Object(MakeHeadersObject(rt, respHdrs)));
        respObj->defineData("text", Value::Object(rt.newNativeFunction(
            "text", [bodyStr](Runtime& r, Value, const std::vector<Value>&) {
              JsObject* p = r.newPromise();
              r.resolvePromise(p, Value::String(*bodyStr));
              return Value::Object(p);
            })));
        respObj->defineData("json", Value::Object(rt.newNativeFunction(
            "json", [bodyStr](Runtime& r, Value, const std::vector<Value>&) {
              JsObject* p = r.newPromise();
              try {
                Value parsed = JsonParse(r, *bodyStr);
                r.resolvePromise(p, parsed);
              } catch (const std::exception& e) {
                r.rejectPromise(p, Value::Object(r.newError("SyntaxError", e.what())));
              }
              return Value::Object(p);
            })));
        respObj->defineData("arrayBuffer", Value::Object(rt.newNativeFunction(
            "arrayBuffer", [bodyStr](Runtime& r, Value, const std::vector<Value>&) {
              JsObject* p = r.newPromise();
              auto* ta = r.newTypedArray(TypedArrayKind::Uint8, bodyStr->size());
              std::copy(bodyStr->begin(), bodyStr->end(), ta->rawBytes.begin());
              r.resolvePromise(p, Value::Object(ta));
              return Value::Object(p);
            })));

        rt.resolvePromise(prom, Value::Object(respObj));
        return Value::Object(prom);
      })));

  // 11. getComputedStyle(element) -> прокси живых стилей Stylo
  defGlobal("getComputedStyle", Value::Object(mRt.newNativeFunction(
      "getComputedStyle", [](Runtime& rt, Value, const std::vector<Value>& a) {
        auto* proxy = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
        proxy->hostTag = "CSSStyleDeclaration";
        dom::Element* el = nullptr;
        if (!a.empty() && a[0].isObject() && a[0].objVal &&
            a[0].objVal->kind() == ObjectKind::Host &&
            a[0].objVal->hostTag == "Element") {
          el = static_cast<dom::Element*>(a[0].objVal->hostPtr);
        }

        auto getProp = [el](const std::string& rawKey) -> std::string {
          if (!el) return "";
          const auto& s = el->computedStyle;
          std::string k = ToLowerAscii(rawKey);
          if (k == "display") return DisplayToCss(s.display);
          if (k == "position") return PositionToCss(s.position);
          if (k == "color") return s.color.to_hex();
          if (k == "backgroundcolor" || k == "background-color") return s.background_color.to_hex();
          if (k == "fontsize" || k == "font-size") return FormatPx(s.font_size);
          if (k == "fontweight" || k == "font-weight") {
            return std::to_string(static_cast<int>(s.font_weight));
          }
          if (k == "opacity") {
            std::ostringstream oss;
            oss << s.opacity;
            return oss.str();
          }
          if (k == "visibility") {
            return s.visibility == style::values::specified::Visibility::Hidden
                       ? "hidden"
                       : "visible";
          }
          if (k == "zindex" || k == "z-index") {
            return s.z_index ? std::to_string(*s.z_index) : "auto";
          }
          if (k == "width") {
            return s.width.is_auto ? "auto" : FormatPx(s.width.resolve(0.0f));
          }
          if (k == "height") {
            return s.height.is_auto ? "auto" : FormatPx(s.height.resolve(0.0f));
          }
          return el->getInlineStyle(rawKey);
        };

        proxy->hostGetter = [getProp](Runtime&, const std::string& k) -> std::optional<Value> {
          if (k == "getPropertyValue") return std::nullopt;
          return Value::String(getProp(k));
        };
        proxy->defineData("getPropertyValue", Value::Object(rt.newNativeFunction(
            "getPropertyValue", [getProp](Runtime&, Value, const std::vector<Value>& args) {
              return Value::String(args.empty() ? "" : getProp(args[0].toString()));
            })));
        return Value::Object(proxy);
      })));

  // 12. navigator
  JsObject* navObj = mRt.newObject();
  navObj->defineData("userAgent", Value::String(
      "Mozilla/5.0 (X11; Linux x86_64; rv:130.0) Gecko/20100101 Firefox/130.0"));
  navObj->defineData("appName", Value::String("Netscape"));
  navObj->defineData("product", Value::String("Gecko"));
  navObj->defineData("language", Value::String("en-US"));
  navObj->defineData("languages", Value::Object(mRt.newArray({Value::String("en-US"), Value::String("en")})));
  navObj->defineData("cookieEnabled", Value::Bool(true));
  navObj->defineData("onLine", Value::Bool(true));
  navObj->defineData("hardwareConcurrency", Value::Number(
      static_cast<double>(std::max(1u, std::thread::hardware_concurrency()))));

  // navigator.permissions.query({ name }) (W3C Permissions API)
  JsObject* permsObj = mRt.newObject();
  permsObj->defineData("query", Value::Object(mRt.newNativeFunction(
      "query", [this](Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* prom = rt.newPromise();
        if (a.empty() || !a[0].isObject() || !a[0].objVal) {
          rt.rejectPromise(prom, Value::Object(rt.newError("TypeError", "permissions.query requires descriptor object")));
          return Value::Object(prom);
        }
        std::string permName = a[0].objVal->get("name", &rt, a[0].objVal).toString();
        std::string origin = ParseJsUrl(mWindow.document().url).origin();
        std::string state = "prompt";
        if (mPermissionQuery) {
          state = mPermissionQuery(origin, permName);
        }
        auto* status = rt.newObject();
        status->defineData("name", Value::String(permName));
        status->defineData("state", Value::String(state));
        rt.resolvePromise(prom, Value::Object(status));
        return Value::Object(prom);
      })));
  navObj->defineData("permissions", Value::Object(permsObj));

  // navigator.clipboard (W3C Clipboard API)
  JsObject* clipObj = mRt.newObject();
  clipObj->defineData("writeText", Value::Object(mRt.newNativeFunction(
      "writeText", [this](Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* prom = rt.newPromise();
        std::string origin = ParseJsUrl(mWindow.document().url).origin();
        if (mPermissionQuery && mPermissionQuery(origin, "clipboard-write") == "denied") {
          rt.rejectPromise(prom, Value::Object(rt.newError("NotAllowedError", "Clipboard write denied")));
          return Value::Object(prom);
        }
        *mClipboardText = a.empty() ? "" : a[0].toString();
        rt.resolvePromise(prom, Value::Undefined());
        return Value::Object(prom);
      })));
  clipObj->defineData("readText", Value::Object(mRt.newNativeFunction(
      "readText", [this](Runtime& rt, Value, const std::vector<Value>&) {
        JsObject* prom = rt.newPromise();
        std::string origin = ParseJsUrl(mWindow.document().url).origin();
        if (mPermissionQuery && mPermissionQuery(origin, "clipboard-read") == "denied") {
          rt.rejectPromise(prom, Value::Object(rt.newError("NotAllowedError", "Clipboard read denied")));
          return Value::Object(prom);
        }
        rt.resolvePromise(prom, Value::String(*mClipboardText));
        return Value::Object(prom);
      })));
  navObj->defineData("clipboard", Value::Object(clipObj));
  defGlobal("navigator", Value::Object(navObj));

  // 13. location (живое отражение mWindow.document().url)
  auto* locObj = mRt.heap().allocate<JsObject>(ObjectKind::Host, mRt.objectProto());
  locObj->hostTag = "Location";
  locObj->hostGetter = [this](Runtime&, const std::string& k) -> std::optional<Value> {
    ParsedJsUrl u = ParseJsUrl(mWindow.document().url);
    if (k == "href") return Value::String(mWindow.document().url);
    if (k == "protocol") return Value::String(u.protocol);
    if (k == "origin") return Value::String(u.origin());
    if (k == "host") return Value::String(u.host());
    if (k == "hostname") return Value::String(u.hostname);
    if (k == "port") return Value::String(u.port);
    if (k == "pathname") return Value::String(u.pathname);
    if (k == "search") return Value::String(u.search);
    if (k == "hash") return Value::String(u.hash);
    return std::nullopt;
  };
  locObj->defineData("toString", Value::Object(mRt.newNativeFunction(
      "toString", [this](Runtime&, Value, const std::vector<Value>&) {
        return Value::String(mWindow.document().url);
      })));
  defGlobal("location", Value::Object(locObj));

  // 14. WebAssembly (validate, compile, Module, Instance, instantiate с JS-импортами и Memory)
  auto extractWasmBytes = [](const Value& v) -> std::vector<uint8_t> {
    if (v.isObject() && v.objVal) {
      if (v.objVal->kind() == ObjectKind::TypedArray) return v.objVal->rawBytes;
      if (v.objVal->kind() == ObjectKind::Array) {
        std::vector<uint8_t> out;
        out.reserve(v.objVal->elements.size());
        for (const auto& el : v.objVal->elements) {
          out.push_back(static_cast<uint8_t>(el.toNumber()));
        }
        return out;
      }
    }
    return {};
  };

  auto wasmValToJs = [](const wasm::Value& rv) -> Value {
    switch (rv.type) {
      case wasm::ValType::I32: return Value::Number(static_cast<double>(rv.v.i32));
      case wasm::ValType::I64: return Value::Number(static_cast<double>(rv.v.i64));
      case wasm::ValType::F32: return Value::Number(static_cast<double>(rv.v.f32));
      case wasm::ValType::F64: return Value::Number(rv.v.f64);
      default: return Value::Undefined();
    }
  };

  auto jsToWasmVal = [](const Value& v, wasm::ValType t) -> wasm::Value {
    switch (t) {
      case wasm::ValType::I32: return wasm::Value::I32(v.toInt32());
      case wasm::ValType::I64: return wasm::Value::I64(static_cast<int64_t>(v.toNumber()));
      case wasm::ValType::F32: return wasm::Value::F32(static_cast<float>(v.toNumber()));
      case wasm::ValType::F64: return wasm::Value::F64(v.toNumber());
      default: return wasm::Value::I32(v.toInt32());
    }
  };

  auto buildWasmImportObject = [wasmValToJs, jsToWasmVal](
                                   Runtime& rt, const wasm::Module& mod,
                                   const Value& jsImportObj) -> wasm::ImportObject {
    wasm::ImportObject impObj;
    if (!jsImportObj.isObject() || !jsImportObj.objVal) return impObj;
    for (const auto& imp : mod.imports) {
      if (imp.kind != wasm::ExternalKind::Func) continue;
      Value modVal = jsImportObj.objVal->get(imp.module, &rt, jsImportObj.objVal);
      if (!modVal.isObject() || !modVal.objVal) continue;
      Value fnVal = modVal.objVal->get(imp.name, &rt, modVal.objVal);
      if (!fnVal.isCallable()) continue;

      wasm::FuncType sig;
      if (imp.typeIndex < mod.types.size()) sig = mod.types[imp.typeIndex];
      impObj[imp.module][imp.name] =
          [&rt, fnVal, sig, wasmValToJs, jsToWasmVal](
              const std::vector<wasm::Value>& wArgs) -> wasm::ExecResult {
        wasm::ExecResult er;
        std::vector<Value> jArgs;
        jArgs.reserve(wArgs.size());
        for (const auto& wa : wArgs) jArgs.push_back(wasmValToJs(wa));
        try {
          Value ret = rt.call(fnVal, Value::Undefined(), jArgs);
          if (!sig.results.empty()) {
            er.results.push_back(jsToWasmVal(ret, sig.results[0]));
          }
          er.ok = true;
        } catch (const JsException& ex) {
          er.ok = false;
          er.trapMessage = ex.thrown.toString();
        }
        return er;
      };
    }
    return impObj;
  };

  auto wrapWasmInstance = [wasmValToJs, jsToWasmVal](
                              Runtime& rt, const std::shared_ptr<wasm::Module>& mod,
                              const std::shared_ptr<wasm::Instance>& inst) -> JsObject* {
    JsObject* exportsObj = rt.newObject();
    uint32_t importedCnt = mod->importedFuncCount();
    for (const auto& exp : mod->exports) {
      if (exp.kind == wasm::ExternalKind::Func) {
        std::string fnName = exp.name;
        wasm::FuncType sig;
        if (exp.index < importedCnt) {
          uint32_t fi = 0;
          for (const auto& imp : mod->imports) {
            if (imp.kind == wasm::ExternalKind::Func) {
              if (fi == exp.index && imp.typeIndex < mod->types.size()) {
                sig = mod->types[imp.typeIndex];
              }
              ++fi;
            }
          }
        } else {
          uint32_t localIdx = exp.index - importedCnt;
          if (localIdx < mod->funcTypeIndices.size()) {
            uint32_t ti = mod->funcTypeIndices[localIdx];
            if (ti < mod->types.size()) sig = mod->types[ti];
          }
        }
        exportsObj->defineData(
            fnName,
            Value::Object(rt.newNativeFunction(
                fnName, [inst, fnName, sig, wasmValToJs, jsToWasmVal](
                            Runtime& r, Value, const std::vector<Value>& callArgs) {
                  std::vector<wasm::Value> wArgs;
                  wArgs.reserve(callArgs.size());
                  for (size_t i = 0; i < callArgs.size(); ++i) {
                    wasm::ValType vt = (i < sig.params.size()) ? sig.params[i]
                                                               : wasm::ValType::I32;
                    wArgs.push_back(jsToWasmVal(callArgs[i], vt));
                  }
                  auto res = inst->callExport(fnName, wArgs);
                  if (!res.ok) {
                    r.throwError("RuntimeError", res.trapMessage);
                  }
                  if (res.results.empty()) return Value::Undefined();
                  return wasmValToJs(res.results[0]);
                })));
      } else if (exp.kind == wasm::ExternalKind::Memory) {
        auto* memObj = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
        memObj->hostTag = "WebAssemblyMemory";
        memObj->hostGetter = [inst](Runtime& r, const std::string& k) -> std::optional<Value> {
          if (k == "buffer") {
            auto* ta = r.newTypedArray(TypedArrayKind::Uint8, inst->memory().size());
            ta->rawBytes = inst->memory();
            return Value::Object(ta);
          }
          if (k == "byteLength") {
            return Value::Number(static_cast<double>(inst->memory().size()));
          }
          return std::nullopt;
        };
        exportsObj->defineData(exp.name, Value::Object(memObj));
      } else if (exp.kind == wasm::ExternalKind::Global) {
        if (auto gv = inst->getExportedGlobal(exp.name)) {
          auto* gObj = rt.newObject();
          gObj->defineData("value", wasmValToJs(*gv));
          exportsObj->defineData(exp.name, Value::Object(gObj));
        }
      }
    }
    JsObject* instObj = rt.newObject();
    instObj->defineData("exports", Value::Object(exportsObj));
    return instObj;
  };

  auto wrapWasmModule = [](Runtime& rt, std::shared_ptr<wasm::Module> mod) -> JsObject* {
    auto* modObj = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
    modObj->hostTag = "WebAssemblyModule";
    modObj->hostPtr = mod.get();
    modObj->hostGetter = [mod](Runtime&, const std::string&) -> std::optional<Value> {
      return std::nullopt;
    };
    return modObj;
  };

  JsObject* wasmObj = mRt.newObject();
  wasmObj->defineData("validate", Value::Object(mRt.newNativeFunction(
      "validate", [extractWasmBytes](Runtime&, Value, const std::vector<Value>& a) {
        if (a.empty()) return Value::Bool(false);
        auto bytes = extractWasmBytes(a[0]);
        return Value::Bool(wasm::ValidateModule(bytes));
      })));
  wasmObj->defineData("Module", Value::Object(mRt.newNativeFunction(
      "Module", [extractWasmBytes, wrapWasmModule](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty()) rt.throwError("TypeError", "WebAssembly.Module requires bytes");
        auto dec = wasm::DecodeModule(extractWasmBytes(a[0]));
        if (!dec.ok) rt.throwError("CompileError", dec.error);
        return Value::Object(wrapWasmModule(rt, dec.module));
      })));
  wasmObj->defineData("compile", Value::Object(mRt.newNativeFunction(
      "compile", [extractWasmBytes, wrapWasmModule](Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* prom = rt.newPromise();
        if (a.empty()) {
          rt.rejectPromise(prom, Value::Object(rt.newError("TypeError", "WebAssembly.compile requires bytes")));
          return Value::Object(prom);
        }
        auto dec = wasm::DecodeModule(extractWasmBytes(a[0]));
        if (!dec.ok) {
          rt.rejectPromise(prom, Value::Object(rt.newError("CompileError", dec.error)));
          return Value::Object(prom);
        }
        rt.resolvePromise(prom, Value::Object(wrapWasmModule(rt, dec.module)));
        return Value::Object(prom);
      })));
  wasmObj->defineData("instantiate", Value::Object(mRt.newNativeFunction(
      "instantiate", [extractWasmBytes, buildWasmImportObject, wrapWasmInstance, wrapWasmModule](
                         Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* prom = rt.newPromise();
        if (a.empty()) {
          rt.rejectPromise(prom, Value::Object(rt.newError("TypeError", "WebAssembly.instantiate requires bytes")));
          return Value::Object(prom);
        }
        auto bytes = extractWasmBytes(a[0]);
        auto dec = wasm::DecodeModule(bytes);
        if (!dec.ok) {
          rt.rejectPromise(prom, Value::Object(rt.newError("CompileError", dec.error)));
          return Value::Object(prom);
        }
        wasm::ImportObject impObj;
        if (a.size() >= 2 && a[1].isObject()) {
          impObj = buildWasmImportObject(rt, *dec.module, a[1]);
        }
        auto [inst, err] = wasm::Instance::Instantiate(dec.module, std::move(impObj));
        if (!inst) {
          rt.rejectPromise(prom, Value::Object(rt.newError("LinkError", err)));
          return Value::Object(prom);
        }

        JsObject* instObj = wrapWasmInstance(rt, dec.module, inst);
        JsObject* modObj = wrapWasmModule(rt, dec.module);
        JsObject* resObj = rt.newObject();
        resObj->defineData("module", Value::Object(modObj));
        resObj->defineData("instance", Value::Object(instObj));
        rt.resolvePromise(prom, Value::Object(resObj));
        return Value::Object(prom);
      })));
  defGlobal("WebAssembly", Value::Object(wasmObj));

  // 15. CustomEvent(type, { detail, bubbles, cancelable })
  defGlobal("CustomEvent", Value::Object(mRt.newNativeFunction(
      "CustomEvent", [](Runtime& rt, Value, const std::vector<Value>& a) {
        std::string type = a.empty() ? "" : a[0].toString();
        bool bubbles = false;
        bool cancelable = false;
        Value detail = Value::Null();
        if (a.size() >= 2 && a[1].isObject() && a[1].objVal) {
          bubbles = a[1].objVal->get("bubbles", &rt, a[1].objVal).toBoolean();
          cancelable = a[1].objVal->get("cancelable", &rt, a[1].objVal).toBoolean();
          Value d = a[1].objVal->get("detail", &rt, a[1].objVal);
          if (!d.isUndefined()) detail = d;
        }
        auto* obj = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
        obj->hostTag = "OwnedEvent";
        obj->defineData("type", Value::String(type));
        obj->defineData("bubbles", Value::Bool(bubbles));
        obj->defineData("cancelable", Value::Bool(cancelable));
        obj->defineData("defaultPrevented", Value::Bool(false));
        obj->defineData("detail", detail);
        return Value::Object(obj);
      })));

  // 16. DOMParser (new DOMParser().parseFromString(html, "text/html"))
  defGlobal("DOMParser", Value::Object(mRt.newNativeFunction(
      "DOMParser", [this](Runtime& rt, Value, const std::vector<Value>&) {
        auto* parser = rt.newObject();
        parser->defineData("parseFromString", Value::Object(rt.newNativeFunction(
            "parseFromString", [this](Runtime& r, Value, const std::vector<Value>& args) {
              std::string html = args.empty() ? "" : args[0].toString();
              auto parsedDoc = std::shared_ptr<dom::Document>(
                  dom::ParseHtmlDocument(html, "about:blank"));
              auto* dObj = r.heap().allocate<JsObject>(ObjectKind::Host, r.objectProto());
              dObj->hostPtr = parsedDoc.get();
              dObj->hostTag = "ParsedDocument";
              dObj->hostGetter = [this, parsedDoc](Runtime&, const std::string& k) -> std::optional<Value> {
                if (k == "title") return Value::String(parsedDoc->title());
                if (k == "body") return Value::Object(wrapElement(parsedDoc->body()));
                if (k == "documentElement") return Value::Object(wrapElement(parsedDoc->documentElement()));
                return std::nullopt;
              };
              dObj->defineData("querySelector", Value::Object(r.newNativeFunction(
                  "querySelector", [this, parsedDoc](Runtime&, Value, const std::vector<Value>& qa) {
                    if (qa.empty()) return Value::Null();
                    return Value::Object(wrapElement(parsedDoc->querySelector(qa[0].toString())));
                  })));
              dObj->defineData("querySelectorAll", Value::Object(r.newNativeFunction(
                  "querySelectorAll", [this, parsedDoc](Runtime& rt2, Value, const std::vector<Value>& qa) {
                    std::vector<Value> list;
                    if (!qa.empty()) {
                      for (auto* el : parsedDoc->querySelectorAll(qa[0].toString())) {
                        list.push_back(Value::Object(wrapElement(el)));
                      }
                    }
                    return Value::Object(rt2.newArray(std::move(list)));
                  })));
              dObj->defineData("getElementById", Value::Object(r.newNativeFunction(
                  "getElementById", [this, parsedDoc](Runtime&, Value, const std::vector<Value>& qa) {
                    if (qa.empty()) return Value::Null();
                    return Value::Object(wrapElement(parsedDoc->getElementById(qa[0].toString())));
                  })));
              return Value::Object(dObj);
            })));
        return Value::Object(parser);
      })));

  // 17. XMLHttpRequest (поверх подключённого FetchHandler / data: URI)
  defGlobal("XMLHttpRequest", Value::Object(mRt.newNativeFunction(
      "XMLHttpRequest", [this](Runtime& rt, Value, const std::vector<Value>&) {
        struct XhrState {
          std::string method{"GET"};
          std::string url;
          std::vector<std::pair<std::string, std::string>> reqHeaders;
          std::vector<std::pair<std::string, std::string>> respHeaders;
          int readyState{0};
          uint16_t status{0};
          std::string statusText;
          std::string responseText;
        };
        auto st = std::make_shared<XhrState>();
        auto* xhr = rt.newObject();
        xhr->defineData("readyState", Value::Number(0));
        xhr->defineData("status", Value::Number(0));
        xhr->defineData("statusText", Value::String(""));
        xhr->defineData("responseText", Value::String(""));
        xhr->defineData("onload", Value::Null());
        xhr->defineData("onerror", Value::Null());
        xhr->defineData("onreadystatechange", Value::Null());

        xhr->defineData("open", Value::Object(rt.newNativeFunction(
            "open", [st, xhr](Runtime&, Value, const std::vector<Value>& a) {
              if (a.size() >= 2) {
                st->method = ToUpperAscii(a[0].toString());
                st->url = a[1].toString();
                st->readyState = 1;
                xhr->set("readyState", Value::Number(1));
              }
              return Value::Undefined();
            })));
        xhr->defineData("setRequestHeader", Value::Object(rt.newNativeFunction(
            "setRequestHeader", [st](Runtime&, Value, const std::vector<Value>& a) {
              if (a.size() >= 2) {
                st->reqHeaders.emplace_back(a[0].toString(), a[1].toString());
              }
              return Value::Undefined();
            })));
        xhr->defineData("getResponseHeader", Value::Object(rt.newNativeFunction(
            "getResponseHeader", [st](Runtime&, Value, const std::vector<Value>& a) {
              if (a.empty()) return Value::Null();
              std::string k = ToLowerAscii(a[0].toString());
              for (const auto& [hk, hv] : st->respHeaders) {
                if (ToLowerAscii(hk) == k) return Value::String(hv);
              }
              return Value::Null();
            })));
        xhr->defineData("send", Value::Object(rt.newNativeFunction(
            "send", [this, st, xhr](Runtime& r, Value, const std::vector<Value>& a) {
              FetchRequest req;
              req.method = st->method;
              req.url = st->url;
              req.headers = st->reqHeaders;
              if (!a.empty() && !a[0].isUndefined() && !a[0].isNull()) {
                req.body = a[0].toString();
              }
              FetchResponse resp;
              if (mFetchHandler) {
                resp = mFetchHandler(req);
              } else if (req.url.rfind("data:", 0) == 0) {
                network::url::DataUrlResult parsed;
                resp.ok = network::url::ParseDataUrl(req.url, parsed);
                resp.status = resp.ok ? 200 : 400;
                resp.statusText = resp.ok ? "OK" : "Bad Request";
                if (resp.ok) {
                  resp.body.assign(reinterpret_cast<const char*>(parsed.payload.data()),
                                   parsed.payload.size());
                  if (!parsed.mediaType.empty()) {
                    resp.headers.emplace_back("content-type", parsed.mediaType);
                  }
                }
              }
              st->readyState = 4;
              st->status = resp.status;
              st->statusText = resp.statusText;
              st->responseText = resp.body;
              st->respHeaders = resp.headers;

              xhr->set("readyState", Value::Number(4));
              xhr->set("status", Value::Number(st->status));
              xhr->set("statusText", Value::String(st->statusText));
              xhr->set("responseText", Value::String(st->responseText));

              Value onRsc = xhr->get("onreadystatechange", &r, xhr);
              if (onRsc.isCallable()) r.call(onRsc, Value::Object(xhr), {});
              if (resp.status > 0) {
                Value onLoad = xhr->get("onload", &r, xhr);
                if (onLoad.isCallable()) r.call(onLoad, Value::Object(xhr), {});
              } else {
                Value onErr = xhr->get("onerror", &r, xhr);
                if (onErr.isCallable()) r.call(onErr, Value::Object(xhr), {});
              }
              return Value::Undefined();
            })));
        return Value::Object(xhr);
      })));

  // 18. MutationObserver (WHATWG DOM §4.3 поверх dom::MutationObserver + микротаски)
  defGlobal("MutationObserver", Value::Object(mRt.newNativeFunction(
      "MutationObserver", [this](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty() || !a[0].isCallable()) {
          rt.throwError("TypeError", "MutationObserver requires a callback function");
        }
        JsObject* jsCb = a[0].objVal;
        auto* obsObj = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
        obsObj->hostTag = "MutationObserver";
        // Удерживаем jsCb в достижимом свойстве объекта для Mark-Sweep GC
        obsObj->defineData("__callback", a[0], false, false, false);

        auto wrapRecords = [this](Runtime& r, const std::vector<dom::MutationRecord>& recs) {
          std::vector<Value> arr;
          arr.reserve(recs.size());
          for (const auto& rec : recs) {
            auto* recObj = r.newObject();
            recObj->defineData("type", Value::String(rec.type));
            recObj->defineData("target",
                               rec.target ? Value::Object(wrapNode(rec.target))
                                          : Value::Null());
            recObj->defineData("attributeName",
                               rec.attributeName.empty()
                                   ? Value::Null()
                                   : Value::String(rec.attributeName));
            recObj->defineData("oldValue",
                               rec.oldValue.empty() ? Value::Null()
                                                    : Value::String(rec.oldValue));
            std::vector<Value> added;
            added.reserve(rec.addedNodes.size());
            for (dom::Node* n : rec.addedNodes) {
              added.push_back(Value::Object(wrapNode(n)));
            }
            recObj->defineData("addedNodes", Value::Object(r.newArray(std::move(added))));
            std::vector<Value> removed;
            removed.reserve(rec.removedNodes.size());
            for (dom::Node* n : rec.removedNodes) {
              removed.push_back(Value::Object(wrapNode(n)));
            }
            recObj->defineData("removedNodes", Value::Object(r.newArray(std::move(removed))));
            arr.push_back(Value::Object(recObj));
          }
          return r.newArray(std::move(arr));
        };

        auto nativeObs = std::make_shared<dom::MutationObserver>(
            [this, jsCb, obsObj, wrapRecords](const std::vector<dom::MutationRecord>& recs) {
              JsObject* jsRecs = wrapRecords(mRt, recs);
              try {
                mRt.call(Value::Object(jsCb), Value::Object(obsObj),
                         {Value::Object(jsRecs), Value::Object(obsObj)});
              } catch (const JsException&) {
                // Исключения в микротаске MutationObserver не роняют цикл событий
              }
            });

        std::weak_ptr<dom::MutationObserver> weakObs = nativeObs;
        nativeObs->setOnEnqueue([this, weakObs]() {
          mRt.enqueueMicrotask([weakObs]() {
            if (auto locked = weakObs.lock()) {
              locked->deliverPending();
            }
          });
        });
        mOwnedObservers.push_back(nativeObs);

        obsObj->defineData("observe", Value::Object(rt.newNativeFunction(
            "observe", [nativeObs](Runtime& r, Value, const std::vector<Value>& args) {
              if (args.empty() || !args[0].isObject() || !args[0].objVal ||
                  args[0].objVal->kind() != ObjectKind::Host) {
                r.throwError("TypeError", "MutationObserver.observe requires a DOM Node");
              }
              dom::Node* target = nullptr;
              const std::string& tag = args[0].objVal->hostTag;
              if (tag == "Element" || tag == "Text" || tag == "Node" ||
                  tag == "Document" || tag == "DocumentFragment") {
                target = static_cast<dom::Node*>(args[0].objVal->hostPtr);
              }
              if (!target) {
                r.throwError("TypeError", "MutationObserver.observe invalid target node");
              }
              dom::MutationObserverInit init;
              if (args.size() >= 2 && args[1].isObject() && args[1].objVal) {
                JsObject* o = args[1].objVal;
                init.childList = o->get("childList", &r, o).toBoolean();
                init.attributes = o->get("attributes", &r, o).toBoolean();
                init.characterData = o->get("characterData", &r, o).toBoolean();
                init.subtree = o->get("subtree", &r, o).toBoolean();
                init.attributeOldValue = o->get("attributeOldValue", &r, o).toBoolean();
                if (init.attributeOldValue) init.attributes = true;
              }
              nativeObs->observe(target, init);
              return Value::Undefined();
            })));
        obsObj->defineData("disconnect", Value::Object(rt.newNativeFunction(
            "disconnect", [nativeObs](Runtime&, Value, const std::vector<Value>&) {
              nativeObs->disconnect();
              return Value::Undefined();
            })));
        obsObj->defineData("takeRecords", Value::Object(rt.newNativeFunction(
            "takeRecords", [nativeObs, wrapRecords](Runtime& r, Value, const std::vector<Value>&) {
              return Value::Object(wrapRecords(r, nativeObs->takeRecords()));
            })));
        return Value::Object(obsObj);
      })));

  // 19. FormData (WHATWG XHR/HTML FormData поверх dom::forms::ConstructFormData)
  defGlobal("FormData", Value::Object(mRt.newNativeFunction(
      "FormData", [](Runtime& rt, Value, const std::vector<Value>& a) {
        auto entries = std::make_shared<std::vector<std::pair<std::string, std::string>>>();
        if (!a.empty() && a[0].isObject() && a[0].objVal &&
            a[0].objVal->kind() == ObjectKind::Host &&
            a[0].objVal->hostTag == "Element" && a[0].objVal->hostPtr) {
          const auto* formEl = static_cast<const dom::Element*>(a[0].objVal->hostPtr);
          for (const auto& f : dom::forms::ConstructFormData(*formEl)) {
            entries->emplace_back(f.name, f.value);
          }
        }
        auto* fd = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
        fd->hostTag = "FormData";

        auto defFd = [&](const std::string& nm, NativeCallback fn) {
          fd->defineData(nm, Value::Object(rt.newNativeFunction(nm, std::move(fn))));
        };
        defFd("append", [entries](Runtime&, Value, const std::vector<Value>& args) {
          if (args.size() >= 2) {
            entries->emplace_back(args[0].toString(), args[1].toString());
          }
          return Value::Undefined();
        });
        defFd("set", [entries](Runtime&, Value, const std::vector<Value>& args) {
          if (args.size() >= 2) {
            std::string k = args[0].toString();
            std::string v = args[1].toString();
            bool replaced = false;
            std::vector<std::pair<std::string, std::string>> next;
            for (auto& [ek, ev] : *entries) {
              if (ek == k) {
                if (!replaced) {
                  next.emplace_back(k, v);
                  replaced = true;
                }
              } else {
                next.emplace_back(std::move(ek), std::move(ev));
              }
            }
            if (!replaced) next.emplace_back(std::move(k), std::move(v));
            *entries = std::move(next);
          }
          return Value::Undefined();
        });
        defFd("get", [entries](Runtime&, Value, const std::vector<Value>& args) {
          if (args.empty()) return Value::Null();
          std::string k = args[0].toString();
          for (const auto& [ek, ev] : *entries) {
            if (ek == k) return Value::String(ev);
          }
          return Value::Null();
        });
        defFd("getAll", [entries](Runtime& r, Value, const std::vector<Value>& args) {
          std::vector<Value> out;
          if (!args.empty()) {
            std::string k = args[0].toString();
            for (const auto& [ek, ev] : *entries) {
              if (ek == k) out.push_back(Value::String(ev));
            }
          }
          return Value::Object(r.newArray(std::move(out)));
        });
        defFd("has", [entries](Runtime&, Value, const std::vector<Value>& args) {
          if (args.empty()) return Value::Bool(false);
          std::string k = args[0].toString();
          for (const auto& [ek, ev] : *entries) {
            if (ek == k) return Value::Bool(true);
          }
          return Value::Bool(false);
        });
        defFd("delete", [entries](Runtime&, Value, const std::vector<Value>& args) {
          if (!args.empty()) {
            std::string k = args[0].toString();
            entries->erase(
                std::remove_if(entries->begin(), entries->end(),
                               [&](const auto& kv) { return kv.first == k; }),
                entries->end());
          }
          return Value::Undefined();
        });
        defFd("forEach", [entries](Runtime& r, Value, const std::vector<Value>& args) {
          if (args.empty() || !args[0].isCallable()) return Value::Undefined();
          for (const auto& [ek, ev] : *entries) {
            r.call(args[0], Value::Undefined(), {Value::String(ev), Value::String(ek)});
          }
          return Value::Undefined();
        });
        defFd("entries", [entries](Runtime& r, Value, const std::vector<Value>&) {
          std::vector<Value> out;
          out.reserve(entries->size());
          for (const auto& [ek, ev] : *entries) {
            out.push_back(Value::Object(r.newArray({Value::String(ek), Value::String(ev)})));
          }
          return Value::Object(r.newArray(std::move(out)));
        });
        defFd("keys", [entries](Runtime& r, Value, const std::vector<Value>&) {
          std::vector<Value> out;
          out.reserve(entries->size());
          for (const auto& [ek, _] : *entries) {
            out.push_back(Value::String(ek));
          }
          return Value::Object(r.newArray(std::move(out)));
        });
        defFd("values", [entries](Runtime& r, Value, const std::vector<Value>&) {
          std::vector<Value> out;
          out.reserve(entries->size());
          for (const auto& [_, ev] : *entries) {
            out.push_back(Value::String(ev));
          }
          return Value::Object(r.newArray(std::move(out)));
        });
        // Поддержка итерации for (const [k, v] of fd) через [Symbol.iterator]
        fd->defineData("Symbol(Symbol.iterator)", Value::Object(rt.newNativeFunction(
            "Symbol.iterator", [entries](Runtime& r, Value, const std::vector<Value>&) {
              auto idx = std::make_shared<size_t>(0);
              auto* iter = r.newObject();
              iter->defineData("next", Value::Object(r.newNativeFunction(
                  "next", [entries, idx](Runtime& r2, Value, const std::vector<Value>&) {
                    auto* step = r2.newObject();
                    if (*idx < entries->size()) {
                      const auto& [ek, ev] = (*entries)[(*idx)++];
                      step->defineData("value", Value::Object(r2.newArray(
                                                    {Value::String(ek), Value::String(ev)})));
                      step->defineData("done", Value::Bool(false));
                    } else {
                      step->defineData("value", Value::Undefined());
                      step->defineData("done", Value::Bool(true));
                    }
                    return Value::Object(step);
                  })));
              return Value::Object(iter);
            })));
        return Value::Object(fd);
      })));

  // 20. IDBKeyRange и window.indexedDB (W3C IndexedDB поверх storage::idb::IdbFactory)
  JsObject* keyRangeCtor = mRt.newObject();
  keyRangeCtor->defineData("only", Value::Object(mRt.newNativeFunction(
      "only", [](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty()) rt.throwError("DataError", "IDBKeyRange.only requires 1 argument");
        auto k = JsValueToIdbKey(a[0]);
        if (!k) rt.throwError("DataError", "Invalid IndexedDB key");
        return Value::Object(MakeKeyRangeObject(rt, storage::idb::KeyRange::only(*k)));
      })));
  keyRangeCtor->defineData("lowerBound", Value::Object(mRt.newNativeFunction(
      "lowerBound", [](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty()) rt.throwError("DataError", "IDBKeyRange.lowerBound requires 1 argument");
        auto k = JsValueToIdbKey(a[0]);
        if (!k) rt.throwError("DataError", "Invalid IndexedDB key");
        bool open = a.size() >= 2 ? a[1].toBoolean() : false;
        return Value::Object(MakeKeyRangeObject(rt, storage::idb::KeyRange::lowerBound(*k, open)));
      })));
  keyRangeCtor->defineData("upperBound", Value::Object(mRt.newNativeFunction(
      "upperBound", [](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty()) rt.throwError("DataError", "IDBKeyRange.upperBound requires 1 argument");
        auto k = JsValueToIdbKey(a[0]);
        if (!k) rt.throwError("DataError", "Invalid IndexedDB key");
        bool open = a.size() >= 2 ? a[1].toBoolean() : false;
        return Value::Object(MakeKeyRangeObject(rt, storage::idb::KeyRange::upperBound(*k, open)));
      })));
  keyRangeCtor->defineData("bound", Value::Object(mRt.newNativeFunction(
      "bound", [](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.size() < 2) rt.throwError("DataError", "IDBKeyRange.bound requires 2 arguments");
        auto lo = JsValueToIdbKey(a[0]);
        auto hi = JsValueToIdbKey(a[1]);
        if (!lo || !hi || *lo > *hi) rt.throwError("DataError", "Invalid IDBKeyRange bounds");
        bool loOpen = a.size() >= 3 ? a[2].toBoolean() : false;
        bool hiOpen = a.size() >= 4 ? a[3].toBoolean() : false;
        return Value::Object(
            MakeKeyRangeObject(rt, storage::idb::KeyRange::bound(*lo, *hi, loOpen, hiOpen)));
      })));
  defGlobal("IDBKeyRange", Value::Object(keyRangeCtor));

  JsObject* idbFactoryObj = mRt.newObject();
  auto factoryPtr = mIdbFactory;
  idbFactoryObj->defineData("open", Value::Object(mRt.newNativeFunction(
      "open", [this, factoryPtr](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty()) rt.throwError("TypeError", "indexedDB.open requires a database name");
        std::string dbName = a[0].toString();
        uint64_t version =
            (a.size() >= 2 && !a[1].isUndefined())
                ? static_cast<uint64_t>(std::max(1.0, a[1].toNumber()))
                : 1ULL;

        JsObject* openReq = MakeIdbRequestObject(rt);
        openReq->defineData("onupgradeneeded", Value::Null());

        std::string origin = ParseJsUrl(mWindow.document().url).origin();
        if (origin.empty() || origin == "null") origin = "null";

        rt.enqueueMicrotask([this, factoryPtr, openReq, origin, dbName, version]() {
          struct DbBinding {
            std::shared_ptr<storage::idb::IdbDatabase> db;
            storage::idb::IdbTransaction* activeUpgradeTx{nullptr};
          };
          auto binding = std::make_shared<DbBinding>();

          auto makeObjectStoreObj = [&](Runtime& r,
                                        std::shared_ptr<storage::idb::IdbTransaction> txShared,
                                        storage::idb::IdbTransaction* rawTx,
                                        const std::string& storeName,
                                        std::shared_ptr<int> pendingReqs,
                                        JsObject* txObj) -> JsObject* {
            auto* stObj = r.newObject();
            stObj->defineData("name", Value::String(storeName));

            auto getTx = [txShared, rawTx]() -> storage::idb::IdbTransaction* {
              return txShared ? txShared.get() : rawTx;
            };

            auto scheduleReqDone = [pendingReqs, txShared, txObj](
                                       Runtime& r2, JsObject* req, Value resVal,
                                       std::optional<std::string> errMsg) {
              if (pendingReqs) ++(*pendingReqs);
              r2.enqueueMicrotask([&r2, req, resVal, errMsg, pendingReqs, txShared, txObj]() {
                req->set("readyState", Value::String("done"));
                if (errMsg) {
                  req->set("error", Value::Object(r2.newError("DOMException", *errMsg)));
                  FireIdbRequestEvent(r2, req, "onerror");
                } else {
                  req->set("result", resVal);
                  FireIdbRequestEvent(r2, req, "onsuccess");
                }
                if (pendingReqs) {
                  --(*pendingReqs);
                  if (*pendingReqs == 0 && txShared && txShared->active()) {
                    txShared->commit();
                    if (txObj) {
                      Value onComp = txObj->get("oncomplete", &r2, txObj);
                      if (onComp.isCallable()) {
                        auto* ev = r2.newObject();
                        ev->defineData("type", Value::String("complete"));
                        ev->defineData("target", Value::Object(txObj));
                        r2.call(onComp, Value::Object(txObj), {Value::Object(ev)});
                      }
                    }
                  }
                }
              });
            };

            stObj->defineData("createIndex", Value::Object(r.newNativeFunction(
                "createIndex", [getTx, storeName](Runtime& r2, Value, const std::vector<Value>& args) {
                  auto* tx = getTx();
                  if (!tx || args.size() < 2) {
                    r2.throwError("InvalidStateError", "createIndex requires upgrade transaction");
                  }
                  std::string idxName = args[0].toString();
                  std::string keyPath = args[1].toString();
                  bool unique = false;
                  if (args.size() >= 3 && args[2].isObject() && args[2].objVal) {
                    unique = args[2].objVal->get("unique", &r2, args[2].objVal).toBoolean();
                  }
                  auto st = tx->createIndex(storeName, idxName, keyPath, unique);
                  if (!st.ok()) r2.throwError("ConstraintError", st.message);
                  auto* idxObj = r2.newObject();
                  idxObj->defineData("name", Value::String(idxName));
                  idxObj->defineData("keyPath", Value::String(keyPath));
                  idxObj->defineData("unique", Value::Bool(unique));
                  return Value::Object(idxObj);
                })));

            auto makeWriteFn = [&](bool isAdd) {
              return [getTx, storeName, scheduleReqDone, isAdd](
                         Runtime& r2, Value, const std::vector<Value>& args) {
                auto* tx = getTx();
                JsObject* req = MakeIdbRequestObject(r2);
                if (!tx || args.empty()) {
                  scheduleReqDone(r2, req, Value::Undefined(), "Transaction inactive");
                  return Value::Object(req);
                }
                std::string jsonVal = JsonStringify(r2, args[0]);
                std::optional<storage::idb::IdbKey> explicitKey;
                if (args.size() >= 2 && !args[1].isUndefined()) {
                  explicitKey = JsValueToIdbKey(args[1]);
                }
                storage::idb::IdbKey outKey;
                auto st = isAdd ? tx->add(storeName, std::move(jsonVal), explicitKey, &outKey)
                                : tx->put(storeName, std::move(jsonVal), explicitKey, &outKey);
                if (!st.ok()) {
                  scheduleReqDone(r2, req, Value::Undefined(), st.message);
                } else {
                  scheduleReqDone(r2, req, IdbKeyToJsValue(r2, outKey), std::nullopt);
                }
                return Value::Object(req);
              };
            };
            stObj->defineData("put", Value::Object(r.newNativeFunction("put", makeWriteFn(false))));
            stObj->defineData("add", Value::Object(r.newNativeFunction("add", makeWriteFn(true))));

            stObj->defineData("get", Value::Object(r.newNativeFunction(
                "get", [getTx, storeName, scheduleReqDone](Runtime& r2, Value, const std::vector<Value>& args) {
                  auto* tx = getTx();
                  JsObject* req = MakeIdbRequestObject(r2);
                  if (!tx || args.empty()) {
                    scheduleReqDone(r2, req, Value::Undefined(), std::nullopt);
                    return Value::Object(req);
                  }
                  auto key = JsValueToIdbKey(args[0]);
                  if (!key) {
                    scheduleReqDone(r2, req, Value::Undefined(), "Invalid key");
                    return Value::Object(req);
                  }
                  auto found = tx->get(storeName, *key);
                  Value v = found ? ParseStoredJsonOrString(r2, *found) : Value::Undefined();
                  scheduleReqDone(r2, req, std::move(v), std::nullopt);
                  return Value::Object(req);
                })));

            stObj->defineData("getAll", Value::Object(r.newNativeFunction(
                "getAll", [getTx, storeName, scheduleReqDone](Runtime& r2, Value, const std::vector<Value>& args) {
                  auto* tx = getTx();
                  JsObject* req = MakeIdbRequestObject(r2);
                  if (!tx) {
                    scheduleReqDone(r2, req, Value::Object(r2.newArray()), std::nullopt);
                    return Value::Object(req);
                  }
                  std::optional<storage::idb::KeyRange> range;
                  if (!args.empty()) range = ExtractIdbQueryRange(args[0]);
                  size_t limit = (args.size() >= 2 && !args[1].isUndefined())
                                     ? static_cast<size_t>(std::max(0.0, args[1].toNumber()))
                                     : 0;
                  auto recs = tx->getAll(storeName, range, limit);
                  std::vector<Value> arr;
                  arr.reserve(recs.size());
                  for (const auto& rec : recs) {
                    arr.push_back(ParseStoredJsonOrString(r2, rec.valueJson));
                  }
                  scheduleReqDone(r2, req, Value::Object(r2.newArray(std::move(arr))), std::nullopt);
                  return Value::Object(req);
                })));

            stObj->defineData("delete", Value::Object(r.newNativeFunction(
                "delete", [getTx, storeName, scheduleReqDone](Runtime& r2, Value, const std::vector<Value>& args) {
                  auto* tx = getTx();
                  JsObject* req = MakeIdbRequestObject(r2);
                  if (!tx || args.empty()) {
                    scheduleReqDone(r2, req, Value::Undefined(), std::nullopt);
                    return Value::Object(req);
                  }
                  auto key = JsValueToIdbKey(args[0]);
                  if (!key) {
                    scheduleReqDone(r2, req, Value::Undefined(), "Invalid key");
                    return Value::Object(req);
                  }
                  auto st = tx->remove(storeName, *key);
                  scheduleReqDone(r2, req, Value::Undefined(),
                                  st.ok() ? std::nullopt : std::optional<std::string>(st.message));
                  return Value::Object(req);
                })));

            stObj->defineData("clear", Value::Object(r.newNativeFunction(
                "clear", [getTx, storeName, scheduleReqDone](Runtime& r2, Value, const std::vector<Value>&) {
                  auto* tx = getTx();
                  JsObject* req = MakeIdbRequestObject(r2);
                  if (!tx) {
                    scheduleReqDone(r2, req, Value::Undefined(), "Transaction inactive");
                    return Value::Object(req);
                  }
                  auto st = tx->clear(storeName);
                  scheduleReqDone(r2, req, Value::Undefined(),
                                  st.ok() ? std::nullopt : std::optional<std::string>(st.message));
                  return Value::Object(req);
                })));

            stObj->defineData("count", Value::Object(r.newNativeFunction(
                "count", [getTx, storeName, scheduleReqDone](Runtime& r2, Value, const std::vector<Value>& args) {
                  auto* tx = getTx();
                  JsObject* req = MakeIdbRequestObject(r2);
                  std::optional<storage::idb::KeyRange> range;
                  if (!args.empty()) range = ExtractIdbQueryRange(args[0]);
                  size_t c = tx ? tx->count(storeName, range) : 0;
                  scheduleReqDone(r2, req, Value::Number(static_cast<double>(c)), std::nullopt);
                  return Value::Object(req);
                })));

            stObj->defineData("index", Value::Object(r.newNativeFunction(
                "index", [getTx, storeName, scheduleReqDone](Runtime& r2, Value, const std::vector<Value>& args) {
                  std::string idxName = args.empty() ? "" : args[0].toString();
                  auto* idxObj = r2.newObject();
                  idxObj->defineData("name", Value::String(idxName));
                  idxObj->defineData("get", Value::Object(r2.newNativeFunction(
                      "get", [getTx, storeName, idxName, scheduleReqDone](
                                 Runtime& r3, Value, const std::vector<Value>& ia) {
                        auto* tx = getTx();
                        JsObject* req = MakeIdbRequestObject(r3);
                        auto key = ia.empty() ? std::nullopt : JsValueToIdbKey(ia[0]);
                        if (!tx || !key) {
                          scheduleReqDone(r3, req, Value::Undefined(), std::nullopt);
                          return Value::Object(req);
                        }
                        auto rec = tx->indexGet(storeName, idxName, *key);
                        Value v = rec ? ParseStoredJsonOrString(r3, rec->valueJson)
                                      : Value::Undefined();
                        scheduleReqDone(r3, req, std::move(v), std::nullopt);
                        return Value::Object(req);
                      })));
                  idxObj->defineData("getAll", Value::Object(r2.newNativeFunction(
                      "getAll", [getTx, storeName, idxName, scheduleReqDone](
                                    Runtime& r3, Value, const std::vector<Value>& ia) {
                        auto* tx = getTx();
                        JsObject* req = MakeIdbRequestObject(r3);
                        std::optional<storage::idb::KeyRange> range;
                        if (!ia.empty()) range = ExtractIdbQueryRange(ia[0]);
                        std::vector<Value> out;
                        if (tx) {
                          for (const auto& rec : tx->indexGetAll(storeName, idxName, range)) {
                            out.push_back(ParseStoredJsonOrString(r3, rec.valueJson));
                          }
                        }
                        scheduleReqDone(r3, req, Value::Object(r3.newArray(std::move(out))),
                                        std::nullopt);
                        return Value::Object(req);
                      })));
                  return Value::Object(idxObj);
                })));

            return stObj;
          };

          auto* dbObj = mRt.heap().allocate<JsObject>(ObjectKind::Host, mRt.objectProto());
          dbObj->hostTag = "IDBDatabase";
          dbObj->hostGetter = [binding, dbName, version](Runtime& r, const std::string& k) -> std::optional<Value> {
            if (k == "name") return Value::String(binding->db ? binding->db->name() : dbName);
            if (k == "version") {
              return Value::Number(static_cast<double>(
                  binding->db ? binding->db->version() : version));
            }
            if (k == "objectStoreNames") {
              std::vector<Value> names;
              if (binding->db) {
                for (const auto& n : binding->db->objectStoreNames()) {
                  names.push_back(Value::String(n));
                }
              }
              return Value::Object(r.newArray(std::move(names)));
            }
            return std::nullopt;
          };

          dbObj->defineData("createObjectStore", Value::Object(mRt.newNativeFunction(
              "createObjectStore", [binding, makeObjectStoreObj](
                                       Runtime& r, Value, const std::vector<Value>& args) {
                if (!binding->activeUpgradeTx || args.empty()) {
                  r.throwError("InvalidStateError",
                               "createObjectStore can only be called during onupgradeneeded");
                }
                std::string storeName = args[0].toString();
                std::string keyPath;
                bool autoInc = false;
                if (args.size() >= 2 && args[1].isObject() && args[1].objVal) {
                  Value kp = args[1].objVal->get("keyPath", &r, args[1].objVal);
                  if (!kp.isNullish()) keyPath = kp.toString();
                  autoInc = args[1].objVal->get("autoIncrement", &r, args[1].objVal).toBoolean();
                }
                auto st = binding->activeUpgradeTx->createObjectStore(storeName, keyPath, autoInc);
                if (!st.ok()) r.throwError("ConstraintError", st.message);
                return Value::Object(makeObjectStoreObj(
                    r, nullptr, binding->activeUpgradeTx, storeName, nullptr, nullptr));
              })));

          dbObj->defineData("deleteObjectStore", Value::Object(mRt.newNativeFunction(
              "deleteObjectStore", [binding](Runtime& r, Value, const std::vector<Value>& args) {
                if (!binding->activeUpgradeTx || args.empty()) {
                  r.throwError("InvalidStateError",
                               "deleteObjectStore can only be called during onupgradeneeded");
                }
                auto st = binding->activeUpgradeTx->deleteObjectStore(args[0].toString());
                if (!st.ok()) r.throwError("NotFoundError", st.message);
                return Value::Undefined();
              })));

          dbObj->defineData("transaction", Value::Object(mRt.newNativeFunction(
              "transaction", [binding, makeObjectStoreObj](
                                 Runtime& r, Value, const std::vector<Value>& args) {
                if (!binding->db || args.empty()) {
                  r.throwError("InvalidStateError", "Database not ready");
                }
                std::vector<std::string> stores;
                if (args[0].isObject() && args[0].objVal &&
                    args[0].objVal->kind() == ObjectKind::Array) {
                  for (const auto& el : args[0].objVal->elements) {
                    stores.push_back(el.toString());
                  }
                } else {
                  stores.push_back(args[0].toString());
                }
                storage::idb::TransactionMode mode = storage::idb::TransactionMode::ReadOnly;
                std::string modeStr = "readonly";
                if (args.size() >= 2 && !args[1].isUndefined()) {
                  modeStr = ToLowerAscii(args[1].toString());
                  if (modeStr == "readwrite") mode = storage::idb::TransactionMode::ReadWrite;
                }
                std::shared_ptr<storage::idb::IdbTransaction> txShared(
                    binding->db->transaction(stores, mode));
                auto pendingReqs = std::make_shared<int>(0);
                auto* txObj = r.newObject();
                txObj->defineData("mode", Value::String(modeStr));
                txObj->defineData("oncomplete", Value::Null());
                txObj->defineData("onabort", Value::Null());
                txObj->defineData("objectStore", Value::Object(r.newNativeFunction(
                    "objectStore", [txShared, pendingReqs, txObj, makeObjectStoreObj](
                                       Runtime& r2, Value, const std::vector<Value>& sa) {
                      if (sa.empty()) r2.throwError("NotFoundError", "Store name required");
                      return Value::Object(makeObjectStoreObj(
                          r2, txShared, nullptr, sa[0].toString(), pendingReqs, txObj));
                    })));
                txObj->defineData("commit", Value::Object(r.newNativeFunction(
                    "commit", [txShared, txObj](Runtime& r2, Value, const std::vector<Value>&) {
                      if (txShared->active()) {
                        txShared->commit();
                        Value onComp = txObj->get("oncomplete", &r2, txObj);
                        if (onComp.isCallable()) r2.call(onComp, Value::Object(txObj), {});
                      }
                      return Value::Undefined();
                    })));
                txObj->defineData("abort", Value::Object(r.newNativeFunction(
                    "abort", [txShared, txObj](Runtime& r2, Value, const std::vector<Value>&) {
                      if (txShared->active()) {
                        txShared->abort();
                        Value onAb = txObj->get("onabort", &r2, txObj);
                        if (onAb.isCallable()) r2.call(onAb, Value::Object(txObj), {});
                      }
                      return Value::Undefined();
                    })));

                // Авто-коммит пустой транзакции в конце микротаска
                r.enqueueMicrotask([&r, txShared, pendingReqs, txObj]() {
                  if (*pendingReqs == 0 && txShared->active()) {
                    txShared->commit();
                    Value onComp = txObj->get("oncomplete", &r, txObj);
                    if (onComp.isCallable()) {
                      auto* ev = r.newObject();
                      ev->defineData("type", Value::String("complete"));
                      ev->defineData("target", Value::Object(txObj));
                      r.call(onComp, Value::Object(txObj), {Value::Object(ev)});
                    }
                  }
                });
                return Value::Object(txObj);
              })));

          dbObj->defineData("close", Value::Object(mRt.newNativeFunction(
              "close", [](Runtime&, Value, const std::vector<Value>&) {
                return Value::Undefined();
              })));

          auto openRes = factoryPtr->open(
              origin, dbName, version,
              [&](storage::idb::IdbTransaction& upTx, uint64_t oldV, uint64_t newV) {
                binding->activeUpgradeTx = &upTx;
                openReq->set("result", Value::Object(dbObj));
                Value onUp = openReq->get("onupgradeneeded", &mRt, openReq);
                if (onUp.isCallable()) {
                  auto* ev = mRt.newObject();
                  ev->defineData("type", Value::String("upgradeneeded"));
                  ev->defineData("target", Value::Object(openReq));
                  ev->defineData("oldVersion", Value::Number(static_cast<double>(oldV)));
                  ev->defineData("newVersion", Value::Number(static_cast<double>(newV)));
                  try {
                    mRt.call(onUp, Value::Object(openReq), {Value::Object(ev)});
                  } catch (const JsException&) {
                    upTx.abort();
                  }
                }
                binding->activeUpgradeTx = nullptr;
              });

          openReq->set("readyState", Value::String("done"));
          if (!openRes.status.ok() || !openRes.database) {
            openReq->set("error",
                         Value::Object(mRt.newError("DOMException", openRes.status.message)));
            FireIdbRequestEvent(mRt, openReq, "onerror");
          } else {
            binding->db = openRes.database;
            openReq->set("result", Value::Object(dbObj));
            FireIdbRequestEvent(mRt, openReq, "onsuccess");
          }
        });
        return Value::Object(openReq);
      })));

  idbFactoryObj->defineData("deleteDatabase", Value::Object(mRt.newNativeFunction(
      "deleteDatabase", [this, factoryPtr](Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* req = MakeIdbRequestObject(rt);
        std::string dbName = a.empty() ? "" : a[0].toString();
        std::string origin = ParseJsUrl(mWindow.document().url).origin();
        if (origin.empty() || origin == "null") origin = "null";
        rt.enqueueMicrotask([this, factoryPtr, req, origin, dbName]() {
          factoryPtr->deleteDatabase(origin, dbName);
          req->set("readyState", Value::String("done"));
          req->set("result", Value::Undefined());
          FireIdbRequestEvent(mRt, req, "onsuccess");
        });
        return Value::Object(req);
      })));
  defGlobal("indexedDB", Value::Object(idbFactoryObj));

  // 21. OfflineAudioContext (W3C Web Audio API поверх DSP-графа media::OfflineAudioContext)
  defGlobal("OfflineAudioContext", Value::Object(mRt.newNativeFunction(
      "OfflineAudioContext", [](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.size() < 3) {
          rt.throwError("TypeError",
                        "OfflineAudioContext requires (numberOfChannels, length, sampleRate)");
        }
        uint32_t channels = static_cast<uint32_t>(std::max(1.0, a[0].toNumber()));
        size_t length = static_cast<size_t>(std::max(1.0, a[1].toNumber()));
        uint32_t sampleRate = static_cast<uint32_t>(std::max(8000.0, a[2].toNumber()));
        auto ctxPtr = std::make_shared<media::OfflineAudioContext>(channels, length, sampleRate);

        auto wrapAudioNodeBase = [ctxPtr](Runtime& r, media::AudioNode* node,
                                          const std::string& tag) -> JsObject* {
          auto* obj = r.heap().allocate<JsObject>(ObjectKind::Host, r.objectProto());
          obj->hostTag = "AudioNode";
          obj->hostPtr = node;
          obj->defineData("nodeType", Value::String(tag));
          obj->defineData("connect", Value::Object(r.newNativeFunction(
              "connect", [ctxPtr, node](Runtime& r2, Value, const std::vector<Value>& ca) {
                if (ca.empty() || !ca[0].isObject() || !ca[0].objVal ||
                    ca[0].objVal->hostTag != "AudioNode" || !ca[0].objVal->hostPtr) {
                  r2.throwError("TypeError", "AudioNode.connect requires a target AudioNode");
                }
                auto* dst = static_cast<media::AudioNode*>(ca[0].objVal->hostPtr);
                node->connect(dst);
                return ca[0];
              })));
          return obj;
        };

        auto* destObj = wrapAudioNodeBase(rt, ctxPtr->destination(), "AudioDestinationNode");
        auto* ctxObj = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
        ctxObj->hostTag = "OfflineAudioContext";
        ctxObj->hostPtr = ctxPtr.get();
        ctxObj->defineData("sampleRate", Value::Number(static_cast<double>(sampleRate)));
        ctxObj->defineData("length", Value::Number(static_cast<double>(length)));
        ctxObj->defineData("destination", Value::Object(destObj));

        ctxObj->defineData("createOscillator", Value::Object(rt.newNativeFunction(
            "createOscillator", [ctxPtr, wrapAudioNodeBase](Runtime& r, Value, const std::vector<Value>&) {
              auto* osc = ctxPtr->createOscillator(media::OscillatorType::Sine, 440.0);
              auto* obj = wrapAudioNodeBase(r, osc, "OscillatorNode");
              auto* freqParam = MakeAudioParam(
                  r, ctxPtr, [osc]() { return osc->frequencyHz; },
                  [osc](double v) { osc->frequencyHz = v; });
              auto* detuneParam = MakeAudioParam(
                  r, ctxPtr, [osc]() { return osc->detuneCents; },
                  [osc](double v) { osc->detuneCents = v; });
              obj->defineData("frequency", Value::Object(freqParam));
              obj->defineData("detune", Value::Object(detuneParam));
              obj->hostGetter = [ctxPtr, osc](Runtime&, const std::string& k) -> std::optional<Value> {
                if (k == "type") {
                  switch (osc->type) {
                    case media::OscillatorType::Sine: return Value::String("sine");
                    case media::OscillatorType::Square: return Value::String("square");
                    case media::OscillatorType::Sawtooth: return Value::String("sawtooth");
                    case media::OscillatorType::Triangle: return Value::String("triangle");
                  }
                }
                return std::nullopt;
              };
              obj->hostSetter = [ctxPtr, osc](Runtime&, const std::string& k, const Value& v) -> bool {
                if (k == "type") {
                  std::string t = ToLowerAscii(v.toString());
                  if (t == "sine") osc->type = media::OscillatorType::Sine;
                  else if (t == "square") osc->type = media::OscillatorType::Square;
                  else if (t == "sawtooth") osc->type = media::OscillatorType::Sawtooth;
                  else if (t == "triangle") osc->type = media::OscillatorType::Triangle;
                  return true;
                }
                return false;
              };
              obj->defineData("start", Value::Object(r.newNativeFunction(
                  "start", [](Runtime&, Value, const std::vector<Value>&) {
                    return Value::Undefined();
                  })));
              obj->defineData("stop", Value::Object(r.newNativeFunction(
                  "stop", [](Runtime&, Value, const std::vector<Value>&) {
                    return Value::Undefined();
                  })));
              return Value::Object(obj);
            })));

        ctxObj->defineData("createGain", Value::Object(rt.newNativeFunction(
            "createGain", [ctxPtr, wrapAudioNodeBase](Runtime& r, Value, const std::vector<Value>&) {
              auto* gn = ctxPtr->createGain(1.0f);
              auto* obj = wrapAudioNodeBase(r, gn, "GainNode");
              auto* gainParam = MakeAudioParam(
                  r, ctxPtr, [gn]() { return static_cast<double>(gn->gain); },
                  [gn](double v) { gn->gain = static_cast<float>(v); });
              obj->defineData("gain", Value::Object(gainParam));
              return Value::Object(obj);
            })));

        ctxObj->defineData("createBiquadFilter", Value::Object(rt.newNativeFunction(
            "createBiquadFilter", [ctxPtr, wrapAudioNodeBase](Runtime& r, Value, const std::vector<Value>&) {
              auto* flt = ctxPtr->createBiquadFilter(media::BiquadFilterType::LowPass, 350.0, 1.0);
              auto* obj = wrapAudioNodeBase(r, flt, "BiquadFilterNode");
              auto* freqParam = MakeAudioParam(
                  r, ctxPtr, [flt]() { return flt->frequencyHz; },
                  [flt](double v) { flt->frequencyHz = v; flt->updateCoefficients(); });
              auto* qParam = MakeAudioParam(
                  r, ctxPtr, [flt]() { return flt->qFactor; },
                  [flt](double v) { flt->qFactor = v; flt->updateCoefficients(); });
              obj->defineData("frequency", Value::Object(freqParam));
              obj->defineData("Q", Value::Object(qParam));
              obj->hostGetter = [ctxPtr, flt](Runtime&, const std::string& k) -> std::optional<Value> {
                if (k == "type") {
                  switch (flt->type) {
                    case media::BiquadFilterType::LowPass: return Value::String("lowpass");
                    case media::BiquadFilterType::HighPass: return Value::String("highpass");
                    case media::BiquadFilterType::BandPass: return Value::String("bandpass");
                    case media::BiquadFilterType::Notch: return Value::String("notch");
                  }
                }
                return std::nullopt;
              };
              obj->hostSetter = [ctxPtr, flt](Runtime&, const std::string& k, const Value& v) -> bool {
                if (k == "type") {
                  std::string t = ToLowerAscii(v.toString());
                  if (t == "lowpass") flt->type = media::BiquadFilterType::LowPass;
                  else if (t == "highpass") flt->type = media::BiquadFilterType::HighPass;
                  else if (t == "bandpass") flt->type = media::BiquadFilterType::BandPass;
                  else if (t == "notch") flt->type = media::BiquadFilterType::Notch;
                  flt->updateCoefficients();
                  return true;
                }
                return false;
              };
              return Value::Object(obj);
            })));

        ctxObj->defineData("createDelay", Value::Object(rt.newNativeFunction(
            "createDelay", [ctxPtr, wrapAudioNodeBase](Runtime& r, Value, const std::vector<Value>& da) {
              double maxDelay = (!da.empty() && !da[0].isUndefined()) ? da[0].toNumber() : 1.0;
              auto* del = ctxPtr->createDelay(0.0, std::max(0.01, maxDelay));
              auto* obj = wrapAudioNodeBase(r, del, "DelayNode");
              auto* dtParam = MakeAudioParam(
                  r, ctxPtr, [del]() { return del->delaySeconds; },
                  [del](double v) { del->delaySeconds = std::max(0.0, v); });
              obj->defineData("delayTime", Value::Object(dtParam));
              return Value::Object(obj);
            })));

        ctxObj->defineData("createStereoPanner", Value::Object(rt.newNativeFunction(
            "createStereoPanner", [ctxPtr, wrapAudioNodeBase](Runtime& r, Value, const std::vector<Value>&) {
              auto* pan = ctxPtr->createStereoPanner(0.0f);
              auto* obj = wrapAudioNodeBase(r, pan, "StereoPannerNode");
              auto* panParam = MakeAudioParam(
                  r, ctxPtr, [pan]() { return static_cast<double>(pan->pan); },
                  [pan](double v) { pan->pan = static_cast<float>(std::clamp(v, -1.0, 1.0)); });
              obj->defineData("pan", Value::Object(panParam));
              return Value::Object(obj);
            })));

        ctxObj->defineData("createAnalyser", Value::Object(rt.newNativeFunction(
            "createAnalyser", [ctxPtr, wrapAudioNodeBase](Runtime& r, Value, const std::vector<Value>& aa) {
              size_t fftSz = (!aa.empty() && !aa[0].isUndefined())
                                 ? static_cast<size_t>(std::max(32.0, aa[0].toNumber()))
                                 : 1024;
              auto* an = ctxPtr->createAnalyser(fftSz);
              auto* obj = wrapAudioNodeBase(r, an, "AnalyserNode");
              obj->defineData("fftSize", Value::Number(static_cast<double>(an->fftSize())));
              obj->defineData("frequencyBinCount",
                              Value::Number(static_cast<double>(an->fftSize() / 2)));
              obj->defineData("getFloatFrequencyData", Value::Object(r.newNativeFunction(
                  "getFloatFrequencyData", [ctxPtr, an](Runtime&, Value, const std::vector<Value>& fa) {
                    if (fa.empty() || !fa[0].isObject() || !fa[0].objVal ||
                        fa[0].objVal->kind() != ObjectKind::TypedArray ||
                        fa[0].objVal->typedArrayKind != TypedArrayKind::Float32) {
                      return Value::Undefined();
                    }
                    auto spec = an->getFloatFrequencyData();
                    size_t dstFloats = fa[0].objVal->rawBytes.size() / sizeof(float);
                    size_t n = std::min(spec.size(), dstFloats);
                    if (n > 0) {
                      std::memcpy(fa[0].objVal->rawBytes.data(), spec.data(), n * sizeof(float));
                    }
                    return Value::Undefined();
                  })));
              return Value::Object(obj);
            })));

        ctxObj->defineData("startRendering", Value::Object(rt.newNativeFunction(
            "startRendering", [ctxPtr](Runtime& r, Value, const std::vector<Value>&) {
              JsObject* prom = r.newPromise();
              auto rendered = std::make_shared<media::AudioBuffer>(ctxPtr->startRendering());
              auto* bufObj = r.newObject();
              bufObj->defineData("sampleRate",
                                 Value::Number(static_cast<double>(rendered->sampleRate)));
              bufObj->defineData("length", Value::Number(static_cast<double>(rendered->length)));
              bufObj->defineData("numberOfChannels",
                                 Value::Number(static_cast<double>(rendered->channels)));
              bufObj->defineData("duration", Value::Number(rendered->durationSeconds()));
              bufObj->defineData("getChannelData", Value::Object(r.newNativeFunction(
                  "getChannelData", [rendered](Runtime& r2, Value, const std::vector<Value>& ca) {
                    size_t ch = ca.empty() ? 0 : static_cast<size_t>(std::max(0.0, ca[0].toNumber()));
                    if (ch >= rendered->channelData.size()) {
                      r2.throwError("IndexSizeError", "AudioBuffer channel index out of range");
                    }
                    const auto& samples = rendered->channelData[ch];
                    auto* f32 = r2.newTypedArray(TypedArrayKind::Float32, samples.size());
                    if (!samples.empty()) {
                      std::memcpy(f32->rawBytes.data(), samples.data(),
                                  samples.size() * sizeof(float));
                    }
                    return Value::Object(f32);
                  })));
              r.resolvePromise(prom, Value::Object(bufObj));
              return Value::Object(prom);
            })));

        return Value::Object(ctxObj);
      })));

  // 22. Base64 btoa / atob (WHATWG HTML §8.4)
  defGlobal("btoa", Value::Object(mRt.newNativeFunction(
      "btoa", [](Runtime&, Value, const std::vector<Value>& a) {
        std::string s = a.empty() ? "" : a[0].toString();
        return Value::String(security::crypto::Base64Encode(
            reinterpret_cast<const uint8_t*>(s.data()), s.size()));
      })));
  defGlobal("atob", Value::Object(mRt.newNativeFunction(
      "atob", [](Runtime& rt, Value, const std::vector<Value>& a) {
        std::string s = a.empty() ? "" : a[0].toString();
        auto dec = security::crypto::Base64Decode(s);
        if (!dec) rt.throwError("InvalidCharacterError", "Invalid Base64 string in atob");
        return Value::String(std::string(reinterpret_cast<const char*>(dec->data()), dec->size()));
      })));

  // 23. window.matchMedia(query) (CSSOM View Module)
  defGlobal("matchMedia", Value::Object(mRt.newNativeFunction(
      "matchMedia", [this](Runtime& rt, Value, const std::vector<Value>& a) {
        std::string query = a.empty() ? "" : a[0].toString();
        std::string low = ToLowerAscii(query);
        int vw = mWindow.innerWidth;
        int vh = mWindow.innerHeight;
        bool matched = true;

        auto parsePxCond = [&](const std::string& feat) -> std::optional<double> {
          auto p = low.find(feat);
          if (p == std::string::npos) return std::nullopt;
          auto col = low.find(':', p + feat.size());
          if (col == std::string::npos) return std::nullopt;
          return std::strtod(low.c_str() + col + 1, nullptr);
        };
        if (auto v = parsePxCond("min-width")) matched = matched && (vw >= *v);
        if (auto v = parsePxCond("max-width")) matched = matched && (vw <= *v);
        if (auto v = parsePxCond("min-height")) matched = matched && (vh >= *v);
        if (auto v = parsePxCond("max-height")) matched = matched && (vh <= *v);
        if (low.find("orientation") != std::string::npos) {
          if (low.find("landscape") != std::string::npos) matched = matched && (vw >= vh);
          else if (low.find("portrait") != std::string::npos) matched = matched && (vh > vw);
        }
        if (low.find("prefers-color-scheme") != std::string::npos) {
          if (low.find("dark") != std::string::npos) matched = false;
        }

        auto* mql = rt.newObject();
        mql->defineData("media", Value::String(query));
        mql->defineData("matches", Value::Bool(matched));
        mql->defineData("addEventListener", Value::Object(rt.newNativeFunction(
            "addEventListener", [](Runtime&, Value, const std::vector<Value>&) {
              return Value::Undefined();
            })));
        mql->defineData("removeEventListener", Value::Object(rt.newNativeFunction(
            "removeEventListener", [](Runtime&, Value, const std::vector<Value>&) {
              return Value::Undefined();
            })));
        return Value::Object(mql);
      })));

  // 24. Blob (W3C File API)
  defGlobal("Blob", Value::Object(mRt.newNativeFunction(
      "Blob", [](Runtime& rt, Value, const std::vector<Value>& a) {
        auto rec = std::make_shared<BlobRecord>();
        if (!a.empty()) {
          for (const auto& part : rt.iterateToVector(a[0])) {
            if (part.isObject() && part.objVal &&
                part.objVal->kind() == ObjectKind::TypedArray) {
              rec->bytes.insert(rec->bytes.end(), part.objVal->rawBytes.begin(),
                                part.objVal->rawBytes.end());
            } else if (part.isObject() && part.objVal &&
                       part.objVal->hostTag == "Blob" && part.objVal->hostPtr) {
              const auto* sub = static_cast<const BlobRecord*>(part.objVal->hostPtr);
              rec->bytes.insert(rec->bytes.end(), sub->bytes.begin(), sub->bytes.end());
            } else {
              std::string s = part.toString();
              rec->bytes.insert(rec->bytes.end(), s.begin(), s.end());
            }
          }
        }
        if (a.size() >= 2 && a[1].isObject() && a[1].objVal) {
          Value tv = a[1].objVal->get("type", &rt, a[1].objVal);
          if (!tv.isNullish()) rec->type = ToLowerAscii(tv.toString());
        }

        auto makeBlobObj = [](Runtime& r, std::shared_ptr<BlobRecord> br) -> JsObject* {
          auto* obj = r.heap().allocate<JsObject>(ObjectKind::Host, r.objectProto());
          obj->hostTag = "Blob";
          obj->hostPtr = br.get();
          obj->hostGetter = [br](Runtime&, const std::string& k) -> std::optional<Value> {
            if (k == "size") return Value::Number(static_cast<double>(br->bytes.size()));
            if (k == "type") return Value::String(br->type);
            return std::nullopt;
          };
          obj->defineData("text", Value::Object(r.newNativeFunction(
              "text", [br](Runtime& r2, Value, const std::vector<Value>&) {
                JsObject* p = r2.newPromise();
                std::string s(reinterpret_cast<const char*>(br->bytes.data()), br->bytes.size());
                r2.resolvePromise(p, Value::String(std::move(s)));
                return Value::Object(p);
              })));
          obj->defineData("arrayBuffer", Value::Object(r.newNativeFunction(
              "arrayBuffer", [br](Runtime& r2, Value, const std::vector<Value>&) {
                JsObject* p = r2.newPromise();
                auto* ta = r2.newTypedArray(TypedArrayKind::Uint8, br->bytes.size());
                ta->rawBytes = br->bytes;
                r2.resolvePromise(p, Value::Object(ta));
                return Value::Object(p);
              })));
          return obj;
        };
        return Value::Object(makeBlobObj(rt, rec));
      })));

  // 25. ResizeObserver (W3C Resize Observer Level 1, поверх живого PresShell)
  defGlobal("ResizeObserver", Value::Object(mRt.newNativeFunction(
      "ResizeObserver", [this](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty() || !a[0].isCallable()) {
          rt.throwError("TypeError", "ResizeObserver requires a callback function");
        }
        Value cb = a[0];
        auto observed = std::make_shared<std::vector<dom::Element*>>();
        auto* obsObj = rt.newObject();
        obsObj->defineData("observe", Value::Object(rt.newNativeFunction(
            "observe", [this, cb, observed, obsObj](Runtime& r, Value, const std::vector<Value>& oa) {
              if (oa.empty() || !oa[0].isObject() || !oa[0].objVal ||
                  oa[0].objVal->hostTag != "Element" || !oa[0].objVal->hostPtr) {
                return Value::Undefined();
              }
              auto* targetEl = static_cast<dom::Element*>(oa[0].objVal->hostPtr);
              if (std::find(observed->begin(), observed->end(), targetEl) == observed->end()) {
                observed->push_back(targetEl);
              }
              r.enqueueMicrotask([this, &r, cb, observed, obsObj, targetEl]() {
                if (std::find(observed->begin(), observed->end(), targetEl) == observed->end()) {
                  return;
                }
                float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
                if (mLayoutRectQuery) {
                  if (auto rect = mLayoutRectQuery(targetEl)) {
                    x = (*rect)[0]; y = (*rect)[1]; w = (*rect)[2]; h = (*rect)[3];
                  }
                }
                auto* cr = r.newObject();
                cr->defineData("x", Value::Number(x));
                cr->defineData("y", Value::Number(y));
                cr->defineData("left", Value::Number(x));
                cr->defineData("top", Value::Number(y));
                cr->defineData("width", Value::Number(w));
                cr->defineData("height", Value::Number(h));
                cr->defineData("right", Value::Number(x + w));
                cr->defineData("bottom", Value::Number(y + h));

                auto* boxSz = r.newObject();
                boxSz->defineData("inlineSize", Value::Number(w));
                boxSz->defineData("blockSize", Value::Number(h));

                auto* entry = r.newObject();
                entry->defineData("target", Value::Object(wrapElement(targetEl)));
                entry->defineData("contentRect", Value::Object(cr));
                entry->defineData("borderBoxSize", Value::Object(r.newArray({Value::Object(boxSz)})));
                entry->defineData("contentBoxSize", Value::Object(r.newArray({Value::Object(boxSz)})));

                r.call(cb, Value::Object(obsObj),
                       {Value::Object(r.newArray({Value::Object(entry)})),
                        Value::Object(obsObj)});
              });
              return Value::Undefined();
            })));
        obsObj->defineData("unobserve", Value::Object(rt.newNativeFunction(
            "unobserve", [observed](Runtime&, Value, const std::vector<Value>& oa) {
              if (!oa.empty() && oa[0].isObject() && oa[0].objVal &&
                  oa[0].objVal->hostTag == "Element") {
                auto* targetEl = static_cast<dom::Element*>(oa[0].objVal->hostPtr);
                observed->erase(std::remove(observed->begin(), observed->end(), targetEl),
                                observed->end());
              }
              return Value::Undefined();
            })));
        obsObj->defineData("disconnect", Value::Object(rt.newNativeFunction(
            "disconnect", [observed](Runtime&, Value, const std::vector<Value>&) {
              observed->clear();
              return Value::Undefined();
            })));
        return Value::Object(obsObj);
      })));

  // 26. IntersectionObserver (W3C Intersection Observer, поверх PresShell + viewport)
  defGlobal("IntersectionObserver", Value::Object(mRt.newNativeFunction(
      "IntersectionObserver", [this](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty() || !a[0].isCallable()) {
          rt.throwError("TypeError", "IntersectionObserver requires a callback function");
        }
        Value cb = a[0];
        dom::Element* rootEl = nullptr;
        double threshold = 0.0;
        if (a.size() >= 2 && a[1].isObject() && a[1].objVal) {
          Value rv = a[1].objVal->get("root", &rt, a[1].objVal);
          if (rv.isObject() && rv.objVal && rv.objVal->hostTag == "Element") {
            rootEl = static_cast<dom::Element*>(rv.objVal->hostPtr);
          }
          Value tv = a[1].objVal->get("threshold", &rt, a[1].objVal);
          if (tv.isNumber()) threshold = std::clamp(tv.toNumber(), 0.0, 1.0);
        }
        auto observed = std::make_shared<std::vector<dom::Element*>>();
        auto pending = std::make_shared<std::vector<Value>>();
        auto* obsObj = rt.newObject();
        obsObj->defineData("thresholds", Value::Object(rt.newArray({Value::Number(threshold)})));

        auto buildEntry = [this, rootEl, threshold](Runtime& r, dom::Element* targetEl) -> JsObject* {
          float tx = 0.0f, ty = 0.0f, tw = 0.0f, th = 0.0f;
          if (mLayoutRectQuery) {
            if (auto rect = mLayoutRectQuery(targetEl)) {
              tx = (*rect)[0]; ty = (*rect)[1]; tw = (*rect)[2]; th = (*rect)[3];
            }
          }
          float rx = static_cast<float>(mWindow.scrollX);
          float ry = static_cast<float>(mWindow.scrollY);
          float rw = static_cast<float>(mWindow.innerWidth);
          float rh = static_cast<float>(mWindow.innerHeight);
          if (rootEl && mLayoutRectQuery) {
            if (auto rr = mLayoutRectQuery(rootEl)) {
              rx = (*rr)[0]; ry = (*rr)[1]; rw = (*rr)[2]; rh = (*rr)[3];
            }
          }
          float ix0 = std::max(tx, rx);
          float iy0 = std::max(ty, ry);
          float ix1 = std::min(tx + tw, rx + rw);
          float iy1 = std::min(ty + th, ry + rh);
          float iw = std::max(0.0f, ix1 - ix0);
          float ih = std::max(0.0f, iy1 - iy0);
          double targetArea = static_cast<double>(tw) * static_cast<double>(th);
          double interArea = static_cast<double>(iw) * static_cast<double>(ih);
          double ratio = (targetArea > 0.0) ? std::clamp(interArea / targetArea, 0.0, 1.0)
                                            : ((iw >= 0.0f && ih >= 0.0f && ix1 >= ix0 && iy1 >= iy0) ? 1.0 : 0.0);
          bool isInter = (interArea > 0.0) && (ratio >= threshold);

          auto mkRect = [&](float x, float y, float w, float h) -> JsObject* {
            auto* o = r.newObject();
            o->defineData("x", Value::Number(x));
            o->defineData("y", Value::Number(y));
            o->defineData("left", Value::Number(x));
            o->defineData("top", Value::Number(y));
            o->defineData("width", Value::Number(w));
            o->defineData("height", Value::Number(h));
            o->defineData("right", Value::Number(x + w));
            o->defineData("bottom", Value::Number(y + h));
            return o;
          };
          auto* entry = r.newObject();
          entry->defineData("target", Value::Object(wrapElement(targetEl)));
          entry->defineData("boundingClientRect", Value::Object(mkRect(tx, ty, tw, th)));
          entry->defineData("rootBounds", Value::Object(mkRect(rx, ry, rw, rh)));
          entry->defineData("intersectionRect", Value::Object(mkRect(ix0, iy0, iw, ih)));
          entry->defineData("intersectionRatio", Value::Number(ratio));
          entry->defineData("isIntersecting", Value::Bool(isInter));
          return entry;
        };

        obsObj->defineData("observe", Value::Object(rt.newNativeFunction(
            "observe", [cb, observed, pending, obsObj, buildEntry](
                           Runtime& r, Value, const std::vector<Value>& oa) {
              if (oa.empty() || !oa[0].isObject() || !oa[0].objVal ||
                  oa[0].objVal->hostTag != "Element" || !oa[0].objVal->hostPtr) {
                return Value::Undefined();
              }
              auto* targetEl = static_cast<dom::Element*>(oa[0].objVal->hostPtr);
              if (std::find(observed->begin(), observed->end(), targetEl) == observed->end()) {
                observed->push_back(targetEl);
              }
              r.enqueueMicrotask([&r, cb, observed, obsObj, buildEntry, targetEl]() {
                if (std::find(observed->begin(), observed->end(), targetEl) == observed->end()) {
                  return;
                }
                JsObject* entry = buildEntry(r, targetEl);
                r.call(cb, Value::Object(obsObj),
                       {Value::Object(r.newArray({Value::Object(entry)})),
                        Value::Object(obsObj)});
              });
              (void)pending;
              return Value::Undefined();
            })));
        obsObj->defineData("unobserve", Value::Object(rt.newNativeFunction(
            "unobserve", [observed](Runtime&, Value, const std::vector<Value>& oa) {
              if (!oa.empty() && oa[0].isObject() && oa[0].objVal &&
                  oa[0].objVal->hostTag == "Element") {
                auto* targetEl = static_cast<dom::Element*>(oa[0].objVal->hostPtr);
                observed->erase(std::remove(observed->begin(), observed->end(), targetEl),
                                observed->end());
              }
              return Value::Undefined();
            })));
        obsObj->defineData("disconnect", Value::Object(rt.newNativeFunction(
            "disconnect", [observed, pending](Runtime&, Value, const std::vector<Value>&) {
              observed->clear();
              pending->clear();
              return Value::Undefined();
            })));
        obsObj->defineData("takeRecords", Value::Object(rt.newNativeFunction(
            "takeRecords", [pending](Runtime& r, Value, const std::vector<Value>&) {
              auto res = *pending;
              pending->clear();
              return Value::Object(r.newArray(std::move(res)));
            })));
        return Value::Object(obsObj);
      })));

  // 27. new Audio(src?) (HTMLAudioElement)
  defGlobal("Audio", Value::Object(mRt.newNativeFunction(
      "Audio", [this](Runtime&, Value, const std::vector<Value>& a) {
        auto el = mWindow.document().createElement("audio");
        dom::Element* raw = el.get();
        if (mDetachedPool) (*mDetachedPool)[raw] = std::move(el);
        JsObject* wrapped = wrapElement(raw);
        if (!a.empty() && !a[0].isNullish()) {
          raw->setAttribute("src", a[0].toString());
          LoadMediaSourceForElement(raw);
        }
        return Value::Object(wrapped);
      })));

  // Подключаем WebSocket, BroadcastChannel, Web Workers, CacheStorage, ServiceWorker, Streams, XHR и SSE
  InstallWorkersAndRealtimeApis();
  InstallStreamsXhrAndSseApis();
}

}  // namespace js
