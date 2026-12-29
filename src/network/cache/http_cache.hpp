/* MPL 2.0 - network/cache
 *
 * Перевод на C++20 подсистемы HTTP-кэширования Necko (netwerk/cache2/)
 * в соответствии с RFC 9111 (HTTP Caching):
 *   - разбор Cache-Control и HTTP-дат (IMF-fixdate, RFC 850, asctime)
 *   - вычисление времени свежести (max-age, Expires, эвристика 10% Last-Modified)
 *   - сопоставление заголовка Vary
 *   - условные запросы (If-None-Match / If-Modified-Since) и слияние 304 Not Modified
 *   - инвалидация при небезопасных методах (POST/PUT/DELETE/PATCH)
 *   - LRU-вытеснение по бюджету памяти
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace network::cache {

using HeaderList = std::vector<std::pair<std::string, std::string>>;

struct CacheControl {
  bool noStore{false};
  bool noCache{false};
  bool mustRevalidate{false};
  bool isPublic{false};
  bool isPrivate{false};
  bool immutable{false};
  std::optional<int64_t> maxAge;
  std::optional<int64_t> sMaxAge;
  std::optional<int64_t> staleWhileRevalidate;
  std::optional<int64_t> maxStale;
  std::optional<int64_t> minFresh;
};

struct CacheEntry {
  std::string url;
  uint16_t statusCode{200};
  HeaderList responseHeaders;
  // Заголовки исходного запроса, участвующие в Vary.
  HeaderList storedRequestHeaders;
  std::string body;

  int64_t storedAtSec{0};
  int64_t responseDateSec{0};
  int64_t freshnessLifetimeSec{0};
  int64_t lastUsedSeq{0};

  std::string etag;
  std::string lastModified;
  std::vector<std::string> varyHeaders;
  bool varyStar{false};
  CacheControl cacheControl;

  size_t ApproxBytes() const noexcept {
    return url.size() + body.size() + etag.size() + lastModified.size() + 256;
  }
};

enum class CacheLookupKind : uint8_t {
  Miss = 0,
  FreshHit,
  StaleNeedsValidation,
};

struct CacheLookupResult {
  CacheLookupKind kind{CacheLookupKind::Miss};
  std::optional<CacheEntry> entry;
  // Условные заголовки для повторной валидации (If-None-Match / If-Modified-Since).
  HeaderList conditionalHeaders;
};

// Разбор заголовка Cache-Control (RFC 9111 §5.2).
CacheControl ParseCacheControl(std::string_view header);

// Разбор HTTP-даты (IMF-fixdate, RFC 850, ANSI C asctime).
std::optional<int64_t> ParseHttpDate(std::string_view input) noexcept;

// Хранилище HTTP-кэша (аналог CacheStorage / CacheIndex в netwerk/cache2).
class HttpCacheStorage {
 public:
  explicit HttpCacheStorage(size_t maxCapacityBytes = 32 * 1024 * 1024);

  // Сохранение ответа в кэш (возвращает false, если ответ не подлежит кэшированию).
  bool Store(std::string_view url,
             uint16_t statusCode,
             const HeaderList& requestHeaders,
             const HeaderList& responseHeaders,
             std::string body,
             int64_t nowSec);

  // Поиск записи в кэше с проверкой Vary и свежести.
  CacheLookupResult Lookup(std::string_view url,
                           const HeaderList& requestHeaders,
                           int64_t nowSec);

  // Обновление заголовков и свежести записи при получении ответа 304 Not Modified.
  bool ApplyNotModified(std::string_view url,
                        const HeaderList& requestHeaders,
                        const HeaderList& responseHeaders304,
                        int64_t nowSec);

  // Инвалидация кэша при выполнении небезопасного метода (POST/PUT/DELETE/PATCH).
  void OnUnsafeMethod(std::string_view url, std::string_view method);

  void Clear();
  size_t EntryCount() const noexcept { return mEntries.size(); }
  size_t CurrentBytes() const noexcept { return mCurrentBytes; }

 private:
  static std::optional<std::string> FindHeader(const HeaderList& headers,
                                               std::string_view name);
  static bool VaryMatches(const CacheEntry& entry,
                          const HeaderList& requestHeaders);
  static int64_t ComputeFreshness(const CacheControl& cc,
                                  const HeaderList& responseHeaders,
                                  int64_t nowSec,
                                  int64_t& outDateSec);
  void EvictToCapacity();

  size_t mMaxCapacityBytes;
  size_t mCurrentBytes{0};
  int64_t mSeq{0};
  std::unordered_map<std::string, CacheEntry> mEntries;
};

}  // namespace network::cache
