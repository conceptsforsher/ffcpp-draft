/* MPL 2.0 - security/cert_verifier
 *
 * Реализация верификатора X.509-сертификатов и HPKP-пиннинга
 * (аналог security/manager/ssl/CertVerifier.cpp и PublicKeyPinningService.cpp):
 *   - Сопоставление имён хоста по RFC 6125 (точные и wildcard SAN/CN, IP-литералы)
 *   - CertPinningService (HPKP: Pin-SHA256, max-age, includeSubDomains)
 *   - VerifyX509CertificatePem (проверка цепочки, срока действия, хоста, SPKI-пина)
 *   - GenerateTestCertificatePem (генерация X.509 v3 PCA/листовых сертификатов)
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace security::certs {

// Сопоставление шаблона SAN/CN имени хоста по RFC 6125:
//   - Регистронезависимое сравнение для DNS, игнорирование хвостовой точки '.'
//   - Wildcard '*' допустим строго как единственный символ самой левой метки
//     шаблона вида "*.example.com", с не менее чем 2 метками после '*',
//     и совпадает ровно с 1 меткой
//   - Для IP-адресов wildcard запрещён, допускается только точное совпадение
bool MatchesHostnameRfc6125(std::string_view pattern,
                            std::string_view host) noexcept;

// Запись HPKP-пина для хоста.
struct PinEntry {
  std::string host;
  std::vector<std::string> spkiSha256Base64;
  int64_t expirySec{0};
  bool includeSubDomains{false};
};

// Сервис проверки публичных ключей (HPKP / static pinning).
class CertPinningService {
 public:
  // Обработка заголовка Public-Key-Pins. Возвращает true при корректном разборе.
  bool processHeader(std::string_view host,
                     std::string_view hpkpHeader,
                     int64_t nowSec);

  // Добавление или обновление пина для хоста.
  void addPin(std::string_view host,
              std::vector<std::string> spkiSha256Base64,
              int64_t maxAgeSec,
              bool includeSubDomains,
              int64_t nowSec);

  // Проверка наличия активного пина для хоста (включая родительские домены
  // с includeSubDomains).
  bool hasPinForHost(std::string_view host, int64_t nowSec) const;

  // Проверка соответствия цепочки SPKI-хешей активным пинам хоста.
  // Если для хоста нет активного пина, возвращает true.
  bool verifyPins(std::string_view host,
                  const std::vector<std::string>& certChainSpkiSha256Base64,
                  int64_t nowSec) const;

 private:
  std::vector<PinEntry> mPins;
};

// Результат проверки X.509 сертификата.
struct CertVerifyResult {
  bool ok{false};
  bool chainValid{false};
  bool hostnameValid{false};
  bool timeValid{false};
  bool pinValid{true};
  std::string subjectCn;
  std::vector<std::string> sanDnsNames;
  std::string spkiSha256Base64;
  std::string error;
};

// Проверка PEM-сертификата (leafPem) для указанного хоста через OpenSSL:
//   - Синтаксис PEM/X.509
//   - Верификация цепочки (trustedCaPems или системное хранилище, если пусто)
//   - Проверка времени (nowSec > 0 -> проверка на момент nowSec)
//   - Проверка имени хоста (SAN dNSName/CN по RFC 6125)
//   - Вычисление SPKI SHA-256 Base64 и проверка через pinning (если задан)
CertVerifyResult VerifyX509CertificatePem(
    std::string_view leafPem,
    std::string_view host,
    int64_t nowSec = 0,
    const std::vector<std::string>& trustedCaPems = {},
    const CertPinningService* pinning = nullptr);

// Пара сгенерированного X.509-сертификата и его закрытого ключа в формате PEM.
struct GeneratedCertPair {
  std::string certPem;
  std::string keyPem;
  std::string spkiSha256Base64;
};

// Генерация реального X.509 v3 сертификата (RSA 2048 + SHA-256):
//   - commonName и SAN (dNSName / IP)
//   - basicConstraints (CA:TRUE или CA:FALSE)
//   - keyUsage / extendedKeyUsage
//   - Подпись собственным ключом или ключом issuerCa
std::optional<GeneratedCertPair> GenerateTestCertificatePem(
    std::string_view commonName,
    const std::vector<std::string>& sanDnsNames = {},
    int validDays = 365,
    const GeneratedCertPair* issuerCa = nullptr,
    bool isCa = false);

}  // namespace security::certs
