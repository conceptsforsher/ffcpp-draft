/* MPL 2.0 - js/value
 *
 * Реализация абстрактных операций ECMAScript, JsObject (свойства, прототипы,
 * массивы, аксессоры), Environment и сборщика мусора Mark-Sweep.
 */
#include "js/value.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sstream>

#include "js/vm.hpp"

namespace js {

namespace {

bool ParseArrayIndex(const std::string& key, size_t& outIdx) {
  if (key.empty()) return false;
  if (key.size() > 1 && key[0] == '0') return false;
  size_t val = 0;
  for (char c : key) {
    if (c < '0' || c > '9') return false;
    size_t digit = static_cast<size_t>(c - '0');
    if (val > (std::numeric_limits<size_t>::max() - digit) / 10) return false;
    val = val * 10 + digit;
  }
  if (val >= 0xFFFFFFFFULL) return false;
  outIdx = val;
  return true;
}

std::string TrimWhitespace(std::string_view s) {
  size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return std::string(s.substr(a, b - a));
}

std::string NumberToString(double n) {
  if (std::isnan(n)) return "NaN";
  if (std::isinf(n)) return n < 0 ? "-Infinity" : "Infinity";
  if (n == 0.0) return "0";
  double intPart = 0.0;
  if (std::modf(n, &intPart) == 0.0 && std::fabs(n) < 1e15) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.0f", n);
    return std::string(buf);
  }
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%.15g", n);
  return std::string(buf);
}

size_t TypedArrayElementSize(TypedArrayKind k) noexcept {
  switch (k) {
    case TypedArrayKind::Uint8:
    case TypedArrayKind::Int8:
    case TypedArrayKind::Uint8Clamped:
      return 1;
    case TypedArrayKind::Int16:
    case TypedArrayKind::Uint16:
      return 2;
    case TypedArrayKind::Int32:
    case TypedArrayKind::Uint32:
    case TypedArrayKind::Float32:
      return 4;
    case TypedArrayKind::Float64:
    case TypedArrayKind::BigInt64:
    case TypedArrayKind::BigUint64:
      return 8;
  }
  return 1;
}

}  // namespace

//-----------------------------------------------------------------------------
// Value
//-----------------------------------------------------------------------------

bool Value::isCallable() const noexcept {
  if (!isObject()) return false;
  auto k = objVal->kind();
  if (k == ObjectKind::Proxy) {
    return objVal->proxyTarget && Value::Object(objVal->proxyTarget).isCallable();
  }
  return k == ObjectKind::Function || k == ObjectKind::NativeFunction;
}

bool Value::toBoolean() const noexcept {
  switch (type) {
    case ValueType::Undefined:
    case ValueType::Null:
      return false;
    case ValueType::Boolean:
      return boolVal;
    case ValueType::Number:
      return numVal != 0.0 && !std::isnan(numVal);
    case ValueType::BigInt:
      return bigIntVal && !bigIntVal->isZero();
    case ValueType::String:
      return !strVal.empty();
    case ValueType::Object:
    case ValueType::Symbol:
      return true;
  }
  return false;
}

double Value::toNumber() const {
  switch (type) {
    case ValueType::Undefined:
      return std::numeric_limits<double>::quiet_NaN();
    case ValueType::Null:
      return 0.0;
    case ValueType::Boolean:
      return boolVal ? 1.0 : 0.0;
    case ValueType::Number:
      return numVal;
    case ValueType::BigInt:
      return bigIntVal ? bigIntVal->toDouble() : 0.0;
    case ValueType::String: {
      std::string t = TrimWhitespace(strVal);
      if (t.empty()) return 0.0;
      if (t == "Infinity" || t == "+Infinity") {
        return std::numeric_limits<double>::infinity();
      }
      if (t == "-Infinity") {
        return -std::numeric_limits<double>::infinity();
      }
      if (t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) {
        char* end = nullptr;
        unsigned long long v = std::strtoull(t.c_str() + 2, &end, 16);
        if (end && *end == '\0') return static_cast<double>(v);
        return std::numeric_limits<double>::quiet_NaN();
      }
      char* end = nullptr;
      double v = std::strtod(t.c_str(), &end);
      if (end && *end == '\0') return v;
      return std::numeric_limits<double>::quiet_NaN();
    }
    case ValueType::Object: {
      if (!objVal) return 0.0;
      if (objVal->kind() == ObjectKind::Array && objVal->elements.empty()) {
        return 0.0;
      }
      if (objVal->kind() == ObjectKind::Array && objVal->elements.size() == 1) {
        return objVal->elements[0].toNumber();
      }
      return Value::String(toString()).toNumber();
    }
    case ValueType::Symbol:
      return std::numeric_limits<double>::quiet_NaN();
  }
  return std::numeric_limits<double>::quiet_NaN();
}

int32_t Value::toInt32() const {
  double d = toNumber();
  if (!std::isfinite(d) || d == 0.0) return 0;
  double intVal = std::trunc(d);
  double mod = std::fmod(intVal, 4294967296.0);
  if (mod < 0.0) mod += 4294967296.0;
  uint32_t u = static_cast<uint32_t>(mod);
  return static_cast<int32_t>(u);
}

uint32_t Value::toUint32() const {
  return static_cast<uint32_t>(toInt32());
}

std::string Value::toString() const {
  switch (type) {
    case ValueType::Undefined:
      return "undefined";
    case ValueType::Null:
      return "null";
    case ValueType::Boolean:
      return boolVal ? "true" : "false";
    case ValueType::Number:
      return NumberToString(numVal);
    case ValueType::BigInt:
      return bigIntVal ? bigIntVal->toString(10) : "0";
    case ValueType::String:
      return strVal;
    case ValueType::Symbol:
      return "Symbol(" + strVal + ")";
    case ValueType::Object: {
      if (!objVal) return "null";
      if (objVal->kind() == ObjectKind::Array) {
        std::string out;
        for (size_t i = 0; i < objVal->elements.size(); ++i) {
          if (i > 0) out.push_back(',');
          if (!objVal->elements[i].isNullish()) {
            out.append(objVal->elements[i].toString());
          }
        }
        return out;
      }
      if (objVal->kind() == ObjectKind::Error) {
        std::string name = objVal->get("name").toString();
        std::string msg = objVal->get("message").toString();
        if (msg.empty()) return name;
        return name + ": " + msg;
      }
      if (objVal->kind() == ObjectKind::Function ||
          objVal->kind() == ObjectKind::NativeFunction) {
        return "function " + objVal->funcName + "() { [code] }";
      }
      if (objVal->kind() == ObjectKind::RegExp) {
        return "/" + objVal->regexPattern + "/" + objVal->regexFlags;
      }
      return "[object Object]";
    }
  }
  return "";
}

std::string Value::typeOf() const {
  switch (type) {
    case ValueType::Undefined: return "undefined";
    case ValueType::Null: return "object";
    case ValueType::Boolean: return "boolean";
    case ValueType::Number: return "number";
    case ValueType::BigInt: return "bigint";
    case ValueType::String: return "string";
    case ValueType::Symbol: return "symbol";
    case ValueType::Object:
      return isCallable() ? "function" : "object";
  }
  return "undefined";
}

bool Value::strictEquals(const Value& a, const Value& b) noexcept {
  if (a.type != b.type) return false;
  switch (a.type) {
    case ValueType::Undefined:
    case ValueType::Null:
      return true;
    case ValueType::Boolean:
      return a.boolVal == b.boolVal;
    case ValueType::Number:
      return a.numVal == b.numVal;  // NaN != NaN, +0 == -0
    case ValueType::BigInt:
      return a.bigIntVal && b.bigIntVal && (*a.bigIntVal == *b.bigIntVal);
    case ValueType::String:
      return a.strVal == b.strVal;
    case ValueType::Object:
      return a.objVal == b.objVal;
    case ValueType::Symbol:
      return a.symId == b.symId;
  }
  return false;
}

bool Value::sameValue(const Value& a, const Value& b) noexcept {
  if (a.type != b.type) return false;
  if (a.type == ValueType::Number) {
    if (std::isnan(a.numVal) && std::isnan(b.numVal)) return true;
    if (a.numVal == 0.0 && b.numVal == 0.0) {
      return std::signbit(a.numVal) == std::signbit(b.numVal);
    }
    return a.numVal == b.numVal;
  }
  return strictEquals(a, b);
}

bool Value::sameValueZero(const Value& a, const Value& b) noexcept {
  if (a.type != b.type) return false;
  if (a.type == ValueType::Number && std::isnan(a.numVal) && std::isnan(b.numVal)) {
    return true;
  }
  return strictEquals(a, b);
}

bool Value::abstractEquals(const Value& a, const Value& b) {
  if (a.type == b.type) return strictEquals(a, b);
  if ((a.isNull() && b.isUndefined()) || (a.isUndefined() && b.isNull())) {
    return true;
  }
  if (a.isNumber() && b.isString()) return a.numVal == b.toNumber();
  if (a.isString() && b.isNumber()) return a.toNumber() == b.numVal;
  if (a.isBigInt() && b.isNumber()) {
    if (!std::isfinite(b.numVal)) return false;
    return a.bigIntVal->compareToDouble(b.numVal) == 0;
  }
  if (a.isNumber() && b.isBigInt()) {
    if (!std::isfinite(a.numVal)) return false;
    return b.bigIntVal->compareToDouble(a.numVal) == 0;
  }
  if (a.isBigInt() && b.isString()) {
    auto parsed = BigInt::parse(b.strVal);
    return parsed.has_value() && (*a.bigIntVal == *parsed);
  }
  if (a.isString() && b.isBigInt()) {
    auto parsed = BigInt::parse(a.strVal);
    return parsed.has_value() && (*parsed == *b.bigIntVal);
  }
  if (a.isBool()) return abstractEquals(Value::Number(a.toNumber()), b);
  if (b.isBool()) return abstractEquals(a, Value::Number(b.toNumber()));
  if (a.isObject() && (b.isString() || b.isNumber() || b.isBigInt())) {
    return abstractEquals(Value::String(a.toString()), b);
  }
  if (b.isObject() && (a.isString() || a.isNumber() || a.isBigInt())) {
    return abstractEquals(a, Value::String(b.toString()));
  }
  return false;
}

//-----------------------------------------------------------------------------
// Environment
//-----------------------------------------------------------------------------

void Environment::define(const std::string& name, Value val, bool isConst,
                         bool initialized) {
  mBindings[name] = {std::move(val), isConst, initialized};
}

bool Environment::hasOwn(const std::string& name) const {
  return mBindings.find(name) != mBindings.end();
}

std::optional<Value> Environment::get(const std::string& name) const {
  for (const Environment* env = this; env != nullptr; env = env->mOuter) {
    auto it = env->mBindings.find(name);
    if (it != env->mBindings.end()) {
      return it->second.value;
    }
  }
  return std::nullopt;
}

bool Environment::assign(const std::string& name, Value val, bool* wasConst) {
  for (Environment* env = this; env != nullptr; env = env->mOuter) {
    auto it = env->mBindings.find(name);
    if (it != env->mBindings.end()) {
      if (it->second.isConst && it->second.initialized) {
        if (wasConst) *wasConst = true;
        return false;
      }
      it->second.value = std::move(val);
      it->second.initialized = true;
      return true;
    }
  }
  return false;
}

bool Environment::assignOwn(const std::string& name, Value val) {
  auto it = mBindings.find(name);
  if (it == mBindings.end()) {
    define(name, std::move(val), false, true);
    return true;
  }
  it->second.value = std::move(val);
  it->second.initialized = true;
  return true;
}

void Environment::trace(const std::function<void(GcCell*)>& mark) {
  if (mOuter) mark(mOuter);
  for (auto& [_, b] : mBindings) {
    if (b.value.isObject()) mark(b.value.objVal);
  }
}

//-----------------------------------------------------------------------------
// JsObject
//-----------------------------------------------------------------------------

bool JsObject::hasOwn(const std::string& key) const {
  if (mKind == ObjectKind::Array) {
    if (key == "length") return true;
    size_t idx = 0;
    if (ParseArrayIndex(key, idx) && idx < elements.size()) return true;
  }
  if (mKind == ObjectKind::TypedArray) {
    size_t elemSz = TypedArrayElementSize(typedArrayKind);
    size_t len = rawBytes.size() / elemSz;
    if (key == "length" || key == "byteLength") return true;
    size_t idx = 0;
    if (ParseArrayIndex(key, idx) && idx < len) return true;
  }
  return mProps.find(key) != mProps.end();
}

bool JsObject::hasProperty(const std::string& key, Runtime* rt) const {
  if (mKind == ObjectKind::Proxy && proxyTarget) {
    if (proxyHandler && rt) {
      Value trap = proxyHandler->get("has", rt, proxyHandler);
      if (trap.isCallable()) {
        return rt->call(trap, Value::Object(proxyHandler),
                        {Value::Object(proxyTarget), Value::String(key)})
            .toBoolean();
      }
    }
    return proxyTarget->hasProperty(key, rt);
  }
  for (const JsObject* cur = this; cur != nullptr; cur = cur->mPrototype) {
    if (cur->hasOwn(key)) return true;
  }
  return false;
}

PropertyDescriptor* JsObject::getOwnDescriptor(const std::string& key) {
  auto it = mProps.find(key);
  return it != mProps.end() ? &it->second : nullptr;
}

const PropertyDescriptor* JsObject::getOwnDescriptor(
    const std::string& key) const {
  auto it = mProps.find(key);
  return it != mProps.end() ? &it->second : nullptr;
}

Value JsObject::get(const std::string& key, Runtime* rt,
                    JsObject* receiver) const {
  if (!receiver) receiver = const_cast<JsObject*>(this);

  if (mKind == ObjectKind::Proxy && proxyTarget) {
    if (proxyHandler && rt) {
      Value trap = proxyHandler->get("get", rt, proxyHandler);
      if (trap.isCallable()) {
        return rt->call(trap, Value::Object(proxyHandler),
                        {Value::Object(proxyTarget), Value::String(key),
                         Value::Object(receiver)});
      }
    }
    return proxyTarget->get(key, rt, receiver);
  }

  if (mKind == ObjectKind::Array) {
    if (key == "length") {
      return Value::Number(static_cast<double>(elements.size()));
    }
    size_t idx = 0;
    if (ParseArrayIndex(key, idx)) {
      return idx < elements.size() ? elements[idx] : Value::Undefined();
    }
  } else if (mKind == ObjectKind::TypedArray) {
    size_t elemSz = TypedArrayElementSize(typedArrayKind);
    size_t len = rawBytes.size() / elemSz;
    if (key == "length") return Value::Number(static_cast<double>(len));
    if (key == "byteLength") return Value::Number(static_cast<double>(rawBytes.size()));
    if (key == "BYTES_PER_ELEMENT") return Value::Number(static_cast<double>(elemSz));
    size_t idx = 0;
    if (ParseArrayIndex(key, idx) && idx < len) {
      const uint8_t* p = rawBytes.data() + idx * elemSz;
      switch (typedArrayKind) {
        case TypedArrayKind::Uint8:
        case TypedArrayKind::Uint8Clamped:
          return Value::Number(static_cast<double>(*p));
        case TypedArrayKind::Int8:
          return Value::Number(static_cast<double>(static_cast<int8_t>(*p)));
        case TypedArrayKind::Int16: {
          int16_t v = 0;
          std::memcpy(&v, p, sizeof(v));
          return Value::Number(static_cast<double>(v));
        }
        case TypedArrayKind::Uint16: {
          uint16_t v = 0;
          std::memcpy(&v, p, sizeof(v));
          return Value::Number(static_cast<double>(v));
        }
        case TypedArrayKind::Int32: {
          int32_t v = 0;
          std::memcpy(&v, p, sizeof(v));
          return Value::Number(static_cast<double>(v));
        }
        case TypedArrayKind::Uint32: {
          uint32_t v = 0;
          std::memcpy(&v, p, sizeof(v));
          return Value::Number(static_cast<double>(v));
        }
        case TypedArrayKind::Float32: {
          float v = 0.0f;
          std::memcpy(&v, p, sizeof(v));
          return Value::Number(static_cast<double>(v));
        }
        case TypedArrayKind::Float64: {
          double v = 0.0;
          std::memcpy(&v, p, sizeof(v));
          return Value::Number(v);
        }
        case TypedArrayKind::BigInt64: {
          int64_t v = 0;
          std::memcpy(&v, p, sizeof(v));
          return Value::BigIntVal(BigInt(v));
        }
        case TypedArrayKind::BigUint64: {
          uint64_t v = 0;
          std::memcpy(&v, p, sizeof(v));
          return Value::BigIntVal(BigInt::fromUint64(v));
        }
      }
    }
  } else if (mKind == ObjectKind::Map && key == "size") {
    return Value::Number(static_cast<double>(mapEntries.size()));
  } else if (mKind == ObjectKind::Set && key == "size") {
    return Value::Number(static_cast<double>(setEntries.size()));
  } else if (mKind == ObjectKind::Host && hostGetter && rt) {
    if (auto hv = hostGetter(*rt, key); hv.has_value()) {
      return *hv;
    }
  }

  for (const JsObject* cur = this; cur != nullptr; cur = cur->mPrototype) {
    auto it = cur->mProps.find(key);
    if (it != cur->mProps.end()) {
      if (it->second.isAccessor) {
        if (it->second.getter && rt) {
          return rt->call(Value::Object(it->second.getter),
                          Value::Object(receiver), {});
        }
        return Value::Undefined();
      }
      return it->second.value;
    }
  }
  return Value::Undefined();
}

bool JsObject::set(const std::string& key, Value val, Runtime* rt,
                   JsObject* receiver) {
  if (!receiver) receiver = this;

  if (mKind == ObjectKind::Proxy && proxyTarget) {
    if (proxyHandler && rt) {
      Value trap = proxyHandler->get("set", rt, proxyHandler);
      if (trap.isCallable()) {
        return rt->call(trap, Value::Object(proxyHandler),
                        {Value::Object(proxyTarget), Value::String(key),
                         std::move(val), Value::Object(receiver)})
            .toBoolean();
      }
    }
    return proxyTarget->set(key, std::move(val), rt, receiver);
  }

  if (mFrozen) return false;

  if (mKind == ObjectKind::Array) {
    if (key == "length") {
      uint32_t newLen = val.toUint32();
      elements.resize(newLen, Value::Undefined());
      return true;
    }
    size_t idx = 0;
    if (ParseArrayIndex(key, idx)) {
      if (idx >= elements.size()) elements.resize(idx + 1, Value::Undefined());
      elements[idx] = std::move(val);
      return true;
    }
  } else if (mKind == ObjectKind::TypedArray) {
    size_t elemSz = TypedArrayElementSize(typedArrayKind);
    size_t len = rawBytes.size() / elemSz;
    size_t idx = 0;
    if (ParseArrayIndex(key, idx)) {
      if (idx >= len) return true;
      uint8_t* p = rawBytes.data() + idx * elemSz;
      switch (typedArrayKind) {
        case TypedArrayKind::Uint8: {
          *p = static_cast<uint8_t>(val.toUint32() & 0xFFU);
          break;
        }
        case TypedArrayKind::Int8: {
          int8_t v = static_cast<int8_t>(val.toInt32());
          *p = static_cast<uint8_t>(v);
          break;
        }
        case TypedArrayKind::Uint8Clamped: {
          double d = val.toNumber();
          if (std::isnan(d) || d <= 0.0) *p = 0;
          else if (d >= 255.0) *p = 255;
          else *p = static_cast<uint8_t>(std::llround(d));
          break;
        }
        case TypedArrayKind::Int16: {
          int16_t v = static_cast<int16_t>(val.toInt32());
          std::memcpy(p, &v, sizeof(v));
          break;
        }
        case TypedArrayKind::Uint16: {
          uint16_t v = static_cast<uint16_t>(val.toUint32() & 0xFFFFU);
          std::memcpy(p, &v, sizeof(v));
          break;
        }
        case TypedArrayKind::Int32: {
          int32_t v = val.toInt32();
          std::memcpy(p, &v, sizeof(v));
          break;
        }
        case TypedArrayKind::Uint32: {
          uint32_t v = val.toUint32();
          std::memcpy(p, &v, sizeof(v));
          break;
        }
        case TypedArrayKind::Float32: {
          float v = static_cast<float>(val.toNumber());
          std::memcpy(p, &v, sizeof(v));
          break;
        }
        case TypedArrayKind::Float64: {
          double v = val.toNumber();
          std::memcpy(p, &v, sizeof(v));
          break;
        }
        case TypedArrayKind::BigInt64: {
          int64_t v = val.isBigInt() ? val.bigIntVal->toInt64Wrap()
                                     : static_cast<int64_t>(val.toNumber());
          std::memcpy(p, &v, sizeof(v));
          break;
        }
        case TypedArrayKind::BigUint64: {
          uint64_t v = val.isBigInt() ? val.bigIntVal->toUint64Wrap()
                                      : static_cast<uint64_t>(val.toNumber());
          std::memcpy(p, &v, sizeof(v));
          break;
        }
      }
      return true;
    }
  } else if (mKind == ObjectKind::Host && hostSetter && rt) {
    if (hostSetter(*rt, key, val)) return true;
  }

  // Проверяем аксессор в цепочке прототипов
  for (JsObject* cur = this; cur != nullptr; cur = cur->mPrototype) {
    auto it = cur->mProps.find(key);
    if (it != cur->mProps.end()) {
      if (it->second.isAccessor) {
        if (it->second.setter && rt) {
          rt->call(Value::Object(it->second.setter), Value::Object(receiver),
                   {std::move(val)});
          return true;
        }
        return false;
      }
      if (cur == this) {
        if (!it->second.writable) return false;
        it->second.value = std::move(val);
        return true;
      }
      break;
    }
  }

  defineData(key, std::move(val));
  return true;
}

void JsObject::defineProperty(const std::string& key, PropertyDescriptor desc) {
  if (mProps.find(key) == mProps.end()) {
    mKeyOrder.push_back(key);
  }
  mProps[key] = std::move(desc);
}

void JsObject::defineData(const std::string& key, Value val, bool writable,
                          bool enumerable, bool configurable) {
  PropertyDescriptor d;
  d.value = std::move(val);
  d.writable = writable;
  d.enumerable = enumerable;
  d.configurable = configurable;
  defineProperty(key, std::move(d));
}

void JsObject::defineAccessor(const std::string& key, JsObject* getter,
                              JsObject* setter, bool enumerable,
                              bool configurable) {
  PropertyDescriptor d;
  d.isAccessor = true;
  d.getter = getter;
  d.setter = setter;
  d.enumerable = enumerable;
  d.configurable = configurable;
  defineProperty(key, std::move(d));
}

bool JsObject::deleteProperty(const std::string& key, Runtime* rt) {
  if (mKind == ObjectKind::Proxy && proxyTarget) {
    if (proxyHandler && rt) {
      Value trap = proxyHandler->get("deleteProperty", rt, proxyHandler);
      if (trap.isCallable()) {
        return rt->call(trap, Value::Object(proxyHandler),
                        {Value::Object(proxyTarget), Value::String(key)})
            .toBoolean();
      }
    }
    return proxyTarget->deleteProperty(key, rt);
  }
  if (mFrozen) return false;
  if (mKind == ObjectKind::Array) {
    size_t idx = 0;
    if (ParseArrayIndex(key, idx)) {
      if (idx < elements.size()) elements[idx] = Value::Undefined();
      return true;
    }
  }
  auto it = mProps.find(key);
  if (it == mProps.end()) return true;
  if (!it->second.configurable) return false;
  mProps.erase(it);
  mKeyOrder.erase(std::remove(mKeyOrder.begin(), mKeyOrder.end(), key),
                  mKeyOrder.end());
  return true;
}

std::vector<std::string> JsObject::ownEnumerableKeys() const {
  if (mKind == ObjectKind::Proxy && proxyTarget) {
    return proxyTarget->ownEnumerableKeys();
  }
  std::vector<std::string> out;
  if (mKind == ObjectKind::Array) {
    for (size_t i = 0; i < elements.size(); ++i) {
      out.push_back(std::to_string(i));
    }
  } else if (mKind == ObjectKind::TypedArray) {
    size_t len = rawBytes.size() / TypedArrayElementSize(typedArrayKind);
    for (size_t i = 0; i < len; ++i) out.push_back(std::to_string(i));
  }
  for (const auto& k : mKeyOrder) {
    auto it = mProps.find(k);
    if (it != mProps.end() && it->second.enumerable) {
      out.push_back(k);
    }
  }
  return out;
}

std::vector<std::string> JsObject::ownKeys(Runtime* rt) const {
  if (mKind == ObjectKind::Proxy && proxyTarget) {
    if (proxyHandler && rt) {
      Value trap = proxyHandler->get("ownKeys", rt, proxyHandler);
      if (trap.isCallable()) {
        Value res = rt->call(trap, Value::Object(proxyHandler),
                             {Value::Object(proxyTarget)});
        std::vector<std::string> keys;
        if (res.isObject() && res.objVal->kind() == ObjectKind::Array) {
          for (const auto& el : res.objVal->elements) {
            keys.push_back(el.toString());
          }
        }
        return keys;
      }
    }
    return proxyTarget->ownKeys(rt);
  }
  std::vector<std::string> out;
  if (mKind == ObjectKind::Array) {
    for (size_t i = 0; i < elements.size(); ++i) {
      out.push_back(std::to_string(i));
    }
    out.push_back("length");
  }
  for (const auto& k : mKeyOrder) out.push_back(k);
  return out;
}

void JsObject::trace(const std::function<void(GcCell*)>& mark) {
  if (mPrototype) mark(mPrototype);
  if (closureEnv) mark(closureEnv);
  if (homeObject) mark(homeObject);
  if (proxyTarget) mark(proxyTarget);
  if (proxyHandler) mark(proxyHandler);
  for (auto& [_, d] : mProps) {
    if (d.value.isObject()) mark(d.value.objVal);
    if (d.getter) mark(d.getter);
    if (d.setter) mark(d.setter);
  }
  for (auto& el : elements) {
    if (el.isObject()) mark(el.objVal);
  }
  for (auto& [k, v] : mapEntries) {
    if (k.isObject()) mark(k.objVal);
    if (v.isObject()) mark(v.objVal);
  }
  for (auto& v : setEntries) {
    if (v.isObject()) mark(v.objVal);
  }
  if (promiseResult.isObject()) mark(promiseResult.objVal);
  for (auto& r : promiseReactions) {
    if (r.onFulfilled) mark(r.onFulfilled);
    if (r.onRejected) mark(r.onRejected);
    if (r.childPromise) mark(r.childPromise);
  }
  if (genEnv) mark(genEnv);
  if (genThisVal.isObject()) mark(genThisVal.objVal);
  if (genDelegate) mark(genDelegate);
  for (auto& v : genStack) {
    if (v.isObject()) mark(v.objVal);
  }
  for (auto& th : genTryStack) {
    if (th.env) mark(th.env);
  }
}

//-----------------------------------------------------------------------------
// Heap (Mark-Sweep GC)
//-----------------------------------------------------------------------------

size_t Heap::collect(
    const std::function<void(const std::function<void(GcCell*)>&)>& traceRoots) {
  for (auto& cell : mCells) cell->gcMarked = false;

  std::vector<GcCell*> worklist;
  auto mark = [&](GcCell* cell) {
    if (!cell || cell->gcMarked) return;
    cell->gcMarked = true;
    worklist.push_back(cell);
  };

  traceRoots(mark);

  while (!worklist.empty()) {
    GcCell* cur = worklist.back();
    worklist.pop_back();
    cur->trace(mark);
  }

  size_t before = mCells.size();
  mCells.erase(std::remove_if(mCells.begin(), mCells.end(),
                              [](const std::unique_ptr<GcCell>& c) {
                                return !c->gcMarked;
                              }),
               mCells.end());
  size_t freed = before - mCells.size();
  mAllocsSinceGc = 0;
  ++mTotalCollections;
  // Адаптивный порог (аналог GCZoneGroup): не крутить GC впустую при большой живой куче.
  mGcThreshold = std::max<size_t>(4096, mCells.size() * 2);
  return freed;
}

}  // namespace js
