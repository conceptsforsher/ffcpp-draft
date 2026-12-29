/* MPL 2.0 - security/url_classifier
 *
 * Реализация подсистемы классификации URL Google Safe Browsing v4
 * (аналог toolkit/components/url-classifier/ в Mozilla Firefox):
 *   - Канонизация URL и нормализация IPv4-хостов
 *   - Генерация суффиксов хоста и префиксов пути (host/path expressions)
 *   - SHA-256 полных хешей и 4-байтные big-endian префиксы
 *   - Rice-Golomb кодирование/декодирование дельт (RiceDeltaEncoding)
 *   - Локальный индекс префиксов и сервис UrlClassifierService
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace security::safebrowsing {

// Тип списка угроз Google Safe Browsing v4.
enum class ThreatList : uint8_t {
  None = 0,
  Phishing,
  Malware,
  UnwantedSoftware,
  HarmfulApplication,
};

// Официальное имя списка угроз (goog-phish-proto и т.д.).
std::string_view ThreatListName(ThreatList list) noexcept;

// Полная канонизация URL по спецификации Google Safe Browsing v4:
// удаление ASCII tab/CR/LF и внешних пробелов, отсечение #fragment,
// циклическое percent-декодирование, нормализация хоста и IPv4 (dec/oct/hex),
// удаление userinfo и порта, схлопывание пути и повторное percent-экранирование.
std::string CanonicalizeUrl(std::string_view rawUrl);

// Генерация выражений (суффиксы хоста + префиксы пути) для классификации URL.
// Возвращает дедуплицированный список до 30 выражений.
std::vector<std::string> GenerateHostPathExpressions(std::string_view rawUrl);

// SHA-256 хеш выражения канонизации.
std::array<uint8_t, 32> HashExpressionSha256(std::string_view expr);

// Первые 4 байта полного SHA-256 хеша в порядке big-endian.
uint32_t HashPrefix4(const std::array<uint8_t, 32>& fullHash) noexcept;

// Побитовое декодирование Rice-Golomb дельт (LSB-first, формат RiceDeltaEncoding).
std::vector<uint32_t> DecodeRiceGolombDeltas(const uint8_t* data,
                                             size_t len,
                                             uint32_t firstValue,
                                             uint8_t riceParameter,
                                             size_t numEntries);

// Парное кодирование отсортированных значений в Rice-Golomb дельты.
std::vector<uint8_t> EncodeRiceGolombDeltas(
    const std::vector<uint32_t>& sortedValues,
    uint8_t riceParameter);

// Результат классификации URL.
struct ThreatMatch {
  bool matched{false};
  ThreatList list{ThreatList::None};
  std::string listName;
  std::string matchedExpression;
  std::string hashHex;
};

// Сервис локальной классификации URL с префиксным индексом и таблицей полных хешей.
class UrlClassifierService {
 public:
  // Загружает встроенный набор тестовых URL апстрим Firefox Safe Browsing.
  UrlClassifierService();

  bool enabled{true};
  bool phishingEnabled{true};
  bool malwareEnabled{true};
  bool unwantedEnabled{true};

  // Добавляет URL в список угроз: канонизирует, вычисляет SHA-256 и индексирует.
  void addThreatUrl(ThreatList list, std::string_view url);

  // Добавляет полный 32-байтный SHA-256 хеш угрозы в список.
  void addThreatFullHash(ThreatList list,
                         const std::array<uint8_t, 32>& fullHash);

  // Загружает префиксы из Rice-Golomb сжатого потока в отсортированный индекс.
  // Возвращает количество загруженных записей.
  size_t loadRiceEncodedPrefixes(ThreatList list,
                                 const uint8_t* data,
                                 size_t len,
                                 uint32_t firstValue,
                                 uint8_t riceParameter,
                                 size_t numEntries);

  // Бинарный поиск 4-байтного префикса в индексе списка угроз.
  bool hasPrefixMatch(ThreatList list, uint32_t prefix4) const;

  // Классифицирует URL с учётом флагов enabled / phishingEnabled / malwareEnabled / unwantedEnabled.
  ThreatMatch classify(std::string_view url) const;

  // Количество записей (полных хешей) в указанном списке угроз.
  size_t entryCount(ThreatList list) const noexcept;

  // Сериализация и десериализация локальной базы угроз.
  std::string serializeDatabase() const;
  size_t deserializeDatabase(std::string_view data);

 private:
  struct ListStorage {
    std::vector<uint32_t> prefixes;             // отсортированные 4-байтные префиксы
    std::vector<std::array<uint8_t, 32>> fullHashes;  // отсортированные полные хеши
  };

  ListStorage* storageFor(ThreatList list) noexcept;
  const ListStorage* storageFor(ThreatList list) const noexcept;
  bool isListAllowed(ThreatList list) const noexcept;

  ListStorage mPhishing;
  ListStorage mMalware;
  ListStorage mUnwanted;
  ListStorage mHarmful;
};

}  // namespace security::safebrowsing
