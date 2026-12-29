/* MPL 2.0 - security/origin
 *
 * Реализация кортежа Origin (WHATWG HTML / dom/security/nsPrincipal),
 * проверки Same-Origin Policy, Same-Site, Potentially Trustworthy Origin
 * и блокировщика смешанного контента (nsMixedContentBlocker.cpp).
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace security {

// Кортеж источника (scheme, host, port) либо непрозрачный (opaque) источник.
struct Origin {
  bool opaque{true};
  uint64_t opaqueNonce{0};
  std::string scheme;  // в нижнем регистре ("http", "https", ...)
  std::string host;    // в нижнем регистре
  uint16_t port{0};    // канонический порт (80 для http, 443 для https и т.д.)

  // Построение Origin из URL (opaque для data:, about:, javascript:, некорректных URL).
  static Origin fromUrl(std::string_view url);

  // Создание уникального непрозрачного Origin.
  static Origin createOpaque();

  // Сериализация по WHATWG ("null" для opaque, "scheme://host[:port]" для кортежа).
  std::string serialize() const;

  // Строгая проверка Same-Origin (WHATWG HTML §7.5).
  bool isSameOrigin(const Origin& other) const noexcept;

  // Проверка Same-Site (совпадение схемы и registrable domain / eTLD+1).
  bool isSameSite(const Origin& other) const noexcept;

  // Проверка потенциально доверенного контекста (Secure Contexts: https, wss, localhost, 127.0.0.1, ::1).
  bool isPotentiallyTrustworthy() const noexcept;

  // Стандартный порт для схемы (0 если не определён).
  static uint16_t defaultPortForScheme(std::string_view scheme) noexcept;
};

// Тип загружаемого ресурса для проверки Mixed Content и CSP.
enum class ResourceType : uint8_t {
  Document = 0,
  Script,
  Style,
  Image,
  Font,
  Connect,     // fetch / XMLHttpRequest / WebSocket / EventSource
  Media,       // audio / video
  Frame,       // iframe
  Object,      // object / embed
  Worker,
  FormAction,
  BaseUri,
};

enum class MixedContentAction : uint8_t {
  Allow = 0,
  UpgradeToHttps,
  Block,
};

struct MixedContentDecision {
  MixedContentAction action{MixedContentAction::Allow};
  std::string upgradedUrl;
  std::string reason;
};

// Блокировщик смешанного контента (аналог dom/security/nsMixedContentBlocker.cpp).
class MixedContentBlocker {
 public:
  // Проверяет, допустима ли загрузка subresourceUrl со страницы documentOrigin.
  static MixedContentDecision check(const Origin& documentOrigin,
                                    std::string_view subresourceUrl,
                                    ResourceType type,
                                    bool upgradeInsecureRequests = false,
                                    bool blockAllMixedContent = false);

  // Возвращает true для активного (blockable) смешанного контента (script, style, fetch, frame, object).
  static bool isActiveContent(ResourceType type) noexcept;
};

}  // namespace security
