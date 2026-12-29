/* MPL 2.0 - js/builtins
 *
 * Стандартная библиотека ECMAScript (аналог js/src/builtin/ из SpiderMonkey):
 * Object, Function, Array, String, Number, Math, JSON, Map, Set, RegExp,
 * Date, Error, Promise, TypedArray, глобальные функции и console.
 */
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <random>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "js/intl_and_modern_builtins.hpp"
#include "js/vm.hpp"

namespace js {

namespace {

int32_t ClampIndex(double idx, size_t len) {
  if (std::isnan(idx)) return 0;
  int64_t i = static_cast<int64_t>(std::trunc(idx));
  int64_t n = static_cast<int64_t>(len);
  if (i < 0) i = std::max<int64_t>(n + i, 0);
  if (i > n) i = n;
  return static_cast<int32_t>(i);
}

std::string Base64Encode(std::string_view in) {
  static constexpr char kTab[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((in.size() + 2) / 3) * 4);
  size_t i = 0;
  while (i < in.size()) {
    size_t rem = in.size() - i;
    uint32_t a = static_cast<unsigned char>(in[i++]);
    uint32_t b = (rem >= 2) ? static_cast<unsigned char>(in[i++]) : 0;
    uint32_t c = (rem >= 3) ? static_cast<unsigned char>(in[i++]) : 0;
    uint32_t triple = (a << 16) | (b << 8) | c;
    out.push_back(kTab[(triple >> 18) & 0x3F]);
    out.push_back(kTab[(triple >> 12) & 0x3F]);
    out.push_back(rem < 2 ? '=' : kTab[(triple >> 6) & 0x3F]);
    out.push_back(rem < 3 ? '=' : kTab[triple & 0x3F]);
  }
  return out;
}

std::string Base64Decode(std::string_view in) {
  auto val = [](unsigned char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
  };
  std::string out;
  uint32_t buf = 0;
  int bits = 0;
  for (unsigned char c : in) {
    if (c == '=' || std::isspace(c)) continue;
    int v = val(c);
    if (v < 0) continue;
    buf = (buf << 6) | static_cast<uint32_t>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<char>((buf >> bits) & 0xFF));
    }
  }
  return out;
}

std::string UrlEncodeComponent(std::string_view s) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : s) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '!' ||
        c == '~' || c == '*' || c == '\'' || c == '(' || c == ')') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(kHex[c >> 4]);
      out.push_back(kHex[c & 0x0F]);
    }
  }
  return out;
}

std::string UrlDecodeComponent(std::string_view s) {
  auto hex = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size()) {
      int hi = hex(s[i + 1]), lo = hex(s[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    out.push_back(s[i]);
  }
  return out;
}

std::regex BuildStdRegex(const JsObject& re) {
  auto opts = std::regex_constants::ECMAScript;
  if (re.regexFlags.find('i') != std::string::npos) {
    opts |= std::regex_constants::icase;
  }
  return std::regex(re.regexPattern, opts);
}

}  // namespace

void Runtime::InitBuiltins() {
  auto defGlobal = [&](const std::string& name, Value v) {
    mGlobalObj->defineData(name, v);
    mGlobalEnv->define(name, std::move(v), false, true);
  };
  auto defMethod = [&](JsObject* target, const std::string& name,
                       NativeCallback fn) {
    target->defineData(name, Value::Object(newNativeFunction(name, std::move(fn))),
                       true, false, true);
  };

  //---------------------------------------------------------------------------
  // Object.prototype & Object
  //---------------------------------------------------------------------------
  defMethod(mObjectProto, "hasOwnProperty",
            [](Runtime&, Value self, const std::vector<Value>& a) {
              if (!self.isObject() || a.empty()) return Value::Bool(false);
              return Value::Bool(self.objVal->hasOwn(a[0].toString()));
            });
  defMethod(mObjectProto, "toString",
            [](Runtime& rt, Value self, const std::vector<Value>&) {
              if (self.isUndefined()) return Value::String("[object Undefined]");
              if (self.isNull()) return Value::String("[object Null]");
              if (self.isObject()) {
                Value tag = self.objVal->get("Symbol(Symbol.toStringTag)", &rt, self.objVal);
                if (tag.isString() && !tag.strVal.empty()) {
                  return Value::String("[object " + tag.strVal + "]");
                }
                if (self.objVal->kind() == ObjectKind::Array) {
                  return Value::String("[object Array]");
                }
                if (self.objVal->kind() == ObjectKind::Map) {
                  return Value::String("[object Map]");
                }
                if (self.objVal->kind() == ObjectKind::Set) {
                  return Value::String("[object Set]");
                }
                if (self.objVal->kind() == ObjectKind::Promise) {
                  return Value::String("[object Promise]");
                }
              }
              return Value::String(self.toString());
            });

  JsObject* objectCtor = newNativeFunction(
      "Object", [](Runtime& rt, Value, const std::vector<Value>& a) {
        if (!a.empty() && a[0].isObject()) return a[0];
        return Value::Object(rt.newObject());
      });
  objectCtor->defineData("prototype", Value::Object(mObjectProto), false, false, false);
  defMethod(objectCtor, "keys", [](Runtime& rt, Value, const std::vector<Value>& a) {
    std::vector<Value> keys;
    if (!a.empty() && a[0].isObject()) {
      for (const auto& k : a[0].objVal->ownEnumerableKeys()) {
        keys.push_back(Value::String(k));
      }
    }
    return Value::Object(rt.newArray(std::move(keys)));
  });
  defMethod(objectCtor, "values", [](Runtime& rt, Value, const std::vector<Value>& a) {
    std::vector<Value> vals;
    if (!a.empty() && a[0].isObject()) {
      for (const auto& k : a[0].objVal->ownEnumerableKeys()) {
        vals.push_back(a[0].objVal->get(k, &rt, a[0].objVal));
      }
    }
    return Value::Object(rt.newArray(std::move(vals)));
  });
  defMethod(objectCtor, "entries", [](Runtime& rt, Value, const std::vector<Value>& a) {
    std::vector<Value> pairs;
    if (!a.empty() && a[0].isObject()) {
      for (const auto& k : a[0].objVal->ownEnumerableKeys()) {
        pairs.push_back(Value::Object(
            rt.newArray({Value::String(k), a[0].objVal->get(k, &rt, a[0].objVal)})));
      }
    }
    return Value::Object(rt.newArray(std::move(pairs)));
  });
  defMethod(objectCtor, "fromEntries", [](Runtime& rt, Value, const std::vector<Value>& a) {
    JsObject* obj = rt.newObject();
    if (!a.empty() && a[0].isObject() && a[0].objVal->kind() == ObjectKind::Array) {
      for (const auto& pair : a[0].objVal->elements) {
        if (pair.isObject() && pair.objVal->elements.size() >= 2) {
          obj->defineData(pair.objVal->elements[0].toString(),
                          pair.objVal->elements[1]);
        }
      }
    }
    return Value::Object(obj);
  });
  defMethod(objectCtor, "assign", [](Runtime& rt, Value, const std::vector<Value>& a) {
    if (a.empty() || !a[0].isObject()) return Value::Undefined();
    JsObject* dst = a[0].objVal;
    for (size_t i = 1; i < a.size(); ++i) {
      if (!a[i].isObject()) continue;
      for (const auto& k : a[i].objVal->ownEnumerableKeys()) {
        dst->set(k, a[i].objVal->get(k, &rt, a[i].objVal), &rt, dst);
      }
    }
    return a[0];
  });
  defMethod(objectCtor, "create", [](Runtime& rt, Value, const std::vector<Value>& a) {
    JsObject* proto = (!a.empty() && a[0].isObject()) ? a[0].objVal : nullptr;
    return Value::Object(rt.heap().allocate<JsObject>(ObjectKind::Ordinary, proto));
  });
  defMethod(objectCtor, "getPrototypeOf", [](Runtime&, Value, const std::vector<Value>& a) {
    if (a.empty() || !a[0].isObject()) return Value::Null();
    return Value::Object(a[0].objVal->prototype());
  });
  defMethod(objectCtor, "setPrototypeOf", [](Runtime&, Value, const std::vector<Value>& a) {
    if (a.size() >= 2 && a[0].isObject()) {
      a[0].objVal->setPrototype(a[1].isObject() ? a[1].objVal : nullptr);
      return a[0];
    }
    return Value::Undefined();
  });
  defMethod(objectCtor, "freeze", [](Runtime&, Value, const std::vector<Value>& a) {
    if (!a.empty() && a[0].isObject()) a[0].objVal->freeze();
    return a.empty() ? Value::Undefined() : a[0];
  });
  defMethod(objectCtor, "isFrozen", [](Runtime&, Value, const std::vector<Value>& a) {
    return Value::Bool(a.empty() || !a[0].isObject() || a[0].objVal->isFrozen());
  });
  defMethod(objectCtor, "getOwnPropertyNames", [](Runtime& rt, Value, const std::vector<Value>& a) {
    std::vector<Value> out;
    if (!a.empty() && a[0].isObject()) {
      for (const auto& k : a[0].objVal->ownKeys(&rt)) out.push_back(Value::String(k));
    }
    return Value::Object(rt.newArray(std::move(out)));
  });
  defMethod(objectCtor, "getOwnPropertyDescriptor", [](Runtime& rt, Value, const std::vector<Value>& a) {
    if (a.size() < 2 || !a[0].isObject()) return Value::Undefined();
    const auto* d = a[0].objVal->getOwnDescriptor(a[1].toString());
    if (!d) return Value::Undefined();
    JsObject* res = rt.newObject();
    if (d->isAccessor) {
      res->defineData("get", d->getter ? Value::Object(d->getter) : Value::Undefined());
      res->defineData("set", d->setter ? Value::Object(d->setter) : Value::Undefined());
    } else {
      res->defineData("value", d->value);
      res->defineData("writable", Value::Bool(d->writable));
    }
    res->defineData("enumerable", Value::Bool(d->enumerable));
    res->defineData("configurable", Value::Bool(d->configurable));
    return Value::Object(res);
  });
  defMethod(objectCtor, "groupBy", [](Runtime& rt, Value, const std::vector<Value>& a) {
    JsObject* groups = rt.newObject();
    if (a.size() >= 2 && a[1].isCallable()) {
      auto items = rt.iterateToVector(a[0]);
      for (size_t i = 0; i < items.size(); ++i) {
        std::string key = rt.call(a[1], Value::Undefined(),
                                  {items[i], Value::Number(static_cast<double>(i))})
                              .toString();
        Value bucket = groups->get(key, &rt, groups);
        if (!bucket.isObject() || bucket.objVal->kind() != ObjectKind::Array) {
          bucket = Value::Object(rt.newArray());
          groups->defineData(key, bucket);
        }
        bucket.objVal->elements.push_back(items[i]);
      }
    }
    return Value::Object(groups);
  });
  defMethod(objectCtor, "is", [](Runtime&, Value, const std::vector<Value>& a) {
    Value x = a.size() > 0 ? a[0] : Value::Undefined();
    Value y = a.size() > 1 ? a[1] : Value::Undefined();
    return Value::Bool(Value::sameValue(x, y));
  });
  defMethod(objectCtor, "hasOwn", [](Runtime&, Value, const std::vector<Value>& a) {
    if (a.size() < 2 || !a[0].isObject()) return Value::Bool(false);
    return Value::Bool(a[0].objVal->hasOwn(a[1].toString()));
  });
  defMethod(objectCtor, "defineProperty", [](Runtime& rt, Value, const std::vector<Value>& a) {
    if (a.size() < 3 || !a[0].isObject() || !a[2].isObject()) {
      rt.throwError("TypeError", "Invalid Object.defineProperty arguments");
    }
    std::string key = a[1].toString();
    JsObject* dObj = a[2].objVal;
    PropertyDescriptor desc;
    if (dObj->hasOwn("get") || dObj->hasOwn("set")) {
      desc.isAccessor = true;
      Value g = dObj->get("get", &rt, dObj);
      Value s = dObj->get("set", &rt, dObj);
      desc.getter = g.isCallable() ? g.objVal : nullptr;
      desc.setter = s.isCallable() ? s.objVal : nullptr;
    } else {
      desc.value = dObj->get("value", &rt, dObj);
      desc.writable = dObj->hasOwn("writable") ? dObj->get("writable").toBoolean() : false;
    }
    desc.enumerable = dObj->hasOwn("enumerable") ? dObj->get("enumerable").toBoolean() : false;
    desc.configurable = dObj->hasOwn("configurable") ? dObj->get("configurable").toBoolean() : false;
    a[0].objVal->defineProperty(key, std::move(desc));
    return a[0];
  });
  defGlobal("Object", Value::Object(objectCtor));

  //---------------------------------------------------------------------------
  // Function.prototype (call, apply, bind)
  //---------------------------------------------------------------------------
  defMethod(mFunctionProto, "call", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    Value thisArg = a.empty() ? Value::Undefined() : a[0];
    std::vector<Value> rest(a.size() > 1 ? a.begin() + 1 : a.end(), a.end());
    return rt.call(self, thisArg, rest);
  });
  defMethod(mFunctionProto, "apply", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    Value thisArg = a.empty() ? Value::Undefined() : a[0];
    std::vector<Value> callArgs;
    if (a.size() > 1 && a[1].isObject() && a[1].objVal->kind() == ObjectKind::Array) {
      callArgs = a[1].objVal->elements;
    }
    return rt.call(self, thisArg, callArgs);
  });
  defMethod(mFunctionProto, "bind", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    Value boundThis = a.empty() ? Value::Undefined() : a[0];
    std::vector<Value> boundArgs(a.size() > 1 ? a.begin() + 1 : a.end(), a.end());
    return Value::Object(rt.newNativeFunction(
        "bound", [self, boundThis, boundArgs](Runtime& r, Value,
                                              const std::vector<Value>& callA) {
          std::vector<Value> all = boundArgs;
          all.insert(all.end(), callA.begin(), callA.end());
          return r.call(self, boundThis, all);
        }));
  });

  //---------------------------------------------------------------------------
  // Array.prototype & Array
  //---------------------------------------------------------------------------
  defMethod(mArrayProto, "push", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject()) return Value::Number(0);
    for (const auto& v : a) self.objVal->elements.push_back(v);
    return Value::Number(static_cast<double>(self.objVal->elements.size()));
  });
  defMethod(mArrayProto, "pop", [](Runtime&, Value self, const std::vector<Value>&) {
    if (!self.isObject() || self.objVal->elements.empty()) return Value::Undefined();
    Value v = std::move(self.objVal->elements.back());
    self.objVal->elements.pop_back();
    return v;
  });
  defMethod(mArrayProto, "shift", [](Runtime&, Value self, const std::vector<Value>&) {
    if (!self.isObject() || self.objVal->elements.empty()) return Value::Undefined();
    Value v = std::move(self.objVal->elements.front());
    self.objVal->elements.erase(self.objVal->elements.begin());
    return v;
  });
  defMethod(mArrayProto, "unshift", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject()) return Value::Number(0);
    self.objVal->elements.insert(self.objVal->elements.begin(), a.begin(), a.end());
    return Value::Number(static_cast<double>(self.objVal->elements.size()));
  });
  defMethod(mArrayProto, "slice", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (!self.isObject()) return Value::Object(rt.newArray());
    const auto& el = self.objVal->elements;
    int32_t s = a.empty() ? 0 : ClampIndex(a[0].toNumber(), el.size());
    int32_t e = (a.size() < 2 || a[1].isUndefined())
                    ? static_cast<int32_t>(el.size())
                    : ClampIndex(a[1].toNumber(), el.size());
    std::vector<Value> res;
    for (int32_t i = s; i < e; ++i) res.push_back(el[static_cast<size_t>(i)]);
    return Value::Object(rt.newArray(std::move(res)));
  });
  defMethod(mArrayProto, "splice", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (!self.isObject()) return Value::Object(rt.newArray());
    auto& el = self.objVal->elements;
    int32_t start = a.empty() ? 0 : ClampIndex(a[0].toNumber(), el.size());
    int32_t delCount =
        (a.size() < 2)
            ? static_cast<int32_t>(el.size()) - start
            : std::clamp<int32_t>(a[1].toInt32(), 0,
                                  static_cast<int32_t>(el.size()) - start);
    std::vector<Value> removed(el.begin() + start, el.begin() + start + delCount);
    el.erase(el.begin() + start, el.begin() + start + delCount);
    if (a.size() > 2) {
      el.insert(el.begin() + start, a.begin() + 2, a.end());
    }
    return Value::Object(rt.newArray(std::move(removed)));
  });
  defMethod(mArrayProto, "concat", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    std::vector<Value> out;
    if (self.isObject()) out = self.objVal->elements;
    for (const auto& arg : a) {
      if (arg.isObject() && arg.objVal->kind() == ObjectKind::Array) {
        out.insert(out.end(), arg.objVal->elements.begin(), arg.objVal->elements.end());
      } else {
        out.push_back(arg);
      }
    }
    return Value::Object(rt.newArray(std::move(out)));
  });
  defMethod(mArrayProto, "join", [](Runtime&, Value self, const std::vector<Value>& a) {
    std::string sep = (a.empty() || a[0].isUndefined()) ? "," : a[0].toString();
    std::string out;
    if (self.isObject()) {
      for (size_t i = 0; i < self.objVal->elements.size(); ++i) {
        if (i > 0) out.append(sep);
        if (!self.objVal->elements[i].isNullish()) {
          out.append(self.objVal->elements[i].toString());
        }
      }
    }
    return Value::String(std::move(out));
  });
  defMethod(mArrayProto, "indexOf", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty()) return Value::Number(-1);
    const auto& el = self.objVal->elements;
    int32_t from = (a.size() > 1) ? ClampIndex(a[1].toNumber(), el.size()) : 0;
    for (size_t i = static_cast<size_t>(from); i < el.size(); ++i) {
      if (Value::strictEquals(el[i], a[0])) return Value::Number(static_cast<double>(i));
    }
    return Value::Number(-1);
  });
  defMethod(mArrayProto, "includes", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty()) return Value::Bool(false);
    for (const auto& v : self.objVal->elements) {
      if (Value::sameValueZero(v, a[0])) return Value::Bool(true);
    }
    return Value::Bool(false);
  });
  defMethod(mArrayProto, "at", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty()) return Value::Undefined();
    int64_t n = static_cast<int64_t>(self.objVal->elements.size());
    int64_t i = a[0].toInt32();
    if (i < 0) i += n;
    if (i < 0 || i >= n) return Value::Undefined();
    return self.objVal->elements[static_cast<size_t>(i)];
  });
  defMethod(mArrayProto, "reverse", [](Runtime&, Value self, const std::vector<Value>&) {
    if (self.isObject()) {
      std::reverse(self.objVal->elements.begin(), self.objVal->elements.end());
    }
    return self;
  });
  defMethod(mArrayProto, "fill", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty()) return self;
    auto& el = self.objVal->elements;
    int32_t s = a.size() > 1 ? ClampIndex(a[1].toNumber(), el.size()) : 0;
    int32_t e = (a.size() > 2 && !a[2].isUndefined())
                    ? ClampIndex(a[2].toNumber(), el.size())
                    : static_cast<int32_t>(el.size());
    for (int32_t i = s; i < e; ++i) el[static_cast<size_t>(i)] = a[0];
    return self;
  });
  defMethod(mArrayProto, "forEach", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty()) return Value::Undefined();
    auto snap = self.objVal->elements;
    for (size_t i = 0; i < snap.size(); ++i) {
      rt.call(a[0], Value::Undefined(),
              {snap[i], Value::Number(static_cast<double>(i)), self});
    }
    return Value::Undefined();
  });
  defMethod(mArrayProto, "map", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    std::vector<Value> out;
    if (self.isObject() && !a.empty()) {
      auto snap = self.objVal->elements;
      out.reserve(snap.size());
      for (size_t i = 0; i < snap.size(); ++i) {
        out.push_back(rt.call(a[0], Value::Undefined(),
                              {snap[i], Value::Number(static_cast<double>(i)), self}));
      }
    }
    return Value::Object(rt.newArray(std::move(out)));
  });
  defMethod(mArrayProto, "filter", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    std::vector<Value> out;
    if (self.isObject() && !a.empty()) {
      auto snap = self.objVal->elements;
      for (size_t i = 0; i < snap.size(); ++i) {
        if (rt.call(a[0], Value::Undefined(),
                    {snap[i], Value::Number(static_cast<double>(i)), self})
                .toBoolean()) {
          out.push_back(snap[i]);
        }
      }
    }
    return Value::Object(rt.newArray(std::move(out)));
  });
  defMethod(mArrayProto, "find", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (self.isObject() && !a.empty()) {
      auto snap = self.objVal->elements;
      for (size_t i = 0; i < snap.size(); ++i) {
        if (rt.call(a[0], Value::Undefined(),
                    {snap[i], Value::Number(static_cast<double>(i)), self})
                .toBoolean()) {
          return snap[i];
        }
      }
    }
    return Value::Undefined();
  });
  defMethod(mArrayProto, "findIndex", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (self.isObject() && !a.empty()) {
      auto snap = self.objVal->elements;
      for (size_t i = 0; i < snap.size(); ++i) {
        if (rt.call(a[0], Value::Undefined(),
                    {snap[i], Value::Number(static_cast<double>(i)), self})
                .toBoolean()) {
          return Value::Number(static_cast<double>(i));
        }
      }
    }
    return Value::Number(-1);
  });
  defMethod(mArrayProto, "some", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (self.isObject() && !a.empty()) {
      auto snap = self.objVal->elements;
      for (size_t i = 0; i < snap.size(); ++i) {
        if (rt.call(a[0], Value::Undefined(),
                    {snap[i], Value::Number(static_cast<double>(i)), self})
                .toBoolean()) {
          return Value::Bool(true);
        }
      }
    }
    return Value::Bool(false);
  });
  defMethod(mArrayProto, "every", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (self.isObject() && !a.empty()) {
      auto snap = self.objVal->elements;
      for (size_t i = 0; i < snap.size(); ++i) {
        if (!rt.call(a[0], Value::Undefined(),
                     {snap[i], Value::Number(static_cast<double>(i)), self})
                 .toBoolean()) {
          return Value::Bool(false);
        }
      }
    }
    return Value::Bool(true);
  });
  defMethod(mArrayProto, "reduce", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty()) rt.throwError("TypeError", "Array.reduce requires callback");
    const auto& el = self.objVal->elements;
    size_t start = 0;
    Value acc;
    if (a.size() >= 2) {
      acc = a[1];
    } else {
      if (el.empty()) rt.throwError("TypeError", "Reduce of empty array with no initial value");
      acc = el[0];
      start = 1;
    }
    for (size_t i = start; i < el.size(); ++i) {
      acc = rt.call(a[0], Value::Undefined(),
                    {acc, el[i], Value::Number(static_cast<double>(i)), self});
    }
    return acc;
  });
  defMethod(mArrayProto, "sort", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (!self.isObject()) return self;
    auto& el = self.objVal->elements;
    bool hasCmp = (!a.empty() && a[0].isCallable());
    std::stable_sort(el.begin(), el.end(), [&](const Value& x, const Value& y) {
      if (hasCmp) {
        return rt.call(a[0], Value::Undefined(), {x, y}).toNumber() < 0.0;
      }
      return x.toString() < y.toString();
    });
    return self;
  });
  defMethod(mArrayProto, "flat", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    int depth = a.empty() ? 1 : a[0].toInt32();
    std::vector<Value> out;
    auto flatten = [&](auto& rec, const std::vector<Value>& src, int d) -> void {
      for (const auto& v : src) {
        if (d > 0 && v.isObject() && v.objVal->kind() == ObjectKind::Array) {
          rec(rec, v.objVal->elements, d - 1);
        } else {
          out.push_back(v);
        }
      }
    };
    if (self.isObject()) flatten(flatten, self.objVal->elements, depth);
    return Value::Object(rt.newArray(std::move(out)));
  });
  defMethod(mArrayProto, "flatMap", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    std::vector<Value> out;
    if (self.isObject() && !a.empty() && a[0].isCallable()) {
      auto snap = self.objVal->elements;
      for (size_t i = 0; i < snap.size(); ++i) {
        Value mapped = rt.call(a[0], Value::Undefined(),
                               {snap[i], Value::Number(static_cast<double>(i)), self});
        if (mapped.isObject() && mapped.objVal->kind() == ObjectKind::Array) {
          out.insert(out.end(), mapped.objVal->elements.begin(), mapped.objVal->elements.end());
        } else {
          out.push_back(std::move(mapped));
        }
      }
    }
    return Value::Object(rt.newArray(std::move(out)));
  });
  defMethod(mArrayProto, "findLast", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (self.isObject() && !a.empty() && a[0].isCallable()) {
      auto snap = self.objVal->elements;
      for (size_t i = snap.size(); i > 0; --i) {
        if (rt.call(a[0], Value::Undefined(),
                    {snap[i - 1], Value::Number(static_cast<double>(i - 1)), self})
                .toBoolean()) {
          return snap[i - 1];
        }
      }
    }
    return Value::Undefined();
  });
  defMethod(mArrayProto, "findLastIndex", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (self.isObject() && !a.empty() && a[0].isCallable()) {
      auto snap = self.objVal->elements;
      for (size_t i = snap.size(); i > 0; --i) {
        if (rt.call(a[0], Value::Undefined(),
                    {snap[i - 1], Value::Number(static_cast<double>(i - 1)), self})
                .toBoolean()) {
          return Value::Number(static_cast<double>(i - 1));
        }
      }
    }
    return Value::Number(-1);
  });
  defMethod(mArrayProto, "lastIndexOf", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty()) return Value::Number(-1);
    const auto& el = self.objVal->elements;
    if (el.empty()) return Value::Number(-1);
    int64_t from = (a.size() > 1) ? std::min<int64_t>(a[1].toInt32(), static_cast<int64_t>(el.size()) - 1)
                                  : static_cast<int64_t>(el.size()) - 1;
    if (from < 0) from += static_cast<int64_t>(el.size());
    for (int64_t i = from; i >= 0; --i) {
      if (Value::strictEquals(el[static_cast<size_t>(i)], a[0])) {
        return Value::Number(static_cast<double>(i));
      }
    }
    return Value::Number(-1);
  });
  defMethod(mArrayProto, "reduceRight", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty()) rt.throwError("TypeError", "Array.reduceRight requires callback");
    const auto& el = self.objVal->elements;
    int64_t idx = static_cast<int64_t>(el.size()) - 1;
    Value acc;
    if (a.size() >= 2) {
      acc = a[1];
    } else {
      if (el.empty()) rt.throwError("TypeError", "Reduce of empty array with no initial value");
      acc = el[static_cast<size_t>(idx--)];
    }
    for (; idx >= 0; --idx) {
      acc = rt.call(a[0], Value::Undefined(),
                    {acc, el[static_cast<size_t>(idx)], Value::Number(static_cast<double>(idx)), self});
    }
    return acc;
  });
  // ES2023 Change Array by Copy: toReversed(), toSorted(), toSpliced(), with()
  defMethod(mArrayProto, "toReversed", [](Runtime& rt, Value self, const std::vector<Value>&) {
    std::vector<Value> copy = self.isObject() ? self.objVal->elements : std::vector<Value>{};
    std::reverse(copy.begin(), copy.end());
    return Value::Object(rt.newArray(std::move(copy)));
  });
  defMethod(mArrayProto, "toSorted", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    std::vector<Value> copy = self.isObject() ? self.objVal->elements : std::vector<Value>{};
    bool hasCmp = (!a.empty() && a[0].isCallable());
    std::stable_sort(copy.begin(), copy.end(), [&](const Value& x, const Value& y) {
      if (hasCmp) return rt.call(a[0], Value::Undefined(), {x, y}).toNumber() < 0.0;
      return x.toString() < y.toString();
    });
    return Value::Object(rt.newArray(std::move(copy)));
  });
  defMethod(mArrayProto, "toSpliced", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    std::vector<Value> copy = self.isObject() ? self.objVal->elements : std::vector<Value>{};
    int32_t start = a.empty() ? 0 : ClampIndex(a[0].toNumber(), copy.size());
    int32_t delCount =
        (a.size() < 2)
            ? static_cast<int32_t>(copy.size()) - start
            : std::clamp<int32_t>(a[1].toInt32(), 0, static_cast<int32_t>(copy.size()) - start);
    copy.erase(copy.begin() + start, copy.begin() + start + delCount);
    if (a.size() > 2) copy.insert(copy.begin() + start, a.begin() + 2, a.end());
    return Value::Object(rt.newArray(std::move(copy)));
  });
  defMethod(mArrayProto, "with", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    std::vector<Value> copy = self.isObject() ? self.objVal->elements : std::vector<Value>{};
    int64_t n = static_cast<int64_t>(copy.size());
    int64_t idx = a.empty() ? 0 : a[0].toInt32();
    if (idx < 0) idx += n;
    if (idx < 0 || idx >= n) rt.throwError("RangeError", "Invalid index in Array.prototype.with");
    copy[static_cast<size_t>(idx)] = a.size() > 1 ? a[1] : Value::Undefined();
    return Value::Object(rt.newArray(std::move(copy)));
  });
  defMethod(mArrayProto, "keys", [](Runtime& rt, Value self, const std::vector<Value>&) {
    std::vector<Value> out;
    if (self.isObject()) {
      for (size_t i = 0; i < self.objVal->elements.size(); ++i) {
        out.push_back(Value::Number(static_cast<double>(i)));
      }
    }
    return Value::Object(rt.newArray(std::move(out)));
  });
  defMethod(mArrayProto, "values", [](Runtime& rt, Value self, const std::vector<Value>&) {
    return Value::Object(rt.newArray(self.isObject() ? self.objVal->elements : std::vector<Value>{}));
  });
  defMethod(mArrayProto, "entries", [](Runtime& rt, Value self, const std::vector<Value>&) {
    std::vector<Value> out;
    if (self.isObject()) {
      for (size_t i = 0; i < self.objVal->elements.size(); ++i) {
        out.push_back(Value::Object(rt.newArray({Value::Number(static_cast<double>(i)),
                                                 self.objVal->elements[i]})));
      }
    }
    return Value::Object(rt.newArray(std::move(out)));
  });

  JsObject* arrayCtor = newNativeFunction(
      "Array", [](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.size() == 1 && a[0].isNumber()) {
          size_t len = static_cast<size_t>(std::max(0.0, a[0].numVal));
          return Value::Object(rt.newArray(std::vector<Value>(len, Value::Undefined())));
        }
        return Value::Object(rt.newArray(a));
      });
  arrayCtor->defineData("prototype", Value::Object(mArrayProto), false, false, false);
  defMethod(arrayCtor, "isArray", [](Runtime&, Value, const std::vector<Value>& a) {
    return Value::Bool(!a.empty() && a[0].isObject() &&
                       a[0].objVal->kind() == ObjectKind::Array);
  });
  defMethod(arrayCtor, "from", [](Runtime& rt, Value, const std::vector<Value>& a) {
    std::vector<Value> out;
    if (!a.empty()) {
      out = rt.iterateToVector(a[0]);
      if (out.empty() && a[0].isObject()) {
        // Поддержка array-like объектов ({ length: N, 0: ... })
        size_t len = a[0].objVal->get("length", &rt, a[0].objVal).toUint32();
        for (size_t i = 0; i < len && i < 65536; ++i) {
          out.push_back(a[0].objVal->get(std::to_string(i), &rt, a[0].objVal));
        }
      }
      if (a.size() > 1 && a[1].isCallable()) {
        for (size_t i = 0; i < out.size(); ++i) {
          out[i] = rt.call(a[1], Value::Undefined(),
                           {out[i], Value::Number(static_cast<double>(i))});
        }
      }
    }
    return Value::Object(rt.newArray(std::move(out)));
  });
  defMethod(arrayCtor, "of", [](Runtime& rt, Value, const std::vector<Value>& a) {
    return Value::Object(rt.newArray(a));
  });
  defGlobal("Array", Value::Object(arrayCtor));

  //---------------------------------------------------------------------------
  // String.prototype & String
  //---------------------------------------------------------------------------
  defMethod(mStringProto, "charAt", [](Runtime&, Value self, const std::vector<Value>& a) {
    std::string s = self.toString();
    int32_t i = a.empty() ? 0 : a[0].toInt32();
    if (i < 0 || static_cast<size_t>(i) >= s.size()) return Value::String("");
    return Value::String(std::string(1, s[static_cast<size_t>(i)]));
  });
  defMethod(mStringProto, "charCodeAt", [](Runtime&, Value self, const std::vector<Value>& a) {
    std::string s = self.toString();
    int32_t i = a.empty() ? 0 : a[0].toInt32();
    if (i < 0 || static_cast<size_t>(i) >= s.size()) {
      return Value::Number(std::numeric_limits<double>::quiet_NaN());
    }
    return Value::Number(static_cast<unsigned char>(s[static_cast<size_t>(i)]));
  });
  defMethod(mStringProto, "slice", [](Runtime&, Value self, const std::vector<Value>& a) {
    std::string s = self.toString();
    int32_t st = a.empty() ? 0 : ClampIndex(a[0].toNumber(), s.size());
    int32_t en = (a.size() < 2 || a[1].isUndefined())
                     ? static_cast<int32_t>(s.size())
                     : ClampIndex(a[1].toNumber(), s.size());
    if (en <= st) return Value::String("");
    return Value::String(s.substr(static_cast<size_t>(st), static_cast<size_t>(en - st)));
  });
  defMethod(mStringProto, "substring", [](Runtime&, Value self, const std::vector<Value>& a) {
    std::string s = self.toString();
    int32_t st = a.empty() ? 0 : std::clamp<int32_t>(a[0].toInt32(), 0, static_cast<int32_t>(s.size()));
    int32_t en = (a.size() < 2 || a[1].isUndefined())
                     ? static_cast<int32_t>(s.size())
                     : std::clamp<int32_t>(a[1].toInt32(), 0, static_cast<int32_t>(s.size()));
    if (st > en) std::swap(st, en);
    return Value::String(s.substr(static_cast<size_t>(st), static_cast<size_t>(en - st)));
  });
  defMethod(mStringProto, "indexOf", [](Runtime&, Value self, const std::vector<Value>& a) {
    std::string s = self.toString();
    std::string needle = a.empty() ? "undefined" : a[0].toString();
    size_t from = a.size() > 1 ? static_cast<size_t>(std::max(0, a[1].toInt32())) : 0;
    size_t p = s.find(needle, from);
    return Value::Number(p == std::string::npos ? -1.0 : static_cast<double>(p));
  });
  defMethod(mStringProto, "lastIndexOf", [](Runtime&, Value self, const std::vector<Value>& a) {
    std::string s = self.toString();
    std::string needle = a.empty() ? "undefined" : a[0].toString();
    size_t p = s.rfind(needle);
    return Value::Number(p == std::string::npos ? -1.0 : static_cast<double>(p));
  });
  defMethod(mStringProto, "includes", [](Runtime&, Value self, const std::vector<Value>& a) {
    return Value::Bool(!a.empty() && self.toString().find(a[0].toString()) != std::string::npos);
  });
  defMethod(mStringProto, "startsWith", [](Runtime&, Value self, const std::vector<Value>& a) {
    std::string s = self.toString();
    std::string p = a.empty() ? "" : a[0].toString();
    return Value::Bool(s.size() >= p.size() && s.compare(0, p.size(), p) == 0);
  });
  defMethod(mStringProto, "endsWith", [](Runtime&, Value self, const std::vector<Value>& a) {
    std::string s = self.toString();
    std::string p = a.empty() ? "" : a[0].toString();
    return Value::Bool(s.size() >= p.size() &&
                       s.compare(s.size() - p.size(), p.size(), p) == 0);
  });
  defMethod(mStringProto, "toLowerCase", [](Runtime&, Value self, const std::vector<Value>&) {
    std::string s = self.toString();
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return Value::String(std::move(s));
  });
  defMethod(mStringProto, "toUpperCase", [](Runtime&, Value self, const std::vector<Value>&) {
    std::string s = self.toString();
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return Value::String(std::move(s));
  });
  defMethod(mStringProto, "trim", [](Runtime&, Value self, const std::vector<Value>&) {
    std::string s = self.toString();
    size_t l = 0;
    while (l < s.size() && std::isspace(static_cast<unsigned char>(s[l]))) ++l;
    size_t r = s.size();
    while (r > l && std::isspace(static_cast<unsigned char>(s[r - 1]))) --r;
    return Value::String(s.substr(l, r - l));
  });
  defMethod(mStringProto, "trimStart", [](Runtime&, Value self, const std::vector<Value>&) {
    std::string s = self.toString();
    size_t l = 0;
    while (l < s.size() && std::isspace(static_cast<unsigned char>(s[l]))) ++l;
    return Value::String(s.substr(l));
  });
  defMethod(mStringProto, "trimEnd", [](Runtime&, Value self, const std::vector<Value>&) {
    std::string s = self.toString();
    size_t r = s.size();
    while (r > 0 && std::isspace(static_cast<unsigned char>(s[r - 1]))) --r;
    return Value::String(s.substr(0, r));
  });
  defMethod(mStringProto, "at", [](Runtime&, Value self, const std::vector<Value>& a) {
    std::string s = self.toString();
    int64_t n = static_cast<int64_t>(s.size());
    int64_t i = a.empty() ? 0 : a[0].toInt32();
    if (i < 0) i += n;
    if (i < 0 || i >= n) return Value::Undefined();
    return Value::String(std::string(1, s[static_cast<size_t>(i)]));
  });
  defMethod(mStringProto, "concat", [](Runtime&, Value self, const std::vector<Value>& a) {
    std::string out = self.toString();
    for (const auto& v : a) out.append(v.toString());
    return Value::String(std::move(out));
  });
  defMethod(mStringProto, "search", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (a.empty()) return Value::Number(0);
    std::string s = self.toString();
    std::regex rx = (a[0].isObject() && a[0].objVal->kind() == ObjectKind::RegExp)
                        ? BuildStdRegex(*a[0].objVal)
                        : std::regex(a[0].toString());
    std::smatch m;
    return std::regex_search(s, m, rx) ? Value::Number(static_cast<double>(m.position()))
                                       : Value::Number(-1);
  });
  defMethod(mStringProto, "split", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    std::string s = self.toString();
    if (a.empty() || a[0].isUndefined()) return Value::Object(rt.newArray({Value::String(s)}));
    std::string sep = a[0].toString();
    std::vector<Value> parts;
    if (sep.empty()) {
      for (char c : s) parts.push_back(Value::String(std::string(1, c)));
    } else {
      size_t start = 0;
      while (true) {
        size_t p = s.find(sep, start);
        if (p == std::string::npos) {
          parts.push_back(Value::String(s.substr(start)));
          break;
        }
        parts.push_back(Value::String(s.substr(start, p - start)));
        start = p + sep.size();
      }
    }
    return Value::Object(rt.newArray(std::move(parts)));
  });
  defMethod(mStringProto, "replace", [](Runtime&, Value self, const std::vector<Value>& a) {
    std::string s = self.toString();
    if (a.size() < 2) return Value::String(s);
    std::string rep = a[1].toString();
    if (a[0].isObject() && a[0].objVal->kind() == ObjectKind::RegExp) {
      auto rx = BuildStdRegex(*a[0].objVal);
      auto fl = (a[0].objVal->regexFlags.find('g') != std::string::npos)
                    ? std::regex_constants::format_default
                    : std::regex_constants::format_first_only;
      return Value::String(std::regex_replace(s, rx, rep, fl));
    }
    std::string needle = a[0].toString();
    size_t p = s.find(needle);
    if (p != std::string::npos) s.replace(p, needle.size(), rep);
    return Value::String(std::move(s));
  });
  defMethod(mStringProto, "replaceAll", [](Runtime&, Value self, const std::vector<Value>& a) {
    std::string s = self.toString();
    if (a.size() < 2) return Value::String(s);
    std::string needle = a[0].toString();
    std::string rep = a[1].toString();
    if (needle.empty()) return Value::String(s);
    size_t pos = 0;
    while ((pos = s.find(needle, pos)) != std::string::npos) {
      s.replace(pos, needle.size(), rep);
      pos += rep.size();
    }
    return Value::String(std::move(s));
  });
  defMethod(mStringProto, "repeat", [](Runtime&, Value self, const std::vector<Value>& a) {
    int cnt = a.empty() ? 0 : std::max(0, a[0].toInt32());
    std::string s = self.toString(), out;
    out.reserve(s.size() * static_cast<size_t>(cnt));
    for (int i = 0; i < cnt; ++i) out.append(s);
    return Value::String(std::move(out));
  });
  defMethod(mStringProto, "padStart", [](Runtime&, Value self, const std::vector<Value>& a) {
    std::string s = self.toString();
    size_t target = a.empty() ? 0 : static_cast<size_t>(std::max(0, a[0].toInt32()));
    std::string pad = (a.size() > 1 && !a[1].isUndefined()) ? a[1].toString() : " ";
    if (s.size() >= target || pad.empty()) return Value::String(s);
    std::string pre;
    while (pre.size() + s.size() < target) pre.append(pad);
    pre.resize(target - s.size());
    return Value::String(pre + s);
  });
  defMethod(mStringProto, "padEnd", [](Runtime&, Value self, const std::vector<Value>& a) {
    std::string s = self.toString();
    size_t target = a.empty() ? 0 : static_cast<size_t>(std::max(0, a[0].toInt32()));
    std::string pad = (a.size() > 1 && !a[1].isUndefined()) ? a[1].toString() : " ";
    if (s.size() >= target || pad.empty()) return Value::String(s);
    while (s.size() < target) s.append(pad);
    s.resize(target);
    return Value::String(std::move(s));
  });
  defMethod(mStringProto, "match", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (a.empty()) return Value::Null();
    std::string s = self.toString();
    std::regex rx = (a[0].isObject() && a[0].objVal->kind() == ObjectKind::RegExp)
                        ? BuildStdRegex(*a[0].objVal)
                        : std::regex(a[0].toString());
    bool global = (a[0].isObject() && a[0].objVal->kind() == ObjectKind::RegExp &&
                   a[0].objVal->regexFlags.find('g') != std::string::npos);
    if (global) {
      std::vector<Value> matches;
      for (auto it = std::sregex_iterator(s.begin(), s.end(), rx);
           it != std::sregex_iterator(); ++it) {
        matches.push_back(Value::String(it->str()));
      }
      return matches.empty() ? Value::Null() : Value::Object(rt.newArray(std::move(matches)));
    }
    std::smatch m;
    if (!std::regex_search(s, m, rx)) return Value::Null();
    std::vector<Value> groups;
    for (size_t i = 0; i < m.size(); ++i) groups.push_back(Value::String(m[i].str()));
    return Value::Object(rt.newArray(std::move(groups)));
  });

  JsObject* stringCtor = newNativeFunction(
      "String", [](Runtime&, Value, const std::vector<Value>& a) {
        return Value::String(a.empty() ? "" : a[0].toString());
      });
  stringCtor->defineData("prototype", Value::Object(mStringProto), false, false, false);
  defMethod(stringCtor, "fromCharCode", [](Runtime&, Value, const std::vector<Value>& a) {
    std::string out;
    for (const auto& v : a) out.push_back(static_cast<char>(v.toUint32() & 0xFF));
    return Value::String(std::move(out));
  });
  defGlobal("String", Value::Object(stringCtor));

  //---------------------------------------------------------------------------
  // Number.prototype & Number
  //---------------------------------------------------------------------------
  defMethod(mNumberProto, "toFixed", [](Runtime&, Value self, const std::vector<Value>& a) {
    int digits = a.empty() ? 0 : std::clamp(a[0].toInt32(), 0, 20);
    char buf[128];
    std::snprintf(buf, sizeof(buf), "%.*f", digits, self.toNumber());
    return Value::String(buf);
  });
  defMethod(mNumberProto, "toString", [](Runtime&, Value self, const std::vector<Value>& a) {
    int radix = (a.empty() || a[0].isUndefined()) ? 10 : a[0].toInt32();
    if (radix == 10) return Value::String(self.toString());
    if (radix < 2 || radix > 36) return Value::String(self.toString());
    int64_t n = static_cast<int64_t>(std::trunc(self.toNumber()));
    bool neg = n < 0;
    uint64_t u = static_cast<uint64_t>(neg ? -n : n);
    static constexpr char kDig[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    std::string out;
    if (u == 0) out = "0";
    while (u > 0) {
      out.push_back(kDig[u % static_cast<uint64_t>(radix)]);
      u /= static_cast<uint64_t>(radix);
    }
    if (neg) out.push_back('-');
    std::reverse(out.begin(), out.end());
    return Value::String(std::move(out));
  });

  JsObject* numberCtor = newNativeFunction(
      "Number", [](Runtime&, Value, const std::vector<Value>& a) {
        return Value::Number(a.empty() ? 0.0 : a[0].toNumber());
      });
  numberCtor->defineData("prototype", Value::Object(mNumberProto), false, false, false);
  numberCtor->defineData("MAX_SAFE_INTEGER", Value::Number(9007199254740991.0));
  numberCtor->defineData("MIN_SAFE_INTEGER", Value::Number(-9007199254740991.0));
  numberCtor->defineData("EPSILON", Value::Number(std::numeric_limits<double>::epsilon()));
  defMethod(numberCtor, "isNaN", [](Runtime&, Value, const std::vector<Value>& a) {
    return Value::Bool(!a.empty() && a[0].isNumber() && std::isnan(a[0].numVal));
  });
  defMethod(numberCtor, "isFinite", [](Runtime&, Value, const std::vector<Value>& a) {
    return Value::Bool(!a.empty() && a[0].isNumber() && std::isfinite(a[0].numVal));
  });
  defMethod(numberCtor, "isInteger", [](Runtime&, Value, const std::vector<Value>& a) {
    return Value::Bool(!a.empty() && a[0].isNumber() && std::isfinite(a[0].numVal) &&
                       std::trunc(a[0].numVal) == a[0].numVal);
  });
  defMethod(numberCtor, "isSafeInteger", [](Runtime&, Value, const std::vector<Value>& a) {
    return Value::Bool(!a.empty() && a[0].isNumber() && std::isfinite(a[0].numVal) &&
                       std::trunc(a[0].numVal) == a[0].numVal &&
                       std::fabs(a[0].numVal) <= 9007199254740991.0);
  });
  defMethod(numberCtor, "parseInt", [](Runtime&, Value, const std::vector<Value>& a) {
    if (a.empty()) return Value::Number(std::numeric_limits<double>::quiet_NaN());
    std::string s = a[0].toString();
    int radix = (a.size() > 1 && !a[1].isUndefined()) ? a[1].toInt32() : 0;
    char* end = nullptr;
    long long v = std::strtoll(s.c_str(), &end, radix);
    return (end == s.c_str()) ? Value::Number(std::numeric_limits<double>::quiet_NaN())
                              : Value::Number(static_cast<double>(v));
  });
  defMethod(numberCtor, "parseFloat", [](Runtime&, Value, const std::vector<Value>& a) {
    if (a.empty()) return Value::Number(std::numeric_limits<double>::quiet_NaN());
    std::string s = a[0].toString();
    char* end = nullptr;
    double v = std::strtod(s.c_str(), &end);
    return (end == s.c_str()) ? Value::Number(std::numeric_limits<double>::quiet_NaN())
                              : Value::Number(v);
  });
  defGlobal("Number", Value::Object(numberCtor));

  JsObject* boolCtor = newNativeFunction(
      "Boolean", [](Runtime&, Value, const std::vector<Value>& a) {
        return Value::Bool(!a.empty() && a[0].toBoolean());
      });
  defGlobal("Boolean", Value::Object(boolCtor));

  //---------------------------------------------------------------------------
  // Math
  //---------------------------------------------------------------------------
  JsObject* mathObj = newObject();
  mathObj->defineData("PI", Value::Number(3.14159265358979323846));
  mathObj->defineData("E", Value::Number(2.71828182845904523536));
  mathObj->defineData("LN2", Value::Number(0.69314718055994530942));
  mathObj->defineData("SQRT2", Value::Number(1.41421356237309504880));
  auto math1 = [&](const std::string& nm, double (*fn)(double)) {
    defMethod(mathObj, nm, [fn](Runtime&, Value, const std::vector<Value>& a) {
      return Value::Number(a.empty() ? std::numeric_limits<double>::quiet_NaN()
                                     : fn(a[0].toNumber()));
    });
  };
  math1("abs", std::fabs);
  math1("floor", std::floor);
  math1("ceil", std::ceil);
  math1("round", std::round);
  math1("trunc", std::trunc);
  math1("sqrt", std::sqrt);
  math1("cbrt", std::cbrt);
  math1("sin", std::sin);
  math1("cos", std::cos);
  math1("tan", std::tan);
  math1("asin", std::asin);
  math1("acos", std::acos);
  math1("atan", std::atan);
  math1("log", std::log);
  math1("log2", std::log2);
  math1("log10", std::log10);
  math1("log1p", std::log1p);
  math1("exp", std::exp);
  math1("expm1", std::expm1);
  math1("sinh", std::sinh);
  math1("cosh", std::cosh);
  math1("tanh", std::tanh);
  defMethod(mathObj, "fround", [](Runtime&, Value, const std::vector<Value>& a) {
    return Value::Number(a.empty() ? std::numeric_limits<double>::quiet_NaN()
                                   : static_cast<double>(static_cast<float>(a[0].toNumber())));
  });
  defMethod(mathObj, "clz32", [](Runtime&, Value, const std::vector<Value>& a) {
    uint32_t u = a.empty() ? 0u : a[0].toUint32();
    if (u == 0u) return Value::Number(32.0);
    int n = 0;
    for (int b = 31; b >= 0; --b) {
      if ((u & (1u << b)) != 0u) break;
      ++n;
    }
    return Value::Number(static_cast<double>(n));
  });
  defMethod(mathObj, "pow", [](Runtime&, Value, const std::vector<Value>& a) {
    if (a.size() < 2) return Value::Number(std::numeric_limits<double>::quiet_NaN());
    return Value::Number(std::pow(a[0].toNumber(), a[1].toNumber()));
  });
  defMethod(mathObj, "atan2", [](Runtime&, Value, const std::vector<Value>& a) {
    if (a.size() < 2) return Value::Number(std::numeric_limits<double>::quiet_NaN());
    return Value::Number(std::atan2(a[0].toNumber(), a[1].toNumber()));
  });
  defMethod(mathObj, "min", [](Runtime&, Value, const std::vector<Value>& a) {
    double m = std::numeric_limits<double>::infinity();
    for (const auto& v : a) {
      double d = v.toNumber();
      if (std::isnan(d)) return Value::Number(d);
      if (d < m) m = d;
    }
    return Value::Number(m);
  });
  defMethod(mathObj, "max", [](Runtime&, Value, const std::vector<Value>& a) {
    double m = -std::numeric_limits<double>::infinity();
    for (const auto& v : a) {
      double d = v.toNumber();
      if (std::isnan(d)) return Value::Number(d);
      if (d > m) m = d;
    }
    return Value::Number(m);
  });
  defMethod(mathObj, "sign", [](Runtime&, Value, const std::vector<Value>& a) {
    double d = a.empty() ? std::numeric_limits<double>::quiet_NaN() : a[0].toNumber();
    if (std::isnan(d) || d == 0.0) return Value::Number(d);
    return Value::Number(d > 0.0 ? 1.0 : -1.0);
  });
  defMethod(mathObj, "hypot", [](Runtime&, Value, const std::vector<Value>& a) {
    double sum = 0.0;
    for (const auto& v : a) {
      double d = v.toNumber();
      sum += d * d;
    }
    return Value::Number(std::sqrt(sum));
  });
  defMethod(mathObj, "imul", [](Runtime&, Value, const std::vector<Value>& a) {
    int32_t x = a.size() > 0 ? a[0].toInt32() : 0;
    int32_t y = a.size() > 1 ? a[1].toInt32() : 0;
    return Value::Number(static_cast<double>(
        static_cast<int32_t>(static_cast<uint32_t>(x) * static_cast<uint32_t>(y))));
  });
  defMethod(mathObj, "random", [](Runtime&, Value, const std::vector<Value>&) {
    static thread_local std::mt19937_64 rng(0x5EED1234ULL);
    static thread_local std::uniform_real_distribution<double> dist(0.0, 1.0);
    return Value::Number(dist(rng));
  });
  defGlobal("Math", Value::Object(mathObj));

  //---------------------------------------------------------------------------
  // JSON
  //---------------------------------------------------------------------------
  JsObject* jsonObj = newObject();
  defMethod(jsonObj, "parse", [](Runtime& rt, Value, const std::vector<Value>& a) {
    return JsonParse(rt, a.empty() ? "" : a[0].toString());
  });
  defMethod(jsonObj, "stringify", [](Runtime& rt, Value, const std::vector<Value>& a) {
    if (a.empty()) return Value::Undefined();
    int indent = (a.size() >= 3 && a[2].isNumber()) ? a[2].toInt32() : 0;
    std::string s = JsonStringify(rt, a[0], indent);
    return s.empty() && a[0].isUndefined() ? Value::Undefined()
                                           : Value::String(std::move(s));
  });
  defGlobal("JSON", Value::Object(jsonObj));

  //---------------------------------------------------------------------------
  // Map & Set
  //---------------------------------------------------------------------------
  defMethod(mMapProto, "set", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject()) return self;
    Value k = a.size() > 0 ? a[0] : Value::Undefined();
    Value v = a.size() > 1 ? a[1] : Value::Undefined();
    for (auto& kv : self.objVal->mapEntries) {
      if (Value::sameValueZero(kv.first, k)) {
        kv.second = v;
        return self;
      }
    }
    self.objVal->mapEntries.emplace_back(k, v);
    return self;
  });
  defMethod(mMapProto, "get", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty()) return Value::Undefined();
    for (const auto& kv : self.objVal->mapEntries) {
      if (Value::sameValueZero(kv.first, a[0])) return kv.second;
    }
    return Value::Undefined();
  });
  defMethod(mMapProto, "has", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty()) return Value::Bool(false);
    for (const auto& kv : self.objVal->mapEntries) {
      if (Value::sameValueZero(kv.first, a[0])) return Value::Bool(true);
    }
    return Value::Bool(false);
  });
  defMethod(mMapProto, "delete", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty()) return Value::Bool(false);
    auto& e = self.objVal->mapEntries;
    for (auto it = e.begin(); it != e.end(); ++it) {
      if (Value::sameValueZero(it->first, a[0])) {
        e.erase(it);
        return Value::Bool(true);
      }
    }
    return Value::Bool(false);
  });
  defMethod(mMapProto, "clear", [](Runtime&, Value self, const std::vector<Value>&) {
    if (self.isObject()) self.objVal->mapEntries.clear();
    return Value::Undefined();
  });
  defMethod(mMapProto, "forEach", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (self.isObject() && !a.empty() && a[0].isCallable()) {
      auto snap = self.objVal->mapEntries;
      for (const auto& [k, v] : snap) rt.call(a[0], Value::Undefined(), {v, k, self});
    }
    return Value::Undefined();
  });
  defMethod(mMapProto, "keys", [](Runtime& rt, Value self, const std::vector<Value>&) {
    std::vector<Value> out;
    if (self.isObject()) {
      for (const auto& [k, _] : self.objVal->mapEntries) out.push_back(k);
    }
    return Value::Object(rt.newArray(std::move(out)));
  });
  defMethod(mMapProto, "values", [](Runtime& rt, Value self, const std::vector<Value>&) {
    std::vector<Value> out;
    if (self.isObject()) {
      for (const auto& [_, v] : self.objVal->mapEntries) out.push_back(v);
    }
    return Value::Object(rt.newArray(std::move(out)));
  });
  defMethod(mMapProto, "entries", [](Runtime& rt, Value self, const std::vector<Value>&) {
    std::vector<Value> out;
    if (self.isObject()) {
      for (const auto& [k, v] : self.objVal->mapEntries) {
        out.push_back(Value::Object(rt.newArray({k, v})));
      }
    }
    return Value::Object(rt.newArray(std::move(out)));
  });
  JsObject* mapCtor = newNativeFunction("Map", [](Runtime& rt, Value, const std::vector<Value>& a) {
    auto* m = rt.heap().allocate<JsObject>(ObjectKind::Map, rt.mapProto());
    if (!a.empty() && a[0].isObject() && a[0].objVal->kind() == ObjectKind::Array) {
      for (const auto& pair : a[0].objVal->elements) {
        if (pair.isObject() && pair.objVal->elements.size() >= 2) {
          m->mapEntries.emplace_back(pair.objVal->elements[0], pair.objVal->elements[1]);
        }
      }
    }
    return Value::Object(m);
  });
  mapCtor->defineData("prototype", Value::Object(mMapProto), false, false, false);
  defGlobal("Map", Value::Object(mapCtor));

  defMethod(mSetProto, "add", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject()) return self;
    Value v = a.empty() ? Value::Undefined() : a[0];
    for (const auto& x : self.objVal->setEntries) {
      if (Value::sameValueZero(x, v)) return self;
    }
    self.objVal->setEntries.push_back(v);
    return self;
  });
  defMethod(mSetProto, "has", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty()) return Value::Bool(false);
    for (const auto& x : self.objVal->setEntries) {
      if (Value::sameValueZero(x, a[0])) return Value::Bool(true);
    }
    return Value::Bool(false);
  });
  defMethod(mSetProto, "delete", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty()) return Value::Bool(false);
    auto& e = self.objVal->setEntries;
    for (auto it = e.begin(); it != e.end(); ++it) {
      if (Value::sameValueZero(*it, a[0])) {
        e.erase(it);
        return Value::Bool(true);
      }
    }
    return Value::Bool(false);
  });
  defMethod(mSetProto, "clear", [](Runtime&, Value self, const std::vector<Value>&) {
    if (self.isObject()) self.objVal->setEntries.clear();
    return Value::Undefined();
  });
  defMethod(mSetProto, "forEach", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (self.isObject() && !a.empty() && a[0].isCallable()) {
      auto snap = self.objVal->setEntries;
      for (const auto& v : snap) rt.call(a[0], Value::Undefined(), {v, v, self});
    }
    return Value::Undefined();
  });
  defMethod(mSetProto, "values", [](Runtime& rt, Value self, const std::vector<Value>&) {
    return Value::Object(rt.newArray(self.isObject() ? self.objVal->setEntries : std::vector<Value>{}));
  });
  defMethod(mSetProto, "keys", [](Runtime& rt, Value self, const std::vector<Value>&) {
    return Value::Object(rt.newArray(self.isObject() ? self.objVal->setEntries : std::vector<Value>{}));
  });
  defMethod(mSetProto, "entries", [](Runtime& rt, Value self, const std::vector<Value>&) {
    std::vector<Value> out;
    if (self.isObject()) {
      for (const auto& v : self.objVal->setEntries) {
        out.push_back(Value::Object(rt.newArray({v, v})));
      }
    }
    return Value::Object(rt.newArray(std::move(out)));
  });
  JsObject* setCtor = newNativeFunction("Set", [](Runtime& rt, Value, const std::vector<Value>& a) {
    auto* s = rt.heap().allocate<JsObject>(ObjectKind::Set, rt.setProto());
    if (!a.empty() && a[0].isObject() && a[0].objVal->kind() == ObjectKind::Array) {
      for (const auto& el : a[0].objVal->elements) {
        bool dup = false;
        for (const auto& x : s->setEntries) {
          if (Value::sameValueZero(x, el)) { dup = true; break; }
        }
        if (!dup) s->setEntries.push_back(el);
      }
    }
    return Value::Object(s);
  });
  setCtor->defineData("prototype", Value::Object(mSetProto), false, false, false);
  defGlobal("Set", Value::Object(setCtor));

  //---------------------------------------------------------------------------
  // RegExp
  //---------------------------------------------------------------------------
  defMethod(mRegExpProto, "test", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || self.objVal->kind() != ObjectKind::RegExp) {
      return Value::Bool(false);
    }
    std::string s = a.empty() ? "" : a[0].toString();
    return Value::Bool(std::regex_search(s, BuildStdRegex(*self.objVal)));
  });
  defMethod(mRegExpProto, "exec", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || self.objVal->kind() != ObjectKind::RegExp) {
      return Value::Null();
    }
    std::string s = a.empty() ? "" : a[0].toString();
    std::smatch m;
    if (!std::regex_search(s, m, BuildStdRegex(*self.objVal))) return Value::Null();
    std::vector<Value> groups;
    for (size_t i = 0; i < m.size(); ++i) groups.push_back(Value::String(m[i].str()));
    JsObject* arr = rt.newArray(std::move(groups));
    arr->defineData("index", Value::Number(static_cast<double>(m.position())));
    return Value::Object(arr);
  });
  JsObject* reCtor = newNativeFunction("RegExp", [](Runtime& rt, Value, const std::vector<Value>& a) {
    std::string pat = a.size() > 0 ? a[0].toString() : "";
    std::string flg = a.size() > 1 ? a[1].toString() : "";
    return Value::Object(rt.newRegExp(std::move(pat), std::move(flg)));
  });
  reCtor->defineData("prototype", Value::Object(mRegExpProto), false, false, false);
  defGlobal("RegExp", Value::Object(reCtor));

  //---------------------------------------------------------------------------
  // Date
  //---------------------------------------------------------------------------
  defMethod(mDateProto, "getTime", [](Runtime&, Value self, const std::vector<Value>&) {
    return Value::Number(self.isObject() ? self.objVal->timestampMs : 0.0);
  });
  defMethod(mDateProto, "toISOString", [](Runtime&, Value self, const std::vector<Value>&) {
    int64_t ms = self.isObject() ? static_cast<int64_t>(self.objVal->timestampMs) : 0;
    std::time_t secs = static_cast<std::time_t>(ms / 1000);
    std::tm utc{};
    gmtime_r(&secs, &utc);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
                  utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday,
                  utc.tm_hour, utc.tm_min, utc.tm_sec,
                  static_cast<int>(std::abs(ms % 1000)));
    return Value::String(buf);
  });
  JsObject* dateCtor = newNativeFunction("Date", [](Runtime& rt, Value, const std::vector<Value>& a) {
    auto* d = rt.heap().allocate<JsObject>(ObjectKind::Date, rt.dateProto());
    if (!a.empty() && a[0].isNumber()) {
      d->timestampMs = a[0].numVal;
    } else {
      auto now = std::chrono::system_clock::now();
      d->timestampMs = static_cast<double>(
          std::chrono::duration_cast<std::chrono::milliseconds>(
              now.time_since_epoch()).count());
    }
    return Value::Object(d);
  });
  dateCtor->defineData("prototype", Value::Object(mDateProto), false, false, false);
  defMethod(dateCtor, "now", [](Runtime&, Value, const std::vector<Value>&) {
    auto now = std::chrono::system_clock::now();
    return Value::Number(static_cast<double>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            now.time_since_epoch()).count()));
  });
  defGlobal("Date", Value::Object(dateCtor));

  //---------------------------------------------------------------------------
  // Error классы
  //---------------------------------------------------------------------------
  for (const char* errName : {"Error", "TypeError", "ReferenceError",
                              "RangeError", "SyntaxError", "URIError", "EvalError"}) {
    std::string nm(errName);
    JsObject* ctor = newNativeFunction(
        nm, [nm](Runtime& rt, Value, const std::vector<Value>& a) {
          return Value::Object(rt.newError(nm, a.empty() ? "" : a[0].toString()));
        });
    ctor->defineData("prototype", Value::Object(mErrorProto), false, false, false);
    defGlobal(nm, Value::Object(ctor));
  }
  {
    JsObject* aggCtor = newNativeFunction(
        "AggregateError", [](Runtime& rt, Value, const std::vector<Value>& a) {
          JsObject* err = rt.newError("AggregateError", a.size() > 1 ? a[1].toString() : "");
          std::vector<Value> errs = a.empty() ? std::vector<Value>{} : rt.iterateToVector(a[0]);
          err->defineData("errors", Value::Object(rt.newArray(std::move(errs))));
          return Value::Object(err);
        });
    aggCtor->defineData("prototype", Value::Object(mErrorProto), false, false, false);
    defGlobal("AggregateError", Value::Object(aggCtor));
  }

  //---------------------------------------------------------------------------
  // Promise
  //---------------------------------------------------------------------------
  defMethod(mPromiseProto, "then", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || self.objVal->kind() != ObjectKind::Promise) {
      rt.throwError("TypeError", "Promise.prototype.then called on non-Promise");
    }
    JsObject* onFul = (a.size() > 0 && a[0].isCallable()) ? a[0].objVal : nullptr;
    JsObject* onRej = (a.size() > 1 && a[1].isCallable()) ? a[1].objVal : nullptr;
    return Value::Object(rt.thenPromise(self.objVal, onFul, onRej));
  });
  defMethod(mPromiseProto, "catch", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || self.objVal->kind() != ObjectKind::Promise) {
      rt.throwError("TypeError", "Promise.prototype.catch called on non-Promise");
    }
    JsObject* onRej = (a.size() > 0 && a[0].isCallable()) ? a[0].objVal : nullptr;
    return Value::Object(rt.thenPromise(self.objVal, nullptr, onRej));
  });
  defMethod(mPromiseProto, "finally", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || self.objVal->kind() != ObjectKind::Promise) {
      rt.throwError("TypeError", "Promise.prototype.finally called on non-Promise");
    }
    JsObject* cb = (a.size() > 0 && a[0].isCallable()) ? a[0].objVal : nullptr;
    auto* wrapFul = rt.newNativeFunction("", [cb](Runtime& r, Value, const std::vector<Value>& args) {
      if (cb) r.call(Value::Object(cb), Value::Undefined(), {});
      return args.empty() ? Value::Undefined() : args[0];
    });
    auto* wrapRej = rt.newNativeFunction("", [cb](Runtime& r, Value, const std::vector<Value>& args) -> Value {
      if (cb) r.call(Value::Object(cb), Value::Undefined(), {});
      throw JsException{args.empty() ? Value::Undefined() : args[0]};
    });
    return Value::Object(rt.thenPromise(self.objVal, wrapFul, wrapRej));
  });

  JsObject* promiseCtor = newNativeFunction(
      "Promise", [](Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* p = rt.newPromise();
        if (!a.empty() && a[0].isCallable()) {
          auto* resFn = rt.newNativeFunction("resolve", [p](Runtime& r, Value, const std::vector<Value>& args) {
            r.resolvePromise(p, args.empty() ? Value::Undefined() : args[0]);
            return Value::Undefined();
          });
          auto* rejFn = rt.newNativeFunction("reject", [p](Runtime& r, Value, const std::vector<Value>& args) {
            r.rejectPromise(p, args.empty() ? Value::Undefined() : args[0]);
            return Value::Undefined();
          });
          try {
            rt.call(a[0], Value::Undefined(), {Value::Object(resFn), Value::Object(rejFn)});
          } catch (const JsException& ex) {
            rt.rejectPromise(p, ex.thrown);
          }
        }
        return Value::Object(p);
      });
  promiseCtor->defineData("prototype", Value::Object(mPromiseProto), false, false, false);
  defMethod(promiseCtor, "resolve", [](Runtime& rt, Value, const std::vector<Value>& a) {
    if (!a.empty() && a[0].isObject() && a[0].objVal->kind() == ObjectKind::Promise) return a[0];
    JsObject* p = rt.newPromise();
    rt.resolvePromise(p, a.empty() ? Value::Undefined() : a[0]);
    return Value::Object(p);
  });
  defMethod(promiseCtor, "reject", [](Runtime& rt, Value, const std::vector<Value>& a) {
    JsObject* p = rt.newPromise();
    rt.rejectPromise(p, a.empty() ? Value::Undefined() : a[0]);
    return Value::Object(p);
  });
  defMethod(promiseCtor, "all", [](Runtime& rt, Value, const std::vector<Value>& a) {
    JsObject* outP = rt.newPromise();
    if (a.empty() || !a[0].isObject() || a[0].objVal->kind() != ObjectKind::Array) {
      rt.resolvePromise(outP, Value::Object(rt.newArray()));
      return Value::Object(outP);
    }
    const auto& items = a[0].objVal->elements;
    if (items.empty()) {
      rt.resolvePromise(outP, Value::Object(rt.newArray()));
      return Value::Object(outP);
    }
    auto results = std::make_shared<std::vector<Value>>(items.size(), Value::Undefined());
    auto remaining = std::make_shared<size_t>(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
      JsObject* p = (items[i].isObject() && items[i].objVal->kind() == ObjectKind::Promise)
                        ? items[i].objVal
                        : [&]() {
                            JsObject* np = rt.newPromise();
                            rt.resolvePromise(np, items[i]);
                            return np;
                          }();
      auto* onFul = rt.newNativeFunction("", [outP, results, remaining, i](
                                                 Runtime& r, Value, const std::vector<Value>& args) {
        (*results)[i] = args.empty() ? Value::Undefined() : args[0];
        if (--(*remaining) == 0) {
          r.resolvePromise(outP, Value::Object(r.newArray(*results)));
        }
        return Value::Undefined();
      });
      auto* onRej = rt.newNativeFunction("", [outP](Runtime& r, Value, const std::vector<Value>& args) {
        r.rejectPromise(outP, args.empty() ? Value::Undefined() : args[0]);
        return Value::Undefined();
      });
      rt.thenPromise(p, onFul, onRej);
    }
    return Value::Object(outP);
  });
  defMethod(promiseCtor, "race", [](Runtime& rt, Value, const std::vector<Value>& a) {
    JsObject* outP = rt.newPromise();
    if (a.empty()) return Value::Object(outP);
    for (const auto& item : rt.iterateToVector(a[0])) {
      JsObject* p = (item.isObject() && item.objVal->kind() == ObjectKind::Promise)
                        ? item.objVal
                        : [&]() {
                            JsObject* np = rt.newPromise();
                            rt.resolvePromise(np, item);
                            return np;
                          }();
      auto* onFul = rt.newNativeFunction("", [outP](Runtime& r, Value, const std::vector<Value>& args) {
        r.resolvePromise(outP, args.empty() ? Value::Undefined() : args[0]);
        return Value::Undefined();
      });
      auto* onRej = rt.newNativeFunction("", [outP](Runtime& r, Value, const std::vector<Value>& args) {
        r.rejectPromise(outP, args.empty() ? Value::Undefined() : args[0]);
        return Value::Undefined();
      });
      rt.thenPromise(p, onFul, onRej);
    }
    return Value::Object(outP);
  });
  defMethod(promiseCtor, "allSettled", [](Runtime& rt, Value, const std::vector<Value>& a) {
    JsObject* outP = rt.newPromise();
    auto items = a.empty() ? std::vector<Value>{} : rt.iterateToVector(a[0]);
    if (items.empty()) {
      rt.resolvePromise(outP, Value::Object(rt.newArray()));
      return Value::Object(outP);
    }
    auto results = std::make_shared<std::vector<Value>>(items.size(), Value::Undefined());
    auto remaining = std::make_shared<size_t>(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
      JsObject* p = (items[i].isObject() && items[i].objVal->kind() == ObjectKind::Promise)
                        ? items[i].objVal
                        : [&]() {
                            JsObject* np = rt.newPromise();
                            rt.resolvePromise(np, items[i]);
                            return np;
                          }();
      auto* onFul = rt.newNativeFunction("", [outP, results, remaining, i](
                                                 Runtime& r, Value, const std::vector<Value>& args) {
        JsObject* rec = r.newObject();
        rec->defineData("status", Value::String("fulfilled"));
        rec->defineData("value", args.empty() ? Value::Undefined() : args[0]);
        (*results)[i] = Value::Object(rec);
        if (--(*remaining) == 0) r.resolvePromise(outP, Value::Object(r.newArray(*results)));
        return Value::Undefined();
      });
      auto* onRej = rt.newNativeFunction("", [outP, results, remaining, i](
                                                 Runtime& r, Value, const std::vector<Value>& args) {
        JsObject* rec = r.newObject();
        rec->defineData("status", Value::String("rejected"));
        rec->defineData("reason", args.empty() ? Value::Undefined() : args[0]);
        (*results)[i] = Value::Object(rec);
        if (--(*remaining) == 0) r.resolvePromise(outP, Value::Object(r.newArray(*results)));
        return Value::Undefined();
      });
      rt.thenPromise(p, onFul, onRej);
    }
    return Value::Object(outP);
  });
  defMethod(promiseCtor, "any", [](Runtime& rt, Value, const std::vector<Value>& a) {
    JsObject* outP = rt.newPromise();
    auto items = a.empty() ? std::vector<Value>{} : rt.iterateToVector(a[0]);
    if (items.empty()) {
      JsObject* err = rt.newError("AggregateError", "All promises were rejected");
      err->defineData("errors", Value::Object(rt.newArray()));
      rt.rejectPromise(outP, Value::Object(err));
      return Value::Object(outP);
    }
    auto errors = std::make_shared<std::vector<Value>>(items.size(), Value::Undefined());
    auto remaining = std::make_shared<size_t>(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
      JsObject* p = (items[i].isObject() && items[i].objVal->kind() == ObjectKind::Promise)
                        ? items[i].objVal
                        : [&]() {
                            JsObject* np = rt.newPromise();
                            rt.resolvePromise(np, items[i]);
                            return np;
                          }();
      auto* onFul = rt.newNativeFunction("", [outP](Runtime& r, Value, const std::vector<Value>& args) {
        r.resolvePromise(outP, args.empty() ? Value::Undefined() : args[0]);
        return Value::Undefined();
      });
      auto* onRej = rt.newNativeFunction("", [outP, errors, remaining, i](
                                                 Runtime& r, Value, const std::vector<Value>& args) {
        (*errors)[i] = args.empty() ? Value::Undefined() : args[0];
        if (--(*remaining) == 0) {
          JsObject* err = r.newError("AggregateError", "All promises were rejected");
          err->defineData("errors", Value::Object(r.newArray(*errors)));
          r.rejectPromise(outP, Value::Object(err));
        }
        return Value::Undefined();
      });
      rt.thenPromise(p, onFul, onRej);
    }
    return Value::Object(outP);
  });
  defMethod(promiseCtor, "withResolvers", [](Runtime& rt, Value, const std::vector<Value>&) {
    JsObject* p = rt.newPromise();
    auto* resFn = rt.newNativeFunction("resolve", [p](Runtime& r, Value, const std::vector<Value>& args) {
      r.resolvePromise(p, args.empty() ? Value::Undefined() : args[0]);
      return Value::Undefined();
    });
    auto* rejFn = rt.newNativeFunction("reject", [p](Runtime& r, Value, const std::vector<Value>& args) {
      r.rejectPromise(p, args.empty() ? Value::Undefined() : args[0]);
      return Value::Undefined();
    });
    JsObject* obj = rt.newObject();
    obj->defineData("promise", Value::Object(p));
    obj->defineData("resolve", Value::Object(resFn));
    obj->defineData("reject", Value::Object(rejFn));
    return Value::Object(obj);
  });
  defGlobal("Promise", Value::Object(promiseCtor));

  //---------------------------------------------------------------------------
  // TypedArray.prototype и конструкторы
  //---------------------------------------------------------------------------
  defMethod(mTypedArrayProto, "slice", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || self.objVal->kind() != ObjectKind::TypedArray) {
      return Value::Object(rt.newTypedArray(TypedArrayKind::Uint8, 0));
    }
    size_t len = self.objVal->get("length", &rt, self.objVal).toUint32();
    int32_t s = a.empty() ? 0 : ClampIndex(a[0].toNumber(), len);
    int32_t e = (a.size() < 2 || a[1].isUndefined()) ? static_cast<int32_t>(len)
                                                     : ClampIndex(a[1].toNumber(), len);
    size_t outLen = e > s ? static_cast<size_t>(e - s) : 0;
    JsObject* out = rt.newTypedArray(self.objVal->typedArrayKind, outLen);
    for (size_t i = 0; i < outLen; ++i) {
      out->set(std::to_string(i),
               self.objVal->get(std::to_string(static_cast<size_t>(s) + i), &rt, self.objVal),
               &rt, out);
    }
    return Value::Object(out);
  });
  defMethod(mTypedArrayProto, "subarray", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    return rt.call(rt.typedArrayProto()->get("slice", &rt, rt.typedArrayProto()), self, a);
  });
  defMethod(mTypedArrayProto, "fill", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty()) return self;
    size_t len = self.objVal->get("length", &rt, self.objVal).toUint32();
    int32_t s = a.size() > 1 ? ClampIndex(a[1].toNumber(), len) : 0;
    int32_t e = (a.size() > 2 && !a[2].isUndefined()) ? ClampIndex(a[2].toNumber(), len)
                                                      : static_cast<int32_t>(len);
    for (int32_t i = s; i < e; ++i) {
      self.objVal->set(std::to_string(i), a[0], &rt, self.objVal);
    }
    return self;
  });
  defMethod(mTypedArrayProto, "set", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty()) return Value::Undefined();
    auto vals = rt.iterateToVector(a[0]);
    size_t offset = a.size() > 1 ? static_cast<size_t>(std::max(0, a[1].toInt32())) : 0;
    for (size_t i = 0; i < vals.size(); ++i) {
      self.objVal->set(std::to_string(offset + i), vals[i], &rt, self.objVal);
    }
    return Value::Undefined();
  });
  defMethod(mTypedArrayProto, "map", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty() || !a[0].isCallable()) {
      return Value::Object(rt.newTypedArray(TypedArrayKind::Uint8, 0));
    }
    size_t len = self.objVal->get("length", &rt, self.objVal).toUint32();
    JsObject* out = rt.newTypedArray(self.objVal->typedArrayKind, len);
    for (size_t i = 0; i < len; ++i) {
      Value v = self.objVal->get(std::to_string(i), &rt, self.objVal);
      Value mv = rt.call(a[0], Value::Undefined(), {v, Value::Number(static_cast<double>(i)), self});
      out->set(std::to_string(i), mv, &rt, out);
    }
    return Value::Object(out);
  });
  defMethod(mTypedArrayProto, "reduce", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty() || !a[0].isCallable()) {
      rt.throwError("TypeError", "TypedArray.reduce requires callback");
    }
    size_t len = self.objVal->get("length", &rt, self.objVal).toUint32();
    size_t start = 0;
    Value acc;
    if (a.size() >= 2) {
      acc = a[1];
    } else {
      if (len == 0) rt.throwError("TypeError", "Reduce of empty TypedArray");
      acc = self.objVal->get("0", &rt, self.objVal);
      start = 1;
    }
    for (size_t i = start; i < len; ++i) {
      acc = rt.call(a[0], Value::Undefined(),
                    {acc, self.objVal->get(std::to_string(i), &rt, self.objVal),
                     Value::Number(static_cast<double>(i)), self});
    }
    return acc;
  });

  auto defTypedArray = [&](const std::string& name, TypedArrayKind kind) {
    JsObject* ctor = newNativeFunction(
        name, [kind](Runtime& rt, Value, const std::vector<Value>& a) {
          if (!a.empty() && a[0].isObject()) {
            auto elems = rt.iterateToVector(a[0]);
            JsObject* ta = rt.newTypedArray(kind, elems.size());
            for (size_t i = 0; i < elems.size(); ++i) {
              ta->set(std::to_string(i), elems[i], &rt, ta);
            }
            return Value::Object(ta);
          }
          size_t len = a.empty() ? 0 : static_cast<size_t>(std::max(0, a[0].toInt32()));
          return Value::Object(rt.newTypedArray(kind, len));
        });
    ctor->defineData("prototype", Value::Object(mTypedArrayProto), false, false, false);
    defGlobal(name, Value::Object(ctor));
  };
  defTypedArray("Uint8Array", TypedArrayKind::Uint8);
  defTypedArray("Int8Array", TypedArrayKind::Int8);
  defTypedArray("Uint8ClampedArray", TypedArrayKind::Uint8Clamped);
  defTypedArray("Int16Array", TypedArrayKind::Int16);
  defTypedArray("Uint16Array", TypedArrayKind::Uint16);
  defTypedArray("Int32Array", TypedArrayKind::Int32);
  defTypedArray("Uint32Array", TypedArrayKind::Uint32);
  defTypedArray("Float32Array", TypedArrayKind::Float32);
  defTypedArray("Float64Array", TypedArrayKind::Float64);
  defTypedArray("BigInt64Array", TypedArrayKind::BigInt64);
  defTypedArray("BigUint64Array", TypedArrayKind::BigUint64);

  //---------------------------------------------------------------------------
  // BigInt (ES2020: BigInt(), BigInt.asIntN, BigInt.asUintN, BigInt.prototype)
  //---------------------------------------------------------------------------
  defMethod(mBigIntProto, "toString", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    if (!self.isBigInt()) rt.throwError("TypeError", "BigInt.prototype.toString requires a BigInt");
    int radix = a.empty() || a[0].isUndefined() ? 10 : a[0].toInt32();
    if (radix < 2 || radix > 36) {
      rt.throwError("RangeError", "toString() radix argument must be between 2 and 36");
    }
    return Value::String(self.bigIntVal->toString(radix));
  });
  defMethod(mBigIntProto, "valueOf", [](Runtime& rt, Value self, const std::vector<Value>&) {
    if (!self.isBigInt()) rt.throwError("TypeError", "BigInt.prototype.valueOf requires a BigInt");
    return self;
  });

  JsObject* bigIntCtor = newNativeFunction(
      "BigInt", [](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty()) rt.throwError("TypeError", "Cannot convert undefined to a BigInt");
        const Value& v = a[0];
        if (v.isBigInt()) return v;
        if (v.isBool()) return Value::BigIntVal(BigInt(v.boolVal ? 1 : 0));
        if (v.isNumber()) {
          auto bi = BigInt::fromDoubleExact(v.numVal);
          if (!bi.has_value()) {
            rt.throwError("RangeError", "The number cannot be converted to a BigInt because it is not an integer");
          }
          return Value::BigIntVal(std::move(*bi));
        }
        if (v.isString() || v.isObject()) {
          auto bi = BigInt::parse(v.toString(), false);
          if (!bi.has_value()) {
            rt.throwError("SyntaxError", "Cannot convert " + v.toString() + " to a BigInt");
          }
          return Value::BigIntVal(std::move(*bi));
        }
        rt.throwError("TypeError", "Cannot convert value to a BigInt");
      });
  bigIntCtor->defineData("prototype", Value::Object(mBigIntProto), false, false, false);
  defMethod(bigIntCtor, "asUintN", [](Runtime& rt, Value, const std::vector<Value>& a) {
    if (a.size() < 2 || !a[1].isBigInt()) {
      rt.throwError("TypeError", "BigInt.asUintN requires (bits, bigint)");
    }
    double bitsD = a[0].toNumber();
    if (!std::isfinite(bitsD) || bitsD < 0.0 || bitsD > 65536.0) {
      rt.throwError("RangeError", "Invalid bit width");
    }
    return Value::BigIntVal(BigInt::asUintN(static_cast<uint64_t>(bitsD), *a[1].bigIntVal));
  });
  defMethod(bigIntCtor, "asIntN", [](Runtime& rt, Value, const std::vector<Value>& a) {
    if (a.size() < 2 || !a[1].isBigInt()) {
      rt.throwError("TypeError", "BigInt.asIntN requires (bits, bigint)");
    }
    double bitsD = a[0].toNumber();
    if (!std::isfinite(bitsD) || bitsD < 0.0 || bitsD > 65536.0) {
      rt.throwError("RangeError", "Invalid bit width");
    }
    return Value::BigIntVal(BigInt::asIntN(static_cast<uint64_t>(bitsD), *a[1].bigIntVal));
  });
  defGlobal("BigInt", Value::Object(bigIntCtor));

  //---------------------------------------------------------------------------
  // Generator.prototype (ES2015: next, return, throw, [Symbol.iterator])
  //---------------------------------------------------------------------------
  defMethod(mGeneratorProto, "next", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    return rt.resumeGenerator(self.isObject() ? self.objVal : nullptr,
                              Runtime::GenResumeKind::Next,
                              a.empty() ? Value::Undefined() : a[0]);
  });
  defMethod(mGeneratorProto, "return", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    return rt.resumeGenerator(self.isObject() ? self.objVal : nullptr,
                              Runtime::GenResumeKind::Return,
                              a.empty() ? Value::Undefined() : a[0]);
  });
  defMethod(mGeneratorProto, "throw", [](Runtime& rt, Value self, const std::vector<Value>& a) {
    return rt.resumeGenerator(self.isObject() ? self.objVal : nullptr,
                              Runtime::GenResumeKind::Throw,
                              a.empty() ? Value::Undefined() : a[0]);
  });
  mGeneratorProto->defineData(
      "Symbol(Symbol.iterator)",
      Value::Object(newNativeFunction("[Symbol.iterator]",
                                      [](Runtime&, Value self, const std::vector<Value>&) {
                                        return self;
                                      })),
      true, false, true);
  mGeneratorProto->defineData("Symbol(Symbol.toStringTag)", Value::String("Generator"),
                              false, false, true);

  //---------------------------------------------------------------------------
  // Symbol (well-known Symbol.iterator / Symbol.toStringTag + Symbol.for / keyFor)
  //---------------------------------------------------------------------------
  JsObject* symCtor = newNativeFunction(
      "Symbol", [this](Runtime&, Value, const std::vector<Value>& a) {
        return Value::Symbol(mNextSymbolId++, a.empty() ? "" : a[0].toString());
      });
  symCtor->defineData("iterator", Value::Symbol(1, "Symbol.iterator"), false, false, false);
  symCtor->defineData("toStringTag", Value::Symbol(2, "Symbol.toStringTag"), false, false, false);
  defMethod(symCtor, "for", [this](Runtime&, Value, const std::vector<Value>& a) {
    std::string key = a.empty() ? "undefined" : a[0].toString();
    auto it = mSymbolRegistry.find(key);
    if (it != mSymbolRegistry.end()) return Value::Symbol(it->second, key);
    uint64_t id = mNextSymbolId++;
    mSymbolRegistry[key] = id;
    return Value::Symbol(id, key);
  });
  defMethod(symCtor, "keyFor", [this](Runtime&, Value, const std::vector<Value>& a) {
    if (a.empty() || !a[0].isSymbol()) return Value::Undefined();
    for (const auto& [k, id] : mSymbolRegistry) {
      if (id == a[0].symId) return Value::String(k);
    }
    return Value::Undefined();
  });
  defGlobal("Symbol", Value::Object(symCtor));

  //---------------------------------------------------------------------------
  // ES6 Proxy & Reflect
  //---------------------------------------------------------------------------
  defGlobal("Proxy", Value::Object(newNativeFunction(
      "Proxy", [](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.size() < 2 || !a[0].isObject() || !a[1].isObject()) {
          rt.throwError("TypeError", "Cannot create proxy with a non-object as target or handler");
        }
        auto* px = rt.heap().allocate<JsObject>(ObjectKind::Proxy, a[0].objVal->prototype());
        px->proxyTarget = a[0].objVal;
        px->proxyHandler = a[1].objVal;
        return Value::Object(px);
      })));

  JsObject* reflectObj = newObject();
  defMethod(reflectObj, "get", [](Runtime& rt, Value, const std::vector<Value>& a) {
    if (a.size() < 2 || !a[0].isObject()) rt.throwError("TypeError", "Reflect.get target must be object");
    JsObject* recv = (a.size() > 2 && a[2].isObject()) ? a[2].objVal : a[0].objVal;
    return a[0].objVal->get(a[1].toString(), &rt, recv);
  });
  defMethod(reflectObj, "set", [](Runtime& rt, Value, const std::vector<Value>& a) {
    if (a.size() < 3 || !a[0].isObject()) rt.throwError("TypeError", "Reflect.set target must be object");
    JsObject* recv = (a.size() > 3 && a[3].isObject()) ? a[3].objVal : a[0].objVal;
    return Value::Bool(a[0].objVal->set(a[1].toString(), a[2], &rt, recv));
  });
  defMethod(reflectObj, "has", [](Runtime& rt, Value, const std::vector<Value>& a) {
    if (a.size() < 2 || !a[0].isObject()) rt.throwError("TypeError", "Reflect.has target must be object");
    return Value::Bool(a[0].objVal->hasProperty(a[1].toString(), &rt));
  });
  defMethod(reflectObj, "deleteProperty", [](Runtime& rt, Value, const std::vector<Value>& a) {
    if (a.size() < 2 || !a[0].isObject()) rt.throwError("TypeError", "Reflect.deleteProperty target must be object");
    return Value::Bool(a[0].objVal->deleteProperty(a[1].toString(), &rt));
  });
  defMethod(reflectObj, "ownKeys", [](Runtime& rt, Value, const std::vector<Value>& a) {
    if (a.empty() || !a[0].isObject()) rt.throwError("TypeError", "Reflect.ownKeys target must be object");
    std::vector<Value> ks;
    for (const auto& k : a[0].objVal->ownKeys(&rt)) ks.push_back(Value::String(k));
    return Value::Object(rt.newArray(std::move(ks)));
  });
  defMethod(reflectObj, "apply", [](Runtime& rt, Value, const std::vector<Value>& a) {
    if (a.size() < 3 || !a[0].isCallable()) rt.throwError("TypeError", "Reflect.apply target must be callable");
    return rt.call(a[0], a[1], rt.iterateToVector(a[2]));
  });
  defMethod(reflectObj, "construct", [](Runtime& rt, Value, const std::vector<Value>& a) {
    if (a.size() < 2 || !a[0].isCallable()) rt.throwError("TypeError", "Reflect.construct target must be callable");
    return rt.construct(a[0], rt.iterateToVector(a[1]));
  });
  defGlobal("Reflect", Value::Object(reflectObj));

  //---------------------------------------------------------------------------
  // Глобальные константы и функции
  //---------------------------------------------------------------------------
  defGlobal("undefined", Value::Undefined());
  defGlobal("NaN", Value::Number(std::numeric_limits<double>::quiet_NaN()));
  defGlobal("Infinity", Value::Number(std::numeric_limits<double>::infinity()));
  defGlobal("globalThis", Value::Object(mGlobalObj));

  defGlobal("isNaN", Value::Object(newNativeFunction(
      "isNaN", [](Runtime&, Value, const std::vector<Value>& a) {
        return Value::Bool(a.empty() || std::isnan(a[0].toNumber()));
      })));
  defGlobal("isFinite", Value::Object(newNativeFunction(
      "isFinite", [](Runtime&, Value, const std::vector<Value>& a) {
        return Value::Bool(!a.empty() && std::isfinite(a[0].toNumber()));
      })));
  defGlobal("parseInt", Value::Object(newNativeFunction(
      "parseInt", [](Runtime&, Value, const std::vector<Value>& a) {
        if (a.empty()) return Value::Number(std::numeric_limits<double>::quiet_NaN());
        std::string s = a[0].toString();
        int radix = (a.size() > 1 && !a[1].isUndefined()) ? a[1].toInt32() : 0;
        char* end = nullptr;
        long long v = std::strtoll(s.c_str(), &end, radix);
        if (end == s.c_str()) return Value::Number(std::numeric_limits<double>::quiet_NaN());
        return Value::Number(static_cast<double>(v));
      })));
  defGlobal("parseFloat", Value::Object(newNativeFunction(
      "parseFloat", [](Runtime&, Value, const std::vector<Value>& a) {
        if (a.empty()) return Value::Number(std::numeric_limits<double>::quiet_NaN());
        std::string s = a[0].toString();
        char* end = nullptr;
        double v = std::strtod(s.c_str(), &end);
        if (end == s.c_str()) return Value::Number(std::numeric_limits<double>::quiet_NaN());
        return Value::Number(v);
      })));
  defGlobal("encodeURIComponent", Value::Object(newNativeFunction(
      "encodeURIComponent", [](Runtime&, Value, const std::vector<Value>& a) {
        return Value::String(a.empty() ? "" : UrlEncodeComponent(a[0].toString()));
      })));
  defGlobal("decodeURIComponent", Value::Object(newNativeFunction(
      "decodeURIComponent", [](Runtime&, Value, const std::vector<Value>& a) {
        return Value::String(a.empty() ? "" : UrlDecodeComponent(a[0].toString()));
      })));
  defGlobal("btoa", Value::Object(newNativeFunction(
      "btoa", [](Runtime&, Value, const std::vector<Value>& a) {
        return Value::String(a.empty() ? "" : Base64Encode(a[0].toString()));
      })));
  defGlobal("atob", Value::Object(newNativeFunction(
      "atob", [](Runtime&, Value, const std::vector<Value>& a) {
        return Value::String(a.empty() ? "" : Base64Decode(a[0].toString()));
      })));
  defGlobal("queueMicrotask", Value::Object(newNativeFunction(
      "queueMicrotask", [](Runtime& rt, Value, const std::vector<Value>& a) {
        if (!a.empty() && a[0].isCallable()) {
          JsObject* fn = a[0].objVal;
          rt.enqueueMicrotask([&rt, fn]() {
            rt.call(Value::Object(fn), Value::Undefined(), {});
          });
        }
        return Value::Undefined();
      })));
  defGlobal("setTimeout", Value::Object(newNativeFunction(
      "setTimeout", [](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty() || !a[0].isCallable()) return Value::Number(0);
        int64_t delay = a.size() > 1 ? a[1].toInt32() : 0;
        std::vector<Value> extra(a.size() > 2 ? a.begin() + 2 : a.end(), a.end());
        return Value::Number(
            static_cast<double>(rt.setTimeout(a[0].objVal, delay, std::move(extra))));
      })));
  defGlobal("clearTimeout", Value::Object(newNativeFunction(
      "clearTimeout", [](Runtime& rt, Value, const std::vector<Value>& a) {
        if (!a.empty()) rt.clearTimeout(static_cast<uint64_t>(a[0].toUint32()));
        return Value::Undefined();
      })));

  // console.log / warn / error / info
  JsObject* consoleObj = newObject();
  auto makeLog = [&](const std::string& level) {
    defMethod(consoleObj, level, [level](Runtime& rt, Value, const std::vector<Value>& a) {
      std::string line;
      for (size_t i = 0; i < a.size(); ++i) {
        if (i > 0) line.push_back(' ');
        line.append(a[i].toString());
      }
      rt.consoleOutput.push_back(level == "log" ? line : ("[" + level + "] " + line));
      return Value::Undefined();
    });
  };
  makeLog("log");
  makeLog("info");
  makeLog("warn");
  makeLog("error");
  defGlobal("console", Value::Object(consoleObj));

  // Расширенные встроенные объекты (Intl, ArrayBuffer, DataView, WeakMap/Set, structuredClone)
  InstallIntlAndModernBuiltins(*this);
}

}  // namespace js
