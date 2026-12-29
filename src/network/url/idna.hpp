/* MPL 2.0 - network/url
 *
 * Перевод netwerk/base/idna_glue/src/lib.rs и реализация RFC 3492 (Punycode)
 * + UTS #46 (IDNA) на чистом C++20 без внешних зависимостей.
 * Обеспечивает преобразование доменных имён между Unicode (UTF-8),
 * Punycode (xn--) и ASCII-формой для URL-хостов.
 */
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace network::url {

// Точная проверка запрещённых символов домена по WHATWG URL Standard
// (translation of is_forbidden_domain_code_point из idna_glue/src/lib.rs).
bool IsForbiddenDomainCodePoint(unsigned char b);

// Декодирование UTF-8 в последовательность Unicode code points.
// Возвращает false при некорректной последовательности, переполнении,
// суррогатах или code point > U+10FFFF.
bool Utf8ToCodepoints(std::string_view input, std::vector<uint32_t>& out);

// Кодирование последовательности Unicode code points в UTF-8.
void CodepointsToUtf8(const std::vector<uint32_t>& cps, std::string& out);

// RFC 3492 Punycode: кодирование UTF-8 строки в ASCII Punycode без префикса
// "xn--". Возвращает false при ошибке UTF-8 или целочисленном переполнении.
bool PunycodeEncode(std::string_view input, std::string& output);

// RFC 3492 Punycode: декодирование ASCII Punycode (без префикса "xn--")
// в UTF-8 строку. Возвращает false при недопустимых символах, переполнении
// или недопустимых code points.
bool PunycodeDecode(std::string_view input, std::string& output);

// translation of mozilla_net_domain_to_ascii_impl / DomainToAscii:
// UTS #46 преобразование доменного имени в каноническую ASCII-форму (xn--).
// Если allow_any_glyphful_ascii == false, применяется URL deny list Gecko.
// Возвращает false при некорректном домене (NS_ERROR_MALFORMED_URI).
bool DomainToAscii(std::string_view input, std::string& output,
                   bool allow_any_glyphful_ascii = false);

// translation of mozilla_net_domain_to_unicode_impl / DomainToUnicode:
// Декодирует Punycode-метки xn-- в Unicode UTF-8 и проверяет валидность.
bool DomainToUnicode(std::string_view input, std::string& output,
                     bool allow_any_glyphful_ascii = false);

// translation of mozilla_net_domain_to_display_impl / DomainToDisplay:
// Аналог DomainToUnicode для отображения пользователю (декодирует ACE-метки).
bool DomainToDisplay(std::string_view input, std::string& output,
                     bool allow_any_glyphful_ascii = false);

// translation of mozilla_net_domain_to_display_and_ascii_impl:
// Percent-декодирует вход, затем возвращает одновременно Unicode-отображение
// и ASCII-форму домена (используется при разборе URL в nsStandardURL).
bool DomainToDisplayAndAscii(std::string_view input,
                             std::string& display_out,
                             std::string& ascii_out);

// translation of mozilla_net_recover_keyword_from_punycode:
// Декодирует xn-- метки в исходные Unicode-символы для восстановления
// поисковых запросов.
void RecoverKeywordFromPunycode(std::string_view input, std::string& output);

// Percent-декодирование байтовой строки (%XX -> байт); некорректные
// последовательности копируются как есть.
void PercentDecode(std::string_view input, std::string& output);

}  // namespace network::url
