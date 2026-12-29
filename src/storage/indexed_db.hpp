/* MPL 2.0 - storage/indexed_db
 *
 * Реализация транзакционного хранилища IndexedDB (архитектурный перевод
 * dom/indexedDB/ActorsParent.cpp, IDBDatabase.cpp, IDBObjectStore.cpp,
 * IDBIndex.cpp, IDBKeyRange.cpp, IDBTransaction.cpp из Mozilla Firefox):
 *   - Иерархическая типизированная модель ключей W3C IndexedDB
 *     (Number < Date < String < Binary < Array) с тотальным упорядочиванием
 *   - IDBKeyRange (only, lowerBound, upperBound, bound с open/closed границами)
 *   - IDBObjectStore (keyPath, autoIncrement, put/add/get/getAll/delete/clear/count,
 *     курсоры forward/reverse/unique)
 *   - Вторичные индексы IDBIndex (unique constraint, get/getKey/getAll)
 *   - Настоящие ACID-транзакции (ReadOnly / ReadWrite / VersionChange)
 *     с откатом (abort/rollback) через снимок состояния
 *   - Персистентность на диск (бинарный формат с контрольной суммой FNV-1a и
 *     атомарной записью)
 */
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace storage::idb {

// Типы ключей IndexedDB в порядке возрастания приоритета по спецификации W3C §2.1:
// Number < Date < String < Binary < Array.
enum class KeyType : uint8_t {
  Number = 0,
  Date = 1,
  String = 2,
  Binary = 3,
  Array = 4,
};

struct IdbKey {
  KeyType type{KeyType::Number};
  double numVal{0.0};                  // для Number и Date (мс с эпохи)
  std::string strVal;                  // для String
  std::vector<uint8_t> binVal;         // для Binary
  std::vector<IdbKey> arrayVal;        // для Array

  static IdbKey Number(double v);
  static IdbKey Date(double epochMs);
  static IdbKey String(std::string s);
  static IdbKey Binary(std::vector<uint8_t> b);
  static IdbKey Array(std::vector<IdbKey> elems);

  // Строгий компаратор W3C IndexedDB Key Comparison.
  int compare(const IdbKey& other) const noexcept;
  bool operator<(const IdbKey& o) const noexcept { return compare(o) < 0; }
  bool operator==(const IdbKey& o) const noexcept { return compare(o) == 0; }
  bool operator!=(const IdbKey& o) const noexcept { return compare(o) != 0; }
  bool operator<=(const IdbKey& o) const noexcept { return compare(o) <= 0; }
  bool operator>(const IdbKey& o) const noexcept { return compare(o) > 0; }
  bool operator>=(const IdbKey& o) const noexcept { return compare(o) >= 0; }

  std::string toString() const;
};

// Диапазон ключей W3C IDBKeyRange.
struct KeyRange {
  std::optional<IdbKey> lower;
  std::optional<IdbKey> upper;
  bool lowerOpen{false};
  bool upperOpen{false};

  static KeyRange only(IdbKey value);
  static KeyRange lowerBound(IdbKey lower, bool open = false);
  static KeyRange upperBound(IdbKey upper, bool open = false);
  static KeyRange bound(IdbKey lower, IdbKey upper,
                        bool lowerOpen = false, bool upperOpen = false);

  bool includes(const IdbKey& key) const noexcept;
};

// Значение записи (хранится как JSON-строка или сырой буфер с метаданными).
struct IdbRecord {
  IdbKey key;
  std::string valueJson;
};

enum class CursorDirection : uint8_t {
  Next = 0,
  NextUnique,
  Prev,
  PrevUnique,
};

enum class TransactionMode : uint8_t {
  ReadOnly = 0,
  ReadWrite,
  VersionChange,
};

enum class IdbError : uint8_t {
  Ok = 0,
  ConstraintError,
  NotFoundError,
  ReadOnlyError,
  TransactionInactiveError,
  DataError,
  VersionError,
  QuotaExceededError,
  IoError,
};

struct IdbStatus {
  IdbError code{IdbError::Ok};
  std::string message;
  bool ok() const noexcept { return code == IdbError::Ok; }
};

// Определение вторичного индекса (IDBIndex).
struct IndexSchema {
  std::string name;
  std::string keyPath;
  bool unique{false};
  bool multiEntry{false};
};

// Хранилище объектов (IDBObjectStore).
struct ObjectStoreData {
  std::string name;
  std::string keyPath;
  bool autoIncrement{false};
  int64_t nextAutoKey{1};
  std::map<IdbKey, std::string> records;
  std::map<std::string, IndexSchema> indexes;
  // Индекс: indexName -> multimap(indexKey -> primaryKey)
  std::map<std::string, std::multimap<IdbKey, IdbKey>> indexEntries;
};

class IdbDatabase;

// ACID-транзакция IndexedDB с поддержкой отката (abort/rollback).
class IdbTransaction {
 public:
  IdbTransaction(IdbDatabase& db, TransactionMode mode,
                 std::vector<std::string> scopeStores);
  ~IdbTransaction();

  TransactionMode mode() const noexcept { return mMode; }
  bool active() const noexcept { return mActive; }
  bool committed() const noexcept { return mCommitted; }
  bool aborted() const noexcept { return mAborted; }

  // Операции схемы (допустимы только в VersionChange).
  IdbStatus createObjectStore(const std::string& name,
                              const std::string& keyPath = "",
                              bool autoIncrement = false);
  IdbStatus deleteObjectStore(const std::string& name);
  IdbStatus createIndex(const std::string& storeName,
                        const std::string& indexName,
                        const std::string& keyPath,
                        bool unique = false);

  // Операции над данными (put / add / get / getAll / delete / clear / count).
  IdbStatus put(const std::string& storeName, std::string valueJson,
                std::optional<IdbKey> explicitKey = std::nullopt,
                IdbKey* outKey = nullptr);
  IdbStatus add(const std::string& storeName, std::string valueJson,
                std::optional<IdbKey> explicitKey = std::nullopt,
                IdbKey* outKey = nullptr);
  std::optional<std::string> get(const std::string& storeName,
                                 const IdbKey& key) const;
  std::vector<IdbRecord> getAll(const std::string& storeName,
                                const std::optional<KeyRange>& range = std::nullopt,
                                size_t limit = 0) const;
  IdbStatus remove(const std::string& storeName, const IdbKey& key);
  IdbStatus clear(const std::string& storeName);
  size_t count(const std::string& storeName,
               const std::optional<KeyRange>& range = std::nullopt) const;

  // Запросы по вторичному индексу (IDBIndex).
  std::optional<IdbRecord> indexGet(const std::string& storeName,
                                    const std::string& indexName,
                                    const IdbKey& indexKey) const;
  std::vector<IdbRecord> indexGetAll(
      const std::string& storeName, const std::string& indexName,
      const std::optional<KeyRange>& range = std::nullopt,
      CursorDirection dir = CursorDirection::Next) const;

  // Проход курсором по хранилищу (forward / prev).
  void openCursor(const std::string& storeName,
                  const std::optional<KeyRange>& range,
                  CursorDirection direction,
                  const std::function<bool(const IdbRecord&)>& visitor) const;

  // Завершение транзакции: commit сохраняет изменения, abort полностью откатывает их.
  IdbStatus commit();
  void abort();

 private:
  friend class IdbDatabase;
  bool IsStoreInScope(const std::string& name) const;
  IdbStatus WriteRecord(const std::string& storeName, std::string valueJson,
                        std::optional<IdbKey> explicitKey, bool failIfExists,
                        IdbKey* outKey);
  static std::optional<IdbKey> ExtractKeyByPath(std::string_view json,
                                                std::string_view keyPath);
  static IdbStatus RebuildIndex(ObjectStoreData& store, const IndexSchema& idx);

  IdbDatabase& mDb;
  TransactionMode mMode;
  std::vector<std::string> mScope;
  bool mActive{true};
  bool mCommitted{false};
  bool mAborted{false};
  // Снимок состояния хранилищ на момент начала write-транзакции для отката
  std::map<std::string, ObjectStoreData> mSnapshot;
  uint64_t mPrevVersion{0};
};

// База данных IndexedDB (IDBDatabase) с бинарной персистентностью.
class IdbDatabase {
 public:
  IdbDatabase(std::string origin, std::string name, uint64_t version = 1);

  const std::string& origin() const noexcept { return mOrigin; }
  const std::string& name() const noexcept { return mName; }
  uint64_t version() const noexcept { return mVersion; }
  std::vector<std::string> objectStoreNames() const;
  bool hasObjectStore(const std::string& name) const;

  // Общий приблизительный размер хранимых данных в байтах (для QuotaManager).
  size_t estimatedBytes() const noexcept;

  // Открытие транзакции.
  std::unique_ptr<IdbTransaction> transaction(
      std::vector<std::string> storeNames,
      TransactionMode mode = TransactionMode::ReadOnly);

  // Сериализация и восстановление базы в бинарный буфер / файл с проверкой CRC/FNV1a.
  std::vector<uint8_t> serializeBinary() const;
  static std::optional<IdbDatabase> deserializeBinary(const std::vector<uint8_t>& buf);
  bool saveToFile(const std::string& path) const;
  static std::optional<IdbDatabase> loadFromFile(const std::string& path);

 private:
  friend class IdbTransaction;
  friend class IdbFactory;

  std::string mOrigin;
  std::string mName;
  uint64_t mVersion{1};
  std::map<std::string, ObjectStoreData> mStores;
};

// Фабрика баз данных IndexedDB (window.indexedDB — IDBFactory).
class IdbFactory {
 public:
  using UpgradeCallback = std::function<void(IdbTransaction&, uint64_t oldVersion,
                                             uint64_t newVersion)>;

  struct OpenResult {
    IdbStatus status;
    std::shared_ptr<IdbDatabase> database;
  };

  OpenResult open(const std::string& origin, const std::string& dbName,
                  uint64_t version, UpgradeCallback onUpgradeNeeded = nullptr);
  bool deleteDatabase(const std::string& origin, const std::string& dbName);
  std::vector<std::string> listDatabases(const std::string& origin) const;

 private:
  std::map<std::string, std::shared_ptr<IdbDatabase>> mDatabases;
};

}  // namespace storage::idb
