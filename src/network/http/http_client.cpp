/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Реализация POSIX TCP/OpenSSL/zlib HTTP/1.1 клиента и локального
// HTTP/1.1 сервера для сквозных тестов.

#include "network/http/http_client.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <memory>

#ifdef FFCPP_HAS_OPENSSL
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#endif

#ifdef FFCPP_HAS_ZLIB
#include <zlib.h>
#endif

#include "network/http/chunked_decoder.hpp"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace network::http {

namespace {

// RAII-обёртка файлового дескриптора POSIX (защита от утечек и двойного close).
class ScopedFd {
 public:
  ScopedFd() = default;
  explicit ScopedFd(int fd) : mFd(fd) {}
  ~ScopedFd() { Reset(); }

  ScopedFd(const ScopedFd&) = delete;
  ScopedFd& operator=(const ScopedFd&) = delete;

  ScopedFd(ScopedFd&& o) noexcept : mFd(o.mFd) { o.mFd = -1; }
  ScopedFd& operator=(ScopedFd&& o) noexcept {
    if (this != &o) {
      Reset();
      mFd = o.mFd;
      o.mFd = -1;
    }
    return *this;
  }

  int Get() const noexcept { return mFd; }
  int Release() noexcept {
    int f = mFd;
    mFd = -1;
    return f;
  }
  bool Valid() const noexcept { return mFd >= 0; }
  void Reset(int newFd = -1) noexcept {
    if (mFd >= 0) {
      ::close(mFd);
    }
    mFd = newFd;
  }

 private:
  int mFd{-1};
};

struct ParsedHttpUrl {
  bool valid{false};
  bool isHttps{false};
  std::string host;
  uint16_t port{80};
  std::string path{"/"};
  std::string query;
  std::string hostPortHeader;
};

ParsedHttpUrl ParseHttpUrl(std::string_view url) {
  ParsedHttpUrl out;
  if (url.empty()) {
    return out;
  }
  size_t schemeEnd = url.find("://");
  if (schemeEnd == std::string_view::npos) {
    return out;
  }
  std::string_view scheme = url.substr(0, schemeEnd);
  if (EqualsIgnoreCase(scheme, "https")) {
    out.isHttps = true;
    out.port = 443;
  } else if (EqualsIgnoreCase(scheme, "http")) {
    out.isHttps = false;
    out.port = 80;
  } else {
    return out;
  }

  std::string_view rest = url.substr(schemeEnd + 3);
  size_t authEnd = rest.find_first_of("/?#");
  std::string_view authority = (authEnd == std::string_view::npos)
                                   ? rest
                                   : rest.substr(0, authEnd);
  if (authority.empty()) {
    return out;
  }

  // Поддержка IPv6-литералов [::1]:port и обычных host:port.
  std::string_view hostPart;
  std::string_view portPart;
  if (authority.front() == '[') {
    size_t closeBracket = authority.find(']');
    if (closeBracket == std::string_view::npos) {
      return out;
    }
    hostPart = authority.substr(1, closeBracket - 1);
    if (closeBracket + 1 < authority.size() && authority[closeBracket + 1] == ':') {
      portPart = authority.substr(closeBracket + 2);
    }
  } else {
    size_t colon = authority.rfind(':');
    if (colon != std::string_view::npos) {
      hostPart = authority.substr(0, colon);
      portPart = authority.substr(colon + 1);
    } else {
      hostPart = authority;
    }
  }
  if (hostPart.empty()) {
    return out;
  }
  out.host.assign(hostPart);
  if (!portPart.empty()) {
    uint32_t p = 0;
    for (unsigned char c : portPart) {
      if (c < '0' || c > '9') return out;
      p = p * 10 + static_cast<uint32_t>(c - '0');
      if (p > 65535) return out;
    }
    if (p == 0) return out;
    out.port = static_cast<uint16_t>(p);
  }

  std::string_view suffix = (authEnd == std::string_view::npos)
                                ? std::string_view{"/"}
                                : rest.substr(authEnd);
  if (suffix.empty()) {
    suffix = "/";
  } else if (suffix.front() != '/') {
    out.path = "/";
    out.query.assign(suffix);
  } else {
    size_t q = suffix.find('?');
    if (q == std::string_view::npos) {
      out.path.assign(suffix);
    } else {
      out.path.assign(suffix.substr(0, q));
      out.query.assign(suffix.substr(q + 1));
    }
  }
  if (out.path.empty()) {
    out.path = "/";
  }

  // Заголовок Host включает порт, если он нестандартный.
  if ((out.isHttps && out.port != 443) || (!out.isHttps && out.port != 80)) {
    out.hostPortHeader = out.host + ":" + std::to_string(out.port);
  } else {
    out.hostPortHeader = out.host;
  }
  out.valid = true;
  return out;
}

// Разрешение относительного Location относительно текущего URL.
std::string ResolveRedirectUrl(std::string_view baseUrl,
                               std::string_view location) {
  if (location.empty()) {
    return std::string(baseUrl);
  }
  if (location.find("://") != std::string_view::npos) {
    return std::string(location);
  }
  ParsedHttpUrl base = ParseHttpUrl(baseUrl);
  if (!base.valid) {
    return std::string(location);
  }
  std::string origin = std::string(base.isHttps ? "https://" : "http://") +
                       base.hostPortHeader;
  if (location.front() == '/') {
    return origin + std::string(location);
  }
  std::string dir = base.path;
  size_t lastSlash = dir.rfind('/');
  if (lastSlash != std::string::npos) {
    dir.resize(lastSlash + 1);
  } else {
    dir = "/";
  }
  return origin + dir + std::string(location);
}

bool WaitForFd(int fd, short events, int timeoutMs) {
  if (fd < 0) return false;
  auto deadline = std::chrono::steady_clock::now() +
                  std::chrono::milliseconds(timeoutMs);
  while (true) {
    auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
      return false;
    }
    int remain = static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)
            .count());
    if (remain < 1) remain = 1;
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = events;
    pfd.revents = 0;
    int r = ::poll(&pfd, 1, remain);
    if (r > 0) {
      if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
        return (pfd.revents & events) != 0;
      }
      return true;
    }
    if (r == 0) {
      return false;
    }
    if (errno == EINTR) {
      continue;
    }
    return false;
  }
}

int ConnectTcpWithTimeout(std::string_view host, uint16_t port,
                          int timeoutMs, std::string& error) {
  struct addrinfo hints {};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;

  std::string portStr = std::to_string(port);
  std::string hostStr(host);
  struct addrinfo* res = nullptr;
  int gai = ::getaddrinfo(hostStr.c_str(), portStr.c_str(), &hints, &res);
  if (gai != 0 || !res) {
    error = std::string("getaddrinfo failed: ") + gai_strerror(gai);
    return -1;
  }

  int connectedFd = -1;
  std::string lastError = "connect failed";

  for (struct addrinfo* ai = res; ai != nullptr; ai = ai->ai_next) {
    int fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd < 0) {
      lastError = std::string("socket: ") + std::strerror(errno);
      continue;
    }
    (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);

    int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
      (void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }

    int r = ::connect(fd, ai->ai_addr, ai->ai_addrlen);
    if (r == 0) {
      if (flags >= 0) {
        (void)::fcntl(fd, F_SETFL, flags);
      }
      connectedFd = fd;
      break;
    }
    if (errno == EINPROGRESS) {
      struct pollfd pfd;
      pfd.fd = fd;
      pfd.events = POLLOUT;
      pfd.revents = 0;
      int pr = ::poll(&pfd, 1, timeoutMs);
      if (pr > 0) {
        int soErr = 0;
        socklen_t len = sizeof(soErr);
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soErr, &len) == 0 &&
            soErr == 0) {
          if (flags >= 0) {
            (void)::fcntl(fd, F_SETFL, flags);
          }
          connectedFd = fd;
          break;
        }
        lastError = std::string("connect: ") + std::strerror(soErr);
      } else if (pr == 0) {
        lastError = "connect timeout";
      } else {
        lastError = std::string("poll: ") + std::strerror(errno);
      }
    } else {
      lastError = std::string("connect: ") + std::strerror(errno);
    }
    ::close(fd);
  }

  ::freeaddrinfo(res);
  if (connectedFd < 0) {
    error = lastError;
  }
  return connectedFd;
}

// Абстракция потока ввода-вывода поверх TCP или TLS.
class IoStream {
 public:
  virtual ~IoStream() = default;
  virtual bool WriteAll(std::string_view data, int timeoutMs,
                        std::string& error) = 0;
  virtual long ReadSome(char* buf, size_t maxLen, int timeoutMs,
                        std::string& error, bool& eof) = 0;
};

class PlainSocketStream final : public IoStream {
 public:
  explicit PlainSocketStream(int fd) : mFd(fd) {}
  bool WriteAll(std::string_view data, int timeoutMs,
                std::string& error) override {
    size_t offset = 0;
    while (offset < data.size()) {
      if (!WaitForFd(mFd, POLLOUT, timeoutMs)) {
        error = "write timeout";
        return false;
      }
      ssize_t n = ::send(mFd, data.data() + offset, data.size() - offset,
                         MSG_NOSIGNAL);
      if (n > 0) {
        offset += static_cast<size_t>(n);
      } else if (n == 0) {
        error = "send closed";
        return false;
      } else {
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
          if (!WaitForFd(mFd, POLLOUT, timeoutMs)) {
            error = "write timeout";
            return false;
          }
          continue;
        }
        error = std::string("send: ") + std::strerror(errno);
        return false;
      }
    }
    return true;
  }

  long ReadSome(char* buf, size_t maxLen, int timeoutMs, std::string& error,
                bool& eof) override {
    eof = false;
    while (true) {
      if (!WaitForFd(mFd, POLLIN, timeoutMs)) {
        error = "read timeout";
        return -1;
      }
      ssize_t n = ::recv(mFd, buf, maxLen, 0);
      if (n > 0) {
        return static_cast<long>(n);
      }
      if (n == 0) {
        eof = true;
        return 0;
      }
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
      error = std::string("recv: ") + std::strerror(errno);
      return -1;
    }
  }

 private:
  int mFd{-1};
};

#ifdef FFCPP_HAS_OPENSSL
class TlsSocketStream final : public IoStream {
 public:
  explicit TlsSocketStream(SSL* ssl) : mSsl(ssl) {}

  bool WriteAll(std::string_view data, int timeoutMs,
                std::string& error) override {
    size_t offset = 0;
    while (offset < data.size()) {
      int fd = SSL_get_fd(mSsl);
      if (!WaitForFd(fd, POLLOUT, timeoutMs)) {
        error = "tls write timeout";
        return false;
      }
      int n = SSL_write(mSsl, data.data() + offset,
                        static_cast<int>(data.size() - offset));
      if (n > 0) {
        offset += static_cast<size_t>(n);
      } else {
        int sslErr = SSL_get_error(mSsl, n);
        if (sslErr == SSL_ERROR_WANT_READ || sslErr == SSL_ERROR_WANT_WRITE) {
          continue;
        }
        error = "SSL_write failed";
        return false;
      }
    }
    return true;
  }

  long ReadSome(char* buf, size_t maxLen, int timeoutMs, std::string& error,
                bool& eof) override {
    eof = false;
    while (true) {
      int fd = SSL_get_fd(mSsl);
      if (!WaitForFd(fd, POLLIN, timeoutMs)) {
        error = "tls read timeout";
        return -1;
      }
      int n = SSL_read(mSsl, buf, static_cast<int>(maxLen));
      if (n > 0) {
        return static_cast<long>(n);
      }
      int sslErr = SSL_get_error(mSsl, n);
      if (sslErr == SSL_ERROR_ZERO_RETURN) {
        eof = true;
        return 0;
      }
      if (sslErr == SSL_ERROR_WANT_READ || sslErr == SSL_ERROR_WANT_WRITE) {
        continue;
      }
      if (sslErr == SSL_ERROR_SYSCALL && n == 0) {
        eof = true;
        return 0;
      }
      error = "SSL_read failed";
      return -1;
    }
  }

 private:
  SSL* mSsl{nullptr};
};
#endif

// Точный разбор HTTP/1.1 заголовков ответа из буфера с учётом Content-Length
// или chunked transfer coding, либо до EOF.
bool ReadHttpResponse(IoStream& stream, int timeoutMs, const ParsedHttpUrl& url,
                      const std::string& method, size_t maxBodySize,
                      HttpResponseHead& outHead, HttpHeaderArray& outHeaders,
                      std::string& rawBody, HttpHeaderArray& outTrailers,
                      bool& wasChunked, std::string& error) {
  std::string buffer;
  char tmp[8192];
  const size_t kMaxHeaderHeaderBytes = 256 * 1024;
  size_t headerEnd = std::string::npos;

  while (true) {
    headerEnd = buffer.find("\r\n\r\n");
    if (headerEnd != std::string::npos) {
      break;
    }
    if (buffer.size() > kMaxHeaderHeaderBytes) {
      error = "response header too large";
      return false;
    }
    bool eof = false;
    long n = stream.ReadSome(tmp, sizeof(tmp), timeoutMs, error, eof);
    if (n < 0) {
      return false;
    }
    if (n == 0 || eof) {
      if (buffer.empty()) {
        error = "connection closed before response";
        return false;
      }
      // HTTP/0.9 ответ или EOF без заголовков.
      break;
    }
    buffer.append(tmp, static_cast<size_t>(n));
  }

  size_t headerBlockLen = 0;
  if (headerEnd != std::string::npos) {
    headerBlockLen = headerEnd + 4;
  } else {
    headerBlockLen = buffer.size();
  }

  HttpStatus hrv = outHead.ParseHeaderBlock(
      std::string_view(buffer.data(), headerBlockLen));
  if (!Succeeded(hrv)) {
    error = "malformed HTTP status line or headers";
    return false;
  }

  // Если пришёл ответ HTTP/0.9 (нет статусной строки), заголовки не разобраны.
  if (outHead.Version() == HttpVersion::V0_9) {
    rawBody = buffer;
    wasChunked = false;
  } else {
    // Дублируем заголовки в outHeaders (убирая оригинальную сетевую копию) и
    // сохраняем trailers отдельно.
    outHeaders.Clear();
    (void)outHead.VisitHeaders(
        [&](std::string_view name, std::string_view val) -> HttpStatus {
          HeaderAtom atom{std::string(name)};
          return outHeaders.SetHeader(atom, name, val, false,
                                      HttpHeaderArray::HeaderVariety::eVarietyResponse);
        },
        HttpHeaderArray::VisitorFilter::eFilterResponse);

    std::string bodyBuf;
    if (headerEnd != std::string::npos) {
      bodyBuf.assign(buffer.substr(headerEnd + 4));
    }

    bool noBody = (method == "HEAD" || outHead.Status() == 204 ||
                   outHead.Status() == 304 ||
                   (outHead.Status() >= 100 && outHead.Status() < 200));
    wasChunked = !noBody && outHead.IsChunked();

    if (noBody) {
      // Тело отсутствует; ничего дочитывать не нужно.
    } else if (wasChunked) {
      ChunkedDecoder decoder(ChunkedDecoder::Connection::Direct, true);
      std::string decoded;
      HttpStatus crv = decoder.Feed(bodyBuf, decoded);
      if (!Succeeded(crv)) {
        error = "chunked decoding failed";
        return false;
      }
      while (!decoder.ReachedEOF()) {
        bool eof = false;
        long n = stream.ReadSome(tmp, sizeof(tmp), timeoutMs, error, eof);
        if (n < 0) {
          return false;
        }
        if (n == 0 || eof) {
          error = "unexpected EOF in chunked body";
          return false;
        }
        crv = decoder.Feed(std::string_view(tmp, static_cast<size_t>(n)),
                           decoded);
        if (!Succeeded(crv)) {
          error = "chunked decoding failed";
          return false;
        }
        if (decoded.size() > maxBodySize) {
          error = "response body exceeds maxBodySize";
          return false;
        }
      }
      rawBody = std::move(decoded);
      if (decoder.Trailers()) {
        outTrailers = *decoder.Trailers();
      }
    } else if (outHead.ContentLength() >= 0) {
      size_t targetLen = static_cast<size_t>(outHead.ContentLength());
      if (targetLen > maxBodySize) {
        error = "Content-Length exceeds maxBodySize";
        return false;
      }
      while (bodyBuf.size() < targetLen) {
        bool eof = false;
        long n = stream.ReadSome(tmp,
                                 std::min(sizeof(tmp), targetLen - bodyBuf.size()),
                                 timeoutMs, error, eof);
        if (n < 0) {
          return false;
        }
        if (n == 0 || eof) {
          break;
        }
        bodyBuf.append(tmp, static_cast<size_t>(n));
      }
      if (bodyBuf.size() > targetLen) {
        bodyBuf.resize(targetLen);
      }
      rawBody = std::move(bodyBuf);
    } else {
      // Тело читается до закрытия соединения (HTTP/1.0 style).
      while (true) {
        bool eof = false;
        long n = stream.ReadSome(tmp, sizeof(tmp), timeoutMs, error, eof);
        if (n < 0) {
          return false;
        }
        if (n == 0 || eof) {
          break;
        }
        bodyBuf.append(tmp, static_cast<size_t>(n));
        if (bodyBuf.size() > maxBodySize) {
          error = "response body exceeds maxBodySize";
          return false;
        }
      }
      rawBody = std::move(bodyBuf);
    }
  }
  (void)url;
  return true;
}

}  // namespace

//-----------------------------------------------------------------------------
// Декомпрессия gzip / deflate
//-----------------------------------------------------------------------------

bool DecompressContent(std::string_view input, std::string_view encoding,
                       std::string& output) {
  if (encoding.empty() || EqualsIgnoreCase(encoding, "identity")) {
    output.assign(input);
    return true;
  }

  // Пока поддерживаем одиночные gzip/deflate (и цепочки через запятую
  // обрабатываются с конца).
  if (encoding.find("gzip") == std::string_view::npos &&
      encoding.find("deflate") == std::string_view::npos) {
    output.assign(input);
    return true;
  }

#ifdef FFCPP_HAS_ZLIB
  std::string current(input);
  // Разбиваем кодировки в обратном порядке (последнее применённое кодирование
  // снимается первым).
  std::vector<std::string> encodings;
  size_t pos = 0;
  while (pos <= encoding.size()) {
    size_t comma = encoding.find(',', pos);
    std::string_view part = (comma == std::string_view::npos)
                                ? encoding.substr(pos)
                                : encoding.substr(pos, comma - pos);
    part = TrimHttpWhitespace(part);
    if (!part.empty()) {
      encodings.emplace_back(ToLowerAscii(part));
    }
    if (comma == std::string_view::npos) break;
    pos = comma + 1;
  }

  for (auto it = encodings.rbegin(); it != encodings.rend(); ++it) {
    const std::string& enc = *it;
    int windowBits = 0;
    if (enc == "gzip" || enc == "x-gzip") {
      windowBits = 16 + MAX_WBITS;
    } else if (enc == "deflate") {
      windowBits = MAX_WBITS;
    } else {
      return false;
    }

    z_stream zs{};
    if (inflateInit2(&zs, windowBits) != Z_OK) {
      return false;
    }
    auto cleanup = [&]() { inflateEnd(&zs); };

    zs.next_in = reinterpret_cast<Bytef*>(current.data());
    zs.avail_in = static_cast<uInt>(current.size());

    std::string decoded;
    std::vector<unsigned char> chunk(16384);
    int ret = Z_OK;

    while (ret != Z_STREAM_END) {
      zs.next_out = chunk.data();
      zs.avail_out = static_cast<uInt>(chunk.size());
      ret = inflate(&zs, Z_NO_FLUSH);
      if (ret != Z_OK && ret != Z_STREAM_END) {
        // Для deflate без заголовка zlib попробуем raw deflate (-MAX_WBITS).
        if (ret == Z_DATA_ERROR && enc == "deflate" &&
            decoded.empty()) {
          inflateEnd(&zs);
          zs = z_stream{};
          if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
            return false;
          }
          zs.next_in = reinterpret_cast<Bytef*>(current.data());
          zs.avail_in = static_cast<uInt>(current.size());
          zs.next_out = chunk.data();
          zs.avail_out = static_cast<uInt>(chunk.size());
          ret = inflate(&zs, Z_NO_FLUSH);
          if (ret != Z_OK && ret != Z_STREAM_END) {
            cleanup();
            return false;
          }
        } else {
          cleanup();
          return false;
        }
      }
      size_t have = chunk.size() - zs.avail_out;
      if (have > 0) {
        decoded.append(reinterpret_cast<const char*>(chunk.data()), have);
      }
      if (zs.avail_in == 0 && ret != Z_STREAM_END) {
        if (have == 0) {
          cleanup();
          return false;
        }
        // Все входные данные исчерпаны до Z_STREAM_END (обрезанный поток).
        break;
      }
    }
    cleanup();
    current = std::move(decoded);
  }

  output = std::move(current);
  return true;
#else
  (void)encoding;
  output.assign(input);
  return false;
#endif
}

//-----------------------------------------------------------------------------
// HttpClient
//-----------------------------------------------------------------------------

HttpClientResponse HttpClient::Send(const HttpClientRequest& request) const {
  HttpClientResponse resp;
  std::string currentUrl = request.url;
  std::string currentMethod = request.method;
  std::string currentBody = request.body;
  HttpHeaderArray currentHeaders = request.headers;

  int redirectCount = 0;
  while (true) {
    ParsedHttpUrl url = ParseHttpUrl(currentUrl);
    if (!url.valid) {
      resp.error = "invalid URL: " + currentUrl;
      return resp;
    }

    bool useProxy = mOptions.proxy.enabled() && !mOptions.proxy.shouldBypass(url.host);
    bool useHttpForwardProxy = useProxy && mOptions.proxy.type == ProxyType::Http && !url.isHttps;
    std::string poolKey = (url.isHttps ? "https://" : "http://") + url.host + ":" +
                          std::to_string(url.port) + "|" +
                          (useProxy ? mOptions.proxy.poolKey() : "direct");

    bool reusedFromPool = false;
    HttpResponseHead head;
    HttpHeaderArray respHeaders;
    HttpHeaderArray respTrailers;
    std::string rawBody;
    bool wasChunked = false;
    ScopedFd sock;

    // До 2 попыток: если переиспользованное из пула Keep-Alive соединение устарело,
    // автоматически переподключаемся (как nsHttpTransaction::RestartInProgress).
    bool ioSuccess = false;
    std::string lastError;
    for (int attempt = 0; attempt < 2; ++attempt) {
      reusedFromPool = false;
      sock.Reset();
      if (attempt == 0 && mOptions.enableKeepAlive && !url.isHttps && mPool) {
        int pooledFd = mPool->acquire(poolKey);
        if (pooledFd >= 0) {
          sock.Reset(pooledFd);
          reusedFromPool = true;
        }
      }

      if (!sock.Valid()) {
        std::string connectError;
        if (useProxy) {
          sock.Reset(ConnectTcpWithTimeout(mOptions.proxy.host, mOptions.proxy.port,
                                           mOptions.connectTimeoutMs, connectError));
          if (!sock.Valid()) {
            lastError = "proxy connect: " + connectError;
            break;
          }
          if (mOptions.proxy.type == ProxyType::Socks5) {
            if (!PerformSocks5Handshake(sock.Get(), url.host, url.port,
                                        mOptions.proxy, mOptions.connectTimeoutMs,
                                        connectError)) {
              lastError = connectError;
              break;
            }
          } else if (mOptions.proxy.type == ProxyType::Http && url.isHttps) {
            if (!PerformHttpConnectTunnel(sock.Get(), url.host, url.port,
                                          mOptions.proxy, mOptions.connectTimeoutMs,
                                          connectError)) {
              lastError = connectError;
              break;
            }
          }
        } else {
          sock.Reset(ConnectTcpWithTimeout(url.host, url.port,
                                           mOptions.connectTimeoutMs,
                                           connectError));
          if (!sock.Valid()) {
            lastError = connectError;
            break;
          }
        }
      }

      std::unique_ptr<IoStream> stream;
#ifdef FFCPP_HAS_OPENSSL
      std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> sslCtx(nullptr,
                                                               SSL_CTX_free);
      std::unique_ptr<SSL, decltype(&SSL_free)> ssl(nullptr, SSL_free);
#endif
      if (url.isHttps) {
#ifdef FFCPP_HAS_OPENSSL
        sslCtx.reset(SSL_CTX_new(TLS_client_method()));
        if (!sslCtx) {
          lastError = "SSL_CTX_new failed";
          break;
        }
        SSL_CTX_set_options(sslCtx.get(), SSL_OP_NO_SSLv2 | SSL_OP_NO_SSLv3);
        if (mOptions.verifyTls) {
          SSL_CTX_set_verify(sslCtx.get(), SSL_VERIFY_PEER, nullptr);
          if (SSL_CTX_set_default_verify_paths(sslCtx.get()) != 1) {
            lastError = "SSL_CTX_set_default_verify_paths failed";
            break;
          }
        } else {
          SSL_CTX_set_verify(sslCtx.get(), SSL_VERIFY_NONE, nullptr);
        }
        static const unsigned char kAlpn[] = {8, 'h', 't', 't', 'p', '/', '1',
                                              '.', '1'};
        (void)SSL_CTX_set_alpn_protos(sslCtx.get(), kAlpn, sizeof(kAlpn));

        ssl.reset(SSL_new(sslCtx.get()));
        if (!ssl) {
          lastError = "SSL_new failed";
          break;
        }
        (void)SSL_set_tlsext_host_name(ssl.get(), url.host.c_str());
        if (mOptions.verifyTls) {
          X509_VERIFY_PARAM* param = SSL_get0_param(ssl.get());
          X509_VERIFY_PARAM_set1_host(param, url.host.c_str(), url.host.size());
        }
        BIO* bio = BIO_new_socket(sock.Get(), BIO_NOCLOSE);
        if (!bio) {
          lastError = "BIO_new_socket failed";
          break;
        }
        SSL_set_bio(ssl.get(), bio, bio);
        int ret = SSL_connect(ssl.get());
        if (ret != 1) {
          lastError = "TLS handshake failed";
          break;
        }
        stream = std::make_unique<TlsSocketStream>(ssl.get());
#else
        lastError = "HTTPS not supported (compiled without OpenSSL)";
        break;
#endif
      } else {
        stream = std::make_unique<PlainSocketStream>(sock.Get());
      }

      // Формирование запроса (absolute-form для HTTP forward proxy).
      std::string wire;
      wire.reserve(512 + currentBody.size());
      wire.append(currentMethod);
      wire.push_back(' ');
      if (useHttpForwardProxy) {
        wire.append(currentUrl);
      } else {
        wire.append(url.path);
        if (!url.query.empty()) {
          wire.push_back('?');
          wire.append(url.query);
        }
      }
      wire.append(" HTTP/1.1\r\n");

      if (!currentHeaders.HasHeader(headers::Host)) {
        wire.append("Host: ");
        wire.append(url.hostPortHeader);
        wire.append("\r\n");
      }
      if (!currentHeaders.HasHeader(headers::User_Agent) &&
          !mOptions.userAgent.empty()) {
        wire.append("User-Agent: ");
        wire.append(mOptions.userAgent);
        wire.append("\r\n");
      }
      if (!currentHeaders.HasHeader(headers::Accept_Encoding)) {
        wire.append("Accept-Encoding: gzip, deflate\r\n");
      }
      if (!currentHeaders.HasHeader(headers::Content_Length) &&
          !currentHeaders.HasHeader(headers::Transfer_Encoding)) {
        if (!currentBody.empty() || currentMethod == "POST" ||
            currentMethod == "PUT" || currentMethod == "PATCH") {
          wire.append("Content-Length: ");
          wire.append(std::to_string(currentBody.size()));
          wire.append("\r\n");
        }
      }
      bool wantKeepAlive = mOptions.enableKeepAlive && !url.isHttps;
      if (!currentHeaders.HasHeader(headers::Connection)) {
        wire.append(wantKeepAlive ? "Connection: keep-alive\r\n"
                                  : "Connection: close\r\n");
      }

      std::string flatHeaders;
      currentHeaders.Flatten(flatHeaders, false, false);
      wire.append(flatHeaders);
      wire.append("\r\n");
      wire.append(currentBody);

      std::string ioError;
      if (!stream->WriteAll(wire, mOptions.ioTimeoutMs, ioError)) {
        lastError = ioError;
        if (reusedFromPool) continue;
        break;
      }

      head = HttpResponseHead{};
      respHeaders.Clear();
      respTrailers.Clear();
      rawBody.clear();
      wasChunked = false;
      if (!ReadHttpResponse(*stream, mOptions.ioTimeoutMs, url, currentMethod,
                            mOptions.maxBodySize, head, respHeaders, rawBody,
                            respTrailers, wasChunked, ioError)) {
        lastError = ioError;
        if (reusedFromPool) continue;
        break;
      }

      ioSuccess = true;
      // Возвращаем чистое HTTP/1.1 соединение обратно в пул, если сервер не просил close
      bool serverClosed = respHeaders.HasHeaderValue(headers::Connection, "close") ||
                          head.Version() == HttpVersion::V1_0 ||
                          head.Version() == HttpVersion::V0_9;
      bool framed = wasChunked || respHeaders.HasHeader(headers::Content_Length) ||
                    head.Status() == 204 || head.Status() == 304 ||
                    currentMethod == "HEAD";
      if (wantKeepAlive && !serverClosed && framed && mPool && sock.Valid()) {
        mPool->release(poolKey, sock.Release());
      }
      break;
    }

    if (!ioSuccess) {
      resp.error = lastError;
      return resp;
    }

    // Проверка на редирект.
    uint16_t status = head.Status();
    bool isRedirect = (status == 301 || status == 302 || status == 303 ||
                       status == 307 || status == 308);
    std::string location = head.Location();
    if (mOptions.followRedirects && isRedirect && !location.empty() &&
        redirectCount < mOptions.maxRedirects) {
      ++redirectCount;
      resp.wasRedirected = true;
      std::string nextUrl = ResolveRedirectUrl(currentUrl, location);
      if (status == 303) {
        currentMethod = "GET";
        currentBody.clear();
        currentHeaders.ClearHeader(headers::Content_Length);
        currentHeaders.ClearHeader(headers::Content_Type);
      } else if ((status == 301 || status == 302) &&
                 currentMethod != "GET" && currentMethod != "HEAD") {
        currentMethod = "GET";
        currentBody.clear();
        currentHeaders.ClearHeader(headers::Content_Length);
        currentHeaders.ClearHeader(headers::Content_Type);
      }
      // 307 и 308 сохраняют метод и тело без изменений.
      currentUrl = std::move(nextUrl);
      continue;
    }

    // Итоговый успешный ответ.
    resp.ok = true;
    resp.statusCode = status;
    resp.head = std::move(head);
    resp.headers = std::move(respHeaders);
    resp.trailers = std::move(respTrailers);
    resp.rawBody = std::move(rawBody);
    resp.wasChunked = wasChunked;
    resp.redirectCount = redirectCount;
    resp.finalUrl = currentUrl;

    std::string contentEncoding = resp.head.ContentEncoding();
    if (mOptions.decompressBody && !contentEncoding.empty() &&
        (currentMethod != "HEAD") && status != 204 && status != 304) {
      std::string decompressed;
      if (DecompressContent(resp.rawBody, contentEncoding, decompressed)) {
        resp.body = std::move(decompressed);
      } else {
        resp.body = resp.rawBody;
      }
    } else {
      resp.body = resp.rawBody;
    }

    return resp;
  }
}

HttpClientResponse HttpClient::Get(
    std::string_view url,
    const std::vector<std::pair<std::string, std::string>>& extraHeaders) const {
  HttpClientRequest req;
  req.method = "GET";
  req.url = std::string(url);
  for (const auto& [k, v] : extraHeaders) {
    (void)req.headers.SetHeader(
        k, v, false, HttpHeaderArray::HeaderVariety::eVarietyRequestOverride);
  }
  return Send(req);
}

HttpClientResponse HttpClient::Post(
    std::string_view url, std::string_view body, std::string_view contentType,
    const std::vector<std::pair<std::string, std::string>>& extraHeaders) const {
  HttpClientRequest req;
  req.method = "POST";
  req.url = std::string(url);
  req.body.assign(body);
  if (!contentType.empty()) {
    (void)req.headers.SetHeader(
        headers::Content_Type, contentType, false,
        HttpHeaderArray::HeaderVariety::eVarietyRequestOverride);
  }
  for (const auto& [k, v] : extraHeaders) {
    (void)req.headers.SetHeader(
        k, v, false, HttpHeaderArray::HeaderVariety::eVarietyRequestOverride);
  }
  return Send(req);
}

//-----------------------------------------------------------------------------
// LocalHttpServer
//-----------------------------------------------------------------------------

LocalHttpServer::LocalHttpServer() = default;

LocalHttpServer::~LocalHttpServer() { Stop(); }

void LocalHttpServer::RegisterRoute(std::string method, std::string path,
                                    RouteHandler handler) {
  std::lock_guard<std::mutex> lock(mRoutesMutex);
  mRoutes[RouteKey{std::move(method), std::move(path)}] = std::move(handler);
}

bool LocalHttpServer::Start(uint16_t port) {
  if (mRunning.load(std::memory_order_acquire)) {
    return true;
  }
  if (::pipe(mWakePipe) != 0) {
    return false;
  }
  int flags0 = ::fcntl(mWakePipe[0], F_GETFL, 0);
  if (flags0 >= 0) ::fcntl(mWakePipe[0], F_SETFL, flags0 | O_NONBLOCK);
  int flags1 = ::fcntl(mWakePipe[1], F_GETFL, 0);
  if (flags1 >= 0) ::fcntl(mWakePipe[1], F_SETFL, flags1 | O_NONBLOCK);

  mListenFd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (mListenFd < 0) {
    Stop();
    return false;
  }
  (void)::fcntl(mListenFd, F_SETFD, FD_CLOEXEC);

  int one = 1;
  (void)::setsockopt(mListenFd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

  struct sockaddr_in addr {};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(port);

  if (::bind(mListenFd, reinterpret_cast<struct sockaddr*>(&addr),
             sizeof(addr)) != 0) {
    Stop();
    return false;
  }
  if (::listen(mListenFd, 64) != 0) {
    Stop();
    return false;
  }

  socklen_t len = sizeof(addr);
  if (::getsockname(mListenFd, reinterpret_cast<struct sockaddr*>(&addr),
                    &len) != 0) {
    Stop();
    return false;
  }
  mPort = ntohs(addr.sin_port);

  mRunning.store(true, std::memory_order_release);
  mAcceptThread = std::thread(&LocalHttpServer::AcceptLoop, this);
  return true;
}

void LocalHttpServer::Stop() {
  bool wasRunning = mRunning.exchange(false, std::memory_order_acq_rel);
  if (mWakePipe[1] >= 0) {
    const char b = 'x';
    ssize_t ignored = ::write(mWakePipe[1], &b, 1);
    (void)ignored;
  }
  if (mAcceptThread.joinable()) {
    mAcceptThread.join();
  }
  {
    std::vector<std::thread> workers;
    {
      std::lock_guard<std::mutex> lock(mWorkersMutex);
      workers.swap(mWorkers);
    }
    for (auto& t : workers) {
      if (t.joinable()) {
        t.join();
      }
    }
  }
  if (mListenFd >= 0) {
    ::close(mListenFd);
    mListenFd = -1;
  }
  if (mWakePipe[0] >= 0) {
    ::close(mWakePipe[0]);
    mWakePipe[0] = -1;
  }
  if (mWakePipe[1] >= 0) {
    ::close(mWakePipe[1]);
    mWakePipe[1] = -1;
  }
  (void)wasRunning;
  mPort = 0;
}

void LocalHttpServer::AcceptLoop() {
  while (mRunning.load(std::memory_order_acquire)) {
    struct pollfd pfds[2];
    pfds[0].fd = mListenFd;
    pfds[0].events = POLLIN;
    pfds[0].revents = 0;
    pfds[1].fd = mWakePipe[0];
    pfds[1].events = POLLIN;
    pfds[1].revents = 0;

    int r = ::poll(pfds, 2, 500);
    if (r < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (!mRunning.load(std::memory_order_acquire)) {
      break;
    }
    if (pfds[1].revents & POLLIN) {
      break;
    }
    if (pfds[0].revents & POLLIN) {
      int clientFd = ::accept(mListenFd, nullptr, nullptr);
      if (clientFd < 0) {
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
          continue;
        }
        break;
      }
      (void)::fcntl(clientFd, F_SETFD, FD_CLOEXEC);
      mAcceptedConnections.fetch_add(1, std::memory_order_acq_rel);
      std::lock_guard<std::mutex> lock(mWorkersMutex);
      mWorkers.emplace_back(&LocalHttpServer::HandleConnection, this, clientFd);
    }
  }
}

bool LocalHttpServer::ReadRequest(int clientFd, std::atomic<bool>& running,
                                  HttpServerRequest& req) {
  std::string buffer;
  char tmp[4096];
  size_t headerEnd = std::string::npos;
  const size_t kMaxHeaderBytes = 64 * 1024;

  while (true) {
    if (!running.load(std::memory_order_acquire)) {
      return false;
    }
    headerEnd = buffer.find("\r\n\r\n");
    if (headerEnd != std::string::npos) {
      break;
    }
    if (buffer.size() > kMaxHeaderBytes) {
      return false;
    }
    struct pollfd pfd;
    pfd.fd = clientFd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int pr = ::poll(&pfd, 1, 2000);
    if (pr <= 0) {
      if (pr < 0 && errno == EINTR) continue;
      return false;
    }
    ssize_t n = ::recv(clientFd, tmp, sizeof(tmp), 0);
    if (n <= 0) {
      return false;
    }
    buffer.append(tmp, static_cast<size_t>(n));
  }

  std::string_view headPart(buffer.data(), headerEnd);
  size_t crlf = headPart.find("\r\n");
  if (crlf == std::string_view::npos) {
    return false;
  }
  std::string_view reqLine = headPart.substr(0, crlf);
  size_t sp1 = reqLine.find(' ');
  if (sp1 == std::string_view::npos) {
    return false;
  }
  size_t sp2 = reqLine.find(' ', sp1 + 1);
  if (sp2 == std::string_view::npos) {
    return false;
  }
  req.method.assign(reqLine.substr(0, sp1));
  req.target.assign(reqLine.substr(sp1 + 1, sp2 - sp1 - 1));

  size_t q = req.target.find('?');
  if (q == std::string::npos) {
    req.path = req.target;
  } else {
    req.path = req.target.substr(0, q);
    req.query = req.target.substr(q + 1);
  }

  // Заголовки.
  size_t pos = crlf + 2;
  while (pos < headPart.size()) {
    size_t next = headPart.find("\r\n", pos);
    std::string_view line = (next == std::string_view::npos)
                                ? headPart.substr(pos)
                                : headPart.substr(pos, next - pos);
    HeaderAtom atom;
    std::string origName;
    std::string val;
    if (HttpHeaderArray::ParseHeaderLine(line, &atom, &origName, &val)) {
      (void)req.headers.SetHeaderFromNet(atom, origName, val, false);
    }
    if (next == std::string_view::npos) break;
    pos = next + 2;
  }

  // Тело запроса.
  std::string bodyBuf(buffer.substr(headerEnd + 4));
  if (req.headers.HasHeaderValue(headers::Transfer_Encoding, "chunked")) {
    ChunkedDecoder dec(ChunkedDecoder::Connection::Direct, true);
    if (!Succeeded(dec.Feed(bodyBuf, req.body))) {
      return false;
    }
    while (!dec.ReachedEOF()) {
      ssize_t n = ::recv(clientFd, tmp, sizeof(tmp), 0);
      if (n <= 0) return false;
      if (!Succeeded(dec.Feed(std::string_view(tmp, static_cast<size_t>(n)),
                              req.body))) {
        return false;
      }
    }
  } else {
    std::string clStr;
    if (Succeeded(req.headers.GetHeader(headers::Content_Length, clStr))) {
      uint64_t target = 0;
      for (unsigned char c : clStr) {
        if (c < '0' || c > '9') return false;
        target = target * 10 + (c - '0');
        if (target > 16 * 1024 * 1024) return false;
      }
      while (bodyBuf.size() < target) {
        ssize_t n = ::recv(clientFd, tmp,
                           std::min(sizeof(tmp), static_cast<size_t>(target - bodyBuf.size())), 0);
        if (n <= 0) break;
        bodyBuf.append(tmp, static_cast<size_t>(n));
      }
      if (bodyBuf.size() > target) {
        bodyBuf.resize(static_cast<size_t>(target));
      }
    }
    req.body = std::move(bodyBuf);
  }
  return true;
}

bool LocalHttpServer::WriteAll(int fd, std::string_view data) {
  size_t offset = 0;
  while (offset < data.size()) {
    ssize_t n = ::send(fd, data.data() + offset, data.size() - offset,
                       MSG_NOSIGNAL);
    if (n > 0) {
      offset += static_cast<size_t>(n);
    } else if (n < 0 && errno == EINTR) {
      continue;
    } else {
      return false;
    }
  }
  return true;
}

HttpServerResponse LocalHttpServer::Dispatch(
    const HttpServerRequest& req) const {
  std::lock_guard<std::mutex> lock(mRoutesMutex);
  auto exact = mRoutes.find(RouteKey{req.method, req.path});
  if (exact != mRoutes.end() && exact->second) {
    return exact->second(req);
  }
  auto anyMethod = mRoutes.find(RouteKey{"*", req.path});
  if (anyMethod != mRoutes.end() && anyMethod->second) {
    return anyMethod->second(req);
  }
  auto fallback = mRoutes.find(RouteKey{"*", "*"});
  if (fallback != mRoutes.end() && fallback->second) {
    return fallback->second(req);
  }
  HttpServerResponse notFound;
  notFound.statusCode = 404;
  notFound.statusText = "Not Found";
  notFound.body = "Not Found";
  (void)notFound.headers.SetHeader(
      "Content-Type", "text/plain; charset=utf-8", false,
      HttpHeaderArray::HeaderVariety::eVarietyResponse);
  return notFound;
}

void LocalHttpServer::HandleConnection(int clientFd) {
  ScopedFd sock(clientFd);
  while (mRunning.load(std::memory_order_acquire)) {
    HttpServerRequest req;
    if (!ReadRequest(sock.Get(), mRunning, req)) {
      return;
    }
    HttpServerResponse resp = Dispatch(req);

    std::string wire;
    wire.append("HTTP/1.1 ");
    wire.append(std::to_string(resp.statusCode));
    wire.push_back(' ');
    wire.append(resp.statusText);
    wire.append("\r\n");

    bool hasBody = (req.method != "HEAD") && (resp.statusCode != 204) &&
                   (resp.statusCode != 304);
    if (hasBody) {
      if (resp.chunked) {
        (void)resp.headers.SetHeader(
            headers::Transfer_Encoding, "chunked", false,
            HttpHeaderArray::HeaderVariety::eVarietyResponse);
      } else if (!resp.headers.HasHeader(headers::Content_Length)) {
        (void)resp.headers.SetHeader(
            headers::Content_Length, std::to_string(resp.body.size()), false,
            HttpHeaderArray::HeaderVariety::eVarietyResponse);
      }
    } else if (!resp.headers.HasHeader(headers::Content_Length)) {
      (void)resp.headers.SetHeader(
          headers::Content_Length, "0", false,
          HttpHeaderArray::HeaderVariety::eVarietyResponse);
    }

    bool clientClose = req.headers.HasHeaderValue(headers::Connection, "close");
    bool doClose = resp.closeConnection || clientClose;
    if (!resp.headers.HasHeader(headers::Connection)) {
      (void)resp.headers.SetHeader(
          headers::Connection, doClose ? "close" : "keep-alive", false,
          HttpHeaderArray::HeaderVariety::eVarietyResponse);
    }

    std::string flat;
    resp.headers.Flatten(flat, false, false);
    wire.append(flat);
    wire.append("\r\n");

    if (hasBody) {
      if (resp.chunked) {
        size_t offset = 0;
        if (!resp.chunkSizes.empty()) {
          for (size_t sz : resp.chunkSizes) {
            if (offset >= resp.body.size()) break;
            size_t n = std::min(sz, resp.body.size() - offset);
            if (n == 0) continue;
            wire.append(std::to_string(n));
            wire.append("\r\n");
            wire.append(resp.body.substr(offset, n));
            wire.append("\r\n");
            offset += n;
          }
        }
        if (offset < resp.body.size()) {
          std::string_view rem = std::string_view(resp.body).substr(offset);
          wire.append(std::to_string(rem.size()));
          wire.append("\r\n");
          wire.append(rem);
          wire.append("\r\n");
        }
        wire.append("0\r\n\r\n");
      } else {
        wire.append(resp.body);
      }
    }

    if (!WriteAll(sock.Get(), wire) || doClose) {
      return;
    }
  }
}

}  // namespace network::http
