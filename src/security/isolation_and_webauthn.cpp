/* MPL 2.0 - security/isolation_and_webauthn
 *
 * Реализация COOP / COEP / CORP, Permissions-Policy и WebAuthn / FIDO2
 * (OpenSSL ECDSA P-256 + RFC 8949 CBOR).
 */
#include "security/isolation_and_webauthn.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>

#include "security/webcrypto.hpp"

#ifdef FFCPP_HAS_OPENSSL
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/param_build.h>
#include <openssl/core_names.h>
#endif

namespace security {

namespace {

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string TrimAscii(std::string_view s) {
  size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return std::string(s.substr(a, b - a));
}

std::string StripHeaderParams(std::string_view v) {
  auto semi = v.find(';');
  if (semi != std::string_view::npos) v = v.substr(0, semi);
  return ToLowerAscii(TrimAscii(v));
}

std::string EscapeJsonStr(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 4);
  for (char c : s) {
    if (c == '"') out += "\\\"";
    else if (c == '\\') out += "\\\\";
    else out.push_back(c);
  }
  return out;
}

void AppendUint32Be(std::vector<uint8_t>& out, uint32_t v) {
  out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
  out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void AppendUint16Be(std::vector<uint8_t>& out, uint16_t v) {
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
  out.push_back(static_cast<uint8_t>(v & 0xFF));
}

}  // namespace

//-----------------------------------------------------------------------------
// 1. COOP / COEP / CORP
//-----------------------------------------------------------------------------

CrossOriginOpenerPolicy ParseCoopHeader(std::string_view headerValue) {
  std::string tok = StripHeaderParams(headerValue);
  if (tok == "same-origin") return CrossOriginOpenerPolicy::SameOrigin;
  if (tok == "same-origin-allow-popups") {
    return CrossOriginOpenerPolicy::SameOriginAllowPopups;
  }
  return CrossOriginOpenerPolicy::UnsafeNone;
}

CrossOriginEmbedderPolicy ParseCoepHeader(std::string_view headerValue) {
  std::string tok = StripHeaderParams(headerValue);
  if (tok == "require-corp") return CrossOriginEmbedderPolicy::RequireCorp;
  if (tok == "credentialless") return CrossOriginEmbedderPolicy::Credentialless;
  return CrossOriginEmbedderPolicy::UnsafeNone;
}

CrossOriginResourcePolicy ParseCorpHeader(std::string_view headerValue) {
  std::string tok = StripHeaderParams(headerValue);
  if (tok == "same-origin") return CrossOriginResourcePolicy::SameOrigin;
  if (tok == "same-site") return CrossOriginResourcePolicy::SameSite;
  if (tok == "cross-origin") return CrossOriginResourcePolicy::CrossOrigin;
  return CrossOriginResourcePolicy::None;
}

std::string ExtractSiteKey(const Origin& origin) {
  if (origin.isOpaque()) return "";
  std::string h = ToLowerAscii(origin.host);
  if (!h.empty() && h.back() == '.') h.pop_back();
  // IPv4/IPv6/localhost возвращаем целиком
  if (h == "localhost" || h.find(':') != std::string::npos) {
    return origin.scheme + "://" + h;
  }
  bool allDigitsDots = !h.empty();
  for (char c : h) {
    if (!std::isdigit(static_cast<unsigned char>(c)) && c != '.') {
      allDigitsDots = false;
      break;
    }
  }
  if (allDigitsDots) return origin.scheme + "://" + h;

  // Извлекаем eTLD+1 (две последние метки, либо три для .co.uk / .com.au / .org.uk)
  std::vector<std::string> labels;
  size_t pos = 0;
  while (pos <= h.size()) {
    size_t dot = h.find('.', pos);
    if (dot == std::string::npos) {
      labels.push_back(h.substr(pos));
      break;
    }
    labels.push_back(h.substr(pos, dot - pos));
    pos = dot + 1;
  }
  if (labels.size() <= 2) return origin.scheme + "://" + h;
  size_t keep = 2;
  const std::string& tld = labels[labels.size() - 1];
  const std::string& sld = labels[labels.size() - 2];
  if (tld.size() == 2 && (sld == "co" || sld == "com" || sld == "org" || sld == "net" || sld == "gov")) {
    keep = std::min<size_t>(3, labels.size());
  }
  std::string reg;
  for (size_t i = labels.size() - keep; i < labels.size(); ++i) {
    if (!reg.empty()) reg.push_back('.');
    reg += labels[i];
  }
  return origin.scheme + "://" + reg;
}

bool IsSameSiteOrigin(const Origin& a, const Origin& b) {
  if (a.isOpaque() || b.isOpaque()) return false;
  return ExtractSiteKey(a) == ExtractSiteKey(b);
}

bool CrossOriginIsolationState::allowsSubresource(
    const Origin& documentOrigin, const Origin& resourceOrigin,
    CrossOriginResourcePolicy resourceCorp, bool hasValidCors) const {
  bool sameOrigin = documentOrigin.sameOrigin(resourceOrigin);
  if (sameOrigin) return true;

  // 1. Явный CORP-заголовок ресурса проверяется всегда (даже без COEP)
  if (resourceCorp == CrossOriginResourcePolicy::SameOrigin) {
    return false;
  }
  if (resourceCorp == CrossOriginResourcePolicy::SameSite &&
      !IsSameSiteOrigin(documentOrigin, resourceOrigin)) {
    return false;
  }

  // 2. Если документ включил COEP: require-corp — любой кросс-оригин подресурс
  //    обязан либо иметь валидный CORS, либо CORP: cross-origin (или same-site при same-site).
  if (coep == CrossOriginEmbedderPolicy::RequireCorp) {
    if (hasValidCors) return true;
    if (resourceCorp == CrossOriginResourcePolicy::CrossOrigin) return true;
    if (resourceCorp == CrossOriginResourcePolicy::SameSite &&
        IsSameSiteOrigin(documentOrigin, resourceOrigin)) {
      return true;
    }
    return false;
  }
  return true;
}

bool CrossOriginIsolationState::shouldSwapBrowsingContextGroup(
    CrossOriginOpenerPolicy currentCoop, const Origin& currentOrigin,
    CrossOriginOpenerPolicy nextCoop, const Origin& nextOrigin) {
  if (currentCoop == CrossOriginOpenerPolicy::UnsafeNone &&
      nextCoop == CrossOriginOpenerPolicy::UnsafeNone) {
    return false;
  }
  if (currentCoop != nextCoop) return true;
  return !currentOrigin.sameOrigin(nextOrigin);
}

//-----------------------------------------------------------------------------
// 2. Permissions-Policy
//-----------------------------------------------------------------------------

void PermissionsPolicy::parseHeader(std::string_view headerValue) {
  // Разбиваем верхнеуровневые директивы по запятым (вне скобок и кавычек)
  std::vector<std::string> items;
  int paren = 0;
  bool inQuotes = false;
  size_t start = 0;
  for (size_t i = 0; i <= headerValue.size(); ++i) {
    if (i < headerValue.size()) {
      char c = headerValue[i];
      if (c == '"') inQuotes = !inQuotes;
      else if (!inQuotes && c == '(') ++paren;
      else if (!inQuotes && c == ')') --paren;
    }
    if (i == headerValue.size() || (headerValue[i] == ',' && paren == 0 && !inQuotes)) {
      std::string seg = TrimAscii(headerValue.substr(start, i - start));
      if (!seg.empty()) items.push_back(std::move(seg));
      start = i + 1;
    }
  }

  for (const auto& item : items) {
    auto eq = item.find('=');
    if (eq == std::string::npos) continue;
    std::string feature = ToLowerAscii(TrimAscii(std::string_view(item).substr(0, eq)));
    std::string rhs = TrimAscii(std::string_view(item).substr(eq + 1));
    if (feature.empty()) continue;

    PermissionsDirective dir;
    if (rhs == "*") {
      dir.allowAll = true;
    } else if (rhs == "self") {
      dir.allowSelf = true;
    } else if (rhs.size() >= 2 && rhs.front() == '(' && rhs.back() == ')') {
      std::string inner = TrimAscii(std::string_view(rhs).substr(1, rhs.size() - 2));
      size_t pos = 0;
      while (pos < inner.size()) {
        while (pos < inner.size() && std::isspace(static_cast<unsigned char>(inner[pos]))) ++pos;
        if (pos >= inner.size()) break;
        if (inner[pos] == '"') {
          size_t endQ = inner.find('"', pos + 1);
          if (endQ == std::string::npos) break;
          std::string origStr = inner.substr(pos + 1, endQ - pos - 1);
          if (!origStr.empty()) dir.allowedOrigins.push_back(Origin::fromUrl(origStr).serialize());
          pos = endQ + 1;
        } else {
          size_t endT = pos;
          while (endT < inner.size() && !std::isspace(static_cast<unsigned char>(inner[endT]))) ++endT;
          std::string tok = ToLowerAscii(inner.substr(pos, endT - pos));
          if (tok == "self") dir.allowSelf = true;
          else if (tok == "*") dir.allowAll = true;
          pos = endT;
        }
      }
    }
    mDirectives[feature] = std::move(dir);
  }
}

bool PermissionsPolicy::hasFeature(std::string_view feature) const {
  return mDirectives.find(ToLowerAscii(feature)) != mDirectives.end();
}

bool PermissionsPolicy::isFeatureAllowed(std::string_view feature,
                                         const Origin& documentOrigin,
                                         const Origin& targetOrigin) const {
  auto it = mDirectives.find(ToLowerAscii(feature));
  if (it == mDirectives.end()) {
    // По умолчанию (W3C Permissions Policy): большинство мощных фич разрешены для self
    return documentOrigin.sameOrigin(targetOrigin);
  }
  const auto& dir = it->second;
  if (dir.allowAll) return true;
  if (dir.allowSelf && documentOrigin.sameOrigin(targetOrigin)) return true;
  std::string targetSer = targetOrigin.serialize();
  for (const auto& allowed : dir.allowedOrigins) {
    if (allowed == targetSer) return true;
  }
  return false;
}

std::vector<std::string> PermissionsPolicy::declaredFeatures() const {
  std::vector<std::string> out;
  out.reserve(mDirectives.size());
  for (const auto& [k, _] : mDirectives) out.push_back(k);
  std::sort(out.begin(), out.end());
  return out;
}

//-----------------------------------------------------------------------------
// 3. RFC 8949 CBOR-кодер
//-----------------------------------------------------------------------------

namespace cbor {

namespace {
void EncodeMajorWithArg(std::vector<uint8_t>& out, uint8_t major, uint64_t val) {
  uint8_t hi = static_cast<uint8_t>(major << 5);
  if (val < 24) {
    out.push_back(static_cast<uint8_t>(hi | val));
  } else if (val <= 0xFF) {
    out.push_back(static_cast<uint8_t>(hi | 24));
    out.push_back(static_cast<uint8_t>(val));
  } else if (val <= 0xFFFF) {
    out.push_back(static_cast<uint8_t>(hi | 25));
    out.push_back(static_cast<uint8_t>((val >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(val & 0xFF));
  } else if (val <= 0xFFFFFFFFULL) {
    out.push_back(static_cast<uint8_t>(hi | 26));
    AppendUint32Be(out, static_cast<uint32_t>(val));
  } else {
    out.push_back(static_cast<uint8_t>(hi | 27));
    for (int shift = 56; shift >= 0; shift -= 8) {
      out.push_back(static_cast<uint8_t>((val >> shift) & 0xFF));
    }
  }
}
}  // namespace

void EncodeUnsigned(std::vector<uint8_t>& out, uint64_t val) {
  EncodeMajorWithArg(out, 0, val);
}

void EncodeNegative(std::vector<uint8_t>& out, int64_t val) {
  // RFC 8949: major type 1 кодирует (-1 - n)
  uint64_t n = (val < 0) ? static_cast<uint64_t>(-1 - val) : 0;
  EncodeMajorWithArg(out, 1, n);
}

void EncodeBytes(std::vector<uint8_t>& out, const std::vector<uint8_t>& bytes) {
  EncodeMajorWithArg(out, 2, bytes.size());
  out.insert(out.end(), bytes.begin(), bytes.end());
}

void EncodeText(std::vector<uint8_t>& out, std::string_view text) {
  EncodeMajorWithArg(out, 3, text.size());
  out.insert(out.end(), text.begin(), text.end());
}

void EncodeMapHeader(std::vector<uint8_t>& out, size_t count) {
  EncodeMajorWithArg(out, 5, count);
}

}  // namespace cbor

//-----------------------------------------------------------------------------
// 4. WebAuthn / FIDO2 программный аутентификатор (OpenSSL ECDSA P-256)
//-----------------------------------------------------------------------------

namespace webauthn {

std::string Base64UrlEncode(const uint8_t* data, size_t len) {
  std::string b64 = crypto::Base64Encode(data, len);
  for (char& c : b64) {
    if (c == '+') c = '-';
    else if (c == '/') c = '_';
  }
  while (!b64.empty() && b64.back() == '=') b64.pop_back();
  return b64;
}

std::string Base64UrlEncode(const std::vector<uint8_t>& data) {
  return Base64UrlEncode(data.data(), data.size());
}

namespace {

// Кодирование публичного ключа P-256 в формат COSE Key (RFC 8152):
// { 1: 2 (EC2), 3: -7 (ES256), -1: 1 (P-256), -2: x (32B), -3: y (32B) }
std::vector<uint8_t> EncodeCoseP256PublicKey(const std::vector<uint8_t>& x,
                                             const std::vector<uint8_t>& y) {
  std::vector<uint8_t> out;
  cbor::EncodeMapHeader(out, 5);
  cbor::EncodeUnsigned(out, 1);  cbor::EncodeUnsigned(out, 2);   // kty: EC2
  cbor::EncodeUnsigned(out, 3);  cbor::EncodeNegative(out, -7);  // alg: ES256
  cbor::EncodeNegative(out, -1); cbor::EncodeUnsigned(out, 1);   // crv: P-256
  cbor::EncodeNegative(out, -2); cbor::EncodeBytes(out, x);
  cbor::EncodeNegative(out, -3); cbor::EncodeBytes(out, y);
  return out;
}

bool GenerateP256KeyPair(std::string& privPem, std::string& pubPem,
                         std::vector<uint8_t>& xOut, std::vector<uint8_t>& yOut) {
#ifdef FFCPP_HAS_OPENSSL
  EVP_PKEY_CTX* pctx = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr);
  if (!pctx) return false;
  EVP_PKEY* pkey = nullptr;
  bool ok = false;
  if (EVP_PKEY_keygen_init(pctx) > 0 &&
      EVP_PKEY_CTX_set_ec_paramgen_curve_nid(pctx, NID_X9_62_prime256v1) > 0 &&
      EVP_PKEY_keygen(pctx, &pkey) > 0 && pkey != nullptr) {
    // Экспорт приватного и публичного ключей в PEM
    BIO* privBio = BIO_new(BIO_s_mem());
    BIO* pubBio = BIO_new(BIO_s_mem());
    if (privBio && pubBio &&
        PEM_write_bio_PrivateKey(privBio, pkey, nullptr, nullptr, 0, nullptr, nullptr) > 0 &&
        PEM_write_bio_PUBKEY(pubBio, pkey) > 0) {
      char* ptr = nullptr;
      long len = BIO_get_mem_data(privBio, &ptr);
      privPem.assign(ptr, static_cast<size_t>(len));
      len = BIO_get_mem_data(pubBio, &ptr);
      pubPem.assign(ptr, static_cast<size_t>(len));

      // Извлекаем несжатую точку (0x04 || X(32) || Y(32)) для COSE key
      size_t octLen = 0;
      if (EVP_PKEY_get_octet_string_param(pkey, OSSL_PKEY_PARAM_PUB_KEY, nullptr, 0, &octLen) > 0 &&
          octLen == 65) {
        std::vector<uint8_t> oct(octLen);
        if (EVP_PKEY_get_octet_string_param(pkey, OSSL_PKEY_PARAM_PUB_KEY, oct.data(), oct.size(), &octLen) > 0 &&
            oct[0] == 0x04) {
          xOut.assign(oct.begin() + 1, oct.begin() + 33);
          yOut.assign(oct.begin() + 33, oct.begin() + 65);
          ok = true;
        }
      }
    }
    if (privBio) BIO_free(privBio);
    if (pubBio) BIO_free(pubBio);
  }
  if (pkey) EVP_PKEY_free(pkey);
  EVP_PKEY_CTX_free(pctx);
  return ok;
#else
  (void)privPem; (void)pubPem; (void)xOut; (void)yOut;
  return false;
#endif
}

std::optional<std::vector<uint8_t>> SignEcdsaSha256(const std::string& privPem,
                                                    const std::vector<uint8_t>& msg) {
#ifdef FFCPP_HAS_OPENSSL
  BIO* bio = BIO_new_mem_buf(privPem.data(), static_cast<int>(privPem.size()));
  if (!bio) return std::nullopt;
  EVP_PKEY* pkey = PEM_read_bio_PrivateKey(bio, nullptr, nullptr, nullptr);
  BIO_free(bio);
  if (!pkey) return std::nullopt;

  EVP_MD_CTX* mctx = EVP_MD_CTX_new();
  std::optional<std::vector<uint8_t>> sig;
  if (mctx && EVP_DigestSignInit(mctx, nullptr, EVP_sha256(), nullptr, pkey) > 0 &&
      EVP_DigestSignUpdate(mctx, msg.data(), msg.size()) > 0) {
    size_t sigLen = 0;
    if (EVP_DigestSignFinal(mctx, nullptr, &sigLen) > 0 && sigLen > 0) {
      std::vector<uint8_t> buf(sigLen);
      if (EVP_DigestSignFinal(mctx, buf.data(), &sigLen) > 0) {
        buf.resize(sigLen);
        sig = std::move(buf);
      }
    }
  }
  if (mctx) EVP_MD_CTX_free(mctx);
  EVP_PKEY_free(pkey);
  return sig;
#else
  (void)privPem; (void)msg;
  return std::nullopt;
#endif
}

bool VerifyEcdsaSha256(const std::string& pubPem,
                       const std::vector<uint8_t>& msg,
                       const std::vector<uint8_t>& sigDer) {
#ifdef FFCPP_HAS_OPENSSL
  BIO* bio = BIO_new_mem_buf(pubPem.data(), static_cast<int>(pubPem.size()));
  if (!bio) return false;
  EVP_PKEY* pkey = PEM_read_bio_PUBKEY(bio, nullptr, nullptr, nullptr);
  BIO_free(bio);
  if (!pkey) return false;

  EVP_MD_CTX* mctx = EVP_MD_CTX_new();
  bool ok = false;
  if (mctx && EVP_DigestVerifyInit(mctx, nullptr, EVP_sha256(), nullptr, pkey) > 0 &&
      EVP_DigestVerifyUpdate(mctx, msg.data(), msg.size()) > 0 &&
      EVP_DigestVerifyFinal(mctx, sigDer.data(), sigDer.size()) == 1) {
    ok = true;
  }
  if (mctx) EVP_MD_CTX_free(mctx);
  EVP_PKEY_free(pkey);
  return ok;
#else
  (void)pubPem; (void)msg; (void)sigDer;
  return false;
#endif
}

}  // namespace

AttestationResult WebAuthnAuthenticator::makeCredential(const CreateOptions& opts) {
  AttestationResult res;
  if (opts.rpId.empty() || opts.origin.empty() || opts.challenge.empty()) {
    res.error = "Invalid WebAuthn create options";
    return res;
  }

  StoredCredential cred;
  cred.credentialId = crypto::RandomBytes(32);
  cred.rpId = ToLowerAscii(opts.rpId);
  cred.userId = opts.userId;
  cred.userName = opts.userName;
  cred.signCount = 0;

  if (!GenerateP256KeyPair(cred.privateKeyPem, cred.publicKeyPem, cred.pubKeyX, cred.pubKeyY)) {
    res.error = "Failed to generate ECDSA P-256 key pair";
    return res;
  }

  // 1. clientDataJSON (WebAuthn Level 2 §5.8.1)
  res.clientDataJson =
      "{\"type\":\"webauthn.create\",\"challenge\":\"" + Base64UrlEncode(opts.challenge) +
      "\",\"origin\":\"" + EscapeJsonStr(opts.origin) + "\",\"crossOrigin\":false}";

  // 2. authenticatorData = rpIdHash(32) || flags(1) || signCount(4) || attestedCredentialData
  std::vector<uint8_t> rpIdHash = crypto::Digest(crypto::HashAlgorithm::Sha256, cred.rpId);
  std::vector<uint8_t> authData;
  authData.insert(authData.end(), rpIdHash.begin(), rpIdHash.end());
  uint8_t flags = 0x01u | 0x40u;  // UP (User Present) | AT (Attested Credential Data)
  if (opts.userVerification) flags |= 0x04u;  // UV (User Verified)
  authData.push_back(flags);
  AppendUint32Be(authData, cred.signCount);

  // AAGUID (16 нулевых байт для self/none attestation)
  for (int i = 0; i < 16; ++i) authData.push_back(0x00);
  AppendUint16Be(authData, static_cast<uint16_t>(cred.credentialId.size()));
  authData.insert(authData.end(), cred.credentialId.begin(), cred.credentialId.end());
  std::vector<uint8_t> coseKey = EncodeCoseP256PublicKey(cred.pubKeyX, cred.pubKeyY);
  authData.insert(authData.end(), coseKey.begin(), coseKey.end());

  // 3. attestationObject = CBOR({ "fmt": "none", "attStmt": {}, "authData": authData })
  std::vector<uint8_t> attObj;
  cbor::EncodeMapHeader(attObj, 3);
  cbor::EncodeText(attObj, "fmt");
  cbor::EncodeText(attObj, "none");
  cbor::EncodeText(attObj, "attStmt");
  cbor::EncodeMapHeader(attObj, 0);
  cbor::EncodeText(attObj, "authData");
  cbor::EncodeBytes(attObj, authData);

  res.ok = true;
  res.credentialId = cred.credentialId;
  res.authenticatorData = std::move(authData);
  res.attestationObject = std::move(attObj);
  res.publicKeyPem = cred.publicKeyPem;
  mCredentials.push_back(std::move(cred));
  return res;
}

AssertionResult WebAuthnAuthenticator::getAssertion(const GetOptions& opts) {
  AssertionResult res;
  std::string rpLower = ToLowerAscii(opts.rpId);
  if (rpLower.empty() || opts.origin.empty() || opts.challenge.empty()) {
    res.error = "Invalid WebAuthn get options";
    return res;
  }

  StoredCredential* matched = nullptr;
  for (auto& cred : mCredentials) {
    if (cred.rpId != rpLower) continue;
    if (opts.allowCredentialIds.empty()) {
      matched = &cred;
      break;
    }
    for (const auto& allowId : opts.allowCredentialIds) {
      if (allowId == cred.credentialId) {
        matched = &cred;
        break;
      }
    }
    if (matched) break;
  }

  if (!matched) {
    res.error = "NotAllowedError: No matching credential found for RP ID";
    return res;
  }

  // Инкремент монотонного счётчика подписей (защита от клонирования токена)
  matched->signCount += 1;

  res.clientDataJson =
      "{\"type\":\"webauthn.get\",\"challenge\":\"" + Base64UrlEncode(opts.challenge) +
      "\",\"origin\":\"" + EscapeJsonStr(opts.origin) + "\",\"crossOrigin\":false}";

  std::vector<uint8_t> rpIdHash = crypto::Digest(crypto::HashAlgorithm::Sha256, matched->rpId);
  std::vector<uint8_t> authData;
  authData.insert(authData.end(), rpIdHash.begin(), rpIdHash.end());
  uint8_t flags = 0x01u;  // UP
  if (opts.userVerification) flags |= 0x04u;  // UV
  authData.push_back(flags);
  AppendUint32Be(authData, matched->signCount);

  // WebAuthn §7.2: подпись вычисляется над authenticatorData || SHA-256(clientDataJSON)
  std::vector<uint8_t> clientHash = crypto::Digest(crypto::HashAlgorithm::Sha256, res.clientDataJson);
  std::vector<uint8_t> signedPayload;
  signedPayload.reserve(authData.size() + clientHash.size());
  signedPayload.insert(signedPayload.end(), authData.begin(), authData.end());
  signedPayload.insert(signedPayload.end(), clientHash.begin(), clientHash.end());

  auto sig = SignEcdsaSha256(matched->privateKeyPem, signedPayload);
  if (!sig) {
    res.error = "Failed to sign WebAuthn assertion";
    return res;
  }

  res.ok = true;
  res.credentialId = matched->credentialId;
  res.authenticatorData = std::move(authData);
  res.signatureDer = std::move(*sig);
  res.userHandle = matched->userId;
  res.signCount = matched->signCount;
  return res;
}

bool WebAuthnAuthenticator::verifyAssertion(
    const std::string& publicKeyPem,
    std::string_view expectedRpId,
    std::string_view expectedOrigin,
    const std::vector<uint8_t>& expectedChallenge,
    const std::string& clientDataJson,
    const std::vector<uint8_t>& authenticatorData,
    const std::vector<uint8_t>& signatureDer) {
  if (authenticatorData.size() < 37 || signatureDer.empty()) return false;

  // 1. Проверка полей clientDataJSON (type, challenge, origin)
  std::string expectedChalB64 = Base64UrlEncode(expectedChallenge);
  if (clientDataJson.find("\"type\":\"webauthn.get\"") == std::string::npos) return false;
  if (clientDataJson.find("\"challenge\":\"" + expectedChalB64 + "\"") == std::string::npos) {
    return false;
  }
  if (clientDataJson.find("\"origin\":\"" + EscapeJsonStr(expectedOrigin) + "\"") ==
      std::string::npos) {
    return false;
  }

  // 2. Проверка rpIdHash (первые 32 байта authenticatorData) и флага User Present (0x01)
  std::vector<uint8_t> expectedRpHash =
      crypto::Digest(crypto::HashAlgorithm::Sha256, ToLowerAscii(expectedRpId));
  if (expectedRpHash.size() != 32 ||
      !crypto::ConstantTimeEqual(authenticatorData.data(), expectedRpHash.data(), 32)) {
    return false;
  }
  if ((authenticatorData[32] & 0x01u) == 0) return false;

  // 3. Проверка подписи ECDSA-SHA256 над authenticatorData || SHA-256(clientDataJSON)
  std::vector<uint8_t> clientHash =
      crypto::Digest(crypto::HashAlgorithm::Sha256, clientDataJson);
  std::vector<uint8_t> signedPayload;
  signedPayload.reserve(authenticatorData.size() + clientHash.size());
  signedPayload.insert(signedPayload.end(), authenticatorData.begin(), authenticatorData.end());
  signedPayload.insert(signedPayload.end(), clientHash.begin(), clientHash.end());

  return VerifyEcdsaSha256(publicKeyPem, signedPayload, signatureDer);
}

}  // namespace webauthn
}  // namespace security
