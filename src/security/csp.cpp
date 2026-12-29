/* MPL 2.0 - security/csp
 *
 * Реализация парсера и контекста проверки Content Security Policy Level 3
 * (аналог dom/security/nsCSPParser.cpp и nsCSPContext.cpp).
 */
#include "security/csp.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <sstream>

#include "security/webcrypto.hpp"

namespace security::csp {

namespace {

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string_view TrimAscii(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
    s.remove_prefix(1);
  }
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
    s.remove_suffix(1);
  }
  return s;
}

std::vector<std::string_view> SplitByChar(std::string_view s, char delim) {
  std::vector<std::string_view> parts;
  size_t pos = 0;
  while (pos <= s.size()) {
    size_t next = s.find(delim, pos);
    if (next == std::string_view::npos) {
      parts.push_back(s.substr(pos));
      break;
    }
    parts.push_back(s.substr(pos, next - pos));
    pos = next + 1;
  }
  return parts;
}

std::vector<std::string_view> SplitWhitespace(std::string_view s) {
  std::vector<std::string_view> tokens;
  size_t i = 0;
  while (i < s.size()) {
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    size_t st = i;
    while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    if (i > st) tokens.push_back(s.substr(st, i - st));
  }
  return tokens;
}

std::string EscapeJson(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default: out.push_back(c); break;
    }
  }
  return out;
}

// Извлечение схемы, хоста, порта и пути из URL для сопоставления с host-source.
struct ParsedTargetUrl {
  std::string scheme;
  std::string host;
  uint16_t port{0};
  std::string path{"/"};
  bool hasHost{false};
};

ParsedTargetUrl ParseTargetUrl(std::string_view url) {
  ParsedTargetUrl out;
  auto colon = url.find(':');
  if (colon == std::string_view::npos) return out;
  out.scheme = ToLowerAscii(url.substr(0, colon));
  if (url.size() >= colon + 3 && url[colon + 1] == '/' && url[colon + 2] == '/') {
    size_t authStart = colon + 3;
    size_t pathPos = url.find_first_of("/?#", authStart);
    std::string_view auth = (pathPos == std::string_view::npos)
                                ? url.substr(authStart)
                                : url.substr(authStart, pathPos - authStart);
    if (auto at = auth.rfind('@'); at != std::string_view::npos) {
      auth = auth.substr(at + 1);
    }
    out.port = Origin::defaultPortForScheme(out.scheme);
    if (!auth.empty() && auth.front() == '[') {
      auto rb = auth.find(']');
      if (rb != std::string_view::npos) {
        out.host = ToLowerAscii(auth.substr(0, rb + 1));
        out.hasHost = true;
        if (rb + 1 < auth.size() && auth[rb + 1] == ':') {
          out.port = static_cast<uint16_t>(
              std::strtol(std::string(auth.substr(rb + 2)).c_str(), nullptr, 10));
        }
      }
    } else if (!auth.empty()) {
      auto pcol = auth.rfind(':');
      if (pcol != std::string_view::npos) {
        out.host = ToLowerAscii(auth.substr(0, pcol));
        out.port = static_cast<uint16_t>(
            std::strtol(std::string(auth.substr(pcol + 1)).c_str(), nullptr, 10));
      } else {
        out.host = ToLowerAscii(auth);
      }
      out.hasHost = !out.host.empty();
    }
    if (pathPos != std::string_view::npos && url[pathPos] == '/') {
      size_t q = url.find_first_of("?#", pathPos);
      out.path = std::string(q == std::string_view::npos
                                 ? url.substr(pathPos)
                                 : url.substr(pathPos, q - pathPos));
    }
  }
  return out;
}

SourceExpr ParseSourceExpr(std::string_view raw) {
  SourceExpr expr;
  std::string lower = ToLowerAscii(raw);

  if (lower == "'none'") {
    expr.kind = SourceExprKind::None;
    return expr;
  }
  if (lower == "'self'") {
    expr.kind = SourceExprKind::Self;
    return expr;
  }
  if (lower == "*") {
    expr.kind = SourceExprKind::Wildcard;
    return expr;
  }
  if (lower == "'unsafe-inline'") {
    expr.kind = SourceExprKind::UnsafeInline;
    return expr;
  }
  if (lower == "'unsafe-eval'") {
    expr.kind = SourceExprKind::UnsafeEval;
    return expr;
  }
  if (lower == "'strict-dynamic'") {
    expr.kind = SourceExprKind::StrictDynamic;
    return expr;
  }
  if (lower.rfind("'nonce-", 0) == 0 && raw.size() > 8 && raw.back() == '\'') {
    expr.kind = SourceExprKind::Nonce;
    expr.value = std::string(raw.substr(7, raw.size() - 8));
    return expr;
  }
  if (lower.rfind("'sha256-", 0) == 0 && raw.size() > 9 && raw.back() == '\'') {
    expr.kind = SourceExprKind::HashSha256;
    expr.value = std::string(raw.substr(8, raw.size() - 9));
    return expr;
  }
  if (lower.rfind("'sha384-", 0) == 0 && raw.size() > 9 && raw.back() == '\'') {
    expr.kind = SourceExprKind::HashSha384;
    expr.value = std::string(raw.substr(8, raw.size() - 9));
    return expr;
  }
  if (lower.rfind("'sha512-", 0) == 0 && raw.size() > 9 && raw.back() == '\'') {
    expr.kind = SourceExprKind::HashSha512;
    expr.value = std::string(raw.substr(8, raw.size() - 9));
    return expr;
  }

  // Scheme source ("https:", "data:", "blob:")
  if (raw.size() >= 2 && raw.back() == ':' && raw.find('/') == std::string_view::npos) {
    expr.kind = SourceExprKind::Scheme;
    expr.value = lower.substr(0, lower.size() - 1);
    return expr;
  }

  // Host source ([scheme://]host[:port][/path])
  expr.kind = SourceExprKind::Host;
  expr.value = std::string(raw);
  std::string_view rest = raw;
  if (auto sep = rest.find("://"); sep != std::string_view::npos) {
    expr.scheme = ToLowerAscii(rest.substr(0, sep));
    rest = rest.substr(sep + 3);
  }
  if (auto slash = rest.find('/'); slash != std::string_view::npos) {
    expr.path = std::string(rest.substr(slash));
    rest = rest.substr(0, slash);
  }
  if (auto colon = rest.rfind(':');
      colon != std::string_view::npos && rest.find(']') == std::string_view::npos) {
    std::string_view pStr = rest.substr(colon + 1);
    rest = rest.substr(0, colon);
    if (pStr == "*") {
      expr.port = 0;
    } else if (!pStr.empty()) {
      expr.port = static_cast<int>(std::strtol(std::string(pStr).c_str(), nullptr, 10));
    }
  }
  expr.host = ToLowerAscii(rest);
  return expr;
}

bool HasFallbackToDefaultSrc(ResourceType type) noexcept {
  switch (type) {
    case ResourceType::Script:
    case ResourceType::Style:
    case ResourceType::Image:
    case ResourceType::Font:
    case ResourceType::Connect:
    case ResourceType::Media:
    case ResourceType::Frame:
    case ResourceType::Object:
    case ResourceType::Worker:
      return true;
    case ResourceType::Document:
    case ResourceType::FormAction:
    case ResourceType::BaseUri:
      return false;
  }
  return false;
}

}  // namespace

std::string CspViolationReport::toJson() const {
  std::ostringstream oss;
  oss << "{\"csp-report\":{"
      << "\"document-uri\":\"" << EscapeJson(documentUri) << "\","
      << "\"blocked-uri\":\"" << EscapeJson(blockedUri) << "\","
      << "\"violated-directive\":\"" << EscapeJson(violatedDirective) << "\","
      << "\"effective-directive\":\"" << EscapeJson(effectiveDirective) << "\","
      << "\"disposition\":\"" << (reportOnly ? "report" : "enforce") << "\"";
  if (!sample.empty()) {
    oss << ",\"script-sample\":\"" << EscapeJson(sample) << "\"";
  }
  oss << "}}";
  return oss.str();
}

CspContext::CspContext(Origin documentOrigin, std::string documentUri)
    : mDocumentOrigin(std::move(documentOrigin)),
      mDocumentUri(std::move(documentUri)) {}

void CspContext::setDocumentContext(Origin origin, std::string documentUri) {
  mDocumentOrigin = std::move(origin);
  mDocumentUri = std::move(documentUri);
}

std::string CspContext::effectiveDirectiveName(ResourceType type) {
  switch (type) {
    case ResourceType::Script: return "script-src";
    case ResourceType::Style: return "style-src";
    case ResourceType::Image: return "img-src";
    case ResourceType::Font: return "font-src";
    case ResourceType::Connect: return "connect-src";
    case ResourceType::Media: return "media-src";
    case ResourceType::Frame: return "frame-src";
    case ResourceType::Object: return "object-src";
    case ResourceType::Worker: return "worker-src";
    case ResourceType::FormAction: return "form-action";
    case ResourceType::BaseUri: return "base-uri";
    case ResourceType::Document: return "default-src";
  }
  return "default-src";
}

void CspContext::appendPolicyHeader(std::string_view headerValue, bool reportOnly) {
  // CSP3 §2.2.1: политики в одном заголовке разделяются запятой
  for (std::string_view rawPolicy : SplitByChar(headerValue, ',')) {
    rawPolicy = TrimAscii(rawPolicy);
    if (rawPolicy.empty()) continue;

    CspPolicy pol;
    pol.reportOnly = reportOnly;

    for (std::string_view rawDir : SplitByChar(rawPolicy, ';')) {
      rawDir = TrimAscii(rawDir);
      if (rawDir.empty()) continue;
      auto tokens = SplitWhitespace(rawDir);
      if (tokens.empty()) continue;

      std::string dirName = ToLowerAscii(tokens[0]);
      // Первое вхождение директивы побеждает (CSP3 §2.2.1)
      if (dirName == "upgrade-insecure-requests") {
        pol.upgradeInsecureRequests = true;
        continue;
      }
      if (dirName == "block-all-mixed-content") {
        pol.blockAllMixedContent = true;
        continue;
      }
      if (dirName == "report-uri" || dirName == "report-to") {
        if (tokens.size() >= 2 && pol.reportUri.empty()) {
          pol.reportUri = std::string(tokens[1]);
        }
        continue;
      }
      if (pol.directives.find(dirName) != pol.directives.end()) {
        continue;
      }
      std::vector<SourceExpr> exprs;
      for (size_t i = 1; i < tokens.size(); ++i) {
        exprs.push_back(ParseSourceExpr(tokens[i]));
      }
      pol.directives.emplace(std::move(dirName), std::move(exprs));
    }

    if (!pol.directives.empty() || pol.upgradeInsecureRequests ||
        pol.blockAllMixedContent) {
      mPolicies.push_back(std::move(pol));
    }
  }
}

bool CspContext::upgradeInsecureRequests() const noexcept {
  for (const auto& p : mPolicies) {
    if (!p.reportOnly && p.upgradeInsecureRequests) return true;
  }
  return false;
}

bool CspContext::blockAllMixedContent() const noexcept {
  for (const auto& p : mPolicies) {
    if (!p.reportOnly && p.blockAllMixedContent) return true;
  }
  return false;
}

const std::vector<SourceExpr>* CspContext::FindEffectiveDirective(
    const CspPolicy& policy, ResourceType type,
    std::string& outViolatedName) const {
  std::string eff = effectiveDirectiveName(type);
  if (auto it = policy.directives.find(eff); it != policy.directives.end()) {
    outViolatedName = eff;
    return &it->second;
  }
  // Для frame-src / worker-src сначала проверяем child-src, затем default-src
  if (type == ResourceType::Frame || type == ResourceType::Worker) {
    if (auto it = policy.directives.find("child-src"); it != policy.directives.end()) {
      outViolatedName = "child-src";
      return &it->second;
    }
  }
  if (HasFallbackToDefaultSrc(type)) {
    if (auto it = policy.directives.find("default-src");
        it != policy.directives.end()) {
      outViolatedName = "default-src";
      return &it->second;
    }
  }
  return nullptr;
}

bool CspContext::MatchesSourceExpr(const SourceExpr& expr,
                                   std::string_view targetUrl,
                                   std::string_view nonce) const {
  switch (expr.kind) {
    case SourceExprKind::None:
      return false;

    case SourceExprKind::Nonce:
      return !nonce.empty() && nonce == expr.value;

    case SourceExprKind::Wildcard: {
      // В CSP3 '*' НЕ разрешает data:, blob:, filesystem:, javascript: (только сетевые схемы)
      auto parsed = ParseTargetUrl(targetUrl);
      return parsed.scheme == "http" || parsed.scheme == "https" ||
             parsed.scheme == "ws" || parsed.scheme == "wss" ||
             parsed.scheme == "ftp";
    }

    case SourceExprKind::Self: {
      Origin targetOrigin = Origin::fromUrl(targetUrl);
      if (mDocumentOrigin.isSameOrigin(targetOrigin)) return true;
      // CSP3 разрешает апгрейд http -> https и ws -> wss для 'self'
      if (!mDocumentOrigin.opaque && !targetOrigin.opaque &&
          mDocumentOrigin.host == targetOrigin.host) {
        if (mDocumentOrigin.scheme == "http" && targetOrigin.scheme == "https" &&
            (mDocumentOrigin.port == 80 && targetOrigin.port == 443)) {
          return true;
        }
      }
      return false;
    }

    case SourceExprKind::Scheme: {
      auto parsed = ParseTargetUrl(targetUrl);
      if (parsed.scheme == expr.value) return true;
      // CSP3 §6.7.2.1: http: также разрешает https:, ws: разрешает wss:
      if (expr.value == "http" && parsed.scheme == "https") return true;
      if (expr.value == "ws" && parsed.scheme == "wss") return true;
      return false;
    }

    case SourceExprKind::Host: {
      auto parsed = ParseTargetUrl(targetUrl);
      if (!parsed.hasHost) return false;

      // Проверка схемы
      if (!expr.scheme.empty()) {
        bool schOk = (parsed.scheme == expr.scheme) ||
                     (expr.scheme == "http" && parsed.scheme == "https") ||
                     (expr.scheme == "ws" && parsed.scheme == "wss");
        if (!schOk) return false;
      } else if (!mDocumentOrigin.opaque) {
        bool schOk = (parsed.scheme == mDocumentOrigin.scheme) ||
                     (mDocumentOrigin.scheme == "http" && parsed.scheme == "https");
        if (!schOk) return false;
      }

      // Проверка хоста (поддержка *.example.com)
      if (expr.host == "*") {
        // любой хост
      } else if (expr.host.size() > 2 && expr.host[0] == '*' && expr.host[1] == '.') {
        std::string_view suffix = std::string_view(expr.host).substr(1);  // ".example.com"
        if (parsed.host.size() <= suffix.size() ||
            parsed.host.compare(parsed.host.size() - suffix.size(), suffix.size(),
                                suffix) != 0) {
          return false;
        }
      } else if (parsed.host != expr.host) {
        return false;
      }

      // Проверка порта
      if (expr.port > 0) {
        if (parsed.port != static_cast<uint16_t>(expr.port)) return false;
      } else if (expr.port == -1) {
        uint16_t defPort = Origin::defaultPortForScheme(parsed.scheme);
        if (parsed.port != defPort &&
            (mDocumentOrigin.opaque || parsed.port != mDocumentOrigin.port)) {
          return false;
        }
      }

      // Проверка пути (префикс если заканчивается на '/', иначе точное совпадение)
      if (!expr.path.empty()) {
        if (expr.path.back() == '/') {
          if (parsed.path.rfind(expr.path, 0) != 0) return false;
        } else if (parsed.path != expr.path) {
          return false;
        }
      }
      return true;
    }

    default:
      return false;
  }
}

bool CspContext::MatchesDirective(const std::vector<SourceExpr>& sources,
                                  std::string_view targetUrl,
                                  std::string_view nonce) const {
  if (sources.empty()) return false;
  for (const auto& expr : sources) {
    if (expr.kind == SourceExprKind::None) return false;
    if (MatchesSourceExpr(expr, targetUrl, nonce)) return true;
  }
  return false;
}

bool CspContext::allowsLoad(ResourceType type, std::string_view targetUrl,
                            std::string_view nonce) const {
  bool allowed = true;
  std::string effName = effectiveDirectiveName(type);

  for (const auto& pol : mPolicies) {
    std::string violated;
    const auto* sources = FindEffectiveDirective(pol, type, violated);
    if (!sources) continue;

    if (!MatchesDirective(*sources, targetUrl, nonce)) {
      CspViolationReport rep;
      rep.documentUri = mDocumentUri;
      rep.blockedUri = std::string(targetUrl);
      rep.violatedDirective = violated;
      rep.effectiveDirective = effName;
      rep.reportOnly = pol.reportOnly;
      mViolations.push_back(std::move(rep));
      if (!pol.reportOnly) {
        allowed = false;
      }
    }
  }
  return allowed;
}

bool CspContext::allowsInline(ResourceType type, std::string_view content,
                              std::string_view nonce) const {
  bool allowed = true;
  std::string effName = effectiveDirectiveName(type);

  // Лениво вычисляем хеши содержимого только при наличии hash-source в политике
  std::string sha256B64;
  std::string sha384B64;
  std::string sha512B64;

  for (const auto& pol : mPolicies) {
    std::string violated;
    const auto* sources = FindEffectiveDirective(pol, type, violated);
    if (!sources) continue;

    bool hasNonceOrHash = false;
    bool hasStrictDynamic = false;
    bool hasUnsafeInline = false;
    bool matched = false;

    for (const auto& expr : *sources) {
      if (expr.kind == SourceExprKind::None) {
        matched = false;
        hasUnsafeInline = false;
        break;
      }
      if (expr.kind == SourceExprKind::UnsafeInline) {
        hasUnsafeInline = true;
      } else if (expr.kind == SourceExprKind::StrictDynamic) {
        hasStrictDynamic = true;
      } else if (expr.kind == SourceExprKind::Nonce) {
        hasNonceOrHash = true;
        if (!nonce.empty() && nonce == expr.value) matched = true;
      } else if (expr.kind == SourceExprKind::HashSha256) {
        hasNonceOrHash = true;
        if (sha256B64.empty()) {
          sha256B64 = crypto::Base64Encode(
              crypto::Digest(crypto::HashAlgorithm::Sha256, content));
        }
        if (sha256B64 == expr.value) matched = true;
      } else if (expr.kind == SourceExprKind::HashSha384) {
        hasNonceOrHash = true;
        if (sha384B64.empty()) {
          sha384B64 = crypto::Base64Encode(
              crypto::Digest(crypto::HashAlgorithm::Sha384, content));
        }
        if (sha384B64 == expr.value) matched = true;
      } else if (expr.kind == SourceExprKind::HashSha512) {
        hasNonceOrHash = true;
        if (sha512B64.empty()) {
          sha512B64 = crypto::Base64Encode(
              crypto::Digest(crypto::HashAlgorithm::Sha512, content));
        }
        if (sha512B64 == expr.value) matched = true;
      }
    }

    // По CSP3: 'unsafe-inline' игнорируется, если в директиве есть nonce, hash или strict-dynamic!
    if (!matched && hasUnsafeInline && !hasNonceOrHash && !hasStrictDynamic) {
      matched = true;
    }

    if (!matched) {
      CspViolationReport rep;
      rep.documentUri = mDocumentUri;
      rep.blockedUri = "inline";
      rep.violatedDirective = violated;
      rep.effectiveDirective = effName;
      rep.reportOnly = pol.reportOnly;
      rep.sample = std::string(content.substr(0, std::min<size_t>(content.size(), 40)));
      mViolations.push_back(std::move(rep));
      if (!pol.reportOnly) {
        allowed = false;
      }
    }
  }
  return allowed;
}

bool CspContext::allowsEval() const {
  bool allowed = true;
  for (const auto& pol : mPolicies) {
    std::string violated;
    const auto* sources = FindEffectiveDirective(pol, ResourceType::Script, violated);
    if (!sources) continue;

    bool ok = false;
    for (const auto& expr : *sources) {
      if (expr.kind == SourceExprKind::UnsafeEval) {
        ok = true;
        break;
      }
    }
    if (!ok) {
      CspViolationReport rep;
      rep.documentUri = mDocumentUri;
      rep.blockedUri = "eval";
      rep.violatedDirective = violated;
      rep.effectiveDirective = "script-src";
      rep.reportOnly = pol.reportOnly;
      mViolations.push_back(std::move(rep));
      if (!pol.reportOnly) {
        allowed = false;
      }
    }
  }
  return allowed;
}

}  // namespace security::csp
