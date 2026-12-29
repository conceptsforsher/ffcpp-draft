/* MPL 2.0 - security/csp
 *
 * Реализация Content Security Policy Level 3 (аналог dom/security/nsCSPParser.cpp,
 * nsCSPUtils.cpp и nsCSPContext.cpp в Mozilla Firefox):
 *   - Поддержка нескольких политик в одном заголовке (разделённых ',')
 *   - Поддержка Enforce и Report-Only режимов
 *   - Все основные fetch/document/navigation директивы
 *   - Источники: 'none', 'self', 'unsafe-inline', 'unsafe-eval', 'strict-dynamic',
 *     'nonce-<b64>', 'sha256-<b64>', 'sha384-<b64>', 'sha512-<b64>',
 *     scheme-source, host-source (вкл. wildcard *.domain и порты/пути), '*'
 *   - Формирование CSP Violation Report (JSON)
 */
#pragma once

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "security/origin.hpp"

namespace security::csp {

enum class SourceExprKind : uint8_t {
  None = 0,
  Self,
  Wildcard,
  UnsafeInline,
  UnsafeEval,
  StrictDynamic,
  Nonce,
  HashSha256,
  HashSha384,
  HashSha512,
  Scheme,
  Host,
};

struct SourceExpr {
  SourceExprKind kind{SourceExprKind::None};
  std::string value;       // nonce / base64 hash / scheme / raw host pattern
  std::string scheme;      // опциональная схема для host-source ("https")
  std::string host;        // хост ("example.com" или "*.example.com")
  int port{-1};            // -1 — не задан, 0 — wildcard :*, >0 — явный порт
  std::string path;        // опциональный префикс пути ("/api/")
};

struct CspPolicy {
  bool reportOnly{false};
  bool upgradeInsecureRequests{false};
  bool blockAllMixedContent{false};
  std::string reportUri;
  // Имя директивы в нижнем регистре -> список выражений источников
  std::unordered_map<std::string, std::vector<SourceExpr>> directives;
};

struct CspViolationReport {
  std::string documentUri;
  std::string blockedUri;
  std::string violatedDirective;
  std::string effectiveDirective;
  bool reportOnly{false};
  std::string sample;

  std::string toJson() const;
};

// Контекст CSP документа (аналог nsCSPContext).
class CspContext {
 public:
  explicit CspContext(Origin documentOrigin = Origin::createOpaque(),
                      std::string documentUri = "");

  void setDocumentContext(Origin origin, std::string documentUri);

  // Добавление заголовка Content-Security-Policy (или <meta http-equiv>).
  // Может содержать несколько политик, разделённых запятой.
  void appendPolicyHeader(std::string_view headerValue, bool reportOnly = false);

  bool hasPolicies() const noexcept { return !mPolicies.empty(); }
  const std::vector<CspPolicy>& policies() const noexcept { return mPolicies; }
  bool upgradeInsecureRequests() const noexcept;
  bool blockAllMixedContent() const noexcept;

  // Проверка внешней загрузки ресурса (script/style/img/connect/font/frame/object/form-action/base-uri).
  bool allowsLoad(ResourceType type, std::string_view targetUrl,
                  std::string_view nonce = "") const;

  // Проверка встроенного <script> или <style> ('unsafe-inline', 'nonce-...', 'sha256/384/512-...').
  bool allowsInline(ResourceType type, std::string_view content,
                    std::string_view nonce = "") const;

  // Проверка eval() / new Function() ('unsafe-eval').
  bool allowsEval() const;

  // Зафиксированные отчёты о нарушениях.
  const std::vector<CspViolationReport>& violations() const noexcept {
    return mViolations;
  }
  void clearViolations() noexcept { mViolations.clear(); }

  static std::string effectiveDirectiveName(ResourceType type);

 private:
  bool MatchesDirective(const std::vector<SourceExpr>& sources,
                        std::string_view targetUrl,
                        std::string_view nonce) const;
  bool MatchesSourceExpr(const SourceExpr& expr,
                         std::string_view targetUrl,
                         std::string_view nonce) const;
  const std::vector<SourceExpr>* FindEffectiveDirective(
      const CspPolicy& policy, ResourceType type,
      std::string& outViolatedName) const;

  Origin mDocumentOrigin;
  std::string mDocumentUri;
  std::vector<CspPolicy> mPolicies;
  mutable std::vector<CspViolationReport> mViolations;
};

}  // namespace security::csp
