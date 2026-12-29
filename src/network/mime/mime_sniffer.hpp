/* MPL 2.0 - network/mime
 *
 * Перевод логики определения MIME-типов из:
 *   - netwerk/streamconv/converters/nsUnknownDecoder.cpp (WHATWG MIME Sniffing)
 *   - uriloader/exthandler/nsExternalHelperAppService.cpp (карта расширений)
 * Реализует сигнатурное определение MIME по байтам содержимого и словарь
 * типов по расширениям имён файлов/путей URL.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace network::mime {

// Результат содержимого-сниффера (WHATWG MIME Sniffing Standard).
struct SniffResult {
  std::string mime_type;
  bool authoritative = false;
};

// translation of nsUnknownDecoder::DetermineContentType / WHATWG SniffMimeType:
// Определяет MIME-тип по ведущим байтам `data` с учётом подсказки из
// заголовка Content-Type `hint_mime`.
std::string SniffMimeType(std::string_view data,
                          std::string_view hint_mime = "");

// Расширенная версия с флагом авторитетности сигнатуры.
SniffResult SniffMimeTypeDetailed(const uint8_t* data, size_t len,
                                  std::string_view hint_mime = "");

// translation of nsExternalHelperAppService::GetTypeFromExtension:
// Определяет MIME-тип по расширению файла или пути/URL (срезает query/ref и
// приводит расширение к нижнему регистру). По умолчанию возвращает
// "application/octet-stream".
std::string GuessMimeTypeFromExtension(std::string_view path_or_ext);

// Возвращает MIME-тип для неизвестного или пустого входа.
constexpr const char* kOctetStream = "application/octet-stream";

}  // namespace network::mime
