/* MPL 2.0 - network/http/proxy_and_pool
 *
 * Реализация пула постоянных соединений HTTP/1.1 Keep-Alive и прокси-туннелей
 * HTTP CONNECT / SOCKS5 (RFC 1928 + RFC 1929) для сетевого стека Necko
 * (аналог netwerk/protocol/http/nsHttpConnectionMgr.cpp и
 * netwerk/base/nsProtocolProxyService.cpp в Mozilla Firefox).
 */
#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace network::http {

//-----------------------------------------------------------------------------
// Конфигурация прокси (Direct / HTTP Forward & CONNECT / SOCKS5 RFC 1928)
//-----------------------------------------------------------------------------

enum class ProxyType : uint8_t {
  Direct = 0,
  Http,
  Socks5,
};

struct ProxyConfig {
  ProxyType type{ProxyType::Direct};
  std::string host;
  uint16_t port{0};
  std::string username;
  std::string password;
  std::vector<std::string> noProxyHosts;  // например {"localhost", ".internal"}

  bool enabled() const noexcept {
    return type != ProxyType::Direct && !host.empty() && port > 0;
  }

  // Проверка, должен ли целевой хост обходить прокси (no_proxy).
  bool shouldBypass(std::string_view targetHost) const;

  // Уникальный ключ для изоляции записей в пуле соединений.
  std::string poolKey() const;
};

// Установка HTTP CONNECT туннеля через уже подключённый TCP-сокет прокси.
bool PerformHttpConnectTunnel(int proxyFd, std::string_view targetHost,
                              uint16_t targetPort, const ProxyConfig& proxy,
                              int timeoutMs, std::string& outError);

// Установка SOCKS5 (RFC 1928 + RFC 1929 username/password) туннеля через TCP-сокет.
bool PerformSocks5Handshake(int proxyFd, std::string_view targetHost,
                            uint16_t targetPort, const ProxyConfig& proxy,
                            int timeoutMs, std::string& outError);

//-----------------------------------------------------------------------------
// Пул постоянных HTTP/1.1 Keep-Alive TCP-соединений (nsHttpConnectionMgr)
//-----------------------------------------------------------------------------

struct ConnectionPoolStats {
  uint64_t hits{0};
  uint64_t misses{0};
  uint64_t returned{0};
  uint64_t evicted{0};
  size_t currentIdle{0};
};

class HttpConnectionPool {
 public:
  explicit HttpConnectionPool(size_t maxPerHost = 6, size_t maxTotal = 64,
                              int idleTimeoutMs = 30000)
      : mMaxPerHost(maxPerHost),
        mMaxTotal(maxTotal),
        mIdleTimeoutMs(idleTimeoutMs) {}

  ~HttpConnectionPool();

  HttpConnectionPool(const HttpConnectionPool&) = delete;
  HttpConnectionPool& operator=(const HttpConnectionPool&) = delete;

  // Попытаться взять живой TCP-сокет из пула. Возвращает fd >= 0 или -1.
  int acquire(const std::string& key);

  // Вернуть неиспользуемый Keep-Alive сокет обратно в пул (либо закрыть при переполнении).
  void release(const std::string& key, int fd);

  // Очистить все простаивающие соединения (например при смене прокси или shutdown).
  void clear();

  ConnectionPoolStats stats() const;

 private:
  struct IdleConn {
    int fd{-1};
    std::chrono::steady_clock::time_point lastUsed;
  };

  static bool IsSocketStillAlive(int fd) noexcept;
  void PruneExpiredLocked(std::chrono::steady_clock::time_point now);
  size_t TotalIdleLocked() const noexcept;

  size_t mMaxPerHost{6};
  size_t mMaxTotal{64};
  int mIdleTimeoutMs{30000};
  mutable std::mutex mMutex;
  std::unordered_map<std::string, std::vector<IdleConn>> mBuckets;
  uint64_t mHits{0};
  uint64_t mMisses{0};
  uint64_t mReturned{0};
  uint64_t mEvicted{0};
};

}  // namespace network::http
