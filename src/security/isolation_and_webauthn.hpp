/* MPL 2.0 - security/isolation_and_webauthn
 *
 * Реализация современных механизмов изоляции и аутентификации Mozilla Firefox 130:
 *   1. Cross-Origin Isolation: COOP (Cross-Origin-Opener-Policy),
 *      COEP (Cross-Origin-Embedder-Policy), CORP (Cross-Origin-Resource-Policy)
 *      — аналог dom/security/nsContentSecurityUtils.cpp и netwerk/protocol/http/
 *   2. Permissions-Policy (W3C Permissions Policy — аналог dom/security/featurepolicy/)
 *   3. WebAuthn Level 2 / FIDO2 (CTAP2 программный аутентификатор поверх
 *      OpenSSL ECDSA P-256 + RFC 8949 CBOR COSE Key & Attestation Object —
 *      аналог dom/webauthn/WebAuthnManager.cpp)
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "security/origin.hpp"

namespace security {

//-----------------------------------------------------------------------------
// 1. Cross-Origin-Opener-Policy (COOP) / COEP / CORP
//-----------------------------------------------------------------------------

enum class CrossOriginOpenerPolicy : uint8_t {
  UnsafeNone = 0,
  SameOriginAllowPopups,
  SameOrigin,
};

enum class CrossOriginEmbedderPolicy : uint8_t {
  UnsafeNone = 0,
  RequireCorp,
  Credentialless,
};

enum class CrossOriginResourcePolicy : uint8_t {
  None = 0,
  SameOrigin,
  SameSite,
  CrossOrigin,
};

CrossOriginOpenerPolicy ParseCoopHeader(std::string_view headerValue);
CrossOriginEmbedderPolicy ParseCoepHeader(std::string_view headerValue);
CrossOriginResourcePolicy ParseCorpHeader(std::string_view headerValue);

// Извлечение регистрируемого сайта (eTLD+1) для проверок same-site (CORP).
std::string ExtractSiteKey(const Origin& origin);
bool IsSameSiteOrigin(const Origin& a, const Origin& b);

struct CrossOriginIsolationState {
  CrossOriginOpenerPolicy coop{CrossOriginOpenerPolicy::UnsafeNone};
  CrossOriginEmbedderPolicy coep{CrossOriginEmbedderPolicy::UnsafeNone};

  // HTML Standard §7.2: crossOriginIsolated истинно только при
  // COOP: same-origin и COEP: require-corp | credentialless.
  bool isCrossOriginIsolated() const noexcept {
    return coop == CrossOriginOpenerPolicy::SameOrigin &&
           (coep == CrossOriginEmbedderPolicy::RequireCorp ||
            coep == CrossOriginEmbedderPolicy::Credentialless);
  }

  // Проверка CORP + COEP для подресурса (Fetch Standard §4.9).
  bool allowsSubresource(const Origin& documentOrigin,
                         const Origin& resourceOrigin,
                         CrossOriginResourcePolicy resourceCorp,
                         bool hasValidCors = false) const;

  // Требуется ли переключение Browsing Context Group при навигации (COOP).
  static bool shouldSwapBrowsingContextGroup(CrossOriginOpenerPolicy currentCoop,
                                             const Origin& currentOrigin,
                                             CrossOriginOpenerPolicy nextCoop,
                                             const Origin& nextOrigin);
};

//-----------------------------------------------------------------------------
// 2. Permissions-Policy (W3C Permissions Policy / Feature-Policy)
//-----------------------------------------------------------------------------

struct PermissionsDirective {
  bool allowAll{false};
  bool allowSelf{false};
  std::vector<std::string> allowedOrigins;
};

class PermissionsPolicy {
 public:
  // Парсинг заголовка вида:
  //   camera=(), microphone=(self), geolocation=(self "https://maps.example"), fullscreen=*
  void parseHeader(std::string_view headerValue);
  void clear() { mDirectives.clear(); }

  bool hasFeature(std::string_view feature) const;

  // Проверка разрешения функции для targetOrigin внутри документа docOrigin.
  bool isFeatureAllowed(std::string_view feature,
                        const Origin& documentOrigin,
                        const Origin& targetOrigin) const;

  std::vector<std::string> declaredFeatures() const;

 private:
  std::unordered_map<std::string, PermissionsDirective> mDirectives;
};

//-----------------------------------------------------------------------------
// 3. Минимальный RFC 8949 CBOR-кодер и WebAuthn / FIDO2 (ECDSA P-256)
//-----------------------------------------------------------------------------

namespace cbor {

void EncodeUnsigned(std::vector<uint8_t>& out, uint64_t val);
void EncodeNegative(std::vector<uint8_t>& out, int64_t val);
void EncodeBytes(std::vector<uint8_t>& out, const std::vector<uint8_t>& bytes);
void EncodeText(std::vector<uint8_t>& out, std::string_view text);
void EncodeMapHeader(std::vector<uint8_t>& out, size_t count);

}  // namespace cbor

namespace webauthn {

std::string Base64UrlEncode(const uint8_t* data, size_t len);
std::string Base64UrlEncode(const std::vector<uint8_t>& data);

struct StoredCredential {
  std::vector<uint8_t> credentialId;
  std::string rpId;
  std::vector<uint8_t> userId;
  std::string userName;
  std::string privateKeyPem;
  std::string publicKeyPem;
  std::vector<uint8_t> pubKeyX;  // 32 байта (P-256)
  std::vector<uint8_t> pubKeyY;  // 32 байта (P-256)
  uint32_t signCount{0};
};

struct CreateOptions {
  std::string rpId;
  std::string origin;
  std::vector<uint8_t> challenge;
  std::vector<uint8_t> userId;
  std::string userName;
  bool userVerification{true};
};

struct AttestationResult {
  bool ok{false};
  std::string error;
  std::vector<uint8_t> credentialId;
  std::string clientDataJson;
  std::vector<uint8_t> authenticatorData;
  std::vector<uint8_t> attestationObject;  // CBOR {fmt, attStmt, authData}
  std::string publicKeyPem;
};

struct GetOptions {
  std::string rpId;
  std::string origin;
  std::vector<uint8_t> challenge;
  std::vector<std::vector<uint8_t>> allowCredentialIds;
  bool userVerification{true};
};

struct AssertionResult {
  bool ok{false};
  std::string error;
  std::vector<uint8_t> credentialId;
  std::string clientDataJson;
  std::vector<uint8_t> authenticatorData;
  std::vector<uint8_t> signatureDer;  // ECDSA-SHA256 ASN.1 DER
  std::vector<uint8_t> userHandle;
  uint32_t signCount{0};
};

// Программный FIDO2 / CTAP2 аутентификатор на OpenSSL ECDSA P-256.
class WebAuthnAuthenticator {
 public:
  AttestationResult makeCredential(const CreateOptions& opts);
  AssertionResult getAssertion(const GetOptions& opts);

  size_t credentialCount() const noexcept { return mCredentials.size(); }
  void clear() { mCredentials.clear(); }

  // Криптографическая верификация утверждения (Relying Party side).
  static bool verifyAssertion(const std::string& publicKeyPem,
                              std::string_view expectedRpId,
                              std::string_view expectedOrigin,
                              const std::vector<uint8_t>& expectedChallenge,
                              const std::string& clientDataJson,
                              const std::vector<uint8_t>& authenticatorData,
                              const std::vector<uint8_t>& signatureDer);

 private:
  std::vector<StoredCredential> mCredentials;
};

}  // namespace webauthn
}  // namespace security
