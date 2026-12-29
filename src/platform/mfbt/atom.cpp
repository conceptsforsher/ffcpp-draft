/* MPL 2.0 - platform/mfbt
 *
 * Реализация Atom и AtomTable (аналог nsAtomTable в Gecko).
 *
 * Порядок блокировок строго подчинён правилу: id_mutex_ -> shard.mutex.
 * Быстрый путь (поиск уже интернированного атома) захватывает только один
 * shard.mutex и полностью параллелен между шардами.
 */

#include "platform/mfbt/atom.hpp"

#include "platform/mfbt/hash_functions.hpp"

namespace platform {

Atom AtomTable::Intern(std::string_view aText) {
  const uint32_t hash = HashString(aText);
  const size_t shard_idx = static_cast<size_t>(hash) & (kNumShards - 1);
  Shard& shard = shards_[shard_idx];

  // Быстрый путь: атом уже интернирован в этом шарде.
  {
    std::lock_guard<std::mutex> shard_lock(shard.mutex);
    auto it = shard.index.find(aText);
    if (it != shard.index.end()) {
      const Entry* existing = it->second;
      return Atom(existing->id, existing->hash, std::string_view(existing->text));
    }
  }

  // Медленный путь: новый атом. Строгий порядок блокировок id_mutex_ -> shard.mutex
  // исключает взаимную блокировку (ABBA) с Clear() и гарантирует согласованность by_id_.
  std::unique_lock<std::shared_mutex> id_lock(id_mutex_);
  std::lock_guard<std::mutex> shard_lock(shard.mutex);

  // Повторная проверка после повторного захвата shard.mutex.
  auto it = shard.index.find(aText);
  if (it != shard.index.end()) {
    const Entry* existing = it->second;
    return Atom(existing->id, existing->hash, std::string_view(existing->text));
  }

  auto entry = std::make_unique<Entry>();
  entry->text = std::string(aText);
  entry->hash = hash;
  entry->id = next_id_++;

  const Entry* raw = entry.get();
  const std::string_view view(raw->text);

  shard.entries.push_back(std::move(entry));
  shard.index.emplace(view, raw);

  if (raw->id >= by_id_.size()) {
    by_id_.resize(static_cast<size_t>(raw->id) + 1, nullptr);
  }
  by_id_[raw->id] = raw;

  return Atom(raw->id, raw->hash, view);
}

std::optional<Atom> AtomTable::Lookup(std::string_view aText) const {
  const uint32_t hash = HashString(aText);
  const size_t shard_idx = static_cast<size_t>(hash) & (kNumShards - 1);
  const Shard& shard = shards_[shard_idx];

  std::lock_guard<std::mutex> shard_lock(shard.mutex);
  auto it = shard.index.find(aText);
  if (it == shard.index.end()) {
    return std::nullopt;
  }
  const Entry* existing = it->second;
  return Atom(existing->id, existing->hash, std::string_view(existing->text));
}

std::optional<Atom> AtomTable::FindById(uint32_t aId) const {
  if (aId == 0) {
    return std::nullopt;
  }
  std::shared_lock<std::shared_mutex> id_lock(id_mutex_);
  if (static_cast<size_t>(aId) >= by_id_.size()) {
    return std::nullopt;
  }
  const Entry* entry = by_id_[aId];
  if (entry == nullptr) {
    return std::nullopt;
  }
  return Atom(entry->id, entry->hash, std::string_view(entry->text));
}

size_t AtomTable::Count() const noexcept {
  std::shared_lock<std::shared_mutex> id_lock(id_mutex_);
  if (by_id_.empty()) {
    return 0;
  }
  return by_id_.size() - 1;
}

void AtomTable::Clear() {
  // Порядок блокировок: id_mutex_ (unique) -> по одному shard.mutex.
  std::unique_lock<std::shared_mutex> id_lock(id_mutex_);
  for (Shard& shard : shards_) {
    std::lock_guard<std::mutex> shard_lock(shard.mutex);
    shard.index.clear();
    shard.entries.clear();
  }
  by_id_.assign(1, nullptr);
  next_id_ = 1;
}

AtomTable& AtomTable::Global() {
  static AtomTable instance;
  return instance;
}

}  // namespace platform
