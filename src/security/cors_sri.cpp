/* MPL 2.0 - security/cors_sri
 *
 * Реализация CORS (WHATWG Fetch / nsCORSListenerProxy) и Subresource Integrity
 * (W3C SRI / dom/security/SRICheck.cpp).
 */
#include "security/cors_sri.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace security {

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

std::string_view TrimAscii(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
    s.remove_prefix(1);
  }
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
    s.remove_suffix(1);
  }
  return s;
}

std::vector<std::string> SplitCommaList(std::string_view s) {
  std::vector<std::string> out;
  size_t pos = 0;
  while (pos <= s.size()) {
    size_t comma = s.find(',', pos);
    std::string_view part = (comma == std::string_view::npos)
                                ? s.substr(pos)
                                : s.substr(pos, comma - pos);
    part = TrimAscii(part);
    if (!part.empty()) out.emplace_back(part);
    if (comma == std::string_view::npos) break;
    pos = comma + 1;
  }
  return out;
}

std::string FindHeaderValues(
    const std::vector<std::pair<std::string, std::string>>& headers,
    std::string_view lowerName) {
  std::string joined;
  for (const auto& [k, v] : headers) {
    if (ToLowerAscii(k) == lowerName) {
      if (!joined.empty()) joined += ", ";
      joined += v;
    }
  }
  return joined;
}

int AlgorithmStrength(crypto::HashAlgorithm alg) noexcept {
  switch (alg) {
    case crypto::HashAlgorithm::Sha512: return 3;
    case crypto::HashAlgorithm::Sha384: return 2;
    case crypto::HashAlgorithm::Sha256: return 1;
    case crypto::HashAlgorithm::Sha1: return 0;
  }
  return 0;
}

std::string AlgorithmPrefix(crypto::HashAlgorithm alg) {
  switch (alg) {
    case crypto::HashAlgorithm::Sha512: return "sha512";
    case crypto::HashAlgorithm::Sha384: return "sha384";
    case crypto::HashAlgorithm::Sha256: return "sha256";
    case crypto::HashAlgorithm::Sha1: return "sha1";
  }
  return "sha256";
}

}  // namespace

//-----------------------------------------------------------------------------
// CORS
//-----------------------------------------------------------------------------

bool IsCorsSafelistedMethod(std::string_view method) {
  std::string up = ToUpperAscii(method);
  return up == "GET" || up == "HEAD" || up == "POST";
}

bool IsCorsSafelistedRequestHeader(std::string_view name, std::string_view value) {
  if (value.size() > 128) return false;
  std::string low = ToLowerAscii(name);
  if (low == "accept" || low == "accept-language" || low == "content-language") {
    return true;
  }
  if (low == "content-type") {
    // Выделяем MIME-тип до ';'
    auto semi = value.find(';');
    std::string mime = ToLowerAscii(TrimAscii(
        semi == std::string_view::npos ? value : value.substr(0, semi)));
    return mime == "application/x-www-form-urlencoded" ||
           mime == "multipart/form-data" || mime == "text/plain";
  }
  return false;
}

bool NeedsCorsPreflight(const CorsRequestInfo& req) {
  Origin targetOrigin = Origin::fromUrl(req.targetUrl);
  if (req.requestOrigin.isSameOrigin(targetOrigin)) return false;
  if (!IsCorsSafelistedMethod(req.method)) return true;
  for (const auto& [k, v] : req.headers) {
    if (!IsCorsSafelistedRequestHeader(k, v)) return true;
  }
  return false;
}

CorsCheckResult ValidateCorsResponse(
    const CorsRequestInfo& req,
    const std::vector<std::pair<std::string, std::string>>& responseHeaders) {
  CorsCheckResult res;
  Origin targetOrigin = Origin::fromUrl(req.targetUrl);

  // Same-origin запросы всегда разрешены без CORS-заголовков
  if (req.requestOrigin.isSameOrigin(targetOrigin)) {
    res.allowed = true;
    return res;
  }

  res.needsPreflight = NeedsCorsPreflight(req);
  std::string acao = FindHeaderValues(responseHeaders, "access-control-allow-origin");
  std::string acac = FindHeaderValues(responseHeaders, "access-control-allow-credentials");
  std::string aceh = FindHeaderValues(responseHeaders, "access-control-expose-headers");

  acao = std::string(TrimAscii(acao));
  acac = std::string(TrimAscii(acac));

  if (acao.empty()) {
    res.allowed = false;
    res.error = "Missing Access-Control-Allow-Origin header";
    return res;
  }

  std::string serializedOrigin = req.requestOrigin.serialize();

  // WHATWG Fetch §4.9: при credentials: include wildcard '*' запрещён!
  if (req.credentials == CredentialsMode::Include) {
    if (acao == "*") {
      res.allowed = false;
      res.error = "Wildcard Access-Control-Allow-Origin is forbidden with credentials: include";
      return res;
    }
    if (acao != serializedOrigin) {
      res.allowed = false;
      res.error = "Access-Control-Allow-Origin does not match request origin";
      return res;
    }
    if (acac != "true") {
      res.allowed = false;
      res.error = "Missing Access-Control-Allow-Credentials: true";
      return res;
    }
  } else {
    if (acao != "*" && acao != serializedOrigin) {
      res.allowed = false;
      res.error = "Access-Control-Allow-Origin mismatch";
      return res;
    }
  }

  res.allowed = true;
  if (!aceh.empty()) {
    for (auto& h : SplitCommaList(aceh)) {
      res.exposedHeaders.push_back(ToLowerAscii(h));
    }
  }
  return res;
}

CorsPreflightResult ValidateCorsPreflightResponse(
    const CorsRequestInfo& req,
    uint16_t statusCode,
    const std::vector<std::pair<std::string, std::string>>& responseHeaders) {
  CorsPreflightResult res;
  if (statusCode < 200 || statusCode > 299) {
    res.allowed = false;
    res.error = "CORS preflight did not return 2xx ok status";
    return res;
  }

  // Сначала проверяем базовый CORS (ACAO + ACAC)
  auto baseCheck = ValidateCorsResponse(req, responseHeaders);
  if (!baseCheck.allowed) {
    res.allowed = false;
    res.error = baseCheck.error;
    return res;
  }

  // Проверка Access-Control-Allow-Methods
  std::string acam = FindHeaderValues(responseHeaders, "access-control-allow-methods");
  std::string reqMethod = ToUpperAscii(req.method);
  if (!IsCorsSafelistedMethod(reqMethod)) {
    bool methodOk = false;
    for (const auto& m : SplitCommaList(acam)) {
      if ((m == "*" && req.credentials != CredentialsMode::Include) ||
          ToUpperAscii(m) == reqMethod) {
        methodOk = true;
        break;
      }
    }
    if (!methodOk) {
      res.allowed = false;
      res.error = "Method not allowed by Access-Control-Allow-Methods";
      return res;
    }
  }

  // Проверка Access-Control-Allow-Headers для всех не-safelisted заголовков запроса
  std::string acah = FindHeaderValues(responseHeaders, "access-control-allow-headers");
  auto allowedHdrs = SplitCommaList(acah);
  for (auto& h : allowedHdrs) h = ToLowerAscii(h);

  for (const auto& [k, v] : req.headers) {
    if (IsCorsSafelistedRequestHeader(k, v)) continue;
    std::string lowK = ToLowerAscii(k);
    bool hdrOk = false;
    for (const auto& ah : allowedHdrs) {
      if ((ah == "*" && req.credentials != CredentialsMode::Include &&
           lowK != "authorization") ||
          ah == lowK) {
        hdrOk = true;
        break;
      }
    }
    if (!hdrOk) {
      res.allowed = false;
      res.error = "Request header not allowed by Access-Control-Allow-Headers: " + k;
      return res;
    }
  }

  // Access-Control-Max-Age (в Firefox ограничен 86400 сек)
  std::string maxAgeStr = FindHeaderValues(responseHeaders, "access-control-max-age");
  if (!maxAgeStr.empty()) {
    long val = std::strtol(maxAgeStr.c_str(), nullptr, 10);
    if (val > 0) {
      res.maxAgeSeconds = std::min<int64_t>(val, 86400);
    }
  }

  res.allowed = true;
  return res;
}

void CorsPreflightCache::put(const Origin& origin, std::string_view url,
                             CredentialsMode credentials,
                             const std::vector<std::string>& allowedMethods,
                             const std::vector<std::string>& allowedHeaders,
                             int64_t nowSec, int64_t maxAgeSec) {
  if (maxAgeSec <= 0) return;
  std::string key = origin.serialize() + "|" + std::string(url) + "|" +
                    std::to_string(static_cast<int>(credentials));
  Entry e;
  for (const auto& m : allowedMethods) e.methods.push_back(ToUpperAscii(m));
  for (const auto& h : allowedHeaders) e.headers.push_back(ToLowerAscii(h));
  e.expiresAt = nowSec + std::min<int64_t>(maxAgeSec, 86400);
  mEntries[std::move(key)] = std::move(e);
}

bool CorsPreflightCache::matches(const CorsRequestInfo& req, int64_t nowSec) const {
  std::string key = req.requestOrigin.serialize() + "|" + req.targetUrl + "|" +
                    std::to_string(static_cast<int>(req.credentials));
  auto it = mEntries.find(key);
  if (it == mEntries.end()) return false;
  if (nowSec >= it->second.expiresAt) return false;

  std::string reqMethod = ToUpperAscii(req.method);
  if (!IsCorsSafelistedMethod(reqMethod)) {
    if (std::find(it->second.methods.begin(), it->second.methods.end(), reqMethod) ==
        it->second.methods.end()) {
      return false;
    }
  }
  for (const auto& [k, v] : req.headers) {
    if (IsCorsSafelistedRequestHeader(k, v)) continue;
    std::string lowK = ToLowerAscii(k);
    if (std::find(it->second.headers.begin(), it->second.headers.end(), lowK) ==
        it->second.headers.end()) {
      return false;
    }
  }
  return true;
}

//-----------------------------------------------------------------------------
// SRI (Subresource Integrity — W3C SRI §3.3)
//-----------------------------------------------------------------------------

std::vector<SriHashEntry> ParseIntegrityMetadata(std::string_view integrityAttr) {
  std::vector<SriHashEntry> entries;
  size_t i = 0;
  while (i < integrityAttr.size()) {
    while (i < integrityAttr.size() &&
           std::isspace(static_cast<unsigned char>(integrityAttr[i]))) {
      ++i;
    }
    size_t st = i;
    while (i < integrityAttr.size() &&
           !std::isspace(static_cast<unsigned char>(integrityAttr[i]))) {
      ++i;
    }
    if (i == st) break;
    std::string_view tok = integrityAttr.substr(st, i - st);
    // Отрезаем опциональные SRI-опции после '?' (например sha256-abc?ct=text/js)
    if (auto q = tok.find('?'); q != std::string_view::npos) {
      tok = tok.substr(0, q);
    }
    auto dash = tok.find('-');
    if (dash == std::string_view::npos || dash + 1 >= tok.size()) continue;
    std::string algStr = ToLowerAscii(tok.substr(0, dash));
    std::string digest(tok.substr(dash + 1));

    if (algStr == "sha256") {
      entries.push_back({crypto::HashAlgorithm::Sha256, std::move(digest)});
    } else if (algStr == "sha384") {
      entries.push_back({crypto::HashAlgorithm::Sha384, std::move(digest)});
    } else if (algStr == "sha512") {
      entries.push_back({crypto::HashAlgorithm::Sha512, std::move(digest)});
    }
  }
  return entries;
}

SriCheckResult VerifySubresourceIntegrity(std::string_view integrityAttr,
                                          const uint8_t* data, size_t size) {
  SriCheckResult res;
  auto entries = ParseIntegrityMetadata(integrityAttr);
  // Согласно W3C SRI §3.3.3: если не найдено ни одного поддерживаемого хеша,
  // проверка не блокирует ресурс (forward-compatibility для будущих алгоритмов).
  if (entries.empty()) {
    res.valid = true;
    return res;
  }

  // Находим максимальную криптостойкость среди указанных хешей (sha512 > sha384 > sha256)
  int maxStrength = 0;
  for (const auto& e : entries) {
    maxStrength = std::max(maxStrength, AlgorithmStrength(e.algorithm));
  }

  // Проверяем все записи максимальной стойкости (достаточно совпадения хотя бы одной)
  std::vector<uint8_t> computed;
  bool computedReady = false;
  crypto::HashAlgorithm activeAlg = crypto::HashAlgorithm::Sha256;

  for (const auto& e : entries) {
    if (AlgorithmStrength(e.algorithm) != maxStrength) continue;
    if (!computedReady) {
      activeAlg = e.algorithm;
      computed = crypto::Digest(activeAlg, data, size);
      computedReady = true;
    }
    auto expectedBytes = crypto::Base64Decode(e.base64Digest);
    if (expectedBytes && crypto::ConstantTimeEqual(computed, *expectedBytes)) {
      res.valid = true;
      res.matchedAlgorithm = AlgorithmPrefix(activeAlg);
      return res;
    }
  }

  res.valid = false;
  res.error = "Subresource Integrity mismatch for strongest algorithm " +
              AlgorithmPrefix(activeAlg);
  return res;
}

SriCheckResult VerifySubresourceIntegrity(std::string_view integrityAttr,
                                          std::string_view payload) {
  return VerifySubresourceIntegrity(
      integrityAttr, reinterpret_cast<const uint8_t*>(payload.data()),
      payload.size());
}

std::string ComputeIntegrityAttribute(crypto::HashAlgorithm alg,
                                      std::string_view payload) {
  auto hash = crypto::Digest(alg, payload);
  return AlgorithmPrefix(alg) + "-" + crypto::Base64Encode(hash);
}

}  // namespace security
