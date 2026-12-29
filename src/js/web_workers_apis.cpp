/* MPL 2.0 - js/web_workers_apis
 *
 * Реализация подсистем фонового и реального времени Web Platform API
 * (архитектурный перевод dom/websocket/, dom/broadcastchannel/, dom/workers/,
 * dom/cache/ и dom/serviceworkers/ из Mozilla Firefox):
 *   - WebSocket (RFC 6455 поверх POSIX TCP + network::websocket::FrameDecoder)
 *   - BroadcastChannel (WHATWG HTML §9.4 шина сообщений между контекстами)
 *   - Worker (изолированный SpiderMonkey js::Runtime + двусторонний postMessage)
 *   - CacheStorage / Cache (window.caches: open, put, match, delete, keys)
 *   - ServiceWorkerContainer (navigator.serviceWorker: register, install/activate,
 *     перехват fetch() через event.respondWith())
 */
#include "js/dom_bridge.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <sstream>
#include <unordered_map>

#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "network/http/http_head.hpp"
#include "network/url/standard_url.hpp"
#include "network/websocket/websocket.hpp"
#include "security/webcrypto.hpp"

namespace js {

namespace {

std::string ToLowerAsciiW(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

bool SendAllWs(int fd, std::string_view data) {
  size_t sent = 0;
  while (sent < data.size()) {
    ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
    if (n <= 0) return false;
    sent += static_cast<size_t>(n);
  }
  return true;
}

int ConnectTcpHostPort(const std::string& host, uint16_t port) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  std::string portStr = std::to_string(port);
  if (::getaddrinfo(host.c_str(), portStr.c_str(), &hints, &res) != 0 || !res) {
    return -1;
  }
  int fd = -1;
  for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
    int s = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
    if (s < 0) continue;
    timeval tv{};
    tv.tv_sec = 3;
    tv.tv_usec = 0;
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (::connect(s, p->ai_addr, p->ai_addrlen) == 0) {
      fd = s;
      break;
    }
    ::close(s);
  }
  ::freeaddrinfo(res);
  return fd;
}

JsObject* MakeSimpleResponseObject(Runtime& rt, const FetchResponse& resp) {
  auto bodyStr = std::make_shared<std::string>(resp.body);
  JsObject* obj = rt.newObject();
  bool isOk = (resp.status >= 200 && resp.status <= 299);
  obj->defineData("ok", Value::Bool(isOk));
  obj->defineData("status", Value::Number(resp.status == 0 ? 200 : resp.status));
  obj->defineData("statusText", Value::String(resp.statusText.empty() ? "OK" : resp.statusText));
  obj->defineData("url", Value::String(resp.url));
  obj->defineData("__body", Value::String(resp.body), false, false, false);
  obj->defineData("text", Value::Object(rt.newNativeFunction(
      "text", [bodyStr](Runtime& r, Value, const std::vector<Value>&) {
        JsObject* p = r.newPromise();
        r.resolvePromise(p, Value::String(*bodyStr));
        return Value::Object(p);
      })));
  obj->defineData("json", Value::Object(rt.newNativeFunction(
      "json", [bodyStr](Runtime& r, Value, const std::vector<Value>&) {
        JsObject* p = r.newPromise();
        try {
          r.resolvePromise(p, JsonParse(r, *bodyStr));
        } catch (const std::exception& e) {
          r.rejectPromise(p, Value::Object(r.newError("SyntaxError", e.what())));
        }
        return Value::Object(p);
      })));
  obj->defineData("clone", Value::Object(rt.newNativeFunction(
      "clone", [resp](Runtime& r, Value, const std::vector<Value>&) {
        return Value::Object(MakeSimpleResponseObject(r, resp));
      })));
  return obj;
}

void InstallBasicWorkerBuiltins(Runtime& wRt) {
  auto defG = [&](const std::string& name, Value v) {
    wRt.globalObject()->defineData(name, v);
    wRt.globalEnv()->define(name, std::move(v), false, true);
  };
  defG("self", Value::Object(wRt.globalObject()));
  defG("btoa", Value::Object(wRt.newNativeFunction(
      "btoa", [](Runtime&, Value, const std::vector<Value>& a) {
        std::string s = a.empty() ? "" : a[0].toString();
        return Value::String(security::crypto::Base64Encode(
            reinterpret_cast<const uint8_t*>(s.data()), s.size()));
      })));
  defG("atob", Value::Object(wRt.newNativeFunction(
      "atob", [](Runtime& r, Value, const std::vector<Value>& a) {
        auto dec = security::crypto::Base64Decode(a.empty() ? "" : a[0].toString());
        if (!dec) r.throwError("InvalidCharacterError", "Invalid Base64");
        return Value::String(std::string(reinterpret_cast<const char*>(dec->data()), dec->size()));
      })));
  // Конструктор Response(body, init?) внутри ServiceWorker / Worker
  defG("Response", Value::Object(wRt.newNativeFunction(
      "Response", [](Runtime& r, Value, const std::vector<Value>& a) {
        FetchResponse resp;
        resp.ok = true;
        resp.status = 200;
        resp.statusText = "OK";
        if (!a.empty() && !a[0].isNullish()) resp.body = a[0].toString();
        if (a.size() >= 2 && a[1].isObject() && a[1].objVal) {
          Value st = a[1].objVal->get("status", &r, a[1].objVal);
          if (st.isNumber()) resp.status = static_cast<uint16_t>(st.numVal);
          Value stTxt = a[1].objVal->get("statusText", &r, a[1].objVal);
          if (!stTxt.isUndefined()) resp.statusText = stTxt.toString();
          Value hdrs = a[1].objVal->get("headers", &r, a[1].objVal);
          if (hdrs.isObject() && hdrs.objVal) {
            for (const auto& k : hdrs.objVal->ownEnumerableKeys()) {
              resp.headers.emplace_back(k, hdrs.objVal->get(k, &r, hdrs.objVal).toString());
            }
          }
        }
        return Value::Object(MakeSimpleResponseObject(r, resp));
      })));
}

}  // namespace

std::optional<std::string> DomBridge::ResolveScriptSource(std::string_view rawUrl) {
  std::string url(rawUrl);
  if (url.rfind("blob:", 0) == 0) {
    auto it = mBlobRegistry->find(url);
    if (it == mBlobRegistry->end()) return std::nullopt;
    return std::string(reinterpret_cast<const char*>(it->second.bytes.data()),
                       it->second.bytes.size());
  }
  if (url.rfind("data:", 0) == 0) {
    network::url::DataUrlResult parsed;
    if (!network::url::ParseDataUrl(url, parsed)) return std::nullopt;
    return std::string(reinterpret_cast<const char*>(parsed.payload.data()),
                       parsed.payload.size());
  }
  if (mFetchHandler) {
    FetchRequest req;
    req.url = url;
    req.method = "GET";
    auto resp = mFetchHandler(req);
    if (resp.ok && resp.status >= 200 && resp.status < 300) {
      return resp.body;
    }
  }
  return std::nullopt;
}

std::optional<FetchResponse> DomBridge::TryServiceWorkerFetch(const FetchRequest& req) {
  if (!mServiceWorkers || mServiceWorkers->empty()) return std::nullopt;
  // Подбираем активный ServiceWorker с самым длинным совпадающим scope
  std::shared_ptr<ServiceWorkerRegistrationState> best;
  for (const auto& sw : *mServiceWorkers) {
    if (!sw || !sw->active || !sw->workerRuntime || !sw->fetchHandler) continue;
    if (req.url.rfind(sw->scope, 0) == 0 ||
        (sw->scope == "/" && !req.url.empty())) {
      if (!best || sw->scope.size() > best->scope.size()) best = sw;
    }
  }
  if (!best) return std::nullopt;

  Runtime& wrt = *best->workerRuntime;
  auto intercepted = std::make_shared<std::optional<FetchResponse>>();

  JsObject* reqObj = wrt.newObject();
  reqObj->defineData("url", Value::String(req.url));
  reqObj->defineData("method", Value::String(req.method));

  JsObject* fetchEv = wrt.newObject();
  fetchEv->defineData("type", Value::String("fetch"));
  fetchEv->defineData("request", Value::Object(reqObj));
  fetchEv->defineData("respondWith", Value::Object(wrt.newNativeFunction(
      "respondWith", [intercepted, req](Runtime& r, Value, const std::vector<Value>& args) {
        if (args.empty() || !args[0].isObject() || !args[0].objVal) {
          return Value::Undefined();
        }
        auto captureResponse = [intercepted, req](Runtime& r2, JsObject* respObj) {
          FetchResponse fr;
          fr.ok = true;
          fr.url = req.url;
          Value st = respObj->get("status", &r2, respObj);
          fr.status = st.isNumber() ? static_cast<uint16_t>(st.numVal) : 200;
          Value stTxt = respObj->get("statusText", &r2, respObj);
          fr.statusText = stTxt.isString() ? stTxt.strVal : "OK";
          Value b = respObj->get("__body", &r2, respObj);
          fr.body = b.isString() ? b.strVal : "";
          *intercepted = std::move(fr);
        };
        if (args[0].objVal->kind() == ObjectKind::Promise) {
          auto* onFul = r.newNativeFunction(
              "", [captureResponse](Runtime& r2, Value, const std::vector<Value>& fa) {
                if (!fa.empty() && fa[0].isObject() && fa[0].objVal) {
                  captureResponse(r2, fa[0].objVal);
                }
                return Value::Undefined();
              });
          r.thenPromise(args[0].objVal, onFul, nullptr);
        } else {
          captureResponse(r, args[0].objVal);
        }
        return Value::Undefined();
      })));

  try {
    wrt.call(Value::Object(best->fetchHandler), Value::Object(wrt.globalObject()),
             {Value::Object(fetchEv)});
    wrt.drainMicrotasks();
  } catch (const JsException&) {
    return std::nullopt;
  }
  return *intercepted;
}

void DomBridge::InstallWorkersAndRealtimeApis() {
  auto defGlobal = [&](const std::string& name, Value v) {
    mRt.globalObject()->defineData(name, v);
    mRt.globalEnv()->define(name, std::move(v), false, true);
  };

  // Глобальный конструктор Response(body, init?) в основном окне
  defGlobal("Response", Value::Object(mRt.newNativeFunction(
      "Response", [](Runtime& rt, Value, const std::vector<Value>& a) {
        FetchResponse resp;
        resp.ok = true;
        resp.status = 200;
        resp.statusText = "OK";
        if (!a.empty() && !a[0].isNullish()) resp.body = a[0].toString();
        if (a.size() >= 2 && a[1].isObject() && a[1].objVal) {
          Value st = a[1].objVal->get("status", &rt, a[1].objVal);
          if (st.isNumber()) resp.status = static_cast<uint16_t>(st.numVal);
          Value stTxt = a[1].objVal->get("statusText", &rt, a[1].objVal);
          if (!stTxt.isUndefined()) resp.statusText = stTxt.toString();
        }
        return Value::Object(MakeSimpleResponseObject(rt, resp));
      })));

  // 25. WebSocket (RFC 6455 поверх POSIX TCP + network::websocket)
  JsObject* wsCtor = mRt.newNativeFunction(
      "WebSocket", [this](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty()) rt.throwError("TypeError", "WebSocket requires a URL");
        std::string urlStr = a[0].toString();
        auto parsed = network::url::StandardUrl::Parse(urlStr, nullptr);
        if (!parsed.IsValid() ||
            (parsed.Scheme() != "ws" && parsed.Scheme() != "wss")) {
          rt.throwError("SyntaxError", "Invalid WebSocket URL: " + urlStr);
        }
        std::vector<std::string> reqProtos;
        if (a.size() >= 2 && !a[1].isUndefined()) {
          if (a[1].isObject() && a[1].objVal && a[1].objVal->kind() == ObjectKind::Array) {
            for (const auto& p : a[1].objVal->elements) reqProtos.push_back(p.toString());
          } else {
            reqProtos.push_back(a[1].toString());
          }
        }

        struct WsState {
          int fd{-1};
          int readyState{0};  // 0=CONNECTING, 1=OPEN, 2=CLOSING, 3=CLOSED
          std::string url;
          std::string protocol;
          network::websocket::FrameDecoder decoder{false};
          ~WsState() {
            if (fd >= 0) {
              ::close(fd);
              fd = -1;
            }
          }
        };
        auto st = std::make_shared<WsState>();
        st->url = urlStr;

        auto* wsObj = rt.heap().allocate<JsObject>(ObjectKind::Host, rt.objectProto());
        wsObj->hostTag = "WebSocket";
        wsObj->defineData("url", Value::String(urlStr));
        wsObj->defineData("onopen", Value::Null());
        wsObj->defineData("onmessage", Value::Null());
        wsObj->defineData("onclose", Value::Null());
        wsObj->defineData("onerror", Value::Null());
        wsObj->hostGetter = [st](Runtime&, const std::string& k) -> std::optional<Value> {
          if (k == "readyState") return Value::Number(st->readyState);
          if (k == "protocol") return Value::String(st->protocol);
          return std::nullopt;
        };

        mCleanupHooks.push_back([st]() {
          if (st->fd >= 0) {
            ::close(st->fd);
            st->fd = -1;
          }
          st->readyState = 3;
        });

        auto drainIncoming = [st, wsObj](Runtime& r, int timeoutMs) -> int {
          if (st->fd < 0 || st->readyState == 3) return 0;
          int delivered = 0;
          pollfd pfd{};
          pfd.fd = st->fd;
          pfd.events = POLLIN;
          while (::poll(&pfd, 1, delivered == 0 ? timeoutMs : 5) > 0 &&
                 (pfd.revents & POLLIN) != 0) {
            char buf[4096];
            ssize_t n = ::recv(st->fd, buf, sizeof(buf), 0);
            if (n <= 0) {
              ::close(st->fd);
              st->fd = -1;
              st->readyState = 3;
              Value onClose = wsObj->get("onclose", &r, wsObj);
              if (onClose.isCallable()) {
                auto* ev = r.newObject();
                ev->defineData("type", Value::String("close"));
                ev->defineData("code", Value::Number(1006));
                ev->defineData("reason", Value::String(""));
                r.call(onClose, Value::Object(wsObj), {Value::Object(ev)});
              }
              break;
            }
            std::vector<network::websocket::DecodedMessage> msgs;
            std::string autoPongs;
            auto ferr = st->decoder.Feed(
                std::string_view(buf, static_cast<size_t>(n)), msgs, autoPongs);
            if (!autoPongs.empty() && st->fd >= 0) {
              SendAllWs(st->fd, autoPongs);
            }
            if (ferr != network::websocket::FrameError::None) {
              Value onErr = wsObj->get("onerror", &r, wsObj);
              if (onErr.isCallable()) r.call(onErr, Value::Object(wsObj), {});
              break;
            }
            for (const auto& msg : msgs) {
              if (msg.kind == network::websocket::DecodedMessage::Kind::Text) {
                ++delivered;
                Value onMsg = wsObj->get("onmessage", &r, wsObj);
                if (onMsg.isCallable()) {
                  auto* ev = r.newObject();
                  ev->defineData("type", Value::String("message"));
                  ev->defineData("data", Value::String(msg.payload));
                  r.call(onMsg, Value::Object(wsObj), {Value::Object(ev)});
                }
              } else if (msg.kind == network::websocket::DecodedMessage::Kind::Binary) {
                ++delivered;
                auto* ta = r.newTypedArray(TypedArrayKind::Uint8, msg.payload.size());
                std::copy(msg.payload.begin(), msg.payload.end(), ta->rawBytes.begin());
                Value onMsg = wsObj->get("onmessage", &r, wsObj);
                if (onMsg.isCallable()) {
                  auto* ev = r.newObject();
                  ev->defineData("type", Value::String("message"));
                  ev->defineData("data", Value::Object(ta));
                  r.call(onMsg, Value::Object(wsObj), {Value::Object(ev)});
                }
              } else if (msg.kind == network::websocket::DecodedMessage::Kind::Close) {
                std::string closeResp;
                network::websocket::EncodeCloseFrame(msg.closeCode, msg.closeReason, false, closeResp);
                if (st->fd >= 0) {
                  SendAllWs(st->fd, closeResp);
                  ::close(st->fd);
                  st->fd = -1;
                }
                st->readyState = 3;
                Value onClose = wsObj->get("onclose", &r, wsObj);
                if (onClose.isCallable()) {
                  auto* ev = r.newObject();
                  ev->defineData("type", Value::String("close"));
                  ev->defineData("code", Value::Number(msg.closeCode));
                  ev->defineData("reason", Value::String(msg.closeReason));
                  r.call(onClose, Value::Object(wsObj), {Value::Object(ev)});
                }
                return delivered;
              }
            }
          }
          return delivered;
        };

        // Выполняем TCP connect + RFC 6455 HTTP/1.1 Upgrade handshake
        uint16_t port = parsed.Port() >= 0
                            ? static_cast<uint16_t>(parsed.Port())
                            : static_cast<uint16_t>(parsed.Scheme() == "wss" ? 443 : 80);
        int fd = ConnectTcpHostPort(parsed.Host(), port);
        if (fd >= 0) {
          auto randKey = security::crypto::RandomBytes(16);
          std::string secKey = security::crypto::Base64Encode(randKey);
          network::websocket::HandshakeRequestOptions opts;
          opts.hostHeader = parsed.HostPort();
          opts.path = parsed.PathQueryRef().empty() ? "/" : parsed.PathQueryRef();
          opts.protocols = reqProtos;
          std::string reqBuf;
          network::websocket::BuildHandshakeRequest(opts, secKey, reqBuf);
          bool handshakeOk = false;
          std::string leftover;
          if (SendAllWs(fd, reqBuf)) {
            std::string hdrBuf;
            char ch[1024];
            size_t headerEnd = std::string::npos;
            for (int tries = 0; tries < 40 && headerEnd == std::string::npos; ++tries) {
              pollfd pfd{fd, POLLIN, 0};
              if (::poll(&pfd, 1, 50) <= 0) break;
              ssize_t n = ::recv(fd, ch, sizeof(ch), 0);
              if (n <= 0) break;
              hdrBuf.append(ch, static_cast<size_t>(n));
              headerEnd = hdrBuf.find("\r\n\r\n");
            }
            if (headerEnd != std::string::npos) {
              std::string hdrBlock = hdrBuf.substr(0, headerEnd + 4);
              leftover = hdrBuf.substr(headerEnd + 4);
              network::http::HttpResponseHead head;
              if (head.ParseHeaderBlock(hdrBlock) == network::http::HttpStatus::Ok) {
                network::http::HttpHeaderArray arr;
                (void)head.VisitHeaders(
                    [&](std::string_view hName, std::string_view v) {
                      (void)arr.SetHeader(hName, v, false,
                                          network::http::HttpHeaderArray::HeaderVariety::eVarietyResponse);
                      return network::http::HttpStatus::Ok;
                    });
                std::string expectedAccept = network::websocket::ComputeAcceptKey(secKey);
                auto check = network::websocket::ValidateHandshakeResponse(
                    head, arr, expectedAccept, reqProtos);
                if (check.Ok()) {
                  handshakeOk = true;
                  st->protocol = check.selectedProtocol;
                }
              }
            }
          }
          if (handshakeOk) {
            st->fd = fd;
            st->readyState = 1;
            rt.enqueueMicrotask([&rt, wsObj, st, leftover, drainIncoming]() {
              Value onOpen = wsObj->get("onopen", &rt, wsObj);
              if (onOpen.isCallable()) {
                auto* ev = rt.newObject();
                ev->defineData("type", Value::String("open"));
                rt.call(onOpen, Value::Object(wsObj), {Value::Object(ev)});
              }
              if (!leftover.empty()) {
                std::vector<network::websocket::DecodedMessage> msgs;
                std::string pongs;
                if (st->decoder.Feed(leftover, msgs, pongs) ==
                    network::websocket::FrameError::None) {
                  for (const auto& m : msgs) {
                    if (m.kind == network::websocket::DecodedMessage::Kind::Text) {
                      Value onMsg = wsObj->get("onmessage", &rt, wsObj);
                      if (onMsg.isCallable()) {
                        auto* ev = rt.newObject();
                        ev->defineData("type", Value::String("message"));
                        ev->defineData("data", Value::String(m.payload));
                        rt.call(onMsg, Value::Object(wsObj), {Value::Object(ev)});
                      }
                    }
                  }
                }
              }
              (void)drainIncoming(rt, 20);
            });
          } else {
            ::close(fd);
            st->readyState = 3;
            rt.enqueueMicrotask([&rt, wsObj]() {
              Value onErr = wsObj->get("onerror", &rt, wsObj);
              if (onErr.isCallable()) rt.call(onErr, Value::Object(wsObj), {});
            });
          }
        } else {
          st->readyState = 3;
          rt.enqueueMicrotask([&rt, wsObj]() {
            Value onErr = wsObj->get("onerror", &rt, wsObj);
            if (onErr.isCallable()) rt.call(onErr, Value::Object(wsObj), {});
          });
        }

        wsObj->defineData("send", Value::Object(rt.newNativeFunction(
            "send", [st, drainIncoming](Runtime& r, Value, const std::vector<Value>& sa) {
              if (st->readyState != 1 || st->fd < 0) {
                r.throwError("InvalidStateError", "WebSocket is not open");
              }
              if (sa.empty()) return Value::Undefined();
              std::string wire;
              if (sa[0].isObject() && sa[0].objVal &&
                  sa[0].objVal->kind() == ObjectKind::TypedArray) {
                std::string_view bin(reinterpret_cast<const char*>(sa[0].objVal->rawBytes.data()),
                                     sa[0].objVal->rawBytes.size());
                network::websocket::EncodeBinaryFrame(bin, false, wire);
              } else {
                network::websocket::EncodeTextFrame(sa[0].toString(), false, wire);
              }
              SendAllWs(st->fd, wire);
              r.enqueueMicrotask([&r, drainIncoming]() { (void)drainIncoming(r, 80); });
              return Value::Undefined();
            })));

        wsObj->defineData("poll", Value::Object(rt.newNativeFunction(
            "poll", [drainIncoming](Runtime& r, Value, const std::vector<Value>& pa) {
              int ms = pa.empty() ? 50 : std::max(0, pa[0].toInt32());
              return Value::Number(drainIncoming(r, ms));
            })));

        wsObj->defineData("close", Value::Object(rt.newNativeFunction(
            "close", [st, wsObj](Runtime& r, Value, const std::vector<Value>& ca) {
              if (st->readyState == 3) return Value::Undefined();
              uint16_t code = ca.empty() ? network::websocket::CLOSE_NORMAL
                                         : static_cast<uint16_t>(ca[0].toUint32());
              std::string reason = ca.size() >= 2 ? ca[1].toString() : "";
              if (st->fd >= 0) {
                std::string wire;
                network::websocket::EncodeCloseFrame(code, reason, false, wire);
                SendAllWs(st->fd, wire);
                ::close(st->fd);
                st->fd = -1;
              }
              st->readyState = 3;
              r.enqueueMicrotask([&r, wsObj, code, reason]() {
                Value onClose = wsObj->get("onclose", &r, wsObj);
                if (onClose.isCallable()) {
                  auto* ev = r.newObject();
                  ev->defineData("type", Value::String("close"));
                  ev->defineData("code", Value::Number(code));
                  ev->defineData("reason", Value::String(reason));
                  r.call(onClose, Value::Object(wsObj), {Value::Object(ev)});
                }
              });
              return Value::Undefined();
            })));

        return Value::Object(wsObj);
      });
  wsCtor->defineData("CONNECTING", Value::Number(0), false, false, false);
  wsCtor->defineData("OPEN", Value::Number(1), false, false, false);
  wsCtor->defineData("CLOSING", Value::Number(2), false, false, false);
  wsCtor->defineData("CLOSED", Value::Number(3), false, false, false);
  defGlobal("WebSocket", Value::Object(wsCtor));

  // 26. BroadcastChannel (WHATWG HTML §9.4)
  struct BcPeer {
    JsObject* channelObj{nullptr};
    bool closed{false};
  };
  auto bcHub = std::make_shared<
      std::unordered_map<std::string, std::vector<std::shared_ptr<BcPeer>>>>();

  defGlobal("BroadcastChannel", Value::Object(mRt.newNativeFunction(
      "BroadcastChannel", [bcHub](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty()) rt.throwError("TypeError", "BroadcastChannel requires a channel name");
        std::string chName = a[0].toString();
        auto* chObj = rt.newObject();
        chObj->defineData("name", Value::String(chName));
        chObj->defineData("onmessage", Value::Null());

        auto selfPeer = std::make_shared<BcPeer>();
        selfPeer->channelObj = chObj;
        (*bcHub)[chName].push_back(selfPeer);

        chObj->defineData("postMessage", Value::Object(rt.newNativeFunction(
            "postMessage", [bcHub, chName, selfPeer](Runtime& r, Value, const std::vector<Value>& pa) {
              if (selfPeer->closed) {
                r.throwError("InvalidStateError", "BroadcastChannel is closed");
              }
              std::string serialized = pa.empty() ? "null" : JsonStringify(r, pa[0]);
              r.enqueueMicrotask([&r, bcHub, chName, selfPeer, serialized]() {
                auto it = bcHub->find(chName);
                if (it == bcHub->end()) return;
                auto peers = it->second;
                for (const auto& peer : peers) {
                  if (!peer || peer == selfPeer || peer->closed || !peer->channelObj) continue;
                  Value onMsg = peer->channelObj->get("onmessage", &r, peer->channelObj);
                  if (onMsg.isCallable()) {
                    auto* ev = r.newObject();
                    ev->defineData("type", Value::String("message"));
                    ev->defineData("data", JsonParse(r, serialized));
                    r.call(onMsg, Value::Object(peer->channelObj), {Value::Object(ev)});
                  }
                }
              });
              return Value::Undefined();
            })));
        chObj->defineData("close", Value::Object(rt.newNativeFunction(
            "close", [selfPeer](Runtime&, Value, const std::vector<Value>&) {
              selfPeer->closed = true;
              return Value::Undefined();
            })));
        return Value::Object(chObj);
      })));

  // 27. Web Worker (изолированный SpiderMonkey js::Runtime + structuredClone postMessage)
  defGlobal("Worker", Value::Object(mRt.newNativeFunction(
      "Worker", [this](Runtime& rt, Value, const std::vector<Value>& a) {
        if (a.empty()) rt.throwError("TypeError", "Worker requires a script URL");
        std::string scriptUrl = a[0].toString();
        auto source = ResolveScriptSource(scriptUrl);
        if (!source) {
          rt.throwError("NetworkError", "Failed to load Worker script: " + scriptUrl);
        }

        struct WorkerState {
          std::shared_ptr<Runtime> wrt{std::make_shared<Runtime>()};
          bool terminated{false};
        };
        auto st = std::make_shared<WorkerState>();
        InstallBasicWorkerBuiltins(*st->wrt);

        auto* workerObj = rt.newObject();
        workerObj->defineData("onmessage", Value::Null());
        workerObj->defineData("onerror", Value::Null());

        // Внутри воркера: self.postMessage(data) -> доставка в host workerObj.onmessage
        // Используем weak_ptr, чтобы разорвать цикл владения WorkerState <-> Runtime!
        st->wrt->globalObject()->defineData("onmessage", Value::Null());
        st->wrt->globalEnv()->define("onmessage", Value::Null(), false, true);
        std::weak_ptr<WorkerState> weakSt = st;
        auto postFromWorker = st->wrt->newNativeFunction(
            "postMessage", [this, workerObj, weakSt](Runtime& wr, Value, const std::vector<Value>& pa) {
              auto locked = weakSt.lock();
              if (!locked || locked->terminated) return Value::Undefined();
              std::string payloadJson = pa.empty() ? "null" : JsonStringify(wr, pa[0]);
              mRt.enqueueMicrotask([this, workerObj, weakSt, payloadJson]() {
                auto locked2 = weakSt.lock();
                if (!locked2 || locked2->terminated) return;
                Value onMsg = workerObj->get("onmessage", &mRt, workerObj);
                if (onMsg.isCallable()) {
                  auto* ev = mRt.newObject();
                  ev->defineData("type", Value::String("message"));
                  ev->defineData("data", JsonParse(mRt, payloadJson));
                  mRt.call(onMsg, Value::Object(workerObj), {Value::Object(ev)});
                }
              });
              return Value::Undefined();
            });
        st->wrt->globalObject()->defineData("postMessage", Value::Object(postFromWorker));
        st->wrt->globalEnv()->define("postMessage", Value::Object(postFromWorker), false, true);

        mCleanupHooks.push_back([weakSt]() {
          if (auto locked = weakSt.lock()) {
            locked->terminated = true;
            locked->wrt.reset();
          }
        });

        // Запускаем скрипт воркера в изолированном SpiderMonkey Runtime
        auto evalRes = st->wrt->evaluate(*source);
        st->wrt->drainMicrotasks();
        if (!evalRes.ok) {
          std::string errMsg = evalRes.error;
          rt.enqueueMicrotask([&rt, workerObj, errMsg]() {
            Value onErr = workerObj->get("onerror", &rt, workerObj);
            if (onErr.isCallable()) {
              auto* ev = rt.newObject();
              ev->defineData("type", Value::String("error"));
              ev->defineData("message", Value::String(errMsg));
              rt.call(onErr, Value::Object(workerObj), {Value::Object(ev)});
            }
          });
        }

        workerObj->defineData("postMessage", Value::Object(rt.newNativeFunction(
            "postMessage", [st](Runtime& r, Value, const std::vector<Value>& pa) {
              if (st->terminated) return Value::Undefined();
              std::string payloadJson = pa.empty() ? "null" : JsonStringify(r, pa[0]);
              r.enqueueMicrotask([st, payloadJson]() {
                if (st->terminated) return;
                Runtime& wr = *st->wrt;
                Value onMsg = wr.globalObject()->get("onmessage", &wr, wr.globalObject());
                if (!onMsg.isCallable()) {
                  if (auto envV = wr.globalEnv()->get("onmessage")) onMsg = *envV;
                }
                if (onMsg.isCallable()) {
                  auto* ev = wr.newObject();
                  ev->defineData("type", Value::String("message"));
                  ev->defineData("data", JsonParse(wr, payloadJson));
                  try {
                    wr.call(onMsg, Value::Object(wr.globalObject()), {Value::Object(ev)});
                    wr.drainMicrotasks();
                  } catch (const JsException&) {
                  }
                }
              });
              return Value::Undefined();
            })));

        workerObj->defineData("terminate", Value::Object(rt.newNativeFunction(
            "terminate", [st](Runtime&, Value, const std::vector<Value>&) {
              st->terminated = true;
              st->wrt.reset();
              return Value::Undefined();
            })));

        return Value::Object(workerObj);
      })));

  // 28. CacheStorage / Cache (window.caches — W3C Service Workers Cache API)
  auto cacheStore = mCacheStorage;
  auto makeCacheObj = [cacheStore](Runtime& r, const std::string& cacheName) -> JsObject* {
    auto* cObj = r.newObject();
    cObj->defineData("put", Value::Object(r.newNativeFunction(
        "put", [cacheStore, cacheName](Runtime& r2, Value, const std::vector<Value>& a) {
          JsObject* p = r2.newPromise();
          if (a.size() >= 2) {
            std::string key = a[0].isObject() && a[0].objVal && a[0].objVal->hasOwn("url")
                                  ? a[0].objVal->get("url", &r2, a[0].objVal).toString()
                                  : a[0].toString();
            FetchResponse fr;
            fr.ok = true;
            fr.url = key;
            fr.status = 200;
            fr.statusText = "OK";
            if (a[1].isObject() && a[1].objVal) {
              Value st = a[1].objVal->get("status", &r2, a[1].objVal);
              if (st.isNumber()) fr.status = static_cast<uint16_t>(st.numVal);
              Value b = a[1].objVal->get("__body", &r2, a[1].objVal);
              if (b.isString()) fr.body = b.strVal;
            } else {
              fr.body = a[1].toString();
            }
            (*cacheStore)[cacheName][key] = std::move(fr);
          }
          r2.resolvePromise(p, Value::Undefined());
          return Value::Object(p);
        })));
    cObj->defineData("match", Value::Object(r.newNativeFunction(
        "match", [cacheStore, cacheName](Runtime& r2, Value, const std::vector<Value>& a) {
          JsObject* p = r2.newPromise();
          if (!a.empty()) {
            std::string key = a[0].isObject() && a[0].objVal && a[0].objVal->hasOwn("url")
                                  ? a[0].objVal->get("url", &r2, a[0].objVal).toString()
                                  : a[0].toString();
            auto cit = cacheStore->find(cacheName);
            if (cit != cacheStore->end()) {
              auto eit = cit->second.find(key);
              if (eit != cit->second.end()) {
                r2.resolvePromise(p, Value::Object(MakeSimpleResponseObject(r2, eit->second)));
                return Value::Object(p);
              }
            }
          }
          r2.resolvePromise(p, Value::Undefined());
          return Value::Object(p);
        })));
    cObj->defineData("delete", Value::Object(r.newNativeFunction(
        "delete", [cacheStore, cacheName](Runtime& r2, Value, const std::vector<Value>& a) {
          JsObject* p = r2.newPromise();
          bool removed = false;
          if (!a.empty()) {
            auto cit = cacheStore->find(cacheName);
            if (cit != cacheStore->end()) {
              removed = cit->second.erase(a[0].toString()) > 0;
            }
          }
          r2.resolvePromise(p, Value::Bool(removed));
          return Value::Object(p);
        })));
    cObj->defineData("keys", Value::Object(r.newNativeFunction(
        "keys", [cacheStore, cacheName](Runtime& r2, Value, const std::vector<Value>&) {
          JsObject* p = r2.newPromise();
          std::vector<Value> arr;
          if (auto cit = cacheStore->find(cacheName); cit != cacheStore->end()) {
            for (const auto& [k, _] : cit->second) {
              auto* rq = r2.newObject();
              rq->defineData("url", Value::String(k));
              arr.push_back(Value::Object(rq));
            }
          }
          r2.resolvePromise(p, Value::Object(r2.newArray(std::move(arr))));
          return Value::Object(p);
        })));
    return cObj;
  };

  JsObject* cachesObj = mRt.newObject();
  cachesObj->defineData("open", Value::Object(mRt.newNativeFunction(
      "open", [cacheStore, makeCacheObj](Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* p = rt.newPromise();
        std::string nm = a.empty() ? "default" : a[0].toString();
        (void)(*cacheStore)[nm];
        rt.resolvePromise(p, Value::Object(makeCacheObj(rt, nm)));
        return Value::Object(p);
      })));
  cachesObj->defineData("has", Value::Object(mRt.newNativeFunction(
      "has", [cacheStore](Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* p = rt.newPromise();
        bool found = !a.empty() && cacheStore->find(a[0].toString()) != cacheStore->end();
        rt.resolvePromise(p, Value::Bool(found));
        return Value::Object(p);
      })));
  cachesObj->defineData("delete", Value::Object(mRt.newNativeFunction(
      "delete", [cacheStore](Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* p = rt.newPromise();
        bool ok = !a.empty() && cacheStore->erase(a[0].toString()) > 0;
        rt.resolvePromise(p, Value::Bool(ok));
        return Value::Object(p);
      })));
  cachesObj->defineData("keys", Value::Object(mRt.newNativeFunction(
      "keys", [cacheStore](Runtime& rt, Value, const std::vector<Value>&) {
        JsObject* p = rt.newPromise();
        std::vector<Value> arr;
        for (const auto& [k, _] : *cacheStore) arr.push_back(Value::String(k));
        rt.resolvePromise(p, Value::Object(rt.newArray(std::move(arr))));
        return Value::Object(p);
      })));
  cachesObj->defineData("match", Value::Object(mRt.newNativeFunction(
      "match", [cacheStore](Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* p = rt.newPromise();
        if (!a.empty()) {
          std::string key = a[0].toString();
          for (const auto& [_, entries] : *cacheStore) {
            if (auto it = entries.find(key); it != entries.end()) {
              rt.resolvePromise(p, Value::Object(MakeSimpleResponseObject(rt, it->second)));
              return Value::Object(p);
            }
          }
        }
        rt.resolvePromise(p, Value::Undefined());
        return Value::Object(p);
      })));
  defGlobal("caches", Value::Object(cachesObj));

  // 29. navigator.serviceWorker (регистрация, install/activate, перехват fetch)
  JsObject* swContainer = mRt.newObject();
  auto swList = mServiceWorkers;
  swContainer->defineData("register", Value::Object(mRt.newNativeFunction(
      "register", [this, swList](Runtime& rt, Value, const std::vector<Value>& a) {
        JsObject* prom = rt.newPromise();
        if (a.empty()) {
          rt.rejectPromise(prom, Value::Object(rt.newError("TypeError", "serviceWorker.register requires scriptURL")));
          return Value::Object(prom);
        }
        std::string scriptUrl = a[0].toString();
        std::string scope = "/";
        if (a.size() >= 2 && a[1].isObject() && a[1].objVal) {
          Value sv = a[1].objVal->get("scope", &rt, a[1].objVal);
          if (!sv.isNullish()) scope = sv.toString();
        }
        auto src = ResolveScriptSource(scriptUrl);
        if (!src) {
          rt.rejectPromise(prom, Value::Object(rt.newError("TypeError", "Failed to fetch ServiceWorker script")));
          return Value::Object(prom);
        }

        auto state = std::make_shared<ServiceWorkerRegistrationState>();
        state->scope = scope;
        state->scriptUrl = scriptUrl;
        state->workerRuntime = std::make_shared<Runtime>();
        Runtime& wrt = *state->workerRuntime;
        InstallBasicWorkerBuiltins(wrt);

        auto listeners = std::make_shared<std::unordered_map<std::string, JsObject*>>();
        std::weak_ptr<ServiceWorkerRegistrationState> weakState = state;
        auto addEvt = wrt.newNativeFunction(
            "addEventListener", [listeners, weakState](Runtime& r2, Value, const std::vector<Value>& la) {
              if (la.size() >= 2 && la[1].isCallable()) {
                std::string evType = ToLowerAsciiW(la[0].toString());
                (*listeners)[evType] = la[1].objVal;
                r2.globalObject()->defineData("__sw_ev_" + evType, la[1], false, false, false);
                if (evType == "fetch") {
                  if (auto locked = weakState.lock()) {
                    locked->fetchHandler = la[1].objVal;
                  }
                }
              }
              return Value::Undefined();
            });
        wrt.globalObject()->defineData("addEventListener", Value::Object(addEvt));
        wrt.globalEnv()->define("addEventListener", Value::Object(addEvt), false, true);
        mCleanupHooks.push_back([weakState]() {
          if (auto locked = weakState.lock()) {
            locked->active = false;
            locked->fetchHandler = nullptr;
            locked->workerRuntime.reset();
          }
        });

        auto evalRes = wrt.evaluate(*src);
        wrt.drainMicrotasks();
        if (!evalRes.ok) {
          rt.rejectPromise(prom, Value::Object(rt.newError("SyntaxError", evalRes.error)));
          return Value::Object(prom);
        }

        // Жизненный цикл ServiceWorker: install -> activate
        for (const char* lcEv : {"install", "activate"}) {
          auto it = listeners->find(lcEv);
          if (it != listeners->end() && it->second) {
            auto* ev = wrt.newObject();
            ev->defineData("type", Value::String(lcEv));
            ev->defineData("waitUntil", Value::Object(wrt.newNativeFunction(
                "waitUntil", [](Runtime&, Value, const std::vector<Value>&) {
                  return Value::Undefined();
                })));
            try {
              wrt.call(Value::Object(it->second), Value::Object(wrt.globalObject()),
                       {Value::Object(ev)});
              wrt.drainMicrotasks();
            } catch (const JsException&) {
            }
          }
        }
        state->active = true;
        swList->push_back(state);

        JsObject* activeSw = rt.newObject();
        activeSw->defineData("scriptURL", Value::String(scriptUrl));
        activeSw->defineData("state", Value::String("activated"));

        JsObject* regObj = rt.newObject();
        regObj->defineData("scope", Value::String(scope));
        regObj->defineData("active", Value::Object(activeSw));
        regObj->defineData("unregister", Value::Object(rt.newNativeFunction(
            "unregister", [state](Runtime& r2, Value, const std::vector<Value>&) {
              JsObject* p = r2.newPromise();
              state->active = false;
              r2.resolvePromise(p, Value::Bool(true));
              return Value::Object(p);
            })));
        rt.resolvePromise(prom, Value::Object(regObj));
        return Value::Object(prom);
      })));

  swContainer->defineData("getRegistrations", Value::Object(mRt.newNativeFunction(
      "getRegistrations", [swList](Runtime& rt, Value, const std::vector<Value>&) {
        JsObject* p = rt.newPromise();
        std::vector<Value> arr;
        for (const auto& st : *swList) {
          if (!st || !st->active) continue;
          auto* rObj = rt.newObject();
          rObj->defineData("scope", Value::String(st->scope));
          arr.push_back(Value::Object(rObj));
        }
        rt.resolvePromise(p, Value::Object(rt.newArray(std::move(arr))));
        return Value::Object(p);
      })));

  Value navVal = mRt.globalObject()->get("navigator", &mRt, mRt.globalObject());
  if (navVal.isObject() && navVal.objVal) {
    navVal.objVal->defineData("serviceWorker", Value::Object(swContainer));
  }
}

}  // namespace js
