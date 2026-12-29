/* MPL 2.0 - tests/network_standard_url_test
 *
 * Комплексные тесты Necko URL/IDNA/Escape/MIME модулей:
 *   1. nsEscape (битовые маски EscDirectory/EscQuery/EscRef/EscOnlyASCII + EscapeHtml)
 *   2. RFC 3492 Punycode & UTS #46 IDNA (кириллица, немецкий, иероглифы, запрещённые символы)
 *   3. nsStandardURL (разбор, канонизация, IPv4 octal/hex, IPv6 RFC 5952,
 *      RFC 3986 §5.4 разрешение относительных ссылок, data: URL RFC 2397)
 *   4. WHATWG MIME Sniffing (nsUnknownDecoder) и карта расширений файлов
 */
#include <iostream>
#include <string>
#include <vector>

#include "network/mime/mime_sniffer.hpp"
#include "network/url/escape.hpp"
#include "network/url/idna.hpp"
#include "network/url/standard_url.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

#define EXPECT_TRUE(cond)                                                  \
  do {                                                                     \
    if (cond) {                                                            \
      ++gPassed;                                                           \
    } else {                                                               \
      ++gFailed;                                                           \
      std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " " #cond   \
                << "\n";                                                   \
    }                                                                      \
  } while (0)

#define EXPECT_EQ(a, b)                                                    \
  do {                                                                     \
    if ((a) == (b)) {                                                      \
      ++gPassed;                                                           \
    } else {                                                               \
      ++gFailed;                                                           \
      std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " " #a      \
                << " != " #b << " (" << (a) << " vs " << (b) << ")\n";     \
    }                                                                      \
  } while (0)

void TestEscapeModule() {
  using namespace network::url;

  // Экранирование и разэкранирование пробелов и спецсимволов
  std::string esc = EscapeURL("hello world/a?b=c", EscQuery | EscSpaces | EscAlwaysCopy);
  EXPECT_TRUE(esc.find("%20") != std::string::npos);
  EXPECT_EQ(EscapeCount("hello world/a?b=c", EscQuery | EscSpaces | EscAlwaysCopy), esc.size());
  EXPECT_EQ(UnescapeURL(esc), "hello world/a?b=c");

  // EscOnlyASCII декодирует только ASCII %20, оставляя %D0%9F нетронутым
  std::string partial = UnescapeURL("a%20b%D0%9F", EscOnlyASCII);
  EXPECT_EQ(partial, "a b%D0%9F");

  // EscapeHtml
  EXPECT_EQ(EscapeHtml("<a href=\"x&y\">'hi'</a>"),
            "&lt;a href=&quot;x&amp;y&quot;&gt;&#39;hi&#39;&lt;/a&gt;");
}

void TestPunycodeAndIdna() {
  using namespace network::url;

  // RFC 3492 Punycode round-trip для разных письменностей
  std::string puny;
  EXPECT_TRUE(PunycodeEncode("bücher", puny));
  EXPECT_EQ(puny, "bcher-kva");
  std::string dec;
  EXPECT_TRUE(PunycodeDecode(puny, dec));
  EXPECT_EQ(dec, "bücher");

  // UTS #46 DomainToAscii / DomainToUnicode (кириллица пример.рф)
  std::string asciiDomain;
  EXPECT_TRUE(DomainToAscii("пример.рф", asciiDomain));
  EXPECT_EQ(asciiDomain, "xn--e1afmkfd.xn--p1ai");

  std::string uniDomain;
  EXPECT_TRUE(DomainToUnicode(asciiDomain, uniDomain));
  EXPECT_EQ(uniDomain, "пример.рф");

  // Немецкий и верхний регистр (UTS #46 case folding)
  EXPECT_TRUE(DomainToAscii("Bücher.EXAMPLE.COM", asciiDomain));
  EXPECT_EQ(asciiDomain, "xn--bcher-kva.example.com");

  // Запрещённые символы домена
  EXPECT_TRUE(IsForbiddenDomainCodePoint(' '));
  EXPECT_TRUE(IsForbiddenDomainCodePoint('/'));
  EXPECT_TRUE(!IsForbiddenDomainCodePoint('a'));
  EXPECT_TRUE(!DomainToAscii("bad host.com", asciiDomain));

  // DomainToDisplayAndAscii с percent-кодированием
  std::string disp, asc;
  EXPECT_TRUE(DomainToDisplayAndAscii("xn--bcher-kva.de", disp, asc));
  EXPECT_EQ(disp, "bücher.de");
  EXPECT_EQ(asc, "xn--bcher-kva.de");
}

void TestStandardUrlAndDataUrl() {
  using namespace network::url;

  // Канонизация схемы, хоста, стандартного порта, userinfo и пути
  auto u = StandardUrl::Parse("HTTPS://user:pass@Example.COM:443/a/b/../c/./page.html?k=1#frag");
  EXPECT_TRUE(u.IsValid());
  EXPECT_EQ(u.Scheme(), "https");
  EXPECT_EQ(u.Username(), "user");
  EXPECT_EQ(u.Password(), "pass");
  EXPECT_EQ(u.Host(), "example.com");
  EXPECT_EQ(u.EffectivePort(), 443);
  EXPECT_EQ(u.FilePath(), "/a/c/page.html");
  EXPECT_EQ(u.Directory(), "/a/c/");
  EXPECT_EQ(u.FileName(), "page.html");
  EXPECT_EQ(u.FileBaseName(), "page");
  EXPECT_EQ(u.FileExtension(), "html");
  EXPECT_EQ(u.Query(), "k=1");
  EXPECT_EQ(u.Ref(), "frag");
  EXPECT_EQ(u.Origin(), "https://example.com");

  // Equals vs EqualsExceptRef
  auto u2 = StandardUrl::Parse("https://user:pass@example.com/a/c/page.html?k=1#other");
  EXPECT_TRUE(!u.Equals(u2));
  EXPECT_TRUE(u.EqualsExceptRef(u2));

  // IDNA-хост в StandardUrl
  auto uRu = StandardUrl::Parse("https://пример.рф/путь");
  EXPECT_TRUE(uRu.IsValid());
  EXPECT_EQ(uRu.Host(), "xn--e1afmkfd.xn--p1ai");

  // Нормализация IPv4 (hex / octal / integer form)
  std::string ipv4;
  EXPECT_TRUE(NormalizeIPv4("0x7f.0.0.1", ipv4));
  EXPECT_EQ(ipv4, "127.0.0.1");
  EXPECT_TRUE(NormalizeIPv4("2130706433", ipv4));
  EXPECT_EQ(ipv4, "127.0.0.1");
  EXPECT_TRUE(NormalizeIPv4("0177.0.0.1", ipv4));
  EXPECT_EQ(ipv4, "127.0.0.1");

  // Каноническое сжатие IPv6 (RFC 5952)
  EXPECT_EQ(CanonicalizeIPv6("2001:0db8:0000:0000:0000:0000:0000:0001"), "2001:db8::1");
  EXPECT_EQ(CanonicalizeIPv6("0:0:0:0:0:0:0:1"), "::1");

  // RFC 3986 §5.4 разрешение относительных ссылок
  auto base = StandardUrl::Parse("http://a/b/c/d;p?q");
  EXPECT_EQ(base.Resolve("g"), "http://a/b/c/g");
  EXPECT_EQ(base.Resolve("./g"), "http://a/b/c/g");
  EXPECT_EQ(base.Resolve("/g"), "http://a/g");
  EXPECT_EQ(base.Resolve("../g"), "http://a/b/g");
  EXPECT_EQ(base.Resolve("../../g"), "http://a/g");
  EXPECT_EQ(base.Resolve("?y"), "http://a/b/c/d;p?y");
  EXPECT_EQ(base.Resolve("#s"), "http://a/b/c/d;p?q#s");
  EXPECT_EQ(base.Resolve("//g/x"), "http://g/x");

  // ParseDataUrl (plain + base64)
  DataUrlResult dr1;
  EXPECT_TRUE(ParseDataUrl("data:text/html;charset=utf-8,<h1>Hi%20All</h1>", dr1));
  EXPECT_EQ(dr1.mediaType, "text/html");
  EXPECT_EQ(dr1.charset, "utf-8");
  EXPECT_TRUE(!dr1.isBase64);
  EXPECT_EQ(std::string(dr1.payload.begin(), dr1.payload.end()), "<h1>Hi All</h1>");

  DataUrlResult dr2;
  EXPECT_TRUE(ParseDataUrl("data:text/plain;base64,RmlyZWZveA==", dr2));
  EXPECT_EQ(dr2.mediaType, "text/plain");
  EXPECT_TRUE(dr2.isBase64);
  EXPECT_EQ(std::string(dr2.payload.begin(), dr2.payload.end()), "Firefox");
}

void TestMimeSniffer() {
  using namespace network::mime;

  // Сигнатурный сниффинг (PNG, GIF, PDF, ZIP, HTML, UTF-8 text)
  std::string pngSig("\x89PNG\r\n\x1A\n\x00\x00\x00\x0D", 12);
  EXPECT_EQ(SniffMimeType(pngSig), "image/png");

  EXPECT_EQ(SniffMimeType("GIF89a\x01\x00\x01\x00"), "image/gif");
  EXPECT_EQ(SniffMimeType("%PDF-1.7\n"), "application/pdf");
  EXPECT_EQ(SniffMimeType("   <!DOCTYPE html><html><body>Hi</body></html>"), "text/html");
  EXPECT_EQ(SniffMimeType("Just plain UTF-8 text without binary bytes."), "text/plain");

  // Подсказка Content-Type с доверенным типом сохраняется
  EXPECT_EQ(SniffMimeType("body { color: red; }", "text/css"), "text/css");
  EXPECT_EQ(SniffMimeType("{\"a\":1}", "application/json"), "application/json");

  // Карта расширений файлов (с query/fragment и разным регистром)
  EXPECT_EQ(GuessMimeTypeFromExtension("/assets/app.JS?v=42#top"), "text/javascript");
  EXPECT_EQ(GuessMimeTypeFromExtension("style.css"), "text/css");
  EXPECT_EQ(GuessMimeTypeFromExtension("photo.PNG"), "image/png");
  EXPECT_EQ(GuessMimeTypeFromExtension("module.wasm"), "application/wasm");
  EXPECT_EQ(GuessMimeTypeFromExtension("vector.svg"), "image/svg+xml");
  EXPECT_EQ(GuessMimeTypeFromExtension("unknown.xyz123"), "application/octet-stream");
}

}  // namespace

int main() {
  TestEscapeModule();
  TestPunycodeAndIdna();
  TestStandardUrlAndDataUrl();
  TestMimeSniffer();

  std::cout << "[network_standard_url_test] Passed: " << gPassed
            << ", Failed: " << gFailed << "\n";
  return gFailed == 0 ? 0 : 1;
}
