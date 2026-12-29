/* MPL 2.0 - security/site_security
 *
 * Реализация подсистем безопасности уровня браузера Mozilla Firefox:
 *   - HstsService (RFC 6797 Strict-Transport-Security, перевод архитектуры
 *     security/manager/ssl/nsSiteSecurityService.cpp + nsSTSPreloadList.inc):
 *     парсинг max-age / includeSubDomains / preload, проверка доменной иерархии,
 *     исключение IP-литералов, автоматический upgrade http:// -> https://,
 *     персистентность в формате SiteSecurityServiceState.txt
 *   - PasswordManager (перевод архитектуры toolkit/components/passwordmgr/
 *     LoginManager + SecretDecoderRing поверх OpenSSL AES-256-GCM + PBKDF2-HMAC):
 *     шифрованное хранение логинов/паролей с мастер-паролем (Primary Password),
 *     уникальный 12-байтный IV и аутентификация AAD на каждую запись
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace security {

//-----------------------------------------------------------------------------
// HstsService — HTTP Strict Transport Security (RFC 6797)
//-----------------------------------------------------------------------------

struct HstsEntry {
  std::string host;           // канонический нижний регистр без завершающей точки
  int64_t expirySec{0};       // Unix timestamp истечения срока действия
  bool includeSubDomains{false};
  bool preloaded{false};
};

class HstsService {
 public:
  explicit HstsService(bool enablePreload = true);

  // Обработка заголовка ответа Strict-Transport-Security для HTTPS-хоста.
  // Возвращает true, если заголовок корректен и состояние обновлено/удалено.
  bool processHeader(std::string_view host, std::string_view headerValue,
                     int64_t nowSec);

  // Явное добавление HSTS-политики для хоста.
  void setHost(std::string_view host, int64_t maxAgeSec,
               bool includeSubDomains, int64_t nowSec);

  // Удаление динамической HSTS-записи для хоста.
  bool removeHost(std::string_view host);

  // Проверка, обязан ли браузер использовать HTTPS для данного хоста.
  bool isSecureHost(std::string_view host, int64_t nowSec) const;

  // Автоматическое обновление URL http:// -> https:// согласно HSTS.
  // Если upgrade не требуется, возвращает исходный URL без изменений.
  std::string upgradeUrlIfNeeded(std::string_view url, int64_t nowSec) const;

  // Персистентность в текстовом формате профиля (SiteSecurityServiceState.txt).
  std::string serializeState(int64_t nowSec) const;
  size_t deserializeState(std::string_view data, int64_t nowSec);

  size_t dynamicEntryCount() const noexcept { return mDynamicEntries.size(); }
  void clearDynamic() { mDynamicEntries.clear(); }

 private:
  static std::string NormalizeHost(std::string_view host);
  static bool IsIpAddress(std::string_view host) noexcept;

  bool mPreloadEnabled{true};
  std::unordered_map<std::string, HstsEntry> mPreloadEntries;
  std::unordered_map<std::string, HstsEntry> mDynamicEntries;
};

//-----------------------------------------------------------------------------
// PasswordManager — шифрованный менеджер логинов (AES-256-GCM + PBKDF2)
//-----------------------------------------------------------------------------

struct LoginEntry {
  uint64_t id{0};
  std::string origin;
  std::string formActionOrigin;
  std::string usernameField{"username"};
  std::string passwordField{"password"};
  std::string username;
  std::string password;
  int64_t createdAtSec{0};
  int64_t lastUsedAtSec{0};
  uint32_t timesUsed{0};
};

class PasswordManager {
 public:
  // Добавление и поиск логинов по origin.
  uint64_t addLogin(LoginEntry entry);
  bool updatePassword(uint64_t id, std::string newPassword, int64_t nowSec = 0);
  bool removeLogin(uint64_t id);
  std::vector<LoginEntry> findLoginsForOrigin(std::string_view origin) const;
  const std::vector<LoginEntry>& allLogins() const noexcept { return mLogins; }
  void clear() { mLogins.clear(); }

  // Экспорт всех логинов в JSON с шифрованием каждого пароля AES-256-GCM + PBKDF2
  // (мастер-ключ выводится из primaryPassword + случайная 16-байтная соль).
  std::optional<std::string> exportEncryptedJson(
      std::string_view primaryPassword, uint32_t pbkdf2Iterations = 60000) const;

  // Импорт и криптографическая расшифровка логинов. Возвращает false при
  // неверном мастер-пароле или нарушении целостности (GCM auth tag mismatch).
  bool importEncryptedJson(std::string_view json,
                           std::string_view primaryPassword);

 private:
  uint64_t mNextId{1};
  std::vector<LoginEntry> mLogins;
};

}  // namespace security
