/* MPL 2.0 - chrome/sync_engine
 *
 * Реализация Firefox Sync 1.5 E2EE (архитектурный перевод
 * services/sync/modules/ из Mozilla Firefox):
 *   - Вывод ключей шифрования и аутентификации из Sync Key / учётных данных FxA
 *     (PBKDF2-HMAC-SHA256 + HKDF-SHA256 RFC 5869)
 *   - Сквозное шифрование каждой записи коллекций bookmarks / history / passwords / prefs
 *     с помощью AES-256-GCM + уникальный 12-байтный CSPRNG IV + AAD ("collection:id")
 *   - Сервер зашифрованного хранилища SyncStorageServer (zero-knowledge: сервер хранит
 *     только шифротексты EncryptedSyncEnvelope, не имеет доступа к ключам)
 *   - Двусторонний 3-way merge с поддержкой last-write-wins и tombstones (deleted=true),
 *     а также синхронизация по HTTP/JSON поверх Necko HttpClient / LocalHttpServer!
 */
#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "chrome/chrome.hpp"

namespace chrome::sync {

struct SyncKeyBundle {
  std::vector<uint8_t> encryptionKey;  // 32 байта (AES-256-GCM)
  std::vector<uint8_t> hmacKey;        // 32 байта (доп. ключ аутентификации)

  bool valid() const noexcept {
    return encryptionKey.size() == 32 && hmacKey.size() == 32;
  }

  // Вывод ключей E2EE из 32-байтного мастер-ключа Sync (HKDF-SHA256).
  static std::optional<SyncKeyBundle> deriveFromMasterKey(
      const std::vector<uint8_t>& masterKey);

  // Вывод ключей E2EE из учётной записи FxA (email + пароль через PBKDF2 + HKDF).
  static std::optional<SyncKeyBundle> deriveFromCredentials(
      std::string_view email, std::string_view password,
      uint32_t pbkdf2Iterations = 20000);
};

// Расшифрованная запись синхронизации.
struct SyncRecord {
  std::string id;
  std::string collection;  // "bookmarks" | "history" | "passwords" | "prefs"
  int64_t modifiedSec{0};
  bool deleted{false};
  std::string payloadJson;
};

// Зашифрованный конверт для передачи и хранения на сервере (zero-knowledge).
struct EncryptedSyncEnvelope {
  std::string id;
  std::string collection;
  int64_t modifiedSec{0};
  std::string ivB64;
  std::string ciphertextB64;
  std::string tagB64;
};

// Шифрование и расшифровка записи SyncRecord (AES-256-GCM + AAD = collection + ":" + id).
std::optional<EncryptedSyncEnvelope> EncryptSyncRecord(
    const SyncKeyBundle& keys, const SyncRecord& rec);

std::optional<SyncRecord> DecryptSyncRecord(
    const SyncKeyBundle& keys, const EncryptedSyncEnvelope& env);

// Сериализация / десериализация списка конвертов в JSON (для HTTP Sync Storage API).
std::string SerializeEnvelopesJson(const std::vector<EncryptedSyncEnvelope>& envs);
std::vector<EncryptedSyncEnvelope> ParseEnvelopesJson(std::string_view json);

//-----------------------------------------------------------------------------
// Zero-Knowledge Sync Storage Server (in-memory + HTTP маршруты)
//-----------------------------------------------------------------------------

class SyncStorageServer {
 public:
  // Загрузить зашифрованный конверт (сохраняется, если modifiedSec >= существующего).
  bool putEnvelope(const EncryptedSyncEnvelope& env);

  // Получить все зашифрованные конверты коллекции (опционально новее sinceSec).
  std::vector<EncryptedSyncEnvelope> getCollection(std::string_view collection,
                                                   int64_t sinceSec = 0) const;

  size_t totalEnvelopeCount() const;
  std::string dumpAllRawCiphertext() const;

  // Регистрация HTTP-маршрутов /1.5/storage/<collection> на LocalHttpServer.
  void attachToHttpServer(network::http::LocalHttpServer& server);

 private:
  mutable std::mutex mMutex;
  // collection -> (recordId -> EncryptedSyncEnvelope)
  std::unordered_map<std::string, std::unordered_map<std::string, EncryptedSyncEnvelope>>
      mStore;
};

//-----------------------------------------------------------------------------
// SyncEngine — клиентский движок синхронизации браузера
//-----------------------------------------------------------------------------

struct SyncReport {
  bool ok{false};
  std::string error;
  size_t uploaded{0};
  size_t downloaded{0};
  size_t appliedBookmarks{0};
  size_t appliedHistory{0};
  size_t appliedPasswords{0};
  size_t appliedPrefs{0};
  size_t conflictsResolved{0};
  size_t decryptionFailures{0};
};

class SyncEngine {
 public:
  explicit SyncEngine(SyncKeyBundle keys) : mKeys(std::move(keys)) {}

  // Пометить запись как удалённую (tombstone) для распространения на другие устройства.
  void recordTombstone(std::string collection, std::string id, int64_t nowSec);

  // Прямая двусторонняя синхронизация BrowserEngine с SyncStorageServer.
  SyncReport syncWithServer(BrowserEngine& engine, SyncStorageServer& server,
                            int64_t nowSec);

  // Сетевая двусторонняя синхронизация по HTTP/1.1 через Necko HttpClient.
  SyncReport syncOverHttp(BrowserEngine& engine,
                          const network::http::HttpClient& httpClient,
                          std::string_view serverBaseUrl, int64_t nowSec);

 private:
  std::vector<SyncRecord> CollectLocalRecords(const BrowserEngine& engine,
                                              int64_t nowSec) const;
  void ApplyRemoteRecord(BrowserEngine& engine, const SyncRecord& rec,
                         SyncReport& report);

  SyncKeyBundle mKeys;
  std::vector<SyncRecord> mTombstones;
  std::unordered_map<std::string, int64_t> mLocalTimestamps;
};

}  // namespace chrome::sync
