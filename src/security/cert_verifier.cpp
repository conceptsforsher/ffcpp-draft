/* MPL 2.0 - security/cert_verifier
 *
 * Реализация верификатора X.509-сертификатов, HPKP-пиннинга и генератора
 * тестовых сертификатов через OpenSSL (с RAII без утечек памяти).
 */
#include "security/cert_verifier.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

#include "security/webcrypto.hpp"

#ifdef FFCPP_HAS_OPENSSL
#include <openssl/asn1.h>
#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>
#include <openssl/x509v3.h>
#endif

namespace security::certs {

namespace {

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    if (c >= 'A' && c <= 'Z') {
      out.push_back(static_cast<char>(c - 'A' + 'a'));
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  return out;
}

std::string_view TrimHttpWs(std::string_view s) noexcept {
  while (!s.empty() &&
         (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' ||
          s.front() == '\n')) {
    s.remove_prefix(1);
  }
  while (!s.empty() &&
         (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' ||
          s.back() == '\n')) {
    s.remove_suffix(1);
  }
  return s;
}

std::string NormalizeDnsName(std::string_view s) {
  std::string_view t = TrimHttpWs(s);
  while (!t.empty() && t.back() == '.') {
    t.remove_suffix(1);
  }
  return ToLowerAscii(t);
}

std::string NormalizeHostForPinning(std::string_view host) {
  return NormalizeDnsName(host);
}

// Проверка, является ли строка IPv4-адресом (десятичным, 4 октета).
bool IsIpv4Literal(std::string_view s) noexcept {
  if (s.empty()) return false;
  int parts = 1;
  int digitsInPart = 0;
  int partVal = 0;
  for (unsigned char c : s) {
    if (c == '.') {
      if (digitsInPart == 0 || partVal > 255) return false;
      ++parts;
      if (parts > 4) return false;
      digitsInPart = 0;
      partVal = 0;
    } else if (c >= '0' && c <= '9') {
      partVal = partVal * 10 + static_cast<int>(c - '0');
      ++digitsInPart;
      if (digitsInPart > 3) return false;
    } else {
      return false;
    }
  }
  return parts == 4 && digitsInPart > 0 && partVal <= 255;
}

// Проверка, является ли строка IPv6-литералом (в квадратных скобках или с ':').
bool IsIpv6Literal(std::string_view s) noexcept {
  if (s.empty()) return false;
  if (s.front() == '[' && s.back() == ']' && s.size() > 2) {
    return true;
  }
  return s.find(':') != std::string_view::npos;
}

bool IsIpLiteral(std::string_view s) noexcept {
  return IsIpv4Literal(s) || IsIpv6Literal(s);
}

// Безопасное сложение nowSec + maxAgeSec с насыщением без знакового overflow.
int64_t SafeAddSeconds(int64_t nowSec, int64_t maxAgeSec) noexcept {
  constexpr int64_t kMaxI64 = std::numeric_limits<int64_t>::max();
  constexpr int64_t kMinI64 = std::numeric_limits<int64_t>::min();
  if (maxAgeSec > 0 && nowSec > kMaxI64 - maxAgeSec) {
    return kMaxI64;
  }
  if (maxAgeSec < 0 && nowSec < kMinI64 - maxAgeSec) {
    return kMinI64;
  }
  return nowSec + maxAgeSec;
}

// Разбор неотрицательного десятичного целого с защитой от overflow.
bool ParseNonNegativeInt64(std::string_view s, int64_t& out) noexcept {
  if (s.empty()) return false;
  uint64_t acc = 0;
  for (unsigned char c : s) {
    if (c < '0' || c > '9') return false;
    const uint64_t d = static_cast<uint64_t>(c - '0');
    if (acc > (static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) - d) / 10ULL) {
      return false;
    }
    acc = acc * 10ULL + d;
  }
  out = static_cast<int64_t>(acc);
  return true;
}

bool IsValidBase64KeyHash(std::string_view b64) {
  if (b64.size() != 44 || b64.back() != '=') return false;
  for (size_t i = 0; i < b64.size() - 1; ++i) {
    unsigned char c = static_cast<unsigned char>(b64[i]);
    bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '+' || c == '/';
    if (!ok) return false;
  }
  auto decoded = security::crypto::Base64Decode(b64);
  return decoded.has_value() && decoded->size() == 32;
}

#ifdef FFCPP_HAS_OPENSSL

// RAII-обёртки для объектов OpenSSL (исключают утечки памяти под ASan/LSan).
struct BioDeleter {
  void operator()(BIO* p) const noexcept {
    if (p) BIO_free(p);
  }
};
using UniqueBio = std::unique_ptr<BIO, BioDeleter>;

struct X509Deleter {
  void operator()(X509* p) const noexcept {
    if (p) X509_free(p);
  }
};
using UniqueX509 = std::unique_ptr<X509, X509Deleter>;

struct EvpPkeyDeleter {
  void operator()(EVP_PKEY* p) const noexcept {
    if (p) EVP_PKEY_free(p);
  }
};
using UniqueEvpPkey = std::unique_ptr<EVP_PKEY, EvpPkeyDeleter>;

struct EvpPkeyCtxDeleter {
  void operator()(EVP_PKEY_CTX* p) const noexcept {
    if (p) EVP_PKEY_CTX_free(p);
  }
};
using UniqueEvpPkeyCtx = std::unique_ptr<EVP_PKEY_CTX, EvpPkeyCtxDeleter>;

struct X509StoreDeleter {
  void operator()(X509_STORE* p) const noexcept {
    if (p) X509_STORE_free(p);
  }
};
using UniqueX509Store = std::unique_ptr<X509_STORE, X509StoreDeleter>;

struct X509StoreCtxDeleter {
  void operator()(X509_STORE_CTX* p) const noexcept {
    if (p) X509_STORE_CTX_free(p);
  }
};
using UniqueX509StoreCtx = std::unique_ptr<X509_STORE_CTX, X509StoreCtxDeleter>;

struct X509ExtDeleter {
  void operator()(X509_EXTENSION* p) const noexcept {
    if (p) X509_EXTENSION_free(p);
  }
};
using UniqueX509Ext = std::unique_ptr<X509_EXTENSION, X509ExtDeleter>;

struct GeneralNamesDeleter {
  void operator()(GENERAL_NAMES* p) const noexcept {
    if (p) GENERAL_NAMES_free(p);
  }
};
using UniqueGeneralNames = std::unique_ptr<GENERAL_NAMES, GeneralNamesDeleter>;

struct Asn1IntDeleter {
  void operator()(ASN1_INTEGER* p) const noexcept {
    if (p) ASN1_INTEGER_free(p);
  }
};
using UniqueAsn1Int = std::unique_ptr<ASN1_INTEGER, Asn1IntDeleter>;

// Парсинг всех PEM-сертификатов из строки в вектор UniqueX509.
std::vector<UniqueX509> ParsePemCertificates(std::string_view pem) {
  std::vector<UniqueX509> certs;
  if (pem.empty() || pem.size() <= std::numeric_limits<int>::max()) {
    if (pem.empty()) return certs;
    UniqueBio bio(BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size())));
    if (!bio) return certs;
    while (true) {
      X509* raw = PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr);
      if (!raw) break;
      certs.emplace_back(raw);
    }
  }
  return certs;
}

// Вычисление SPKI SHA-256 Base64 для сертификата X509.
std::string ComputeSpkiSha256Base64(X509* cert) {
  if (!cert) return "";
  int len = i2d_X509_PUBKEY(X509_get_X509_PUBKEY(cert), nullptr);
  if (len <= 0) return "";
  std::vector<uint8_t> der(static_cast<size_t>(len));
  unsigned char* ptr = der.data();
  if (i2d_X509_PUBKEY(X509_get_X509_PUBKEY(cert), &ptr) != len) {
    return "";
  }
  auto digest = security::crypto::Digest(
      security::crypto::HashAlgorithm::Sha256, der.data(), der.size());
  if (digest.size() != 32) return "";
  return security::crypto::Base64Encode(digest.data(), digest.size());
}

// Извлечение последней ошибки OpenSSL.
std::string GetOpenSslError() {
  unsigned long err = ERR_get_error();
  if (err == 0) return "OpenSSL verification error";
  char buf[256];
  ERR_error_string_n(err, buf, sizeof(buf));
  return std::string(buf);
}

#endif  // FFCPP_HAS_OPENSSL

}  // namespace

bool MatchesHostnameRfc6125(std::string_view pattern,
                            std::string_view host) noexcept {
  std::string_view patTrim = TrimHttpWs(pattern);
  std::string_view hostTrim = TrimHttpWs(host);

  if (patTrim.empty() || hostTrim.empty()) {
    return false;
  }

  // Для IP-адресов допустимо только точное совпадение (wildcard запрещён).
  if (IsIpv4Literal(hostTrim) || IsIpv6Literal(hostTrim)) {
    if (patTrim.find('*') != std::string_view::npos) {
      return false;
    }
    // Нормализуем регистр для IPv6 hex-представления
    return ToLowerAscii(patTrim) == ToLowerAscii(hostTrim);
  }

  // Для DNS-имён регистр нечувствителен, убираем завершающую точку '.'
  std::string normPat = NormalizeDnsName(patTrim);
  std::string normHost = NormalizeDnsName(hostTrim);

  if (normPat.empty() || normHost.empty()) {
    return false;
  }

  size_t starPos = normPat.find('*');
  if (starPos == std::string::npos) {
    return normPat == normHost;
  }

  // Wildcard допускается только как единственный символ самой левой метки "*.example.com".
  if (normPat.find('*', starPos + 1) != std::string::npos) {
    return false;
  }
  if (starPos != 0 || normPat.size() < 3 || normPat[1] != '.') {
    return false;
  }

  // Оставшаяся часть "example.com" должна содержать не менее 2 непустых меток
  // (запрет "*.com", "*", "*.", "*..com").
  std::string_view suffix = std::string_view(normPat).substr(2);
  if (suffix.empty() || suffix.front() == '.' || suffix.back() == '.') {
    return false;
  }
  size_t dotCount = 0;
  for (size_t i = 0; i < suffix.size(); ++i) {
    if (suffix[i] == '.') {
      ++dotCount;
      if (i > 0 && suffix[i - 1] == '.') return false;
    }
  }
  if (dotCount < 1) {
    return false;  // менее 2 меток после '*'
  }

  // Wildcard совпадает ровно с одной непустой меткой (без точек).
  if (normHost.size() <= suffix.size() + 1) {
    return false;
  }
  if (normHost.compare(normHost.size() - suffix.size(), suffix.size(), suffix) !=
      0) {
    return false;
  }
  const size_t splitPos = normHost.size() - suffix.size();
  if (splitPos == 0 || normHost[splitPos - 1] != '.') {
    return false;
  }
  std::string_view leftLabel =
      std::string_view(normHost).substr(0, splitPos - 1);
  if (leftLabel.empty() ||
      leftLabel.find('.') != std::string_view::npos) {
    return false;  // wildcard не покрывает 0 меток и более 1 метки
  }
  return true;
}

bool CertPinningService::processHeader(std::string_view host,
                                       std::string_view hpkpHeader,
                                       int64_t nowSec) {
  std::string normHost = NormalizeHostForPinning(host);
  if (normHost.empty() || IsIpLiteral(normHost)) return false;
  if (hpkpHeader.empty()) return false;

  std::vector<std::string> pins;
  bool hasMaxAge = false;
  int64_t maxAge = 0;
  bool includeSubDomains = false;

  size_t pos = 0;
  while (pos < hpkpHeader.size()) {
    size_t semi = hpkpHeader.find(';', pos);
    std::string_view part =
        (semi == std::string_view::npos)
            ? hpkpHeader.substr(pos)
            : hpkpHeader.substr(pos, semi - pos);
    pos = (semi == std::string_view::npos) ? hpkpHeader.size() : semi + 1;

    part = TrimHttpWs(part);
    if (part.empty()) continue;

    size_t eq = part.find('=');
    std::string_view name = TrimHttpWs(
        (eq == std::string_view::npos) ? part : part.substr(0, eq));
    std::string_view val = (eq == std::string_view::npos)
                               ? std::string_view{}
                               : TrimHttpWs(part.substr(eq + 1));

    std::string nameLower = ToLowerAscii(name);

    if (nameLower == "pin-sha256") {
      // Ожидаем заключённое в кавычки base64-значение 32 байт
      if (val.size() >= 2 && val.front() == '"' && val.back() == '"') {
        val = val.substr(1, val.size() - 2);
      }
      std::string pinStr(val);
      if (!IsValidBase64KeyHash(pinStr)) {
        return false;
      }
      pins.push_back(std::move(pinStr));
    } else if (nameLower == "max-age") {
      if (hasMaxAge) return false;
      if (val.size() >= 2 && val.front() == '"' && val.back() == '"') {
        val = val.substr(1, val.size() - 2);
      }
      if (!ParseNonNegativeInt64(val, maxAge)) {
        return false;
      }
      hasMaxAge = true;
    } else if (nameLower == "includesubdomains") {
      if (eq != std::string_view::npos && !val.empty()) {
        return false;
      }
      includeSubDomains = true;
    } else if (nameLower == "report-uri") {
      // Игнорируем report-uri как необязательную директиву HPKP
    }
  }

  if (!hasMaxAge || pins.empty()) {
    return false;
  }

  addPin(normHost, std::move(pins), maxAge, includeSubDomains, nowSec);
  return true;
}

void CertPinningService::addPin(std::string_view host,
                                std::vector<std::string> spkiSha256Base64,
                                int64_t maxAgeSec,
                                bool includeSubDomains,
                                int64_t nowSec) {
  std::string normHost = NormalizeHostForPinning(host);
  if (normHost.empty() || IsIpLiteral(normHost)) return;

  // Удаляем старую запись для данного хоста (если она есть)
  for (auto it = mPins.begin(); it != mPins.end();) {
    if (it->host == normHost) {
      it = mPins.erase(it);
    } else {
      ++it;
    }
  }

  if (maxAgeSec <= 0 || spkiSha256Base64.empty()) {
    return;
  }

  PinEntry entry;
  entry.host = std::move(normHost);
  entry.spkiSha256Base64 = std::move(spkiSha256Base64);
  entry.expirySec = SafeAddSeconds(nowSec, maxAgeSec);
  entry.includeSubDomains = includeSubDomains;
  mPins.push_back(std::move(entry));
}

bool CertPinningService::hasPinForHost(std::string_view host,
                                       int64_t nowSec) const {
  std::string norm = NormalizeHostForPinning(host);
  if (norm.empty() || IsIpLiteral(norm)) return false;

  std::string cur = norm;
  bool isSubdomain = false;
  while (!cur.empty()) {
    for (const auto& entry : mPins) {
      if (entry.host == cur && entry.expirySec > nowSec) {
        if (!isSubdomain || entry.includeSubDomains) {
          return true;
        }
      }
    }
    size_t dot = cur.find('.');
    if (dot == std::string::npos) break;
    cur.erase(0, dot + 1);
    isSubdomain = true;
  }
  return false;
}

bool CertPinningService::verifyPins(
    std::string_view host,
    const std::vector<std::string>& certChainSpkiSha256Base64,
    int64_t nowSec) const {
  std::string norm = NormalizeHostForPinning(host);
  if (norm.empty() || IsIpLiteral(norm)) return true;

  // Собираем все активные пины, применимые к хосту (сам хост или супердомен с includeSubDomains).
  std::vector<std::string> activePins;
  std::string cur = norm;
  bool isSubdomain = false;
  while (!cur.empty()) {
    for (const auto& entry : mPins) {
      if (entry.host == cur && entry.expirySec > nowSec) {
        if (!isSubdomain || entry.includeSubDomains) {
          activePins.insert(activePins.end(), entry.spkiSha256Base64.begin(),
                            entry.spkiSha256Base64.end());
        }
      }
    }
    size_t dot = cur.find('.');
    if (dot == std::string::npos) break;
    cur.erase(0, dot + 1);
    isSubdomain = true;
  }

  if (activePins.empty()) {
    return true;  // Пин не настроен — проверка разрешена
  }

  for (const auto& chainHash : certChainSpkiSha256Base64) {
    for (const auto& allowed : activePins) {
      if (!chainHash.empty() && chainHash == allowed) {
        return true;
      }
    }
  }
  return false;
}

CertVerifyResult VerifyX509CertificatePem(
    std::string_view leafPem,
    std::string_view host,
    int64_t nowSec,
    const std::vector<std::string>& trustedCaPems,
    const CertPinningService* pinning) {
  CertVerifyResult res;

#ifndef FFCPP_HAS_OPENSSL
  (void)leafPem;
  (void)host;
  (void)nowSec;
  (void)trustedCaPems;
  (void)pinning;
  res.error = "OpenSSL support is not enabled";
  return res;
#else
  if (leafPem.empty()) {
    res.error = "Empty certificate PEM";
    return res;
  }
  if (host.empty()) {
    res.error = "Empty hostname";
    return res;
  }

  // 1. Разбираем листовой сертификат из PEM
  std::vector<UniqueX509> leafList = ParsePemCertificates(leafPem);
  if (leafList.empty() || !leafList[0]) {
    res.error = "Failed to parse leaf X509 certificate from PEM";
    return res;
  }
  UniqueX509 leaf = std::move(leafList[0]);

  // 2. Извлекаем Subject CN
  X509_NAME* subject = X509_get_subject_name(leaf.get());
  if (subject) {
    char cnBuf[256];
    int cnLen = X509_NAME_get_text_by_NID(subject, NID_commonName, cnBuf,
                                          static_cast<int>(sizeof(cnBuf)));
    if (cnLen > 0 && static_cast<size_t>(cnLen) < sizeof(cnBuf)) {
      res.subjectCn.assign(cnBuf, static_cast<size_t>(cnLen));
    }
  }

  // 3. Извлекаем SAN (dNSName / IP)
  {
    GENERAL_NAMES* rawSans = static_cast<GENERAL_NAMES*>(
        X509_get_ext_d2i(leaf.get(), NID_subject_alt_name, nullptr, nullptr));
    UniqueGeneralNames sans(rawSans);
    if (sans) {
      const int count = sk_GENERAL_NAME_num(sans.get());
      for (int i = 0; i < count; ++i) {
        const GENERAL_NAME* gn = sk_GENERAL_NAME_value(sans.get(), i);
        if (!gn) continue;
        if (gn->type == GEN_DNS) {
          const ASN1_IA5STRING* str = gn->d.dNSName;
          if (str && str->data && str->length > 0) {
            const size_t len = static_cast<size_t>(str->length);
            const char* p = reinterpret_cast<const char*>(str->data);
            // Защита от встроенных NUL-байтов
            if (std::memchr(p, '\0', len) == nullptr) {
              res.sanDnsNames.emplace_back(p, len);
            }
          }
        } else if (gn->type == GEN_IPADD) {
          const ASN1_OCTET_STRING* oct = gn->d.iPAddress;
          if (oct && oct->data && oct->length == 4) {
            std::string ip;
            ip += std::to_string(oct->data[0]);
            ip.push_back('.');
            ip += std::to_string(oct->data[1]);
            ip.push_back('.');
            ip += std::to_string(oct->data[2]);
            ip.push_back('.');
            ip += std::to_string(oct->data[3]);
            res.sanDnsNames.push_back(std::move(ip));
          }
        }
      }
    }
  }

  // 4. Вычисляем SPKI SHA-256 Base64
  res.spkiSha256Base64 = ComputeSpkiSha256Base64(leaf.get());

  // 5. Проверка имени хоста по RFC 6125:
  //    если в сертификате есть SAN, сверяем только по SAN; иначе по Subject CN.
  bool dnsMatched = false;
  if (!res.sanDnsNames.empty()) {
    for (const auto& san : res.sanDnsNames) {
      if (MatchesHostnameRfc6125(san, host)) {
        dnsMatched = true;
        break;
      }
    }
  } else if (!res.subjectCn.empty()) {
    dnsMatched = MatchesHostnameRfc6125(res.subjectCn, host);
  }
  res.hostnameValid = dnsMatched;

  // 6. Проверка цепочки и срока действия через X509_STORE
  UniqueX509Store store(X509_STORE_new());
  if (!store) {
    res.error = "Failed to create X509_STORE";
    return res;
  }

  bool usedCustomCAs = false;
  for (const std::string& caPem : trustedCaPems) {
    std::vector<UniqueX509> caCerts = ParsePemCertificates(caPem);
    for (auto& ca : caCerts) {
      if (ca) {
        X509_STORE_add_cert(store.get(), ca.get());
        usedCustomCAs = true;
      }
    }
  }
  if (!usedCustomCAs) {
    X509_STORE_set_default_paths(store.get());
  }

  UniqueX509StoreCtx ctx(X509_STORE_CTX_new());
  if (!ctx) {
    res.error = "Failed to create X509_STORE_CTX";
    return res;
  }

  if (X509_STORE_CTX_init(ctx.get(), store.get(), leaf.get(), nullptr) != 1) {
    res.error = GetOpenSslError();
    return res;
  }

  if (nowSec > 0) {
    if (nowSec > static_cast<int64_t>(std::numeric_limits<time_t>::max())) {
      res.timeValid = false;
      res.error = "Timestamp overflow";
      return res;
    }
    X509_STORE_CTX_set_flags(ctx.get(), X509_V_FLAG_USE_CHECK_TIME);
    X509_STORE_CTX_set_time(ctx.get(), 0, static_cast<time_t>(nowSec));
  }

  // Верифицируем цепочку; отдельно оцениваем причину отказа на время vs цепочку/подпись.
  int verifyRc = X509_verify_cert(ctx.get());
  if (verifyRc == 1) {
    res.chainValid = true;
    res.timeValid = true;
  } else {
    int errCode = X509_STORE_CTX_get_error(ctx.get());
    std::string errStr = X509_verify_cert_error_string(static_cast<long>(errCode));
    if (errCode == X509_V_ERR_CERT_HAS_EXPIRED ||
        errCode == X509_V_ERR_CERT_NOT_YET_VALID ||
        errCode == X509_V_ERR_ERROR_IN_CERT_NOT_BEFORE_FIELD ||
        errCode == X509_V_ERR_ERROR_IN_CERT_NOT_AFTER_FIELD) {
      res.timeValid = false;
      // Проверяем отдельно структурную валидность цепочки без привязки к времени,
      // чтобы корректно различить истёкший валидно подписанный сертификат и невалидную подпись.
      UniqueX509StoreCtx ctxNoTime(X509_STORE_CTX_new());
      if (ctxNoTime &&
          X509_STORE_CTX_init(ctxNoTime.get(), store.get(), leaf.get(), nullptr) == 1) {
        // Временно отключаем проверку времени на уровне параметров (выставляем флаг ignore на проверку дат)
        X509_VERIFY_PARAM* param = X509_STORE_CTX_get0_param(ctxNoTime.get());
        if (param) {
          X509_VERIFY_PARAM_set_flags(param, X509_V_FLAG_NO_CHECK_TIME);
        }
        if (X509_verify_cert(ctxNoTime.get()) == 1) {
          res.chainValid = true;
        }
      }
    } else {
      // Проверим, не истёк ли срок действия отдельно (независимо от доверия к CA),
      // чтобы timeValid отражал реальное состояние даты.
      UniqueX509StoreCtx ctxTime(X509_STORE_CTX_new());
      if (ctxTime &&
          X509_STORE_CTX_init(ctxTime.get(), store.get(), leaf.get(), nullptr) == 1) {
        if (nowSec > 0) {
          X509_STORE_CTX_set_flags(ctxTime.get(), X509_V_FLAG_USE_CHECK_TIME);
          X509_STORE_CTX_set_time(ctxTime.get(), 0, static_cast<time_t>(nowSec));
        }
        X509_verify_cert(ctxTime.get());
        int e2 = X509_STORE_CTX_get_error(ctxTime.get());
        res.timeValid = (e2 == X509_V_OK ||
                         (e2 != X509_V_ERR_CERT_HAS_EXPIRED &&
                          e2 != X509_V_ERR_CERT_NOT_YET_VALID &&
                          e2 != X509_V_ERR_ERROR_IN_CERT_NOT_BEFORE_FIELD &&
                          e2 != X509_V_ERR_ERROR_IN_CERT_NOT_AFTER_FIELD));
      }
      res.chainValid = false;
    }
    res.error = errStr;
  }

  // 7. Проверка HPKP-пиннинга, если задан сервис
  if (pinning != nullptr) {
    std::vector<std::string> chainHashes;
    if (!res.spkiSha256Base64.empty()) {
      chainHashes.push_back(res.spkiSha256Base64);
    }
    // Также проверяем промежуточные сертификаты, переданные в leafPem (если есть цепочка)
    for (size_t i = 1; i < leafList.size(); ++i) {
      std::string h = ComputeSpkiSha256Base64(leafList[i].get());
      if (!h.empty()) chainHashes.push_back(std::move(h));
    }
    res.pinValid = pinning->verifyPins(host, chainHashes, nowSec);
    if (!res.pinValid) {
      if (res.error.empty()) {
        res.error = "Public key pin mismatch";
      }
    }
  } else {
    res.pinValid = true;
  }

  res.ok = res.chainValid && res.hostnameValid && res.timeValid && res.pinValid;
  if (res.ok) {
    res.error.clear();
  } else {
    if (res.error.empty()) {
      if (!res.hostnameValid) res.error = "Hostname mismatch";
      else if (!res.timeValid) res.error = "Certificate validity period invalid";
      else if (!res.chainValid) res.error = "Certificate chain verification failed";
    }
  }
  return res;
#endif
}

std::optional<GeneratedCertPair> GenerateTestCertificatePem(
    std::string_view commonName,
    const std::vector<std::string>& sanDnsNames,
    int validDays,
    const GeneratedCertPair* issuerCa,
    bool isCa) {
#ifndef FFCPP_HAS_OPENSSL
  (void)commonName;
  (void)sanDnsNames;
  (void)validDays;
  (void)issuerCa;
  (void)isCa;
  return std::nullopt;
#else
  if (commonName.empty() || validDays <= 0) {
    return std::nullopt;
  }

  // 1. Всегда генерируем собственную ключевую пару RSA-2048 для нового субъекта
  UniqueEvpPkey subjectKey;
  {
    UniqueEvpPkeyCtx kctx(EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr));
    if (!kctx) return std::nullopt;
    if (EVP_PKEY_keygen_init(kctx.get()) <= 0) return std::nullopt;
    if (EVP_PKEY_CTX_set_rsa_keygen_bits(kctx.get(), 2048) <= 0) {
      return std::nullopt;
    }
    EVP_PKEY* rawKey = nullptr;
    if (EVP_PKEY_keygen(kctx.get(), &rawKey) <= 0 || !rawKey) {
      return std::nullopt;
    }
    subjectKey.reset(rawKey);
  }

  // Загружаем ключ подписи УЦ (issuerCa), если сертификат не самоподписанный
  UniqueEvpPkey issuerKey;
  UniqueX509 issuerCert;
  if (issuerCa != nullptr && !issuerCa->keyPem.empty() && !issuerCa->certPem.empty()) {
    UniqueBio keyBio(
        BIO_new_mem_buf(issuerCa->keyPem.data(),
                        static_cast<int>(issuerCa->keyPem.size())));
    if (!keyBio) return std::nullopt;
    EVP_PKEY* rawIssuer =
        PEM_read_bio_PrivateKey(keyBio.get(), nullptr, nullptr, nullptr);
    if (!rawIssuer) return std::nullopt;
    issuerKey.reset(rawIssuer);

    std::vector<UniqueX509> caCerts = ParsePemCertificates(issuerCa->certPem);
    if (caCerts.empty() || !caCerts[0]) return std::nullopt;
    issuerCert = std::move(caCerts[0]);
  }

  // 2. Создаём пустой X.509 v3 сертификат
  UniqueX509 cert(X509_new());
  if (!cert) return std::nullopt;

  if (X509_set_version(cert.get(), 2) != 1) return std::nullopt;  // v3 = 2

  UniqueAsn1Int serial(ASN1_INTEGER_new());
  if (!serial) return std::nullopt;
  // Генерируем 64-битный положительный серийный номер
  std::array<uint8_t, 8> serialBytes{};
  if (!security::crypto::FillRandomBytes(serialBytes.data(), serialBytes.size())) {
    return std::nullopt;
  }
  serialBytes[0] &= 0x7FU;  // положительное число
  if (serialBytes[0] == 0) serialBytes[0] = 0x01;
  BIGNUM* bnRaw =
      BN_bin2bn(serialBytes.data(), static_cast<int>(serialBytes.size()), nullptr);
  if (!bnRaw) return std::nullopt;
  std::unique_ptr<BIGNUM, void (*)(BIGNUM*)> bn(bnRaw, BN_free);
  if (BN_to_ASN1_INTEGER(bn.get(), serial.get()) == nullptr) {
    return std::nullopt;
  }
  if (X509_set_serialNumber(cert.get(), serial.get()) != 1) {
    return std::nullopt;
  }

  // Время действия: notBefore = now - 60s, notAfter = now + validDays * 86400s
  if (!X509_gmtime_adj(X509_getm_notBefore(cert.get()), -60)) {
    return std::nullopt;
  }
  const int64_t totalSec = static_cast<int64_t>(validDays) * 86400LL;
  if (!X509_gmtime_adj(X509_getm_notAfter(cert.get()),
                       static_cast<long>(totalSec))) {
    return std::nullopt;
  }

  // 3. Subject и Issuer имена
  X509_NAME* name = X509_get_subject_name(cert.get());
  if (!name) return std::nullopt;
  if (X509_NAME_add_entry_by_txt(
          name, "CN", MBSTRING_ASC,
          reinterpret_cast<const unsigned char*>(commonName.data()),
          static_cast<int>(commonName.size()), -1, 0) != 1) {
    return std::nullopt;
  }

  if (issuerCert) {
    X509_NAME* issuerSubj = X509_get_subject_name(issuerCert.get());
    if (!issuerSubj ||
        X509_set_issuer_name(cert.get(), issuerSubj) != 1) {
      return std::nullopt;
    }
  } else {
    if (X509_set_issuer_name(cert.get(), name) != 1) {
      return std::nullopt;
    }
  }

  // 4. Открытый ключ субъекта
  if (X509_set_pubkey(cert.get(), subjectKey.get()) != 1) {
    return std::nullopt;
  }

  // 5. Расширения X.509 v3 через X509V3_EXT_conf_nid
  X509V3_CTX v3ctx;
  X509V3_set_ctx_nodb(&v3ctx);
  X509V3_set_ctx(&v3ctx, issuerCert ? issuerCert.get() : cert.get(), cert.get(),
                 nullptr, nullptr, 0);

  auto addExtension = [&cert, &v3ctx](int nid,
                                      const std::string& value) -> bool {
    UniqueX509Ext ext(
        X509V3_EXT_conf_nid(nullptr, &v3ctx, nid, value.c_str()));
    if (!ext) return false;
    int rc = X509_add_ext(cert.get(), ext.get(), -1);
    return rc == 1;
  };

  if (!addExtension(NID_basic_constraints,
                    isCa ? "critical,CA:TRUE" : "critical,CA:FALSE")) {
    return std::nullopt;
  }
  if (!addExtension(NID_key_usage,
                    isCa ? "critical,keyCertSign,cRLSign"
                         : "critical,digitalSignature,keyEncipherment")) {
    return std::nullopt;
  }
  if (!isCa) {
    if (!addExtension(NID_ext_key_usage, "serverAuth")) {
      return std::nullopt;
    }
  }

  if (!isCa && !sanDnsNames.empty()) {
    std::string sanValue;
    for (size_t i = 0; i < sanDnsNames.size(); ++i) {
      if (i > 0) sanValue += ",";
      if (IsIpv4Literal(sanDnsNames[i]) || IsIpv6Literal(sanDnsNames[i])) {
        sanValue += "IP:";
      } else {
        sanValue += "DNS:";
      }
      sanValue += sanDnsNames[i];
    }
    if (!addExtension(NID_subject_alt_name, sanValue)) {
      return std::nullopt;
    }
  }

  // 6. Подпись сертификата закрытым ключом УЦ (или собственным для самоподписанного)
  EVP_PKEY* signingKey = issuerKey ? issuerKey.get() : subjectKey.get();
  if (X509_sign(cert.get(), signingKey, EVP_sha256()) <= 0) {
    return std::nullopt;
  }

  // 7. Сериализация сертификата и закрытого ключа субъекта в PEM
  UniqueBio certBio(BIO_new(BIO_s_mem()));
  UniqueBio keyBio(BIO_new(BIO_s_mem()));
  if (!certBio || !keyBio) return std::nullopt;

  if (PEM_write_bio_X509(certBio.get(), cert.get()) != 1) {
    return std::nullopt;
  }
  if (PEM_write_bio_PrivateKey(keyBio.get(), subjectKey.get(), nullptr, nullptr, 0,
                               nullptr, nullptr) != 1) {
    return std::nullopt;
  }

  auto bioToString = [](BIO* bio) -> std::string {
    char* data = nullptr;
    long len = BIO_get_mem_data(bio, &data);
    if (len <= 0 || !data) return "";
    return std::string(data, static_cast<size_t>(len));
  };

  GeneratedCertPair pair;
  pair.certPem = bioToString(certBio.get());
  pair.keyPem = bioToString(keyBio.get());
  pair.spkiSha256Base64 = ComputeSpkiSha256Base64(cert.get());

  if (pair.certPem.empty() || pair.keyPem.empty() ||
      pair.spkiSha256Base64.empty()) {
    return std::nullopt;
  }
  return pair;
#endif
}

}  // namespace security::certs
