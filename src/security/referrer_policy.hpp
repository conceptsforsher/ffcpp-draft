/* MPL 2.0 - security/referrer_policy
 *
 * Реализация W3C Referrer Policy (аналог dom/security/ReferrerInfo.cpp
 * в Mozilla Firefox):
 *   - Перечисление всех 8 стандартных политик + Empty
 *   - Разбор заголовка Referrer-Policy по §8.1 (последний валидный токен)
 *   - Разбор <meta> токенов (включая legacy never/always/default/origin-when-crossorigin)
 *   - Очистка URL для Referrer (StripUrlForReferrer)
 *   - Вычисление политики Referrer для перехода (ComputeReferrer)
 */
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace security {

// Политика передачи заголовка Referer.
enum class ReferrerPolicy : uint8_t {
  Empty = 0,
  NoReferrer,
  NoReferrerWhenDowngrade,
  Origin,
  OriginWhenCrossOrigin,
  SameOrigin,
  StrictOrigin,
  StrictOriginWhenCrossOrigin,
  UnsafeUrl,
};

// Строковое имя токена стандартной политики.
std::string_view ReferrerPolicyToString(ReferrerPolicy policy) noexcept;

// Разбор токена политики; при allowLegacyTokens = true допускаются устаревшие токены
// <meta> (never, always, default, origin-when-crossorigin).
ReferrerPolicy ParseReferrerPolicyToken(std::string_view token,
                                         bool allowLegacyTokens = false) noexcept;

// Разбор значения заголовка Referrer-Policy по W3C §8.1:
// разделение по ',', выбор ПОСЛЕДНЕГО валидного токена (Empty если валидных нет).
ReferrerPolicy ParseReferrerPolicyHeader(std::string_view headerValue) noexcept;

// Очистка URL для использования в заголовке Referer:
// удаляет userinfo@ и #fragment, для не-HTTP(S) схем возвращает пустую строку,
// при originOnly = true возвращает "scheme://host[:port]/",
// при превышении 4096 байт обрезает до origin (как в Firefox).
std::string StripUrlForReferrer(std::string_view url, bool originOnly);

// Вычисление значения заголовка Referer для перехода documentUrl -> targetUrl
// согласно заданной политике (при Empty применяется дефолт Firefox StrictOriginWhenCrossOrigin).
std::string ComputeReferrer(
    std::string_view documentUrl,
    std::string_view targetUrl,
    ReferrerPolicy policy = ReferrerPolicy::StrictOriginWhenCrossOrigin);

}  // namespace security
