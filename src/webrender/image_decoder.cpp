/* MPL 2.0 - webrender/image_decoder
 *
 * Реализация декодеров PNG (zlib + фильтры Sub/Up/Average/Paeth),
 * GIF (LZW), BMP, PPM и SVG для image/decoders/ в Firefox-CPP.
 */
#include "webrender/image_decoder.hpp"

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <sstream>

#include "webrender/swgl.hpp"

namespace webrender::image {

namespace {

uint32_t ReadBe32(const uint8_t* p) noexcept {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) |
         static_cast<uint32_t>(p[3]);
}

uint16_t ReadLe16(const uint8_t* p) noexcept {
  return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t ReadLe32(const uint8_t* p) noexcept {
  return static_cast<uint32_t>(p[0]) |
         (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

uint8_t PaethPredictor(uint8_t a, uint8_t b, uint8_t c) noexcept {
  int p = static_cast<int>(a) + static_cast<int>(b) - static_cast<int>(c);
  int pa = std::abs(p - static_cast<int>(a));
  int pb = std::abs(p - static_cast<int>(b));
  int pc = std::abs(p - static_cast<int>(c));
  if (pa <= pb && pa <= pc) return a;
  if (pb <= pc) return b;
  return c;
}

std::string Base64DecodeBytes(std::string_view in) {
  auto val = [](unsigned char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
  };
  std::string out;
  uint32_t buf = 0;
  int bits = 0;
  for (unsigned char c : in) {
    if (c == '=' || std::isspace(c)) continue;
    int v = val(c);
    if (v < 0) continue;
    buf = (buf << 6) | static_cast<uint32_t>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<char>((buf >> bits) & 0xFF));
    }
  }
  return out;
}

std::string UrlDecodePercent(std::string_view in) {
  auto hex = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  std::string out;
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] == '%' && i + 2 < in.size()) {
      int hi = hex(in[i + 1]), lo = hex(in[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    out.push_back(in[i]);
  }
  return out;
}

ColorF ParseSvgColor(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
  if (s.empty() || s == "none" || s == "transparent") return ColorF::transparent();
  if (s[0] == '#') {
    auto hexDigit = [](char c) -> int {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return c - 'a' + 10;
      if (c >= 'A' && c <= 'F') return c - 'A' + 10;
      return 0;
    };
    if (s.size() == 4) {
      uint8_t r = static_cast<uint8_t>(hexDigit(s[1]) * 17);
      uint8_t g = static_cast<uint8_t>(hexDigit(s[2]) * 17);
      uint8_t b = static_cast<uint8_t>(hexDigit(s[3]) * 17);
      return ColorF::fromU8(r, g, b);
    }
    if (s.size() >= 7) {
      uint8_t r = static_cast<uint8_t>((hexDigit(s[1]) << 4) | hexDigit(s[2]));
      uint8_t g = static_cast<uint8_t>((hexDigit(s[3]) << 4) | hexDigit(s[4]));
      uint8_t b = static_cast<uint8_t>((hexDigit(s[5]) << 4) | hexDigit(s[6]));
      return ColorF::fromU8(r, g, b);
    }
  }
  if (s == "red") return ColorF::fromU8(255, 0, 0);
  if (s == "green") return ColorF::fromU8(0, 128, 0);
  if (s == "lime") return ColorF::fromU8(0, 255, 0);
  if (s == "blue") return ColorF::fromU8(0, 0, 255);
  if (s == "white") return ColorF::white();
  if (s == "black") return ColorF::black();
  if (s == "orange") return ColorF::fromU8(255, 165, 0);
  if (s == "yellow") return ColorF::fromU8(255, 255, 0);
  if (s == "purple") return ColorF::fromU8(128, 0, 128);
  return ColorF::black();
}

std::string ExtractXmlAttr(std::string_view tag, std::string_view attr) {
  std::string needle = std::string(attr) + "=";
  size_t searchFrom = 0;
  size_t pos = std::string_view::npos;
  while ((pos = tag.find(needle, searchFrom)) != std::string_view::npos) {
    if (pos == 0 || std::isspace(static_cast<unsigned char>(tag[pos - 1]))) {
      break;
    }
    searchFrom = pos + 1;
  }
  if (pos == std::string_view::npos) return "";
  size_t p = pos + needle.size();
  if (p >= tag.size()) return "";
  char q = tag[p];
  if (q == '"' || q == '\'') {
    ++p;
    size_t end = tag.find(q, p);
    return end == std::string_view::npos ? "" : std::string(tag.substr(p, end - p));
  }
  size_t end = p;
  while (end < tag.size() && !std::isspace(static_cast<unsigned char>(tag[end])) &&
         tag[end] != '>' && tag[end] != '/') {
    ++end;
  }
  return std::string(tag.substr(p, end - p));
}

}  // namespace

ImageFormat SniffImageFormat(const uint8_t* data, size_t size) noexcept {
  if (!data || size < 4) return ImageFormat::Unknown;
  if (size >= 8 && data[0] == 137 && data[1] == 'P' && data[2] == 'N' &&
      data[3] == 'G' && data[4] == 13 && data[5] == 10 && data[6] == 26 &&
      data[7] == 10) {
    return ImageFormat::Png;
  }
  if (size >= 6 && std::memcmp(data, "GIF87a", 6) == 0) return ImageFormat::Gif;
  if (size >= 6 && std::memcmp(data, "GIF89a", 6) == 0) return ImageFormat::Gif;
  if (data[0] == 'B' && data[1] == 'M') return ImageFormat::Bmp;
  if (data[0] == 'P' && (data[1] == '6' || data[1] == '3')) return ImageFormat::Ppm;
  std::string_view head(reinterpret_cast<const char*>(data),
                        std::min<size_t>(size, 256));
  if (head.find("<svg") != std::string_view::npos) return ImageFormat::Svg;
  return ImageFormat::Unknown;
}

//-----------------------------------------------------------------------------
// PNG Декодер (RFC 2083: IHDR + PLTE + tRNS + IDAT + фильтры + zlib inflate)
//-----------------------------------------------------------------------------

std::optional<DecodedImage> DecodePng(const uint8_t* data, size_t size) {
  if (SniffImageFormat(data, size) != ImageFormat::Png) return std::nullopt;

  uint32_t width = 0, height = 0;
  uint8_t bitDepth = 0, colorType = 0, interlace = 0;
  bool hasIhdr = false;
  std::vector<uint8_t> palette;
  std::vector<uint8_t> trns;
  std::vector<uint8_t> idat;

  size_t pos = 8;
  while (pos + 12 <= size) {
    uint32_t chunkLen = ReadBe32(data + pos);
    const char* type = reinterpret_cast<const char*>(data + pos + 4);
    pos += 8;
    if (pos + chunkLen + 4 > size) return std::nullopt;
    const uint8_t* cdata = data + pos;

    if (std::memcmp(type, "IHDR", 4) == 0 && chunkLen >= 13) {
      width = ReadBe32(cdata);
      height = ReadBe32(cdata + 4);
      bitDepth = cdata[8];
      colorType = cdata[9];
      interlace = cdata[12];
      hasIhdr = true;
    } else if (std::memcmp(type, "PLTE", 4) == 0) {
      palette.assign(cdata, cdata + chunkLen);
    } else if (std::memcmp(type, "tRNS", 4) == 0) {
      trns.assign(cdata, cdata + chunkLen);
    } else if (std::memcmp(type, "IDAT", 4) == 0) {
      idat.insert(idat.end(), cdata, cdata + chunkLen);
    } else if (std::memcmp(type, "IEND", 4) == 0) {
      break;
    }
    pos += chunkLen + 4;
  }

  if (!hasIhdr || width == 0 || height == 0 || width > 8192 || height > 8192 ||
      bitDepth != 8 || interlace != 0 || idat.empty()) {
    return std::nullopt;
  }

  size_t channels = 0;
  switch (colorType) {
    case 0: channels = 1; break;  // Grayscale
    case 2: channels = 3; break;  // RGB
    case 3: channels = 1; break;  // Indexed (PLTE)
    case 4: channels = 2; break;  // Grayscale + Alpha
    case 6: channels = 4; break;  // RGBA
    default: return std::nullopt;
  }

  size_t stride = static_cast<size_t>(width) * channels;
  size_t expectedRaw = static_cast<size_t>(height) * (stride + 1);
  std::vector<uint8_t> raw(expectedRaw);

  uLongf destLen = static_cast<uLongf>(raw.size());
  int zres = uncompress(raw.data(), &destLen, idat.data(),
                        static_cast<uLong>(idat.size()));
  if (zres != Z_OK || destLen < expectedRaw) return std::nullopt;

  // Снятие PNG-фильтров сканирующих строк (None, Sub, Up, Average, Paeth)
  std::vector<uint8_t> recon(static_cast<size_t>(height) * stride, 0);
  const size_t bpp = channels;
  for (uint32_t y = 0; y < height; ++y) {
    uint8_t filter = raw[static_cast<size_t>(y) * (stride + 1)];
    const uint8_t* srcRow = raw.data() + static_cast<size_t>(y) * (stride + 1) + 1;
    uint8_t* dstRow = recon.data() + static_cast<size_t>(y) * stride;
    const uint8_t* prevRow = (y > 0) ? (recon.data() + static_cast<size_t>(y - 1) * stride) : nullptr;

    for (size_t i = 0; i < stride; ++i) {
      uint8_t a = (i >= bpp) ? dstRow[i - bpp] : 0;
      uint8_t b = prevRow ? prevRow[i] : 0;
      uint8_t c = (prevRow && i >= bpp) ? prevRow[i - bpp] : 0;
      uint8_t x = srcRow[i];
      switch (filter) {
        case 0: dstRow[i] = x; break;
        case 1: dstRow[i] = static_cast<uint8_t>(x + a); break;
        case 2: dstRow[i] = static_cast<uint8_t>(x + b); break;
        case 3: dstRow[i] = static_cast<uint8_t>(x + ((static_cast<int>(a) + b) >> 1)); break;
        case 4: dstRow[i] = static_cast<uint8_t>(x + PaethPredictor(a, b, c)); break;
        default: return std::nullopt;
      }
    }
  }

  DecodedImage img;
  img.format = ImageFormat::Png;
  img.width = static_cast<int>(width);
  img.height = static_cast<int>(height);
  img.rgba.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);

  for (uint32_t y = 0; y < height; ++y) {
    const uint8_t* row = recon.data() + static_cast<size_t>(y) * stride;
    for (uint32_t x = 0; x < width; ++x) {
      size_t outIdx = (static_cast<size_t>(y) * width + x) * 4;
      if (colorType == 6) {
        std::memcpy(img.rgba.data() + outIdx, row + x * 4, 4);
      } else if (colorType == 2) {
        img.rgba[outIdx + 0] = row[x * 3 + 0];
        img.rgba[outIdx + 1] = row[x * 3 + 1];
        img.rgba[outIdx + 2] = row[x * 3 + 2];
        img.rgba[outIdx + 3] = 255;
      } else if (colorType == 0) {
        img.rgba[outIdx + 0] = img.rgba[outIdx + 1] = img.rgba[outIdx + 2] = row[x];
        img.rgba[outIdx + 3] = 255;
      } else if (colorType == 4) {
        img.rgba[outIdx + 0] = img.rgba[outIdx + 1] = img.rgba[outIdx + 2] = row[x * 2];
        img.rgba[outIdx + 3] = row[x * 2 + 1];
      } else if (colorType == 3) {
        size_t pi = static_cast<size_t>(row[x]);
        if (pi * 3 + 2 < palette.size()) {
          img.rgba[outIdx + 0] = palette[pi * 3 + 0];
          img.rgba[outIdx + 1] = palette[pi * 3 + 1];
          img.rgba[outIdx + 2] = palette[pi * 3 + 2];
          img.rgba[outIdx + 3] = (pi < trns.size()) ? trns[pi] : 255;
        }
      }
    }
  }
  return img;
}

//-----------------------------------------------------------------------------
// GIF87a/GIF89a Декодер (настоящая LZW-декомпрессия)
//-----------------------------------------------------------------------------

std::optional<DecodedImage> DecodeGif(const uint8_t* data, size_t size) {
  if (SniffImageFormat(data, size) != ImageFormat::Gif || size < 14) {
    return std::nullopt;
  }
  uint16_t screenW = ReadLe16(data + 6);
  uint16_t screenH = ReadLe16(data + 8);
  uint8_t packed = data[10];
  if (screenW == 0 || screenH == 0 || screenW > 4096 || screenH > 4096) {
    return std::nullopt;
  }

  size_t pos = 13;
  std::vector<uint8_t> gct;
  if (packed & 0x80) {
    size_t gctSize = 3U * (1U << ((packed & 0x07) + 1));
    if (pos + gctSize > size) return std::nullopt;
    gct.assign(data + pos, data + pos + gctSize);
    pos += gctSize;
  }

  int transparentIdx = -1;
  while (pos < size) {
    uint8_t intro = data[pos++];
    if (intro == 0x3B) break;  // Trailer
    if (intro == 0x21) {       // Extension
      if (pos >= size) break;
      uint8_t label = data[pos++];
      if (label == 0xF9 && pos + 5 <= size && data[pos] == 4) {
        uint8_t gceFlags = data[pos + 1];
        if (gceFlags & 0x01) transparentIdx = data[pos + 4];
      }
      while (pos < size) {
        uint8_t sz = data[pos++];
        if (sz == 0) break;
        pos += sz;
      }
      continue;
    }
    if (intro == 0x2C) {  // Image Descriptor (первый кадр)
      if (pos + 9 > size) return std::nullopt;
      uint16_t left = ReadLe16(data + pos);
      uint16_t top = ReadLe16(data + pos + 2);
      uint16_t imgW = ReadLe16(data + pos + 4);
      uint16_t imgH = ReadLe16(data + pos + 6);
      uint8_t imgPacked = data[pos + 8];
      pos += 9;

      const std::vector<uint8_t>* palette = &gct;
      std::vector<uint8_t> lct;
      if (imgPacked & 0x80) {
        size_t lctSize = 3U * (1U << ((imgPacked & 0x07) + 1));
        if (pos + lctSize > size) return std::nullopt;
        lct.assign(data + pos, data + pos + lctSize);
        palette = &lct;
        pos += lctSize;
      }
      if (pos >= size) return std::nullopt;
      uint8_t minCodeSize = data[pos++];
      if (minCodeSize < 2 || minCodeSize > 11) return std::nullopt;

      // Собираем подблоки LZW-потока
      std::vector<uint8_t> lzwStream;
      while (pos < size) {
        uint8_t subLen = data[pos++];
        if (subLen == 0) break;
        if (pos + subLen > size) return std::nullopt;
        lzwStream.insert(lzwStream.end(), data + pos, data + pos + subLen);
        pos += subLen;
      }

      // LZW декодер
      const uint16_t clearCode = static_cast<uint16_t>(1U << minCodeSize);
      const uint16_t eoiCode = static_cast<uint16_t>(clearCode + 1);
      uint8_t codeSize = static_cast<uint8_t>(minCodeSize + 1);
      std::vector<std::vector<uint8_t>> dict;
      auto resetDict = [&]() {
        dict.clear();
        dict.reserve(4096);
        for (uint16_t c = 0; c < clearCode; ++c) {
          dict.push_back({static_cast<uint8_t>(c)});
        }
        dict.push_back({});  // clearCode
        dict.push_back({});  // eoiCode
        codeSize = static_cast<uint8_t>(minCodeSize + 1);
      };
      resetDict();

      size_t bitPos = 0;
      auto readCode = [&]() -> int {
        if (bitPos + codeSize > lzwStream.size() * 8) return -1;
        uint32_t val = 0;
        for (uint8_t b = 0; b < codeSize; ++b) {
          size_t bp = bitPos + b;
          if ((lzwStream[bp >> 3] >> (bp & 7)) & 1) val |= (1U << b);
        }
        bitPos += codeSize;
        return static_cast<int>(val);
      };

      std::vector<uint8_t> indices;
      indices.reserve(static_cast<size_t>(imgW) * imgH);
      int prevCode = -1;
      while (true) {
        int code = readCode();
        if (code < 0 || code == eoiCode) break;
        if (code == clearCode) {
          resetDict();
          prevCode = -1;
          continue;
        }
        std::vector<uint8_t> entry;
        if (static_cast<size_t>(code) < dict.size()) {
          entry = dict[static_cast<size_t>(code)];
        } else if (static_cast<size_t>(code) == dict.size() && prevCode >= 0) {
          entry = dict[static_cast<size_t>(prevCode)];
          entry.push_back(entry[0]);
        } else {
          break;
        }
        indices.insert(indices.end(), entry.begin(), entry.end());
        if (prevCode >= 0 && dict.size() < 4096) {
          auto newEntry = dict[static_cast<size_t>(prevCode)];
          newEntry.push_back(entry[0]);
          dict.push_back(std::move(newEntry));
          if (dict.size() == (1U << codeSize) && codeSize < 12) ++codeSize;
        }
        prevCode = code;
      }

      DecodedImage img;
      img.format = ImageFormat::Gif;
      img.width = screenW;
      img.height = screenH;
      img.rgba.assign(static_cast<size_t>(screenW) * screenH * 4, 0);
      for (uint16_t y = 0; y < imgH; ++y) {
        for (uint16_t x = 0; x < imgW; ++x) {
          size_t si = static_cast<size_t>(y) * imgW + x;
          if (si >= indices.size()) continue;
          int dx = left + x, dy = top + y;
          if (dx >= screenW || dy >= screenH) continue;
          uint8_t ci = indices[si];
          if (static_cast<int>(ci) == transparentIdx) continue;
          size_t pi = static_cast<size_t>(ci) * 3;
          if (pi + 2 < palette->size()) {
            size_t di = (static_cast<size_t>(dy) * screenW + dx) * 4;
            img.rgba[di + 0] = (*palette)[pi + 0];
            img.rgba[di + 1] = (*palette)[pi + 1];
            img.rgba[di + 2] = (*palette)[pi + 2];
            img.rgba[di + 3] = 255;
          }
        }
      }
      return img;
    }
  }
  return std::nullopt;
}

//-----------------------------------------------------------------------------
// BMP Декодер (24/32-bit BI_RGB)
//-----------------------------------------------------------------------------

std::optional<DecodedImage> DecodeBmp(const uint8_t* data, size_t size) {
  if (SniffImageFormat(data, size) != ImageFormat::Bmp || size < 54) {
    return std::nullopt;
  }
  uint32_t dataOffset = ReadLe32(data + 10);
  int32_t w = static_cast<int32_t>(ReadLe32(data + 18));
  int32_t rawH = static_cast<int32_t>(ReadLe32(data + 22));
  uint16_t bpp = ReadLe16(data + 28);
  uint32_t comp = ReadLe32(data + 30);
  bool topDown = (rawH < 0);
  int32_t h = std::abs(rawH);

  if (w <= 0 || h <= 0 || w > 8192 || h > 8192 || (bpp != 24 && bpp != 32) ||
      comp != 0) {
    return std::nullopt;
  }
  size_t bytesPerPx = bpp / 8;
  size_t rowStride = ((static_cast<size_t>(w) * bytesPerPx + 3) / 4) * 4;
  if (dataOffset + rowStride * static_cast<size_t>(h) > size) return std::nullopt;

  DecodedImage img;
  img.format = ImageFormat::Bmp;
  img.width = w;
  img.height = h;
  img.rgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
  for (int y = 0; y < h; ++y) {
    int srcRow = topDown ? y : (h - 1 - y);
    const uint8_t* s = data + dataOffset + static_cast<size_t>(srcRow) * rowStride;
    for (int x = 0; x < w; ++x) {
      size_t di = (static_cast<size_t>(y) * static_cast<size_t>(w) +
                   static_cast<size_t>(x)) * 4;
      img.rgba[di + 0] = s[x * bytesPerPx + 2];
      img.rgba[di + 1] = s[x * bytesPerPx + 1];
      img.rgba[di + 2] = s[x * bytesPerPx + 0];
      img.rgba[di + 3] = (bpp == 32) ? s[x * bytesPerPx + 3] : 255;
    }
  }
  return img;
}

//-----------------------------------------------------------------------------
// PPM Декодер (P6 binary)
//-----------------------------------------------------------------------------

std::optional<DecodedImage> DecodePpm(const uint8_t* data, size_t size) {
  if (SniffImageFormat(data, size) != ImageFormat::Ppm || size < 11) {
    return std::nullopt;
  }
  const bool isBinary = (data[1] == '6');
  const bool isAscii = (data[1] == '3');
  if (!isBinary && !isAscii) return std::nullopt;
  size_t pos = 2;
  auto nextToken = [&]() -> std::string {
    while (pos < size) {
      if (data[pos] == '#') {
        while (pos < size && data[pos] != '\n') ++pos;
      } else if (std::isspace(data[pos])) {
        ++pos;
      } else {
        break;
      }
    }
    size_t st = pos;
    while (pos < size && !std::isspace(data[pos])) ++pos;
    return std::string(reinterpret_cast<const char*>(data + st), pos - st);
  };

  int w = std::atoi(nextToken().c_str());
  int h = std::atoi(nextToken().c_str());
  int maxVal = std::atoi(nextToken().c_str());
  if (w <= 0 || h <= 0 || w > 8192 || h > 8192 || maxVal <= 0 || maxVal > 255 ||
      pos >= size) {
    return std::nullopt;
  }

  DecodedImage img;
  img.format = ImageFormat::Ppm;
  img.width = w;
  img.height = h;
  const size_t pxCount = static_cast<size_t>(w) * static_cast<size_t>(h);
  img.rgba.resize(pxCount * 4);

  if (isBinary) {
    ++pos;  // один пробельный байт после maxVal
    size_t need = pxCount * 3;
    if (pos + need > size) return std::nullopt;
    for (size_t i = 0; i < pxCount; ++i) {
      img.rgba[i * 4 + 0] = data[pos + i * 3 + 0];
      img.rgba[i * 4 + 1] = data[pos + i * 3 + 1];
      img.rgba[i * 4 + 2] = data[pos + i * 3 + 2];
      img.rgba[i * 4 + 3] = 255;
    }
  } else {
    for (size_t i = 0; i < pxCount; ++i) {
      std::string rs = nextToken();
      std::string gs = nextToken();
      std::string bs = nextToken();
      if (rs.empty() || gs.empty() || bs.empty()) return std::nullopt;
      img.rgba[i * 4 + 0] = static_cast<uint8_t>(std::clamp(std::atoi(rs.c_str()) * 255 / maxVal, 0, 255));
      img.rgba[i * 4 + 1] = static_cast<uint8_t>(std::clamp(std::atoi(gs.c_str()) * 255 / maxVal, 0, 255));
      img.rgba[i * 4 + 2] = static_cast<uint8_t>(std::clamp(std::atoi(bs.c_str()) * 255 / maxVal, 0, 255));
      img.rgba[i * 4 + 3] = 255;
    }
  }
  return img;
}

//-----------------------------------------------------------------------------
// Векторный SVG растеризатор (<svg>, <rect>, <circle>, <ellipse>)
//-----------------------------------------------------------------------------

std::optional<DecodedImage> DecodeSvg(std::string_view svgXml,
                                      int defaultW, int defaultH) {
  auto svgPos = svgXml.find("<svg");
  if (svgPos == std::string_view::npos) return std::nullopt;
  auto svgEnd = svgXml.find('>', svgPos);
  if (svgEnd == std::string_view::npos) return std::nullopt;

  std::string_view rootTag = svgXml.substr(svgPos, svgEnd - svgPos + 1);
  int w = defaultW;
  int h = defaultH;
  if (auto ws = ExtractXmlAttr(rootTag, "width"); !ws.empty()) {
    int pw = std::atoi(ws.c_str());
    if (pw > 0 && pw <= 4096) w = pw;
  }
  if (auto hs = ExtractXmlAttr(rootTag, "height"); !hs.empty()) {
    int ph = std::atoi(hs.c_str());
    if (ph > 0 && ph <= 4096) h = ph;
  }

  swgl::Framebuffer fb(w, h);
  fb.clear(ColorF::transparent());

  size_t pos = svgEnd + 1;
  while (pos < svgXml.size()) {
    size_t lt = svgXml.find('<', pos);
    if (lt == std::string_view::npos) break;
    size_t gt = svgXml.find('>', lt);
    if (gt == std::string_view::npos) break;
    std::string_view tag = svgXml.substr(lt, gt - lt + 1);
    pos = gt + 1;

    if (tag.rfind("<rect", 0) == 0) {
      float x = std::strtof(ExtractXmlAttr(tag, "x").c_str(), nullptr);
      float y = std::strtof(ExtractXmlAttr(tag, "y").c_str(), nullptr);
      float rw = std::strtof(ExtractXmlAttr(tag, "width").c_str(), nullptr);
      float rh = std::strtof(ExtractXmlAttr(tag, "height").c_str(), nullptr);
      float rx = std::strtof(ExtractXmlAttr(tag, "rx").c_str(), nullptr);
      std::string fillStr = ExtractXmlAttr(tag, "fill");
      ColorF col = fillStr.empty() ? ColorF::black() : ParseSvgColor(fillStr);
      swgl::FillRect(fb, {x, y, rw, rh}, col, BorderRadius::uniform(rx), {});
    } else if (tag.rfind("<circle", 0) == 0) {
      float cx = std::strtof(ExtractXmlAttr(tag, "cx").c_str(), nullptr);
      float cy = std::strtof(ExtractXmlAttr(tag, "cy").c_str(), nullptr);
      float r = std::strtof(ExtractXmlAttr(tag, "r").c_str(), nullptr);
      std::string fillStr = ExtractXmlAttr(tag, "fill");
      ColorF col = fillStr.empty() ? ColorF::black() : ParseSvgColor(fillStr);
      swgl::FillRect(fb, {cx - r, cy - r, r * 2.0f, r * 2.0f}, col,
                     BorderRadius::uniform(r), {});
    } else if (tag.rfind("<ellipse", 0) == 0) {
      float cx = std::strtof(ExtractXmlAttr(tag, "cx").c_str(), nullptr);
      float cy = std::strtof(ExtractXmlAttr(tag, "cy").c_str(), nullptr);
      float rx = std::strtof(ExtractXmlAttr(tag, "rx").c_str(), nullptr);
      float ry = std::strtof(ExtractXmlAttr(tag, "ry").c_str(), nullptr);
      std::string fillStr = ExtractXmlAttr(tag, "fill");
      ColorF col = fillStr.empty() ? ColorF::black() : ParseSvgColor(fillStr);
      if (rx > 0.0f && ry > 0.0f && col.a > 0.001f) {
        int x0 = std::max(0, static_cast<int>(std::floor(cx - rx)));
        int y0 = std::max(0, static_cast<int>(std::floor(cy - ry)));
        int x1 = std::min(w, static_cast<int>(std::ceil(cx + rx)));
        int y1 = std::min(h, static_cast<int>(std::ceil(cy + ry)));
        for (int py = y0; py < y1; ++py) {
          float dy = (static_cast<float>(py) + 0.5f - cy) / ry;
          for (int px = x0; px < x1; ++px) {
            float dx = (static_cast<float>(px) + 0.5f - cx) / rx;
            if (dx * dx + dy * dy <= 1.0f) {
              fb.blendPixel(px, py, col);
            }
          }
        }
      }
    } else if (tag.rfind("<line", 0) == 0) {
      float x1 = std::strtof(ExtractXmlAttr(tag, "x1").c_str(), nullptr);
      float y1 = std::strtof(ExtractXmlAttr(tag, "y1").c_str(), nullptr);
      float x2 = std::strtof(ExtractXmlAttr(tag, "x2").c_str(), nullptr);
      float y2 = std::strtof(ExtractXmlAttr(tag, "y2").c_str(), nullptr);
      std::string strokeStr = ExtractXmlAttr(tag, "stroke");
      float sw = std::strtof(ExtractXmlAttr(tag, "stroke-width").c_str(), nullptr);
      if (sw <= 0.0f) sw = 1.0f;
      ColorF col = strokeStr.empty() ? ColorF::black() : ParseSvgColor(strokeStr);
      float dist = std::hypot(x2 - x1, y2 - y1);
      int steps = std::max(1, static_cast<int>(std::ceil(dist * 2.0f)));
      float half = sw * 0.5f;
      for (int s = 0; s <= steps; ++s) {
        float t = static_cast<float>(s) / static_cast<float>(steps);
        float px = x1 + (x2 - x1) * t;
        float py = y1 + (y2 - y1) * t;
        swgl::FillRect(fb, {px - half, py - half, sw, sw}, col, {}, {});
      }
    }
  }

  DecodedImage img;
  img.format = ImageFormat::Svg;
  img.width = w;
  img.height = h;
  img.rgba = fb.pixels();
  return img;
}

std::optional<DecodedImage> DecodeImage(const uint8_t* data, size_t size) {
  switch (SniffImageFormat(data, size)) {
    case ImageFormat::Png: return DecodePng(data, size);
    case ImageFormat::Gif: return DecodeGif(data, size);
    case ImageFormat::Bmp: return DecodeBmp(data, size);
    case ImageFormat::Ppm: return DecodePpm(data, size);
    case ImageFormat::Svg:
      return DecodeSvg(std::string_view(reinterpret_cast<const char*>(data), size));
    default:
      return std::nullopt;
  }
}

std::optional<DecodedImage> DecodeImage(std::string_view bytes) {
  return DecodeImage(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
}

std::optional<DecodedImage> DecodeDataUri(std::string_view dataUri) {
  if (dataUri.rfind("data:", 0) != 0) return std::nullopt;
  auto comma = dataUri.find(',');
  if (comma == std::string_view::npos) return std::nullopt;
  std::string_view meta = dataUri.substr(5, comma - 5);
  std::string_view payload = dataUri.substr(comma + 1);
  if (meta.find(";base64") != std::string_view::npos) {
    std::string decoded = Base64DecodeBytes(payload);
    return DecodeImage(decoded);
  }
  std::string decoded = UrlDecodePercent(payload);
  return DecodeImage(decoded);
}

}  // namespace webrender::image
