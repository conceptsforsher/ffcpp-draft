/* MPL 2.0 - security/cors_sri
 *
 * Реализация CORS (WHATWG Fetch / netwerk/protocol/http/nsCORSListenerProxy.cpp)
 * и Subresource Integrity (W3C SRI / dom/security/SRICheck.cpp).
 */
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "security/origin.hpp"
#include "security/webcrypto.hpp"

namespace security {

//-----------------------------------------------------------------------------
// CORS (Cross-Origin Resource Sharing)
//-----------------------------------------------------------------------------

enum class CredentialsMode : uint8_t {
  Omit = 0,
  SameOrigin,
  Include,
};

struct CorsRequestInfo {
  Origin requestOrigin;
  std::string targetUrl;
  std::string method{"GET"};
  CredentialsMode credentials{CredentialsMode::SameOrigin};
  std::vector<std::pair<std::string, std::string>> headers;
};

struct CorsCheckResult {
  bool allowed{false};
  bool needsPreflight{false};
  std::vector<std::string> exposedHeaders;
  std::string error;
};

bool IsCorsSafelistedMethod(std::string_view method);
bool IsCorsSafelistedRequestHeader(std::string_view name, std::string_view value);
bool NeedsCorsPreflight(const CorsRequestInfo& req);

// Проверка CORS-заголовков фактического ответа сервера.
CorsCheckResult ValidateCorsResponse(
    const CorsRequestInfo& req,
    const std::vector<std::pair<std::string, std::string>>& responseHeaders);

// Проверка ответа на OPTIONS preflight-запрос (возвращает maxAgeSeconds >= 0 при успехе).
struct CorsPreflightResult {
  bool allowed{false};
  int64_t maxAgeSeconds{0};
  std::string error;
};

CorsPreflightResult ValidateCorsPreflightResponse(
    const CorsRequestInfo& req,
    uint16_t statusCode,
    const std::vector<std::pair<std::string, std::string>>& responseHeaders);

// Кэш успешных preflight-проверок (аналог nsCORSPreflightCache).
class CorsPreflightCache {
 public:
  void put(const Origin& origin, std::string_view url,
           CredentialsMode credentials,
           const std::vector<std::string>& allowedMethods,
           const std::vector<std::string>& allowedHeaders,
           int64_t nowSec, int64_t maxAgeSec);

  bool matches(const CorsRequestInfo& req, int64_t nowSec) const;
  void clear() noexcept { mEntries.clear(); }

 private:
  struct Entry {
    std::vector<std::string> methods;
    std::vector<std::string> headers;
    int64_t expiresAt{0};
  };
  std::unordered_map<std::string, Entry> mEntries;
};

//-----------------------------------------------------------------------------
// SRI (Subresource Integrity — W3C SRI / dom/security/SRICheck.cpp)
//-----------------------------------------------------------------------------

struct SriHashEntry {
  crypto::HashAlgorithm algorithm{crypto::HashAlgorithm::Sha256};
  std::string base64Digest;
};

struct SriCheckResult {
  bool valid{true};
  std::string matchedAlgorithm;
  std::string error;
};

// Парсинг атрибута integrity="sha256-... sha384-... sha512-...".
std::vector<SriHashEntry> ParseIntegrityMetadata(std::string_view integrityAttr);

// Проверка байтов ресурса против атрибута integrity (выбираются сильнейшие хеши,
// сравнение выполняется за постоянное время).
SriCheckResult VerifySubresourceIntegrity(std::string_view integrityAttr,
                                          const uint8_t* data, size_t size);
SriCheckResult VerifySubresourceIntegrity(std::string_view integrityAttr,
                                          std::string_view payload);

// Утилита генерации валидного значения integrity (например "sha256-...").
std::string ComputeIntegrityAttribute(crypto::HashAlgorithm alg,
                                      std::string_view payload);

}  // namespace security
