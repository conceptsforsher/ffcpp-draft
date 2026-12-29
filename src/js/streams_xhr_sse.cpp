/* MPL 2.0 - js/streams_xhr_sse
 *
 * Реализация WHATWG Streams API, Compression Streams (zlib gzip/deflate),
 * XMLHttpRequest и Server-Sent Events EventSource (архитектурный перевод
 * dom/streams/, dom/xhr/XMLHttpRequestMainThread.cpp и dom/base/EventSource.cpp):
 *   - ReadableStream (start/pull/cancel, getReader, pipeTo, pipeThrough, tee)
 *   - WritableStream (start/write/close/abort, getWriter)
 *   - TransformStream (start/transform/flush, readable/writable)
 *   - TextEncoderStream / TextDecoderStream
 *   - CompressionStream / DecompressionStream ("gzip", "deflate", "deflate-raw")
 *     на реальной библиотеке ZLIB
 *   - XMLHttpRequest (readyState 0..4, заголовки, responseText/status/onload/onreadystatechange)
 *   - EventSource (SSE парсер text/event-stream: data:/event:/id:/retry:, lastEventId)
 */
#include <algorithm>
#include <cctype>
#include <cstring>
#include <deque>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef FFCPP_HAS_ZLIB
#include <zlib.h>
#endif

#include "js/dom_bridge.hpp"
#include "network/url/standard_url.hpp"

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

std::vector<uint8_t> ValueToBytes(const Value& v) {
  if (v.isObject() && v.objVal) {
    if (v.objVal->kind() == ObjectKind::TypedArray ||
        v.objVal->hostTag == "ArrayBuffer") {
      return v.objVal->rawBytes;
    }
  }
  std::string s = v.toString();
  return std::vector<uint8_t>(s.begin(), s.end());
}

#ifdef FFCPP_HAS_ZLIB
bool ZlibCompress(const std::vector<uint8_t>& input, int windowBits,
                  std::vector<uint8_t>& output) {
  z_stream zs{};
  if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, windowBits, 8,
                   Z_DEFAULT_STRATEGY) != Z_OK) {
    return false;
  }
  zs.next_in = const_cast<Bytef*>(input.data());
  zs.avail_in = static_cast<uInt>(input.size());

  uint8_t buf[4096];
  int ret = Z_OK;
  output.clear();
  while (ret == Z_OK) {
    zs.next_out = buf;
    zs.avail_out = sizeof(buf);
    ret = deflate(&zs, Z_FINISH);
    size_t produced = sizeof(buf) - zs.avail_out;
    if (produced > 0) output.insert(output.end(), buf, buf + produced);
  }
  deflateEnd(&zs);
  return ret == Z_STREAM_END;
}

bool ZlibDecompress(const std::vector<uint8_t>& input, int windowBits,
                    std::vector<uint8_t>& output) {
  z_stream zs{};
  if (inflateInit2(&zs, windowBits) != Z_OK) return false;
  zs.next_in = const_cast<Bytef*>(input.data());
  zs.avail_in = static_cast<uInt>(input.size());

  uint8_t buf[4096];
  int ret = Z_OK;
  output.clear();
  constexpr size_t kMaxDecompressed = 64U * 1024U * 1024U;
  while (ret == Z_OK) {
    zs.next_out = buf;
    zs.avail_out = sizeof(buf);
    ret = inflate(&zs, Z_NO_FLUSH);
    if (ret != Z_OK && ret != Z_STREAM_END && ret != Z_BUF_ERROR) {
      inflateEnd(&zs);
      return false;
    }
    size_t produced = sizeof(buf) - zs.avail_out;
    if (produced > 0) {
      if (output.size() + produced > kMaxDecompressed) {
        inflateEnd(&zs);
        return false;
      }
      output.insert(output.end(), buf, buf + produced);
    }
    if (ret == Z_BUF_ERROR) break;
  }
  inflateEnd(&zs);
  return ret == Z_STREAM_END;
}
#endif

int ParseCompressionWindowBits(Runtime& rt, std::string_view format) {
  std::string f = ToLowerAscii(format);
  if (f == "gzip") return 15 + 16;
  if (f == "deflate") return 15;
  if (f == "deflate-raw") return -15;
  rt.throwError("TypeError", "Unsupported compression format: " + std::string(format));
}

//-----------------------------------------------------------------------------
// Внутреннее состояние ReadableStream / WritableStream (без shared_ptr циклов!)
//-----------------------------------------------------------------------------

struct ReadableState {
  JsObject* queueArr{nullptr};
  size_t head{0};
  bool closed{false};
  bool errored{false};
  bool locked{false};
  Value errorReason;
  Value pullFn;
  Value cancelFn;
  JsObject* controllerObj{nullptr};
  JsObject* ownerStream{nullptr};

  bool empty() const noexcept {
    return !queueArr || head >= queueArr->elements.size();
  }
  size_t size() const noexcept {
    return (!queueArr || head >= queueArr->elements.size())
               ? 0
               : (queueArr->elements.size() - head);
  }
  void push(Value v) {
    if (queueArr) queueArr->elements.push_back(std::move(v));
  }
  Value pop() {
    Value v = queueArr->elements[head];
    queueArr->elements[head] = Value::Undefined();
    ++head;
    if (head >= 64 && head * 2 >= queueArr->elements.size()) {
      queueArr->elements.erase(queueArr->elements.begin(),
                               queueArr->elements.begin() + static_cast<ptrdiff_t>(head));
      head = 0;
    }
    return v;
  }
  void clear() {
    if (queueArr) queueArr->elements.clear();
    head = 0;
  }
  void setError(Value reason) {
    errored = true;
    errorReason = std::move(reason);
    if (ownerStream) {
      ownerStream->defineData("__err", errorReason, true, false, true);
    }
  }
};

struct WritableState {
  bool closed{false};
  bool aborted{false};
  bool locked{false};
  Value writeFn;
  Value closeFn;
  Value abortFn;
  std::function<void(Runtime&, const Value&)> nativeWrite;
  std::function<void(Runtime&)> nativeClose;
};

// Регистрация/снятие временного корня GC для асинхронных объектов (XHR/EventSource)
// на время ожидания микротаска, чтобы Mark-Sweep GC не освободил живой объект.
void PinAsyncObject(Runtime& rt, JsObject* obj) {
  Value arrVal = rt.globalObject()->get("__ffcpp_async_roots", &rt, rt.globalObject());
  JsObject* arr = nullptr;
  if (arrVal.isObject() && arrVal.objVal && arrVal.objVal->kind() == ObjectKind::Array) {
    arr = arrVal.objVal;
  } else {
    arr = rt.newArray();
    rt.globalObject()->defineData("__ffcpp_async_roots", Value::Object(arr), true, false, false);
  }
  arr->elements.push_back(Value::Object(obj));
}

void UnpinAsyncObject(Runtime& rt, JsObject* obj) {
  Value arrVal = rt.globalObject()->get("__ffcpp_async_roots", &rt, rt.globalObject());
  if (!arrVal.isObject() || !arrVal.objVal || arrVal.objVal->kind() != ObjectKind::Array) {
    return;
  }
  auto& elems = arrVal.objVal->elements;
  for (size_t i = 0; i < elems.size(); ++i) {
    if (elems[i].isObject() && elems[i].objVal == obj) {
      elems.erase(elems.begin() + static_cast<ptrdiff_t>(i));
      break;
    }
  }
}

JsObject* WrapReadableStream(Runtime& rt, std::shared_ptr<ReadableState> st) {
  auto* stream = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
  if (!st->queueArr) st->queueArr = rt.newArray();
  st->ownerStream = stream;
  stream->hostTag = "ReadableStream";
  stream->hostPtr = st.get();
  // Удерживаем очередь и колбэки на JS-объекте для точной трассировки Mark-Sweep GC
  stream->defineData("__q", Value::Object(st->queueArr), true, false, false);
  if (!st->pullFn.isUndefined()) {
    stream->defineData("__pull", st->pullFn, false, false, false);
  }
  if (!st->cancelFn.isUndefined()) {
    stream->defineData("__cancel", st->cancelFn, false, false, false);
  }
  if (st->controllerObj) {
    stream->defineData("__ctrl", Value::Object(st->controllerObj), false, false, false);
  }
  stream->hostGetter = [st](Runtime&, const std::string& k) -> std::optional<Value> {
    if (k == "locked") return Value::Bool(st->locked);
    return std::nullopt;
  };

  auto readOne = [st](Runtime& r) -> Value {
    JsObject* prom = r.newPromise();
    if (st->empty() && !st->closed && !st->errored && st->pullFn.isCallable()) {
      try {
        r.call(st->pullFn, Value::Undefined(),
               {st->controllerObj ? Value::Object(st->controllerObj) : Value::Undefined()});
      } catch (const JsException& ex) {
        st->setError(ex.thrown);
      }
    }
    if (st->errored) {
      r.rejectPromise(prom, st->errorReason);
      return Value::Object(prom);
    }
    auto* resObj = r.newObject();
    if (!st->empty()) {
      resObj->defineData("value", st->pop());
      resObj->defineData("done", Value::Bool(false));
    } else {
      resObj->defineData("value", Value::Undefined());
      resObj->defineData("done", Value::Bool(true));
    }
    r.resolvePromise(prom, Value::Object(resObj));
    return Value::Object(prom);
  };

  stream->defineData("getReader", Value::Object(rt.newNativeFunction(
      "getReader", [st, readOne](Runtime& r, Value, const std::vector<Value>&) {
        if (st->locked) {
          r.throwError("TypeError", "ReadableStream is already locked to a reader");
        }
        st->locked = true;
        auto* reader = r.newObject();
        reader->defineData("read", Value::Object(r.newNativeFunction(
            "read", [readOne](Runtime& r2, Value, const std::vector<Value>&) {
              return readOne(r2);
            })));
        reader->defineData("releaseLock", Value::Object(r.newNativeFunction(
            "releaseLock", [st](Runtime&, Value, const std::vector<Value>&) {
              st->locked = false;
              return Value::Undefined();
            })));
        reader->defineData("cancel", Value::Object(r.newNativeFunction(
            "cancel", [st](Runtime& r2, Value, const std::vector<Value>& a) {
              st->closed = true;
              st->clear();
              if (st->cancelFn.isCallable()) {
                r2.call(st->cancelFn, Value::Undefined(), a);
              }
              JsObject* p = r2.newPromise();
              r2.resolvePromise(p, Value::Undefined());
              return Value::Object(p);
            })));
        return Value::Object(reader);
      })));

  stream->defineData("cancel", Value::Object(rt.newNativeFunction(
      "cancel", [st](Runtime& r, Value, const std::vector<Value>& a) {
        st->closed = true;
        st->clear();
        if (st->cancelFn.isCallable()) {
          r.call(st->cancelFn, Value::Undefined(), a);
        }
        JsObject* p = r.newPromise();
        r.resolvePromise(p, Value::Undefined());
        return Value::Object(p);
      })));

  stream->defineData("tee", Value::Object(rt.newNativeFunction(
      "tee", [st](Runtime& r, Value, const std::vector<Value>&) {
        auto s1 = std::make_shared<ReadableState>();
        auto s2 = std::make_shared<ReadableState>();
        s1->queueArr = r.newArray();
        s2->queueArr = r.newArray();
        // Подтягиваем все чанки из pull, если поток ещё не закрыт
        size_t guard = 0;
        while (!st->closed && !st->errored && st->pullFn.isCallable() && guard < 1024) {
          size_t before = st->size();
          r.call(st->pullFn, Value::Undefined(),
                 {st->controllerObj ? Value::Object(st->controllerObj) : Value::Undefined()});
          if (st->size() == before && !st->closed) break;
          ++guard;
        }
        if (st->queueArr) {
          for (size_t i = st->head; i < st->queueArr->elements.size(); ++i) {
            s1->push(st->queueArr->elements[i]);
            s2->push(st->queueArr->elements[i]);
          }
        }
        s1->closed = true;
        s2->closed = true;
        st->clear();
        st->closed = true;
        return Value::Object(r.newArray({Value::Object(WrapReadableStream(r, s1)),
                                         Value::Object(WrapReadableStream(r, s2))}));
      })));

  stream->defineData("pipeTo", Value::Object(rt.newNativeFunction(
      "pipeTo", [st](Runtime& r, Value, const std::vector<Value>& a) {
        JsObject* prom = r.newPromise();
        if (a.empty() || !a[0].isObject() || !a[0].objVal ||
            a[0].objVal->hostTag != "WritableStream" || !a[0].objVal->hostPtr) {
          r.rejectPromise(prom, Value::Object(r.newError("TypeError", "pipeTo requires a WritableStream")));
          return Value::Object(prom);
        }
        auto* ws = static_cast<WritableState*>(a[0].objVal->hostPtr);
        size_t guard = 0;
        try {
          while (guard < 4096) {
            if (st->empty() && !st->closed && !st->errored && st->pullFn.isCallable()) {
              r.call(st->pullFn, Value::Undefined(),
                     {st->controllerObj ? Value::Object(st->controllerObj) : Value::Undefined()});
            }
            if (st->errored) {
              r.rejectPromise(prom, st->errorReason);
              return Value::Object(prom);
            }
            if (st->empty()) break;
            Value chunk = st->pop();
            if (ws->nativeWrite) {
              ws->nativeWrite(r, chunk);
            } else if (ws->writeFn.isCallable()) {
              r.call(ws->writeFn, Value::Undefined(), {chunk});
            }
            ++guard;
          }
          if (ws->nativeClose) {
            ws->nativeClose(r);
          } else if (ws->closeFn.isCallable()) {
            r.call(ws->closeFn, Value::Undefined(), {});
          }
          ws->closed = true;
          r.resolvePromise(prom, Value::Undefined());
        } catch (const JsException& ex) {
          r.rejectPromise(prom, ex.thrown);
        }
        return Value::Object(prom);
      })));

  stream->defineData("pipeThrough", Value::Object(rt.newNativeFunction(
      "pipeThrough", [stream](Runtime& r, Value thisVal, const std::vector<Value>& a) {
        if (a.empty() || !a[0].isObject() || !a[0].objVal) {
          r.throwError("TypeError", "pipeThrough requires a { readable, writable } transform object");
        }
        JsObject* self = (thisVal.isObject() && thisVal.objVal) ? thisVal.objVal : stream;
        Value writable = a[0].objVal->get("writable", &r, a[0].objVal);
        Value readable = a[0].objVal->get("readable", &r, a[0].objVal);
        Value pipeToFn = self->get("pipeTo", &r, self);
        r.call(pipeToFn, Value::Object(self), {writable});
        return readable;
      })));

  return stream;
}

JsObject* WrapWritableStream(Runtime& rt, std::shared_ptr<WritableState> ws) {
  auto* stream = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
  stream->hostTag = "WritableStream";
  stream->hostPtr = ws.get();
  if (!ws->writeFn.isUndefined()) stream->defineData("__write", ws->writeFn, false, false, false);
  if (!ws->closeFn.isUndefined()) stream->defineData("__close", ws->closeFn, false, false, false);
  if (!ws->abortFn.isUndefined()) stream->defineData("__abort", ws->abortFn, false, false, false);
  stream->hostGetter = [ws](Runtime&, const std::string& k) -> std::optional<Value> {
    if (k == "locked") return Value::Bool(ws->locked);
    return std::nullopt;
  };
  stream->defineData("getWriter", Value::Object(rt.newNativeFunction(
      "getWriter", [ws](Runtime& r, Value, const std::vector<Value>&) {
        if (ws->locked) r.throwError("TypeError", "WritableStream is already locked");
        ws->locked = true;
        auto* writer = r.newObject();
        writer->defineData("write", Value::Object(r.newNativeFunction(
            "write", [ws](Runtime& r2, Value, const std::vector<Value>& a) {
              JsObject* p = r2.newPromise();
              try {
                Value chunk = a.empty() ? Value::Undefined() : a[0];
                if (ws->nativeWrite) ws->nativeWrite(r2, chunk);
                else if (ws->writeFn.isCallable()) r2.call(ws->writeFn, Value::Undefined(), {chunk});
                r2.resolvePromise(p, Value::Undefined());
              } catch (const JsException& ex) {
                r2.rejectPromise(p, ex.thrown);
              }
              return Value::Object(p);
            })));
        writer->defineData("close", Value::Object(r.newNativeFunction(
            "close", [ws](Runtime& r2, Value, const std::vector<Value>&) {
              JsObject* p = r2.newPromise();
              try {
                if (!ws->closed) {
                  if (ws->nativeClose) ws->nativeClose(r2);
                  else if (ws->closeFn.isCallable()) r2.call(ws->closeFn, Value::Undefined(), {});
                  ws->closed = true;
                }
                r2.resolvePromise(p, Value::Undefined());
              } catch (const JsException& ex) {
                r2.rejectPromise(p, ex.thrown);
              }
              return Value::Object(p);
            })));
        writer->defineData("abort", Value::Object(r.newNativeFunction(
            "abort", [ws](Runtime& r2, Value, const std::vector<Value>& a) {
              ws->aborted = true;
              if (ws->abortFn.isCallable()) r2.call(ws->abortFn, Value::Undefined(), a);
              JsObject* p = r2.newPromise();
              r2.resolvePromise(p, Value::Undefined());
              return Value::Object(p);
            })));
        writer->defineData("releaseLock", Value::Object(r.newNativeFunction(
            "releaseLock", [ws](Runtime&, Value, const std::vector<Value>&) {
              ws->locked = false;
              return Value::Undefined();
            })));
        return Value::Object(writer);
      })));
  return stream;
}

JsObject* MakeTransformStreamPair(
    Runtime& rt,
    std::function<void(Runtime&, const Value&, std::shared_ptr<ReadableState>)> onChunk,
    std::function<void(Runtime&, std::shared_ptr<ReadableState>)> onFlush) {
  auto rs = std::make_shared<ReadableState>();
  rs->queueArr = rt.newArray();
  auto ws = std::make_shared<WritableState>();
  ws->nativeWrite = [rs, onChunk = std::move(onChunk)](Runtime& r, const Value& chunk) {
    if (onChunk) onChunk(r, chunk, rs);
    else rs->push(chunk);
  };
  ws->nativeClose = [rs, onFlush = std::move(onFlush)](Runtime& r) {
    if (onFlush) onFlush(r, rs);
    rs->closed = true;
  };
  auto* obj = rt.newObject();
  obj->defineData("readable", Value::Object(WrapReadableStream(rt, rs)));
  obj->defineData("writable", Value::Object(WrapWritableStream(rt, ws)));
  return obj;
}

}  // namespace

void DomBridge::InstallStreamsXhrAndSseApis() {
  auto defGlobal = [&](const std::string& name, Value v) {
    mRt.globalObject()->defineData(name, v);
    mRt.globalEnv()->define(name, std::move(v), false, true);
  };

  //===========================================================================
  // 1. ReadableStream / WritableStream / TransformStream (WHATWG Streams)
  //===========================================================================
  defGlobal("ReadableStream", Value::Object(mRt.newNativeFunction(
      "ReadableStream", [](Runtime& rt, Value, const std::vector<Value>& a) {
        auto st = std::make_shared<ReadableState>();
        st->queueArr = rt.newArray();
        auto* ctrl = rt.newObject();
        ctrl->defineData("enqueue", Value::Object(rt.newNativeFunction(
            "enqueue", [st](Runtime&, Value, const std::vector<Value>& ca) {
              if (!st->closed && !ca.empty()) st->push(ca[0]);
              return Value::Undefined();
            })));
        ctrl->defineData("close", Value::Object(rt.newNativeFunction(
            "close", [st](Runtime&, Value, const std::vector<Value>&) {
              st->closed = true;
              return Value::Undefined();
            })));
        ctrl->defineData("error", Value::Object(rt.newNativeFunction(
            "error", [st](Runtime&, Value, const std::vector<Value>& ca) {
              st->setError(ca.empty() ? Value::Undefined() : ca[0]);
              return Value::Undefined();
            })));
        st->controllerObj = ctrl;

        if (!a.empty() && a[0].isObject() && a[0].objVal) {
          JsObject* src = a[0].objVal;
          st->pullFn = src->get("pull", &rt, src);
          st->cancelFn = src->get("cancel", &rt, src);
          Value startFn = src->get("start", &rt, src);
          if (startFn.isCallable()) {
            rt.pushTempRoot(st->queueArr);
            rt.pushTempRoot(ctrl);
            try {
              rt.call(startFn, a[0], {Value::Object(ctrl)});
            } catch (...) {
              rt.popTempRoot();
              rt.popTempRoot();
              throw;
            }
            rt.popTempRoot();
            rt.popTempRoot();
          }
        }
        JsObject* streamObj = WrapReadableStream(rt, st);
        return Value::Object(streamObj);
      })));

  defGlobal("WritableStream", Value::Object(mRt.newNativeFunction(
      "WritableStream", [](Runtime& rt, Value, const std::vector<Value>& a) {
        auto ws = std::make_shared<WritableState>();
        if (!a.empty() && a[0].isObject() && a[0].objVal) {
          JsObject* sink = a[0].objVal;
          ws->writeFn = sink->get("write", &rt, sink);
          ws->closeFn = sink->get("close", &rt, sink);
          ws->abortFn = sink->get("abort", &rt, sink);
          Value startFn = sink->get("start", &rt, sink);
          if (startFn.isCallable()) {
            rt.call(startFn, a[0], {});
          }
        }
        return Value::Object(WrapWritableStream(rt, ws));
      })));

  defGlobal("TransformStream", Value::Object(mRt.newNativeFunction(
      "TransformStream", [](Runtime& rt, Value, const std::vector<Value>& a) {
        Value transformFn;
        Value flushFn;
        Value startFn;
        Value transformer = a.empty() ? Value::Undefined() : a[0];
        if (transformer.isObject() && transformer.objVal) {
          transformFn = transformer.objVal->get("transform", &rt, transformer.objVal);
          flushFn = transformer.objVal->get("flush", &rt, transformer.objVal);
          startFn = transformer.objVal->get("start", &rt, transformer.objVal);
        }
        auto makeCtrl = [](Runtime& r, std::shared_ptr<ReadableState> rs) -> JsObject* {
          auto* ctrl = r.newObject();
          ctrl->defineData("enqueue", Value::Object(r.newNativeFunction(
              "enqueue", [rs](Runtime&, Value, const std::vector<Value>& ca) {
                if (!rs->closed && !ca.empty()) rs->push(ca[0]);
                return Value::Undefined();
              })));
          ctrl->defineData("terminate", Value::Object(r.newNativeFunction(
              "terminate", [rs](Runtime&, Value, const std::vector<Value>&) {
                rs->closed = true;
                return Value::Undefined();
              })));
          return ctrl;
        };
        auto* pair = MakeTransformStreamPair(
            rt,
            [transformer, transformFn, makeCtrl](
                Runtime& r, const Value& chunk, std::shared_ptr<ReadableState> rs) {
              if (transformFn.isCallable()) {
                r.call(transformFn, transformer, {chunk, Value::Object(makeCtrl(r, rs))});
              } else {
                rs->push(chunk);
              }
            },
            [transformer, flushFn, makeCtrl](Runtime& r, std::shared_ptr<ReadableState> rs) {
              if (flushFn.isCallable()) {
                r.call(flushFn, transformer, {Value::Object(makeCtrl(r, rs))});
              }
            });
        pair->defineData("__transformer", transformer, false, false, false);
        pair->defineData("__transform", transformFn, false, false, false);
        pair->defineData("__flush", flushFn, false, false, false);
        if (startFn.isCallable()) {
          rt.call(startFn, transformer, {});
        }
        return Value::Object(pair);
      })));

  // TextEncoderStream / TextDecoderStream
  defGlobal("TextEncoderStream", Value::Object(mRt.newNativeFunction(
      "TextEncoderStream", [](Runtime& rt, Value, const std::vector<Value>&) {
        return Value::Object(MakeTransformStreamPair(
            rt,
            [](Runtime& r, const Value& chunk, std::shared_ptr<ReadableState> rs) {
              std::string s = chunk.toString();
              auto* ta = r.newTypedArray(TypedArrayKind::Uint8, s.size());
              ta->rawBytes.assign(s.begin(), s.end());
              rs->push(Value::Object(ta));
            },
            nullptr));
      })));

  defGlobal("TextDecoderStream", Value::Object(mRt.newNativeFunction(
      "TextDecoderStream", [](Runtime& rt, Value, const std::vector<Value>&) {
        return Value::Object(MakeTransformStreamPair(
            rt,
            [](Runtime&, const Value& chunk, std::shared_ptr<ReadableState> rs) {
              auto bytes = ValueToBytes(chunk);
              rs->push(Value::String(
                  std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size())));
            },
            nullptr));
      })));

  // CompressionStream / DecompressionStream (W3C Compression Streams на ZLIB)
  defGlobal("CompressionStream", Value::Object(mRt.newNativeFunction(
      "CompressionStream", [](Runtime& rt, Value, const std::vector<Value>& a) {
        std::string fmt = a.empty() ? "" : a[0].toString();
        int wbits = ParseCompressionWindowBits(rt, fmt);
        auto acc = std::make_shared<std::vector<uint8_t>>();
        return Value::Object(MakeTransformStreamPair(
            rt,
            [acc](Runtime&, const Value& chunk, std::shared_ptr<ReadableState>) {
              auto b = ValueToBytes(chunk);
              acc->insert(acc->end(), b.begin(), b.end());
            },
            [acc, wbits](Runtime& r, std::shared_ptr<ReadableState> rs) {
#ifdef FFCPP_HAS_ZLIB
              std::vector<uint8_t> compressed;
              if (!ZlibCompress(*acc, wbits, compressed)) {
                r.throwError("TypeError", "CompressionStream zlib compress failed");
              }
              auto* ta = r.newTypedArray(TypedArrayKind::Uint8, compressed.size());
              ta->rawBytes = std::move(compressed);
              rs->push(Value::Object(ta));
#else
              (void)wbits;
              r.throwError("NotSupportedError", "zlib not available");
#endif
            }));
      })));

  defGlobal("DecompressionStream", Value::Object(mRt.newNativeFunction(
      "DecompressionStream", [](Runtime& rt, Value, const std::vector<Value>& a) {
        std::string fmt = a.empty() ? "" : a[0].toString();
        int wbits = ParseCompressionWindowBits(rt, fmt);
        auto acc = std::make_shared<std::vector<uint8_t>>();
        return Value::Object(MakeTransformStreamPair(
            rt,
            [acc](Runtime&, const Value& chunk, std::shared_ptr<ReadableState>) {
              auto b = ValueToBytes(chunk);
              acc->insert(acc->end(), b.begin(), b.end());
            },
            [acc, wbits](Runtime& r, std::shared_ptr<ReadableState> rs) {
#ifdef FFCPP_HAS_ZLIB
              std::vector<uint8_t> out;
              if (!ZlibDecompress(*acc, wbits, out)) {
                r.throwError("TypeError", "DecompressionStream corrupted stream");
              }
              auto* ta = r.newTypedArray(TypedArrayKind::Uint8, out.size());
              ta->rawBytes = std::move(out);
              rs->push(Value::Object(ta));
#else
              (void)wbits;
              r.throwError("NotSupportedError", "zlib not available");
#endif
            }));
      })));

  //===========================================================================
  // 2. XMLHttpRequest (WHATWG XHR поверх живого FetchHandler)
  //===========================================================================
  struct XhrState {
    int readyState{0};  // 0=UNSENT, 1=OPENED, 2=HEADERS_RECEIVED, 3=LOADING, 4=DONE
    std::string method{"GET"};
    std::string url;
    bool async{true};
    bool aborted{false};
    uint16_t status{0};
    std::string statusText;
    std::string responseUrl;
    std::string responseText;
    std::vector<std::pair<std::string, std::string>> reqHeaders;
    std::vector<std::pair<std::string, std::string>> respHeaders;
    std::unordered_map<std::string, std::vector<Value>> listeners;
  };

  JsObject* xhrCtor = mRt.newNativeFunction(
      "XMLHttpRequest", [this](Runtime& rt, Value, const std::vector<Value>&) {
        auto st = std::make_shared<XhrState>();
        auto* xhr = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
        xhr->hostTag = "XMLHttpRequest";
        xhr->defineData("UNSENT", Value::Number(0), false, true, false);
        xhr->defineData("OPENED", Value::Number(1), false, true, false);
        xhr->defineData("HEADERS_RECEIVED", Value::Number(2), false, true, false);
        xhr->defineData("LOADING", Value::Number(3), false, true, false);
        xhr->defineData("DONE", Value::Number(4), false, true, false);

        xhr->hostGetter = [st](Runtime&, const std::string& k) -> std::optional<Value> {
          if (k == "readyState") return Value::Number(st->readyState);
          if (k == "status") return Value::Number(st->status);
          if (k == "statusText") return Value::String(st->statusText);
          if (k == "responseText" || k == "response") return Value::String(st->responseText);
          if (k == "responseURL") return Value::String(st->responseUrl);
          return std::nullopt;
        };

        auto emitEvent = [st, xhr](Runtime& r, const std::string& type) {
          auto* ev = r.newObject();
          ev->defineData("type", Value::String(type));
          ev->defineData("target", Value::Object(xhr));
          Value propHandler = xhr->get("on" + type, &r, xhr);
          if (propHandler.isCallable()) {
            r.call(propHandler, Value::Object(xhr), {Value::Object(ev)});
          }
          if (auto it = st->listeners.find(type); it != st->listeners.end()) {
            auto cbs = it->second;
            for (const auto& cb : cbs) {
              if (cb.isCallable()) r.call(cb, Value::Object(xhr), {Value::Object(ev)});
            }
          }
        };

        auto* listenersPin = rt.newArray();
        xhr->defineData("__listeners", Value::Object(listenersPin), false, false, false);
        xhr->defineData("addEventListener", Value::Object(rt.newNativeFunction(
            "addEventListener", [st, listenersPin](Runtime&, Value, const std::vector<Value>& a) {
              if (a.size() >= 2 && a[1].isCallable()) {
                st->listeners[a[0].toString()].push_back(a[1]);
                listenersPin->elements.push_back(a[1]);
              }
              return Value::Undefined();
            })));
        xhr->defineData("open", Value::Object(rt.newNativeFunction(
            "open", [st, emitEvent](Runtime& r, Value, const std::vector<Value>& a) {
              if (a.size() < 2) r.throwError("TypeError", "XHR.open requires method and url");
              st->method = ToUpperAscii(a[0].toString());
              st->url = a[1].toString();
              st->async = (a.size() < 3) ? true : a[2].toBoolean();
              st->aborted = false;
              st->reqHeaders.clear();
              st->readyState = 1;
              emitEvent(r, "readystatechange");
              return Value::Undefined();
            })));
        xhr->defineData("setRequestHeader", Value::Object(rt.newNativeFunction(
            "setRequestHeader", [st](Runtime&, Value, const std::vector<Value>& a) {
              if (a.size() >= 2) st->reqHeaders.emplace_back(a[0].toString(), a[1].toString());
              return Value::Undefined();
            })));
        xhr->defineData("abort", Value::Object(rt.newNativeFunction(
            "abort", [st, emitEvent](Runtime& r, Value, const std::vector<Value>&) {
              st->aborted = true;
              st->readyState = 0;
              emitEvent(r, "abort");
              return Value::Undefined();
            })));
        xhr->defineData("getResponseHeader", Value::Object(rt.newNativeFunction(
            "getResponseHeader", [st](Runtime&, Value, const std::vector<Value>& a) {
              if (a.empty()) return Value::Null();
              std::string target = ToLowerAscii(a[0].toString());
              for (const auto& [k, v] : st->respHeaders) {
                if (ToLowerAscii(k) == target) return Value::String(v);
              }
              return Value::Null();
            })));
        xhr->defineData("getAllResponseHeaders", Value::Object(rt.newNativeFunction(
            "getAllResponseHeaders", [st](Runtime&, Value, const std::vector<Value>&) {
              std::string out;
              for (const auto& [k, v] : st->respHeaders) {
                out += ToLowerAscii(k) + ": " + v + "\r\n";
              }
              return Value::String(out);
            })));
        xhr->defineData("send", Value::Object(rt.newNativeFunction(
            "send", [this, st, xhr, emitEvent](Runtime& r, Value, const std::vector<Value>& a) {
              std::string body = (!a.empty() && !a[0].isNullish()) ? a[0].toString() : "";
              if (st->aborted) return Value::Undefined();
              PinAsyncObject(r, xhr);
              struct UnpinGuard {
                Runtime& rt;
                JsObject* obj;
                ~UnpinGuard() { UnpinAsyncObject(rt, obj); }
              } unpin{r, xhr};

              FetchRequest req;
              req.url = st->url;
              req.method = st->method;
              req.headers = st->reqHeaders;
              req.body = body;
              FetchResponse resp;
              if (auto sw = TryServiceWorkerFetch(req)) {
                resp = std::move(*sw);
              } else if (mFetchHandler) {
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
              } else {
                resp.error = "No network handler";
              }
              if (!resp.error.empty() && resp.status == 0) {
                st->readyState = 4;
                st->status = 0;
                emitEvent(r, "readystatechange");
                emitEvent(r, "error");
                return Value::Undefined();
              }
              st->status = resp.status;
              st->statusText = resp.statusText;
              st->responseUrl = resp.url;
              st->respHeaders = std::move(resp.headers);
              st->readyState = 2;
              emitEvent(r, "readystatechange");
              st->responseText = std::move(resp.body);
              st->readyState = 3;
              emitEvent(r, "readystatechange");
              st->readyState = 4;
              emitEvent(r, "readystatechange");
              emitEvent(r, "load");
              emitEvent(r, "loadend");
              return Value::Undefined();
            })));
        return Value::Object(xhr);
      });
  xhrCtor->defineData("UNSENT", Value::Number(0), false, true, false);
  xhrCtor->defineData("OPENED", Value::Number(1), false, true, false);
  xhrCtor->defineData("HEADERS_RECEIVED", Value::Number(2), false, true, false);
  xhrCtor->defineData("LOADING", Value::Number(3), false, true, false);
  xhrCtor->defineData("DONE", Value::Number(4), false, true, false);
  defGlobal("XMLHttpRequest", Value::Object(xhrCtor));

  //===========================================================================
  // 3. EventSource (WHATWG Server-Sent Events, text/event-stream)
  //===========================================================================
  struct SseState {
    std::string url;
    int readyState{0};  // 0=CONNECTING, 1=OPEN, 2=CLOSED
    std::string lastEventId;
    int retryMs{3000};
    std::unordered_map<std::string, std::vector<Value>> listeners;
  };

  JsObject* esCtor = mRt.newNativeFunction(
      "EventSource", [this](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty()) rt.throwError("TypeError", "EventSource requires a URL");
        auto st = std::make_shared<SseState>();
        st->url = a[0].toString();

        auto* es = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
        es->hostTag = "EventSource";
        es->defineData("CONNECTING", Value::Number(0), false, true, false);
        es->defineData("OPEN", Value::Number(1), false, true, false);
        es->defineData("CLOSED", Value::Number(2), false, true, false);
        es->hostGetter = [st](Runtime&, const std::string& k) -> std::optional<Value> {
          if (k == "url") return Value::String(st->url);
          if (k == "readyState") return Value::Number(st->readyState);
          if (k == "lastEventId") return Value::String(st->lastEventId);
          return std::nullopt;
        };
        auto* esListenersPin = rt.newArray();
        es->defineData("__listeners", Value::Object(esListenersPin), false, false, false);
        es->defineData("addEventListener", Value::Object(rt.newNativeFunction(
            "addEventListener", [st, esListenersPin](Runtime&, Value, const std::vector<Value>& la) {
              if (la.size() >= 2 && la[1].isCallable()) {
                st->listeners[la[0].toString()].push_back(la[1]);
                esListenersPin->elements.push_back(la[1]);
              }
              return Value::Undefined();
            })));
        es->defineData("close", Value::Object(rt.newNativeFunction(
            "close", [st](Runtime&, Value, const std::vector<Value>&) {
              st->readyState = 2;
              return Value::Undefined();
            })));

        // Асинхронно забираем SSE-поток через FetchHandler и разбираем text/event-stream по WHATWG §9.2.6
        PinAsyncObject(rt, es);
        rt.enqueueMicrotask([this, &rt, st, es]() {
          struct UnpinGuard {
            Runtime& rt;
            JsObject* obj;
            ~UnpinGuard() { UnpinAsyncObject(rt, obj); }
          } unpin{rt, es};
          if (st->readyState == 2) return;
          FetchRequest req;
          req.url = st->url;
          req.method = "GET";
          req.headers.emplace_back("Accept", "text/event-stream");
          req.headers.emplace_back("Cache-Control", "no-cache");
          FetchResponse resp;
          if (mFetchHandler) resp = mFetchHandler(req);
          if (!resp.ok) {
            st->readyState = 2;
            auto* ev = rt.newObject();
            ev->defineData("type", Value::String("error"));
            Value onErr = es->get("onerror", &rt, es);
            if (onErr.isCallable()) rt.call(onErr, Value::Object(es), {Value::Object(ev)});
            return;
          }

          st->readyState = 1;
          auto dispatch = [&](const std::string& evType, const std::string& data,
                              const std::string& id) {
            auto* ev = rt.newObject();
            ev->defineData("type", Value::String(evType));
            ev->defineData("data", Value::String(data));
            ev->defineData("lastEventId", Value::String(id));
            ev->defineData("origin", Value::String(st->url));
            if (evType == "open" || evType == "message") {
              Value prop = es->get("on" + evType, &rt, es);
              if (prop.isCallable()) rt.call(prop, Value::Object(es), {Value::Object(ev)});
            }
            if (auto it = st->listeners.find(evType); it != st->listeners.end()) {
              auto cbs = it->second;
              for (const auto& cb : cbs) {
                if (cb.isCallable()) rt.call(cb, Value::Object(es), {Value::Object(ev)});
              }
            }
          };
          dispatch("open", "", "");

          // Парсер событий SSE: блоки разделены пустой строкой
          std::string eventType;
          std::string dataBuf;
          bool hasData = false;
          std::istringstream iss(resp.body);
          std::string line;
          auto flushEvent = [&]() {
            if (!hasData) {
              eventType.clear();
              return;
            }
            if (!dataBuf.empty() && dataBuf.back() == '\n') dataBuf.pop_back();
            std::string type = eventType.empty() ? "message" : eventType;
            dispatch(type, dataBuf, st->lastEventId);
            eventType.clear();
            dataBuf.clear();
            hasData = false;
          };

          while (std::getline(iss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) {
              flushEvent();
              continue;
            }
            if (line[0] == ':') continue;  // SSE-комментарий
            size_t colon = line.find(':');
            std::string field = (colon == std::string::npos) ? line : line.substr(0, colon);
            std::string val = (colon == std::string::npos) ? "" : line.substr(colon + 1);
            if (!val.empty() && val[0] == ' ') val.erase(0, 1);

            if (field == "event") {
              eventType = val;
            } else if (field == "data") {
              dataBuf += val;
              dataBuf.push_back('\n');
              hasData = true;
            } else if (field == "id") {
              if (val.find('\0') == std::string::npos) st->lastEventId = val;
            } else if (field == "retry") {
              int rVal = std::atoi(val.c_str());
              if (rVal > 0) st->retryMs = rVal;
            }
          }
          flushEvent();
        });
        return Value::Object(es);
      });
  esCtor->defineData("CONNECTING", Value::Number(0), false, true, false);
  esCtor->defineData("OPEN", Value::Number(1), false, true, false);
  esCtor->defineData("CLOSED", Value::Number(2), false, true, false);
  defGlobal("EventSource", Value::Object(esCtor));
}

}  // namespace js
