/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Трансляция netwerk/protocol/http/nsHttpHeaderArray.{h,cpp} на C++20.

#include "network/http/http_header_array.hpp"

#include <algorithm>

namespace network::http {

bool IsValidToken(std::string_view s) noexcept {
  if (s.empty()) {
    return false;
  }
  for (unsigned char c : s) {
    // RFC 9110 §5.6.2: tchar = "!" / "#" / "$" / "%" / "&" / "'" / "*" /
    //                        "+" / "-" / "." / "^" / "_" / "`" / "|" / "~" /
    //                        DIGIT / ALPHA
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9')) {
      continue;
    }
    switch (c) {
      case '!':
      case '#':
      case '$':
      case '%':
      case '&':
      case '\'':
      case '*':
      case '+':
      case '-':
      case '.':
      case '^':
      case '_':
      case '`':
      case '|':
      case '~':
        continue;
      default:
        return false;
    }
  }
  return true;
}

bool IsValidHeaderValue(std::string_view s) noexcept {
  for (unsigned char c : s) {
    if (c == '\r' || c == '\n' || c == '\0') {
      return false;
    }
    // Остальные управляющие символы кроме HTAB также недопустимы в
    // современном HTTP (RFC 9110 §5.5).
    if (c < 0x20 && c != '\t') {
      return false;
    }
    if (c == 0x7f) {
      return false;
    }
  }
  return true;
}

bool EqualsIgnoreCase(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  for (size_t i = 0; i < a.size(); ++i) {
    unsigned char ca = static_cast<unsigned char>(a[i]);
    unsigned char cb = static_cast<unsigned char>(b[i]);
    if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca + 32);
    if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb + 32);
    if (ca != cb) {
      return false;
    }
  }
  return true;
}

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    if (c >= 'A' && c <= 'Z') {
      out.push_back(static_cast<char>(c + 32));
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  return out;
}

bool FindToken(std::string_view value, std::string_view token) {
  if (value.empty() || token.empty()) {
    return false;
  }
  auto isSep = [](unsigned char c) {
    return c == ',' || c == ' ' || c == '\t' || c == '\r' || c == '\n';
  };
  size_t pos = 0;
  const size_t n = value.size();
  while (pos < n) {
    while (pos < n && isSep(static_cast<unsigned char>(value[pos]))) {
      ++pos;
    }
    if (pos >= n) break;
    size_t end = pos;
    while (end < n && value[end] != ',') {
      ++end;
    }
    size_t trimmedEnd = end;
    while (trimmedEnd > pos &&
           (value[trimmedEnd - 1] == ' ' || value[trimmedEnd - 1] == '\t' ||
            value[trimmedEnd - 1] == '\r' || value[trimmedEnd - 1] == '\n')) {
      --trimmedEnd;
    }
    size_t trimmedStart = pos;
    while (trimmedStart < trimmedEnd &&
           (value[trimmedStart] == ' ' || value[trimmedStart] == '\t')) {
      ++trimmedStart;
    }
    if (EqualsIgnoreCase(value.substr(trimmedStart, trimmedEnd - trimmedStart),
                         token)) {
      return true;
    }
    pos = (end < n) ? end + 1 : n;
  }
  return false;
}

std::string_view TrimHttpWhitespace(std::string_view s) noexcept {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
    s.remove_prefix(1);
  }
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
    s.remove_suffix(1);
  }
  return s;
}

//-----------------------------------------------------------------------------
// HttpHeaderArray <private> helpers
//-----------------------------------------------------------------------------

ptrdiff_t HttpHeaderArray::LookupEntry(const HeaderAtom& header,
                                       const Entry** outEntry) const {
  for (size_t i = 0; i < mHeaders.size(); ++i) {
    if (mHeaders[i].header == header &&
        mHeaders[i].variety != HeaderVariety::eVarietyResponseNetOriginal) {
      if (outEntry) {
        *outEntry = &mHeaders[i];
      }
      return static_cast<ptrdiff_t>(i);
    }
  }
  return -1;
}

ptrdiff_t HttpHeaderArray::LookupEntry(const HeaderAtom& header,
                                       Entry** outEntry) {
  for (size_t i = 0; i < mHeaders.size(); ++i) {
    if (mHeaders[i].header == header &&
        mHeaders[i].variety != HeaderVariety::eVarietyResponseNetOriginal) {
      if (outEntry) {
        *outEntry = &mHeaders[i];
      }
      return static_cast<ptrdiff_t>(i);
    }
  }
  return -1;
}

bool HttpHeaderArray::IsIgnoreMultipleHeader(const HeaderAtom& header) {
  // RFC 6797 §8: если получено несколько заголовков STS, обрабатывается только
  // первый.
  return header == headers::Strict_Transport_Security;
}

bool HttpHeaderArray::IsSingletonHeader(const HeaderAtom& header) {
  return header == headers::Content_Type ||
         header == headers::Content_Disposition ||
         header == headers::Content_Length ||
         header == headers::User_Agent || header == headers::Referer ||
         header == headers::Host || header == headers::Authorization ||
         header == headers::Proxy_Authorization ||
         header == headers::If_Modified_Since ||
         header == headers::If_Unmodified_Since || header == headers::From ||
         header == headers::Location || header == headers::Max_Forwards ||
         header == headers::GlobalPrivacyControl ||
         IsIgnoreMultipleHeader(header);
}

bool HttpHeaderArray::IsSuspectDuplicateHeader(const HeaderAtom& header) {
  return header == headers::Content_Length ||
         header == headers::Content_Disposition ||
         header == headers::Location;
}

void HttpHeaderArray::RemoveDuplicateHeaderValues(std::string_view headerValue,
                                                  std::string& result) {
  std::optional<std::string_view> candidate;
  size_t pos = 0;
  const size_t n = headerValue.size();
  while (pos <= n) {
    size_t comma = headerValue.find(',', pos);
    std::string_view token = (comma == std::string_view::npos)
                                 ? headerValue.substr(pos)
                                 : headerValue.substr(pos, comma - pos);
    token = TrimHttpWhitespace(token);
    if (!candidate.has_value()) {
      candidate = token;
    } else if (*candidate != token) {
      result.assign(headerValue);
      return;
    }
    if (comma == std::string_view::npos) {
      break;
    }
    pos = comma + 1;
  }
  if (candidate.has_value()) {
    result.assign(*candidate);
  } else {
    result.assign(headerValue);
  }
}

HttpStatus HttpHeaderArray::MergeHeader(const HeaderAtom& header, Entry* entry,
                                        std::string_view value,
                                        HeaderVariety variety) {
  // Пустое значение X-Frame-Options всё равно имеет эффект, поэтому сохраняется.
  if (value.empty() && header != headers::X_Frame_Options) {
    return HttpStatus::Ok;
  }

  auto appendSeparator = [&header](std::string& s) {
    if (header == headers::Set_Cookie ||
        header == headers::WWW_Authenticate ||
        header == headers::Proxy_Authenticate) {
      s.push_back('\n');
    } else {
      s.append(", ");
    }
  };

  if (entry->variety == HeaderVariety::eVarietyResponseNetOriginalAndResponse) {
    entry->variety = HeaderVariety::eVarietyResponseNetOriginal;
    // Копируем поля до SetHeaderInternal, так как push_back может
    // инвалидировать указатель entry.
    std::string headerNameOriginal = entry->headerNameOriginal;
    std::string newValue = entry->value;
    if (!newValue.empty() || header == headers::X_Frame_Options) {
      appendSeparator(newValue);
    }
    newValue.append(value);
    return SetHeaderInternal(header, headerNameOriginal, newValue,
                             HeaderVariety::eVarietyResponse);
  }

  if (!entry->value.empty() || header == headers::X_Frame_Options) {
    appendSeparator(entry->value);
  }
  entry->value.append(value);
  entry->variety = variety;
  return HttpStatus::Ok;
}

HttpStatus HttpHeaderArray::SetHeaderInternal(const HeaderAtom& header,
                                              std::string_view headerName,
                                              std::string_view value,
                                              HeaderVariety variety) {
  // Защита от расщепления заголовков (CRLF-инъекций) на уровне хранилища.
  // Для Set-Cookie / WWW-Authenticate / Proxy-Authenticate внутренний '\n'
  // используется MergeHeader как разделитель нескольких заголовков (как в Gecko);
  // внешние SetHeader/SetHeaderFromNet предварительно проверяют каждое значение
  // через IsValidHeaderValue.
  const bool multiLineAllowed =
      (header == headers::Set_Cookie || header == headers::WWW_Authenticate ||
       header == headers::Proxy_Authenticate);
  if (multiLineAllowed) {
    for (unsigned char c : value) {
      if (c == '\r' || c == '\0') {
        return HttpStatus::IllegalValue;
      }
    }
  } else if (!IsValidHeaderValue(value)) {
    return HttpStatus::IllegalValue;
  }
  if (!headerName.empty() && !EqualsIgnoreCase(headerName, header.val())) {
    if (!IsValidToken(headerName)) {
      return HttpStatus::IllegalValue;
    }
  }
  Entry entry;
  entry.header = header;
  // Исходное имя сохраняется, только если оно отличается от канонического имени
  // атома (как в nsHttpHeaderArray::SetHeader_internal).
  if (!headerName.empty() && headerName != header.val()) {
    entry.headerNameOriginal.assign(headerName);
  }
  entry.value.assign(value);
  entry.variety = variety;
  mHeaders.push_back(std::move(entry));
  return HttpStatus::Ok;
}

//-----------------------------------------------------------------------------
// HttpHeaderArray <public>
//-----------------------------------------------------------------------------

HttpStatus HttpHeaderArray::SetHeader(std::string_view headerName,
                                      std::string_view value, bool merge,
                                      HeaderVariety variety) {
  if (!IsValidToken(headerName)) {
    return HttpStatus::IllegalValue;
  }
  if (!IsValidHeaderValue(value)) {
    return HttpStatus::IllegalValue;
  }
  // Принимаем HeaderAtom по строке без висячих ссылок: HeaderAtom владеет копией.
  HeaderAtom atom(headerName);
  return SetHeader(atom, headerName, value, merge, variety);
}

HttpStatus HttpHeaderArray::SetHeader(const HeaderAtom& header,
                                      std::string_view value, bool merge,
                                      HeaderVariety variety) {
  return SetHeader(header, std::string_view{}, value, merge, variety);
}

HttpStatus HttpHeaderArray::SetHeader(const HeaderAtom& header,
                                      std::string_view headerName,
                                      std::string_view value, bool merge,
                                      HeaderVariety variety) {
  if (header.IsEmpty() || !IsValidToken(header.val())) {
    return HttpStatus::IllegalValue;
  }
  if (!IsValidHeaderValue(value)) {
    return HttpStatus::IllegalValue;
  }

  Entry* entry = nullptr;
  ptrdiff_t index = LookupEntry(header, &entry);

  // Пустое значение без объединения удаляет существующий заголовок, если только
  // это не X-Frame-Options или принудительная перезапись ответа.
  if (value.empty() && header != headers::X_Frame_Options &&
      variety != HeaderVariety::eVarietyResponseOverride) {
    if (!merge && entry) {
      if (entry->variety ==
          HeaderVariety::eVarietyResponseNetOriginalAndResponse) {
        entry->variety = HeaderVariety::eVarietyResponseNetOriginal;
      } else if (index >= 0) {
        mHeaders.erase(mHeaders.begin() + index);
      }
    }
    return HttpStatus::Ok;
  }

  if (variety == HeaderVariety::eVarietyRequestEnforceDefault) {
    variety = HeaderVariety::eVarietyRequestDefault;
  }
  if (!entry) {
    return SetHeaderInternal(header, headerName, value, variety);
  }
  if (merge && !IsSingletonHeader(header)) {
    return MergeHeader(header, entry, value, variety);
  }
  if (!IsIgnoreMultipleHeader(header)) {
    if (entry->variety ==
        HeaderVariety::eVarietyResponseNetOriginalAndResponse) {
      entry->variety = HeaderVariety::eVarietyResponseNetOriginal;
      return SetHeaderInternal(header, headerName, value, variety);
    }
    entry->value.assign(value);
    entry->variety = variety;
  }
  return HttpStatus::Ok;
}

HttpStatus HttpHeaderArray::SetEmptyHeader(std::string_view headerName,
                                           HeaderVariety variety) {
  if (!IsValidToken(headerName)) {
    return HttpStatus::IllegalValue;
  }
  HeaderAtom header(headerName);
  Entry* entry = nullptr;
  LookupEntry(header, &entry);

  if (entry &&
      entry->variety != HeaderVariety::eVarietyResponseNetOriginalAndResponse) {
    entry->value.clear();
    return HttpStatus::Ok;
  }
  if (entry) {
    entry->variety = HeaderVariety::eVarietyResponseNetOriginal;
  }
  return SetHeaderInternal(header, headerName, std::string_view{}, variety);
}

HttpStatus HttpHeaderArray::SetHeaderFromNet(const HeaderAtom& header,
                                             std::string_view headerNameOriginal,
                                             std::string_view value,
                                             bool response) {
  if (header.IsEmpty() || !IsValidToken(header.val())) {
    return HttpStatus::IllegalValue;
  }
  if (!IsValidHeaderValue(value)) {
    return HttpStatus::IllegalValue;
  }

  Entry* entry = nullptr;
  LookupEntry(header, &entry);

  if (!entry) {
    HeaderVariety variety =
        response ? HeaderVariety::eVarietyResponseNetOriginalAndResponse
                 : HeaderVariety::eVarietyRequestOverride;
    return SetHeaderInternal(header, headerNameOriginal, value, variety);
  }

  if (!IsSingletonHeader(header)) {
    HeaderVariety variety = response ? HeaderVariety::eVarietyResponse
                                     : HeaderVariety::eVarietyRequestOverride;
    HttpStatus rv = MergeHeader(header, entry, value, variety);
    if (!Succeeded(rv)) {
      return rv;
    }
    if (response) {
      return SetHeaderInternal(header, headerNameOriginal, value,
                               HeaderVariety::eVarietyResponseNetOriginal);
    }
    return HttpStatus::Ok;
  }

  if (!IsIgnoreMultipleHeader(header)) {
    if (header == headers::Content_Length) {
      // Специальная обработка Content-Length: допускаем только идентичные
      // значения (в т.ч. "X, X, X"), различающиеся отвергаем как smuggling.
      std::string headerValue;
      RemoveDuplicateHeaderValues(value, headerValue);
      std::string entryValue;
      RemoveDuplicateHeaderValues(entry->value, entryValue);
      if (entryValue != headerValue) {
        return HttpStatus::CorruptedContent;
      }
    } else if (entry->value != value) {
      if (IsSuspectDuplicateHeader(header)) {
        return HttpStatus::CorruptedContent;
      }
      // Неподозрительные неперечислимые дубликаты молча отбрасываются.
    }
    if (response) {
      return SetHeaderInternal(header, headerNameOriginal, value,
                               HeaderVariety::eVarietyResponseNetOriginal);
    }
  }

  return HttpStatus::Ok;
}

HttpStatus HttpHeaderArray::SetResponseHeaderFromCache(
    const HeaderAtom& header, std::string_view headerNameOriginal,
    std::string_view value, HeaderVariety variety) {
  if (variety == HeaderVariety::eVarietyResponseNetOriginal) {
    return SetHeaderInternal(header, headerNameOriginal, value,
                             HeaderVariety::eVarietyResponseNetOriginal);
  }
  for (auto& entry : mHeaders) {
    if (entry.header == header && entry.value == value) {
      entry.variety = HeaderVariety::eVarietyResponseNetOriginalAndResponse;
      return HttpStatus::Ok;
    }
  }
  return SetHeaderInternal(header, headerNameOriginal, value,
                           HeaderVariety::eVarietyResponse);
}

void HttpHeaderArray::ClearHeader(const HeaderAtom& header) {
  Entry* entry = nullptr;
  ptrdiff_t index = LookupEntry(header, &entry);
  if (entry) {
    if (entry->variety ==
        HeaderVariety::eVarietyResponseNetOriginalAndResponse) {
      entry->variety = HeaderVariety::eVarietyResponseNetOriginal;
    } else if (index >= 0) {
      mHeaders.erase(mHeaders.begin() + index);
    }
  }
}

std::string_view HttpHeaderArray::PeekHeader(const HeaderAtom& header) const {
  const Entry* entry = nullptr;
  LookupEntry(header, &entry);
  return entry ? std::string_view(entry->value) : std::string_view{};
}

std::optional<std::string_view> HttpHeaderArray::FindHeader(
    const HeaderAtom& header) const {
  const Entry* entry = nullptr;
  LookupEntry(header, &entry);
  if (!entry) {
    return std::nullopt;
  }
  return std::string_view(entry->value);
}

HttpStatus HttpHeaderArray::GetHeader(const HeaderAtom& header,
                                      std::string& result) const {
  const Entry* entry = nullptr;
  LookupEntry(header, &entry);
  if (!entry) {
    return HttpStatus::NotAvailable;
  }
  result = entry->value;
  return HttpStatus::Ok;
}

HttpStatus HttpHeaderArray::GetOriginalHeader(
    const HeaderAtom& header, const VisitorCallback& callback) const {
  if (!callback) {
    return HttpStatus::Error;
  }
  HttpStatus rv = HttpStatus::NotAvailable;
  for (const auto& entry : mHeaders) {
    if (entry.header != header) {
      continue;
    }
    if (entry.variety == HeaderVariety::eVarietyResponse ||
        entry.variety == HeaderVariety::eVarietyResponseOverride) {
      continue;
    }
    std::string_view hdr = entry.headerNameOriginal.empty()
                               ? entry.header.val()
                               : std::string_view(entry.headerNameOriginal);
    rv = HttpStatus::Ok;
    HttpStatus cbRv = callback(hdr, entry.value);
    if (!Succeeded(cbRv)) {
      return cbRv;
    }
  }
  return rv;
}

bool HttpHeaderArray::FindHeaderValue(const HeaderAtom& header,
                                      std::string_view value) const {
  const Entry* entry = nullptr;
  LookupEntry(header, &entry);
  if (!entry) {
    return false;
  }
  return FindToken(entry->value, value);
}

bool HttpHeaderArray::HasHeaderValue(const HeaderAtom& header,
                                     std::string_view value) const {
  return FindHeaderValue(header, value);
}

bool HttpHeaderArray::HasHeader(const HeaderAtom& header) const {
  const Entry* entry = nullptr;
  LookupEntry(header, &entry);
  return entry != nullptr;
}

HttpStatus HttpHeaderArray::VisitHeaders(VisitorFilter filter,
                                         const VisitorCallback& callback) const {
  if (!callback) {
    return HttpStatus::Error;
  }
  for (const auto& entry : mHeaders) {
    if (filter == VisitorFilter::eFilterSkipDefault &&
        entry.variety == HeaderVariety::eVarietyRequestDefault) {
      continue;
    }
    if (filter == VisitorFilter::eFilterResponse &&
        entry.variety == HeaderVariety::eVarietyResponseNetOriginal) {
      continue;
    }
    if (filter == VisitorFilter::eFilterResponseOriginal &&
        entry.variety == HeaderVariety::eVarietyResponse) {
      continue;
    }
    std::string_view hdr = entry.headerNameOriginal.empty()
                               ? entry.header.val()
                               : std::string_view(entry.headerNameOriginal);
    HttpStatus rv = callback(hdr, entry.value);
    if (!Succeeded(rv)) {
      return rv;
    }
  }
  return HttpStatus::Ok;
}

bool HttpHeaderArray::ParseHeaderLine(std::string_view line, HeaderAtom* hdr,
                                      std::string* headerNameOriginal,
                                      std::string* value) {
  // RFC 9110 §5.1:
  //   field-line = field-name ":" OWS field-value OWS
  size_t colon = line.find(':');
  if (colon == std::string_view::npos) {
    return false;
  }
  std::string_view namePart = line.substr(0, colon);
  if (!IsValidToken(namePart)) {
    return false;
  }
  std::string_view valPart = TrimHttpWhitespace(line.substr(colon + 1));
  if (!IsValidHeaderValue(valPart)) {
    return false;
  }

  if (hdr) {
    *hdr = HeaderAtom(namePart);
  }
  if (headerNameOriginal) {
    headerNameOriginal->assign(namePart);
  }
  if (value) {
    value->assign(valPart);
  }
  return true;
}

void HttpHeaderArray::Flatten(std::string& buf, bool pruneProxyHeaders,
                              bool pruneTransients) const {
  auto shouldInclude = [&](const Entry& entry) {
    if (entry.variety == HeaderVariety::eVarietyResponseNetOriginal) {
      return false;
    }
    if (pruneProxyHeaders && (entry.header == headers::Proxy_Authorization ||
                              entry.header == headers::Proxy_Connection)) {
      return false;
    }
    if (pruneTransients &&
        (entry.value.empty() || entry.header == headers::Connection ||
         entry.header == headers::Proxy_Connection ||
         entry.header == headers::Keep_Alive ||
         entry.header == headers::WWW_Authenticate ||
         entry.header == headers::Proxy_Authenticate ||
         entry.header == headers::Trailer ||
         entry.header == headers::Transfer_Encoding ||
         entry.header == headers::Upgrade ||
         entry.header == headers::Set_Cookie)) {
      return false;
    }
    return true;
  };

  for (const auto& entry : mHeaders) {
    if (!shouldInclude(entry)) {
      continue;
    }
    if (entry.headerNameOriginal.empty()) {
      buf.append(entry.header.val());
    } else {
      buf.append(entry.headerNameOriginal);
    }
    buf.append(": ");
    buf.append(entry.value);
    buf.append("\r\n");
  }
}

void HttpHeaderArray::FlattenOriginalHeader(std::string& buf) const {
  for (const auto& entry : mHeaders) {
    if (entry.variety == HeaderVariety::eVarietyResponse) {
      continue;
    }
    if (entry.headerNameOriginal.empty()) {
      buf.append(entry.header.val());
    } else {
      buf.append(entry.headerNameOriginal);
    }
    buf.append(": ");
    buf.append(entry.value);
    buf.append("\r\n");
  }
}

}  // namespace network::http
