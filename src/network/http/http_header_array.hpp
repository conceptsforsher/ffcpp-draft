/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace network::http {

// Статус операций HTTP-модуля (аналог nsresult для синхронных функций).
enum class HttpStatus : int32_t {
  Ok = 0,
  Error = -1,
  NotAvailable = -2,
  CorruptedContent = -3,
  IllegalValue = -4,
};

inline bool Succeeded(HttpStatus s) noexcept {
  return static_cast<int32_t>(s) >= 0;
}

// Проверка, является ли строка допустимым RFC 9110 HTTP token (поле field-name).
bool IsValidToken(std::string_view s) noexcept;

// Проверка, является ли строка допустимым значением заголовка без CR/LF/NUL
// (защита от CRLF-инъекций и расщепления ответа).
bool IsValidHeaderValue(std::string_view s) noexcept;

// Регистронезависимое сравнение ASCII.
bool EqualsIgnoreCase(std::string_view a, std::string_view b) noexcept;

// Регистронезависимая нормализация ASCII в нижний регистр.
std::string ToLowerAscii(std::string_view s);

// Аналог nsHttpAtom: интернированное имя заголовка с
// регистронезависимым сравнением (как в StringTable Gecko).
class HeaderAtom {
 public:
  HeaderAtom() = default;
  explicit HeaderAtom(const char* name) : mName(name ? name : "") {}
  explicit HeaderAtom(std::string_view name) : mName(name) {}
  explicit HeaderAtom(std::string name) : mName(std::move(name)) {}

  const char* c_str() const noexcept { return mName.c_str(); }
  std::string_view val() const noexcept { return mName; }
  const std::string& str() const noexcept { return mName; }
  bool IsEmpty() const noexcept { return mName.empty(); }

  friend bool operator==(const HeaderAtom& a, const HeaderAtom& b) noexcept {
    return EqualsIgnoreCase(a.mName, b.mName);
  }
  friend bool operator!=(const HeaderAtom& a, const HeaderAtom& b) noexcept {
    return !(a == b);
  }

 private:
  std::string mName;
};

namespace headers {

// Стандартные заголовки из nsHttp.h / nsHttp.cpp с каноническим регистром.
inline const HeaderAtom Content_Type{"Content-Type"};
inline const HeaderAtom Content_Disposition{"Content-Disposition"};
inline const HeaderAtom Content_Length{"Content-Length"};
inline const HeaderAtom Content_Encoding{"Content-Encoding"};
inline const HeaderAtom Content_Language{"Content-Language"};
inline const HeaderAtom Content_Location{"Content-Location"};
inline const HeaderAtom Content_MD5{"Content-MD5"};
inline const HeaderAtom Content_Range{"Content-Range"};
inline const HeaderAtom User_Agent{"User-Agent"};
inline const HeaderAtom Referer{"Referer"};
inline const HeaderAtom Host{"Host"};
inline const HeaderAtom Authorization{"Authorization"};
inline const HeaderAtom Proxy_Authorization{"Proxy-Authorization"};
inline const HeaderAtom If_Modified_Since{"If-Modified-Since"};
inline const HeaderAtom If_Unmodified_Since{"If-Unmodified-Since"};
inline const HeaderAtom From{"From"};
inline const HeaderAtom Location{"Location"};
inline const HeaderAtom Max_Forwards{"Max-Forwards"};
inline const HeaderAtom GlobalPrivacyControl{"Sec-GPC"};
inline const HeaderAtom Strict_Transport_Security{
    "Strict-Transport-Security"};
inline const HeaderAtom X_Frame_Options{"X-Frame-Options"};
inline const HeaderAtom Set_Cookie{"Set-Cookie"};
inline const HeaderAtom WWW_Authenticate{"WWW-Authenticate"};
inline const HeaderAtom Proxy_Authenticate{"Proxy-Authenticate"};
inline const HeaderAtom Proxy_Connection{"Proxy-Connection"};
inline const HeaderAtom Connection{"Connection"};
inline const HeaderAtom Keep_Alive{"Keep-Alive"};
inline const HeaderAtom Trailer{"Trailer"};
inline const HeaderAtom Transfer_Encoding{"Transfer-Encoding"};
inline const HeaderAtom Upgrade{"Upgrade"};
inline const HeaderAtom Server_Timing{"Server-Timing"};
inline const HeaderAtom Cache_Control{"Cache-Control"};
inline const HeaderAtom Pragma{"Pragma"};
inline const HeaderAtom Date{"Date"};
inline const HeaderAtom Expires{"Expires"};
inline const HeaderAtom Age{"Age"};
inline const HeaderAtom Last_Modified{"Last-Modified"};
inline const HeaderAtom ETag{"ETag"};
inline const HeaderAtom Accept_Ranges{"Accept-Ranges"};
inline const HeaderAtom Accept_Encoding{"Accept-Encoding"};
inline const HeaderAtom TE{"TE"};
inline const HeaderAtom X_Content_Type_Options{"X-Content-Type-Options"};
inline const HeaderAtom Cookie{"Cookie"};
inline const HeaderAtom Sec_WebSocket_Key{"Sec-WebSocket-Key"};
inline const HeaderAtom Sec_WebSocket_Accept{"Sec-WebSocket-Accept"};
inline const HeaderAtom Sec_WebSocket_Protocol{"Sec-WebSocket-Protocol"};
inline const HeaderAtom Sec_WebSocket_Version{"Sec-WebSocket-Version"};
inline const HeaderAtom Sec_WebSocket_Extensions{
    "Sec-WebSocket-Extensions"};

}  // namespace headers

// Поиск токена token в списке, разделённом символами ',', ' ', '\t', '\r', '\n'
// (точный аналог nsHttp::FindToken).
bool FindToken(std::string_view value, std::string_view token);

// Обрезка пробельных символов HTTP (SP, HTAB).
std::string_view TrimHttpWhitespace(std::string_view s) noexcept;

// Аналог nsHttpHeaderArray из netwerk/protocol/http/nsHttpHeaderArray.{h,cpp}.
class HttpHeaderArray {
 public:
  // Разновидность заголовка (оригинальный сетевой, ответа или запроса).
  enum class HeaderVariety : uint8_t {
    eVarietyUnknown,
    eVarietyRequestOverride,
    eVarietyRequestDefault,
    eVarietyRequestEnforceDefault,
    eVarietyResponseNetOriginalAndResponse,
    eVarietyResponseNetOriginal,
    eVarietyResponse,
    eVarietyResponseOverride,
  };

  enum class VisitorFilter : uint8_t {
    eFilterAll,
    eFilterSkipDefault,
    eFilterResponse,
    eFilterResponseOriginal,
  };

  using VisitorCallback =
      std::function<HttpStatus(std::string_view aHeader,
                               std::string_view aValue)>;

  struct Entry {
    HeaderAtom header;
    std::string headerNameOriginal;
    std::string value;
    HeaderVariety variety = HeaderVariety::eVarietyUnknown;

    bool operator==(const Entry& aOther) const {
      return header == aOther.header && value == aOther.value;
    }
  };

  HttpHeaderArray() = default;

  // Установка заголовка по имени. Проверяет корректность имени (token) и
  // значения (отсутствие CR/LF/NUL).
  [[nodiscard]] HttpStatus SetHeader(std::string_view headerName,
                                     std::string_view value, bool merge,
                                     HeaderVariety variety);

  [[nodiscard]] HttpStatus SetHeader(const HeaderAtom& header,
                                     std::string_view value, bool merge,
                                     HeaderVariety variety);

  [[nodiscard]] HttpStatus SetHeader(const HeaderAtom& header,
                                     std::string_view headerName,
                                     std::string_view value, bool merge,
                                     HeaderVariety variety);

  // Установка пустого заголовка (например, X-Frame-Options или пустой ответ).
  [[nodiscard]] HttpStatus SetEmptyHeader(std::string_view headerName,
                                          HeaderVariety variety);

  // Приём заголовка из сети с точными правилами Gecko:
  //  - неперечислимые (singleton) перезаписываются / проверяются на дубли
  //  - перечислимые объединяются через ", " (кроме Set-Cookie,
  //    WWW-Authenticate, Proxy-Authenticate — через '\n')
  //  - для ответа сохраняется также оригинальная сетевая запись.
  [[nodiscard]] HttpStatus SetHeaderFromNet(const HeaderAtom& header,
                                            std::string_view headerNameOriginal,
                                            std::string_view value,
                                            bool response);

  [[nodiscard]] HttpStatus SetResponseHeaderFromCache(
      const HeaderAtom& header, std::string_view headerNameOriginal,
      std::string_view value, HeaderVariety variety);

  [[nodiscard]] HttpStatus GetHeader(const HeaderAtom& header,
                                     std::string& result) const;

  [[nodiscard]] HttpStatus GetOriginalHeader(
      const HeaderAtom& header, const VisitorCallback& callback) const;

  void ClearHeader(const HeaderAtom& header);

  // Поиск токена в значении заголовка.
  bool FindHeaderValue(const HeaderAtom& header, std::string_view value) const;
  bool HasHeaderValue(const HeaderAtom& header, std::string_view value) const;
  bool HasHeader(const HeaderAtom& header) const;

  // Возвращает значение или пустую строку, если заголовок отсутствует.
  std::string_view PeekHeader(const HeaderAtom& header) const;
  // Возвращает optional-значение (различает отсутствие и пустое значение).
  std::optional<std::string_view> FindHeader(const HeaderAtom& header) const;

  [[nodiscard]] HttpStatus VisitHeaders(VisitorFilter filter,
                                        const VisitorCallback& callback) const;

  // Разбор одной строки заголовка "Name: value" по правилам RFC 2616/9110.
  static bool ParseHeaderLine(std::string_view line,
                              HeaderAtom* hdr = nullptr,
                              std::string* headerNameOriginal = nullptr,
                              std::string* value = nullptr);

  // Сериализация в проводной формат HTTP/1.1 (каждая строка завершается CRLF).
  void Flatten(std::string& buf, bool pruneProxyHeaders,
               bool pruneTransients) const;

  void FlattenOriginalHeader(std::string& buf) const;

  size_t Count() const noexcept { return mHeaders.size(); }
  bool Empty() const noexcept { return mHeaders.empty(); }
  const Entry& At(size_t i) const { return mHeaders[i]; }
  const std::vector<Entry>& Entries() const noexcept { return mHeaders; }
  void Clear() noexcept { mHeaders.clear(); }

  bool operator==(const HttpHeaderArray& aOther) const {
    return mHeaders == aOther.mHeaders;
  }

  static bool IsSingletonHeader(const HeaderAtom& header);
  static bool IsIgnoreMultipleHeader(const HeaderAtom& header);
  static bool IsSuspectDuplicateHeader(const HeaderAtom& header);

 private:
  ptrdiff_t LookupEntry(const HeaderAtom& header, Entry** outEntry);
  ptrdiff_t LookupEntry(const HeaderAtom& header, const Entry** outEntry) const;

  [[nodiscard]] HttpStatus MergeHeader(const HeaderAtom& header, Entry* entry,
                                       std::string_view value,
                                       HeaderVariety variety);

  [[nodiscard]] HttpStatus SetHeaderInternal(const HeaderAtom& header,
                                             std::string_view headerName,
                                             std::string_view value,
                                             HeaderVariety variety);

  static void RemoveDuplicateHeaderValues(std::string_view headerValue,
                                          std::string& result);

  std::vector<Entry> mHeaders;
};

}  // namespace network::http
