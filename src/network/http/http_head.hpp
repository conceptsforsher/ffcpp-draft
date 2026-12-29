/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "network/http/http_header_array.hpp"

namespace network::http {

// Версия HTTP (точный порядок Gecko nsHttpVersion: сравнение >= V1_1 работает).
enum class HttpVersion : uint8_t {
  V0_9 = 0,
  V1_0 = 1,
  V1_1 = 2,
  V2_0 = 3,
  V3_0 = 4,
};

//-----------------------------------------------------------------------------
// HttpRequestHead — трансляция nsHttpRequestHead из
// netwerk/protocol/http/nsHttpRequestHead.{h,cpp}
//-----------------------------------------------------------------------------
class HttpRequestHead {
 public:
  enum ParsedMethodType : uint8_t {
    kMethod_Custom,
    kMethod_Get,
    kMethod_Post,
    kMethod_Patch,
    kMethod_Options,
    kMethod_Connect,
    kMethod_Head,
    kMethod_Put,
    kMethod_Trace,
  };

  HttpRequestHead() = default;
  HttpRequestHead(const HttpRequestHead& other);
  HttpRequestHead(HttpRequestHead&& other) noexcept;
  ~HttpRequestHead() = default;

  HttpRequestHead& operator=(const HttpRequestHead& other);
  HttpRequestHead& operator=(HttpRequestHead&& other) noexcept;

  void SetHeaders(const HttpHeaderArray& headers);
  const HttpHeaderArray& Headers() const { return mHeaders; }

  void SetMethod(std::string_view method);
  void SetVersion(HttpVersion version);
  void SetRequestURI(std::string_view s);
  void SetPath(std::string_view s);
  void SetHTTPS(bool val);
  bool IsHTTPS() const;
  void SetOrigin(std::string_view scheme, std::string_view host, int32_t port);
  std::string Origin() const;

  size_t HeaderCount() const;
  std::string Method() const;
  HttpVersion Version() const;
  std::string RequestURI() const;
  std::string Path() const;

  [[nodiscard]] HttpStatus VisitHeaders(
      const HttpHeaderArray::VisitorCallback& callback,
      HttpHeaderArray::VisitorFilter filter =
          HttpHeaderArray::VisitorFilter::eFilterAll) const;

  [[nodiscard]] HttpStatus SetHeader(std::string_view h, std::string_view v,
                                     bool merge = false);
  [[nodiscard]] HttpStatus SetHeader(std::string_view h, std::string_view v,
                                     bool merge,
                                     HttpHeaderArray::HeaderVariety variety);
  [[nodiscard]] HttpStatus SetHeader(const HeaderAtom& h, std::string_view v,
                                     bool merge = false);
  [[nodiscard]] HttpStatus SetHeader(const HeaderAtom& h, std::string_view v,
                                     bool merge,
                                     HttpHeaderArray::HeaderVariety variety);
  [[nodiscard]] HttpStatus SetEmptyHeader(std::string_view h);
  [[nodiscard]] HttpStatus GetHeader(const HeaderAtom& h,
                                     std::string& v) const;
  void ClearHeader(const HeaderAtom& h);
  void ClearHeaders();

  bool HasHeader(const HeaderAtom& h) const;
  bool HasHeaderValue(const HeaderAtom& h, std::string_view v) const;

  // Сериализация в проводной HTTP/1.1 формат (строка запроса + заголовки + CRLF).
  // Как и nsHttp.nsHttpRequestHead::Flatten, не добавляет финальный CRLF пустой
  // строки (это делает вызывающая сторона для запроса или отдельный вызов
  // FlattenWithBodySeparator).
  void Flatten(std::string& buf, bool pruneProxyHeaders = false) const;

  // То же самое, но с добавлением завершающего пустого CRLF.
  void FlattenComplete(std::string& buf, bool pruneProxyHeaders = false) const;

  [[nodiscard]] HttpStatus SetHeaderOnce(const HeaderAtom& h,
                                         std::string_view v,
                                         bool merge = false);

  bool IsSafeMethod() const;

  static ParsedMethodType ParseMethod(std::string_view rawMethod);
  ParsedMethodType ParsedMethod() const;
  bool EqualsMethod(ParsedMethodType type) const;
  bool IsGet() const { return EqualsMethod(kMethod_Get); }
  bool IsPost() const { return EqualsMethod(kMethod_Post); }
  bool IsPatch() const { return EqualsMethod(kMethod_Patch); }
  bool IsOptions() const { return EqualsMethod(kMethod_Options); }
  bool IsConnect() const { return EqualsMethod(kMethod_Connect); }
  bool IsHead() const { return EqualsMethod(kMethod_Head); }
  bool IsPut() const { return EqualsMethod(kMethod_Put); }
  bool IsTrace() const { return EqualsMethod(kMethod_Trace); }

  // Разбор набора заголовков в формате "Name: Value\r\n..." (аналог
  // ParseHeaderSet).
  void ParseHeaderSet(std::string_view buffer);

 private:
  HttpHeaderArray mHeaders;
  std::string mMethod{"GET"};
  HttpVersion mVersion{HttpVersion::V1_1};
  std::string mRequestURI;
  std::string mPath;
  std::string mOrigin;
  ParsedMethodType mParsedMethod{kMethod_Get};
  bool mHTTPS{false};
};

//-----------------------------------------------------------------------------
// HttpResponseHead — трансляция nsHttpResponseHead из
// netwerk/protocol/http/nsHttpResponseHead.{h,cpp}
//-----------------------------------------------------------------------------
class HttpResponseHead {
 public:
  HttpResponseHead() = default;
  HttpResponseHead(const HttpResponseHead& other);
  HttpResponseHead(HttpResponseHead&& other) noexcept;
  ~HttpResponseHead() = default;

  HttpResponseHead& operator=(const HttpResponseHead& other);
  HttpResponseHead& operator=(HttpResponseHead&& other) noexcept;

  HttpVersion Version() const;
  uint16_t Status() const;
  std::string StatusText() const;
  int64_t ContentLength() const;
  std::string ContentType() const;
  std::string Charset() const;
  std::string ContentEncoding() const;
  std::string Location() const;
  bool IsChunked() const;

  bool Public() const;
  bool Private() const;
  bool NoStore() const;
  bool NoCache() const;
  bool Immutable() const;
  bool MustValidate() const;
  bool MustValidateIfExpired() const;
  bool StaleWhileRevalidate(uint32_t now, uint32_t expiration) const;
  bool IsResumable() const;
  bool ExpiresInPast() const;
  std::optional<uint32_t> MaxAge() const;
  bool HasKeepAlive() const;

  [[nodiscard]] HttpStatus SetHeader(std::string_view h, std::string_view v,
                                     bool merge = false);
  [[nodiscard]] HttpStatus SetHeaderOverride(const HeaderAtom& h,
                                             std::string_view v);
  [[nodiscard]] HttpStatus SetHeader(const HeaderAtom& h, std::string_view v,
                                     bool merge = false);
  [[nodiscard]] HttpStatus GetHeader(const HeaderAtom& h,
                                     std::string& v) const;
  void ClearHeader(const HeaderAtom& h);
  void ClearHeaders();
  bool HasHeaderValue(const HeaderAtom& h, std::string_view v) const;
  bool HasHeader(const HeaderAtom& h) const;

  void SetContentType(std::string_view s);
  void SetContentCharset(std::string_view s);
  void SetContentLength(int64_t len);

  // Сериализация статусной строки и заголовков в проводной HTTP/1.1 формат.
  void Flatten(std::string& buf, bool pruneTransients = false) const;
  void FlattenNetworkOriginalHeaders(std::string& buf) const;

  // Разбор статусной строки, отдельной строки заголовка или всего блока
  // заголовков (инкрементально).
  [[nodiscard]] HttpStatus ParseStatusLine(std::string_view line);
  [[nodiscard]] HttpStatus ParseHeaderLine(std::string_view line);
  [[nodiscard]] HttpStatus ParseHeaderBlock(std::string_view raw);

  bool HeadersComplete() const noexcept { return mHeadersComplete; }

  void Reset();

  bool operator==(const HttpResponseHead& other) const;

  [[nodiscard]] HttpStatus VisitHeaders(
      const HttpHeaderArray::VisitorCallback& callback,
      HttpHeaderArray::VisitorFilter filter =
          HttpHeaderArray::VisitorFilter::eFilterAll) const;
  [[nodiscard]] HttpStatus GetOriginalHeader(
      const HeaderAtom& header,
      const HttpHeaderArray::VisitorCallback& callback) const;

  bool HasContentType() const;
  bool HasContentCharset() const;
  bool GetContentTypeOptionsHeader(std::string& output) const;

 private:
  [[nodiscard]] HttpStatus SetHeaderLocked(const HeaderAtom& atom,
                                           std::string_view h,
                                           std::string_view v, bool merge);
  void AssignDefaultStatusText();
  void ParseVersion(std::string_view str);
  void ParseCacheControl(std::string_view val);
  void ParsePragma(std::string_view val);
  [[nodiscard]] HttpStatus ParseResponseContentLength(
      std::string_view headerStr);
  void ParseContentTypeValue(const HeaderAtom& atom,
                             std::string_view contentTypeValue);

  void UpdateKeepAliveCache() noexcept;

  void ClearCacheFlags() noexcept;

  HttpHeaderArray mHeaders;
  HttpVersion mVersion{HttpVersion::V1_1};
  uint16_t mStatus{200};
  std::string mStatusText;
  int64_t mContentLength{-1};
  std::string mContentTypeBuffer;
  std::string mContentType;
  std::string mContentCharset;
  bool mHasCacheControl{false};
  bool mCacheControlPublic{false};
  bool mCacheControlPrivate{false};
  bool mCacheControlNoStore{false};
  bool mCacheControlNoCache{false};
  bool mCacheControlImmutable{false};
  bool mCacheControlStaleWhileRevalidateSet{false};
  uint32_t mCacheControlStaleWhileRevalidate{0};
  bool mCacheControlMaxAgeSet{false};
  uint32_t mCacheControlMaxAge{0};
  bool mPragmaNoCache{false};
  bool mHeadersComplete{false};

  // Внутреннее состояние инкрементального разбора ParseHeaderBlock.
  std::string mParseBuffer;
  bool mStatusLineParsed{false};
  std::string mPendingHeaderLine;

  mutable std::recursive_mutex mRecursiveMutex;
};

}  // namespace network::http
