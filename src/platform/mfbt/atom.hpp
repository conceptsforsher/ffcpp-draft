/* MPL 2.0 - platform/mfbt
 *
 * C++20 translation of Gecko's nsAtom / nsAtomTable (xpcom/ds/nsAtomTable.cpp).
 * Реализует потокобезопасную таблицу интернированных строк (атомов) с
 * O(1) сравнением и хешированием по уникальному идентификатору.
 */
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace platform {

class AtomTable;

// Интернированный строковый атом (аналог nsAtom).
// Копирование и сравнение дешёвые: равенство интернированных атомов сводится
// к сравнению целочисленного идентификатора id_.
class Atom {
 public:
  // Порождает нулевой (неинициализированный) атом с id == 0.
  constexpr Atom() noexcept = default;

  // Уникальный идентификатор атома (>= 1 для атомов из AtomTable; 0 для пустого).
  uint32_t id() const noexcept { return id_; }

  // Предвычисленный 32-битный хеш текста (HashString из platform/mfbt/hash_functions.hpp).
  uint32_t hash() const noexcept { return hash_; }

  // Текст атома. Владение строкой осуществляет AtomTable; string_view валиден,
  // пока жива (или не очищена) таблица, выдавшая атом.
  std::string_view text() const noexcept { return text_; }

  // Байтовый размер строки без завершающего нуля.
  size_t size() const noexcept { return text_.size(); }

  // Пуст ли атом (нулевой идентификатор или пустая строка).
  bool empty() const noexcept { return id_ == 0 || text_.empty(); }

  // Проверка на ненулевой (валидный интернированный) атом.
  explicit operator bool() const noexcept { return id_ != 0; }

  // O(1) сравнение по id_; для нулевых атомов — сравнение текстов.
  bool operator==(const Atom& aOther) const noexcept {
    if (id_ != 0 && aOther.id_ != 0) {
      return id_ == aOther.id_;
    }
    return id_ == aOther.id_ && text_ == aOther.text_;
  }

  bool operator!=(const Atom& aOther) const noexcept { return !(*this == aOther); }

  // Упорядочивание по id (для std::map / std::set).
  bool operator<(const Atom& aOther) const noexcept {
    if (id_ != aOther.id_) {
      return id_ < aOther.id_;
    }
    return text_ < aOther.text_;
  }

 private:
  friend class AtomTable;

  constexpr Atom(uint32_t aId, uint32_t aHash, std::string_view aText) noexcept
      : id_(aId), hash_(aHash), text_(aText) {}

  uint32_t id_ = 0;
  uint32_t hash_ = 0;
  std::string_view text_{};
};

// Функтор хеширования для использования Atom в unordered-контейнерах.
struct AtomHash {
  size_t operator()(const Atom& aAtom) const noexcept {
    return static_cast<size_t>(aAtom.hash());
  }
};

// Потокобезопасная таблица интернированных атомов (аналог nsAtomTable).
// Разделена на kNumShards шардов по хешу для параллельных вставок и чтений.
class AtomTable {
 public:
  static constexpr size_t kNumShards = 64;

  AtomTable() = default;
  ~AtomTable() = default;

  AtomTable(const AtomTable&) = delete;
  AtomTable& operator=(const AtomTable&) = delete;

  // Интернирует строку: возвращает существующий атом или создаёт новый.
  [[nodiscard]] Atom Intern(std::string_view aText);

  // Ищет уже интернированный атом без создания нового.
  [[nodiscard]] std::optional<Atom> Lookup(std::string_view aText) const;

  // Находит интернированный атом по его идентификатору.
  [[nodiscard]] std::optional<Atom> FindById(uint32_t aId) const;

  // Количество интернированных атомов в таблице.
  size_t Count() const noexcept;

  // Очищает таблицу (инвалидирует ранее выданные Atom). Вызывать при отсутствии
  // активных пользователей атомов из этой таблицы.
  void Clear();

  // Глобальная процессная таблица атомов (аналог gAtomTable в Gecko).
  static AtomTable& Global();

 private:
  struct Entry {
    std::string text;
    uint32_t id = 0;
    uint32_t hash = 0;
  };

  struct Shard {
    mutable std::mutex mutex;
    std::vector<std::unique_ptr<Entry>> entries;
    std::unordered_map<std::string_view, const Entry*> index;
  };

  mutable std::array<Shard, kNumShards> shards_;
  mutable std::shared_mutex id_mutex_;
  std::vector<const Entry*> by_id_{nullptr};
  uint32_t next_id_ = 1;
};

}  // namespace platform

namespace std {
template <>
struct hash<platform::Atom> {
  size_t operator()(const platform::Atom& aAtom) const noexcept {
    return static_cast<size_t>(aAtom.hash());
  }
};
}  // namespace std
