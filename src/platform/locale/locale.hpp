/* MPL 2.0 - platform/locale
 *
 * Разбор, канонизация и согласование языковых тегов BCP-47 (RFC 5646) и
 * согласование списков языков (RFC 4647 Lookup/Filtering, Accept-Language).
 */
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace platform {

// Структурированное представление канонического языкового тега BCP-47.
struct Locale {
  std::string language;                  // ISO 639 (нижний регистр, напр. "en", "ru")
  std::string script;                    // ISO 15924 (Title-case, напр. "Latn", "Cyrl")
  std::string region;                    // ISO 3166-1 alpha-2 / UN M.49 (UPPER, напр. "US", "RU", "419")
  std::vector<std::string> variants;     // Варианты (нижний регистр, отсортированы и уникальны)
  std::vector<std::string> extensions;   // Расширения (синглтоны + подтеги, канонический регистр)

  // Разбирает тег BCP-47; возвращает std::nullopt для синтаксически неверных тегов.
  static std::optional<Locale> Parse(std::string_view aTag);

  // Проверяет корректность синтаксиса языкового тега BCP-47.
  static bool IsValid(std::string_view aTag);

  // Канонизирует тег (регистр подтегов, сортировка и дедупликация вариантов).
  static std::optional<std::string> Canonicalize(std::string_view aTag);

  // Возвращает каноническую строку тега.
  std::string ToCanonicalString() const;

  // Проверка на пустой язык.
  bool Empty() const noexcept { return language.empty(); }

  // Базовый тег без вариантов и расширений ("lang[-Script][-REGION]").
  std::string BaseTag() const;

  // RFC 4647 Lookup: проверяет, является ли `this` лучшим совпадением для `aDesired`.
  bool Matches(const Locale& aDesired) const noexcept;

  // Уровень совпадения (0 — нет, 1 — только язык, 2 — язык+регион или скрипт,
  // 3 — язык+скрипт+регион, 4 — точное совпадение всех подтегов).
  int MatchScore(const Locale& aDesired) const noexcept;

  bool operator==(const Locale& aOther) const noexcept;
  bool operator!=(const Locale& aOther) const noexcept { return !(*this == aOther); }
  bool operator<(const Locale& aOther) const noexcept;
};

// Согласование списка запрошенных локалей со списком доступных локалей
// (RFC 4647). Возвращает уникальные доступные локали в порядке предпочтения;
// если ни одна не совпала и задана `aDefaultLocale`, добавляет её в конец.
std::vector<Locale> NegotiateLanguages(const std::vector<Locale>& aRequested,
                                       const std::vector<Locale>& aAvailable,
                                       const std::optional<Locale>& aDefaultLocale = std::nullopt);

// Удобная перегрузка согласования по строковым тегам.
std::vector<std::string> NegotiateLanguages(const std::vector<std::string>& aRequested,
                                            const std::vector<std::string>& aAvailable,
                                            std::string_view aDefaultLocale = "");

// Разбирает значение HTTP-заголовка Accept-Language (с учётом q-весов, q=0 отбрасывается)
// в упорядоченный список языковых тегов.
std::vector<std::string> ParseAcceptLanguage(std::string_view aHeader);

// Согласует заголовок Accept-Language с доступными тегами и возвращает лучший
// канонический тег (или aDefaultLocale, если совпадений нет).
std::string NegotiateAcceptLanguage(std::string_view aAcceptLanguageHeader,
                                    const std::vector<std::string>& aAvailableTags,
                                    std::string_view aDefaultLocale = "en-US");

}  // namespace platform
