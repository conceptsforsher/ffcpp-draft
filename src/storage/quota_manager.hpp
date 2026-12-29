/* MPL 2.0 - storage/quota_manager
 *
 * Менеджер квот хранилища по Origin (архитектурный перевод dom/quota/QuotaManager.cpp):
 *   - Глобальный и per-origin лимит квоты (group limit / origin limit)
 *   - Учёт потребления по типам хранилищ (IndexedDB, localStorage, Cache API)
 *   - Защита persistent origins (StorageManager.persist()) от вытеснения
 *   - Вытеснение наименее недавно использованных (LRU) best-effort origins
 *     при превышении глобального порога
 */
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace storage {

enum class StorageBucketType : uint8_t {
  IndexedDB = 0,
  LocalStorage,
  CacheApi,
  Opfs,
};

struct StorageEstimate {
  uint64_t usageBytes{0};
  uint64_t quotaBytes{0};
  bool persisted{false};
};

class QuotaManager {
 public:
  explicit QuotaManager(uint64_t globalLimitBytes = 512ULL * 1024ULL * 1024ULL,
                        uint64_t perOriginLimitBytes = 128ULL * 1024ULL * 1024ULL);

  // Резервирование / обновление объёма хранилища для Origin.
  // Возвращает false, если квота превышена и освободить место не удалось.
  bool updateUsage(std::string_view origin, StorageBucketType bucket,
                   uint64_t newBytes, int64_t nowSec);

  // Пометить Origin как постоянный (navigator.storage.persist()).
  void setPersisted(std::string_view origin, bool persisted);
  bool isPersisted(std::string_view origin) const;

  // navigator.storage.estimate()
  StorageEstimate estimate(std::string_view origin) const;

  uint64_t totalUsageBytes() const noexcept;
  uint64_t globalLimitBytes() const noexcept { return mGlobalLimit; }

  // Удаление данных Origin и список вытесненных Origins при последней очистке.
  void clearOrigin(std::string_view origin);
  std::vector<std::string> evictToFit(uint64_t requiredFreeBytes,
                                      std::string_view protectedOrigin = "");

 private:
  struct OriginUsage {
    std::map<StorageBucketType, uint64_t> buckets;
    bool persisted{false};
    int64_t lastAccessSec{0};

    uint64_t total() const noexcept {
      uint64_t s = 0;
      for (const auto& [_, v] : buckets) s += v;
      return s;
    }
  };

  uint64_t mGlobalLimit;
  uint64_t mPerOriginLimit;
  std::map<std::string, OriginUsage> mOrigins;
};

}  // namespace storage
