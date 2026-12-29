/* MPL 2.0 - js/intl_and_modern_builtins
 *
 * Расширенная стандартная библиотека SpiderMonkey (аналог js/src/builtin/intl/,
 * WeakMapObject.cpp, ArrayBufferObject.cpp, DataViewObject.cpp и
 * StructuredClone.cpp из Mozilla Firefox):
 *   - Intl (getCanonicalLocales, NumberFormat, DateTimeFormat, Collator, PluralRules)
 *     на базе BCP-47 парсера и согласователя platform::Locale (src/platform/locale/)
 *   - ArrayBuffer и DataView (все 16 методов чтения/записи с big/little-endian)
 *   - WeakMap и WeakSet со строгой проверкой объектности ключей
 *   - structuredClone() с поддержкой циклических ссылок и всех встроенных типов
 *   - ES2021–2023 дополнения: Object.hasOwn, Array/String.prototype.at,
 *     String.prototype.replaceAll, AggregateError и DOMException
 */
#pragma once

namespace js {

class Runtime;

// Устанавливает Intl, ArrayBuffer, DataView, WeakMap/WeakSet, structuredClone и ES2022+ методы.
void InstallIntlAndModernBuiltins(Runtime& rt);

}  // namespace js
