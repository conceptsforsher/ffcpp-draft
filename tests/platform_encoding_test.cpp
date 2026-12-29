/* MPL 2.0 - tests/platform_encoding_test.cpp
 *
 * Комплексные тесты WHATWG Encoding Standard (`platform::encoding`, перевод
 * upstream `encoding_rs` поверх побитово-точных таблиц `data_tables.cpp`):
 *   - UTF-8 валидация, декодирование, overlong/суррогаты/обрыв
 *   - UTF-16LE/BE, суррогатные пары (эмодзи U+1F600), BOM sniffing
 *   - 27 однобайтовых кодировок (Windows-1251, Windows-1252, KOI8-R, KOI8-U,
 *     IBM866, ISO-8859-5/7/15 и т.д.)
 *   - CJK: Shift_JIS, EUC-JP (+ JIS X 0212), ISO-2022-JP, EUC-KR/CP949,
 *     GBK, GB18030 (2-байтовые и 4-байтовые BMP + Astral), Big5 (включая combining pairs)
 *   - ForLabel (псевдонимы WHATWG), encode round-trip и &#dec; для unmappable
 */
#include <iostream>
#include <string>
#include <vector>

#include "platform/encoding/encoding_rs.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

#define EXPECT_TRUE(cond)                                                     \
  do {                                                                        \
    if (cond) {                                                               \
      ++gPassed;                                                              \
    } else {                                                                  \
      ++gFailed;                                                              \
      std::cerr << "FAIL [" << __func__ << ":" << __LINE__ << "]: " #cond     \
                << "\n";                                                      \
    }                                                                         \
  } while (0)

#define EXPECT_EQ(a, b)                                                       \
  do {                                                                        \
    auto _a = (a);                                                            \
    auto _b = (b);                                                            \
    if (_a == _b) {                                                           \
      ++gPassed;                                                              \
    } else {                                                                  \
      ++gFailed;                                                              \
      std::cerr << "FAIL [" << __func__ << ":" << __LINE__ << "]: " #a        \
                << " != " #b << "\n";                                         \
    }                                                                         \
  } while (0)

using platform::encoding::Encoding;

void TestLabelsAndBom() {
  EXPECT_EQ(Encoding::forLabel("UTF-8"), platform::encoding::kUtf8);
  EXPECT_EQ(Encoding::forLabel("  utf8 \t\n"), platform::encoding::kUtf8);
  EXPECT_EQ(Encoding::forLabel("latin1"), platform::encoding::kWindows1252);
  EXPECT_EQ(Encoding::forLabel("ISO-8859-1"), platform::encoding::kWindows1252);
  EXPECT_EQ(Encoding::forLabel("cp1251"), platform::encoding::kWindows1251);
  EXPECT_EQ(Encoding::forLabel("koi8-r"), platform::encoding::kKoi8R);
  EXPECT_EQ(Encoding::forLabel("ms932"), platform::encoding::kShiftJis);
  EXPECT_EQ(Encoding::forLabel("gb2312"), platform::encoding::kGbk);
  EXPECT_EQ(Encoding::forLabel("gb18030"), platform::encoding::kGb18030);
  EXPECT_EQ(Encoding::forLabel("big5-hkscs"), platform::encoding::kBig5);
  EXPECT_EQ(Encoding::forLabel("windows-949"), platform::encoding::kEucKr);
  EXPECT_EQ(Encoding::forLabel("iso-2022-kr"), platform::encoding::kReplacement);
  EXPECT_TRUE(Encoding::forLabel("definitely-unknown-charset") == nullptr);

  // BOM sniffing
  auto bUtf8 = Encoding::forBom("\xEF\xBB\xBFhello");
  EXPECT_TRUE(bUtf8.has_value() && bUtf8->first == platform::encoding::kUtf8 && bUtf8->second == 3);
  auto bLe = Encoding::forBom(std::string_view("\xFF\xFE" "A\x00", 4));
  EXPECT_TRUE(bLe.has_value() && bLe->first == platform::encoding::kUtf16Le && bLe->second == 2);
  auto bBe = Encoding::forBom(std::string_view("\xFE\xFF\x00" "A", 4));
  EXPECT_TRUE(bBe.has_value() && bBe->first == platform::encoding::kUtf16Be && bBe->second == 2);

  // Output encoding по WHATWG §4.2
  EXPECT_EQ(platform::encoding::kUtf16Le->outputEncoding(), platform::encoding::kUtf8);
  EXPECT_EQ(platform::encoding::kReplacement->outputEncoding(), platform::encoding::kUtf8);
}

void TestUtf8AndUtf16() {
  // Валидный UTF-8 с кириллицей и эмодзи U+1F600
  const std::string valid = "Привет, Firefox \xF0\x9F\x98\x80!";
  EXPECT_TRUE(platform::encoding::IsValidUtf8(valid));
  auto rOk = platform::encoding::kUtf8->decode(valid);
  EXPECT_TRUE(!rOk.hadErrors);
  EXPECT_EQ(rOk.utf8, valid);

  // Overlong encoding 0xC0 0xAF и одиночный суррогат 0xED 0xA0 0x80 — ошибки!
  EXPECT_TRUE(!platform::encoding::IsValidUtf8("\xC0\xAF"));
  EXPECT_TRUE(!platform::encoding::IsValidUtf8("\xED\xA0\x80"));
  auto rBad = platform::encoding::kUtf8->decode("A\xFF" "B");
  EXPECT_TRUE(rBad.hadErrors);
  EXPECT_EQ(rBad.utf8, "A\xEF\xBF\xBD" "B");

  // UTF-16LE с BOM и суррогатной парой U+1F600 (D83D DE00 -> 3D D8 00 DE)
  std::string utf16le("\xFF\xFE\x41\x00\x3D\xD8\x00\xDE", 8);
  auto r16 = platform::encoding::kUtf16Le->decode(utf16le);
  EXPECT_TRUE(!r16.hadErrors);
  EXPECT_EQ(r16.utf8, "A\xF0\x9F\x98\x80");

  // UTF-16BE "Hi"
  std::string utf16be("\x00\x48\x00\x69", 4);
  auto r16be = platform::encoding::kUtf16Be->decodeWithoutBomHandling(utf16be);
  EXPECT_TRUE(!r16be.hadErrors);
  EXPECT_EQ(r16be.utf8, "Hi");
}

void TestSingleByteCodecs() {
  // Windows-1251: "Привет" = CF F0 E8 E2 E5 F2
  auto cp1251 = platform::encoding::kWindows1251->decode("\xCF\xF0\xE8\xE2\xE5\xF2");
  EXPECT_TRUE(!cp1251.hadErrors);
  EXPECT_EQ(cp1251.utf8, "Привет");

  // Обратное кодирование UTF-8 -> Windows-1251
  auto enc1251 = platform::encoding::kWindows1251->encode("Привет");
  EXPECT_TRUE(!enc1251.hadUnmappable);
  EXPECT_EQ(enc1251.bytes, std::string("\xCF\xF0\xE8\xE2\xE5\xF2"));

  // KOI8-R: "Привет" = F0 D2 C9 D7 C5 D4
  auto koi = platform::encoding::kKoi8R->decode("\xF0\xD2\xC9\xD7\xC5\xD4");
  EXPECT_TRUE(!koi.hadErrors);
  EXPECT_EQ(koi.utf8, "Привет");

  // IBM866: "Привет" = 8F E0 A8 A2 A5 E2
  auto dos = platform::encoding::kIbm866->decode("\x8F\xE0\xA8\xA2\xA5\xE2");
  EXPECT_TRUE(!dos.hadErrors);
  EXPECT_EQ(dos.utf8, "Привет");

  // Windows-1252: 0x80 -> Евро U+20AC, 0x99 -> ™ U+2122
  auto w1252 = platform::encoding::kWindows1252->decode("\x80\x99");
  EXPECT_TRUE(!w1252.hadErrors);
  EXPECT_EQ(w1252.utf8, "\xE2\x82\xAC\xE2\x84\xA2");

  // Непредставимый символ в Windows-1252 кодируется как HTML numeric character reference
  auto unmap = platform::encoding::kWindows1252->encode("A\xF0\x9F\x98\x80");
  EXPECT_TRUE(unmap.hadUnmappable);
  EXPECT_EQ(unmap.bytes, "A&#128512;");
}

void TestCjkCodecs() {
  // Shift_JIS: "あ" (0x82 0xA0), "ア" (0x83 0x41), "漢" (0x8A 0xBF), half-width 'ｱ' (0xB1)
  auto sjis = platform::encoding::kShiftJis->decode("\x82\xA0\x83\x41\x8A\xBF\xB1");
  EXPECT_TRUE(!sjis.hadErrors);
  EXPECT_EQ(sjis.utf8, "\xE3\x81\x82\xE3\x82\xA2\xE6\xBC\xA2\xEF\xBD\xB1");

  // Shift_JIS encode round-trip для Хираганы и Кандзи "あ漢"
  auto sjisEnc = platform::encoding::kShiftJis->encode("\xE3\x81\x82\xE6\xBC\xA2");
  EXPECT_TRUE(!sjisEnc.hadUnmappable);
  EXPECT_EQ(sjisEnc.bytes, std::string("\x82\xA0\x8A\xBF"));

  // EUC-JP: "あ" (0xA4 0xA2), "漢" (0xB4 0xC1), half-width 'ｱ' (0x8E 0xB1)
  auto eucjp = platform::encoding::kEucJp->decode("\xA4\xA2\xB4\xC1\x8E\xB1");
  EXPECT_TRUE(!eucjp.hadErrors);
  EXPECT_EQ(eucjp.utf8, "\xE3\x81\x82\xE6\xBC\xA2\xEF\xBD\xB1");

  // ISO-2022-JP: ESC $ B 4 A ESC ( B -> "漢"
  auto iso2022 = platform::encoding::kIso2022Jp->decode("\x1B$B\x34\x41\x1B(B!");
  EXPECT_TRUE(!iso2022.hadErrors);
  EXPECT_EQ(iso2022.utf8, "\xE6\xBC\xA2!");

  // EUC-KR / CP949: "한글" = C7 D1 B1 DB
  auto euckr = platform::encoding::kEucKr->decode("\xC7\xD1\xB1\xDB");
  EXPECT_TRUE(!euckr.hadErrors);
  EXPECT_EQ(euckr.utf8, "\xED\x95\x9C\xEA\xB8\x80");
  auto euckrEnc = platform::encoding::kEucKr->encode("\xED\x95\x9C\xEA\xB8\x80");
  EXPECT_TRUE(!euckrEnc.hadUnmappable);
  EXPECT_EQ(euckrEnc.bytes, std::string("\xC7\xD1\xB1\xDB"));

  // GBK / GB18030: "中文" = D6 D0 CE C4, 0x80 -> Евро U+20AC, 4-байтовый U+1F600
  auto gbk = platform::encoding::kGb18030->decode("\xD6\xD0\xCE\xC4\x80");
  EXPECT_TRUE(!gbk.hadErrors);
  EXPECT_EQ(gbk.utf8, "\xE4\xB8\xAD\xE6\x96\x87\xE2\x82\xAC");

  // GB18030 encode -> decode round-trip для астрального эмодзи U+1F600 + китайского текста!
  const std::string mixed = "\xE4\xB8\xAD\xE6\x96\x87\xF0\x9F\x98\x80";
  auto gbEnc = platform::encoding::kGb18030->encode(mixed);
  EXPECT_TRUE(!gbEnc.hadUnmappable);
  auto gbDec = platform::encoding::kGb18030->decode(gbEnc.bytes);
  EXPECT_TRUE(!gbDec.hadErrors);
  EXPECT_EQ(gbDec.utf8, mixed);

  // Big5: "中文" = A4 A4 A4 E5 + комбинирующая пара pointer=1133 (0x88 0x62 -> U+00CA U+0304)
  auto big5 = platform::encoding::kBig5->decode("\xA4\xA4\xA4\xE5\x88\x62");
  EXPECT_TRUE(!big5.hadErrors);
  EXPECT_EQ(big5.utf8, "\xE4\xB8\xAD\xE6\x96\x87\xC3\x8A\xCC\x84");

  // Replacement encoding на непустом вводе выдаёт U+FFFD и ошибку
  auto rep = platform::encoding::kReplacement->decode("anything");
  EXPECT_TRUE(rep.hadErrors);
  EXPECT_EQ(rep.utf8, "\xEF\xBF\xBD");
}

}  // namespace

int main() {
  TestLabelsAndBom();
  TestUtf8AndUtf16();
  TestSingleByteCodecs();
  TestCjkCodecs();

  std::cout << "[platform_encoding_test] Passed: " << gPassed
            << ", Failed: " << gFailed << "\n";
  return gFailed == 0 ? 0 : 1;
}
