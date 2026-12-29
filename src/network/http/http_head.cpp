/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Трансляция netwerk/protocol/http/nsHttpRequestHead.{h,cpp}
// и netwerk/protocol/http/nsHttpResponseHead.{h,cpp} на C++20.

#include "network/http/http_head.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace network::http {

namespace {

bool IsAsciiWhitespace(unsigned char c) noexcept {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool IsHttpWhitespace(unsigned char c) noexcept {
  return c == ' ' || c == '\t';
}

// Разбор десятичного целого без знака с проверкой переполнения int64_t.
bool ParseInt64Decimal(std::string_view s, int64_t& out) noexcept {
  if (s.empty()) {
    return false;
  }
  uint64_t acc = 0;
  for (unsigned char c : s) {
    if (c < '0' || c > '9') {
      return false;
    }
    uint64_t digit = static_cast<uint64_t>(c - '0');
    if (acc > (static_cast<uint64_t>(INT64_MAX) - digit) / 10) {
      return false;
    }
    acc = acc * 10 + digit;
  }
  out = static_cast<int64_t>(acc);
  return true;
}

const char* DefaultStatusText(uint16_t code) noexcept {
  switch (code) {
    case 100: return "Continue";
    case 101: return "Switching Protocols";
    case 200: return "OK";
    case 201: return "Created";
    case 202: return "Accepted";
    case 203: return "Non-Authoritative Information";
    case 204: return "No Content";
    case 206: return "Partial Content";
    case 300: return "Multiple Choices";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 303: return "See Other";
    case 304: return "Not Modified";
    case 307: return "Temporary Redirect";
    case 308: return "Permanent Redirect";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 410: return "Gone";
    case 413: return "Payload Too Large";
    case 414: return "URI Too Long";
    case 416: return "Range Not Satisfiable";
    case 425: return "Too Early";
    case 429: return "Too Many Requests";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    case 504: return "Gateway Timeout";
    default: return "";
  }
}

// Гражданская дата -> дни от 1970-01-01 (алгоритм Howard Hinnant).
int64_t DaysFromCivil(int y, unsigned m, unsigned d) noexcept {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097LL + static_cast<int64_t>(doe) - 719468LL;
}

int MonthFromName(std::string_view mon) noexcept {
  if (mon.size() != 3) return 0;
  auto eq = [&](const char* m) {
    for (size_t i = 0; i < 3; ++i) {
      char a = static_cast<char>(
          std::tolower(static_cast<unsigned char>(mon[i])));
      if (a != m[i]) return false;
    }
    return true;
  };
  if (eq("jan")) return 1;
  if (eq("feb")) return 2;
  if (eq("mar")) return 3;
  if (eq("apr")) return 4;
  if (eq("may")) return 5;
  if (eq("jun")) return 6;
  if (eq("jul")) return 7;
  if (eq("aug")) return 8;
  if (eq("sep")) return 9;
  if (eq("oct")) return 10;
  if (eq("nov")) return 11;
  if (eq("dec")) return 12;
  return 0;
}

// Минимальный разбор HTTP-даты формата IMF-fixdate ("Sun, 06 Nov 1994 08:49:37
// GMT"). Возвращает секунды Unix time (>= 0), либо false если строка не дата.
bool ParseHttpDate(std::string_view s, uint32_t& outEpoch) noexcept {
  s = TrimHttpWhitespace(s);
  if (s.empty()) {
    return false;
  }
  // Если сервер прислал "0" или "-1" (как в Expires: 0), это прошедшая дата.
  if (s == "0" || s == "-1") {
    outEpoch = 0;
    return true;
  }
  // Ожидаем: "<dayName>, DD Mon YYYY HH:MM:SS GMT" или
  // "Day, DD-Mon-YY HH:MM:SS GMT" (упрощённо ищем токены даты и времени).
  size_t comma = s.find(',');
  if (comma != std::string_view::npos) {
    s = TrimHttpWhitespace(s.substr(comma + 1));
  }
  // Ищем "DD Mon YYYY HH:MM:SS"
  size_t sp1 = s.find(' ');
  if (sp1 == std::string_view::npos) return false;
  std::string_view dayStr = s.substr(0, sp1);
  s = TrimHttpWhitespace(s.substr(sp1 + 1));

  size_t sp2 = s.find(' ');
  if (sp2 == std::string_view::npos) return false;
  std::string_view monStr = s.substr(0, sp2);
  s = TrimHttpWhitespace(s.substr(sp2 + 1));

  size_t sp3 = s.find(' ');
  if (sp3 == std::string_view::npos) return false;
  std::string_view yearStr = s.substr(0, sp3);
  s = TrimHttpWhitespace(s.substr(sp3 + 1));

  size_t sp4 = s.find(' ');
  std::string_view timeStr =
      (sp4 == std::string_view::npos) ? s : s.substr(0, sp4);

  int64_t day = 0;
  int64_t year = 0;
  if (!ParseInt64Decimal(dayStr, day) || day < 1 || day > 31) return false;
  int mon = MonthFromName(monStr);
  if (mon <= 0) return false;
  if (!ParseInt64Decimal(yearStr, year)) return false;
  if (year < 70 && yearStr.size() == 2) {
    year += 2000;
  } else if (year < 100 && yearStr.size() == 2) {
    year += 1900;
  }
  if (year < 1970 || year > 9999) return false;

  // HH:MM:SS
  if (timeStr.size() != 8 || timeStr[2] != ':' || timeStr[5] != ':') {
    return false;
  }
  int64_t hh = 0, mm = 0, ss = 0;
  if (!ParseInt64Decimal(timeStr.substr(0, 2), hh) ||
      !ParseInt64Decimal(timeStr.substr(3, 2), mm) ||
      !ParseInt64Decimal(timeStr.substr(6, 2), ss)) {
    return false;
  }
  if (hh > 23 || mm > 59 || ss > 60) return false;

  int64_t days = DaysFromCivil(static_cast<int>(year),
                               static_cast<unsigned>(mon),
                               static_cast<unsigned>(day));
  int64_t total = days * 86400LL + hh * 3600LL + mm * 60LL + ss;
  if (total < 0 || total > static_cast<int64_t>(UINT32_MAX)) {
    outEpoch = 0;
    return true;
  }
  outEpoch = static_cast<uint32_t>(total);
  return true;
}

}  // namespace

//-----------------------------------------------------------------------------
// HttpRequestHead
//-----------------------------------------------------------------------------

HttpRequestHead::HttpRequestHead(const HttpRequestHead& other)
    : mHeaders(other.mHeaders),
      mMethod(other.mMethod),
      mVersion(other.mVersion),
      mRequestURI(other.mRequestURI),
      mPath(other.mPath),
      mOrigin(other.mOrigin),
      mParsedMethod(other.mParsedMethod),
      mHTTPS(other.mHTTPS) {}

HttpRequestHead::HttpRequestHead(HttpRequestHead&& other) noexcept
    : mHeaders(std::move(other.mHeaders)),
      mMethod(std::move(other.mMethod)),
      mVersion(other.mVersion),
      mRequestURI(std::move(other.mRequestURI)),
      mPath(std::move(other.mPath)),
      mOrigin(std::move(other.mOrigin)),
      mParsedMethod(other.mParsedMethod),
      mHTTPS(other.mHTTPS) {}

HttpRequestHead& HttpRequestHead::operator=(const HttpRequestHead& other) {
  if (this != &other) {
    mHeaders = other.mHeaders;
    mMethod = other.mMethod;
    mVersion = other.mVersion;
    mRequestURI = other.mRequestURI;
    mPath = other.mPath;
    mOrigin = other.mOrigin;
    mParsedMethod = other.mParsedMethod;
    mHTTPS = other.mHTTPS;
  }
  return *this;
}

HttpRequestHead& HttpRequestHead::operator=(HttpRequestHead&& other) noexcept {
  if (this != &other) {
    mHeaders = std::move(other.mHeaders);
    mMethod = std::move(other.mMethod);
    mVersion = other.mVersion;
    mRequestURI = std::move(other.mRequestURI);
    mPath = std::move(other.mPath);
    mOrigin = std::move(other.mOrigin);
    mParsedMethod = other.mParsedMethod;
    mHTTPS = other.mHTTPS;
  }
  return *this;
}

void HttpRequestHead::SetHeaders(const HttpHeaderArray& headers) {
  mHeaders = headers;
}

void HttpRequestHead::SetVersion(HttpVersion version) { mVersion = version; }

void HttpRequestHead::SetRequestURI(std::string_view s) { mRequestURI = s; }

void HttpRequestHead::SetPath(std::string_view s) { mPath = s; }

void HttpRequestHead::SetHTTPS(bool val) { mHTTPS = val; }

bool HttpRequestHead::IsHTTPS() const { return mHTTPS; }

void HttpRequestHead::SetOrigin(std::string_view scheme, std::string_view host,
                                int32_t port) {
  mOrigin.assign(scheme);
  mOrigin.append("://");
  mOrigin.append(host);
  if (port >= 0) {
    mOrigin.push_back(':');
    mOrigin.append(std::to_string(port));
  }
}

std::string HttpRequestHead::Origin() const { return mOrigin; }

size_t HttpRequestHead::HeaderCount() const { return mHeaders.Count(); }

std::string HttpRequestHead::Method() const { return mMethod; }

HttpVersion HttpRequestHead::Version() const { return mVersion; }

std::string HttpRequestHead::RequestURI() const { return mRequestURI; }

std::string HttpRequestHead::Path() const {
  return mPath.empty() ? mRequestURI : mPath;
}

HttpStatus HttpRequestHead::VisitHeaders(
    const HttpHeaderArray::VisitorCallback& callback,
    HttpHeaderArray::VisitorFilter filter) const {
  return mHeaders.VisitHeaders(filter, callback);
}

HttpStatus HttpRequestHead::SetHeader(std::string_view h, std::string_view v,
                                      bool merge) {
  return mHeaders.SetHeader(h, v, merge,
                            HttpHeaderArray::HeaderVariety::eVarietyRequestOverride);
}

HttpStatus HttpRequestHead::SetHeader(std::string_view h, std::string_view v,
                                      bool merge,
                                      HttpHeaderArray::HeaderVariety variety) {
  return mHeaders.SetHeader(h, v, merge, variety);
}

HttpStatus HttpRequestHead::SetHeader(const HeaderAtom& h, std::string_view v,
                                      bool merge) {
  return mHeaders.SetHeader(h, v, merge,
                            HttpHeaderArray::HeaderVariety::eVarietyRequestOverride);
}

HttpStatus HttpRequestHead::SetHeader(const HeaderAtom& h, std::string_view v,
                                      bool merge,
                                      HttpHeaderArray::HeaderVariety variety) {
  return mHeaders.SetHeader(h, v, merge, variety);
}

HttpStatus HttpRequestHead::SetEmptyHeader(std::string_view h) {
  return mHeaders.SetEmptyHeader(
      h, HttpHeaderArray::HeaderVariety::eVarietyRequestOverride);
}

HttpStatus HttpRequestHead::GetHeader(const HeaderAtom& h,
                                      std::string& v) const {
  v.clear();
  return mHeaders.GetHeader(h, v);
}

void HttpRequestHead::ClearHeader(const HeaderAtom& h) {
  mHeaders.ClearHeader(h);
}

void HttpRequestHead::ClearHeaders() { mHeaders.Clear(); }

bool HttpRequestHead::HasHeader(const HeaderAtom& h) const {
  return mHeaders.HasHeader(h);
}

bool HttpRequestHead::HasHeaderValue(const HeaderAtom& h,
                                     std::string_view v) const {
  return mHeaders.HasHeaderValue(h, v);
}

HttpStatus HttpRequestHead::SetHeaderOnce(const HeaderAtom& h,
                                          std::string_view v, bool merge) {
  if (!merge || !mHeaders.HasHeaderValue(h, v)) {
    return mHeaders.SetHeader(
        h, v, merge, HttpHeaderArray::HeaderVariety::eVarietyRequestOverride);
  }
  return HttpStatus::Ok;
}

HttpRequestHead::ParsedMethodType HttpRequestHead::ParseMethod(
    std::string_view rawMethod) {
  if (rawMethod == "GET") return kMethod_Get;
  if (rawMethod == "POST") return kMethod_Post;
  if (rawMethod == "PATCH") return kMethod_Patch;
  if (rawMethod == "OPTIONS") return kMethod_Options;
  if (rawMethod == "CONNECT") return kMethod_Connect;
  if (rawMethod == "HEAD") return kMethod_Head;
  if (rawMethod == "PUT") return kMethod_Put;
  if (rawMethod == "TRACE") return kMethod_Trace;
  return kMethod_Custom;
}

HttpRequestHead::ParsedMethodType HttpRequestHead::ParsedMethod() const {
  return mParsedMethod;
}

bool HttpRequestHead::EqualsMethod(ParsedMethodType type) const {
  return mParsedMethod == type;
}

bool HttpRequestHead::IsSafeMethod() const {
  if (mParsedMethod == kMethod_Get || mParsedMethod == kMethod_Head ||
      mParsedMethod == kMethod_Options || mParsedMethod == kMethod_Trace) {
    return true;
  }
  if (mParsedMethod != kMethod_Custom) {
    return false;
  }
  return mMethod == "PROPFIND" || mMethod == "REPORT" || mMethod == "SEARCH";
}

void HttpRequestHead::SetMethod(std::string_view method) {
  mMethod.assign(method);
  mParsedMethod = ParseMethod(mMethod);
}

void HttpRequestHead::ParseHeaderSet(std::string_view buffer) {
  size_t pos = 0;
  while (pos < buffer.size()) {
    size_t cr = buffer.find('\r', pos);
    size_t end = (cr == std::string_view::npos) ? buffer.size() : cr;
    std::string_view line = buffer.substr(pos, end - pos);
    HeaderAtom hdr;
    std::string originalName;
    std::string val;
    if (HttpHeaderArray::ParseHeaderLine(line, &hdr, &originalName, &val)) {
      (void)mHeaders.SetHeaderFromNet(hdr, originalName, val, false);
    }
    if (cr == std::string_view::npos) {
      break;
    }
    pos = cr + 1;
    if (pos < buffer.size() && buffer[pos] == '\n') {
      ++pos;
    }
  }
}

void HttpRequestHead::Flatten(std::string& buf, bool pruneProxyHeaders) const {
  buf.append(mMethod);
  buf.push_back(' ');
  buf.append(!mPath.empty() ? mPath : mRequestURI);
  buf.append(" HTTP/");
  switch (mVersion) {
    case HttpVersion::V1_1:
      buf.append("1.1");
      break;
    case HttpVersion::V0_9:
      buf.append("0.9");
      break;
    default:
      buf.append("1.0");
      break;
  }
  buf.append("\r\n");
  mHeaders.Flatten(buf, pruneProxyHeaders, false);
}

void HttpRequestHead::FlattenComplete(std::string& buf,
                                      bool pruneProxyHeaders) const {
  Flatten(buf, pruneProxyHeaders);
  buf.append("\r\n");
}

//-----------------------------------------------------------------------------
// HttpResponseHead
//-----------------------------------------------------------------------------

HttpResponseHead::HttpResponseHead(const HttpResponseHead& other)
    : mHeaders(other.mHeaders),
      mVersion(other.mVersion),
      mStatus(other.mStatus),
      mStatusText(other.mStatusText),
      mContentLength(other.mContentLength),
      mContentTypeBuffer(other.mContentTypeBuffer),
      mContentType(other.mContentType),
      mContentCharset(other.mContentCharset),
      mHasCacheControl(other.mHasCacheControl),
      mCacheControlPublic(other.mCacheControlPublic),
      mCacheControlPrivate(other.mCacheControlPrivate),
      mCacheControlNoStore(other.mCacheControlNoStore),
      mCacheControlNoCache(other.mCacheControlNoCache),
      mCacheControlImmutable(other.mCacheControlImmutable),
      mCacheControlStaleWhileRevalidateSet(
          other.mCacheControlStaleWhileRevalidateSet),
      mCacheControlStaleWhileRevalidate(other.mCacheControlStaleWhileRevalidate),
      mCacheControlMaxAgeSet(other.mCacheControlMaxAgeSet),
      mCacheControlMaxAge(other.mCacheControlMaxAge),
      mPragmaNoCache(other.mPragmaNoCache),
      mHeadersComplete(other.mHeadersComplete),
      mParseBuffer(other.mParseBuffer),
      mStatusLineParsed(other.mStatusLineParsed),
      mPendingHeaderLine(other.mPendingHeaderLine) {}

HttpResponseHead::HttpResponseHead(HttpResponseHead&& other) noexcept
    : mHeaders(std::move(other.mHeaders)),
      mVersion(other.mVersion),
      mStatus(other.mStatus),
      mStatusText(std::move(other.mStatusText)),
      mContentLength(other.mContentLength),
      mContentTypeBuffer(std::move(other.mContentTypeBuffer)),
      mContentType(std::move(other.mContentType)),
      mContentCharset(std::move(other.mContentCharset)),
      mHasCacheControl(other.mHasCacheControl),
      mCacheControlPublic(other.mCacheControlPublic),
      mCacheControlPrivate(other.mCacheControlPrivate),
      mCacheControlNoStore(other.mCacheControlNoStore),
      mCacheControlNoCache(other.mCacheControlNoCache),
      mCacheControlImmutable(other.mCacheControlImmutable),
      mCacheControlStaleWhileRevalidateSet(
          other.mCacheControlStaleWhileRevalidateSet),
      mCacheControlStaleWhileRevalidate(other.mCacheControlStaleWhileRevalidate),
      mCacheControlMaxAgeSet(other.mCacheControlMaxAgeSet),
      mCacheControlMaxAge(other.mCacheControlMaxAge),
      mPragmaNoCache(other.mPragmaNoCache),
      mHeadersComplete(other.mHeadersComplete),
      mParseBuffer(std::move(other.mParseBuffer)),
      mStatusLineParsed(other.mStatusLineParsed),
      mPendingHeaderLine(std::move(other.mPendingHeaderLine)) {}

HttpResponseHead& HttpResponseHead::operator=(const HttpResponseHead& other) {
  if (this != &other) {
    std::scoped_lock lock(mRecursiveMutex, other.mRecursiveMutex);
    mHeaders = other.mHeaders;
    mVersion = other.mVersion;
    mStatus = other.mStatus;
    mStatusText = other.mStatusText;
    mContentLength = other.mContentLength;
    mContentTypeBuffer = other.mContentTypeBuffer;
    mContentType = other.mContentType;
    mContentCharset = other.mContentCharset;
    mHasCacheControl = other.mHasCacheControl;
    mCacheControlPublic = other.mCacheControlPublic;
    mCacheControlPrivate = other.mCacheControlPrivate;
    mCacheControlNoStore = other.mCacheControlNoStore;
    mCacheControlNoCache = other.mCacheControlNoCache;
    mCacheControlImmutable = other.mCacheControlImmutable;
    mCacheControlStaleWhileRevalidateSet =
        other.mCacheControlStaleWhileRevalidateSet;
    mCacheControlStaleWhileRevalidate = other.mCacheControlStaleWhileRevalidate;
    mCacheControlMaxAgeSet = other.mCacheControlMaxAgeSet;
    mCacheControlMaxAge = other.mCacheControlMaxAge;
    mPragmaNoCache = other.mPragmaNoCache;
    mHeadersComplete = other.mHeadersComplete;
    mParseBuffer = other.mParseBuffer;
    mStatusLineParsed = other.mStatusLineParsed;
    mPendingHeaderLine = other.mPendingHeaderLine;
  }
  return *this;
}

HttpResponseHead& HttpResponseHead::operator=(HttpResponseHead&& other) noexcept {
  if (this != &other) {
    std::scoped_lock lock(mRecursiveMutex, other.mRecursiveMutex);
    mHeaders = std::move(other.mHeaders);
    mVersion = other.mVersion;
    mStatus = other.mStatus;
    mStatusText = std::move(other.mStatusText);
    mContentLength = other.mContentLength;
    mContentTypeBuffer = std::move(other.mContentTypeBuffer);
    mContentType = std::move(other.mContentType);
    mContentCharset = std::move(other.mContentCharset);
    mHasCacheControl = other.mHasCacheControl;
    mCacheControlPublic = other.mCacheControlPublic;
    mCacheControlPrivate = other.mCacheControlPrivate;
    mCacheControlNoStore = other.mCacheControlNoStore;
    mCacheControlNoCache = other.mCacheControlNoCache;
    mCacheControlImmutable = other.mCacheControlImmutable;
    mCacheControlStaleWhileRevalidateSet =
        other.mCacheControlStaleWhileRevalidateSet;
    mCacheControlStaleWhileRevalidate = other.mCacheControlStaleWhileRevalidate;
    mCacheControlMaxAgeSet = other.mCacheControlMaxAgeSet;
    mCacheControlMaxAge = other.mCacheControlMaxAge;
    mPragmaNoCache = other.mPragmaNoCache;
    mHeadersComplete = other.mHeadersComplete;
    mParseBuffer = std::move(other.mParseBuffer);
    mStatusLineParsed = other.mStatusLineParsed;
    mPendingHeaderLine = std::move(other.mPendingHeaderLine);
  }
  return *this;
}

HttpVersion HttpResponseHead::Version() const {
  std::scoped_lock lock(mRecursiveMutex);
  return mVersion;
}

uint16_t HttpResponseHead::Status() const {
  std::scoped_lock lock(mRecursiveMutex);
  return mStatus;
}

std::string HttpResponseHead::StatusText() const {
  std::scoped_lock lock(mRecursiveMutex);
  return mStatusText;
}

int64_t HttpResponseHead::ContentLength() const {
  std::scoped_lock lock(mRecursiveMutex);
  return mContentLength;
}

std::string HttpResponseHead::ContentType() const {
  std::scoped_lock lock(mRecursiveMutex);
  return mContentType;
}

std::string HttpResponseHead::Charset() const {
  std::scoped_lock lock(mRecursiveMutex);
  return mContentCharset;
}

std::string HttpResponseHead::ContentEncoding() const {
  std::scoped_lock lock(mRecursiveMutex);
  std::string val;
  if (Succeeded(mHeaders.GetHeader(headers::Content_Encoding, val))) {
    return val;
  }
  return {};
}

std::string HttpResponseHead::Location() const {
  std::scoped_lock lock(mRecursiveMutex);
  std::string val;
  if (Succeeded(mHeaders.GetHeader(headers::Location, val))) {
    return val;
  }
  return {};
}

bool HttpResponseHead::IsChunked() const {
  std::scoped_lock lock(mRecursiveMutex);
  return mHeaders.HasHeaderValue(headers::Transfer_Encoding, "chunked");
}

bool HttpResponseHead::Public() const {
  std::scoped_lock lock(mRecursiveMutex);
  return mCacheControlPublic;
}

bool HttpResponseHead::Private() const {
  std::scoped_lock lock(mRecursiveMutex);
  return mCacheControlPrivate;
}

bool HttpResponseHead::NoStore() const {
  std::scoped_lock lock(mRecursiveMutex);
  return mCacheControlNoStore;
}

bool HttpResponseHead::NoCache() const {
  std::scoped_lock lock(mRecursiveMutex);
  return (mPragmaNoCache && !mCacheControlImmutable) || mCacheControlNoCache;
}

bool HttpResponseHead::Immutable() const {
  std::scoped_lock lock(mRecursiveMutex);
  return mCacheControlImmutable;
}

bool HttpResponseHead::ExpiresInPast() const {
  std::scoped_lock lock(mRecursiveMutex);
  // Bug #203271: max-age имеет приоритет над Expires.
  if (mCacheControlMaxAgeSet) {
    return false;
  }
  std::string expStr;
  std::string dateStr;
  if (!Succeeded(mHeaders.GetHeader(headers::Expires, expStr)) ||
      !Succeeded(mHeaders.GetHeader(headers::Date, dateStr))) {
    return false;
  }
  uint32_t expiresVal = 0;
  uint32_t dateVal = 0;
  if (!ParseHttpDate(expStr, expiresVal) || !ParseHttpDate(dateStr, dateVal)) {
    return false;
  }
  return expiresVal < dateVal;
}

bool HttpResponseHead::MustValidate() const {
  std::scoped_lock lock(mRecursiveMutex);
  switch (mStatus) {
    case 200:
    case 203:
    case 204:
    case 206:
    case 300:
    case 301:
    case 302:
    case 303:
    case 304:
    case 307:
    case 308:
    case 410:
      break;
    case 305:
    case 401:
    case 407:
    case 412:
    case 416:
    case 425:
    case 429:
    default:
      return true;
  }
  if ((mPragmaNoCache && !mCacheControlImmutable) || mCacheControlNoCache) {
    return true;
  }
  if (mCacheControlNoStore) {
    return true;
  }
  // ExpiresInPast_locked()
  if (!mCacheControlMaxAgeSet) {
    std::string expStr;
    std::string dateStr;
    if (Succeeded(mHeaders.GetHeader(headers::Expires, expStr)) &&
        Succeeded(mHeaders.GetHeader(headers::Date, dateStr))) {
      uint32_t expiresVal = 0;
      uint32_t dateVal = 0;
      if (ParseHttpDate(expStr, expiresVal) && ParseHttpDate(dateStr, dateVal) &&
          expiresVal < dateVal) {
        return true;
      }
    }
  }
  return false;
}

bool HttpResponseHead::MustValidateIfExpired() const {
  return HasHeaderValue(headers::Cache_Control, "must-revalidate");
}

bool HttpResponseHead::StaleWhileRevalidate(uint32_t now,
                                            uint32_t expiration) const {
  std::scoped_lock lock(mRecursiveMutex);
  if (expiration == 0 || !mCacheControlStaleWhileRevalidateSet) {
    return false;
  }
  uint64_t stallValidUntil = static_cast<uint64_t>(expiration) +
                             static_cast<uint64_t>(mCacheControlStaleWhileRevalidate);
  if (stallValidUntil > UINT32_MAX) {
    return true;
  }
  return now <= static_cast<uint32_t>(stallValidUntil);
}

bool HttpResponseHead::IsResumable() const {
  std::scoped_lock lock(mRecursiveMutex);
  return mStatus == 200 && mVersion >= HttpVersion::V1_1 &&
         mHeaders.HasHeader(headers::Content_Length) &&
         (mHeaders.HasHeader(headers::ETag) ||
          mHeaders.HasHeader(headers::Last_Modified)) &&
         mHeaders.HasHeaderValue(headers::Accept_Ranges, "bytes");
}

std::optional<uint32_t> HttpResponseHead::MaxAge() const {
  std::scoped_lock lock(mRecursiveMutex);
  if (!mCacheControlMaxAgeSet) {
    return std::nullopt;
  }
  return mCacheControlMaxAge;
}

bool HttpResponseHead::HasKeepAlive() const {
  std::scoped_lock lock(mRecursiveMutex);
  if (mHeaders.HasHeaderValue(headers::Connection, "close")) {
    return false;
  }
  if (mVersion >= HttpVersion::V1_1) {
    return true;
  }
  return mHeaders.HasHeaderValue(headers::Connection, "keep-alive");
}

HttpStatus HttpResponseHead::SetHeader(std::string_view hdr,
                                       std::string_view val, bool merge) {
  std::scoped_lock lock(mRecursiveMutex);
  if (!IsValidToken(hdr) || !IsValidHeaderValue(val)) {
    return HttpStatus::IllegalValue;
  }
  HeaderAtom atom(hdr);
  return SetHeaderLocked(atom, hdr, val, merge);
}

HttpStatus HttpResponseHead::SetHeader(const HeaderAtom& hdr,
                                       std::string_view val, bool merge) {
  std::scoped_lock lock(mRecursiveMutex);
  return SetHeaderLocked(hdr, std::string_view{}, val, merge);
}

HttpStatus HttpResponseHead::SetHeaderOverride(const HeaderAtom& atom,
                                               std::string_view val) {
  std::scoped_lock lock(mRecursiveMutex);
  return mHeaders.SetHeader(
      atom, std::string_view{}, val, false,
      HttpHeaderArray::HeaderVariety::eVarietyResponseOverride);
}

HttpStatus HttpResponseHead::SetHeaderLocked(const HeaderAtom& atom,
                                             std::string_view hdr,
                                             std::string_view val,
                                             bool merge) {
  HttpStatus rv = mHeaders.SetHeader(
      atom, hdr, val, merge, HttpHeaderArray::HeaderVariety::eVarietyResponse);
  if (!Succeeded(rv)) {
    return rv;
  }
  if (atom == headers::Cache_Control) {
    ParseCacheControl(mHeaders.PeekHeader(atom));
  } else if (atom == headers::Pragma) {
    ParsePragma(mHeaders.PeekHeader(atom));
  }
  return HttpStatus::Ok;
}

HttpStatus HttpResponseHead::GetHeader(const HeaderAtom& h,
                                       std::string& v) const {
  v.clear();
  std::scoped_lock lock(mRecursiveMutex);
  return mHeaders.GetHeader(h, v);
}

void HttpResponseHead::ClearHeader(const HeaderAtom& h) {
  std::scoped_lock lock(mRecursiveMutex);
  mHeaders.ClearHeader(h);
}

void HttpResponseHead::ClearHeaders() {
  std::scoped_lock lock(mRecursiveMutex);
  mHeaders.Clear();
}

bool HttpResponseHead::HasHeaderValue(const HeaderAtom& h,
                                      std::string_view v) const {
  std::scoped_lock lock(mRecursiveMutex);
  return mHeaders.HasHeaderValue(h, v);
}

bool HttpResponseHead::HasHeader(const HeaderAtom& h) const {
  std::scoped_lock lock(mRecursiveMutex);
  return mHeaders.HasHeader(h);
}

void HttpResponseHead::SetContentType(std::string_view s) {
  std::scoped_lock lock(mRecursiveMutex);
  mContentType.assign(s);
}

void HttpResponseHead::SetContentCharset(std::string_view s) {
  std::scoped_lock lock(mRecursiveMutex);
  mContentCharset.assign(s);
}

void HttpResponseHead::SetContentLength(int64_t len) {
  std::scoped_lock lock(mRecursiveMutex);
  mContentLength = len;
  if (len < 0) {
    mHeaders.ClearHeader(headers::Content_Length);
  } else {
    (void)mHeaders.SetHeader(headers::Content_Length, std::to_string(len),
                             false,
                             HttpHeaderArray::HeaderVariety::eVarietyResponse);
  }
}

void HttpResponseHead::Flatten(std::string& buf, bool pruneTransients) const {
  std::scoped_lock lock(mRecursiveMutex);
  if (mVersion == HttpVersion::V0_9) {
    return;
  }
  buf.append("HTTP/");
  if (mVersion == HttpVersion::V3_0) {
    buf.append("3 ");
  } else if (mVersion == HttpVersion::V2_0) {
    buf.append("2 ");
  } else if (mVersion == HttpVersion::V1_1) {
    buf.append("1.1 ");
  } else {
    buf.append("1.0 ");
  }
  buf.append(std::to_string(mStatus));
  buf.push_back(' ');
  buf.append(mStatusText);
  buf.append("\r\n");
  mHeaders.Flatten(buf, false, pruneTransients);
}

void HttpResponseHead::FlattenNetworkOriginalHeaders(std::string& buf) const {
  std::scoped_lock lock(mRecursiveMutex);
  if (mVersion == HttpVersion::V0_9) {
    return;
  }
  mHeaders.FlattenOriginalHeader(buf);
}

void HttpResponseHead::AssignDefaultStatusText() {
  mStatusText = DefaultStatusText(mStatus);
}

void HttpResponseHead::ParseVersion(std::string_view str) {
  // Формат: "HTTP/" 1*DIGIT "." 1*DIGIT (исключение: ShoutCast "ICY " -> 1.0)
  if (str.size() >= 4 && EqualsIgnoreCase(str.substr(0, 4), "ICY ")) {
    mVersion = HttpVersion::V1_0;
    return;
  }
  if (str.size() < 4 || !EqualsIgnoreCase(str.substr(0, 4), "HTTP")) {
    mVersion = HttpVersion::V0_9;
    return;
  }
  size_t pos = 4;
  if (pos >= str.size() || str[pos] != '/') {
    mVersion = HttpVersion::V1_0;
    return;
  }
  ++pos;
  size_t majorStart = pos;
  while (pos < str.size() && std::isdigit(static_cast<unsigned char>(str[pos]))) {
    ++pos;
  }
  if (pos == majorStart) {
    mVersion = HttpVersion::V1_0;
    return;
  }
  uint32_t major = 0;
  for (size_t i = majorStart; i < pos; ++i) {
    major = major * 10 + static_cast<uint32_t>(str[i] - '0');
    if (major > 100) {
      mVersion = HttpVersion::V1_0;
      return;
    }
  }
  if (major == 3) {
    mVersion = HttpVersion::V3_0;
    return;
  }
  if (major == 2) {
    mVersion = HttpVersion::V2_0;
    return;
  }
  if (major != 1) {
    mVersion = HttpVersion::V1_0;
    return;
  }
  if (pos >= str.size() || str[pos] != '.') {
    mVersion = HttpVersion::V1_0;
    return;
  }
  ++pos;
  size_t minorStart = pos;
  while (pos < str.size() && std::isdigit(static_cast<unsigned char>(str[pos]))) {
    ++pos;
  }
  if (pos == minorStart) {
    mVersion = HttpVersion::V1_0;
    return;
  }
  uint32_t minor = 0;
  for (size_t i = minorStart; i < pos; ++i) {
    minor = minor * 10 + static_cast<uint32_t>(str[i] - '0');
    if (minor > 100) {
      mVersion = HttpVersion::V1_1;
      return;
    }
  }
  mVersion = (minor >= 1) ? HttpVersion::V1_1 : HttpVersion::V1_0;
}

HttpStatus HttpResponseHead::ParseStatusLine(std::string_view line) {
  std::scoped_lock lock(mRecursiveMutex);
  // Убираем возможный завершающий CR/LF, если строка передана целиком.
  while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
    line.remove_suffix(1);
  }

  ParseVersion(line);

  size_t spaceIdx = line.find(' ');
  if (mVersion == HttpVersion::V0_9 || spaceIdx == std::string_view::npos) {
    mStatus = 200;
    AssignDefaultStatusText();
    mStatusLineParsed = true;
    return HttpStatus::Ok;
  }

  size_t pos = spaceIdx + 1;
  while (pos < line.size() &&
         IsHttpWhitespace(static_cast<unsigned char>(line[pos]))) {
    ++pos;
  }
  if (pos >= line.size() ||
      !std::isdigit(static_cast<unsigned char>(line[pos]))) {
    return HttpStatus::Error;
  }
  size_t codeStart = pos;
  while (pos < line.size() &&
         std::isdigit(static_cast<unsigned char>(line[pos]))) {
    ++pos;
  }
  size_t codeLen = pos - codeStart;
  // Допускается от 1 до 3 цифр (как в Gecko: p - codeStart > 3 || next !ws).
  if (codeLen > 3 ||
      (pos < line.size() &&
       !IsHttpWhitespace(static_cast<unsigned char>(line[pos])))) {
    return HttpStatus::Error;
  }

  uint32_t code = 0;
  for (size_t i = codeStart; i < pos; ++i) {
    code = code * 10 + static_cast<uint32_t>(line[i] - '0');
  }
  mStatus = static_cast<uint16_t>(code);

  // Reason-phrase: всё, что осталось после пробельных символов (может быть
  // пустым, например "HTTP/1.1 200").
  while (pos < line.size() &&
         IsHttpWhitespace(static_cast<unsigned char>(line[pos]))) {
    ++pos;
  }
  mStatusText.assign(line.substr(pos));
  mStatusLineParsed = true;
  return HttpStatus::Ok;
}

void HttpResponseHead::ParseCacheControl(std::string_view val) {
  ClearCacheFlags();
  if (val.empty()) {
    return;
  }
  mHasCacheControl = true;

  // Порт CacheControlParser из netwerk/protocol/http/CacheControlParser.cpp:
  // директивы через запятую, имена в нижнем регистре.
  size_t pos = 0;
  const size_t n = val.size();
  auto skipSpaces = [&]() {
    while (pos < n && IsAsciiWhitespace(static_cast<unsigned char>(val[pos]))) {
      ++pos;
    }
  };
  auto ignoreRest = [&]() {
    while (pos < n && val[pos] != ',') {
      if (val[pos] == '"') {
        ++pos;
        while (pos < n && val[pos] != '"') {
          ++pos;
        }
        if (pos < n) ++pos;
      } else {
        ++pos;
      }
    }
  };

  while (pos < n) {
    skipSpaces();
    if (pos >= n) break;
    size_t nameStart = pos;
    while (pos < n && !IsAsciiWhitespace(static_cast<unsigned char>(val[pos])) &&
           val[pos] != ',' && val[pos] != '=') {
      ++pos;
    }
    std::string word = ToLowerAscii(val.substr(nameStart, pos - nameStart));
    if (word.empty()) {
      ignoreRest();
    } else if (word == "no-cache") {
      mCacheControlNoCache = true;
      ignoreRest();
    } else if (word == "no-store") {
      mCacheControlNoStore = true;
      ignoreRest();
    } else if (word == "public") {
      mCacheControlPublic = true;
      ignoreRest();
    } else if (word == "private") {
      mCacheControlPrivate = true;
      ignoreRest();
    } else if (word == "immutable") {
      mCacheControlImmutable = true;
      ignoreRest();
    } else if (word == "max-age" || word == "stale-while-revalidate") {
      skipSpaces();
      if (pos < n && val[pos] == '=') {
        ++pos;
        skipSpaces();
        size_t numStart = pos;
        while (pos < n &&
               std::isdigit(static_cast<unsigned char>(val[pos]))) {
          ++pos;
        }
        bool validNum = (pos > numStart);
        uint64_t parsed = 0;
        if (validNum) {
          for (size_t i = numStart; i < pos; ++i) {
            parsed = parsed * 10 + static_cast<uint64_t>(val[i] - '0');
            if (parsed > UINT32_MAX) {
              validNum = false;
              break;
            }
          }
        }
        if (validNum) {
          if (word == "max-age") {
            mCacheControlMaxAgeSet = true;
            mCacheControlMaxAge = static_cast<uint32_t>(parsed);
          } else {
            mCacheControlStaleWhileRevalidateSet = true;
            mCacheControlStaleWhileRevalidate = static_cast<uint32_t>(parsed);
          }
        }
      }
      ignoreRest();
    } else {
      ignoreRest();
    }

    skipSpaces();
    if (pos < n && val[pos] == ',') {
      ++pos;
    } else if (pos < n) {
      break;
    }
  }
}

void HttpResponseHead::ParsePragma(std::string_view val) {
  if (val.empty()) {
    mPragmaNoCache = false;
    return;
  }
  mPragmaNoCache = FindToken(val, "no-cache");
}

HttpStatus HttpResponseHead::ParseResponseContentLength(
    std::string_view headerStr) {
  if (headerStr.empty()) {
    return HttpStatus::NotAvailable;
  }

  std::optional<std::string_view> candidate;
  size_t pos = 0;
  const size_t n = headerStr.size();
  while (pos <= n) {
    size_t comma = headerStr.find(',', pos);
    std::string_view token = (comma == std::string_view::npos)
                                 ? headerStr.substr(pos)
                                 : headerStr.substr(pos, comma - pos);
    token = TrimHttpWhitespace(token);
    if (!candidate.has_value()) {
      candidate = token;
    }
    if (*candidate != token) {
      return HttpStatus::IllegalValue;
    }
    if (comma == std::string_view::npos) {
      break;
    }
    pos = comma + 1;
  }

  if (!candidate.has_value() || candidate->empty()) {
    return HttpStatus::NotAvailable;
  }

  int64_t contentLength = 0;
  if (!ParseInt64Decimal(*candidate, contentLength)) {
    return HttpStatus::NotAvailable;
  }
  mContentLength = contentLength;
  return HttpStatus::Ok;
}

void HttpResponseHead::ParseContentTypeValue(
    const HeaderAtom& atom, std::string_view contentTypeValue) {
  if (!mContentTypeBuffer.empty()) {
    mContentTypeBuffer.push_back(',');
  }
  mContentTypeBuffer.append(contentTypeValue);
  mContentType.clear();
  mContentCharset.clear();

  // Разбираем первый элемент (если было несколько заголовков Content-Type,
  // храним объединённый буфер, но тип/кодировку извлекаем из первого).
  std::string_view first = mContentTypeBuffer;
  size_t comma = first.find(',');
  if (comma != std::string_view::npos) {
    first = first.substr(0, comma);
  }
  size_t semi = first.find(';');
  std::string_view media = TrimHttpWhitespace(
      (semi == std::string_view::npos) ? first : first.substr(0, semi));
  mContentType = ToLowerAscii(media);

  if (semi != std::string_view::npos) {
    std::string_view rest = first.substr(semi + 1);
    while (!rest.empty()) {
      size_t nextSemi = rest.find(';');
      std::string_view param = TrimHttpWhitespace(
          (nextSemi == std::string_view::npos) ? rest : rest.substr(0, nextSemi));
      size_t eq = param.find('=');
      if (eq != std::string_view::npos) {
        std::string pname =
            ToLowerAscii(TrimHttpWhitespace(param.substr(0, eq)));
        std::string_view pval = TrimHttpWhitespace(param.substr(eq + 1));
        if (pval.size() >= 2 && pval.front() == '"' && pval.back() == '"') {
          pval.remove_prefix(1);
          pval.remove_suffix(1);
        }
        if (pname == "charset" && !pval.empty()) {
          mContentCharset = ToLowerAscii(pval);
          break;
        }
      }
      if (nextSemi == std::string_view::npos) {
        break;
      }
      rest = rest.substr(nextSemi + 1);
    }
  }

  // Синхронизируем заголовок в mHeaders с объединённым буфером (как в Gecko).
  std::string existing;
  if (Succeeded(mHeaders.GetHeader(atom, existing)) &&
      existing != mContentTypeBuffer) {
    (void)mHeaders.SetHeader(atom, mContentTypeBuffer, false,
                             HttpHeaderArray::HeaderVariety::eVarietyResponse);
  }
}

HttpStatus HttpResponseHead::ParseHeaderLine(std::string_view line) {
  std::scoped_lock lock(mRecursiveMutex);

  // Убираем завершающий CR/LF, если он передан как часть строки.
  while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
    line.remove_suffix(1);
  }

  HeaderAtom hdr;
  std::string originalName;
  std::string val;
  if (!HttpHeaderArray::ParseHeaderLine(line, &hdr, &originalName, &val)) {
    // В Gecko некорректные строки заголовков молча пропускаются.
    return HttpStatus::Ok;
  }

  // Отвергаем NUL-байты в значении (RFC 9110 / Gecko bug).
  if (val.find('\0') != std::string::npos) {
    return HttpStatus::IllegalValue;
  }

  HttpStatus rv =
      mHeaders.SetHeaderFromNet(hdr, originalName, val, /*response=*/true);
  if (!Succeeded(rv)) {
    return rv;
  }

  if (hdr == headers::Content_Length) {
    rv = ParseResponseContentLength(val);
    if (rv == HttpStatus::IllegalValue) {
      return rv;
    }
    // NotAvailable (нечисловое/пустое значение) игнорируется, как в Gecko.
  } else if (hdr == headers::Content_Type) {
    ParseContentTypeValue(hdr, val);
  } else if (hdr == headers::Cache_Control) {
    ParseCacheControl(mHeaders.PeekHeader(hdr));
  } else if (hdr == headers::Pragma) {
    ParsePragma(val);
  }
  return HttpStatus::Ok;
}

HttpStatus HttpResponseHead::ParseHeaderBlock(std::string_view raw) {
  std::scoped_lock lock(mRecursiveMutex);
  if (mHeadersComplete) {
    return HttpStatus::Ok;
  }

  mParseBuffer.append(raw);

  // Разбираем строки по мере появления '\n' в mParseBuffer.
  size_t consumed = 0;
  const size_t total = mParseBuffer.size();

  auto finishHeaders = [&]() -> HttpStatus {
    if (!mPendingHeaderLine.empty()) {
      HttpStatus rv = ParseHeaderLine(mPendingHeaderLine);
      mPendingHeaderLine.clear();
      if (!Succeeded(rv)) {
        return rv;
      }
    }
    mHeadersComplete = true;
    return HttpStatus::Ok;
  };

  while (consumed < total && !mHeadersComplete) {
    size_t nl = mParseBuffer.find('\n', consumed);
    if (nl == std::string::npos) {
      // Если ещё не разобрана статусная строка и буфер уже не может быть
      // "HTTP..." или "ICY ", то это HTTP/0.9 ответ (тело сразу после
      // начала) — завершаем разбор заголовков.
      if (!mStatusLineParsed) {
        std::string_view pending(mParseBuffer.data() + consumed,
                                 total - consumed);
        auto couldBeHttpStart = [](std::string_view p) {
          if (p.empty()) {
            return true;
          }
          auto startsWithPrefix = [](std::string_view s,
                                     std::string_view full) {
            size_t n = std::min(s.size(), full.size());
            if (s.size() < 4) {
              return EqualsIgnoreCase(s, full.substr(0, n));
            }
            return s.size() >= 4 &&
                   EqualsIgnoreCase(s.substr(0, 4), full.substr(0, 4));
          };
          return startsWithPrefix(p, "HTTP") || startsWithPrefix(p, "ICY ");
        };
        if (!couldBeHttpStart(pending)) {
          mVersion = HttpVersion::V0_9;
          mStatus = 200;
          AssignDefaultStatusText();
          mStatusLineParsed = true;
          mHeadersComplete = true;
          mParseBuffer.erase(0, consumed);
          return HttpStatus::Ok;
        }
      }
      break;
    }

    std::string_view line(mParseBuffer.data() + consumed, nl - consumed);
    consumed = nl + 1;
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }

    if (!mStatusLineParsed) {
      HttpStatus rv = ParseStatusLine(line);
      if (!Succeeded(rv)) {
        mParseBuffer.erase(0, consumed);
        return rv;
      }
      if (mVersion == HttpVersion::V0_9) {
        mHeadersComplete = true;
        mParseBuffer.erase(0, consumed);
        return HttpStatus::Ok;
      }
      continue;
    }

    if (line.empty()) {
      // Пустая строка — конец блока заголовков.
      HttpStatus rv = finishHeaders();
      mParseBuffer.erase(0, consumed);
      return rv;
    }

    // Support obs-fold (продолжение заголовка строкой, начинающейся с SP/HTAB).
    if ((line.front() == ' ' || line.front() == '\t') &&
        !mPendingHeaderLine.empty()) {
      mPendingHeaderLine.push_back(' ');
      mPendingHeaderLine.append(TrimHttpWhitespace(line));
      continue;
    }

    if (!mPendingHeaderLine.empty()) {
      HttpStatus rv = ParseHeaderLine(mPendingHeaderLine);
      mPendingHeaderLine.clear();
      if (!Succeeded(rv)) {
        mParseBuffer.erase(0, consumed);
        return rv;
      }
    }
    mPendingHeaderLine.assign(line);
  }

  if (consumed > 0) {
    mParseBuffer.erase(0, consumed);
  }

  // Если весь блок пришёл без завершающего перевода строки после пустой
  // строки, но заканчивается на "\r\n\r\n", цикл выше уже обработал пустую
  // строку. Если же пришёл HTTP/0.9 заголовок без новой строки, обработаем это
  // выше.
  return HttpStatus::Ok;
}

void HttpResponseHead::ClearCacheFlags() noexcept {
  mHasCacheControl = false;
  mCacheControlPublic = false;
  mCacheControlPrivate = false;
  mCacheControlNoStore = false;
  mCacheControlNoCache = false;
  mCacheControlImmutable = false;
  mCacheControlStaleWhileRevalidateSet = false;
  mCacheControlStaleWhileRevalidate = 0;
  mCacheControlMaxAgeSet = false;
  mCacheControlMaxAge = 0;
}

void HttpResponseHead::UpdateKeepAliveCache() noexcept {}

void HttpResponseHead::Reset() {
  std::scoped_lock lock(mRecursiveMutex);
  mHeaders.Clear();
  mVersion = HttpVersion::V1_1;
  mStatus = 200;
  mStatusText.clear();
  mContentLength = -1;
  mContentTypeBuffer.clear();
  mContentType.clear();
  mContentCharset.clear();
  ClearCacheFlags();
  mPragmaNoCache = false;
  mHeadersComplete = false;
  mParseBuffer.clear();
  mStatusLineParsed = false;
  mPendingHeaderLine.clear();
}

bool HttpResponseHead::operator==(const HttpResponseHead& other) const {
  if (this == &other) {
    return true;
  }
  std::scoped_lock lock(mRecursiveMutex, other.mRecursiveMutex);
  return mHeaders == other.mHeaders && mVersion == other.mVersion &&
         mStatus == other.mStatus && mStatusText == other.mStatusText &&
         mContentLength == other.mContentLength &&
         mContentType == other.mContentType &&
         mContentCharset == other.mContentCharset &&
         mHasCacheControl == other.mHasCacheControl &&
         mCacheControlPublic == other.mCacheControlPublic &&
         mCacheControlPrivate == other.mCacheControlPrivate &&
         mCacheControlNoCache == other.mCacheControlNoCache &&
         mCacheControlNoStore == other.mCacheControlNoStore &&
         mCacheControlImmutable == other.mCacheControlImmutable &&
         mCacheControlStaleWhileRevalidateSet ==
             other.mCacheControlStaleWhileRevalidateSet &&
         mCacheControlStaleWhileRevalidate ==
             other.mCacheControlStaleWhileRevalidate &&
         mCacheControlMaxAgeSet == other.mCacheControlMaxAgeSet &&
         mCacheControlMaxAge == other.mCacheControlMaxAge &&
         mPragmaNoCache == other.mPragmaNoCache;
}

HttpStatus HttpResponseHead::VisitHeaders(
    const HttpHeaderArray::VisitorCallback& callback,
    HttpHeaderArray::VisitorFilter filter) const {
  std::scoped_lock lock(mRecursiveMutex);
  return mHeaders.VisitHeaders(filter, callback);
}

HttpStatus HttpResponseHead::GetOriginalHeader(
    const HeaderAtom& header,
    const HttpHeaderArray::VisitorCallback& callback) const {
  std::scoped_lock lock(mRecursiveMutex);
  return mHeaders.GetOriginalHeader(header, callback);
}

bool HttpResponseHead::HasContentType() const {
  std::scoped_lock lock(mRecursiveMutex);
  return !mContentType.empty();
}

bool HttpResponseHead::HasContentCharset() const {
  std::scoped_lock lock(mRecursiveMutex);
  return !mContentCharset.empty();
}

bool HttpResponseHead::GetContentTypeOptionsHeader(std::string& output) const {
  std::scoped_lock lock(mRecursiveMutex);
  output.clear();
  std::string merged;
  bool present = false;
  HttpStatus rv = mHeaders.GetOriginalHeader(
      headers::X_Content_Type_Options,
      [&](std::string_view, std::string_view val) -> HttpStatus {
        if (!present) {
          present = true;
        } else {
          merged.append(", ");
        }
        merged.append(val);
        return HttpStatus::Ok;
      });
  (void)rv;
  if (merged.empty()) {
    return false;
  }
  size_t comma = merged.find(',');
  if (comma != std::string::npos) {
    merged.erase(comma);
  }
  output.assign(TrimHttpWhitespace(merged));
  return true;
}

}  // namespace network::http
