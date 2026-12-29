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
#include <iomanip>
#include <sstream>
#include <thread>
#include <unordered_map>

#include "dom/html_parser.hpp"
#include "platform/encoding/encoding_rs.hpp"
#include "security/origin.hpp"
#include "security/webcrypto.hpp"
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
  std::string protocol;  // "https:"
  std::string hostname;  // "example.com"
  std::string port;      // "8080" или ""
  std::string pathname{"/"};
  std::string search;    // "?a=1" или ""
  std::string hash;      // "#top" или ""

  std::string host() const {
    return port.empty() ? hostname : (hostname + ":" + port);
  }
  std::string origin() const {
    if (protocol == "http:" || protocol == "https:" || protocol == "ws:" ||
        protocol == "wss:" || protocol == "ftp:") {
      return protocol + "//" + host();
    }
    return "null";
  }
  std::string href() const {
    if (protocol == "about:" || protocol == "data:" || protocol == "javascript:") {
      return protocol + pathname + search + hash;
    }
    return protocol + "//" + host() + pathname + search + hash;
  }
};

ParsedJsUrl ParseJsUrl(std::string_view input, std::string_view base = "") {
  ParsedJsUrl out;
  std::string resolved;
  auto colon = input.find(':');
  bool hasScheme = (colon != std::string_view::npos && colon > 0 &&
                    std::isalpha(static_cast<unsigned char>(input[0])));
  if (hasScheme) {
    for (size_t i = 1; i < colon; ++i) {
      unsigned char c = static_cast<unsigned char>(input[i]);
      if (!std::isalnum(c) && c != '+' && c != '-' && c != '.') {
        hasScheme = false;
        break;
      }
    }
  }

  if (hasScheme) {
    resolved = std::string(input);
  } else if (!base.empty()) {
    ParsedJsUrl b = ParseJsUrl(base);
    if (!b.valid) return out;
    if (input.empty()) return b;
    if (input.rfind("//", 0) == 0) {
      resolved = b.protocol + std::string(input);
    } else if (input[0] == '/') {
      resolved = b.protocol + "//" + b.host() + std::string(input);
    } else if (input[0] == '?') {
      resolved = b.protocol + "//" + b.host() + b.pathname + std::string(input);
    } else if (input[0] == '#') {
      resolved = b.protocol + "//" + b.host() + b.pathname + b.search + std::string(input);
    } else {
      auto slash = b.pathname.rfind('/');
      std::string dir = (slash == std::string::npos) ? "/" : b.pathname.substr(0, slash + 1);
      resolved = b.protocol + "//" + b.host() + dir + std::string(input);
    }
  } else {
    return out;
  }

  auto cPos = resolved.find(':');
  if (cPos == std::string::npos) return out;
  out.protocol = ToLowerAscii(resolved.substr(0, cPos + 1));
  std::string_view rest = std::string_view(resolved).substr(cPos + 1);

  // Отделяем #hash
  if (auto hPos = rest.find('#'); hPos != std::string_view::npos) {
    out.hash = std::string(rest.substr(hPos));
    rest = rest.substr(0, hPos);
  }
  // Отделяем ?search
  if (auto qPos = rest.find('?'); qPos != std::string_view::npos) {
    out.search = std::string(rest.substr(qPos));
    rest = rest.substr(0, qPos);
  }

  if (rest.rfind("//", 0) == 0) {
    rest.remove_prefix(2);
    size_t slash = rest.find('/');
    std::string_view auth = (slash == std::string_view::npos) ? rest : rest.substr(0, slash);
    out.pathname = (slash == std::string_view::npos) ? "/" : std::string(rest.substr(slash));
    if (auto at = auth.rfind('@'); at != std::string_view::npos) {
      auth = auth.substr(at + 1);
    }
    if (!auth.empty() && auth.front() == '[') {
      auto rb = auth.find(']');
      if (rb == std::string_view::npos) return out;
      out.hostname = ToLowerAscii(auth.substr(0, rb + 1));
      if (rb + 1 < auth.size() && auth[rb + 1] == ':') {
        out.port = std::string(auth.substr(rb + 2));
      }
    } else {
      auto pCol = auth.rfind(':');
      if (pCol != std::string_view::npos) {
        out.hostname = ToLowerAscii(auth.substr(0, pCol));
        out.port = std::string(auth.substr(pCol + 1));
      } else {
        out.hostname = ToLowerAscii(auth);
      }
    }
    // Нормализация стандартных портов
    if ((out.protocol == "http:" && out.port == "80") ||
        (out.protocol == "https:" && out.port == "443") ||
        (out.protocol == "ws:" && out.port == "80") ||
        (out.protocol == "wss:" && out.port == "443")) {
      out.port.clear();
    }
    out.valid = !out.hostname.empty();
  } else {
    out.pathname = std::string(rest);
    out.valid = true;
  }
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

}  // namespace

void DomBridge::InstallWebPlatformApis() {
  auto defGlobal = [&](const std::string& name, Value v) {
    mRt.globalObject()->defineData(name, v);
    mRt.globalEnv()->define(name, std::move(v), false, true);
  };

  auto originTime = std::chrono::steady_clock::now();

  // 1. performance.now()
  JsObject* perfObj = mRt.newObject();
  perfObj->defineData("now", Value::Object(mRt.newNativeFunction(
      "now", [originTime](Runtime&, Value, const std::vector<Value>&) {
        auto dt = std::chrono::steady_clock::now() - originTime;
        double ms = std::chrono::duration<double, std::milli>(dt).count();
        return Value::Number(ms);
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

  // 6. URL (new URL(url, base?))
  defGlobal("URL", Value::Object(mRt.newNativeFunction(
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
          return false;
        };
        obj->defineData("toString", Value::Object(rt.newNativeFunction(
            "toString", [state](Runtime&, Value, const std::vector<Value>&) {
              return Value::String(state->href());
            })));
        return Value::Object(obj);
      })));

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

  // 8. WebCrypto: crypto.randomUUID(), crypto.getRandomValues(), crypto.subtle.digest()
  JsObject* subtleObj = mRt.newObject();
  subtleObj->defineData("digest", Value::Object(mRt.newNativeFunction(
      "digest", [](Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* prom = rt.newPromise();
        if (a.size() < 2) {
          rt.rejectPromise(prom, Value::Object(rt.newError("TypeError", "subtle.digest requires 2 arguments")));
          return Value::Object(prom);
        }
        std::string algName;
        if (a[0].isObject() && a[0].objVal) {
          algName = ToUpperAscii(a[0].objVal->get("name", &rt, a[0].objVal).toString());
        } else {
          algName = ToUpperAscii(a[0].toString());
        }
        security::crypto::HashAlgorithm alg = security::crypto::HashAlgorithm::Sha256;
        if (algName == "SHA-1") alg = security::crypto::HashAlgorithm::Sha1;
        else if (algName == "SHA-256") alg = security::crypto::HashAlgorithm::Sha256;
        else if (algName == "SHA-384") alg = security::crypto::HashAlgorithm::Sha384;
        else if (algName == "SHA-512") alg = security::crypto::HashAlgorithm::Sha512;
        else {
          rt.rejectPromise(prom, Value::Object(rt.newError("NotSupportedError", "Unsupported digest algorithm: " + algName)));
          return Value::Object(prom);
        }

        std::vector<uint8_t> bytes;
        if (a[1].isObject() && a[1].objVal && a[1].objVal->kind() == ObjectKind::TypedArray) {
          bytes = a[1].objVal->rawBytes;
        } else {
          std::string s = a[1].toString();
          bytes.assign(s.begin(), s.end());
        }
        auto digest = security::crypto::Digest(alg, bytes.data(), bytes.size());
        auto* outTa = rt.newTypedArray(TypedArrayKind::Uint8, digest.size());
        outTa->rawBytes = std::move(digest);
        rt.resolvePromise(prom, Value::Object(outTa));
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
        if (mFetchHandler) {
          resp = mFetchHandler(req);
        } else if (req.url.rfind("data:", 0) == 0) {
          auto comma = req.url.find(',');
          resp.ok = (comma != std::string::npos);
          resp.status = resp.ok ? 200 : 400;
          resp.statusText = resp.ok ? "OK" : "Bad Request";
          resp.url = req.url;
          if (resp.ok) resp.body = req.url.substr(comma + 1);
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

  // 14. WebAssembly (WebAssembly.validate + WebAssembly.instantiate поверх src/wasm/)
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

  JsObject* wasmObj = mRt.newObject();
  wasmObj->defineData("validate", Value::Object(mRt.newNativeFunction(
      "validate", [extractWasmBytes](Runtime&, Value, const std::vector<Value>& a) {
        if (a.empty()) return Value::Bool(false);
        auto bytes = extractWasmBytes(a[0]);
        return Value::Bool(wasm::ValidateModule(bytes));
      })));
  wasmObj->defineData("instantiate", Value::Object(mRt.newNativeFunction(
      "instantiate", [extractWasmBytes](Runtime& rt, Value, const std::vector<Value>& a) {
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
        auto [inst, err] = wasm::Instance::Instantiate(dec.module);
        if (!inst) {
          rt.rejectPromise(prom, Value::Object(rt.newError("LinkError", err)));
          return Value::Object(prom);
        }

        JsObject* exportsObj = rt.newObject();
        for (const auto& fnName : inst->exportedFunctionNames()) {
          exportsObj->defineData(
              fnName,
              Value::Object(rt.newNativeFunction(
                  fnName, [inst, fnName](Runtime& r, Value, const std::vector<Value>& callArgs) {
                    std::vector<wasm::Value> wArgs;
                    wArgs.reserve(callArgs.size());
                    for (const auto& ca : callArgs) {
                      wArgs.push_back(wasm::Value::I32(static_cast<int32_t>(ca.toNumber())));
                    }
                    auto res = inst->callExport(fnName, wArgs);
                    if (!res.ok) {
                      r.throwError("RuntimeError", res.trapMessage);
                    }
                    if (res.results.empty()) return Value::Undefined();
                    const auto& rv = res.results[0];
                    switch (rv.type) {
                      case wasm::ValType::I32: return Value::Number(static_cast<double>(rv.v.i32));
                      case wasm::ValType::I64: return Value::Number(static_cast<double>(rv.v.i64));
                      case wasm::ValType::F32: return Value::Number(static_cast<double>(rv.v.f32));
                      case wasm::ValType::F64: return Value::Number(rv.v.f64);
                      default: return Value::Undefined();
                    }
                  })));
        }
        JsObject* instObj = rt.newObject();
        instObj->defineData("exports", Value::Object(exportsObj));
        JsObject* modObj = rt.newObject();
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
                auto comma = req.url.find(',');
                resp.ok = (comma != std::string::npos);
                resp.status = resp.ok ? 200 : 400;
                resp.statusText = resp.ok ? "OK" : "Bad Request";
                if (resp.ok) resp.body = req.url.substr(comma + 1);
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
}

}  // namespace js
