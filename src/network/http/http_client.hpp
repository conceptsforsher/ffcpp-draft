/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "network/http/http_head.hpp"
#include "network/http/proxy_and_pool.hpp"

namespace network::http {

// Параметры HTTP-клиента.
struct HttpClientOptions {
  int connectTimeoutMs{5000};
  int ioTimeoutMs{10000};
  int maxRedirects{10};
  bool followRedirects{true};
  bool decompressBody{true};
  bool verifyTls{true};
  bool enableKeepAlive{true};
  size_t maxIdleConnectionsPerHost{6};
  ProxyConfig proxy{};
  size_t maxBodySize{64 * 1024 * 1024};
  std::string userAgent{
      "Mozilla/5.0 (X11; Linux x86_64; rv:130.0) Gecko/20100101 Firefox/130.0"};
};

// Параметры одного HTTP-запроса.
struct HttpClientRequest {
  std::string method{"GET"};
  std::string url;
  HttpHeaderArray headers;
  std::string body;
};

// Результат выполнения HTTP-запроса.
struct HttpClientResponse {
  bool ok{false};
  std::string error;
  uint16_t statusCode{0};
  HttpResponseHead head;
  HttpHeaderArray headers;
  std::string rawBody;  // тело после снятия chunked/Content-Length фрейминга
  std::string body;     // тело после Content-Encoding декомпрессии
  HttpHeaderArray trailers;
  bool wasChunked{false};
  bool wasRedirected{false};
  int redirectCount{0};
  std::string finalUrl;
};

// Реальный HTTP/1.1 клиент поверх POSIX TCP + OpenSSL TLS (при
// FFCPP_HAS_OPENSSL) и zlib (при FFCPP_HAS_ZLIB).
class HttpClient {
 public:
  HttpClient()
      : mPool(std::make_shared<HttpConnectionPool>()) {}
  explicit HttpClient(HttpClientOptions options)
      : mOptions(std::move(options)),
        mPool(std::make_shared<HttpConnectionPool>(
            mOptions.maxIdleConnectionsPerHost)) {}

  void SetOptions(const HttpClientOptions& options) {
    mOptions = options;
    if (mPool) mPool->clear();
  }
  const HttpClientOptions& Options() const noexcept { return mOptions; }
  ConnectionPoolStats PoolStats() const {
    return mPool ? mPool->stats() : ConnectionPoolStats{};
  }
  void ClearConnectionPool() const {
    if (mPool) mPool->clear();
  }

  // Выполнение запроса с поддержкой редиректов, Keep-Alive пула, прокси (HTTP/SOCKS5),
  // chunked и gzip/deflate.
  [[nodiscard]] HttpClientResponse Send(const HttpClientRequest& request) const;

  // Удобные обёртки.
  [[nodiscard]] HttpClientResponse Get(
      std::string_view url,
      const std::vector<std::pair<std::string, std::string>>& extraHeaders = {})
      const;
  [[nodiscard]] HttpClientResponse Post(
      std::string_view url, std::string_view body,
      std::string_view contentType = "application/octet-stream",
      const std::vector<std::pair<std::string, std::string>>& extraHeaders = {})
      const;

 private:
  HttpClientOptions mOptions;
  std::shared_ptr<HttpConnectionPool> mPool;
};

// Декомпрессия gzip / deflate (доступна при сборке с FFCPP_HAS_ZLIB).
// Возвращает true при успехе (или если кодировка не поддерживается и скопирована
// без изменений); при повреждённых данных возвращает false.
bool DecompressContent(std::string_view input, std::string_view encoding,
                       std::string& output);

//-----------------------------------------------------------------------------
// Локальный тестовый HTTP/1.1 сервер на 127.0.0.1:0 (для сквозных тестов CI)
//-----------------------------------------------------------------------------

struct HttpServerRequest {
  std::string method;
  std::string target;
  std::string path;
  std::string query;
  HttpHeaderArray headers;
  std::string body;
};

struct HttpServerResponse {
  uint16_t statusCode{200};
  std::string statusText{"OK"};
  HttpHeaderArray headers;
  std::string body;
  // Если true, ответ отправляется в chunked transfer encoding. Можно задать
  // размеры кусков в chunkSizes (сумма обрезается/дополняется по body).
  bool chunked{false};
  std::vector<size_t> chunkSizes;
  bool closeConnection{true};
};

class LocalHttpServer {
 public:
  using RouteHandler =
      std::function<HttpServerResponse(const HttpServerRequest&)>;

  LocalHttpServer();
  ~LocalHttpServer();

  LocalHttpServer(const LocalHttpServer&) = delete;
  LocalHttpServer& operator=(const LocalHttpServer&) = delete;

  // Регистрация обработчика маршрута. Метод "*" совпадает с любым HTTP-методом.
  // Если задан точный path, он имеет приоритет над "*".
  void RegisterRoute(std::string method, std::string path,
                     RouteHandler handler);

  // Запуск прослушивания на 127.0.0.1:0 (или указанном порту, 0 = эфемерный).
  bool Start(uint16_t port = 0);
  void Stop();

  bool IsRunning() const noexcept {
    return mRunning.load(std::memory_order_acquire);
  }
  uint16_t Port() const noexcept { return mPort; }
  uint64_t AcceptedConnections() const noexcept {
    return mAcceptedConnections.load(std::memory_order_acquire);
  }
  std::string BaseUrl() const {
    return mPort ? "http://127.0.0.1:" + std::to_string(mPort) : "";
  }

 private:
  struct RouteKey {
    std::string method;
    std::string path;
    bool operator<(const RouteKey& o) const {
      if (method != o.method) return method < o.method;
      return path < o.path;
    }
  };

  void AcceptLoop();
  void HandleConnection(int clientFd);
  HttpServerResponse Dispatch(const HttpServerRequest& req) const;
  static bool ReadRequest(int clientFd, std::atomic<bool>& running,
                          HttpServerRequest& req);
  static bool WriteAll(int fd, std::string_view data);

  std::map<RouteKey, RouteHandler> mRoutes;
  mutable std::mutex mRoutesMutex;

  int mListenFd{-1};
  int mWakePipe[2]{-1, -1};
  uint16_t mPort{0};
  std::atomic<uint64_t> mAcceptedConnections{0};
  std::atomic<bool> mRunning{false};
  std::thread mAcceptThread;
  std::mutex mWorkersMutex;
  std::vector<std::thread> mWorkers;
};

}  // namespace network::http
