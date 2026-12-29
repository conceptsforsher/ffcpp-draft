/* MPL 2.0 - storage/quota_manager
 *
 * Реализация менеджера квот QuotaManager (dom/quota/QuotaManager.cpp)
 * с LRU-вытеснением best-effort origins и защитой persistent origins.
 */
#include "storage/quota_manager.hpp"

#include <algorithm>

namespace storage {

QuotaManager::QuotaManager(uint64_t globalLimitBytes,
                           uint64_t perOriginLimitBytes)
    : mGlobalLimit(globalLimitBytes),
      mPerOriginLimit(std::min(perOriginLimitBytes, globalLimitBytes)) {}

uint64_t QuotaManager::totalUsageBytes() const noexcept {
  uint64_t sum = 0;
  for (const auto& [_, u] : mOrigins) sum += u.total();
  return sum;
}

bool QuotaManager::updateUsage(std::string_view origin,
                               StorageBucketType bucket,
                               uint64_t newBytes, int64_t nowSec) {
  std::string key(origin);
  auto& entry = mOrigins[key];
  uint64_t oldBucket = entry.buckets[bucket];
  uint64_t otherOriginBytes = entry.total() - oldBucket;
  if (otherOriginBytes + newBytes > mPerOriginLimit) {
    return false;
  }

  uint64_t currentTotal = totalUsageBytes();
  uint64_t projectedTotal = currentTotal - oldBucket + newBytes;
  if (projectedTotal > mGlobalLimit) {
    uint64_t needFree = projectedTotal - mGlobalLimit;
    evictToFit(needFree, origin);
    // Пересчитываем после вытеснения
    uint64_t afterTotal = totalUsageBytes() - oldBucket + newBytes;
    if (afterTotal > mGlobalLimit) {
      return false;
    }
  }

  entry.buckets[bucket] = newBytes;
  entry.lastAccessSec = nowSec;
  return true;
}

void QuotaManager::setPersisted(std::string_view origin, bool persisted) {
  mOrigins[std::string(origin)].persisted = persisted;
}

bool QuotaManager::isPersisted(std::string_view origin) const {
  auto it = mOrigins.find(std::string(origin));
  return it != mOrigins.end() && it->second.persisted;
}

StorageEstimate QuotaManager::estimate(std::string_view origin) const {
  StorageEstimate est;
  est.quotaBytes = mPerOriginLimit;
  auto it = mOrigins.find(std::string(origin));
  if (it != mOrigins.end()) {
    est.usageBytes = it->second.total();
    est.persisted = it->second.persisted;
  }
  return est;
}

void QuotaManager::clearOrigin(std::string_view origin) {
  mOrigins.erase(std::string(origin));
}

std::vector<std::string> QuotaManager::evictToFit(
    uint64_t requiredFreeBytes, std::string_view protectedOrigin) {
  std::vector<std::pair<int64_t, std::string>> candidates;
  for (const auto& [orig, usage] : mOrigins) {
    if (usage.persisted) continue;
    if (!protectedOrigin.empty() && orig == protectedOrigin) continue;
    if (usage.total() == 0) continue;
    candidates.emplace_back(usage.lastAccessSec, orig);
  }
  // LRU: вытесняем сначала самые старые best-effort origins
  std::sort(candidates.begin(), candidates.end());

  std::vector<std::string> evicted;
  uint64_t freed = 0;
  for (const auto& [_, orig] : candidates) {
    if (freed >= requiredFreeBytes) break;
    auto it = mOrigins.find(orig);
    if (it != mOrigins.end()) {
      freed += it->second.total();
      evicted.push_back(orig);
      mOrigins.erase(it);
    }
  }
  return evicted;
}

}  // namespace storage
