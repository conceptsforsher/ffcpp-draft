/* MPL 2.0 - network/url
 *
 * Перевод netwerk/base/nsEscape.h и netwerk/base/nsEscape.cpp.
 * Содержит битовые маски контекстного percent-кодирования компонентов URL,
 * а также функции EscapeCount, EscapeURL, UnescapeURL и EscapeHtml.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace network::url {

// Битовые маски экранирования, соответствующие netwerk/base/nsEscape.h.
// Флаги контекста (EscScheme .. EscMinimal) задают, какие символы считаются
// безопасными в конкретной части URL; флаги-модификаторы меняют поведение.
constexpr uint32_t EscAlwaysCopy = 1u << 0;
constexpr uint32_t EscForced = 1u << 1;
constexpr uint32_t EscOnlyASCII = 1u << 2;
constexpr uint32_t EscOnlyNonASCII = 1u << 3;
constexpr uint32_t EscColon = 1u << 4;
constexpr uint32_t EscSkipControl = 1u << 5;
constexpr uint32_t EscSpaces = 1u << 6;

// Контекстные маски компонентов URL.
constexpr uint32_t EscScheme = 1u << 7;
constexpr uint32_t EscUsername = 1u << 8;
constexpr uint32_t EscPassword = 1u << 9;
constexpr uint32_t EscHost = 1u << 10;
constexpr uint32_t EscDirectory = 1u << 11;
constexpr uint32_t EscFileBaseName = 1u << 12;
constexpr uint32_t EscFileExtension = 1u << 13;
constexpr uint32_t EscQuery = 1u << 14;
constexpr uint32_t EscRef = 1u << 15;
constexpr uint32_t EscMinimal = 1u << 16;

// translation of nsEscapeCount:
// Возвращает точную длину результата EscapeURL без выделения памяти.
size_t EscapeCount(std::string_view str, uint32_t mask);

// translation of nsEscape / EscapeURL:
// Выполняет percent-кодирование фрагмента URL в соответствии с маской Gecko.
std::string EscapeURL(std::string_view str, uint32_t mask);
void EscapeURL(std::string_view str, uint32_t mask, std::string& out);

// translation of nsUnescapeCount / nsUnescape / UnescapeURL:
// Декодирует %XX-последовательности; при mask & EscOnlyASCII декодирует
// только %-последовательности для ASCII-байтов (< 0x80), при
// mask & EscOnlyNonASCII — только для не-ASCII (>= 0x80).
size_t UnescapeCount(std::string_view str, uint32_t mask = 0);
std::string UnescapeURL(std::string_view str, uint32_t mask = 0);
void UnescapeURL(std::string_view str, uint32_t mask, std::string& out);

// translation of nsEscapeHTML:
// Экранирует символы &, <, >, " и ' для безопасной вставки в HTML.
void EscapeHtml(std::string_view str, std::string& out);
std::string EscapeHtml(std::string_view str);

}  // namespace network::url
