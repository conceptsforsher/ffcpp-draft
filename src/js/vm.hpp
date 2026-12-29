/* MPL 2.0 - js/vm
 *
 * Виртуальная машина SpiderMonkey-архитектуры:
 *   - интерпретатор байткода BytecodeChunk с CallFrame и замыканиями
 *   - стандартная библиотека ECMAScript (Object, Array, String, Number, Math,
 *     JSON, Map, Set, RegExp, Date, Error, Promise, TypedArray)
 *   - очередь микротасков Promise и таймеры setTimeout/clearTimeout
 *   - интеграция с Mark-Sweep сборщиком мусора Heap
 */
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "js/frontend.hpp"
#include "js/value.hpp"

namespace js {

struct EvalResult {
  bool ok{true};
  Value value;
  std::string error;
};

class Runtime {
 public:
  Runtime();
  ~Runtime() = default;
  Runtime(const Runtime&) = delete;
  Runtime& operator=(const Runtime&) = delete;

  // Выполнение скрипта в глобальном контексте.
  EvalResult evaluate(std::string_view source);

  // Вызов JS-функции или нативной функции из C++.
  Value call(const Value& callee, const Value& thisVal,
             const std::vector<Value>& args);
  Value construct(const Value& ctor, const std::vector<Value>& args);

  // Доступ к глобальному объекту, окружению и прототипам.
  JsObject* globalObject() const noexcept { return mGlobalObj; }
  Environment* globalEnv() const noexcept { return mGlobalEnv; }
  Heap& heap() noexcept { return mHeap; }

  JsObject* objectProto() const noexcept { return mObjectProto; }
  JsObject* arrayProto() const noexcept { return mArrayProto; }
  JsObject* functionProto() const noexcept { return mFunctionProto; }
  JsObject* stringProto() const noexcept { return mStringProto; }
  JsObject* numberProto() const noexcept { return mNumberProto; }
  JsObject* bigIntProto() const noexcept { return mBigIntProto; }
  JsObject* mapProto() const noexcept { return mMapProto; }
  JsObject* setProto() const noexcept { return mSetProto; }
  JsObject* regExpProto() const noexcept { return mRegExpProto; }
  JsObject* dateProto() const noexcept { return mDateProto; }
  JsObject* errorProto() const noexcept { return mErrorProto; }
  JsObject* promiseProto() const noexcept { return mPromiseProto; }
  JsObject* typedArrayProto() const noexcept { return mTypedArrayProto; }
  JsObject* generatorProto() const noexcept { return mGeneratorProto; }

  // Возобновление ES6 Generator (next / return / throw).
  enum class GenResumeKind : uint8_t { Next = 0, Return, Throw };
  Value resumeGenerator(JsObject* gen, GenResumeKind kind, Value arg);

  // Фабрики GC-объектов.
  JsObject* newObject(JsObject* proto = nullptr);
  JsObject* newArray(std::vector<Value> elems = {});
  JsObject* newNativeFunction(std::string name, NativeCallback fn);
  JsObject* newError(const std::string& name, const std::string& message);
  JsObject* newPromise();
  JsObject* newRegExp(std::string pattern, std::string flags);
  JsObject* newTypedArray(TypedArrayKind kind, size_t length);

  // Работа с Promise и очередью микротасков / таймеров.
  void resolvePromise(JsObject* promise, Value val);
  void rejectPromise(JsObject* promise, Value reason);
  JsObject* thenPromise(JsObject* promise, JsObject* onFulfilled,
                        JsObject* onRejected);
  void enqueueMicrotask(std::function<void()> task);
  void drainMicrotasks();

  uint64_t setTimeout(JsObject* callback, int64_t delayMs,
                      std::vector<Value> args = {});
  void clearTimeout(uint64_t id);
  size_t runAllTimers(size_t maxIterations = 256);

  // Доступ к свойствам любого значения (включая boxing String/Number/Boolean) и протокол итерации.
  Value getProperty(const Value& target, const std::string& key);
  void setProperty(const Value& target, const std::string& key, Value val);
  bool instanceOf(const Value& lhs, const Value& rhs);
  std::vector<Value> iterateToVector(const Value& iterable);

  // Сборка мусора Mark-Sweep с защитой временных корней.
  size_t collectGarbage();
  void maybeCollectGarbage();
  void pushTempRoot(GcCell* cell) { mTempRoots.push_back(cell); }
  void popTempRoot() {
    if (!mTempRoots.empty()) mTempRoots.pop_back();
  }

  // Выброс JS-ошибки (TypeError, ReferenceError, RangeError, SyntaxError, Error).
  [[noreturn]] void throwError(const std::string& type,
                               const std::string& message);

  // Предел числа инструкций для защиты от бесконечных циклов в веб-скриптах.
  void setStepLimit(uint64_t limit) noexcept { mStepLimit = limit; }
  uint64_t executedSteps() const noexcept { return mExecutedSteps; }

  // Буфер вывода console.log/warn/error (если не переопределён DOM-мостом).
  std::vector<std::string> consoleOutput;

 private:
  struct CallFrame {
    std::shared_ptr<BytecodeChunk> chunk;
    Environment* env{nullptr};
    Value thisVal;
    size_t stackBase{0};
    int32_t ip{0};
    struct TryHandler {
      int32_t catchIp{0};
      size_t stackDepth{0};
      Environment* env{nullptr};
    };
    std::vector<TryHandler> tryStack;
  };

  struct TimerEntry {
    uint64_t id{0};
    int64_t delayMs{0};
    JsObject* callback{nullptr};
    std::vector<Value> args;
    bool cancelled{false};
  };

  void InitBuiltins();
  Value ExecuteChunk(std::shared_ptr<BytecodeChunk> chunk, Environment* env,
                     Value thisVal);
  bool RunFrameLoop(size_t targetDepth, JsObject* activeGen, Value& outValue);
  JsObject* MakeVectorIterator(std::vector<Value> elems);
  void TraceAllRoots(const std::function<void(GcCell*)>& mark);

  Heap mHeap;
  JsObject* mGlobalObj{nullptr};
  Environment* mGlobalEnv{nullptr};

  JsObject* mObjectProto{nullptr};
  JsObject* mArrayProto{nullptr};
  JsObject* mFunctionProto{nullptr};
  JsObject* mStringProto{nullptr};
  JsObject* mNumberProto{nullptr};
  JsObject* mBigIntProto{nullptr};
  JsObject* mMapProto{nullptr};
  JsObject* mSetProto{nullptr};
  JsObject* mRegExpProto{nullptr};
  JsObject* mDateProto{nullptr};
  JsObject* mErrorProto{nullptr};
  JsObject* mPromiseProto{nullptr};
  JsObject* mTypedArrayProto{nullptr};
  JsObject* mGeneratorProto{nullptr};

  std::vector<Value> mStack;
  std::deque<CallFrame> mFrames;
  std::vector<GcCell*> mTempRoots;
  std::vector<std::function<void()>> mMicrotasks;
  std::vector<TimerEntry> mTimers;
  uint64_t mNextTimerId{1};
  uint64_t mNextSymbolId{100};
  std::unordered_map<std::string, uint64_t> mSymbolRegistry;
  uint64_t mStepLimit{5000000};
  uint64_t mExecutedSteps{0};
};

// Вспомогательные функции JSON (RFC 8259) — используются и в builtins, и в SessionStore/DevTools.
Value JsonParse(Runtime& rt, std::string_view input);
std::string JsonStringify(Runtime& rt, const Value& val, int indent = 0);

}  // namespace js
