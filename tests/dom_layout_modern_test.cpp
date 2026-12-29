/* MPL 2.0 - tests/dom_layout_modern_test
 *
 * Комплексные тесты современных подсистем Firefox-CPP:
 *   1. CSS псевдоэлементы ::before / ::after, content (строки, attr(), counter()),
 *      counter-reset / counter-increment (Stylo + Gecko PresShell + WebRender)
 *   2. DOM Level 4: DocumentFragment, insertBefore, replaceChild, cloneNode,
 *      insertAdjacentHTML, dataset, append/prepend/remove, живые CSSOM-метрики
 *   3. Web Platform APIs: ResizeObserver, IntersectionObserver, HTMLMediaElement/Audio
 *      (WAV декодер), User Timing (performance.mark/measure), Permissions & Clipboard
 *   4. SpiderMonkey ES2023+ & ECMA-402: деструктуризация параметров, Intl
 *      (NumberFormat, DateTimeFormat, Collator, PluralRules), ArrayBuffer/DataView,
 *      WeakMap/WeakSet, structuredClone (циклы), Object.hasOwn, .at(), replaceAll,
 *      AggregateError, DOMException
 *   5. Векторный PDF 1.4 экспорт (--print-to-pdf), Find-in-Page и Firefox Reader Mode
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include "chrome/chrome.hpp"
#include "media/wav_codec.hpp"
#include "security/webcrypto.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

void Expect(bool cond, const char* expr, int line) {
  if (cond) {
    ++gPassed;
  } else {
    ++gFailed;
    std::cerr << "[FAIL] line " << line << ": " << expr << "\n";
  }
}

#define EXPECT_TRUE(x) Expect((x), #x, __LINE__)
#define EXPECT_EQ(a, b) Expect(((a) == (b)), #a " == " #b, __LINE__)

void CollectDisplayTexts(const webrender::BuiltDisplayList& dl,
                         std::vector<std::string>& out) {
  for (const auto& item : dl.items) {
    if (const auto* t = std::get_if<webrender::TextItem>(&item)) {
      out.push_back(t->text);
    }
  }
}

void TestCssPseudoElementsAndCounters() {
  chrome::BrowserEngine engine(800, 600);
  auto* tab = engine.openTab("about:blank");
  tab->loadHtml(R"HTML(<!doctype html>
<html><head><style>
  body { counter-reset: step; }
  .item { display: block; counter-increment: step; }
  .item::before { content: counter(step, upper-roman) ". [" attr(data-tag) "] "; color: #ff0000; }
  .item::after { content: " (done)"; color: #00aa00; }
</style></head><body>
  <div id="i1" class="item" data-tag="alpha">First</div>
  <div id="i2" class="item" data-tag="beta">Second</div>
  <div id="i3" class="item" data-tag="gamma">Third</div>
</body></html>)HTML", "https://example.com/pseudo");

  auto* el1 = tab->window().document().getElementById("i1");
  auto* el2 = tab->window().document().getElementById("i2");
  EXPECT_TRUE(el1 != nullptr && el2 != nullptr);
  EXPECT_TRUE(el1->beforeStyle.has_value() && el1->beforeStyle->has_content);
  EXPECT_TRUE(el1->afterStyle.has_value() && el1->afterStyle->has_content);

  webrender::ResourceStore res;
  auto dl = tab->presShell().buildDisplayList(res, {0, 0}, 1);
  std::vector<std::string> texts;
  CollectDisplayTexts(dl, texts);
  std::string joined;
  for (const auto& t : texts) joined += t + "|";

  EXPECT_TRUE(joined.find("I. [alpha]") != std::string::npos);
  EXPECT_TRUE(joined.find("II. [beta]") != std::string::npos);
  EXPECT_TRUE(joined.find("III. [gamma]") != std::string::npos);
  EXPECT_TRUE(joined.find("(done)") != std::string::npos);
}

void TestDomLevel4ObserversMediaPermissions() {
  chrome::BrowserEngine engine(800, 600);
  auto* tab = engine.openTab("about:blank");

  // Генерируем реальный WAV 0.5 сек (22050 Гц) и кодируем в data: URI
  auto wavBuf = media::AudioBuffer::create(1, 11025, 22050);
  for (size_t i = 0; i < wavBuf.length; ++i) {
    wavBuf.channelData[0][i] = static_cast<float>(std::sin(2.0 * 3.14159265 * 440.0 * i / 22050.0) * 0.5);
  }
  auto wavBytes = media::EncodeWavPcm16(wavBuf);
  std::string wavDataUri = "data:audio/wav;base64," + security::crypto::Base64Encode(wavBytes);

  // Настраиваем разрешения в BrowserEngine до загрузки страницы
  engine.permissions().set("https://app.example.org", "notifications", chrome::PermissionState::Allow);
  engine.permissions().set("https://app.example.org", "clipboard-read", chrome::PermissionState::Deny);

  std::string html = R"(<!doctype html><html><head><style>
    body { margin: 0; }
    #box { width: 240px; height: 90px; background-color: #3366cc; }
    #far { position: absolute; top: 1800px; left: 0; width: 100px; height: 50px; }
  </style></head><body>
    <div id="host"><span id="mid">M</span></div>
    <div id="box" data-user-name="Ada"></div>
    <div id="far"></div>
    <audio id="snd"></audio>
  </body></html>)";
  tab->loadHtml(html, "https://app.example.org/demo");

  // 1. DocumentFragment, insertBefore, replaceChild, cloneNode, insertAdjacentHTML, dataset, CSSOM
  auto r1 = tab->evalJs(R"(
    const host = document.getElementById('host');
    const mid = document.getElementById('mid');
    const frag = document.createDocumentFragment();
    const a = document.createElement('b'); a.textContent = 'A';
    const b = document.createElement('i'); b.textContent = 'B';
    frag.appendChild(a);
    frag.appendChild(b);
    host.insertBefore(frag, mid);
    const fragEmpty = (frag.childNodes.length === 0);

    const rep = document.createElement('u'); rep.textContent = 'R';
    host.replaceChild(rep, mid);
    host.insertAdjacentHTML('beforeend', '<em>E</em>');
    const cloned = host.cloneNode(true);

    const box = document.getElementById('box');
    const dsRead = box.dataset.userName;
    box.dataset.roleId = 'admin-7';
    const dsAttr = box.getAttribute('data-role-id');

    `${fragEmpty}|${host.textContent}|${cloned.textContent}|${dsRead}|${dsAttr}|${box.offsetWidth}x${box.offsetHeight}`;
  )");
  EXPECT_TRUE(r1.ok);
  EXPECT_EQ(r1.value.toString(), "true|ABRE|ABRE|Ada|admin-7|240x90");

  // 2. ResizeObserver + IntersectionObserver
  auto r2 = tab->evalJs(R"(
    let roRes = '';
    let ioRes = [];
    const ro = new ResizeObserver((entries) => {
      const r = entries[0].contentRect;
      roRes = `${Math.round(r.width)}x${Math.round(r.height)}`;
    });
    ro.observe(document.getElementById('box'));

    const io = new IntersectionObserver((entries) => {
      for (const e of entries) {
        ioRes.push(`${e.target.id}:${e.isIntersecting}:${Math.round(e.intersectionRatio * 100)}`);
      }
    });
    io.observe(document.getElementById('box'));
    io.observe(document.getElementById('far'));
    'scheduled';
  )");
  EXPECT_TRUE(r2.ok);
  auto r2Check = tab->evalJs("`${roRes}|${ioRes.join(',')}`");
  EXPECT_TRUE(r2Check.ok);
  EXPECT_EQ(r2Check.value.toString(), "240x90|box:true:100,far:false:0");

  // 3. HTMLMediaElement / new Audio с реальным декодированием WAV
  auto r3 = tab->evalJs(
      "const a = new Audio('" + wavDataUri + "');"
      "let playOk = false;"
      "a.play().then(() => { playOk = !a.paused; });"
      "const cpt = a.canPlayType('audio/wav');"
      "const durOk = (a.duration > 0.45 && a.duration < 0.55);"
      "`${cpt}|${durOk}|${a.readyState}`;");
  EXPECT_TRUE(r3.ok);
  EXPECT_EQ(r3.value.toString(), "probably|true|4");
  EXPECT_EQ(tab->evalJs("playOk").value.toString(), "true");

  // 4. User Timing + Permissions + Clipboard (с блокировкой чтения при Deny)
  auto r4 = tab->evalJs(R"(
    performance.mark('t0', { startTime: 10 });
    performance.mark('t1', { startTime: 35 });
    const m = performance.measure('work', 't0', 't1');
    let permState = '';
    let clipWriteOk = false;
    let clipReadBlocked = false;
    navigator.permissions.query({ name: 'notifications' }).then((st) => {
      permState = st.state;
    });
    navigator.clipboard.writeText('hello-clip').then(() => { clipWriteOk = true; });
    navigator.clipboard.readText().catch((e) => { clipReadBlocked = (e.name === 'NotAllowedError'); });
    `${m.duration}|${performance.getEntriesByType('mark').length}`;
  )");
  EXPECT_TRUE(r4.ok);
  EXPECT_EQ(r4.value.toString(), "25|2");
  EXPECT_EQ(tab->evalJs("`${permState}|${clipWriteOk}|${clipReadBlocked}`").value.toString(),
            "granted|true|true");

  // 5. Персистентность permissions.json в профиле
  std::string profDir = "/tmp/ffcpp_modern_perm_profile";
  std::filesystem::remove_all(profDir);
  EXPECT_TRUE(engine.saveProfile(profDir));
  EXPECT_TRUE(std::filesystem::exists(profDir + "/permissions.json"));

  chrome::BrowserEngine engine2(800, 600);
  EXPECT_TRUE(engine2.loadProfile(profDir));
  EXPECT_EQ(engine2.permissions().get("https://app.example.org", "notifications"),
            chrome::PermissionState::Allow);
  EXPECT_EQ(engine2.permissions().get("https://app.example.org", "clipboard-read"),
            chrome::PermissionState::Deny);
  std::filesystem::remove_all(profDir);
}

void TestSpiderMonkeyIntlDataViewWeakMapAndDestructuring() {
  js::Runtime rt;

  // 1. Деструктурирующие параметры функций и стрелочных функций
  auto r1 = rt.evaluate(R"(
    const sumObj = ({ a, b: c = 10 }) => a + c;
    const withDef = ({ x = 7 } = {}) => x * 2;
    function sumArr([first, second = 5, ...rest]) {
      return first + second + rest.length;
    }
    let asyncRes = 0;
    Promise.resolve({ instance: { val: 42 } }).then(({ instance }) => {
      asyncRes = instance.val;
    });
    `${sumObj({ a: 5 })}|${sumObj({ a: 5, b: 3 })}|${withDef()}|${sumArr([1, 2, 3, 4])}`;
  )");
  rt.drainMicrotasks();
  EXPECT_TRUE(r1.ok);
  EXPECT_EQ(r1.value.toString(), "15|8|14|5");
  EXPECT_EQ(rt.evaluate("asyncRes").value.toString(), "42");

  // 2. Intl.getCanonicalLocales, NumberFormat, DateTimeFormat, Collator, PluralRules
  auto r2 = rt.evaluate(R"(
    const locs = Intl.getCanonicalLocales(['en-us', 'RU-ru', 'en-US']);
    const nfEn = new Intl.NumberFormat('en-US', { style: 'currency', currency: 'USD' });
    const nfRu = new Intl.NumberFormat('ru-RU', { minimumFractionDigits: 2, maximumFractionDigits: 2 });
    const nfPct = new Intl.NumberFormat('en-US', { style: 'percent' });
    const parts = nfEn.formatToParts(1234.5);

    const dtfEn = new Intl.DateTimeFormat('en-US', {
      year: 'numeric', month: 'long', day: 'numeric', weekday: 'long', timeZone: 'UTC'
    });
    const dtfIso = dtfEn.format(Date.UTC(2026, 6, 4, 15, 30, 0));

    const col = new Intl.Collator('en-US', { numeric: true, sensitivity: 'base' });
    const sorted = ['file10', 'file2', 'file1'].sort((a, b) => col.compare(a, b));
    const eqCase = (col.compare('Hello', 'hello') === 0);

    const prRu = new Intl.PluralRules('ru-RU');
    const prOrd = new Intl.PluralRules('en-US', { type: 'ordinal' });

    let badLocaleThrew = false;
    try { Intl.getCanonicalLocales('bad_locale_!!!'); } catch (e) { badLocaleThrew = true; }

    [
      locs.join(','),
      nfEn.format(1234.5),
      nfRu.format(1234.5),
      nfPct.format(0.75),
      parts.some(p => p.type === 'currency'),
      dtfIso,
      sorted.join(','),
      eqCase,
      `${prRu.select(1)}/${prRu.select(2)}/${prRu.select(5)}/${prRu.select(11)}/${prRu.select(21)}`,
      `${prOrd.select(1)}/${prOrd.select(2)}/${prOrd.select(3)}/${prOrd.select(11)}`,
      badLocaleThrew
    ].join('|');
  )");
  EXPECT_TRUE(r2.ok);
  EXPECT_EQ(
      r2.value.toString(),
      "en-US,ru-RU|$1,234.50|1 234,50|75%|true|Saturday, July 4, 2026|file1,file2,file10|true|one/few/many/many/one|one/two/few/other|true");

  // 3. ArrayBuffer + DataView (big-endian vs little-endian + RangeError OOB)
  auto r3 = rt.evaluate(R"(
    const ab = new ArrayBuffer(16);
    const dv = new DataView(ab, 2, 12);
    dv.setUint16(0, 0x1234, false); // big-endian
    dv.setInt32(2, -123456, true);  // little-endian
    dv.setFloat64(4, 3.141592653589793, true);
    const b0 = dv.getUint8(0);
    const b1 = dv.getUint8(1);
    const le16 = dv.getUint16(0, true);
    const f64 = dv.getFloat64(4, true);
    let oobThrew = false;
    try { dv.getUint32(10); } catch (e) { oobThrew = (e.name === 'RangeError'); }
    const isV = ArrayBuffer.isView(dv) && !ArrayBuffer.isView(ab);
    `${b0 === 0x12 && b1 === 0x34}|${le16 === 0x3412}|${Math.abs(f64 - 3.141592653589793) < 1e-12}|${oobThrew}|${isV}`;
  )");
  EXPECT_TRUE(r3.ok);
  EXPECT_EQ(r3.value.toString(), "true|true|true|true|true");

  // 4. WeakMap, WeakSet, structuredClone (циклы!), ES2022+ методы
  auto r4 = rt.evaluate(R"(
    const k1 = { id: 1 };
    const wm = new WeakMap([[k1, 'secret']]);
    const ws = new WeakSet([k1]);
    let primThrew = false;
    try { wm.set('nope', 1); } catch (e) { primThrew = (e.name === 'TypeError'); }

    const orig = { n: 7, arr: [10, 20, 30], m: new Map([['a', 1]]), s: new Set([2, 3]), u8: new Uint8Array([5, 9]) };
    orig.self = orig;
    const copy = structuredClone(orig);
    copy.arr.push(99);
    const cycleOk = (copy !== orig && copy.self === copy && orig.arr.length === 3 && copy.m.get('a') === 1 && copy.u8[1] === 9);

    let fnCloneThrew = false;
    try { structuredClone(() => 1); } catch (e) { fnCloneThrew = true; }

    const hasOwnOk = Object.hasOwn({ x: 1 }, 'x') && !Object.hasOwn({ x: 1 }, 'toString');
    const atOk = ([10, 20, 30].at(-1) === 30) && ('Firefox'.at(-1) === 'x');
    const repAll = 'a-b-c'.replaceAll('-', '_');
    const agg = new AggregateError([new Error('e1'), new Error('e2')], 'many', { cause: 'root' });
    const dex = new DOMException('bad clone', 'DataCloneError');

    `${wm.get(k1)}|${ws.has(k1)}|${primThrew}|${cycleOk}|${fnCloneThrew}|${hasOwnOk}|${atOk}|${repAll}|${agg.errors.length}:${agg.cause}|${dex.name}:${dex.code}`;
  )");
  EXPECT_TRUE(r4.ok);
  EXPECT_EQ(r4.value.toString(),
            "secret|true|true|true|true|true|true|a_b_c|2:root|DataCloneError:25");

  // Проверяем выживание WeakMap после GC
  rt.collectGarbage();
  EXPECT_EQ(rt.evaluate("wm.get(k1)").value.toString(), "secret");
}

void TestPdfExportReaderModeAndFindInPage() {
  chrome::BrowserEngine engine(800, 600);
  auto* tab = engine.openTab("about:blank");

  // Богатая статья с навигацией, сайдбаром, рекламой и длинным текстом (для многостраничного PDF)
  std::string longParagraphs;
  for (int i = 1; i <= 18; ++i) {
    longParagraphs +=
        "<p>Section " + std::to_string(i) +
        ": Firefox-CPP implements Gecko layout, Stylo CSS cascade, WebRender display lists, "
        "SpiderMonkey bytecode execution, and vector PDF printing with full upstream architectural parity.</p>\n";
  }

  // Миниатюрный валидный 2x2 PNG (через SWGL EncodePng) для теста Image XObject в PDF
  webrender::swgl::Framebuffer mini(2, 2);
  mini.clear(webrender::ColorF::fromU8(255, 100, 0));
  auto pngBytes = webrender::swgl::EncodePng(mini);
  std::string pngDataUri = "data:image/png;base64," + security::crypto::Base64Encode(pngBytes);

  std::string articleHtml =
      "<!doctype html><html><head>"
      "<title>Firefox Architecture Deep Dive</title>"
      "<meta name='author' content='Mozilla Engineering'>"
      "<meta name='description' content='Technical overview of Gecko and WebRender'>"
      "<style>"
      "body { margin: 20px; font-size: 16px; }"
      ".card { border: 2px solid #224488; border-radius: 8px; padding: 12px; background-color: #f4f6fa; }"
      "p { margin-bottom: 48px; }"
      "</style></head><body>"
      "<nav class='menu'><a href='/home'>Home</a> <a href='/about'>About</a></nav>"
      "<aside class='sidebar advertisement'>Buy widgets now! Click here!</aside>"
      "<article class='content-main card'>"
      "<h1>Firefox Architecture Deep Dive</h1>"
      "<img src='" + pngDataUri + "' width='32' height='32' alt='logo'>"
      + longParagraphs +
      "</article>"
      "<footer>Copyright 2026</footer>"
      "</body></html>";

  tab->loadHtml(articleHtml, "https://hacks.mozilla.org/architecture");

  // 1. Векторный PDF 1.4 экспорт (несжатый для инспекции PDF операторов + сжатый в файл)
  webrender::pdf::PdfPageOptions rawOpts;
  rawOpts.compressStreams = false;
  auto pdfRes = tab->exportPdfBytes(rawOpts);
  EXPECT_TRUE(pdfRes.ok);
  EXPECT_TRUE(pdfRes.pageCount >= 2);
  EXPECT_TRUE(pdfRes.imageCount >= 1);
  std::string pdfStr(reinterpret_cast<const char*>(pdfRes.bytes.data()), pdfRes.bytes.size());
  EXPECT_TRUE(pdfStr.rfind("%PDF-1.4\n", 0) == 0);
  EXPECT_TRUE(pdfStr.find("xref\n") != std::string::npos);
  EXPECT_TRUE(pdfStr.find("trailer\n") != std::string::npos);
  EXPECT_TRUE(pdfStr.find("startxref\n") != std::string::npos);
  EXPECT_TRUE(pdfStr.find("%%EOF") != std::string::npos);
  EXPECT_TRUE(pdfStr.find("/Subtype /Image") != std::string::npos);
  EXPECT_TRUE(pdfStr.find("Firefox Architecture Deep Dive") != std::string::npos);

  std::string pdfFile = "/tmp/ffcpp_modern_test.pdf";
  EXPECT_TRUE(tab->exportPdf(pdfFile));
  EXPECT_TRUE(std::filesystem::exists(pdfFile) && std::filesystem::file_size(pdfFile) > 500);
  std::filesystem::remove(pdfFile);

  // 2. Firefox Reader Mode (Readability)
  auto art = tab->extractReaderArticle();
  EXPECT_TRUE(art.isReadable);
  EXPECT_EQ(art.title, "Firefox Architecture Deep Dive");
  EXPECT_EQ(art.byline, "Mozilla Engineering");
  EXPECT_TRUE(art.wordCount >= 150);
  EXPECT_TRUE(art.readingTimeMinutes >= 1);
  EXPECT_TRUE(art.cleanHtml.find("WebRender") != std::string::npos);
  EXPECT_TRUE(art.cleanHtml.find("Buy widgets") == std::string::npos);
  std::string readerPage = chrome::ReaderModeExtractor::renderAboutReaderHtml(
      art, "https://hacks.mozilla.org/architecture");
  EXPECT_TRUE(readerPage.find("Firefox Architecture Deep Dive") != std::string::npos);
  EXPECT_TRUE(readerPage.find("Mozilla Engineering") != std::string::npos);

  // 3. Find-in-Page с опциями wholeWord, caseSensitive, wrapAround и геометрией PresShell
  chrome::FindOptions fopts;
  fopts.caseSensitive = true;
  fopts.wholeWord = true;
  fopts.wrapAround = true;
  size_t found = tab->findInPageDetailed("WebRender", fopts);
  EXPECT_EQ(found, 18u);
  const auto* m0 = tab->finder().currentMatch();
  EXPECT_TRUE(m0 != nullptr && m0->hasBounds && m0->elementBounds.width > 0.0f);
  const auto* m1 = tab->finder().nextMatch();
  EXPECT_TRUE(m1 != nullptr && tab->finder().currentIndex() == 1u);
  const auto* mPrev = tab->finder().prevMatch();
  EXPECT_TRUE(mPrev != nullptr && tab->finder().currentIndex() == 0u);
  // Проверяем перенос по кругу назад -> последний элемент (17)
  const auto* mWrap = tab->finder().prevMatch();
  EXPECT_TRUE(mWrap != nullptr && tab->finder().currentIndex() == 17u);
  // wholeWord отсекает частичные совпадения
  EXPECT_EQ(tab->findInPageDetailed("WebRend", fopts), 0u);
}

}  // namespace

int main() {
  TestCssPseudoElementsAndCounters();
  TestDomLevel4ObserversMediaPermissions();
  TestSpiderMonkeyIntlDataViewWeakMapAndDestructuring();
  TestPdfExportReaderModeAndFindInPage();

  std::cout << "[dom_layout_modern_test] Passed: " << gPassed
            << ", Failed: " << gFailed << "\n";
  return gFailed == 0 ? 0 : 1;
}
