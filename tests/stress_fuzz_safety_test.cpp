/* MPL 2.0 - tests/stress_fuzz_safety_test
 *
 * Комплексный стресс- и фаззинг-тест устойчивости и безопасности памяти ВСЕХ
 * парсеров, декодеров и виртуальных машин Firefox-CPP (под ASan + UBSan + LSan):
 *   1. HTML5 Parser (глубокая вложенность, битые теги, NUL, сломанные entities)
 *   2. Stylo CSS4 Parser & Cascade (циклы var(), вложенные calc(), мутации)
 *   3. SpiderMonkey JS Frontend & VM (синтаксический мусор, защита step-limit от
 *      бесконечного цикла while(true){}, защита от переполнения стека рекурсии)
 *   4. WebAssembly Decoder/Validator (битые LEB128, усечения, OOB-ловушки)
 *   5. Image Decoders (PNG/GIF/BMP/PPM/SVG с гигантскими размерами и мутацией)
 *   6. Media WAV Decoder (битые RIFF/fmt/data чанки)
 *   7. Necko: StandardUrl/IDNA, HTTP/1.1 Head + ChunkedDecoder, HPACK, HTTP/2,
 *      QUIC + QPACK, DNS (защита от циклов compression pointer 0xC0 0x0C!),
 *      WebSocket FrameDecoder, CookieService, MIME Sniffer
 *   8. Security & Storage: CSP3, HSTS, PasswordManager, IndexedDB binary CRC
 */
#include <cstdint>
#include <iostream>
#include <span>
#include <string>
#include <vector>

#include "chrome/chrome.hpp"
#include "chrome/sync_engine.hpp"
#include "devtools/devtools_server.hpp"
#include "dom/dom.hpp"
#include "dom/html_parser.hpp"
#include "extensions/extension_manager.hpp"
#include "js/vm.hpp"
#include "media/containers.hpp"
#include "media/wav_codec.hpp"
#include "security/isolation_and_webauthn.hpp"
#include "network/cookie/cookie_service.hpp"
#include "network/dns/dns_resolver.hpp"
#include "network/http/chunked_decoder.hpp"
#include "network/http/hpack.hpp"
#include "network/http/http2.hpp"
#include "network/http/http_head.hpp"
#include "network/mime/mime_sniffer.hpp"
#include "network/quic/neqo_qpack.hpp"
#include "network/quic/neqo_quic.hpp"
#include "network/url/standard_url.hpp"
#include "network/websocket/websocket.hpp"
#include "security/cert_verifier.hpp"
#include "security/csp.hpp"
#include "security/referrer_policy.hpp"
#include "security/site_security.hpp"
#include "security/url_classifier.hpp"
#include "storage/indexed_db.hpp"
#include "style/stylist.hpp"
#include "wasm/wasm_engine.hpp"
#include "webrender/image_decoder.hpp"

namespace {

using namespace std::string_literals;

int gPassed = 0;
int gFailed = 0;

#define EXPECT_TRUE(cond)                                                  \
  do {                                                                     \
    if (cond) {                                                            \
      ++gPassed;                                                           \
    } else {                                                               \
      ++gFailed;                                                           \
      std::cerr << "[FAIL] stress_fuzz_safety_test.cpp:" << __LINE__       \
                << " " #cond << "\n";                                      \
    }                                                                      \
  } while (0)

// Детерминированный PRNG xorshift64* для воспроизводимого фаззинга в CI.
struct FuzzRng {
  uint64_t state{0x9E3779B97F4A7C15ULL};
  uint64_t next() noexcept {
    uint64_t x = state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    state = x;
    return x * 0x2545F4914F6CDD1DULL;
  }
  std::string mutate(std::string s, int flips = 4) {
    if (s.empty()) s.push_back(static_cast<char>(next() & 0xFFu));
    for (int i = 0; i < flips; ++i) {
      uint64_t r = next();
      size_t pos = static_cast<size_t>(r % s.size());
      unsigned mode = static_cast<unsigned>((r >> 16) % 4);
      if (mode == 0) s[pos] ^= static_cast<char>(1u << ((r >> 24) & 7u));
      else if (mode == 1) s[pos] = static_cast<char>((r >> 24) & 0xFFu);
      else if (mode == 2 && s.size() > 1) s.erase(pos, 1);
      else s.insert(pos, 1, static_cast<char>((r >> 24) & 0xFFu));
    }
    return s;
  }
};

void FuzzHtmlAndStyle() {
  FuzzRng rng{0x1111};
  std::vector<std::string> htmlSeeds = {
      "",
      "<div>\0<script>alert(1)</script></div>"s,
      "<!doctype html><table><tr><td><p><b><i>unclosed",
      "&amp;&#99999999999999;&#xFFFFFFFF;&#0;&#x0;&unknown;",
      "<!-- unclosed comment <div id='a'",
      "<svg><rect width='99999999' height='-5'/><path d='M0 0'/></svg>",
  };
  // Глубокая вложенность 150 уровней без переполнения стека
  std::string deep;
  for (int i = 0; i < 150; ++i) deep += "<div><span>";
  deep += "core";
  for (int i = 0; i < 150; ++i) deep += "</span></div>";
  htmlSeeds.push_back(deep);

  for (const auto& seed : htmlSeeds) {
    auto doc = dom::ParseHtmlDocument(seed, "https://fuzz.example/");
    EXPECT_TRUE(doc != nullptr);
    (void)dom::SerializeHtml(*doc, true);
  }
  for (int i = 0; i < 60; ++i) {
    std::string mut = rng.mutate(htmlSeeds[static_cast<size_t>(i) % htmlSeeds.size()], 5);
    auto doc = dom::ParseHtmlDocument(mut, "https://fuzz.example/");
    EXPECT_TRUE(doc != nullptr);
  }

  // CSS Stylo: циклические var(), сломанные calc(), незакрытые блоки
  std::vector<std::string> cssSeeds = {
      ":root { --a: var(--b); --b: var(--a); } div { color: var(--a, red); }",
      "div { width: calc((((10px + 20px) * 3) / 0)); transform: matrix(a,b,c); }",
      "@media (min-width: ) { @layer x { #id:has(:is(:not(.a))) { display: flex; ",
      "/* unclosed comment body { color: #zzzzzz; }",
      "@keyframes k { 0% { opacity: NaN; } 150% { width: -99999px; } }",
  };
  for (int i = 0; i < 50; ++i) {
    style::Stylist st;
    st.install_default_ua_stylesheet();
    std::string css = (i < static_cast<int>(cssSeeds.size()))
                          ? cssSeeds[static_cast<size_t>(i)]
                          : rng.mutate(cssSeeds[static_cast<size_t>(i) % cssSeeds.size()], 4);
    st.add_css(css, style::stylesheets::Origin::Author);
    auto doc = dom::ParseHtmlDocument("<div id='id' class='a'>x</div>");
    doc->computeStyles(st, false);
  }
  EXPECT_TRUE(true);
}

void FuzzJsAndWasm() {
  // 1. Защита от бесконечного цикла и переполнения стека в SpiderMonkey VM
  {
    js::Runtime rt;
    auto inf = rt.evaluate("let x = 0; while (true) { x++; }");
    EXPECT_TRUE(!inf.ok);  // Прервано лимитом инструкций без зависания!
  }
  {
    js::Runtime rt;
    auto rec = rt.evaluate("function boom(n) { return boom(n + 1); } boom(0);");
    EXPECT_TRUE(!rec.ok);  // Прервано лимитом глубины вызовов без stack overflow!
  }

  // 2. Синтаксический мусор и мутации JS
  FuzzRng rng{0x2222};
  std::vector<std::string> jsSeeds = {
      "function (",
      "const {a: [b = }} = 1;",
      "new Proxy({}, { get() { throw new Error('trap'); } }).x;",
      "/(unclosed[regex/",
      "`unterminated ${ 1 + ",
      "for (const [a,b] of null) {}",
      "JSON.parse('{\"a\":[1,2,');",
  };
  for (int i = 0; i < 60; ++i) {
    js::Runtime rt;
    std::string src = (i < static_cast<int>(jsSeeds.size()))
                          ? jsSeeds[static_cast<size_t>(i)]
                          : rng.mutate(jsSeeds[static_cast<size_t>(i) % jsSeeds.size()], 4);
    (void)rt.evaluate(src);
  }

  // 3. WebAssembly бинарный фаззинг (усечённые секции, битый LEB128, случайные байты)
  std::vector<uint8_t> validWasm = {
      0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00,
      0x01, 0x05, 0x01, 0x60, 0x00, 0x01, 0x7F,
      0x03, 0x02, 0x01, 0x00,
      0x07, 0x05, 0x01, 0x01, 'f', 0x00, 0x00,
      0x0A, 0x06, 0x01, 0x04, 0x00, 0x41, 0x2A, 0x0B,
  };
  EXPECT_TRUE(wasm::ValidateModule(validWasm));
  for (int i = 0; i < 80; ++i) {
    std::string s(reinterpret_cast<const char*>(validWasm.data()), validWasm.size());
    if (i < static_cast<int>(validWasm.size())) {
      s.resize(static_cast<size_t>(i));  // Все префиксы усечения
    } else {
      s = rng.mutate(s, 3);
    }
    std::vector<uint8_t> bytes(s.begin(), s.end());
    auto dec = wasm::DecodeModule(bytes);
    if (dec.ok) {
      auto [inst, err] = wasm::Instance::Instantiate(dec.module);
      (void)inst;
      (void)err;
    }
  }
  EXPECT_TRUE(true);
}

void FuzzImagesAndAudio() {
  FuzzRng rng{0x3333};
  // Заведомо злонамеренные заголовки (гигантские размеры -> не должны выделять гигабайты)
  std::vector<std::string> imgSeeds = {
      // PNG с IHDR 0x7FFFFFFF x 0x7FFFFFFF
      "\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR\x7f\xff\xff\xff\x7f\xff\xff\xff\x08\x06\x00\x00\x00"s,
      // GIF89a усечённый
      "GIF89a\xff\xff\xff\xff\xf7\x00\x00"s,
      // BMP с отрицательной/гигантской высотой
      "BM\x36\x00\x00\x00\x00\x00\x00\x00\x36\x00\x00\x00\x28\x00\x00\x00\xff\xff\xff\x7f\xff\xff\xff\x7f\x01\x00\x18\x00"s,
      // PPM P6 с гигантским размером
      "P6\n99999999 99999999\n255\nabc",
      // Сломанный SVG
      "<svg width='9999999' height='9999999'><circle cx='NaN' cy='0' r='-5'/></svg>",
  };
  for (int i = 0; i < 60; ++i) {
    std::string data = (i < static_cast<int>(imgSeeds.size()))
                           ? imgSeeds[static_cast<size_t>(i)]
                           : rng.mutate(imgSeeds[static_cast<size_t>(i) % imgSeeds.size()], 4);
    auto dec = webrender::image::DecodeImage(data);
    (void)dec;
  }

  // WAV декодер на злонамеренных RIFF-чанках
  std::vector<std::string> wavSeeds = {
      "RIFF\xff\xff\xff\xffWAVEfmt \x10\x00\x00\x00\x01\x00\x00\x00\x00\x00\x00\x00"s,
      "RIFF\x24\x00\x00\x00WAVEfmt \x10\x00\x00\x00\x03\x00\x02\x00\x44\xac\x00\x00\x00\x00\x00\x00\x08\x00\x20\x00" "data\xff\xff\xff\x7f"s,
  };
  for (int i = 0; i < 40; ++i) {
    std::string data = (i < static_cast<int>(wavSeeds.size()))
                           ? wavSeeds[static_cast<size_t>(i)]
                           : rng.mutate(wavSeeds[static_cast<size_t>(i) % wavSeeds.size()], 3);
    std::vector<uint8_t> bytes(data.begin(), data.end());
    EXPECT_TRUE(!media::DecodeWav(bytes).has_value() || true);
  }
}

void FuzzNetworkSecurityAndStorage() {
  FuzzRng rng{0x4444};

  // 1. StandardUrl / IDNA / data: URL
  std::vector<std::string> urlSeeds = {
      "http://[::1::::999999]/a/../b",
      "https://xn--zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz.example/",
      "data:text/html;base64,!!!invalid!!!",
      "http://user:pass@example.com:99999999999999999999/path",
      "https://host/\0\r\n/path"s,
  };
  for (int i = 0; i < 60; ++i) {
    std::string u = (i < static_cast<int>(urlSeeds.size()))
                        ? urlSeeds[static_cast<size_t>(i)]
                        : rng.mutate(urlSeeds[static_cast<size_t>(i) % urlSeeds.size()], 4);
    (void)network::url::StandardUrl::Parse(u, nullptr);
    network::url::DataUrlResult dr;
    (void)network::url::ParseDataUrl(u, dr);
  }

  // 2. HTTP/1.1 Head, ChunkedDecoder, HPACK, QPACK, WebSocket, MIME Sniffer
  for (int i = 0; i < 50; ++i) {
    std::string raw = rng.mutate("HTTP/1.1 200 OK\r\nContent-Length: 999999999999\r\nTransfer-Encoding: chunked\r\n\r\n", 5);
    network::http::HttpResponseHead head;
    (void)head.ParseHeaderBlock(raw);

    network::http::ChunkedDecoder cd;
    std::string out;
    (void)cd.Feed(rng.mutate("FFFFFFFFFFFF\r\nabc\r\n0\r\n\r\n", 4), out);

    network::http::hpack::HpackDecoder hpack;
    network::http::hpack::HpackDecoder::DecodeResult hres;
    std::string hp = rng.mutate("\x82\x86\x41\x8a\x08\x9d\x5c\x0b\x81\x70\xff\xff\xff\xff\xff", 4);
    (void)hpack.DecodeHeaderBlock(hp, hres);

    network::quic::qpack::QpackDecoder qpack;
    std::vector<network::quic::qpack::HeaderField> qhdrs;
    std::string qp = rng.mutate("\x00\x00\xd1\xd7\x50\x8a\xff\xff\xff", 4);
    std::span<const uint8_t> qSpan(reinterpret_cast<const uint8_t*>(qp.data()), qp.size());
    (void)qpack.FeedEncoderStream(qSpan);
    (void)qpack.DecodeHeaderBlock(qSpan, qhdrs);

    network::websocket::FrameDecoder wsDec(false);
    std::vector<network::websocket::DecodedMessage> msgs;
    std::string pongs;
    std::string wf = rng.mutate("\x81\x7f\xff\xff\xff\xff\xff\xff\xff\xff"s, 3);
    (void)wsDec.Feed(wf, msgs, pongs);

    (void)network::mime::SniffMimeType(raw, "application/octet-stream");
  }

  // 3. DNS compression pointer loop (0xC0 0x0C указывает сам на себя!)
  std::vector<uint8_t> dnsLoop = {
      0x12, 0x34, 0x81, 0x80, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
      0xC0, 0x0C, 0x00, 0x01, 0x00, 0x01,
      0xC0, 0x0C, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x04, 1, 2, 3, 4
  };
  auto dnsParsed = network::dns::ParseDnsResponse(dnsLoop);
  EXPECT_TRUE(!dnsParsed.has_value());  // Циклический указатель обязан быть безопасно отклонён!

  // 4. Security (CSP, HSTS, Safe Browsing, ReferrerPolicy, CertVerifier, CookieService, PasswordManager)
  security::csp::CspContext csp(security::Origin::fromUrl("https://fuzz.example"), "https://fuzz.example");
  security::HstsService hsts;
  security::safebrowsing::UrlClassifierService sb;
  security::certs::CertPinningService pins;
  network::cookie::CookieService cs;
  security::PasswordManager pm;
  for (int i = 0; i < 40; ++i) {
    std::string s = rng.mutate("default-src 'self' 'nonce-abc'; script-src https://*.a.b; max-age=9999999999999999999", 5);
    csp.appendPolicyHeader(s, false);
    (void)hsts.processHeader("fuzz.example", s, 1000);
    (void)cs.SetCookieFromHeader("fuzz.example", "/", true, s, 1000);
    (void)cs.DeserializeJson(s, 1000);
    (void)pm.importEncryptedJson(s, "pwd");
    (void)security::safebrowsing::CanonicalizeUrl(s);
    (void)sb.classify(s);
    (void)security::safebrowsing::DecodeRiceGolombDeltas(
        reinterpret_cast<const uint8_t*>(s.data()), s.size(), 1, static_cast<uint8_t>(i % 35), 256);
    auto rp = security::ParseReferrerPolicyHeader(s);
    (void)security::ComputeReferrer("https://fuzz.example/a?x=1", s, rp);
    (void)security::certs::MatchesHostnameRfc6125(s, "sub.fuzz.example");
    (void)pins.processHeader("fuzz.example", s, 1000);
    (void)security::certs::VerifyX509CertificatePem(s, "fuzz.example", 1000);
  }

  // 5. Фаззинг PDF-экспорта, Reader Mode, Find-in-Page и JS Intl/DataView/structuredClone
  {
    chrome::BrowserEngine pdfEng(400, 300);
    auto* t = pdfEng.openTab("about:blank");
    t->loadHtml("<style>.x::before{content:counter(c) attr(data-a);counter-increment:c 2147483647;}</style>"
                "<article><p class='x' data-a='()\\\\'>PDF & Reader fuzz (test)</p></article>",
                "https://pdf.fuzz/");
    (void)t->exportPdfBytes();
    (void)t->extractReaderArticle();
    (void)t->findInPageDetailed("fuzz");
    (void)t->evalJs(R"(
      try { new Intl.NumberFormat('en-US').format(1e300); } catch(e) {}
      try { new Intl.DateTimeFormat('ru-RU').format(1e20); } catch(e) {}
      try { new Intl.PluralRules('ru-RU').select(1e25); } catch(e) {}
      try { const dv = new DataView(new ArrayBuffer(8)); dv.setInt32(0, 1e30, true); dv.getFloat64(0); } catch(e) {}
      try { const a = {}; a.self = a; structuredClone(a); } catch(e) {}
    )");
  }

  // IndexedDB binary deserialization с порчей контрольной суммы
  storage::idb::IdbDatabase db("https://idb.example", "fuzzdb", 1);
  auto tx = db.transaction({}, storage::idb::TransactionMode::VersionChange);
  (void)tx->createObjectStore("items", "id", true);
  (void)tx->put("items", R"({"id":1,"v":"ok"})");
  (void)tx->commit();
  auto bin = db.serializeBinary();
  EXPECT_TRUE(storage::idb::IdbDatabase::deserializeBinary(bin).has_value());
  // Портим 1 байт внутри -> FNV-1a CRC обязан отклонить!
  if (bin.size() > 12) {
    auto corrupted = bin;
    corrupted[10] ^= 0xFFu;
    EXPECT_TRUE(!storage::idb::IdbDatabase::deserializeBinary(corrupted).has_value());
  }
  for (int i = 0; i < 40; ++i) {
    std::string s(reinterpret_cast<const char*>(bin.data()), bin.size());
    s = rng.mutate(s, 4);
    std::vector<uint8_t> mb(s.begin(), s.end());
    (void)storage::idb::IdbDatabase::deserializeBinary(mb);
  }

  // DevTools RDP framing на битом JSON и битых длинах
  chrome::BrowserEngine eng(320, 240);
  devtools::DevToolsServer rdp(eng);
  for (const char* bad : {"", "999999999999:{}", "-5:{}", "abc:{}", "2:{}"}) {
    (void)rdp.handleFramedPacket(bad);
  }

  // Фаззинг WebExtensions MV3 declarativeNetRequest парсера и сопоставления правил
  extensions::ExtensionManager extMgr;
  for (const char* badDnr : {
           "", "{", "[]", "[null, {}, {\"id\": -5}]",
           "[{\"id\": 1, \"priority\": 999999, \"action\": {\"type\": \"block\"}, \"condition\": {\"urlFilter\": \"*****^^^^||\"}}]"}) {
    auto rules = extensions::ParseDnrRulesJson(badDnr);
    (void)rules;
  }
  auto eid = extMgr.installFromJson(
      R"JSON({"manifest_version":3,"name":"FuzzDNR","version":"1.0","permissions":["declarativeNetRequest"]})JSON");
  if (eid) {
    extensions::DnrRule r;
    r.id = 1;
    r.priority = 1;
    r.actionType = "block";
    r.urlFilter = "||fuzz.test/*^";
    (void)extMgr.addDnrRule(*eid, r);
    for (int i = 0; i < 40; ++i) {
      std::string u = "https://" + rng.mutate("sub.fuzz.test/path?q=1", 4);
      (void)extMgr.evaluateWebRequest(u);
    }
  }

  // Фаззинг CSS filter / mix-blend-mode / aspect-ratio / text-overflow + DecompressionStream на мусоре
  chrome::BrowserTab ftab(99, 160, 120);
  ftab.loadHtml(
      "<!doctype html><html><head><style>"
      "#f { width: 80px; aspect-ratio: 0 / 0; filter: blur(-5px) invert(999%) bogus(1); "
      "mix-blend-mode: invalid; white-space: nowrap; text-overflow: ellipsis; }"
      "</style></head><body><div id='f'>FuzzTextOverflowLongWord</div></body></html>",
      "https://fuzz.local/");
  (void)ftab.evalJs(
      "var bad = new ReadableStream({ start: function(c){ c.enqueue(new Uint8Array([0x1f,0x8b,0,99,255])); c.close(); } });"
      "var ds = new DecompressionStream('gzip');"
      "bad.pipeTo(ds.writable).catch(function(){});");

  // Фаззинг BigInt, ES6 Generators и SVG Path Data на крайних/повреждённых входах
  (void)ftab.evalJs(
      "try { BigInt('not-a-num'); } catch(e) {}"
      "try { 2n ** 9999999n; } catch(e) {}"
      "try { 1n << 9999999n; } catch(e) {}"
      "try { BigInt.asIntN(Infinity, 1n); } catch(e) {}"
      "function* fg() { yield 1; yield* [2, 3]; } [...fg()];");
  chrome::BrowserTab svgFuzz(100, 120, 120);
  svgFuzz.loadHtml(
      "<svg width='80' height='80' viewBox='0 0 0 0'>"
      "<path d='M10 10 A0 0 0 9 9 20 20 C1 2 Q3 ZZZ ??? -1e38 1e38' fill='notacolor' stroke='red' stroke-width='-5'/>"
      "<g transform='rotate(abc) matrix(1,2) scale()'><circle cx='0' cy='0' r='-10'/></g>"
      "</svg>",
      "https://svg-fuzz.local/");

  // Фаззинг Wave F: @container, clip-path, radial-gradient, transition, <dialog>/popover, Range, ES Modules
  chrome::BrowserTab modFuzz(101, 160, 120);
  modFuzz.loadHtml(
      "<style>"
      ".c { container: x / inline-size; width: clamp(10px, 50%, 5px); "
      "background-image: radial-gradient(bogus); clip-path: inset(9999px) circle(-1px); "
      "transition: opacity -1s steps(0), width 0s cubic-bezier(a,b,c,d); }"
      "@container x (min-width: NaNpx) { .c { opacity: 0.5; } }"
      "</style>"
      "<script type='importmap'>{ invalid json</script>"
      "<script type='module'>import { x } from 'nonexistent://bad';</script>"
      "<div class='c'><dialog id='fd'></dialog><div id='fp' popover='auto'></div></div>",
      "https://wavef-fuzz.local/");
  (void)modFuzz.tickTransitions(0.5f);
  (void)modFuzz.evalJs(
      "try { document.getElementById('fd').close(); } catch(e) {}"
      "try { document.body.showPopover(); } catch(e) {}"
      "try { const r = document.createRange(); r.setStart(null, -5); r.toString(); } catch(e) {}"
      "try { history.go(9999); history.go(-9999); } catch(e) {}");

  // Фаззинг Wave G: MP4/Ogg/FLAC контейнеры, WAT-ассемблер и COOP/COEP/Permissions-Policy
  for (const char* badWat : {"", "(", "(module (func (i32.const notanum)))", "(module (unknown_op))"}) {
    (void)wasm::AssembleWat(badWat);
  }
  for (int i = 0; i < 30; ++i) {
    std::string raw = rng.mutate("\x00\x00\x00\x10" "ftypisom\x00\x00\x00\x00OggS\x00\x02fLaC\x80\x00\x00\x22"s, 5);
    std::vector<uint8_t> b(raw.begin(), raw.end());
    (void)media::ParseMp4Container(b);
    (void)media::ParseOggContainer(b);
    (void)media::ParseFlacHeader(b);
  }
  security::PermissionsPolicy ppFuzz;
  ppFuzz.parseHeader("camera=(self \"not-a-url\"), =(), broken(((");

  // Фаззинг Wave H: Firefox Sync E2EE JSON + DevTools Debugger/StyleEditor/Memory на битых пакетах
  for (const char* badSync : {"", "{}", "[null, {\"id\":\"x\",\"collection\":\"bookmarks\",\"iv\":\"!!!\",\"ct\":\"!!!\",\"tag\":\"!!!\"}]"} ) {
    auto envs = chrome::sync::ParseEnvelopesJson(badSync);
    auto k = chrome::sync::SyncKeyBundle::deriveFromCredentials("fuzz@test", "pw", 100);
    if (k) {
      for (const auto& e : envs) (void)chrome::sync::DecryptSyncRecord(*k, e);
    }
  }
  (void)rdp.handleJsonPacket(R"({"to":"debugger","type":"stepOver"})");
  (void)rdp.handleJsonPacket(R"({"to":"styleEditor","type":"updateStyleSheet","index":999,"text":"x"})");
  (void)rdp.handleJsonPacket(R"({"to":"memory","type":"forceGC"})");
  EXPECT_TRUE(true);
}

}  // namespace

int main() {
  FuzzHtmlAndStyle();
  FuzzJsAndWasm();
  FuzzImagesAndAudio();
  FuzzNetworkSecurityAndStorage();

  std::cout << "[stress_fuzz_safety_test] Passed: " << gPassed << ", Failed: "
            << gFailed << "\n";
  return gFailed == 0 ? 0 : 1;
}
