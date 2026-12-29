/* MPL 2.0 - network/mime
 *
 * Реализация сигнатурного MIME-сниффера (WHATWG MIME Sniffing Standard,
 * nsUnknownDecoder.cpp) и таблицы MIME-типов по расширениям
 * (nsExternalHelperAppService.cpp).
 */

#include "network/mime/mime_sniffer.hpp"

#include <algorithm>
#include <cstring>

namespace network::mime {
namespace {

inline bool EqualsCaseInsensitive(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    unsigned char ca = static_cast<unsigned char>(a[i]);
    unsigned char cb = static_cast<unsigned char>(b[i]);
    if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca + 32);
    if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb + 32);
    if (ca != cb) return false;
  }
  return true;
}

inline bool HasPrefixBytes(const uint8_t* data, size_t len, const uint8_t* sig,
                           size_t sigLen) {
  return len >= sigLen && std::memcmp(data, sig, sigLen) == 0;
}

inline bool HasPrefixAsciiNoCase(std::string_view text,
                                 std::string_view prefix) {
  if (text.size() < prefix.size()) return false;
  return EqualsCaseInsensitive(text.substr(0, prefix.size()), prefix);
}

inline bool ContainsCaseInsensitive(std::string_view haystack,
                                    std::string_view needle) {
  if (needle.empty() || haystack.size() < needle.size()) return false;
  for (size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
    if (EqualsCaseInsensitive(haystack.substr(i, needle.size()), needle)) {
      return true;
    }
  }
  return false;
}

// Проверка на whitespace-байты (TAB, LF, FF, CR, SPACE) по WHATWG.
inline bool IsHtmlWhitespace(uint8_t b) {
  return b == 0x09u || b == 0x0Au || b == 0x0Cu || b == 0x0Du || b == 0x20u;
}

// Проверка, что данные выглядят как текст (без NUL-байтов в начале).
bool LooksLikeText(const uint8_t* data, size_t len) {
  const size_t checkLen = std::min<size_t>(len, 512u);
  for (size_t i = 0; i < checkLen; ++i) {
    if (data[i] == 0x00u) return false;
  }
  return true;
}

// Сниффинг HTML по сигнатурам тегов WHATWG MIME Sniffing §6.1.
bool LooksLikeHtml(const std::string_view text, std::string& outMime) {
  // Пропускаем ведущие пробелы.
  size_t pos = 0;
  while (pos < text.size() &&
         IsHtmlWhitespace(static_cast<uint8_t>(text[pos]))) {
    ++pos;
  }
  std::string_view trimmed = text.substr(pos);

  static constexpr std::string_view kHtmlTags[] = {
      "<!doctype html", "<html",       "<head",  "<script", "<iframe",
      "<h1",            "<div",        "<font",  "<table",  "<a ",
      "<style",         "<title",      "<b",     "<body",   "<br",
      "<p",
  };

  for (std::string_view tag : kHtmlTags) {
    if (HasPrefixAsciiNoCase(trimmed, tag)) {
      // Тег <a>, <b>, <p> должен начинаться с пробела или границы тега.
      if ((tag == "<a " || tag == "<b" || tag == "<p") &&
          trimmed.size() == tag.size() && tag != "<a ") {
        // <b и <p в конце строки допустимы как теги
      }
      outMime = "text/html";
      return true;
    }
  }
  return false;
}

// Сниффинг XML / SVG по начальному фрагменту.
bool LooksLikeXmlOrSvg(const std::string_view text, std::string& outMime) {
  size_t pos = 0;
  while (pos < text.size() &&
         IsHtmlWhitespace(static_cast<uint8_t>(text[pos]))) {
    ++pos;
  }
  std::string_view trimmed = text.substr(pos);
  if (HasPrefixAsciiNoCase(trimmed, "<?xml")) {
    if (ContainsCaseInsensitive(trimmed.substr(0, 512u), "<svg")) {
      outMime = "image/svg+xml";
    } else {
      outMime = "text/xml";
    }
    return true;
  }
  if (HasPrefixAsciiNoCase(trimmed, "<svg")) {
    outMime = "image/svg+xml";
    return true;
  }
  return false;
}

// Определяет тип внутри ZIP-архива по списку имён файлов (OOXML / ODF / EPUB).
std::string SniffZipSubtype(const uint8_t* data, size_t len) {
  // Ищем маркеры имён файлов в начале/оглавлении архива (до 4096 байт).
  const size_t scanLen = std::min<size_t>(len, 4096u);
  const std::string_view view(reinterpret_cast<const char*>(data), scanLen);
  if (ContainsCaseInsensitive(view, "mimetypeapplication/epub+zip")) {
    return "application/epub+zip";
  }
  if (ContainsCaseInsensitive(view, "application/vnd.oasis.opendocument.text")) {
    return "application/vnd.oasis.opendocument.text";
  }
  if (ContainsCaseInsensitive(view,
                              "application/vnd.oasis.opendocument.spreadsheet")) {
    return "application/vnd.oasis.opendocument.spreadsheet";
  }
  if (ContainsCaseInsensitive(
          view, "application/vnd.oasis.opendocument.presentation")) {
    return "application/vnd.oasis.opendocument.presentation";
  }
  if (ContainsCaseInsensitive(view, "[Content_Types].xml")) {
    if (ContainsCaseInsensitive(view, "word/")) {
      return "application/vnd.openxmlformats-officedocument.wordprocessingml."
             "document";
    }
    if (ContainsCaseInsensitive(view, "xl/")) {
      return "application/vnd.openxmlformats-officedocument.spreadsheetml."
             "sheet";
    }
    if (ContainsCaseInsensitive(view, "ppt/")) {
      return "application/vnd.openxmlformats-officedocument.presentationml."
             "presentation";
    }
    return "application/zip";
  }
  if (ContainsCaseInsensitive(view, "META-INF/MANIFEST.MF") &&
      ContainsCaseInsensitive(view, ".class")) {
    return "application/java-archive";
  }
  return "application/zip";
}

// Определяет DocType внутри EBML/WebM (1A 45 DF A3).
std::string SniffEbmlSubtype(const uint8_t* data, size_t len) {
  const size_t scanLen = std::min<size_t>(len, 256u);
  const std::string_view view(reinterpret_cast<const char*>(data), scanLen);
  if (ContainsCaseInsensitive(view, "webm")) {
    return "video/webm";
  }
  if (ContainsCaseInsensitive(view, "matroska")) {
    return "video/x-matroska";
  }
  return "video/webm";
}

// Определяет аудио/видео кодек внутри Ogg-контейнера (OggS).
std::string SniffOggSubtype(const uint8_t* data, size_t len) {
  const size_t scanLen = std::min<size_t>(len, 256u);
  const std::string_view view(reinterpret_cast<const char*>(data), scanLen);
  if (ContainsCaseInsensitive(view, "OpusHead")) {
    return "audio/ogg";
  }
  if (ContainsCaseInsensitive(view, "vorbis")) {
    return "audio/ogg";
  }
  if (ContainsCaseInsensitive(view, "theora")) {
    return "video/ogg";
  }
  return "application/ogg";
}

// Разбор ISO BMFF ftyp brand (MP4 / QuickTime / M4A / 3GP / AVIF / HEIC).
std::string SniffIsoBmffSubtype(const uint8_t* data, size_t len) {
  if (len < 12) return "video/mp4";
  const std::string_view brand(reinterpret_cast<const char*>(data + 8), 4);
  if (brand == "qt  ") return "video/quicktime";
  if (brand == "M4A " || brand == "M4B " || brand == "M4P " || brand == "F4A " ||
      brand == "F4B ") {
    return "audio/mp4";
  }
  if (brand == "avif" || brand == "avis") return "image/avif";
  if (brand == "heic" || brand == "heix" || brand == "mif1" || brand == "msf1") {
    return "image/heic";
  }
  if (brand == "3gp4" || brand == "3gp5" || brand == "3gp6" || brand == "3g2a") {
    return "video/3gpp";
  }
  if (brand == "M4V " || brand == "F4V " || brand == "mp41" || brand == "mp42" ||
      brand == "isom" || brand == "iso2" || brand == "iso5" || brand == "avc1" ||
      brand == "dash" || brand == "msnv") {
    return "video/mp4";
  }
  return "video/mp4";
}

// Удаление параметров после ';' из подсказки Content-Type.
std::string NormalizeHint(std::string_view hint) {
  const size_t semi = hint.find(';');
  std::string_view base = (semi == std::string_view::npos)
                              ? hint
                              : hint.substr(0, semi);
  while (!base.empty() && base.front() == ' ') base.remove_prefix(1);
  while (!base.empty() && base.back() == ' ') base.remove_suffix(1);
  std::string out(base);
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
  }
  return out;
}

}  // namespace

SniffResult SniffMimeTypeDetailed(const uint8_t* data, size_t len,
                                  std::string_view hint_mime) {
  const std::string hint = NormalizeHint(hint_mime);
  const bool hintIsWeak =
      hint.empty() || hint == kOctetStream || hint == "text/plain" ||
      hint == "application/x-unknown-content-type" || hint == "content/unknown";

  if (data == nullptr || len == 0) {
    return {hint.empty() ? std::string(kOctetStream) : hint, false};
  }

  // 1. Сигнатуры изображений.
  {
    // PNG: 89 50 4E 47 0D 0A 1A 0A
    static constexpr uint8_t kPng[] = {0x89, 0x50, 0x4E, 0x47,
                                       0x0D, 0x0A, 0x1A, 0x0A};
    if (HasPrefixBytes(data, len, kPng, sizeof(kPng))) {
      return {"image/png", true};
    }

    // JPEG: FF D8 FF
    if (len >= 3 && data[0] == 0xFFu && data[1] == 0xD8u && data[2] == 0xFFu) {
      return {"image/jpeg", true};
    }

    // GIF: "GIF87a" или "GIF89a"
    if (len >= 6 && (std::memcmp(data, "GIF87a", 6) == 0 ||
                     std::memcmp(data, "GIF89a", 6) == 0)) {
      return {"image/gif", true};
    }

    // WebP / WAV / AVI (RIFF....XXXX)
    if (len >= 12 && std::memcmp(data, "RIFF", 4) == 0) {
      if (std::memcmp(data + 8, "WEBP", 4) == 0) {
        return {"image/webp", true};
      }
      if (std::memcmp(data + 8, "WAVE", 4) == 0) {
        return {"audio/wav", true};
      }
      if (std::memcmp(data + 8, "AVI ", 4) == 0) {
        return {"video/x-msvideo", true};
      }
    }

    // BMP: "BM" (и размер файла >= 14 байт структуры).
    if (len >= 14 && data[0] == 'B' && data[1] == 'M') {
      return {"image/bmp", true};
    }

    // ICO (00 00 01 00) / CUR (00 00 02 00).
    if (len >= 4 && data[0] == 0x00u && data[1] == 0x00u &&
        data[2] == 0x01u && data[3] == 0x00u) {
      return {"image/x-icon", true};
    }
    if (len >= 4 && data[0] == 0x00u && data[1] == 0x00u &&
        data[2] == 0x02u && data[3] == 0x00u) {
      return {"image/x-icon", true};
    }

    // TIFF: II*\0 (little-endian) или MM\0* (big-endian).
    if (len >= 4 && ((data[0] == 'I' && data[1] == 'I' && data[2] == 0x2Au &&
                      data[3] == 0x00u) ||
                     (data[0] == 'M' && data[1] == 'M' && data[2] == 0x00u &&
                      data[3] == 0x2Au))) {
      return {"image/tiff", true};
    }

    // AIFF: FORM....AIFF / AIFC
    if (len >= 12 && std::memcmp(data, "FORM", 4) == 0 &&
        (std::memcmp(data + 8, "AIFF", 4) == 0 ||
         std::memcmp(data + 8, "AIFC", 4) == 0)) {
      return {"audio/aiff", true};
    }
  }

  // 2. Документы и архивы.
  {
    // PDF: "%PDF-"
    if (len >= 5 && std::memcmp(data, "%PDF-", 5) == 0) {
      return {"application/pdf", true};
    }

    // WebAssembly: "\0asm"
    if (len >= 4 && data[0] == 0x00u && data[1] == 'a' && data[2] == 's' &&
        data[3] == 'm') {
      return {"application/wasm", true};
    }

    // ZIP: 50 4B 03 04 / 05 06 / 07 08
    if (len >= 4 && data[0] == 0x50u && data[1] == 0x4Bu &&
        ((data[2] == 0x03u && data[3] == 0x04u) ||
         (data[2] == 0x05u && data[3] == 0x06u) ||
         (data[2] == 0x07u && data[3] == 0x08u))) {
      return {SniffZipSubtype(data, len), true};
    }

    // GZIP: 1F 8B 08
    if (len >= 3 && data[0] == 0x1Fu && data[1] == 0x8Bu && data[2] == 0x08u) {
      return {"application/gzip", true};
    }

    // BZIP2: "BZh"
    if (len >= 3 && data[0] == 'B' && data[1] == 'Z' && data[2] == 'h') {
      return {"application/x-bzip2", true};
    }

    // XZ: FD 37 7A 58 5A 00
    static constexpr uint8_t kXz[] = {0xFD, 0x37, 0x7A, 0x58, 0x5A, 0x00};
    if (HasPrefixBytes(data, len, kXz, sizeof(kXz))) {
      return {"application/x-xz", true};
    }

    // Zstandard: 28 B5 2F FD
    static constexpr uint8_t kZstd[] = {0x28, 0xB5, 0x2F, 0xFD};
    if (HasPrefixBytes(data, len, kZstd, sizeof(kZstd))) {
      return {"application/zstd", true};
    }

    // 7-Zip: 37 7A BC AF 27 1C
    static constexpr uint8_t k7z[] = {0x37, 0x7A, 0xBC, 0xAF, 0x27, 0x1C};
    if (HasPrefixBytes(data, len, k7z, sizeof(k7z))) {
      return {"application/x-7z-compressed", true};
    }

    // RAR: 52 61 72 21 1A 07
    static constexpr uint8_t kRar[] = {0x52, 0x61, 0x72, 0x21, 0x1A, 0x07};
    if (HasPrefixBytes(data, len, kRar, sizeof(kRar))) {
      return {"application/vnd.rar", true};
    }
  }

  // 3. Аудио и видео контейнеры.
  {
    // FLAC: "fLaC"
    if (len >= 4 && std::memcmp(data, "fLaC", 4) == 0) {
      return {"audio/flac", true};
    }

    // MP3: ID3-заголовок или sync-фрейм FF FB / FF F3 / FF F2.
    if (len >= 3 && std::memcmp(data, "ID3", 3) == 0) {
      return {"audio/mpeg", true};
    }
    if (len >= 2 && data[0] == 0xFFu &&
        (data[1] == 0xFBu || data[1] == 0xF3u || data[1] == 0xF2u)) {
      return {"audio/mpeg", true};
    }

    // OGG: "OggS"
    if (len >= 4 && std::memcmp(data, "OggS", 4) == 0) {
      return {SniffOggSubtype(data, len), true};
    }

    // EBML / WebM / Matroska: 1A 45 DF A3
    static constexpr uint8_t kEbml[] = {0x1Au, 0x45u, 0xDFu, 0xA3u};
    if (HasPrefixBytes(data, len, kEbml, sizeof(kEbml))) {
      return {SniffEbmlSubtype(data, len), true};
    }

    // ISO BMFF: ....ftyp
    if (len >= 8 && std::memcmp(data + 4, "ftyp", 4) == 0) {
      return {SniffIsoBmffSubtype(data, len), true};
    }

    // FLV: "FLV" + version 0x01
    if (len >= 4 && data[0] == 'F' && data[1] == 'L' && data[2] == 'V' &&
        data[3] == 0x01u) {
      return {"video/x-flv", true};
    }
  }

  // 4. Если подсказка была не слабой (конкретный MIME), сохраняем её,
  //    как это делает WHATWG MIME Sniffing Standard §7 при отсутствии
  //    противоречащей сигнатуры.
  if (!hintIsWeak) {
    return {hint, false};
  }

  // 5. Текстовый/HTML/XML/BOM-сниффинг.
  // Учёт BOM UTF-8 (EF BB BF).
  const uint8_t* textPtr = data;
  size_t textLen = len;
  bool hasUtf16 = false;
  if (len >= 3 && data[0] == 0xEFu && data[1] == 0xBBu && data[2] == 0xBFu) {
    textPtr += 3;
    textLen -= 3;
  } else if (len >= 2 &&
             ((data[0] == 0xFEu && data[1] == 0xFFu) ||
              (data[0] == 0xFFu && data[1] == 0xFEu))) {
    hasUtf16 = true;
  }

  if (hasUtf16) {
    return {"text/plain", false};
  }

  if (!LooksLikeText(textPtr, textLen)) {
    return {std::string(kOctetStream), false};
  }

  const std::string_view text(reinterpret_cast<const char*>(textPtr), textLen);
  std::string detected;
  if (LooksLikeHtml(text, detected)) {
    return {detected, false};
  }
  if (LooksLikeXmlOrSvg(text, detected)) {
    return {detected, false};
  }

  return {hint.empty() ? std::string("text/plain") : hint, false};
}

std::string SniffMimeType(std::string_view data, std::string_view hint_mime) {
  return SniffMimeTypeDetailed(
             reinterpret_cast<const uint8_t*>(data.data()), data.size(),
             hint_mime)
      .mime_type;
}

std::string GuessMimeTypeFromExtension(std::string_view path_or_ext) {
  if (path_or_ext.empty()) return kOctetStream;

  // Отрезаем query/fragment, если передан URL.
  const size_t cut = path_or_ext.find_first_of("?#");
  std::string_view path = (cut == std::string_view::npos)
                              ? path_or_ext
                              : path_or_ext.substr(0, cut);

  // Отрезаем имя файла после последнего '/'.
  const size_t slash = path.rfind('/');
  if (slash != std::string_view::npos) {
    path = path.substr(slash + 1);
  }

  std::string ext;
  if (!path.empty() && path.front() == '.') {
    // Передано непосредственно расширение, например ".html".
    ext.assign(path.substr(1));
  } else {
    const size_t dot = path.rfind('.');
    if (dot == std::string_view::npos || dot + 1 >= path.size()) {
      return kOctetStream;
    }
    ext.assign(path.substr(dot + 1));
  }
  if (ext.empty()) return kOctetStream;

  for (char& c : ext) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
  }

  // Карта расширений (70+ типов из nsExternalHelperAppService.cpp и WHATWG).
  struct ExtEntry {
    const char* ext;
    const char* mime;
  };
  static constexpr ExtEntry kTable[] = {
      // HTML / XML / CSS / JS / JSON
      {"html", "text/html"},
      {"htm", "text/html"},
      {"shtml", "text/html"},
      {"xhtml", "application/xhtml+xml"},
      {"xht", "application/xhtml+xml"},
      {"xml", "text/xml"},
      {"xsl", "text/xml"},
      {"xslt", "text/xml"},
      {"xsd", "text/xml"},
      {"rss", "application/rss+xml"},
      {"atom", "application/atom+xml"},
      {"css", "text/css"},
      {"js", "text/javascript"},
      {"mjs", "text/javascript"},
      {"cjs", "text/javascript"},
      {"json", "application/json"},
      {"map", "application/json"},
      {"webmanifest", "application/manifest+json"},
      {"wasm", "application/wasm"},
      // Текст и данные
      {"txt", "text/plain"},
      {"text", "text/plain"},
      {"log", "text/plain"},
      {"ini", "text/plain"},
      {"cfg", "text/plain"},
      {"conf", "text/plain"},
      {"md", "text/plain"},
      {"markdown", "text/plain"},
      {"csv", "text/csv"},
      {"tsv", "text/tab-separated-values"},
      {"vtt", "text/vtt"},
      {"ics", "text/calendar"},
      {"rtf", "application/rtf"},
      {"vcf", "text/vcard"},
      {"srt", "text/plain"},
      // Изображения
      {"png", "image/png"},
      {"apng", "image/apng"},
      {"jpg", "image/jpeg"},
      {"jpeg", "image/jpeg"},
      {"jpe", "image/jpeg"},
      {"jfif", "image/jpeg"},
      {"gif", "image/gif"},
      {"webp", "image/webp"},
      {"bmp", "image/bmp"},
      {"ico", "image/x-icon"},
      {"cur", "image/x-icon"},
      {"tif", "image/tiff"},
      {"tiff", "image/tiff"},
      {"svg", "image/svg+xml"},
      {"svgz", "image/svg+xml"},
      {"avif", "image/avif"},
      {"heic", "image/heic"},
      {"heif", "image/heif"},
      {"jxl", "image/jxl"},
      // Аудио
      {"mp3", "audio/mpeg"},
      {"ogg", "audio/ogg"},
      {"oga", "audio/ogg"},
      {"opus", "audio/ogg"},
      {"wav", "audio/wav"},
      {"flac", "audio/flac"},
      {"m4a", "audio/mp4"},
      {"aac", "audio/aac"},
      {"weba", "audio/webm"},
      {"mid", "audio/midi"},
      {"midi", "audio/midi"},
      {"aif", "audio/aiff"},
      {"aiff", "audio/aiff"},
      {"wma", "audio/x-ms-wma"},
      // Видео
      {"mp4", "video/mp4"},
      {"m4v", "video/mp4"},
      {"webm", "video/webm"},
      {"ogv", "video/ogg"},
      {"mov", "video/quicktime"},
      {"avi", "video/x-msvideo"},
      {"mkv", "video/x-matroska"},
      {"mpeg", "video/mpeg"},
      {"mpg", "video/mpeg"},
      {"3gp", "video/3gpp"},
      {"flv", "video/x-flv"},
      {"ts", "video/mp2t"},
      {"wmv", "video/x-ms-wmv"},
      // Шрифты
      {"woff", "font/woff"},
      {"woff2", "font/woff2"},
      {"ttf", "font/ttf"},
      {"otf", "font/otf"},
      {"eot", "application/vnd.ms-fontobject"},
      // Документы, архивы и бинарные форматы
      {"pdf", "application/pdf"},
      {"zip", "application/zip"},
      {"gz", "application/gzip"},
      {"tgz", "application/gzip"},
      {"bz2", "application/x-bzip2"},
      {"xz", "application/x-xz"},
      {"zst", "application/zstd"},
      {"7z", "application/x-7z-compressed"},
      {"rar", "application/vnd.rar"},
      {"tar", "application/x-tar"},
      {"doc", "application/msword"},
      {"docx",
       "application/vnd.openxmlformats-officedocument.wordprocessingml."
       "document"},
      {"xls", "application/vnd.ms-excel"},
      {"xlsx",
       "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet"},
      {"ppt", "application/vnd.ms-powerpoint"},
      {"pptx",
       "application/vnd.openxmlformats-officedocument.presentationml."
       "presentation"},
      {"odt", "application/vnd.oasis.opendocument.text"},
      {"ods", "application/vnd.oasis.opendocument.spreadsheet"},
      {"odp", "application/vnd.oasis.opendocument.presentation"},
      {"epub", "application/epub+zip"},
      {"jar", "application/java-archive"},
      {"bin", "application/octet-stream"},
      {"exe", "application/octet-stream"},
      {"dll", "application/octet-stream"},
      {"dmg", "application/octet-stream"},
  };

  for (const auto& entry : kTable) {
    if (ext == entry.ext) {
      return entry.mime;
    }
  }
  return kOctetStream;
}

}  // namespace network::mime
