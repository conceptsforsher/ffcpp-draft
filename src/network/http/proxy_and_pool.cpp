/* MPL 2.0 - network/http/proxy_and_pool
 *
 * Реализация HTTP CONNECT, SOCKS5 (RFC 1928/1929) и Keep-Alive Connection Pool.
 */
#include "network/http/proxy_and_pool.hpp"

#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace network::http {

namespace {

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string Base64EncodeBasic(std::string_view in) {
  static constexpr char kTab[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((in.size() + 2) / 3) * 4);
  for (size_t i = 0; i < in.size(); i += 3) {
    uint32_t v = static_cast<uint8_t>(in[i]) << 16;
    if (i + 1 < in.size()) v |= static_cast<uint8_t>(in[i + 1]) << 8;
    if (i + 2 < in.size()) v |= static_cast<uint8_t>(in[i + 2]);
    out.push_back(kTab[(v >> 18) & 0x3F]);
    out.push_back(kTab[(v >> 12) & 0x3F]);
    out.push_back(i + 1 < in.size() ? kTab[(v >> 6) & 0x3F] : '=');
    out.push_back(i + 2 < in.size() ? kTab[v & 0x3F] : '=');
  }
  return out;
}

bool PollFd(int fd, short events, int timeoutMs) {
  struct pollfd pfd {};
  pfd.fd = fd;
  pfd.events = events;
  while (true) {
    int r = ::poll(&pfd, 1, timeoutMs);
    if (r > 0) return (pfd.revents & (events | POLLHUP | POLLERR)) != 0;
    if (r == 0) return false;
    if (errno == EINTR) continue;
    return false;
  }
}

bool WriteAllFd(int fd, const uint8_t* data, size_t len, int timeoutMs,
                std::string& err) {
  size_t off = 0;
  while (off < len) {
    if (!PollFd(fd, POLLOUT, timeoutMs)) {
      err = "proxy write timeout";
      return false;
    }
    ssize_t n = ::send(fd, data + off, len - off, MSG_NOSIGNAL);
    if (n > 0) {
      off += static_cast<size_t>(n);
    } else if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
      continue;
    } else {
      err = std::string("proxy send failed: ") + std::strerror(errno);
      return false;
    }
  }
  return true;
}

bool ReadExactFd(int fd, uint8_t* buf, size_t len, int timeoutMs,
                 std::string& err) {
  size_t off = 0;
  while (off < len) {
    if (!PollFd(fd, POLLIN, timeoutMs)) {
      err = "proxy read timeout";
      return false;
    }
    ssize_t n = ::recv(fd, buf + off, len - off, 0);
    if (n > 0) {
      off += static_cast<size_t>(n);
    } else if (n == 0) {
      err = "proxy closed connection unexpectedly";
      return false;
    } else if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
      continue;
    } else {
      err = std::string("proxy recv failed: ") + std::strerror(errno);
      return false;
    }
  }
  return true;
}

}  // namespace

//-----------------------------------------------------------------------------
// ProxyConfig
//-----------------------------------------------------------------------------

bool ProxyConfig::shouldBypass(std::string_view targetHost) const {
  std::string h = ToLowerAscii(targetHost);
  for (const auto& ruleRaw : noProxyHosts) {
    std::string rule = ToLowerAscii(ruleRaw);
    if (rule.empty()) continue;
    if (rule == "*") return true;
    if (rule == h) return true;
    if (rule.front() == '.' && h.size() > rule.size() &&
        h.compare(h.size() - rule.size(), rule.size(), rule) == 0) {
      return true;
    }
    if (rule.front() != '.' && h.size() > rule.size() + 1 &&
        h[h.size() - rule.size() - 1] == '.' &&
        h.compare(h.size() - rule.size(), rule.size(), rule) == 0) {
      return true;
    }
  }
  return false;
}

std::string ProxyConfig::poolKey() const {
  if (!enabled()) return "direct";
  return std::string(type == ProxyType::Socks5 ? "socks5://" : "http://") +
         host + ":" + std::to_string(port);
}

//-----------------------------------------------------------------------------
// HTTP CONNECT Tunnel (RFC 9110 §9.3.6)
//-----------------------------------------------------------------------------

bool PerformHttpConnectTunnel(int proxyFd, std::string_view targetHost,
                              uint16_t targetPort, const ProxyConfig& proxy,
                              int timeoutMs, std::string& outError) {
  std::string authority = (targetHost.find(':') != std::string_view::npos)
                              ? ("[" + std::string(targetHost) + "]:" + std::to_string(targetPort))
                              : (std::string(targetHost) + ":" + std::to_string(targetPort));
  std::string req = "CONNECT " + authority + " HTTP/1.1\r\n"
                    "Host: " + authority + "\r\n"
                    "Proxy-Connection: Keep-Alive\r\n";
  if (!proxy.username.empty() || !proxy.password.empty()) {
    req += "Proxy-Authorization: Basic " +
           Base64EncodeBasic(proxy.username + ":" + proxy.password) + "\r\n";
  }
  req += "\r\n";

  if (!WriteAllFd(proxyFd, reinterpret_cast<const uint8_t*>(req.data()),
                  req.size(), timeoutMs, outError)) {
    return false;
  }

  // Читаем заголовки ответа прокси строго до \r\n\r\n побайтово (чтобы не съесть данные туннеля)
  std::string resp;
  resp.reserve(256);
  uint8_t ch = 0;
  while (resp.size() < 16384) {
    if (!ReadExactFd(proxyFd, &ch, 1, timeoutMs, outError)) return false;
    resp.push_back(static_cast<char>(ch));
    if (resp.size() >= 4 &&
        resp.compare(resp.size() - 4, 4, "\r\n\r\n") == 0) {
      break;
    }
  }
  auto sp1 = resp.find(' ');
  if (sp1 == std::string::npos || sp1 + 4 > resp.size()) {
    outError = "malformed HTTP CONNECT proxy response";
    return false;
  }
  std::string code = resp.substr(sp1 + 1, 3);
  if (code != "200") {
    outError = "HTTP CONNECT rejected by proxy with status " + code;
    return false;
  }
  return true;
}

//-----------------------------------------------------------------------------
// SOCKS5 Handshake (RFC 1928 + RFC 1929 Username/Password)
//-----------------------------------------------------------------------------

bool PerformSocks5Handshake(int proxyFd, std::string_view targetHost,
                            uint16_t targetPort, const ProxyConfig& proxy,
                            int timeoutMs, std::string& outError) {
  bool hasAuth = !proxy.username.empty() || !proxy.password.empty();
  std::vector<uint8_t> greet;
  greet.push_back(0x05);  // VER = SOCKS5
  if (hasAuth) {
    greet.push_back(2);
    greet.push_back(0x00);  // NO AUTH
    greet.push_back(0x02);  // USERNAME/PASSWORD (RFC 1929)
  } else {
    greet.push_back(1);
    greet.push_back(0x00);
  }
  if (!WriteAllFd(proxyFd, greet.data(), greet.size(), timeoutMs, outError)) {
    return false;
  }

  uint8_t methodReply[2] = {};
  if (!ReadExactFd(proxyFd, methodReply, 2, timeoutMs, outError)) return false;
  if (methodReply[0] != 0x05) {
    outError = "invalid SOCKS5 version in greeting reply";
    return false;
  }
  if (methodReply[1] == 0xFF) {
    outError = "SOCKS5 proxy rejected authentication methods";
    return false;
  }
  if (methodReply[1] == 0x02) {
    if (!hasAuth || proxy.username.size() > 255 || proxy.password.size() > 255) {
      outError = "SOCKS5 proxy requires username/password authentication";
      return false;
    }
    std::vector<uint8_t> auth;
    auth.push_back(0x01);  // RFC 1929 subnegotiation version
    auth.push_back(static_cast<uint8_t>(proxy.username.size()));
    auth.insert(auth.end(), proxy.username.begin(), proxy.username.end());
    auth.push_back(static_cast<uint8_t>(proxy.password.size()));
    auth.insert(auth.end(), proxy.password.begin(), proxy.password.end());
    if (!WriteAllFd(proxyFd, auth.data(), auth.size(), timeoutMs, outError)) {
      return false;
    }
    uint8_t authReply[2] = {};
    if (!ReadExactFd(proxyFd, authReply, 2, timeoutMs, outError)) return false;
    if (authReply[1] != 0x00) {
      outError = "SOCKS5 username/password authentication failed";
      return false;
    }
  } else if (methodReply[1] != 0x00) {
    outError = "unsupported SOCKS5 authentication method";
    return false;
  }

  // Отправляем запрос CONNECT
  std::vector<uint8_t> req;
  req.push_back(0x05);  // VER
  req.push_back(0x01);  // CMD = CONNECT
  req.push_back(0x00);  // RSV

  in_addr v4{};
  in6_addr v6{};
  std::string hostStr(targetHost);
  if (::inet_pton(AF_INET, hostStr.c_str(), &v4) == 1) {
    req.push_back(0x01);  // ATYP = IPv4
    const auto* p = reinterpret_cast<const uint8_t*>(&v4);
    req.insert(req.end(), p, p + 4);
  } else if (::inet_pton(AF_INET6, hostStr.c_str(), &v6) == 1) {
    req.push_back(0x04);  // ATYP = IPv6
    const auto* p = reinterpret_cast<const uint8_t*>(&v6);
    req.insert(req.end(), p, p + 16);
  } else {
    if (hostStr.size() > 255) {
      outError = "SOCKS5 target hostname exceeds 255 bytes";
      return false;
    }
    req.push_back(0x03);  // ATYP = DOMAINNAME
    req.push_back(static_cast<uint8_t>(hostStr.size()));
    req.insert(req.end(), hostStr.begin(), hostStr.end());
  }
  req.push_back(static_cast<uint8_t>((targetPort >> 8) & 0xFF));
  req.push_back(static_cast<uint8_t>(targetPort & 0xFF));

  if (!WriteAllFd(proxyFd, req.data(), req.size(), timeoutMs, outError)) {
    return false;
  }

  uint8_t hdr[4] = {};
  if (!ReadExactFd(proxyFd, hdr, 4, timeoutMs, outError)) return false;
  if (hdr[0] != 0x05 || hdr[1] != 0x00) {
    outError = "SOCKS5 CONNECT failed with reply code " + std::to_string(hdr[1]);
    return false;
  }

  // Вычитываем BND.ADDR + BND.PORT согласно ATYP
  size_t skipBytes = 0;
  if (hdr[3] == 0x01) {
    skipBytes = 4 + 2;
  } else if (hdr[3] == 0x04) {
    skipBytes = 16 + 2;
  } else if (hdr[3] == 0x03) {
    uint8_t dlen = 0;
    if (!ReadExactFd(proxyFd, &dlen, 1, timeoutMs, outError)) return false;
    skipBytes = static_cast<size_t>(dlen) + 2;
  } else {
    outError = "invalid SOCKS5 ATYP in reply";
    return false;
  }
  std::vector<uint8_t> drain(skipBytes);
  if (!ReadExactFd(proxyFd, drain.data(), drain.size(), timeoutMs, outError)) {
    return false;
  }
  return true;
}

//-----------------------------------------------------------------------------
// HttpConnectionPool
//-----------------------------------------------------------------------------

HttpConnectionPool::~HttpConnectionPool() { clear(); }

bool HttpConnectionPool::IsSocketStillAlive(int fd) noexcept {
  if (fd < 0) return false;
  struct pollfd pfd {};
  pfd.fd = fd;
  pfd.events = POLLIN | POLLERR | POLLHUP;
  int r = ::poll(&pfd, 1, 0);
  if (r < 0) return false;
  if (r == 0) return true;  // Нет ошибок и нет неожиданных данных/EOF -> соединение живо
  if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return false;
  if (pfd.revents & POLLIN) {
    char peek = 0;
    ssize_t n = ::recv(fd, &peek, 1, MSG_PEEK | MSG_DONTWAIT);
    // n == 0 означает, что сервер закрыл соединение (FIN)
    if (n <= 0) return false;
  }
  return true;
}

void HttpConnectionPool::PruneExpiredLocked(std::chrono::steady_clock::time_point now) {
  auto limit = std::chrono::milliseconds(mIdleTimeoutMs);
  for (auto it = mBuckets.begin(); it != mBuckets.end();) {
    auto& vec = it->second;
    vec.erase(std::remove_if(vec.begin(), vec.end(), [&](const IdleConn& c) {
                if ((now - c.lastUsed) > limit || !IsSocketStillAlive(c.fd)) {
                  if (c.fd >= 0) ::close(c.fd);
                  ++mEvicted;
                  return true;
                }
                return false;
              }),
              vec.end());
    if (vec.empty()) {
      it = mBuckets.erase(it);
    } else {
      ++it;
    }
  }
}

size_t HttpConnectionPool::TotalIdleLocked() const noexcept {
  size_t total = 0;
  for (const auto& [_, vec] : mBuckets) total += vec.size();
  return total;
}

int HttpConnectionPool::acquire(const std::string& key) {
  std::lock_guard<std::mutex> lk(mMutex);
  auto now = std::chrono::steady_clock::now();
  PruneExpiredLocked(now);
  auto it = mBuckets.find(key);
  if (it != mBuckets.end()) {
    auto& vec = it->second;
    while (!vec.empty()) {
      IdleConn conn = vec.back();
      vec.pop_back();
      if (IsSocketStillAlive(conn.fd)) {
        ++mHits;
        return conn.fd;
      }
      if (conn.fd >= 0) ::close(conn.fd);
      ++mEvicted;
    }
  }
  ++mMisses;
  return -1;
}

void HttpConnectionPool::release(const std::string& key, int fd) {
  if (fd < 0) return;
  std::lock_guard<std::mutex> lk(mMutex);
  auto now = std::chrono::steady_clock::now();
  PruneExpiredLocked(now);

  if (!IsSocketStillAlive(fd)) {
    ::close(fd);
    return;
  }

  auto& vec = mBuckets[key];
  if (vec.size() >= mMaxPerHost || TotalIdleLocked() >= mMaxTotal) {
    // Вытесняем самое старое соединение в бакете или закрываем новое
    if (!vec.empty()) {
      ::close(vec.front().fd);
      vec.erase(vec.begin());
      ++mEvicted;
    } else {
      ::close(fd);
      ++mEvicted;
      return;
    }
  }
  vec.push_back({fd, now});
  ++mReturned;
}

void HttpConnectionPool::clear() {
  std::lock_guard<std::mutex> lk(mMutex);
  for (auto& [_, vec] : mBuckets) {
    for (auto& c : vec) {
      if (c.fd >= 0) ::close(c.fd);
    }
  }
  mBuckets.clear();
}

ConnectionPoolStats HttpConnectionPool::stats() const {
  std::lock_guard<std::mutex> lk(mMutex);
  return {mHits, mMisses, mReturned, mEvicted, TotalIdleLocked()};
}

}  // namespace network::http
