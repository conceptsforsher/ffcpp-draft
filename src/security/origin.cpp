/* MPL 2.0 - security/origin
 *
 * Реализация Origin, Same-Origin/Same-Site Policy, Secure Contexts
 * и MixedContentBlocker (dom/security/nsMixedContentBlocker.cpp).
 */
#include "security/origin.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <vector>

namespace security {

namespace {

std::atomic<uint64_t> gNextOpaqueNonce{1};

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

// Упрощённое выделение registrable domain (eTLD+1) для проверки Same-Site.
std::string RegistrableDomain(std::string_view host) {
  if (host.empty()) return "";
  // IP-адреса (IPv4 или [IPv6]) являются самостоятельными сайтами
  if (host.front() == '[') return std::string(host);
  bool allDigitsOrDots = true;
  for (char c : host) {
    if (!std::isdigit(static_cast<unsigned char>(c)) && c != '.') {
      allDigitsOrDots = false;
      break;
    }
  }
  if (allDigitsOrDots) return std::string(host);

  // Разбиваем по точкам
  std::vector<std::string_view> labels;
  size_t pos = 0;
  while (pos < host.size()) {
    size_t dot = host.find('.', pos);
    if (dot == std::string_view::npos) {
      labels.push_back(host.substr(pos));
      break;
    }
    labels.push_back(host.substr(pos, dot - pos));
    pos = dot + 1;
  }
  if (labels.size() <= 2) return std::string(host);

  // Учитываем популярные составные публичные суффиксы (co.uk, com.au, org.uk и т.п.)
  std::string_view last = labels.back();
  std::string_view prev = labels[labels.size() - 2];
  bool twoLevelTld = (last.size() == 2 &&
                      (prev == "co" || prev == "com" || prev == "org" ||
                       prev == "net" || prev == "gov" || prev == "edu" ||
                       prev == "ac"));
  size_t take = twoLevelTld ? 3 : 2;
  if (labels.size() <= take) return std::string(host);

  std::string res;
  for (size_t i = labels.size() - take; i < labels.size(); ++i) {
    if (!res.empty()) res.push_back('.');
    res.append(labels[i]);
  }
  return res;
}

}  // namespace

uint16_t Origin::defaultPortForScheme(std::string_view scheme) noexcept {
  if (scheme == "http" || scheme == "ws") return 80;
  if (scheme == "https" || scheme == "wss") return 443;
  if (scheme == "ftp") return 21;
  return 0;
}

Origin Origin::createOpaque() {
  Origin o;
  o.opaque = true;
  o.opaqueNonce = gNextOpaqueNonce.fetch_add(1, std::memory_order_relaxed);
  return o;
}

Origin Origin::fromUrl(std::string_view url) {
  auto sep = url.find("://");
  if (sep == std::string_view::npos) {
    return createOpaque();
  }
  std::string sch = ToLowerAscii(url.substr(0, sep));
  if (sch != "http" && sch != "https" && sch != "ws" && sch != "wss" &&
      sch != "ftp") {
    return createOpaque();
  }

  size_t authStart = sep + 3;
  size_t authEnd = url.find_first_of("/?#", authStart);
  std::string_view authority =
      (authEnd == std::string_view::npos)
          ? url.substr(authStart)
          : url.substr(authStart, authEnd - authStart);

  // Отбрасываем userinfo@ если есть
  if (auto at = authority.rfind('@'); at != std::string_view::npos) {
    authority = authority.substr(at + 1);
  }
  if (authority.empty()) return createOpaque();

  std::string host;
  uint16_t port = defaultPortForScheme(sch);

  if (authority.front() == '[') {
    auto close = authority.find(']');
    if (close == std::string_view::npos) return createOpaque();
    host = ToLowerAscii(authority.substr(0, close + 1));
    if (close + 1 < authority.size() && authority[close + 1] == ':') {
      auto pStr = authority.substr(close + 2);
      long p = std::strtol(std::string(pStr).c_str(), nullptr, 10);
      if (p <= 0 || p > 65535) return createOpaque();
      port = static_cast<uint16_t>(p);
    }
  } else {
    auto colon = authority.rfind(':');
    if (colon != std::string_view::npos) {
      host = ToLowerAscii(authority.substr(0, colon));
      auto pStr = authority.substr(colon + 1);
      if (!pStr.empty()) {
        long p = std::strtol(std::string(pStr).c_str(), nullptr, 10);
        if (p <= 0 || p > 65535) return createOpaque();
        port = static_cast<uint16_t>(p);
      }
    } else {
      host = ToLowerAscii(authority);
    }
  }

  if (host.empty()) return createOpaque();

  Origin o;
  o.opaque = false;
  o.opaqueNonce = 0;
  o.scheme = std::move(sch);
  o.host = std::move(host);
  o.port = port;
  return o;
}

std::string Origin::serialize() const {
  if (opaque) return "null";
  std::string out = scheme + "://" + host;
  if (port != 0 && port != defaultPortForScheme(scheme)) {
    out += ":" + std::to_string(port);
  }
  return out;
}

bool Origin::isSameOrigin(const Origin& other) const noexcept {
  if (opaque || other.opaque) {
    return opaque && other.opaque && opaqueNonce == other.opaqueNonce;
  }
  return scheme == other.scheme && host == other.host && port == other.port;
}

bool Origin::isSameSite(const Origin& other) const noexcept {
  if (opaque || other.opaque) return isSameOrigin(other);
  if (scheme != other.scheme) return false;
  return RegistrableDomain(host) == RegistrableDomain(other.host);
}

bool Origin::isPotentiallyTrustworthy() const noexcept {
  if (opaque) return false;
  if (scheme == "https" || scheme == "wss") return true;
  if (host == "localhost" || host == "127.0.0.1" || host == "[::1]") {
    return true;
  }
  if (host.size() > 10 &&
      host.compare(host.size() - 10, 10, ".localhost") == 0) {
    return true;
  }
  // 127.0.0.0/8 loopback
  if (host.rfind("127.", 0) == 0) return true;
  return false;
}

//-----------------------------------------------------------------------------
// MixedContentBlocker
//-----------------------------------------------------------------------------

bool MixedContentBlocker::isActiveContent(ResourceType type) noexcept {
  switch (type) {
    case ResourceType::Script:
    case ResourceType::Style:
    case ResourceType::Font:
    case ResourceType::Connect:
    case ResourceType::Frame:
    case ResourceType::Object:
    case ResourceType::Worker:
      return true;
    case ResourceType::Image:
    case ResourceType::Media:
    case ResourceType::Document:
    case ResourceType::FormAction:
    case ResourceType::BaseUri:
      return false;
  }
  return true;
}

MixedContentDecision MixedContentBlocker::check(
    const Origin& documentOrigin, std::string_view subresourceUrl,
    ResourceType type, bool upgradeInsecureRequests,
    bool blockAllMixedContent) {
  MixedContentDecision dec;
  dec.action = MixedContentAction::Allow;

  // Смешанный контент актуален только для защищённых (HTTPS) страниц
  if (documentOrigin.opaque || documentOrigin.scheme != "https") {
    return dec;
  }

  // data:, blob:, about:, https:, wss: всегда безопасны
  std::string lowerUrl = ToLowerAscii(subresourceUrl.substr(0, std::min<size_t>(subresourceUrl.size(), 16)));
  bool isHttp = (lowerUrl.rfind("http://", 0) == 0);
  bool isWs = (lowerUrl.rfind("ws://", 0) == 0);
  if (!isHttp && !isWs) {
    return dec;
  }

  // Исключение Secure Contexts: loopback (127.0.0.1, localhost, [::1]) разрешён
  Origin subOrigin = Origin::fromUrl(subresourceUrl);
  if (subOrigin.isPotentiallyTrustworthy()) {
    return dec;
  }

  // Директива upgrade-insecure-requests переписывает http -> https и ws -> wss
  if (upgradeInsecureRequests) {
    dec.action = MixedContentAction::UpgradeToHttps;
    if (isHttp) {
      dec.upgradedUrl = "https://" + std::string(subresourceUrl.substr(7));
    } else {
      dec.upgradedUrl = "wss://" + std::string(subresourceUrl.substr(5));
    }
    dec.reason = "Upgraded insecure request via upgrade-insecure-requests";
    return dec;
  }

  // Активный смешанный контент всегда блокируется (как в Firefox)
  if (isActiveContent(type)) {
    dec.action = MixedContentAction::Block;
    dec.reason = "Blocked active mixed content on HTTPS document";
    return dec;
  }

  // Пассивный смешанный контент (img/media): при block-all-mixed-content — блокируется,
  // иначе в современном Firefox (Mixed Content Level 2) автоматически апгрейдится до HTTPS.
  if (blockAllMixedContent) {
    dec.action = MixedContentAction::Block;
    dec.reason = "Blocked passive mixed content via block-all-mixed-content";
    return dec;
  }

  dec.action = MixedContentAction::UpgradeToHttps;
  dec.upgradedUrl = "https://" + std::string(subresourceUrl.substr(7));
  dec.reason = "Auto-upgraded passive mixed content to HTTPS (Mixed Content L2)";
  return dec;
}

}  // namespace security
