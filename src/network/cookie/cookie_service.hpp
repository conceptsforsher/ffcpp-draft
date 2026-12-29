/* MPL 2.0 - network/cookie
 *
 * Перевод на C++20 подсистемы управления cookies из Mozilla Firefox:
 *   - netwerk/cookie/Cookie.h / Cookie.cpp
 *   - netwerk/cookie/CookieCommons.cpp
 *   - netwerk/cookie/CookieParser.cpp
 *   - netwerk/cookie/CookieService.cpp
 * Соответствует RFC 6265bis (SameSite, префиксы __Secure-/__Host-, PartitionKey).
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace network::cookie {

enum class SameSite : uint8_t {
  None = 0,
  Lax = 1,
  Strict = 2,
};

struct Cookie {
  std::string name;
  std::string value;
  std::string host;           // Для domain-cookie начинается с '.' (как в Gecko)
  std::string path{"/"};
  std::string partitionKey;   // CHIPS / State Partitioning
  int64_t creationTime{0};    // Микросекунды или секунды с начала эпохи
  int64_t lastAccessed{0};
  int64_t expiry{0};          // Unix timestamp в секундах (0 для сессионной)
  bool isSession{true};
  bool isSecure{false};
  bool isHttpOnly{false};
  bool isDomain{false};       // true = domain cookie, false = host-only
  SameSite sameSite{SameSite::Lax};

  // Хост без ведущей точки (аналог Cookie::RawHost в Gecko).
  std::string_view RawHost() const noexcept {
    if (!host.empty() && host.front() == '.') {
      return std::string_view(host).substr(1);
    }
    return host;
  }

  bool IsExpired(int64_t nowSec) const noexcept {
    return !isSession && expiry <= nowSec;
  }
};

// Параметры хранения и вытеснения (аналог настроек network.cookie.* в Firefox).
struct CookieStoreConfig {
  size_t maxTotalCookies{3000};
  size_t maxCookiesPerHost{180};
  size_t maxCookieByteLength{4096};
  bool rejectSameSiteNoneWithoutSecure{true};
};

// Результат разбора заголовка Set-Cookie.
enum class SetCookieStatus : uint8_t {
  Accepted = 0,
  Deleted,
  RejectedEmptyNameAndValue,
  RejectedTooLarge,
  RejectedInvalidChars,
  RejectedDomainMismatch,
  RejectedSecurePrefixRequiresHttps,
  RejectedHostPrefixInvalid,
  RejectedSameSiteNoneRequiresSecure,
  RejectedSecureOverwriteFromHttp,
};

// Вспомогательные функции Gecko CookieCommons (доступны для прямого тестирования).
bool DomainMatches(const Cookie& cookie, std::string_view requestHost) noexcept;
bool PathMatches(std::string_view cookiePath, std::string_view requestPath) noexcept;
std::string DefaultCookiePath(std::string_view requestPath);

// Разбор даты cookie по алгоритму RFC 6265 §5.1.1 (возвращает Unix epoch в секундах).
std::optional<int64_t> ParseCookieDate(std::string_view input) noexcept;

// Основной сервис хранения, фильтрации и формирования заголовка Cookie.
class CookieService {
 public:
  explicit CookieService(CookieStoreConfig config = {});

  // Обработка одного заголовка Set-Cookie для ответа сервера.
  SetCookieStatus SetCookieFromHeader(std::string_view originHost,
                                      std::string_view originPath,
                                      bool isHttps,
                                      std::string_view setCookieHeader,
                                      int64_t nowSec,
                                      bool fromHttpApi = true,
                                      std::string_view partitionKey = {});

  // Формирование значения заголовка Cookie для исходящего запроса.
  std::string GetCookieHeader(std::string_view host,
                              std::string_view path,
                              bool isHttps,
                              bool isSameSiteRequest,
                              bool isTopLevelNavigation,
                              int64_t nowSec,
                              bool forHttpApi = true,
                              std::string_view partitionKey = {});

  // Возвращает список подходящих cookies в порядке RFC 6265 §5.4.
  std::vector<Cookie> GetMatchingCookies(std::string_view host,
                                         std::string_view path,
                                         bool isHttps,
                                         bool isSameSiteRequest,
                                         bool isTopLevelNavigation,
                                         int64_t nowSec,
                                         bool forHttpApi = true,
                                         std::string_view partitionKey = {});

  // Принудительное удаление просроченных cookies.
  size_t PurgeExpired(int64_t nowSec);

  // Удаление всех сессионных cookies (при завершении сессии браузера).
  size_t ClearSessionCookies();

  // Удаление всех cookies для конкретного хоста.
  size_t ClearForHost(std::string_view host);

  void ClearAll();
  size_t Count() const noexcept { return mCookies.size(); }
  const std::vector<Cookie>& AllCookies() const noexcept { return mCookies; }

  // Персистентная сериализация/загрузка хранилища cookies в JSON (аналог cookies.sqlite профиля).
  std::string SerializeJson(bool includeSession = false) const;
  size_t DeserializeJson(std::string_view json, int64_t nowSec = 0);

 private:
  void EvictIfNeeded(std::string_view rawHost, int64_t nowSec);
  static bool IsIpLiteral(std::string_view host) noexcept;
  static std::string NormalizeHost(std::string_view host);
  static bool HostMatchesDomain(std::string_view host, std::string_view domain) noexcept;

  CookieStoreConfig mConfig;
  std::vector<Cookie> mCookies;
  int64_t mCreationSeq{0};
};

}  // namespace network::cookie
