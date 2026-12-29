/* MPL 2.0 - js/value
 *
 * Базовая модель значений ECMAScript, объекты, прототипы, Shape/дескрипторы,
 * замыкания (Environment), байткод-фреймы и сборщик мусора Mark-Sweep
 * (архитектурный аналог js/public/Value.h, js/src/vm/JSObject.h, js/src/gc/).
 */
#pragma once

#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "js/bigint.hpp"

namespace js {

class Runtime;
class JsObject;
class JsFunction;
class Environment;
struct BytecodeChunk;

//-----------------------------------------------------------------------------
// Типизированное значение ECMAScript (аналог JS::Value)
//-----------------------------------------------------------------------------

enum class ValueType : uint8_t {
  Undefined = 0,
  Null,
  Boolean,
  Number,
  BigInt,
  String,
  Object,
  Symbol,
};

struct Value {
  ValueType type{ValueType::Undefined};
  bool boolVal{false};
  double numVal{0.0};
  std::shared_ptr<const BigInt> bigIntVal;
  std::string strVal;
  JsObject* objVal{nullptr};
  uint64_t symId{0};

  static Value Undefined() noexcept { return {}; }
  static Value Null() noexcept {
    Value v;
    v.type = ValueType::Null;
    return v;
  }
  static Value Bool(bool b) noexcept {
    Value v;
    v.type = ValueType::Boolean;
    v.boolVal = b;
    return v;
  }
  static Value Number(double n) noexcept {
    Value v;
    v.type = ValueType::Number;
    v.numVal = n;
    return v;
  }
  static Value BigIntVal(BigInt bi) {
    Value v;
    v.type = ValueType::BigInt;
    v.bigIntVal = std::make_shared<const BigInt>(std::move(bi));
    return v;
  }
  static Value BigIntVal(std::shared_ptr<const BigInt> bi) {
    Value v;
    v.type = ValueType::BigInt;
    v.bigIntVal = bi ? std::move(bi) : std::make_shared<const BigInt>();
    return v;
  }
  static Value String(std::string s) {
    Value v;
    v.type = ValueType::String;
    v.strVal = std::move(s);
    return v;
  }
  static Value String(std::string_view s) {
    return String(std::string(s));
  }
  static Value String(const char* s) {
    return String(std::string(s ? s : ""));
  }
  static Value Object(JsObject* obj) noexcept {
    if (!obj) return Null();
    Value v;
    v.type = ValueType::Object;
    v.objVal = obj;
    return v;
  }
  static Value Symbol(uint64_t id, std::string desc = "") {
    Value v;
    v.type = ValueType::Symbol;
    v.symId = id;
    v.strVal = std::move(desc);
    return v;
  }

  bool isUndefined() const noexcept { return type == ValueType::Undefined; }
  bool isNull() const noexcept { return type == ValueType::Null; }
  bool isNullish() const noexcept { return isUndefined() || isNull(); }
  bool isBool() const noexcept { return type == ValueType::Boolean; }
  bool isNumber() const noexcept { return type == ValueType::Number; }
  bool isBigInt() const noexcept { return type == ValueType::BigInt && bigIntVal != nullptr; }
  bool isString() const noexcept { return type == ValueType::String; }
  bool isObject() const noexcept { return type == ValueType::Object && objVal != nullptr; }
  bool isSymbol() const noexcept { return type == ValueType::Symbol; }
  bool isCallable() const noexcept;

  // Абстрактные операции ECMAScript (ES2023 §7.1, §7.2)
  bool toBoolean() const noexcept;
  double toNumber() const;
  int32_t toInt32() const;
  uint32_t toUint32() const;
  std::string toString() const;
  std::string typeOf() const;

  static bool strictEquals(const Value& a, const Value& b) noexcept;
  static bool sameValue(const Value& a, const Value& b) noexcept;
  static bool sameValueZero(const Value& a, const Value& b) noexcept;
  static bool abstractEquals(const Value& a, const Value& b);
};

//-----------------------------------------------------------------------------
// Базовый узел GC-кучи (Mark-Sweep, аналог js/src/gc/Cell.h)
//-----------------------------------------------------------------------------

class GcCell {
 public:
  virtual ~GcCell() = default;
  bool gcMarked{false};
  virtual void trace(const std::function<void(GcCell*)>& mark) = 0;
};

//-----------------------------------------------------------------------------
// Лексическое окружение (замыкания, let/const/var, аналог LexicalEnvironmentObject)
//-----------------------------------------------------------------------------

class Environment : public GcCell {
 public:
  struct Binding {
    Value value;
    bool isConst{false};
    bool initialized{true};
  };

  explicit Environment(Environment* outer = nullptr) : mOuter(outer) {}

  Environment* outer() const noexcept { return mOuter; }

  void define(const std::string& name, Value val, bool isConst = false,
              bool initialized = true);
  bool hasOwn(const std::string& name) const;
  std::optional<Value> get(const std::string& name) const;
  // Возвращает false, если переменная не найдена или является const.
  bool assign(const std::string& name, Value val, bool* wasConst = nullptr);
  bool assignOwn(const std::string& name, Value val);

  const std::unordered_map<std::string, Binding>& bindings() const noexcept {
    return mBindings;
  }

  void trace(const std::function<void(GcCell*)>& mark) override;

 private:
  Environment* mOuter{nullptr};
  std::unordered_map<std::string, Binding> mBindings;
};

//-----------------------------------------------------------------------------
// Дескриптор свойства и объект ECMAScript (аналог NativeObject + PropertyDescriptor)
//-----------------------------------------------------------------------------

struct PropertyDescriptor {
  Value value;
  bool writable{true};
  bool enumerable{true};
  bool configurable{true};
  bool isAccessor{false};
  JsObject* getter{nullptr};
  JsObject* setter{nullptr};
};

using NativeCallback = std::function<Value(Runtime&, Value thisVal,
                                           const std::vector<Value>& args)>;

enum class ObjectKind : uint8_t {
  Ordinary = 0,
  Array,
  Function,
  NativeFunction,
  RegExp,
  Map,
  Set,
  Date,
  Error,
  Promise,
  TypedArray,
  Proxy,
  Generator,
  Host,
};

enum class GeneratorState : uint8_t {
  SuspendedStart = 0,
  SuspendedYield,
  Executing,
  Completed,
};

enum class PromiseState : uint8_t {
  Pending = 0,
  Fulfilled,
  Rejected,
};

enum class TypedArrayKind : uint8_t {
  Uint8 = 0,
  Int8,
  Uint8Clamped,
  Int16,
  Uint16,
  Int32,
  Uint32,
  Float32,
  Float64,
  BigInt64,
  BigUint64,
};

class JsObject : public GcCell {
 public:
  explicit JsObject(ObjectKind kind = ObjectKind::Ordinary,
                    JsObject* proto = nullptr)
      : mKind(kind), mPrototype(proto) {}

  ObjectKind kind() const noexcept { return mKind; }
  JsObject* prototype() const noexcept { return mPrototype; }
  void setPrototype(JsObject* proto) noexcept { mPrototype = proto; }
  bool isFrozen() const noexcept { return mFrozen; }
  void freeze() noexcept { mFrozen = true; }

  // Работа со свойствами (включая цепочку прототипов, Proxy traps и аксессоры get/set).
  bool hasOwn(const std::string& key) const;
  bool hasProperty(const std::string& key, Runtime* rt = nullptr) const;
  PropertyDescriptor* getOwnDescriptor(const std::string& key);
  const PropertyDescriptor* getOwnDescriptor(const std::string& key) const;

  Value get(const std::string& key, Runtime* rt = nullptr,
            JsObject* receiver = nullptr) const;
  bool set(const std::string& key, Value val, Runtime* rt = nullptr,
           JsObject* receiver = nullptr);
  void defineProperty(const std::string& key, PropertyDescriptor desc);
  void defineData(const std::string& key, Value val, bool writable = true,
                  bool enumerable = true, bool configurable = true);
  void defineAccessor(const std::string& key, JsObject* getter,
                      JsObject* setter, bool enumerable = true,
                      bool configurable = true);
  bool deleteProperty(const std::string& key, Runtime* rt = nullptr);

  std::vector<std::string> ownEnumerableKeys() const;
  std::vector<std::string> ownKeys(Runtime* rt = nullptr) const;

  // Хранилище массива (быстрый плотный путь для ObjectKind::Array)
  std::vector<Value> elements;

  // Данные для пользовательской функции (ObjectKind::Function)
  std::string funcName;
  std::vector<std::string> paramNames;
  std::string restParam;
  std::shared_ptr<BytecodeChunk> chunk;
  Environment* closureEnv{nullptr};
  bool isArrow{false};
  bool isAsync{false};
  bool isGenerator{false};
  JsObject* homeObject{nullptr};  // Для super

  // Данные для ES6 Generator (ObjectKind::Generator)
  GeneratorState genState{GeneratorState::SuspendedStart};
  std::shared_ptr<BytecodeChunk> genChunk;
  Environment* genEnv{nullptr};
  Value genThisVal;
  int32_t genIp{0};
  std::vector<Value> genStack;
  struct GenTryHandler {
    int32_t catchIp{0};
    size_t stackOffset{0};
    Environment* env{nullptr};
  };
  std::vector<GenTryHandler> genTryStack;
  JsObject* genDelegate{nullptr};  // Активный делегируемый итератор для yield*

  // Данные для нативной функции (ObjectKind::NativeFunction)
  NativeCallback nativeFn;

  // Данные для RegExp
  std::string regexPattern;
  std::string regexFlags;

  // Данные для Map / Set (сохраняют порядок вставки по спецификации ES2015)
  std::vector<std::pair<Value, Value>> mapEntries;
  std::vector<Value> setEntries;

  // Данные для Date (миллисекунды с эпохи Unix)
  double timestampMs{0.0};

  // Данные для Promise
  PromiseState promiseState{PromiseState::Pending};
  Value promiseResult;
  struct PromiseReaction {
    JsObject* onFulfilled{nullptr};
    JsObject* onRejected{nullptr};
    JsObject* childPromise{nullptr};
  };
  std::vector<PromiseReaction> promiseReactions;

  // Данные для TypedArray
  TypedArrayKind typedArrayKind{TypedArrayKind::Uint8};
  std::vector<uint8_t> rawBytes;

  // Данные для ES6 Proxy
  JsObject* proxyTarget{nullptr};
  JsObject* proxyHandler{nullptr};

  // Данные для HostObject (привязка DOM-узлов и WebIDL-объектов)
  void* hostPtr{nullptr};
  std::string hostTag;
  std::function<std::optional<Value>(Runtime&, const std::string&)> hostGetter;
  std::function<bool(Runtime&, const std::string&, const Value&)> hostSetter;

  void trace(const std::function<void(GcCell*)>& mark) override;

 private:
  ObjectKind mKind;
  JsObject* mPrototype{nullptr};
  bool mFrozen{false};
  // Сохраняем порядок ключей для детерминированного Object.keys / for..in.
  std::vector<std::string> mKeyOrder;
  std::unordered_map<std::string, PropertyDescriptor> mProps;
};

//-----------------------------------------------------------------------------
// Управляемая GC-куча (аналог js::gc::GCRuntime)
//-----------------------------------------------------------------------------

class Heap {
 public:
  Heap() = default;
  ~Heap() = default;
  Heap(const Heap&) = delete;
  Heap& operator=(const Heap&) = delete;

  template <typename T, typename... Args>
  T* allocate(Args&&... args) {
    auto ptr = std::make_unique<T>(std::forward<Args>(args)...);
    T* raw = ptr.get();
    mCells.push_back(std::move(ptr));
    ++mAllocsSinceGc;
    return raw;
  }

  size_t cellCount() const noexcept { return mCells.size(); }
  size_t allocsSinceGc() const noexcept { return mAllocsSinceGc; }
  size_t gcThreshold() const noexcept { return mGcThreshold; }
  void setGcThreshold(size_t n) noexcept { mGcThreshold = n; }
  size_t totalCollections() const noexcept { return mTotalCollections; }

  // Сборка мусора Mark-Sweep относительно заданного набора корней.
  size_t collect(const std::function<void(const std::function<void(GcCell*)>&)>& traceRoots);

 private:
  std::vector<std::unique_ptr<GcCell>> mCells;
  size_t mAllocsSinceGc{0};
  size_t mGcThreshold{8192};
  size_t mTotalCollections{0};
};

// Исключение JS при выполнении в виртуальной машине.
struct JsException {
  Value thrown;
};

}  // namespace js
