/* MPL 2.0 - js/vm
 *
 * Виртуальная машина интерпретации байткода BytecodeChunk, управление стеком,
 * вызовами, замыканиями, try/catch, Promise-микротасками, таймерами,
 * сборкой мусора Mark-Sweep и кодеком JSON (RFC 8259).
 */
#include "js/vm.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <unordered_set>

namespace js {

Runtime::Runtime() {
  mObjectProto = mHeap.allocate<JsObject>(ObjectKind::Ordinary, nullptr);
  mFunctionProto = mHeap.allocate<JsObject>(ObjectKind::Ordinary, mObjectProto);
  mArrayProto = mHeap.allocate<JsObject>(ObjectKind::Ordinary, mObjectProto);
  mStringProto = mHeap.allocate<JsObject>(ObjectKind::Ordinary, mObjectProto);
  mNumberProto = mHeap.allocate<JsObject>(ObjectKind::Ordinary, mObjectProto);
  mMapProto = mHeap.allocate<JsObject>(ObjectKind::Ordinary, mObjectProto);
  mSetProto = mHeap.allocate<JsObject>(ObjectKind::Ordinary, mObjectProto);
  mRegExpProto = mHeap.allocate<JsObject>(ObjectKind::Ordinary, mObjectProto);
  mDateProto = mHeap.allocate<JsObject>(ObjectKind::Ordinary, mObjectProto);
  mErrorProto = mHeap.allocate<JsObject>(ObjectKind::Ordinary, mObjectProto);
  mPromiseProto = mHeap.allocate<JsObject>(ObjectKind::Ordinary, mObjectProto);
  mTypedArrayProto = mHeap.allocate<JsObject>(ObjectKind::Ordinary, mObjectProto);

  mGlobalObj = mHeap.allocate<JsObject>(ObjectKind::Ordinary, mObjectProto);
  mGlobalEnv = mHeap.allocate<Environment>(nullptr);

  InitBuiltins();
}

JsObject* Runtime::newObject(JsObject* proto) {
  return mHeap.allocate<JsObject>(ObjectKind::Ordinary,
                                  proto ? proto : mObjectProto);
}

JsObject* Runtime::newArray(std::vector<Value> elems) {
  auto* arr = mHeap.allocate<JsObject>(ObjectKind::Array, mArrayProto);
  arr->elements = std::move(elems);
  return arr;
}

JsObject* Runtime::newNativeFunction(std::string name, NativeCallback fn) {
  auto* f = mHeap.allocate<JsObject>(ObjectKind::NativeFunction, mFunctionProto);
  f->funcName = std::move(name);
  f->nativeFn = std::move(fn);
  f->defineData("name", Value::String(f->funcName), false, false, true);
  return f;
}

JsObject* Runtime::newError(const std::string& name,
                            const std::string& message) {
  auto* err = mHeap.allocate<JsObject>(ObjectKind::Error, mErrorProto);
  err->defineData("name", Value::String(name));
  err->defineData("message", Value::String(message));
  return err;
}

JsObject* Runtime::newPromise() {
  return mHeap.allocate<JsObject>(ObjectKind::Promise, mPromiseProto);
}

JsObject* Runtime::newRegExp(std::string pattern, std::string flags) {
  auto* re = mHeap.allocate<JsObject>(ObjectKind::RegExp, mRegExpProto);
  re->regexPattern = std::move(pattern);
  re->regexFlags = std::move(flags);
  re->defineData("source", Value::String(re->regexPattern), false, false, false);
  re->defineData("flags", Value::String(re->regexFlags), false, false, false);
  re->defineData("global",
                 Value::Bool(re->regexFlags.find('g') != std::string::npos),
                 false, false, false);
  re->defineData("ignoreCase",
                 Value::Bool(re->regexFlags.find('i') != std::string::npos),
                 false, false, false);
  re->defineData("multiline",
                 Value::Bool(re->regexFlags.find('m') != std::string::npos),
                 false, false, false);
  re->defineData("lastIndex", Value::Number(0), true, false, false);
  return re;
}

JsObject* Runtime::newTypedArray(TypedArrayKind kind, size_t length) {
  auto* ta = mHeap.allocate<JsObject>(ObjectKind::TypedArray, mTypedArrayProto);
  ta->typedArrayKind = kind;
  size_t elemSz = 1;
  switch (kind) {
    case TypedArrayKind::Uint8:
    case TypedArrayKind::Int8:
    case TypedArrayKind::Uint8Clamped:
      elemSz = 1;
      break;
    case TypedArrayKind::Int16:
    case TypedArrayKind::Uint16:
      elemSz = 2;
      break;
    case TypedArrayKind::Int32:
    case TypedArrayKind::Uint32:
    case TypedArrayKind::Float32:
      elemSz = 4;
      break;
    case TypedArrayKind::Float64:
      elemSz = 8;
      break;
  }
  ta->rawBytes.assign(length * elemSz, 0);
  return ta;
}

void Runtime::throwError(const std::string& type, const std::string& message) {
  throw JsException{Value::Object(newError(type, message))};
}

//-----------------------------------------------------------------------------
// Promise и микротаски
//-----------------------------------------------------------------------------

void Runtime::enqueueMicrotask(std::function<void()> task) {
  mMicrotasks.push_back(std::move(task));
}

void Runtime::drainMicrotasks() {
  size_t guard = 0;
  while (!mMicrotasks.empty() && guard < 10000) {
    auto batch = std::move(mMicrotasks);
    mMicrotasks.clear();
    for (auto& task : batch) {
      if (task) task();
      ++guard;
    }
  }
}

void Runtime::resolvePromise(JsObject* promise, Value val) {
  if (!promise || promise->kind() != ObjectKind::Promise ||
      promise->promiseState != PromiseState::Pending) {
    return;
  }
  // Разворачиваем вложенный Promise (thenable assimilation)
  if (val.isObject() && val.objVal->kind() == ObjectKind::Promise) {
    JsObject* inner = val.objVal;
    if (inner == promise) {
      rejectPromise(promise, Value::Object(newError("TypeError", "Chaining cycle")));
      return;
    }
    auto* onFul = newNativeFunction("", [promise](Runtime& rt, Value,
                                                  const std::vector<Value>& a) {
      rt.resolvePromise(promise, a.empty() ? Value::Undefined() : a[0]);
      return Value::Undefined();
    });
    auto* onRej = newNativeFunction("", [promise](Runtime& rt, Value,
                                                  const std::vector<Value>& a) {
      rt.rejectPromise(promise, a.empty() ? Value::Undefined() : a[0]);
      return Value::Undefined();
    });
    thenPromise(inner, onFul, onRej);
    return;
  }

  promise->promiseState = PromiseState::Fulfilled;
  promise->promiseResult = std::move(val);
  auto reactions = std::move(promise->promiseReactions);
  promise->promiseReactions.clear();

  for (auto& r : reactions) {
    JsObject* child = r.childPromise;
    JsObject* cb = r.onFulfilled;
    Value res = promise->promiseResult;
    enqueueMicrotask([this, child, cb, res]() {
      if (!cb) {
        resolvePromise(child, res);
        return;
      }
      try {
        Value next = call(Value::Object(cb), Value::Undefined(), {res});
        resolvePromise(child, std::move(next));
      } catch (const JsException& ex) {
        rejectPromise(child, ex.thrown);
      }
    });
  }
}

void Runtime::rejectPromise(JsObject* promise, Value reason) {
  if (!promise || promise->kind() != ObjectKind::Promise ||
      promise->promiseState != PromiseState::Pending) {
    return;
  }
  promise->promiseState = PromiseState::Rejected;
  promise->promiseResult = std::move(reason);
  auto reactions = std::move(promise->promiseReactions);
  promise->promiseReactions.clear();

  for (auto& r : reactions) {
    JsObject* child = r.childPromise;
    JsObject* cb = r.onRejected;
    Value err = promise->promiseResult;
    enqueueMicrotask([this, child, cb, err]() {
      if (!cb) {
        rejectPromise(child, err);
        return;
      }
      try {
        Value next = call(Value::Object(cb), Value::Undefined(), {err});
        resolvePromise(child, std::move(next));
      } catch (const JsException& ex) {
        rejectPromise(child, ex.thrown);
      }
    });
  }
}

JsObject* Runtime::thenPromise(JsObject* promise, JsObject* onFulfilled,
                               JsObject* onRejected) {
  JsObject* child = newPromise();
  if (promise->promiseState == PromiseState::Pending) {
    promise->promiseReactions.push_back({onFulfilled, onRejected, child});
  } else if (promise->promiseState == PromiseState::Fulfilled) {
    Value res = promise->promiseResult;
    enqueueMicrotask([this, child, onFulfilled, res]() {
      if (!onFulfilled) {
        resolvePromise(child, res);
        return;
      }
      try {
        Value next = call(Value::Object(onFulfilled), Value::Undefined(), {res});
        resolvePromise(child, std::move(next));
      } catch (const JsException& ex) {
        rejectPromise(child, ex.thrown);
      }
    });
  } else {
    Value err = promise->promiseResult;
    enqueueMicrotask([this, child, onRejected, err]() {
      if (!onRejected) {
        rejectPromise(child, err);
        return;
      }
      try {
        Value next = call(Value::Object(onRejected), Value::Undefined(), {err});
        resolvePromise(child, std::move(next));
      } catch (const JsException& ex) {
        rejectPromise(child, ex.thrown);
      }
    });
  }
  return child;
}

uint64_t Runtime::setTimeout(JsObject* callback, int64_t delayMs,
                             std::vector<Value> args) {
  uint64_t id = mNextTimerId++;
  mTimers.push_back({id, std::max<int64_t>(0, delayMs), callback,
                     std::move(args), false});
  return id;
}

void Runtime::clearTimeout(uint64_t id) {
  for (auto& t : mTimers) {
    if (t.id == id) t.cancelled = true;
  }
}

size_t Runtime::runAllTimers(size_t maxIterations) {
  size_t executed = 0;
  while (!mTimers.empty() && executed < maxIterations) {
    // Выполняем в порядке минимальной задержки
    auto it = std::min_element(
        mTimers.begin(), mTimers.end(),
        [](const TimerEntry& a, const TimerEntry& b) {
          return a.delayMs < b.delayMs;
        });
    TimerEntry entry = std::move(*it);
    mTimers.erase(it);
    if (entry.cancelled || !entry.callback) continue;
    try {
      call(Value::Object(entry.callback), Value::Object(mGlobalObj), entry.args);
      drainMicrotasks();
    } catch (const JsException&) {
      // Исключения в таймерах не роняют event loop
    }
    ++executed;
  }
  return executed;
}

//-----------------------------------------------------------------------------
// Доступ к свойствам и сборщик мусора
//-----------------------------------------------------------------------------

Value Runtime::getProperty(const Value& target, const std::string& key) {
  if (target.isNullish()) {
    throwError("TypeError", "Cannot read properties of " + target.toString() +
                                " (reading '" + key + "')");
  }
  if (target.isObject()) {
    return target.objVal->get(key, this, target.objVal);
  }
  if (target.isString()) {
    if (key == "length") {
      return Value::Number(static_cast<double>(target.strVal.size()));
    }
    // Индексация строки str[i]
    bool isDigits = !key.empty() &&
                    std::all_of(key.begin(), key.end(), [](unsigned char c) {
                      return std::isdigit(c) != 0;
                    });
    if (isDigits) {
      size_t idx = static_cast<size_t>(std::strtoull(key.c_str(), nullptr, 10));
      if (idx < target.strVal.size()) {
        return Value::String(std::string(1, target.strVal[idx]));
      }
      return Value::Undefined();
    }
    return mStringProto->get(key, this, nullptr);
  }
  if (target.isNumber()) {
    return mNumberProto->get(key, this, nullptr);
  }
  return mObjectProto->get(key, this, nullptr);
}

void Runtime::setProperty(const Value& target, const std::string& key,
                          Value val) {
  if (target.isNullish()) {
    throwError("TypeError", "Cannot set properties of " + target.toString());
  }
  if (target.isObject()) {
    target.objVal->set(key, std::move(val), this, target.objVal);
  }
}

bool Runtime::instanceOf(const Value& lhs, const Value& rhs) {
  if (!lhs.isObject() || !rhs.isObject()) return false;
  Value protoVal = rhs.objVal->get("prototype", this, rhs.objVal);
  if (!protoVal.isObject()) return false;
  JsObject* targetProto = protoVal.objVal;
  for (JsObject* cur = lhs.objVal->prototype(); cur != nullptr;
       cur = cur->prototype()) {
    if (cur == targetProto) return true;
  }
  return false;
}

std::vector<Value> Runtime::iterateToVector(const Value& iterable) {
  std::vector<Value> elems;
  if (iterable.isObject()) {
    JsObject* obj = iterable.objVal;
    // Сначала проверяем пользовательский протокол [Symbol.iterator]() (ES2015 §7.4)
    Value iterFn = obj->get("Symbol(Symbol.iterator)", this, obj);
    if (iterFn.isCallable()) {
      Value iter = call(iterFn, iterable, {});
      if (iter.isObject()) {
        for (size_t guard = 0; guard < 65536; ++guard) {
          Value nextFn = iter.objVal->get("next", this, iter.objVal);
          if (!nextFn.isCallable()) break;
          Value step = call(nextFn, iter, {});
          if (!step.isObject()) break;
          if (step.objVal->get("done", this, step.objVal).toBoolean()) break;
          elems.push_back(step.objVal->get("value", this, step.objVal));
        }
      }
      return elems;
    }
    if (obj->kind() == ObjectKind::Array) {
      return obj->elements;
    }
    if (obj->kind() == ObjectKind::Set) {
      return obj->setEntries;
    }
    if (obj->kind() == ObjectKind::Map) {
      for (const auto& [k, v] : obj->mapEntries) {
        elems.push_back(Value::Object(newArray({k, v})));
      }
      return elems;
    }
    if (obj->kind() == ObjectKind::TypedArray) {
      size_t len = obj->get("length", this, obj).toUint32();
      elems.reserve(len);
      for (size_t i = 0; i < len; ++i) {
        elems.push_back(obj->get(std::to_string(i), this, obj));
      }
      return elems;
    }
  } else if (iterable.isString()) {
    elems.reserve(iterable.strVal.size());
    for (char ch : iterable.strVal) {
      elems.push_back(Value::String(std::string(1, ch)));
    }
  }
  return elems;
}

void Runtime::TraceAllRoots(const std::function<void(GcCell*)>& mark) {
  mark(mGlobalObj);
  mark(mGlobalEnv);
  mark(mObjectProto);
  mark(mArrayProto);
  mark(mFunctionProto);
  mark(mStringProto);
  mark(mNumberProto);
  mark(mMapProto);
  mark(mSetProto);
  mark(mRegExpProto);
  mark(mDateProto);
  mark(mErrorProto);
  mark(mPromiseProto);
  mark(mTypedArrayProto);

  for (auto& v : mStack) {
    if (v.isObject()) mark(v.objVal);
  }
  for (auto& f : mFrames) {
    if (f.env) mark(f.env);
    if (f.thisVal.isObject()) mark(f.thisVal.objVal);
    for (auto& th : f.tryStack) {
      if (th.env) mark(th.env);
    }
  }
  for (GcCell* r : mTempRoots) mark(r);
  for (auto& t : mTimers) {
    if (!t.cancelled && t.callback) mark(t.callback);
    for (auto& a : t.args) {
      if (a.isObject()) mark(a.objVal);
    }
  }
}

size_t Runtime::collectGarbage() {
  return mHeap.collect(
      [this](const std::function<void(GcCell*)>& mark) { TraceAllRoots(mark); });
}

void Runtime::maybeCollectGarbage() {
  if (mHeap.allocsSinceGc() >= mHeap.gcThreshold()) {
    collectGarbage();
  }
}

//-----------------------------------------------------------------------------
// Вызовы функций, конструкторов и главный цикл интерпретации байткода
//-----------------------------------------------------------------------------

Value Runtime::call(const Value& callee, const Value& thisVal,
                    const std::vector<Value>& args) {
  if (!callee.isCallable()) {
    throwError("TypeError", callee.toString() + " is not a function");
  }
  JsObject* fn = callee.objVal;
  if (fn->kind() == ObjectKind::Proxy && fn->proxyTarget) {
    if (fn->proxyHandler) {
      Value trap = fn->proxyHandler->get("apply", this, fn->proxyHandler);
      if (trap.isCallable()) {
        return call(trap, Value::Object(fn->proxyHandler),
                    {Value::Object(fn->proxyTarget), thisVal,
                     Value::Object(newArray(args))});
      }
    }
    return call(Value::Object(fn->proxyTarget), thisVal, args);
  }
  if (fn->kind() == ObjectKind::NativeFunction) {
    return fn->nativeFn(*this, thisVal, args);
  }

  Environment* callEnv = mHeap.allocate<Environment>(
      fn->closureEnv ? fn->closureEnv : mGlobalEnv);
  if (!fn->funcName.empty()) {
    callEnv->define(fn->funcName, callee, true, true);
  }
  for (size_t i = 0; i < fn->paramNames.size(); ++i) {
    callEnv->define(fn->paramNames[i],
                    i < args.size() ? args[i] : Value::Undefined(), false, true);
  }
  if (!fn->restParam.empty()) {
    std::vector<Value> rest;
    for (size_t i = fn->paramNames.size(); i < args.size(); ++i) {
      rest.push_back(args[i]);
    }
    callEnv->define(fn->restParam, Value::Object(newArray(std::move(rest))),
                    false, true);
  }
  if (!fn->isArrow) {
    callEnv->define("arguments", Value::Object(newArray(args)), false, true);
  }
  if (fn->homeObject) {
    callEnv->define("__super__", Value::Object(fn->homeObject), true, true);
  }

  Value boundThis = fn->isArrow ? (fn->closureEnv && fn->closureEnv->get("this")
                                       ? *fn->closureEnv->get("this")
                                       : thisVal)
                                : thisVal;
  if (!fn->isArrow) {
    callEnv->define("this", boundThis, true, true);
  }

  if (fn->isAsync) {
    JsObject* prom = newPromise();
    try {
      Value res = ExecuteChunk(fn->chunk, callEnv, boundThis);
      resolvePromise(prom, std::move(res));
    } catch (const JsException& ex) {
      rejectPromise(prom, ex.thrown);
    }
    return Value::Object(prom);
  }

  return ExecuteChunk(fn->chunk, callEnv, boundThis);
}

Value Runtime::construct(const Value& ctor, const std::vector<Value>& args) {
  if (!ctor.isCallable()) {
    throwError("TypeError", ctor.toString() + " is not a constructor");
  }
  JsObject* ctorObj = ctor.objVal;
  if (ctorObj->kind() == ObjectKind::Proxy && ctorObj->proxyTarget) {
    if (ctorObj->proxyHandler) {
      Value trap = ctorObj->proxyHandler->get("construct", this, ctorObj->proxyHandler);
      if (trap.isCallable()) {
        return call(trap, Value::Object(ctorObj->proxyHandler),
                    {Value::Object(ctorObj->proxyTarget),
                     Value::Object(newArray(args)), ctor});
      }
    }
    return construct(Value::Object(ctorObj->proxyTarget), args);
  }
  Value protoVal = ctorObj->get("prototype", this, ctorObj);
  JsObject* proto = protoVal.isObject() ? protoVal.objVal : mObjectProto;
  JsObject* instance = newObject(proto);
  pushTempRoot(instance);
  Value res;
  try {
    res = call(ctor, Value::Object(instance), args);
  } catch (...) {
    popTempRoot();
    throw;
  }
  popTempRoot();
  return res.isObject() ? res : Value::Object(instance);
}

EvalResult Runtime::evaluate(std::string_view source) {
  EvalResult out;
  auto compiled = CompileScript(source);
  if (!compiled.ok) {
    out.ok = false;
    out.error = "SyntaxError (line " + std::to_string(compiled.errorLine) +
                "): " + compiled.errorMessage;
    return out;
  }
  mExecutedSteps = 0;
  try {
    out.value = ExecuteChunk(compiled.chunk, mGlobalEnv, Value::Object(mGlobalObj));
    drainMicrotasks();
    out.ok = true;
  } catch (const JsException& ex) {
    out.ok = false;
    out.error = ex.thrown.toString();
  } catch (const std::exception& ex) {
    out.ok = false;
    out.error = ex.what();
  }
  return out;
}

Value Runtime::ExecuteChunk(std::shared_ptr<BytecodeChunk> chunk,
                            Environment* env, Value thisVal) {
  // Защита от переполнения стека вызовов при глубокой рекурсии JS (в т.ч. под ASan)
  constexpr size_t kMaxCallDepth = 128;
  if (mFrames.size() >= kMaxCallDepth) {
    throwError("RangeError", "Maximum call stack size exceeded");
  }

  // Hoisting var и function-деклараций в начале чанка (как в SpiderMonkey)
  for (const auto& vName : chunk->hoistedVars) {
    if (!env->hasOwn(vName)) env->define(vName, Value::Undefined(), false, true);
  }
  for (const auto& [fName, fnIdx] : chunk->hoistedFuncs) {
    const auto& proto = chunk->functions[static_cast<size_t>(fnIdx)];
    auto* fn = mHeap.allocate<JsObject>(ObjectKind::Function, mFunctionProto);
    fn->funcName = proto.name;
    fn->paramNames = proto.params;
    fn->restParam = proto.restParam;
    fn->chunk = proto.chunk;
    fn->closureEnv = env;
    fn->isArrow = proto.isArrow;
    fn->isAsync = proto.isAsync;
    fn->defineData("name", Value::String(fn->funcName), false, false, true);
    fn->defineData("prototype", Value::Object(newObject(mObjectProto)), true,
                   false, false);
    env->define(fName, Value::Object(fn), false, true);
    if (env == mGlobalEnv) mGlobalObj->defineData(fName, Value::Object(fn));
  }

  CallFrame frame;
  frame.chunk = std::move(chunk);
  frame.env = env;
  frame.thisVal = std::move(thisVal);
  frame.stackBase = mStack.size();
  frame.ip = 0;
  mFrames.push_back(std::move(frame));

  auto popVal = [&]() -> Value {
    if (mStack.size() <= mFrames.back().stackBase) return Value::Undefined();
    Value v = std::move(mStack.back());
    mStack.pop_back();
    return v;
  };

  while (!mFrames.empty()) {
    CallFrame& f = mFrames.back();
    const auto& code = f.chunk->code;
    if (f.ip < 0 || static_cast<size_t>(f.ip) >= code.size()) {
      mStack.resize(f.stackBase);
      mFrames.pop_back();
      return Value::Undefined();
    }

    if (++mExecutedSteps > mStepLimit) {
      mStack.resize(f.stackBase);
      mFrames.pop_back();
      throwError("RangeError", "Maximum execution step limit exceeded");
    }

    const Instruction ins = code[static_cast<size_t>(f.ip++)];
    try {
      switch (ins.op) {
        case OpCode::Nop:
          break;
        case OpCode::Pop:
          (void)popVal();
          break;
        case OpCode::Dup:
          mStack.push_back(mStack.empty() ? Value::Undefined() : mStack.back());
          break;
        case OpCode::Swap:
          if (mStack.size() >= 2) {
            std::swap(mStack[mStack.size() - 1], mStack[mStack.size() - 2]);
          }
          break;
        case OpCode::PushConst:
          mStack.push_back(f.chunk->constants[static_cast<size_t>(ins.operand)]);
          break;
        case OpCode::PushUndefined:
          mStack.push_back(Value::Undefined());
          break;
        case OpCode::PushNull:
          mStack.push_back(Value::Null());
          break;
        case OpCode::PushTrue:
          mStack.push_back(Value::Bool(true));
          break;
        case OpCode::PushFalse:
          mStack.push_back(Value::Bool(false));
          break;
        case OpCode::PushThis:
          mStack.push_back(f.thisVal);
          break;

        case OpCode::PushScope:
          f.env = mHeap.allocate<Environment>(f.env);
          break;
        case OpCode::PopScope:
          if (f.env && f.env->outer()) f.env = f.env->outer();
          break;
        case OpCode::DeclareVar: {
          const std::string& name =
              f.chunk->constants[static_cast<size_t>(ins.operand)].strVal;
          Value val = popVal();
          bool isConst = (ins.flags == 1);
          f.env->define(name, val, isConst, true);
          if (f.env == mGlobalEnv && ins.flags == 2) {
            mGlobalObj->defineData(name, val);
          }
          break;
        }
        case OpCode::GetVar: {
          const std::string& name =
              f.chunk->constants[static_cast<size_t>(ins.operand)].strVal;
          if (auto v = f.env->get(name); v.has_value()) {
            mStack.push_back(*v);
          } else if (mGlobalObj->hasProperty(name)) {
            mStack.push_back(mGlobalObj->get(name, this, mGlobalObj));
          } else if (name == "undefined") {
            mStack.push_back(Value::Undefined());
          } else {
            throwError("ReferenceError", name + " is not defined");
          }
          break;
        }
        case OpCode::SetVar: {
          const std::string& name =
              f.chunk->constants[static_cast<size_t>(ins.operand)].strVal;
          Value val = mStack.back();
          bool wasConst = false;
          if (!f.env->assign(name, val, &wasConst)) {
            if (wasConst) {
              throwError("TypeError", "Assignment to constant variable '" + name + "'");
            }
            mGlobalObj->set(name, val, this, mGlobalObj);
            mGlobalEnv->define(name, val, false, true);
          } else if (f.env == mGlobalEnv && mGlobalObj->hasOwn(name)) {
            mGlobalObj->set(name, val, this, mGlobalObj);
          }
          break;
        }
        case OpCode::TypeOfVar: {
          const std::string& name =
              f.chunk->constants[static_cast<size_t>(ins.operand)].strVal;
          if (auto v = f.env->get(name); v.has_value()) {
            mStack.push_back(Value::String(v->typeOf()));
          } else if (mGlobalObj->hasProperty(name)) {
            mStack.push_back(
                Value::String(mGlobalObj->get(name, this, mGlobalObj).typeOf()));
          } else {
            mStack.push_back(Value::String("undefined"));
          }
          break;
        }

        case OpCode::NewObject:
          mStack.push_back(Value::Object(newObject()));
          break;
        case OpCode::NewArray: {
          std::vector<Value> elems(static_cast<size_t>(ins.operand));
          for (int32_t i = ins.operand - 1; i >= 0; --i) {
            elems[static_cast<size_t>(i)] = popVal();
          }
          mStack.push_back(Value::Object(newArray(std::move(elems))));
          break;
        }
        case OpCode::ArrayPush: {
          Value v = popVal();
          Value& arr = mStack.back();
          if (arr.isObject() && arr.objVal->kind() == ObjectKind::Array) {
            arr.objVal->elements.push_back(std::move(v));
          }
          break;
        }
        case OpCode::ArraySpread: {
          Value src = popVal();
          Value& arr = mStack.back();
          if (arr.isObject() && arr.objVal->kind() == ObjectKind::Array) {
            auto elems = iterateToVector(src);
            arr.objVal->elements.insert(arr.objVal->elements.end(),
                                        elems.begin(), elems.end());
          }
          break;
        }
        case OpCode::ObjectSpread: {
          Value src = popVal();
          Value& dst = mStack.back();
          if (dst.isObject() && src.isObject()) {
            for (const auto& k : src.objVal->ownEnumerableKeys()) {
              dst.objVal->set(k, src.objVal->get(k, this, src.objVal), this,
                              dst.objVal);
            }
          }
          break;
        }
        case OpCode::GetProp: {
          const std::string& key =
              f.chunk->constants[static_cast<size_t>(ins.operand)].strVal;
          Value obj = popVal();
          mStack.push_back(getProperty(obj, key));
          break;
        }
        case OpCode::GetPropOpt: {
          const std::string& key =
              f.chunk->constants[static_cast<size_t>(ins.operand)].strVal;
          Value obj = popVal();
          mStack.push_back(obj.isNullish() ? Value::Undefined()
                                           : getProperty(obj, key));
          break;
        }
        case OpCode::SetProp: {
          const std::string& key =
              f.chunk->constants[static_cast<size_t>(ins.operand)].strVal;
          Value val = popVal();
          Value obj = popVal();
          setProperty(obj, key, val);
          mStack.push_back(std::move(val));
          break;
        }
        case OpCode::GetElem: {
          Value key = popVal();
          Value obj = popVal();
          mStack.push_back(getProperty(obj, key.toString()));
          break;
        }
        case OpCode::GetElemOpt: {
          Value key = popVal();
          Value obj = popVal();
          mStack.push_back(obj.isNullish() ? Value::Undefined()
                                           : getProperty(obj, key.toString()));
          break;
        }
        case OpCode::SetElem: {
          Value val = popVal();
          Value key = popVal();
          Value obj = popVal();
          setProperty(obj, key.toString(), val);
          mStack.push_back(std::move(val));
          break;
        }
        case OpCode::DeleteProp: {
          const std::string& key =
              f.chunk->constants[static_cast<size_t>(ins.operand)].strVal;
          Value obj = popVal();
          bool ok = obj.isObject() ? obj.objVal->deleteProperty(key, this) : true;
          mStack.push_back(Value::Bool(ok));
          break;
        }
        case OpCode::DeleteElem: {
          Value key = popVal();
          Value obj = popVal();
          bool ok = obj.isObject()
                        ? obj.objVal->deleteProperty(key.toString(), this)
                        : true;
          mStack.push_back(Value::Bool(ok));
          break;
        }
        case OpCode::DefineMethod: {
          const std::string& key =
              f.chunk->constants[static_cast<size_t>(ins.operand)].strVal;
          Value fn = popVal();
          Value& obj = mStack.back();
          if (obj.isObject()) obj.objVal->defineData(key, fn, true, false, true);
          break;
        }
        case OpCode::DefineGetter: {
          const std::string& key =
              f.chunk->constants[static_cast<size_t>(ins.operand)].strVal;
          Value fn = popVal();
          Value& obj = mStack.back();
          if (obj.isObject() && fn.isObject()) {
            auto* existing = obj.objVal->getOwnDescriptor(key);
            JsObject* setter =
                (existing && existing->isAccessor) ? existing->setter : nullptr;
            obj.objVal->defineAccessor(key, fn.objVal, setter, true, true);
          }
          break;
        }
        case OpCode::DefineSetter: {
          const std::string& key =
              f.chunk->constants[static_cast<size_t>(ins.operand)].strVal;
          Value fn = popVal();
          Value& obj = mStack.back();
          if (obj.isObject() && fn.isObject()) {
            auto* existing = obj.objVal->getOwnDescriptor(key);
            JsObject* getter =
                (existing && existing->isAccessor) ? existing->getter : nullptr;
            obj.objVal->defineAccessor(key, getter, fn.objVal, true, true);
          }
          break;
        }
        case OpCode::CreateClosure: {
          const auto& proto =
              f.chunk->functions[static_cast<size_t>(ins.operand)];
          auto* fn = mHeap.allocate<JsObject>(ObjectKind::Function, mFunctionProto);
          fn->funcName = proto.name;
          fn->paramNames = proto.params;
          fn->restParam = proto.restParam;
          fn->chunk = proto.chunk;
          fn->closureEnv = f.env;
          fn->isArrow = proto.isArrow;
          fn->isAsync = proto.isAsync;
          fn->defineData("name", Value::String(fn->funcName), false, false, true);
          if (!fn->isArrow) {
            auto* fnProtoObj = newObject(mObjectProto);
            fnProtoObj->defineData("constructor", Value::Object(fn), true, false, true);
            fn->defineData("prototype", Value::Object(fnProtoObj), true, false, false);
          }
          mStack.push_back(Value::Object(fn));
          break;
        }
        case OpCode::CreateClass: {
          Value ctorVal = popVal();
          JsObject* superCtor = nullptr;
          if (ins.flags == 1) {
            Value s = popVal();
            if (s.isObject()) superCtor = s.objVal;
          }
          if (ctorVal.isObject() && superCtor) {
            ctorVal.objVal->homeObject = superCtor;
            ctorVal.objVal->setPrototype(superCtor);
            Value superProto = superCtor->get("prototype", this, superCtor);
            Value myProto = ctorVal.objVal->get("prototype", this, ctorVal.objVal);
            if (myProto.isObject() && superProto.isObject()) {
              myProto.objVal->setPrototype(superProto.objVal);
            }
          }
          mStack.push_back(std::move(ctorVal));
          break;
        }
        case OpCode::NewRegExp: {
          const std::string& raw =
              f.chunk->constants[static_cast<size_t>(ins.operand)].strVal;
          size_t sep = raw.find('\0');
          std::string pat = (sep == std::string::npos) ? raw : raw.substr(0, sep);
          std::string flg = (sep == std::string::npos) ? "" : raw.substr(sep + 1);
          mStack.push_back(Value::Object(newRegExp(std::move(pat), std::move(flg))));
          break;
        }

        case OpCode::Add: {
          Value b = popVal();
          Value a = popVal();
          if (a.isString() || b.isString()) {
            mStack.push_back(Value::String(a.toString() + b.toString()));
          } else {
            mStack.push_back(Value::Number(a.toNumber() + b.toNumber()));
          }
          break;
        }
        case OpCode::Sub: {
          Value b = popVal();
          Value a = popVal();
          mStack.push_back(Value::Number(a.toNumber() - b.toNumber()));
          break;
        }
        case OpCode::Mul: {
          Value b = popVal();
          Value a = popVal();
          mStack.push_back(Value::Number(a.toNumber() * b.toNumber()));
          break;
        }
        case OpCode::Div: {
          Value b = popVal();
          Value a = popVal();
          mStack.push_back(Value::Number(a.toNumber() / b.toNumber()));
          break;
        }
        case OpCode::Mod: {
          Value b = popVal();
          Value a = popVal();
          mStack.push_back(Value::Number(std::fmod(a.toNumber(), b.toNumber())));
          break;
        }
        case OpCode::Pow: {
          Value b = popVal();
          Value a = popVal();
          mStack.push_back(Value::Number(std::pow(a.toNumber(), b.toNumber())));
          break;
        }
        case OpCode::Neg: {
          Value a = popVal();
          mStack.push_back(Value::Number(-a.toNumber()));
          break;
        }
        case OpCode::Pos: {
          Value a = popVal();
          mStack.push_back(Value::Number(a.toNumber()));
          break;
        }
        case OpCode::BitNot: {
          Value a = popVal();
          mStack.push_back(Value::Number(static_cast<double>(~a.toInt32())));
          break;
        }
        case OpCode::Not: {
          Value a = popVal();
          mStack.push_back(Value::Bool(!a.toBoolean()));
          break;
        }
        case OpCode::TypeOf: {
          Value a = popVal();
          mStack.push_back(Value::String(a.typeOf()));
          break;
        }
        case OpCode::Void: {
          (void)popVal();
          mStack.push_back(Value::Undefined());
          break;
        }
        case OpCode::BitAnd: {
          Value b = popVal();
          Value a = popVal();
          mStack.push_back(Value::Number(static_cast<double>(a.toInt32() & b.toInt32())));
          break;
        }
        case OpCode::BitOr: {
          Value b = popVal();
          Value a = popVal();
          mStack.push_back(Value::Number(static_cast<double>(a.toInt32() | b.toInt32())));
          break;
        }
        case OpCode::BitXor: {
          Value b = popVal();
          Value a = popVal();
          mStack.push_back(Value::Number(static_cast<double>(a.toInt32() ^ b.toInt32())));
          break;
        }
        case OpCode::Shl: {
          Value b = popVal();
          Value a = popVal();
          uint32_t s = b.toUint32() & 31U;
          int32_t res = static_cast<int32_t>(static_cast<uint32_t>(a.toInt32()) << s);
          mStack.push_back(Value::Number(static_cast<double>(res)));
          break;
        }
        case OpCode::Shr: {
          Value b = popVal();
          Value a = popVal();
          uint32_t s = b.toUint32() & 31U;
          mStack.push_back(Value::Number(static_cast<double>(a.toInt32() >> s)));
          break;
        }
        case OpCode::UShr: {
          Value b = popVal();
          Value a = popVal();
          uint32_t s = b.toUint32() & 31U;
          mStack.push_back(Value::Number(static_cast<double>(a.toUint32() >> s)));
          break;
        }
        case OpCode::Eq: {
          Value b = popVal();
          Value a = popVal();
          mStack.push_back(Value::Bool(Value::abstractEquals(a, b)));
          break;
        }
        case OpCode::Neq: {
          Value b = popVal();
          Value a = popVal();
          mStack.push_back(Value::Bool(!Value::abstractEquals(a, b)));
          break;
        }
        case OpCode::StrictEq: {
          Value b = popVal();
          Value a = popVal();
          mStack.push_back(Value::Bool(Value::strictEquals(a, b)));
          break;
        }
        case OpCode::StrictNeq: {
          Value b = popVal();
          Value a = popVal();
          mStack.push_back(Value::Bool(!Value::strictEquals(a, b)));
          break;
        }
        case OpCode::Lt:
        case OpCode::Lte:
        case OpCode::Gt:
        case OpCode::Gte: {
          Value b = popVal();
          Value a = popVal();
          bool res = false;
          if (a.isString() && b.isString()) {
            res = (ins.op == OpCode::Lt)    ? (a.strVal < b.strVal)
                  : (ins.op == OpCode::Lte) ? (a.strVal <= b.strVal)
                  : (ins.op == OpCode::Gt)  ? (a.strVal > b.strVal)
                                            : (a.strVal >= b.strVal);
          } else {
            double na = a.toNumber(), nb = b.toNumber();
            res = (ins.op == OpCode::Lt)    ? (na < nb)
                  : (ins.op == OpCode::Lte) ? (na <= nb)
                  : (ins.op == OpCode::Gt)  ? (na > nb)
                                            : (na >= nb);
          }
          mStack.push_back(Value::Bool(res));
          break;
        }
        case OpCode::In: {
          Value obj = popVal();
          Value key = popVal();
          if (!obj.isObject()) {
            throwError("TypeError", "Cannot use 'in' operator on non-object");
          }
          mStack.push_back(Value::Bool(obj.objVal->hasProperty(key.toString(), this)));
          break;
        }
        case OpCode::InstanceOf: {
          Value rhs = popVal();
          Value lhs = popVal();
          mStack.push_back(Value::Bool(instanceOf(lhs, rhs)));
          break;
        }

        case OpCode::Jump:
          f.ip = ins.operand;
          break;
        case OpCode::JumpIfFalse:
          if (!popVal().toBoolean()) f.ip = ins.operand;
          break;
        case OpCode::JumpIfTrue:
          if (popVal().toBoolean()) f.ip = ins.operand;
          break;
        case OpCode::JumpIfFalseKeep:
          if (!mStack.back().toBoolean()) f.ip = ins.operand;
          break;
        case OpCode::JumpIfTrueKeep:
          if (mStack.back().toBoolean()) f.ip = ins.operand;
          break;
        case OpCode::JumpIfNotNullishKeep:
          if (!mStack.back().isNullish()) f.ip = ins.operand;
          break;
        case OpCode::JumpIfNullish:
          if (mStack.back().isNullish()) {
            mStack.back() = Value::Undefined();
            f.ip = ins.operand;
          }
          break;

        case OpCode::Call: {
          std::vector<Value> args(static_cast<size_t>(ins.operand));
          for (int32_t i = ins.operand - 1; i >= 0; --i) {
            args[static_cast<size_t>(i)] = popVal();
          }
          Value fn = popVal();
          Value ret = call(fn, Value::Undefined(), args);
          mStack.push_back(std::move(ret));
          break;
        }
        case OpCode::CallMethod: {
          std::vector<Value> args(static_cast<size_t>(ins.operand));
          for (int32_t i = ins.operand - 1; i >= 0; --i) {
            args[static_cast<size_t>(i)] = popVal();
          }
          Value fn = popVal();
          Value recv = popVal();
          Value ret = call(fn, recv, args);
          mStack.push_back(std::move(ret));
          break;
        }
        case OpCode::CallSpread: {
          Value argsArr = popVal();
          Value fn = popVal();
          Value recv = popVal();
          std::vector<Value> args;
          if (argsArr.isObject() && argsArr.objVal->kind() == ObjectKind::Array) {
            args = argsArr.objVal->elements;
          }
          mStack.push_back(call(fn, recv, args));
          break;
        }
        case OpCode::Construct: {
          std::vector<Value> args(static_cast<size_t>(ins.operand));
          for (int32_t i = ins.operand - 1; i >= 0; --i) {
            args[static_cast<size_t>(i)] = popVal();
          }
          Value ctor = popVal();
          mStack.push_back(construct(ctor, args));
          break;
        }
        case OpCode::ConstructSpread: {
          Value argsArr = popVal();
          Value ctor = popVal();
          std::vector<Value> args;
          if (argsArr.isObject() && argsArr.objVal->kind() == ObjectKind::Array) {
            args = argsArr.objVal->elements;
          }
          mStack.push_back(construct(ctor, args));
          break;
        }
        case OpCode::Await: {
          Value v = popVal();
          if (v.isObject() && v.objVal->kind() == ObjectKind::Promise) {
            drainMicrotasks();
            if (v.objVal->promiseState == PromiseState::Fulfilled) {
              mStack.push_back(v.objVal->promiseResult);
            } else if (v.objVal->promiseState == PromiseState::Rejected) {
              throw JsException{v.objVal->promiseResult};
            } else {
              mStack.push_back(Value::Undefined());
            }
          } else {
            mStack.push_back(std::move(v));
          }
          break;
        }
        case OpCode::Return: {
          Value ret = popVal();
          mStack.resize(f.stackBase);
          mFrames.pop_back();
          return ret;
        }
        case OpCode::PushTry:
          f.tryStack.push_back({ins.operand, mStack.size(), f.env});
          break;
        case OpCode::PopTry:
          if (!f.tryStack.empty()) f.tryStack.pop_back();
          break;
        case OpCode::Throw: {
          Value ex = popVal();
          throw JsException{std::move(ex)};
        }
        case OpCode::GetKeysArray: {
          Value obj = popVal();
          std::vector<Value> keys;
          if (obj.isObject()) {
            std::unordered_set<std::string> seen;
            for (JsObject* cur = obj.objVal; cur != nullptr;
                 cur = cur->prototype()) {
              for (const auto& k : cur->ownEnumerableKeys()) {
                if (seen.insert(k).second) keys.push_back(Value::String(k));
              }
            }
          }
          mStack.push_back(Value::Object(newArray(std::move(keys))));
          break;
        }
        case OpCode::ToArrayIter: {
          Value it = popVal();
          mStack.push_back(Value::Object(newArray(iterateToVector(it))));
          break;
        }
      }
    } catch (const JsException& ex) {
      CallFrame& cur = mFrames.back();
      if (!cur.tryStack.empty()) {
        auto handler = cur.tryStack.back();
        cur.tryStack.pop_back();
        mStack.resize(handler.stackDepth);
        cur.env = handler.env;
        mStack.push_back(ex.thrown);
        cur.ip = handler.catchIp;
      } else {
        mStack.resize(cur.stackBase);
        mFrames.pop_back();
        throw;
      }
    }
  }
  return Value::Undefined();
}

//-----------------------------------------------------------------------------
// RFC 8259 JSON.parse / JSON.stringify
//-----------------------------------------------------------------------------

namespace {

class JsonParser {
 public:
  JsonParser(Runtime& rt, std::string_view src) : mRt(rt), mSrc(src) {}

  Value parse() {
    skipWs();
    Value v = parseValue();
    skipWs();
    if (mPos != mSrc.size()) {
      mRt.throwError("SyntaxError", "Unexpected trailing characters in JSON");
    }
    return v;
  }

 private:
  void skipWs() {
    while (mPos < mSrc.size() &&
           (mSrc[mPos] == ' ' || mSrc[mPos] == '\t' || mSrc[mPos] == '\n' ||
            mSrc[mPos] == '\r')) {
      ++mPos;
    }
  }

  Value parseValue() {
    skipWs();
    if (mPos >= mSrc.size()) {
      mRt.throwError("SyntaxError", "Unexpected end of JSON input");
    }
    char c = mSrc[mPos];
    if (c == '"') return Value::String(parseString());
    if (c == '{') return parseObject();
    if (c == '[') return parseArray();
    if (c == 't' && mSrc.substr(mPos, 4) == "true") {
      mPos += 4;
      return Value::Bool(true);
    }
    if (c == 'f' && mSrc.substr(mPos, 5) == "false") {
      mPos += 5;
      return Value::Bool(false);
    }
    if (c == 'n' && mSrc.substr(mPos, 4) == "null") {
      mPos += 4;
      return Value::Null();
    }
    if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
      return parseNumber();
    }
    mRt.throwError("SyntaxError", std::string("Unexpected JSON token: ") + c);
  }

  std::string parseString() {
    ++mPos;  // '"'
    std::string out;
    while (mPos < mSrc.size() && mSrc[mPos] != '"') {
      if (mSrc[mPos] == '\\') {
        ++mPos;
        if (mPos >= mSrc.size()) mRt.throwError("SyntaxError", "Bad JSON escape");
        char e = mSrc[mPos++];
        switch (e) {
          case '"': out.push_back('"'); break;
          case '\\': out.push_back('\\'); break;
          case '/': out.push_back('/'); break;
          case 'b': out.push_back('\b'); break;
          case 'f': out.push_back('\f'); break;
          case 'n': out.push_back('\n'); break;
          case 'r': out.push_back('\r'); break;
          case 't': out.push_back('\t'); break;
          case 'u': {
            if (mPos + 4 > mSrc.size()) mRt.throwError("SyntaxError", "Bad \\u escape");
            std::string h(mSrc.substr(mPos, 4));
            mPos += 4;
            uint32_t cp = static_cast<uint32_t>(std::strtoul(h.c_str(), nullptr, 16));
            if (cp < 0x80) out.push_back(static_cast<char>(cp));
            else if (cp < 0x800) {
              out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
              out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else {
              out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
              out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
              out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
            break;
          }
          default:
            mRt.throwError("SyntaxError", "Invalid JSON escape");
        }
      } else {
        out.push_back(mSrc[mPos++]);
      }
    }
    if (mPos >= mSrc.size()) mRt.throwError("SyntaxError", "Unterminated JSON string");
    ++mPos;
    return out;
  }

  Value parseNumber() {
    size_t start = mPos;
    if (mSrc[mPos] == '-') ++mPos;
    while (mPos < mSrc.size() && std::isdigit(static_cast<unsigned char>(mSrc[mPos]))) ++mPos;
    if (mPos < mSrc.size() && mSrc[mPos] == '.') {
      ++mPos;
      while (mPos < mSrc.size() && std::isdigit(static_cast<unsigned char>(mSrc[mPos]))) ++mPos;
    }
    if (mPos < mSrc.size() && (mSrc[mPos] == 'e' || mSrc[mPos] == 'E')) {
      ++mPos;
      if (mPos < mSrc.size() && (mSrc[mPos] == '+' || mSrc[mPos] == '-')) ++mPos;
      while (mPos < mSrc.size() && std::isdigit(static_cast<unsigned char>(mSrc[mPos]))) ++mPos;
    }
    std::string s(mSrc.substr(start, mPos - start));
    return Value::Number(std::strtod(s.c_str(), nullptr));
  }

  Value parseArray() {
    ++mPos;  // '['
    std::vector<Value> elems;
    skipWs();
    if (mPos < mSrc.size() && mSrc[mPos] == ']') {
      ++mPos;
      return Value::Object(mRt.newArray(std::move(elems)));
    }
    while (true) {
      elems.push_back(parseValue());
      skipWs();
      if (mPos < mSrc.size() && mSrc[mPos] == ',') {
        ++mPos;
        continue;
      }
      if (mPos < mSrc.size() && mSrc[mPos] == ']') {
        ++mPos;
        break;
      }
      mRt.throwError("SyntaxError", "Expected ',' or ']' in JSON array");
    }
    return Value::Object(mRt.newArray(std::move(elems)));
  }

  Value parseObject() {
    ++mPos;  // '{'
    JsObject* obj = mRt.newObject();
    skipWs();
    if (mPos < mSrc.size() && mSrc[mPos] == '}') {
      ++mPos;
      return Value::Object(obj);
    }
    while (true) {
      skipWs();
      if (mPos >= mSrc.size() || mSrc[mPos] != '"') {
        mRt.throwError("SyntaxError", "Expected string key in JSON object");
      }
      std::string key = parseString();
      skipWs();
      if (mPos >= mSrc.size() || mSrc[mPos] != ':') {
        mRt.throwError("SyntaxError", "Expected ':' in JSON object");
      }
      ++mPos;
      Value val = parseValue();
      obj->defineData(key, std::move(val));
      skipWs();
      if (mPos < mSrc.size() && mSrc[mPos] == ',') {
        ++mPos;
        continue;
      }
      if (mPos < mSrc.size() && mSrc[mPos] == '}') {
        ++mPos;
        break;
      }
      mRt.throwError("SyntaxError", "Expected ',' or '}' in JSON object");
    }
    return Value::Object(obj);
  }

  Runtime& mRt;
  std::string_view mSrc;
  size_t mPos{0};
};

std::string EscapeJsonString(const std::string& s) {
  std::string out;
  out.push_back('"');
  for (unsigned char c : s) {
    switch (c) {
      case '"': out.append("\\\""); break;
      case '\\': out.append("\\\\"); break;
      case '\b': out.append("\\b"); break;
      case '\f': out.append("\\f"); break;
      case '\n': out.append("\\n"); break;
      case '\r': out.append("\\r"); break;
      case '\t': out.append("\\t"); break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out.append(buf);
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  out.push_back('"');
  return out;
}

void StringifyRec(Runtime& rt, const Value& v, int indent, int depth,
                  std::unordered_set<const JsObject*>& visiting,
                  std::string& out) {
  switch (v.type) {
    case ValueType::Undefined:
    case ValueType::Symbol:
      out.append("null");
      return;
    case ValueType::Null:
      out.append("null");
      return;
    case ValueType::Boolean:
      out.append(v.boolVal ? "true" : "false");
      return;
    case ValueType::Number:
      if (!std::isfinite(v.numVal)) out.append("null");
      else out.append(v.toString());
      return;
    case ValueType::String:
      out.append(EscapeJsonString(v.strVal));
      return;
    case ValueType::Object: {
      if (!v.objVal) {
        out.append("null");
        return;
      }
      if (v.isCallable()) {
        out.append("null");
        return;
      }
      if (!visiting.insert(v.objVal).second) {
        rt.throwError("TypeError", "Converting circular structure to JSON");
      }
      std::string nl = indent > 0 ? "\n" : "";
      std::string pad(static_cast<size_t>((depth + 1) * indent), ' ');
      std::string closePad(static_cast<size_t>(depth * indent), ' ');

      if (v.objVal->kind() == ObjectKind::Array) {
        out.push_back('[');
        for (size_t i = 0; i < v.objVal->elements.size(); ++i) {
          if (i > 0) out.push_back(',');
          if (indent > 0) { out.append(nl); out.append(pad); }
          StringifyRec(rt, v.objVal->elements[i], indent, depth + 1, visiting, out);
        }
        if (indent > 0 && !v.objVal->elements.empty()) {
          out.append(nl);
          out.append(closePad);
        }
        out.push_back(']');
      } else {
        out.push_back('{');
        bool first = true;
        for (const auto& k : v.objVal->ownEnumerableKeys()) {
          Value pv = v.objVal->get(k, &rt, v.objVal);
          if (pv.isUndefined() || pv.isCallable() || pv.isSymbol()) continue;
          if (!first) out.push_back(',');
          first = false;
          if (indent > 0) { out.append(nl); out.append(pad); }
          out.append(EscapeJsonString(k));
          out.push_back(':');
          if (indent > 0) out.push_back(' ');
          StringifyRec(rt, pv, indent, depth + 1, visiting, out);
        }
        if (indent > 0 && !first) {
          out.append(nl);
          out.append(closePad);
        }
        out.push_back('}');
      }
      visiting.erase(v.objVal);
      return;
    }
  }
}

}  // namespace

Value JsonParse(Runtime& rt, std::string_view input) {
  JsonParser parser(rt, input);
  return parser.parse();
}

std::string JsonStringify(Runtime& rt, const Value& val, int indent) {
  if (val.isUndefined() || val.isCallable() || val.isSymbol()) return "";
  std::unordered_set<const JsObject*> visiting;
  std::string out;
  StringifyRec(rt, val, std::clamp(indent, 0, 10), 0, visiting, out);
  return out;
}

}  // namespace js
