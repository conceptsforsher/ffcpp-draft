/* MPL 2.0 - chrome/sync_engine
 *
 * Реализация E2EE Firefox Sync 1.5 (PBKDF2 + HKDF-SHA256 + AES-256-GCM + 3-way merge).
 */
#include "chrome/sync_engine.hpp"

#include <sstream>

#include "js/vm.hpp"
#include "security/webcrypto.hpp"

namespace chrome::sync {

namespace {

std::string EscapeJson(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    if (c == '"') out += "\\\"";
    else if (c == '\\') out += "\\\\";
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else if (c == '\t') out += "\\t";
    else if (c >= 0x20) out.push_back(static_cast<char>(c));
  }
  return out;
}

std::string StableRecordId(std::string_view prefix, std::string_view key) {
  auto h = security::crypto::Digest(security::crypto::HashAlgorithm::Sha256,
                                    std::string(prefix) + ":" + std::string(key));
  return std::string(prefix) + "_" + security::crypto::HexEncode(h.data(), 8);
}

std::string GetJsonStr(js::Runtime& rt, js::JsObject* obj, const std::string& k) {
  if (!obj) return "";
  js::Value v = obj->get(k, &rt, obj);
  return v.isString() ? v.toString() : "";
}

int64_t GetJsonInt64(js::Runtime& rt, js::JsObject* obj, const std::string& k) {
  if (!obj) return 0;
  js::Value v = obj->get(k, &rt, obj);
  return v.isNumber() ? static_cast<int64_t>(v.toNumber()) : 0;
}

bool GetJsonBool(js::Runtime& rt, js::JsObject* obj, const std::string& k) {
  if (!obj) return false;
  return obj->get(k, &rt, obj).toBoolean();
}

}  // namespace

//-----------------------------------------------------------------------------
// SyncKeyBundle (HKDF-SHA256 + PBKDF2-HMAC-SHA256)
//-----------------------------------------------------------------------------

std::optional<SyncKeyBundle> SyncKeyBundle::deriveFromMasterKey(
    const std::vector<uint8_t>& masterKey) {
  if (masterKey.size() < 16) return std::nullopt;
  const std::string infoStr = "identity.mozilla.com/picl/v1/oldsync";
  std::vector<uint8_t> info(infoStr.begin(), infoStr.end());
  std::vector<uint8_t> salt;  // RFC 5869: пустая соль -> нули длины хеша
  auto derived = security::crypto::DeriveHkdf(
      security::crypto::HashAlgorithm::Sha256, masterKey, salt, info, 64);
  if (!derived || derived->size() != 64) return std::nullopt;
  SyncKeyBundle bundle;
  bundle.encryptionKey.assign(derived->begin(), derived->begin() + 32);
  bundle.hmacKey.assign(derived->begin() + 32, derived->end());
  return bundle;
}

std::optional<SyncKeyBundle> SyncKeyBundle::deriveFromCredentials(
    std::string_view email, std::string_view password,
    uint32_t pbkdf2Iterations) {
  if (email.empty() || password.empty()) return std::nullopt;
  std::string saltStr = "identity.mozilla.com/picl/v1/quickStretch:" + std::string(email);
  std::vector<uint8_t> salt(saltStr.begin(), saltStr.end());
  auto master = security::crypto::DerivePbkdf2(
      security::crypto::HashAlgorithm::Sha256, password, salt, pbkdf2Iterations, 32);
  if (!master) return std::nullopt;
  return deriveFromMasterKey(*master);
}

//-----------------------------------------------------------------------------
// AES-256-GCM шифрование и расшифровка записей
//-----------------------------------------------------------------------------

std::optional<EncryptedSyncEnvelope> EncryptSyncRecord(
    const SyncKeyBundle& keys, const SyncRecord& rec) {
  if (!keys.valid() || rec.id.empty() || rec.collection.empty()) {
    return std::nullopt;
  }
  std::ostringstream plain;
  plain << "{\"id\":\"" << EscapeJson(rec.id)
        << "\",\"collection\":\"" << EscapeJson(rec.collection)
        << "\",\"modified\":" << rec.modifiedSec
        << ",\"deleted\":" << (rec.deleted ? "true" : "false")
        << ",\"payload\":" << (rec.payloadJson.empty() ? "{}" : rec.payloadJson) << "}";
  std::string plainStr = plain.str();
  std::vector<uint8_t> plainBytes(plainStr.begin(), plainStr.end());
  std::vector<uint8_t> iv = security::crypto::RandomBytes(12);
  std::string aadStr = rec.collection + ":" + rec.id;
  std::vector<uint8_t> aad(aadStr.begin(), aadStr.end());

  auto enc = security::crypto::AesGcmEncrypt(keys.encryptionKey, iv, plainBytes, aad, 16);
  if (!enc) return std::nullopt;

  EncryptedSyncEnvelope env;
  env.id = rec.id;
  env.collection = rec.collection;
  env.modifiedSec = rec.modifiedSec;
  env.ivB64 = security::crypto::Base64Encode(iv);
  env.ciphertextB64 = security::crypto::Base64Encode(enc->ciphertext);
  env.tagB64 = security::crypto::Base64Encode(enc->tag);
  return env;
}

std::optional<SyncRecord> DecryptSyncRecord(
    const SyncKeyBundle& keys, const EncryptedSyncEnvelope& env) {
  if (!keys.valid() || env.id.empty() || env.collection.empty()) {
    return std::nullopt;
  }
  auto iv = security::crypto::Base64Decode(env.ivB64);
  auto ct = security::crypto::Base64Decode(env.ciphertextB64);
  auto tag = security::crypto::Base64Decode(env.tagB64);
  if (!iv || !ct || !tag || iv->size() != 12 || tag->size() != 16) {
    return std::nullopt;
  }
  std::string aadStr = env.collection + ":" + env.id;
  std::vector<uint8_t> aad(aadStr.begin(), aadStr.end());
  auto plain = security::crypto::AesGcmDecrypt(keys.encryptionKey, *iv, *ct, *tag, aad);
  if (!plain) return std::nullopt;

  std::string jsonStr(reinterpret_cast<const char*>(plain->data()), plain->size());
  js::Runtime rt;
  js::Value parsed;
  try {
    parsed = js::JsonParse(rt, jsonStr);
  } catch (const js::JsException&) {
    return std::nullopt;
  }
  if (!parsed.isObject() || !parsed.objVal) return std::nullopt;

  SyncRecord rec;
  rec.id = GetJsonStr(rt, parsed.objVal, "id");
  rec.collection = GetJsonStr(rt, parsed.objVal, "collection");
  rec.modifiedSec = GetJsonInt64(rt, parsed.objVal, "modified");
  rec.deleted = GetJsonBool(rt, parsed.objVal, "deleted");
  js::Value payVal = parsed.objVal->get("payload", &rt, parsed.objVal);
  rec.payloadJson = js::JsonStringify(rt, payVal);
  if (rec.id != env.id || rec.collection != env.collection) return std::nullopt;
  return rec;
}

std::string SerializeEnvelopesJson(const std::vector<EncryptedSyncEnvelope>& envs) {
  std::ostringstream oss;
  oss << "[";
  for (size_t i = 0; i < envs.size(); ++i) {
    if (i > 0) oss << ",";
    const auto& e = envs[i];
    oss << "{\"id\":\"" << EscapeJson(e.id)
        << "\",\"collection\":\"" << EscapeJson(e.collection)
        << "\",\"modified\":" << e.modifiedSec
        << ",\"iv\":\"" << EscapeJson(e.ivB64)
        << "\",\"ct\":\"" << EscapeJson(e.ciphertextB64)
        << "\",\"tag\":\"" << EscapeJson(e.tagB64) << "\"}";
  }
  oss << "]";
  return oss.str();
}

std::vector<EncryptedSyncEnvelope> ParseEnvelopesJson(std::string_view json) {
  std::vector<EncryptedSyncEnvelope> out;
  js::Runtime rt;
  js::Value parsed;
  try {
    parsed = js::JsonParse(rt, json);
  } catch (const js::JsException&) {
    return out;
  }
  if (!parsed.isObject() || !parsed.objVal || parsed.objVal->kind() != js::ObjectKind::Array) {
    return out;
  }
  for (const auto& item : parsed.objVal->elements) {
    if (!item.isObject() || !item.objVal) continue;
    EncryptedSyncEnvelope e;
    e.id = GetJsonStr(rt, item.objVal, "id");
    e.collection = GetJsonStr(rt, item.objVal, "collection");
    e.modifiedSec = GetJsonInt64(rt, item.objVal, "modified");
    e.ivB64 = GetJsonStr(rt, item.objVal, "iv");
    e.ciphertextB64 = GetJsonStr(rt, item.objVal, "ct");
    e.tagB64 = GetJsonStr(rt, item.objVal, "tag");
    if (!e.id.empty() && !e.collection.empty()) out.push_back(std::move(e));
  }
  return out;
}

//-----------------------------------------------------------------------------
// SyncStorageServer (zero-knowledge storage + HTTP API)
//-----------------------------------------------------------------------------

bool SyncStorageServer::putEnvelope(const EncryptedSyncEnvelope& env) {
  if (env.id.empty() || env.collection.empty()) return false;
  std::lock_guard<std::mutex> lk(mMutex);
  auto& col = mStore[env.collection];
  auto it = col.find(env.id);
  if (it != col.end() && it->second.modifiedSec > env.modifiedSec) {
    return false;  // Более новая версия уже на сервере
  }
  col[env.id] = env;
  return true;
}

std::vector<EncryptedSyncEnvelope> SyncStorageServer::getCollection(
    std::string_view collection, int64_t sinceSec) const {
  std::lock_guard<std::mutex> lk(mMutex);
  std::vector<EncryptedSyncEnvelope> out;
  auto it = mStore.find(std::string(collection));
  if (it == mStore.end()) return out;
  for (const auto& [_, env] : it->second) {
    if (env.modifiedSec >= sinceSec) out.push_back(env);
  }
  return out;
}

size_t SyncStorageServer::totalEnvelopeCount() const {
  std::lock_guard<std::mutex> lk(mMutex);
  size_t total = 0;
  for (const auto& [_, m] : mStore) total += m.size();
  return total;
}

std::string SyncStorageServer::dumpAllRawCiphertext() const {
  std::lock_guard<std::mutex> lk(mMutex);
  std::string out;
  for (const auto& [_, m] : mStore) {
    for (const auto& [__, env] : m) {
      out += env.ciphertextB64;
      out.push_back('\n');
    }
  }
  return out;
}

void SyncStorageServer::attachToHttpServer(network::http::LocalHttpServer& server) {
  static constexpr const char* kCols[] = {"bookmarks", "history", "passwords", "prefs"};
  for (const char* col : kCols) {
    std::string colName(col);
    std::string path = "/1.5/storage/" + colName;
    server.RegisterRoute("GET", path, [this, colName](const network::http::HttpServerRequest&) {
      network::http::HttpServerResponse resp;
      resp.statusCode = 200;
      resp.body = SerializeEnvelopesJson(getCollection(colName, 0));
      (void)resp.headers.SetHeader("Content-Type", "application/json", false,
                                   network::http::HttpHeaderArray::HeaderVariety::eVarietyResponse);
      return resp;
    });
    server.RegisterRoute("POST", path, [this](const network::http::HttpServerRequest& req) {
      auto envs = ParseEnvelopesJson(req.body);
      size_t stored = 0;
      for (const auto& e : envs) {
        if (putEnvelope(e)) ++stored;
      }
      network::http::HttpServerResponse resp;
      resp.statusCode = 200;
      resp.body = "{\"stored\":" + std::to_string(stored) + "}";
      (void)resp.headers.SetHeader("Content-Type", "application/json", false,
                                   network::http::HttpHeaderArray::HeaderVariety::eVarietyResponse);
      return resp;
    });
  }
}

//-----------------------------------------------------------------------------
// SyncEngine (сбор, E2EE-обмен и 3-way merge)
//-----------------------------------------------------------------------------

void SyncEngine::recordTombstone(std::string collection, std::string id,
                                 int64_t nowSec) {
  mLocalTimestamps[collection + ":" + id] = nowSec;
  mTombstones.push_back({std::move(id), std::move(collection), nowSec, true, "{}"});
}

std::vector<SyncRecord> SyncEngine::CollectLocalRecords(
    const BrowserEngine& engine, int64_t nowSec) const {
  std::vector<SyncRecord> out;
  auto tsFor = [&](const std::string& col, const std::string& id, int64_t fallback) {
    auto it = mLocalTimestamps.find(col + ":" + id);
    return it != mLocalTimestamps.end() ? it->second : (fallback > 0 ? fallback : nowSec);
  };

  // 1. Закладки (PlacesDatabase)
  for (const auto& bm : engine.places().allBookmarks()) {
    std::string id = StableRecordId("bm", bm.url);
    std::ostringstream p;
    p << "{\"title\":\"" << EscapeJson(bm.title)
      << "\",\"url\":\"" << EscapeJson(bm.url)
      << "\",\"folder\":\"" << EscapeJson(bm.folder) << "\"}";
    auto it = mLocalTimestamps.find("bookmarks:" + id);
    int64_t ts = (it != mLocalTimestamps.end()) ? it->second : nowSec;
    out.push_back({id, "bookmarks", ts, false, p.str()});
  }

  // 2. История визитов (PlacesDatabase)
  for (const auto& [url, h] : engine.places().history()) {
    std::string id = StableRecordId("hist", url);
    std::ostringstream p;
    p << "{\"url\":\"" << EscapeJson(h.url)
      << "\",\"title\":\"" << EscapeJson(h.title)
      << "\",\"visits\":" << h.visitCount
      << ",\"lastVisit\":" << h.lastVisitSec << "}";
    out.push_back({id, "history", tsFor("history", id, h.lastVisitSec), false, p.str()});
  }

  // 3. Пароли (PasswordManager) — учитываем локальное обновление lastUsedAtSec
  for (const auto& lg : engine.passwords().allLogins()) {
    std::string id = StableRecordId("pwd", lg.origin + "|" + lg.username);
    std::ostringstream p;
    p << "{\"origin\":\"" << EscapeJson(lg.origin)
      << "\",\"username\":\"" << EscapeJson(lg.username)
      << "\",\"password\":\"" << EscapeJson(lg.password) << "\"}";
    int64_t entryTs = std::max(lg.createdAtSec, lg.lastUsedAtSec);
    auto it = mLocalTimestamps.find("passwords:" + id);
    int64_t ts = (it != mLocalTimestamps.end())
                     ? std::max(it->second, entryTs)
                     : (entryTs > 0 ? entryTs : nowSec);
    out.push_back({id, "passwords", ts, false, p.str()});
  }

  // 4. Пользовательские настройки (prefs)
  for (const auto& [k, v] : engine.preferences()) {
    std::string id = StableRecordId("pref", k);
    std::ostringstream p;
    p << "{\"key\":\"" << EscapeJson(k)
      << "\",\"value\":\"" << EscapeJson(v) << "\"}";
    out.push_back({id, "prefs", tsFor("prefs", id, nowSec), false, p.str()});
  }

  // 5. Tombstones (удаления)
  for (const auto& t : mTombstones) {
    out.push_back(t);
  }
  return out;
}

void SyncEngine::ApplyRemoteRecord(BrowserEngine& engine, const SyncRecord& rec,
                                   SyncReport& report) {
  js::Runtime rt;
  js::Value parsed;
  try {
    parsed = js::JsonParse(rt, rec.payloadJson);
  } catch (const js::JsException&) {
    return;
  }
  if (!parsed.isObject() || !parsed.objVal) return;

  if (rec.collection == "bookmarks") {
    std::string url = GetJsonStr(rt, parsed.objVal, "url");
    if (rec.deleted) {
      for (const auto& bm : engine.places().allBookmarks()) {
        if (StableRecordId("bm", bm.url) == rec.id) {
          engine.places().removeBookmark(bm.id);
          report.appliedBookmarks++;
          break;
        }
      }
      return;
    }
    if (url.empty()) return;
    bool exists = false;
    for (const auto& bm : engine.places().allBookmarks()) {
      if (bm.url == url) { exists = true; break; }
    }
    if (!exists) {
      std::string title = GetJsonStr(rt, parsed.objVal, "title");
      std::string folder = GetJsonStr(rt, parsed.objVal, "folder");
      engine.places().addBookmark(title, url, folder.empty() ? "Bookmarks Toolbar" : folder);
      report.appliedBookmarks++;
    }
  } else if (rec.collection == "history") {
    if (rec.deleted) return;
    std::string url = GetJsonStr(rt, parsed.objVal, "url");
    std::string title = GetJsonStr(rt, parsed.objVal, "title");
    int64_t lv = GetJsonInt64(rt, parsed.objVal, "lastVisit");
    if (!url.empty() && engine.places().history().find(url) == engine.places().history().end()) {
      engine.places().recordVisit(url, title, lv, false);
      report.appliedHistory++;
    }
  } else if (rec.collection == "passwords") {
    if (rec.deleted) {
      for (const auto& lg : engine.passwords().allLogins()) {
        if (StableRecordId("pwd", lg.origin + "|" + lg.username) == rec.id) {
          engine.passwords().removeLogin(lg.id);
          report.appliedPasswords++;
          break;
        }
      }
      return;
    }
    std::string origin = GetJsonStr(rt, parsed.objVal, "origin");
    std::string user = GetJsonStr(rt, parsed.objVal, "username");
    std::string pass = GetJsonStr(rt, parsed.objVal, "password");
    if (origin.empty() || user.empty()) return;
    bool updated = false;
    for (const auto& lg : engine.passwords().allLogins()) {
      if (lg.origin == origin && lg.username == user) {
        if (lg.password != pass) {
          engine.passwords().updatePassword(lg.id, pass, rec.modifiedSec);
          report.appliedPasswords++;
        }
        updated = true;
        break;
      }
    }
    if (!updated) {
      security::LoginEntry entry;
      entry.origin = origin;
      entry.username = user;
      entry.password = pass;
      entry.createdAtSec = rec.modifiedSec;
      entry.lastUsedAtSec = rec.modifiedSec;
      engine.passwords().addLogin(std::move(entry));
      report.appliedPasswords++;
    }
  } else if (rec.collection == "prefs") {
    std::string key = GetJsonStr(rt, parsed.objVal, "key");
    std::string val = GetJsonStr(rt, parsed.objVal, "value");
    if (!key.empty()) {
      if (rec.deleted) {
        engine.preferences().erase(key);
      } else {
        engine.preferences()[key] = val;
      }
      report.appliedPrefs++;
    }
  }
  mLocalTimestamps[rec.collection + ":" + rec.id] = rec.modifiedSec;
}

SyncReport SyncEngine::syncWithServer(BrowserEngine& engine,
                                      SyncStorageServer& server,
                                      int64_t nowSec) {
  SyncReport rep;
  if (!mKeys.valid()) {
    rep.error = "Invalid E2EE Sync keys";
    return rep;
  }

  auto localRecs = CollectLocalRecords(engine, nowSec);
  std::unordered_map<std::string, SyncRecord> localByKey;
  for (auto& r : localRecs) {
    localByKey[r.collection + ":" + r.id] = r;
  }

  static constexpr const char* kCols[] = {"bookmarks", "history", "passwords", "prefs"};
  // Фаза 1: скачиваем и расшифровываем удалённые записи, разрешаем конфликты (LWW)
  std::unordered_map<std::string, int64_t> remoteTs;
  for (const char* col : kCols) {
    auto envs = server.getCollection(col, 0);
    for (const auto& env : envs) {
      auto dec = DecryptSyncRecord(mKeys, env);
      if (!dec) {
        rep.decryptionFailures++;
        continue;
      }
      rep.downloaded++;
      std::string k = dec->collection + ":" + dec->id;
      remoteTs[k] = dec->modifiedSec;
      auto lit = localByKey.find(k);
      if (lit == localByKey.end()) {
        ApplyRemoteRecord(engine, *dec, rep);
      } else if (dec->modifiedSec > lit->second.modifiedSec) {
        rep.conflictsResolved++;
        ApplyRemoteRecord(engine, *dec, rep);
        localByKey[k] = *dec;
      } else if (dec->modifiedSec < lit->second.modifiedSec) {
        rep.conflictsResolved++;
      }
    }
  }

  // Фаза 2: шифруем и загружаем локальные записи, которых нет на сервере или которые новее
  for (const auto& [k, rec] : localByKey) {
    auto rit = remoteTs.find(k);
    if (rit == remoteTs.end() || rec.modifiedSec > rit->second) {
      if (auto env = EncryptSyncRecord(mKeys, rec)) {
        if (server.putEnvelope(*env)) {
          mLocalTimestamps[k] = rec.modifiedSec;
          rep.uploaded++;
        }
      }
    }
  }

  rep.ok = true;
  return rep;
}

SyncReport SyncEngine::syncOverHttp(BrowserEngine& engine,
                                    const network::http::HttpClient& httpClient,
                                    std::string_view serverBaseUrl,
                                    int64_t nowSec) {
  SyncReport rep;
  if (!mKeys.valid()) {
    rep.error = "Invalid E2EE Sync keys";
    return rep;
  }

  auto localRecs = CollectLocalRecords(engine, nowSec);
  std::unordered_map<std::string, SyncRecord> localByKey;
  for (auto& r : localRecs) localByKey[r.collection + ":" + r.id] = r;

  std::string base(serverBaseUrl);
  while (!base.empty() && base.back() == '/') base.pop_back();

  static constexpr const char* kCols[] = {"bookmarks", "history", "passwords", "prefs"};
  std::unordered_map<std::string, int64_t> remoteTs;
  for (const char* col : kCols) {
    auto getResp = httpClient.Get(base + "/1.5/storage/" + col);
    if (!getResp.ok) {
      rep.error = "Sync GET failed: " + getResp.error;
      return rep;
    }
    auto envs = ParseEnvelopesJson(getResp.body);
    for (const auto& env : envs) {
      auto dec = DecryptSyncRecord(mKeys, env);
      if (!dec) {
        rep.decryptionFailures++;
        continue;
      }
      rep.downloaded++;
      std::string k = dec->collection + ":" + dec->id;
      remoteTs[k] = dec->modifiedSec;
      auto lit = localByKey.find(k);
      if (lit == localByKey.end()) {
        ApplyRemoteRecord(engine, *dec, rep);
      } else if (dec->modifiedSec > lit->second.modifiedSec) {
        rep.conflictsResolved++;
        ApplyRemoteRecord(engine, *dec, rep);
        localByKey[k] = *dec;
      } else if (dec->modifiedSec < lit->second.modifiedSec) {
        rep.conflictsResolved++;
      }
    }
  }

  for (const char* col : kCols) {
    std::vector<EncryptedSyncEnvelope> batch;
    for (const auto& [k, rec] : localByKey) {
      if (rec.collection != col) continue;
      auto rit = remoteTs.find(k);
      if (rit == remoteTs.end() || rec.modifiedSec > rit->second) {
        if (auto env = EncryptSyncRecord(mKeys, rec)) {
          mLocalTimestamps[k] = rec.modifiedSec;
          batch.push_back(std::move(*env));
        }
      }
    }
    if (!batch.empty()) {
      auto postResp = httpClient.Post(base + "/1.5/storage/" + col,
                                      SerializeEnvelopesJson(batch),
                                      "application/json");
      if (!postResp.ok) {
        rep.error = "Sync POST failed: " + postResp.error;
        return rep;
      }
      rep.uploaded += batch.size();
    }
  }

  rep.ok = true;
  return rep;
}

}  // namespace chrome::sync
