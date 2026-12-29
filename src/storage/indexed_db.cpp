/* MPL 2.0 - storage/indexed_db
 *
 * Реализация транзакционной базы данных IndexedDB (W3C IndexedDB 3.0):
 * ключи, диапазоны, хранилища, вторичные индексы, курсоры, ACID-транзакции
 * с откатом и бинарная персистентность с контрольной суммой FNV-1a.
 */
#include "storage/indexed_db.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

namespace storage::idb {

namespace {

constexpr uint8_t kIdbMagic[8] = {'F', 'F', 'C', 'P', 'I', 'D', 'B', 1};

uint64_t Fnv1a64(const uint8_t* data, size_t len) noexcept {
  uint64_t h = 14695981039346656037ULL;
  for (size_t i = 0; i < len; ++i) {
    h ^= data[i];
    h *= 1099511628211ULL;
  }
  return h;
}

void WriteU8(std::vector<uint8_t>& out, uint8_t v) { out.push_back(v); }
void WriteU32(std::vector<uint8_t>& out, uint32_t v) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
}
void WriteU64(std::vector<uint8_t>& out, uint64_t v) {
  for (int i = 0; i < 8; ++i) out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
}
void WriteDouble(std::vector<uint8_t>& out, double v) {
  uint64_t bits = 0;
  std::memcpy(&bits, &v, sizeof(bits));
  WriteU64(out, bits);
}
void WriteString(std::vector<uint8_t>& out, std::string_view s) {
  WriteU32(out, static_cast<uint32_t>(s.size()));
  out.insert(out.end(), s.begin(), s.end());
}

bool ReadU8(const std::vector<uint8_t>& in, size_t& pos, uint8_t& out) {
  if (pos + 1 > in.size()) return false;
  out = in[pos++];
  return true;
}
bool ReadU32(const std::vector<uint8_t>& in, size_t& pos, uint32_t& out) {
  if (pos + 4 > in.size()) return false;
  out = 0;
  for (int i = 0; i < 4; ++i) out |= static_cast<uint32_t>(in[pos++]) << (i * 8);
  return true;
}
bool ReadU64(const std::vector<uint8_t>& in, size_t& pos, uint64_t& out) {
  if (pos + 8 > in.size()) return false;
  out = 0;
  for (int i = 0; i < 8; ++i) out |= static_cast<uint64_t>(in[pos++]) << (i * 8);
  return true;
}
bool ReadDouble(const std::vector<uint8_t>& in, size_t& pos, double& out) {
  uint64_t bits = 0;
  if (!ReadU64(in, pos, bits)) return false;
  std::memcpy(&out, &bits, sizeof(out));
  return true;
}
bool ReadString(const std::vector<uint8_t>& in, size_t& pos, std::string& out) {
  uint32_t len = 0;
  if (!ReadU32(in, pos, len) || pos + len > in.size()) return false;
  out.assign(reinterpret_cast<const char*>(in.data() + pos), len);
  pos += len;
  return true;
}

void SerializeKey(std::vector<uint8_t>& out, const IdbKey& k) {
  WriteU8(out, static_cast<uint8_t>(k.type));
  switch (k.type) {
    case KeyType::Number:
    case KeyType::Date:
      WriteDouble(out, k.numVal);
      break;
    case KeyType::String:
      WriteString(out, k.strVal);
      break;
    case KeyType::Binary:
      WriteU32(out, static_cast<uint32_t>(k.binVal.size()));
      out.insert(out.end(), k.binVal.begin(), k.binVal.end());
      break;
    case KeyType::Array:
      WriteU32(out, static_cast<uint32_t>(k.arrayVal.size()));
      for (const auto& elem : k.arrayVal) SerializeKey(out, elem);
      break;
  }
}

bool DeserializeKey(const std::vector<uint8_t>& in, size_t& pos, IdbKey& out) {
  uint8_t t = 0;
  if (!ReadU8(in, pos, t) || t > static_cast<uint8_t>(KeyType::Array)) return false;
  out = IdbKey{};
  out.type = static_cast<KeyType>(t);
  switch (out.type) {
    case KeyType::Number:
    case KeyType::Date:
      return ReadDouble(in, pos, out.numVal);
    case KeyType::String:
      return ReadString(in, pos, out.strVal);
    case KeyType::Binary: {
      uint32_t len = 0;
      if (!ReadU32(in, pos, len) || pos + len > in.size()) return false;
      out.binVal.assign(in.begin() + static_cast<ptrdiff_t>(pos),
                        in.begin() + static_cast<ptrdiff_t>(pos + len));
      pos += len;
      return true;
    }
    case KeyType::Array: {
      uint32_t cnt = 0;
      if (!ReadU32(in, pos, cnt) || cnt > 10000) return false;
      out.arrayVal.resize(cnt);
      for (uint32_t i = 0; i < cnt; ++i) {
        if (!DeserializeKey(in, pos, out.arrayVal[i])) return false;
      }
      return true;
    }
  }
  return false;
}

// Извлечение значения свойства (в том числе вложенного "user.email") из JSON-объекта.
std::optional<IdbKey> ExtractJsonField(std::string_view json,
                                       std::string_view fieldName) {
  // Находим "fieldName" : <value> на верхнем уровне переданного JSON-объекта
  size_t i = 0;
  auto skipWs = [&]() {
    while (i < json.size() && std::isspace(static_cast<unsigned char>(json[i]))) ++i;
  };
  skipWs();
  if (i >= json.size() || json[i] != '{') return std::nullopt;
  ++i;

  auto parseJsonString = [&]() -> std::optional<std::string> {
    skipWs();
    if (i >= json.size() || json[i] != '"') return std::nullopt;
    ++i;
    std::string out;
    while (i < json.size()) {
      char c = json[i++];
      if (c == '"') return out;
      if (c == '\\' && i < json.size()) {
        char esc = json[i++];
        if (esc == 'n') out.push_back('\n');
        else if (esc == 't') out.push_back('\t');
        else if (esc == 'r') out.push_back('\r');
        else out.push_back(esc);
      } else {
        out.push_back(c);
      }
    }
    return std::nullopt;
  };

  auto skipJsonValue = [&]() -> std::string_view {
    skipWs();
    size_t start = i;
    if (i >= json.size()) return "";
    if (json[i] == '"') {
      (void)parseJsonString();
      return json.substr(start, i - start);
    }
    if (json[i] == '{' || json[i] == '[') {
      int depth = 0;
      bool inStr = false;
      while (i < json.size()) {
        char c = json[i++];
        if (inStr) {
          if (c == '\\' && i < json.size()) ++i;
          else if (c == '"') inStr = false;
        } else {
          if (c == '"') inStr = true;
          else if (c == '{' || c == '[') ++depth;
          else if (c == '}' || c == ']') {
            --depth;
            if (depth == 0) break;
          }
        }
      }
      return json.substr(start, i - start);
    }
    while (i < json.size() && json[i] != ',' && json[i] != '}' &&
           !std::isspace(static_cast<unsigned char>(json[i]))) {
      ++i;
    }
    return json.substr(start, i - start);
  };

  auto dot = fieldName.find('.');
  std::string_view curKey = (dot == std::string_view::npos) ? fieldName : fieldName.substr(0, dot);
  std::string_view restKey = (dot == std::string_view::npos) ? "" : fieldName.substr(dot + 1);

  while (i < json.size()) {
    skipWs();
    if (i >= json.size() || json[i] == '}') break;
    if (json[i] == ',') { ++i; continue; }
    auto k = parseJsonString();
    if (!k) break;
    skipWs();
    if (i >= json.size() || json[i] != ':') break;
    ++i;
    std::string_view rawVal = skipJsonValue();
    if (*k == curKey) {
      if (!restKey.empty()) {
        return ExtractJsonField(rawVal, restKey);
      }
      if (rawVal.empty()) return std::nullopt;
      if (rawVal.front() == '"' && rawVal.size() >= 2 && rawVal.back() == '"') {
        std::string unescaped;
        for (size_t p = 1; p + 1 < rawVal.size(); ++p) {
          if (rawVal[p] == '\\' && p + 2 < rawVal.size()) {
            unescaped.push_back(rawVal[++p]);
          } else {
            unescaped.push_back(rawVal[p]);
          }
        }
        return IdbKey::String(std::move(unescaped));
      }
      if (std::isdigit(static_cast<unsigned char>(rawVal.front())) ||
          rawVal.front() == '-') {
        char* endPtr = nullptr;
        std::string numStr(rawVal);
        double d = std::strtod(numStr.c_str(), &endPtr);
        if (endPtr && endPtr != numStr.c_str() && !std::isnan(d)) {
          return IdbKey::Number(d);
        }
      }
      return std::nullopt;
    }
  }
  return std::nullopt;
}

}  // namespace

//-----------------------------------------------------------------------------
// IdbKey & KeyRange
//-----------------------------------------------------------------------------

IdbKey IdbKey::Number(double v) {
  IdbKey k;
  k.type = KeyType::Number;
  k.numVal = v;
  return k;
}

IdbKey IdbKey::Date(double epochMs) {
  IdbKey k;
  k.type = KeyType::Date;
  k.numVal = epochMs;
  return k;
}

IdbKey IdbKey::String(std::string s) {
  IdbKey k;
  k.type = KeyType::String;
  k.strVal = std::move(s);
  return k;
}

IdbKey IdbKey::Binary(std::vector<uint8_t> b) {
  IdbKey k;
  k.type = KeyType::Binary;
  k.binVal = std::move(b);
  return k;
}

IdbKey IdbKey::Array(std::vector<IdbKey> elems) {
  IdbKey k;
  k.type = KeyType::Array;
  k.arrayVal = std::move(elems);
  return k;
}

int IdbKey::compare(const IdbKey& other) const noexcept {
  if (type != other.type) {
    return static_cast<int>(type) < static_cast<int>(other.type) ? -1 : 1;
  }
  switch (type) {
    case KeyType::Number:
    case KeyType::Date:
      if (numVal < other.numVal) return -1;
      if (numVal > other.numVal) return 1;
      return 0;
    case KeyType::String:
      if (strVal < other.strVal) return -1;
      if (strVal > other.strVal) return 1;
      return 0;
    case KeyType::Binary: {
      size_t n = std::min(binVal.size(), other.binVal.size());
      for (size_t i = 0; i < n; ++i) {
        if (binVal[i] != other.binVal[i]) return binVal[i] < other.binVal[i] ? -1 : 1;
      }
      if (binVal.size() != other.binVal.size()) {
        return binVal.size() < other.binVal.size() ? -1 : 1;
      }
      return 0;
    }
    case KeyType::Array: {
      size_t n = std::min(arrayVal.size(), other.arrayVal.size());
      for (size_t i = 0; i < n; ++i) {
        int c = arrayVal[i].compare(other.arrayVal[i]);
        if (c != 0) return c;
      }
      if (arrayVal.size() != other.arrayVal.size()) {
        return arrayVal.size() < other.arrayVal.size() ? -1 : 1;
      }
      return 0;
    }
  }
  return 0;
}

std::string IdbKey::toString() const {
  std::ostringstream oss;
  switch (type) {
    case KeyType::Number: oss << numVal; break;
    case KeyType::Date: oss << "Date(" << numVal << ")"; break;
    case KeyType::String: oss << "\"" << strVal << "\""; break;
    case KeyType::Binary: oss << "Binary(" << binVal.size() << ")"; break;
    case KeyType::Array:
      oss << "[";
      for (size_t i = 0; i < arrayVal.size(); ++i) {
        if (i > 0) oss << ",";
        oss << arrayVal[i].toString();
      }
      oss << "]";
      break;
  }
  return oss.str();
}

KeyRange KeyRange::only(IdbKey value) {
  KeyRange r;
  r.lower = value;
  r.upper = std::move(value);
  return r;
}

KeyRange KeyRange::lowerBound(IdbKey lower, bool open) {
  KeyRange r;
  r.lower = std::move(lower);
  r.lowerOpen = open;
  return r;
}

KeyRange KeyRange::upperBound(IdbKey upper, bool open) {
  KeyRange r;
  r.upper = std::move(upper);
  r.upperOpen = open;
  return r;
}

KeyRange KeyRange::bound(IdbKey lower, IdbKey upper, bool lowerOpen, bool upperOpen) {
  KeyRange r;
  r.lower = std::move(lower);
  r.upper = std::move(upper);
  r.lowerOpen = lowerOpen;
  r.upperOpen = upperOpen;
  return r;
}

bool KeyRange::includes(const IdbKey& key) const noexcept {
  if (lower) {
    int cmp = key.compare(*lower);
    if (lowerOpen ? (cmp <= 0) : (cmp < 0)) return false;
  }
  if (upper) {
    int cmp = key.compare(*upper);
    if (upperOpen ? (cmp >= 0) : (cmp > 0)) return false;
  }
  return true;
}

//-----------------------------------------------------------------------------
// IdbTransaction
//-----------------------------------------------------------------------------

IdbTransaction::IdbTransaction(IdbDatabase& db, TransactionMode mode,
                               std::vector<std::string> scopeStores)
    : mDb(db),
      mMode(mode),
      mScope(std::move(scopeStores)),
      mPrevVersion(db.mVersion) {
  // Снимок состояния для гарантии атомарного отката при abort()
  if (mMode != TransactionMode::ReadOnly) {
    mSnapshot = mDb.mStores;
  }
}

IdbTransaction::~IdbTransaction() {
  if (mActive && !mCommitted && !mAborted) {
    // По умолчанию незавершённая транзакция автоматически фиксируется,
    // если не была явно отменена через abort()
    commit();
  }
}

bool IdbTransaction::IsStoreInScope(const std::string& name) const {
  if (mMode == TransactionMode::VersionChange) return true;
  return std::find(mScope.begin(), mScope.end(), name) != mScope.end();
}

std::optional<IdbKey> IdbTransaction::ExtractKeyByPath(std::string_view json,
                                                       std::string_view keyPath) {
  if (keyPath.empty()) return std::nullopt;
  return ExtractJsonField(json, keyPath);
}

IdbStatus IdbTransaction::RebuildIndex(ObjectStoreData& store,
                                       const IndexSchema& idx) {
  std::multimap<IdbKey, IdbKey> entries;
  for (const auto& [pk, valJson] : store.records) {
    auto ik = ExtractKeyByPath(valJson, idx.keyPath);
    if (!ik) continue;
    if (idx.unique && entries.find(*ik) != entries.end()) {
      return {IdbError::ConstraintError,
              "Unique index constraint violated on index: " + idx.name};
    }
    entries.emplace(std::move(*ik), pk);
  }
  store.indexEntries[idx.name] = std::move(entries);
  return {IdbError::Ok, ""};
}

IdbStatus IdbTransaction::createObjectStore(const std::string& name,
                                            const std::string& keyPath,
                                            bool autoIncrement) {
  if (!mActive) return {IdbError::TransactionInactiveError, "Transaction inactive"};
  if (mMode != TransactionMode::VersionChange) {
    return {IdbError::ReadOnlyError, "createObjectStore requires VersionChange"};
  }
  if (mDb.mStores.find(name) != mDb.mStores.end()) {
    return {IdbError::ConstraintError, "ObjectStore already exists: " + name};
  }
  ObjectStoreData st;
  st.name = name;
  st.keyPath = keyPath;
  st.autoIncrement = autoIncrement;
  mDb.mStores.emplace(name, std::move(st));
  return {IdbError::Ok, ""};
}

IdbStatus IdbTransaction::deleteObjectStore(const std::string& name) {
  if (!mActive) return {IdbError::TransactionInactiveError, "Transaction inactive"};
  if (mMode != TransactionMode::VersionChange) {
    return {IdbError::ReadOnlyError, "deleteObjectStore requires VersionChange"};
  }
  if (mDb.mStores.erase(name) == 0) {
    return {IdbError::NotFoundError, "ObjectStore not found: " + name};
  }
  return {IdbError::Ok, ""};
}

IdbStatus IdbTransaction::createIndex(const std::string& storeName,
                                      const std::string& indexName,
                                      const std::string& keyPath,
                                      bool unique) {
  if (!mActive) return {IdbError::TransactionInactiveError, "Transaction inactive"};
  if (mMode != TransactionMode::VersionChange) {
    return {IdbError::ReadOnlyError, "createIndex requires VersionChange"};
  }
  auto it = mDb.mStores.find(storeName);
  if (it == mDb.mStores.end()) {
    return {IdbError::NotFoundError, "ObjectStore not found: " + storeName};
  }
  if (it->second.indexes.find(indexName) != it->second.indexes.end()) {
    return {IdbError::ConstraintError, "Index already exists: " + indexName};
  }
  IndexSchema idx{indexName, keyPath, unique, false};
  auto st = RebuildIndex(it->second, idx);
  if (!st.ok()) return st;
  it->second.indexes.emplace(indexName, std::move(idx));
  return {IdbError::Ok, ""};
}

IdbStatus IdbTransaction::WriteRecord(const std::string& storeName,
                                      std::string valueJson,
                                      std::optional<IdbKey> explicitKey,
                                      bool failIfExists,
                                      IdbKey* outKey) {
  if (!mActive) return {IdbError::TransactionInactiveError, "Transaction inactive"};
  if (mMode == TransactionMode::ReadOnly) {
    return {IdbError::ReadOnlyError, "Cannot write in ReadOnly transaction"};
  }
  if (!IsStoreInScope(storeName)) {
    return {IdbError::NotFoundError, "ObjectStore not in transaction scope"};
  }
  auto it = mDb.mStores.find(storeName);
  if (it == mDb.mStores.end()) {
    return {IdbError::NotFoundError, "ObjectStore not found: " + storeName};
  }

  ObjectStoreData& store = it->second;
  IdbKey key;
  if (!store.keyPath.empty()) {
    if (explicitKey.has_value()) {
      return {IdbError::DataError, "Explicit key provided for in-line keyPath store"};
    }
    auto extracted = ExtractKeyByPath(valueJson, store.keyPath);
    if (extracted) {
      key = std::move(*extracted);
      if (store.autoIncrement && key.type == KeyType::Number) {
        int64_t nextCandidate = static_cast<int64_t>(std::floor(key.numVal)) + 1;
        if (nextCandidate > store.nextAutoKey) store.nextAutoKey = nextCandidate;
      }
    } else if (store.autoIncrement) {
      key = IdbKey::Number(static_cast<double>(store.nextAutoKey++));
    } else {
      return {IdbError::DataError, "Could not evaluate keyPath and autoIncrement is false"};
    }
  } else if (explicitKey.has_value()) {
    key = std::move(*explicitKey);
    if (store.autoIncrement && key.type == KeyType::Number) {
      int64_t nextCandidate = static_cast<int64_t>(std::floor(key.numVal)) + 1;
      if (nextCandidate > store.nextAutoKey) store.nextAutoKey = nextCandidate;
    }
  } else if (store.autoIncrement) {
    key = IdbKey::Number(static_cast<double>(store.nextAutoKey++));
  } else {
    return {IdbError::DataError, "Missing key for out-of-line store"};
  }

  bool exists = (store.records.find(key) != store.records.end());
  if (failIfExists && exists) {
    return {IdbError::ConstraintError, "Key already exists in store: " + storeName};
  }

  // Сначала проверяем уникальность вторичных индексов до фиксации записи
  for (const auto& [idxName, idxSchema] : store.indexes) {
    if (!idxSchema.unique) continue;
    auto ik = ExtractKeyByPath(valueJson, idxSchema.keyPath);
    if (!ik) continue;
    auto& entries = store.indexEntries[idxName];
    auto range = entries.equal_range(*ik);
    for (auto eit = range.first; eit != range.second; ++eit) {
      if (eit->second != key) {
        return {IdbError::ConstraintError,
                "Unique index constraint violated: " + idxName};
      }
    }
  }

  // Удаляем старые индексные записи при перезаписи ключа
  if (exists) {
    for (auto& [idxName, entries] : store.indexEntries) {
      for (auto eit = entries.begin(); eit != entries.end();) {
        if (eit->second == key) eit = entries.erase(eit);
        else ++eit;
      }
    }
  }

  store.records[key] = std::move(valueJson);
  const std::string& stored = store.records[key];
  for (const auto& [idxName, idxSchema] : store.indexes) {
    if (auto ik = ExtractKeyByPath(stored, idxSchema.keyPath)) {
      store.indexEntries[idxName].emplace(std::move(*ik), key);
    }
  }

  if (outKey) *outKey = key;
  return {IdbError::Ok, ""};
}

IdbStatus IdbTransaction::put(const std::string& storeName,
                              std::string valueJson,
                              std::optional<IdbKey> explicitKey,
                              IdbKey* outKey) {
  return WriteRecord(storeName, std::move(valueJson), std::move(explicitKey),
                     /*failIfExists=*/false, outKey);
}

IdbStatus IdbTransaction::add(const std::string& storeName,
                              std::string valueJson,
                              std::optional<IdbKey> explicitKey,
                              IdbKey* outKey) {
  return WriteRecord(storeName, std::move(valueJson), std::move(explicitKey),
                     /*failIfExists=*/true, outKey);
}

std::optional<std::string> IdbTransaction::get(const std::string& storeName,
                                               const IdbKey& key) const {
  if (!mActive || !IsStoreInScope(storeName)) return std::nullopt;
  auto sit = mDb.mStores.find(storeName);
  if (sit == mDb.mStores.end()) return std::nullopt;
  auto rit = sit->second.records.find(key);
  if (rit == sit->second.records.end()) return std::nullopt;
  return rit->second;
}

std::vector<IdbRecord> IdbTransaction::getAll(
    const std::string& storeName, const std::optional<KeyRange>& range,
    size_t limit) const {
  std::vector<IdbRecord> out;
  if (!mActive || !IsStoreInScope(storeName)) return out;
  auto sit = mDb.mStores.find(storeName);
  if (sit == mDb.mStores.end()) return out;

  for (const auto& [k, v] : sit->second.records) {
    if (range && !range->includes(k)) continue;
    out.push_back({k, v});
    if (limit > 0 && out.size() >= limit) break;
  }
  return out;
}

IdbStatus IdbTransaction::remove(const std::string& storeName, const IdbKey& key) {
  if (!mActive) return {IdbError::TransactionInactiveError, "Transaction inactive"};
  if (mMode == TransactionMode::ReadOnly) {
    return {IdbError::ReadOnlyError, "Cannot delete in ReadOnly transaction"};
  }
  if (!IsStoreInScope(storeName)) {
    return {IdbError::NotFoundError, "ObjectStore not in transaction scope"};
  }
  auto sit = mDb.mStores.find(storeName);
  if (sit == mDb.mStores.end()) {
    return {IdbError::NotFoundError, "ObjectStore not found"};
  }
  sit->second.records.erase(key);
  for (auto& [_, entries] : sit->second.indexEntries) {
    for (auto eit = entries.begin(); eit != entries.end();) {
      if (eit->second == key) eit = entries.erase(eit);
      else ++eit;
    }
  }
  return {IdbError::Ok, ""};
}

IdbStatus IdbTransaction::clear(const std::string& storeName) {
  if (!mActive) return {IdbError::TransactionInactiveError, "Transaction inactive"};
  if (mMode == TransactionMode::ReadOnly) {
    return {IdbError::ReadOnlyError, "Cannot clear in ReadOnly transaction"};
  }
  if (!IsStoreInScope(storeName)) {
    return {IdbError::NotFoundError, "ObjectStore not in transaction scope"};
  }
  auto sit = mDb.mStores.find(storeName);
  if (sit == mDb.mStores.end()) {
    return {IdbError::NotFoundError, "ObjectStore not found"};
  }
  sit->second.records.clear();
  for (auto& [_, entries] : sit->second.indexEntries) entries.clear();
  return {IdbError::Ok, ""};
}

size_t IdbTransaction::count(const std::string& storeName,
                             const std::optional<KeyRange>& range) const {
  if (!mActive || !IsStoreInScope(storeName)) return 0;
  auto sit = mDb.mStores.find(storeName);
  if (sit == mDb.mStores.end()) return 0;
  if (!range) return sit->second.records.size();
  size_t cnt = 0;
  for (const auto& [k, _] : sit->second.records) {
    if (range->includes(k)) ++cnt;
  }
  return cnt;
}

std::optional<IdbRecord> IdbTransaction::indexGet(
    const std::string& storeName, const std::string& indexName,
    const IdbKey& indexKey) const {
  if (!mActive || !IsStoreInScope(storeName)) return std::nullopt;
  auto sit = mDb.mStores.find(storeName);
  if (sit == mDb.mStores.end()) return std::nullopt;
  auto iit = sit->second.indexEntries.find(indexName);
  if (iit == sit->second.indexEntries.end()) return std::nullopt;
  auto eit = iit->second.find(indexKey);
  if (eit == iit->second.end()) return std::nullopt;
  auto rit = sit->second.records.find(eit->second);
  if (rit == sit->second.records.end()) return std::nullopt;
  return IdbRecord{rit->first, rit->second};
}

std::vector<IdbRecord> IdbTransaction::indexGetAll(
    const std::string& storeName, const std::string& indexName,
    const std::optional<KeyRange>& range, CursorDirection dir) const {
  std::vector<IdbRecord> out;
  if (!mActive || !IsStoreInScope(storeName)) return out;
  auto sit = mDb.mStores.find(storeName);
  if (sit == mDb.mStores.end()) return out;
  auto iit = sit->second.indexEntries.find(indexName);
  if (iit == sit->second.indexEntries.end()) return out;

  const bool reverse = (dir == CursorDirection::Prev || dir == CursorDirection::PrevUnique);
  const bool unique = (dir == CursorDirection::NextUnique || dir == CursorDirection::PrevUnique);

  std::optional<IdbKey> lastIdxKey;
  auto emit = [&](const IdbKey& ik, const IdbKey& pk) {
    if (range && !range->includes(ik)) return;
    if (unique && lastIdxKey && *lastIdxKey == ik) return;
    lastIdxKey = ik;
    auto rit = sit->second.records.find(pk);
    if (rit != sit->second.records.end()) {
      out.push_back({rit->first, rit->second});
    }
  };

  if (!reverse) {
    for (const auto& [ik, pk] : iit->second) emit(ik, pk);
  } else {
    for (auto it = iit->second.rbegin(); it != iit->second.rend(); ++it) {
      emit(it->first, it->second);
    }
  }
  return out;
}

void IdbTransaction::openCursor(
    const std::string& storeName, const std::optional<KeyRange>& range,
    CursorDirection direction,
    const std::function<bool(const IdbRecord&)>& visitor) const {
  if (!mActive || !IsStoreInScope(storeName) || !visitor) return;
  auto sit = mDb.mStores.find(storeName);
  if (sit == mDb.mStores.end()) return;
  bool reverse = (direction == CursorDirection::Prev ||
                  direction == CursorDirection::PrevUnique);
  if (!reverse) {
    for (const auto& [k, v] : sit->second.records) {
      if (range && !range->includes(k)) continue;
      if (!visitor({k, v})) break;
    }
  } else {
    for (auto it = sit->second.records.rbegin(); it != sit->second.records.rend(); ++it) {
      if (range && !range->includes(it->first)) continue;
      if (!visitor({it->first, it->second})) break;
    }
  }
}

IdbStatus IdbTransaction::commit() {
  if (!mActive) return {IdbError::TransactionInactiveError, "Transaction already finished"};
  mActive = false;
  mCommitted = true;
  mSnapshot.clear();
  return {IdbError::Ok, ""};
}

void IdbTransaction::abort() {
  if (!mActive) return;
  if (mMode != TransactionMode::ReadOnly) {
    mDb.mStores = std::move(mSnapshot);
    mDb.mVersion = mPrevVersion;
  }
  mActive = false;
  mAborted = true;
}

//-----------------------------------------------------------------------------
// IdbDatabase (с бинарной персистентностью и проверкой целостности FNV-1a)
//-----------------------------------------------------------------------------

IdbDatabase::IdbDatabase(std::string origin, std::string name, uint64_t version)
    : mOrigin(std::move(origin)), mName(std::move(name)), mVersion(version) {}

std::vector<std::string> IdbDatabase::objectStoreNames() const {
  std::vector<std::string> out;
  out.reserve(mStores.size());
  for (const auto& [k, _] : mStores) out.push_back(k);
  return out;
}

bool IdbDatabase::hasObjectStore(const std::string& name) const {
  return mStores.find(name) != mStores.end();
}

size_t IdbDatabase::estimatedBytes() const noexcept {
  size_t total = mOrigin.size() + mName.size();
  for (const auto& [_, st] : mStores) {
    total += st.name.size() + st.keyPath.size() + 64;
    for (const auto& [k, v] : st.records) {
      total += v.size() + k.strVal.size() + k.binVal.size() + 32;
    }
  }
  return total;
}

std::unique_ptr<IdbTransaction> IdbDatabase::transaction(
    std::vector<std::string> storeNames, TransactionMode mode) {
  return std::make_unique<IdbTransaction>(*this, mode, std::move(storeNames));
}

std::vector<uint8_t> IdbDatabase::serializeBinary() const {
  std::vector<uint8_t> out;
  out.insert(out.end(), std::begin(kIdbMagic), std::end(kIdbMagic));
  WriteString(out, mOrigin);
  WriteString(out, mName);
  WriteU64(out, mVersion);
  WriteU32(out, static_cast<uint32_t>(mStores.size()));

  for (const auto& [_, st] : mStores) {
    WriteString(out, st.name);
    WriteString(out, st.keyPath);
    WriteU8(out, st.autoIncrement ? 1 : 0);
    WriteU64(out, static_cast<uint64_t>(st.nextAutoKey));

    WriteU32(out, static_cast<uint32_t>(st.indexes.size()));
    for (const auto& [__, idx] : st.indexes) {
      WriteString(out, idx.name);
      WriteString(out, idx.keyPath);
      WriteU8(out, idx.unique ? 1 : 0);
    }

    WriteU32(out, static_cast<uint32_t>(st.records.size()));
    for (const auto& [k, v] : st.records) {
      SerializeKey(out, k);
      WriteString(out, v);
    }
  }

  uint64_t checksum = Fnv1a64(out.data(), out.size());
  WriteU64(out, checksum);
  return out;
}

std::optional<IdbDatabase> IdbDatabase::deserializeBinary(
    const std::vector<uint8_t>& buf) {
  if (buf.size() < sizeof(kIdbMagic) + 8) return std::nullopt;
  if (std::memcmp(buf.data(), kIdbMagic, sizeof(kIdbMagic)) != 0) return std::nullopt;

  // Проверяем контрольную сумму FNV-1a (последние 8 байт)
  size_t payloadLen = buf.size() - 8;
  size_t chkPos = payloadLen;
  uint64_t storedChk = 0;
  if (!ReadU64(buf, chkPos, storedChk)) return std::nullopt;
  if (Fnv1a64(buf.data(), payloadLen) != storedChk) return std::nullopt;

  size_t pos = sizeof(kIdbMagic);
  std::string origin, name;
  uint64_t version = 0;
  uint32_t storeCnt = 0;
  if (!ReadString(buf, pos, origin) || !ReadString(buf, pos, name) ||
      !ReadU64(buf, pos, version) || !ReadU32(buf, pos, storeCnt)) {
    return std::nullopt;
  }

  IdbDatabase db(std::move(origin), std::move(name), version);
  for (uint32_t s = 0; s < storeCnt; ++s) {
    ObjectStoreData st;
    uint8_t autoInc = 0;
    uint64_t nextAuto = 1;
    if (!ReadString(buf, pos, st.name) || !ReadString(buf, pos, st.keyPath) ||
        !ReadU8(buf, pos, autoInc) || !ReadU64(buf, pos, nextAuto)) {
      return std::nullopt;
    }
    st.autoIncrement = (autoInc != 0);
    st.nextAutoKey = static_cast<int64_t>(nextAuto);

    uint32_t idxCnt = 0;
    if (!ReadU32(buf, pos, idxCnt)) return std::nullopt;
    for (uint32_t j = 0; j < idxCnt; ++j) {
      IndexSchema idx;
      uint8_t uniq = 0;
      if (!ReadString(buf, pos, idx.name) || !ReadString(buf, pos, idx.keyPath) ||
          !ReadU8(buf, pos, uniq)) {
        return std::nullopt;
      }
      idx.unique = (uniq != 0);
      st.indexes.emplace(idx.name, std::move(idx));
    }

    uint32_t recCnt = 0;
    if (!ReadU32(buf, pos, recCnt)) return std::nullopt;
    for (uint32_t r = 0; r < recCnt; ++r) {
      IdbKey k;
      std::string val;
      if (!DeserializeKey(buf, pos, k) || !ReadString(buf, pos, val)) {
        return std::nullopt;
      }
      st.records.emplace(std::move(k), std::move(val));
    }

    // Перестраиваем все вторичные индексы из записей
    for (const auto& [_, idx] : st.indexes) {
      auto rSt = IdbTransaction::RebuildIndex(st, idx);
      if (!rSt.ok()) return std::nullopt;
    }
    db.mStores.emplace(st.name, std::move(st));
  }
  return db;
}

bool IdbDatabase::saveToFile(const std::string& path) const {
  auto bytes = serializeBinary();
  std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
  if (!ofs) return false;
  ofs.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  return ofs.good();
}

std::optional<IdbDatabase> IdbDatabase::loadFromFile(const std::string& path) {
  std::ifstream ifs(path, std::ios::binary);
  if (!ifs) return std::nullopt;
  std::vector<uint8_t> buf((std::istreambuf_iterator<char>(ifs)),
                           std::istreambuf_iterator<char>());
  return deserializeBinary(buf);
}

//-----------------------------------------------------------------------------
// IdbFactory
//-----------------------------------------------------------------------------

IdbFactory::OpenResult IdbFactory::open(const std::string& origin,
                                        const std::string& dbName,
                                        uint64_t version,
                                        UpgradeCallback onUpgradeNeeded) {
  if (version == 0) {
    return {{IdbError::VersionError, "Version must be >= 1"}, nullptr};
  }
  std::string key = origin + "|" + dbName;
  auto it = mDatabases.find(key);
  bool isNew = (it == mDatabases.end());
  uint64_t oldVersion = isNew ? 0 : it->second->mVersion;

  if (!isNew && version < oldVersion) {
    return {{IdbError::VersionError, "Requested version is lower than existing version"},
            nullptr};
  }

  std::shared_ptr<IdbDatabase> db =
      isNew ? std::make_shared<IdbDatabase>(origin, dbName, 0) : it->second;

  if (version > oldVersion) {
    db->mVersion = version;
    IdbTransaction tx(*db, TransactionMode::VersionChange, {});
    if (onUpgradeNeeded) {
      onUpgradeNeeded(tx, oldVersion, version);
    }
    if (tx.aborted()) {
      return {{IdbError::ConstraintError, "Upgrade transaction aborted"}, nullptr};
    }
    if (tx.active()) {
      auto st = tx.commit();
      if (!st.ok()) return {st, nullptr};
    }
    mDatabases[key] = db;
  }

  return {{IdbError::Ok, ""}, db};
}

bool IdbFactory::deleteDatabase(const std::string& origin,
                                const std::string& dbName) {
  return mDatabases.erase(origin + "|" + dbName) > 0;
}

std::vector<std::string> IdbFactory::listDatabases(const std::string& origin) const {
  std::vector<std::string> names;
  std::string prefix = origin + "|";
  for (const auto& [k, db] : mDatabases) {
    if (k.rfind(prefix, 0) == 0) names.push_back(db->name());
  }
  return names;
}

}  // namespace storage::idb
