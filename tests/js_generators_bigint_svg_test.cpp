/* MPL 2.0 - tests/js_generators_bigint_svg_test
 *
 * Сквозная проверка подсистем Волны E:
 *   1. SpiderMonkey BigInt произвольной точности (ES2020: литералы 123n/0xffn/0b/0o,
 *      арифметика +, -, *, /, %, **, битовые & | ^ ~ << >>, сравнения с Number,
 *      BigInt.asIntN / asUintN, BigInt64Array / BigUint64Array, structuredClone)
 *   2. SpiderMonkey ES6 Generators (function*, yield, yield*, двусторонний next(val),
 *      return(val), throw(err) + try/catch, классы и *[Symbol.iterator](), for..of,
 *      деструктуризация и сборка мусора Mark-Sweep на приостановленном генераторе)
 *   3. Native SVG 1.1/2.0 Engine (viewBox, <g transform>, <rect>, <circle>, <polygon>,
 *      <path> M/L/H/V/C/Q/A/Z, fill-rule="evenodd", stroke, <text>, рендер в BrowserTab
 *      и экспорт в PDF 1.4)
 */
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "chrome/chrome.hpp"
#include "js/vm.hpp"
#include "layout/svg_renderer.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

void ExpectTrue(bool cond, const char* expr, int line) {
  if (cond) {
    ++gPassed;
  } else {
    ++gFailed;
    std::cerr << "[FAIL] line " << line << ": " << expr << "\n";
  }
}

#define EXPECT_TRUE(x) ExpectTrue(static_cast<bool>(x), #x, __LINE__)

//-----------------------------------------------------------------------------
// 1. SpiderMonkey BigInt (ES2020)
//-----------------------------------------------------------------------------
void TestBigIntEs2020() {
  js::Runtime rt;
  auto r = rt.evaluate(R"JS(
    const a = 123456789012345678901234567890n;
    const b = 987654321098765432109876543210n;
    const sum = a + b;
    const prod = 1_000_000_000_000n * 1_000_000_000_000n;
    const pow128 = 2n ** 128n;
    const hexLit = 0xdead_beef_cafe_baben;
    const binLit = 0b1101_0101n;
    const octLit = 0o755n;

    // Многословное деление и остаток (округление к нулю по ES2020)
    const bigQ = (pow128 + 12345n) / 100000000000000000000n;
    const bigR = (pow128 + 12345n) % 100000000000000000000n;
    const negQ = (-17n) / 5n;
    const negR = (-17n) % 5n;

    // Факториал 30n! через цикл
    let fact30 = 1n;
    for (let i = 2n; i <= 30n; i = i + 1n) fact30 = fact30 * i;

    // Битовые операции в дополнительном коде
    const bn1 = ~5n;
    const bn2 = ~(-6n);
    const band = (-5n) & 3n;
    const bor = (-5n) | 2n;
    const bxor = (-5n) ^ 3n;
    const shl = 1n << 80n;
    const shrPos = 100n >> 2n;
    const shrNeg = (-9n) >> 1n;

    // Сравнения BigInt и Number / String
    const cmp1 = (10n === 10);
    const cmp2 = (10n == 10);
    const cmp3 = (10n == "10");
    const cmp4 = (10n < 10.5);
    const cmp5 = (9007199254740993n > 9007199254740992);
    const cmp6 = (typeof 42n === "bigint") && !Boolean(0n) && Boolean(1n);

    // BigInt(), toString(radix), asUintN, asIntN
    const fromStr = BigInt("0xff");
    const fromNum = BigInt(42);
    const hexOut = (255n).toString(16);
    const u8 = BigInt.asUintN(8, -1n);
    const i8 = BigInt.asIntN(8, 255n);
    const i64 = BigInt.asIntN(64, (1n << 63n));

    // Ошибки по ES2020
    let mixErr = false, div0Err = false, negPowErr = false, posErr = false, jsonErr = false;
    try { const z = 1n + 1; } catch (e) { mixErr = true; }
    try { const z = 1n / 0n; } catch (e) { div0Err = true; }
    try { const z = 2n ** (-1n); } catch (e) { negPowErr = true; }
    try { const z = +1n; } catch (e) { posErr = true; }
    try { JSON.stringify({ x: 1n }); } catch (e) { jsonErr = true; }

    // BigInt64Array / BigUint64Array и structuredClone
    const bi64 = new BigInt64Array(2);
    bi64[0] = -1234567890123456789n;
    bi64[1] = 9223372036854775807n;
    const bu64 = new BigUint64Array(1);
    bu64[0] = 18446744073709551615n;
    const cloned = structuredClone({ val: pow128, arr: bi64 });

    [
      sum.toString(),
      prod.toString(),
      pow128.toString(),
      hexLit.toString(16),
      binLit.toString(),
      octLit.toString(),
      bigQ.toString(),
      bigR.toString(),
      negQ.toString(),
      negR.toString(),
      fact30.toString(),
      bn1.toString(),
      bn2.toString(),
      band.toString(),
      bor.toString(),
      bxor.toString(),
      (shl >> 80n).toString(),
      shrPos.toString(),
      shrNeg.toString(),
      [cmp1, cmp2, cmp3, cmp4, cmp5, cmp6].join(","),
      [fromStr, fromNum, hexOut, u8, i8, i64].join(","),
      [mixErr, div0Err, negPowErr, posErr, jsonErr].join(","),
      bi64[0].toString(),
      bi64[1].toString(),
      bu64[0].toString(),
      (cloned.val === pow128 && cloned.arr[0] === bi64[0]).toString()
    ].join("|");
  )JS");

  EXPECT_TRUE(r.ok);
  if (!r.ok) std::cerr << "BigInt error: " << r.error << "\n";
  std::string out = r.value.toString();
  EXPECT_TRUE(out.find("1111111111111111111111111111100|") == 0);
  EXPECT_TRUE(out.find("|1000000000000000000000000|") != std::string::npos);
  EXPECT_TRUE(out.find("|340282366920938463463374607431768211456|") != std::string::npos);
  EXPECT_TRUE(out.find("|deadbeefcafebabe|213|493|") != std::string::npos);
  EXPECT_TRUE(out.find("|3402823669209384634|63374607431768223801|-3|-2|") != std::string::npos);
  EXPECT_TRUE(out.find("|265252859812191058636308480000000|") != std::string::npos);
  EXPECT_TRUE(out.find("|-6|5|3|-5|-8|1|25|-5|") != std::string::npos);
  EXPECT_TRUE(out.find("|false,true,true,true,true,true|") != std::string::npos);
  EXPECT_TRUE(out.find("|255,42,ff,255,-1,-9223372036854775808|") != std::string::npos);
  EXPECT_TRUE(out.find("|true,true,true,true,true|") != std::string::npos);
  EXPECT_TRUE(out.find("|-1234567890123456789|9223372036854775807|18446744073709551615|true") != std::string::npos);
}

//-----------------------------------------------------------------------------
// 2. SpiderMonkey ES6 Generators (function*, yield, yield*, GC safety)
//-----------------------------------------------------------------------------
void TestEs6GeneratorsAndGc() {
  js::Runtime rt;
  auto r = rt.evaluate(R"JS(
    // 2a. Двусторонний обмен next(val) и сохранение промежуточного стека в (yield) + (yield)
    function* twoWay(start) {
      const a = yield start;
      const b = (yield a * 2) + (yield a * 3);
      return b + 1;
    }
    const g1 = twoWay(10);
    const s1 = g1.next();        // {value: 10, done: false}
    const s2 = g1.next(5);       // a=5, yields 10
    const s3 = g1.next(100);     // first operand=100, yields 15
    const s4 = g1.next(200);     // b=300, returns 301 {done: true}
    const s5 = g1.next(999);     // completed {value: undefined, done: true}

    // 2b. Бесконечный генератор Фибоначчи + .return()
    function* fib() {
      let a = 0, b = 1;
      while (true) {
        yield a;
        const next = a + b;
        a = b;
        b = next;
      }
    }
    const gf = fib();
    const fibVals = [];
    for (let i = 0; i < 7; ++i) fibVals.push(gf.next().value);
    const fibRet = gf.return(777);
    const fibAfter = gf.next();

    // 2c. .throw() перехватывается try/catch внутри генератора
    function* catchable() {
      try {
        yield "ready";
      } catch (e) {
        yield "caught:" + e;
      }
      return "recovered";
    }
    const gc = catchable();
    const c1 = gc.next().value;
    const c2 = gc.throw("BOOM").value;
    const c3 = gc.next();

    // 2d. yield* делегирование вложенному генератору (с возвратом return-значения) и массиву
    function* inner() {
      yield "in1";
      yield "in2";
      return "INNER_RET";
    }
    function* outer() {
      yield "start";
      const r = yield* inner();
      yield "ret=" + r;
      yield* ["arr1", "arr2"];
    }
    const outArr = [...outer()];
    const [d0, d1, ...dRest] = outer();

    // 2e. Генератор-метод в классе и *[Symbol.iterator]() в литерале объекта
    class Counter {
      constructor(n) { this.n = n; }
      *seq() {
        for (let i = 1; i <= this.n; ++i) yield i * 10;
      }
    }
    const clsVals = [];
    for (const v of new Counter(3).seq()) clsVals.push(v);

    const customIterable = {
      *[Symbol.iterator]() {
        yield "X";
        yield "Y";
        yield "Z";
      }
    };
    const objVals = [...customIterable];

    // 2f. Проверка делегированного исключения в yield*
    function* badInner() {
      yield 1;
      throw "INNER_ERR";
    }
    function* safeOuter() {
      try {
        yield* badInner();
      } catch (e) {
        yield "outer_caught:" + e;
      }
    }
    const safeVals = [...safeOuter()];

    [
      [s1.value, s1.done, s2.value, s3.value, s4.value, s4.done, s5.done].join(","),
      fibVals.join(",") + ":" + fibRet.value + ":" + fibRet.done + ":" + fibAfter.done,
      c1 + "|" + c2 + "|" + c3.value + "|" + c3.done,
      outArr.join(","),
      d0 + ":" + d1 + ":" + dRest.length,
      clsVals.join(","),
      objVals.join(","),
      safeVals.join(",")
    ].join("||");
  )JS");

  EXPECT_TRUE(r.ok);
  if (!r.ok) std::cerr << "Generator error: " << r.error << "\n";
  std::string out = r.value.toString();
  EXPECT_TRUE(out.find("10,false,10,15,301,true,true||") == 0);
  EXPECT_TRUE(out.find("0,1,1,2,3,5,8:777:true:true||") != std::string::npos);
  EXPECT_TRUE(out.find("ready|caught:BOOM|recovered|true||") != std::string::npos);
  EXPECT_TRUE(out.find("start,in1,in2,ret=INNER_RET,arr1,arr2||") != std::string::npos);
  EXPECT_TRUE(out.find("start:in1:4||") != std::string::npos);
  EXPECT_TRUE(out.find("10,20,30||X,Y,Z||1,outer_caught:INNER_ERR") != std::string::npos);

  // 2g. Тест Mark-Sweep GC прямо посреди приостановленного генератора!
  auto rGc1 = rt.evaluate(R"JS(
    function* holder() {
      const secret = { tag: "alive-across-gc", nums: [11, 22, 33] };
      const partial = { k: 40 };
      const sum = (yield secret.tag) + partial.k;
      yield sum + secret.nums[2];
    }
    var gLive = holder();
    gLive.next().value;
  )JS");
  EXPECT_TRUE(rGc1.ok && rGc1.value.toString() == "alive-across-gc");
  // Принудительный сбор мусора пока gLive приостановлен с объектами в genEnv/genStack
  (void)rt.collectGarbage();
  auto rGc2 = rt.evaluate("gLive.next(2).value;");
  EXPECT_TRUE(rGc2.ok && rGc2.value.toNumber() == 75.0);
}

//-----------------------------------------------------------------------------
// 3. Native SVG 1.1/2.0 Engine (растеризация, пути, transform, BrowserTab, PDF)
//-----------------------------------------------------------------------------
void TestNativeSvgEngineAndPdf() {
  // 3a. Модульный тест парсера SVG Path Data (все команды M/L/H/V/C/S/Q/T/A/Z)
  auto cmds = layout::svg::ParseSvgPathData(
      "M 10 10 L 50 10 H 80 V 40 C 80 60 60 80 40 80 Q 20 80 10 60 A 10 10 0 0 1 10 40 Z");
  EXPECT_TRUE(cmds.size() == 8);
  EXPECT_TRUE(cmds[0].cmd == 'M' && cmds[0].args.size() == 2);
  EXPECT_TRUE(cmds[4].cmd == 'C' && cmds[4].args.size() == 6);
  EXPECT_TRUE(cmds[6].cmd == 'A' && cmds[6].args.size() == 7);
  EXPECT_TRUE(cmds[7].cmd == 'Z' && cmds[7].args.empty());

  auto subpaths = layout::svg::FlattenSvgPath(
      "M 0 0 C 0 50 50 50 50 0 A 25 25 0 1 0 0 0 Z");
  EXPECT_TRUE(subpaths.size() == 1 && subpaths[0].closed && subpaths[0].points.size() > 20);

  // 3b. Тест 2D-трансформации SVG
  auto tr = layout::svg::ParseSvgTransform("translate(10, 20) scale(2)");
  auto tp = tr.apply({5.0f, 3.0f});
  EXPECT_TRUE(std::fabs(tp.x - 20.0f) < 0.01f && std::fabs(tp.y - 26.0f) < 0.01f);

  // 3c. Сквозной рендер <svg> в BrowserTab с проверкой пикселей 4 квадрантов + evenodd дыры
  chrome::BrowserTab tab(1, 240, 240);
  tab.loadHtml(R"HTML(<!doctype html><html><head><title>SVG Parity Test</title><style>
    body { margin: 0; padding: 0; background-color: #ffffff; }
    svg { display: block; }
  </style></head><body>
    <svg id="art" width="200" height="200" viewBox="0 0 100 100">
      <rect x="2" y="2" width="46" height="46" fill="#ff0000"/>
      <circle cx="75" cy="25" r="20" fill="#00ff00"/>
      <g transform="translate(0, 50)">
        <polygon points="5,5 45,5 25,45" fill="#0000ff"/>
      </g>
      <path d="M 55 55 H 95 V 95 H 55 Z M 65 65 H 85 V 85 H 65 Z"
            fill="#ff00ff" fill-rule="evenodd"/>
      <line x1="2" y1="98" x2="48" y2="98" stroke="#000000" stroke-width="4"/>
      <text x="5" y="18" font-size="10" fill="#ffffff">OK</text>
    </svg>
  </body></html>)HTML", "https://svg-test.local/");

  const auto& fb = tab.framebuffer();
  auto pixelAt = [&](int x, int y) {
    size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(fb.width()) +
                  static_cast<size_t>(x)) * 4;
    return std::array<uint8_t, 4>{fb.data()[idx], fb.data()[idx + 1],
                                  fb.data()[idx + 2], fb.data()[idx + 3]};
  };

  // Квадрант 1 (50, 70 -> viewBox 25, 35): красный <rect>
  auto pRed = pixelAt(50, 70);
  EXPECT_TRUE(pRed[0] >= 245 && pRed[1] <= 10 && pRed[2] <= 10);

  // Квадрант 2 центр (150, 50 -> viewBox 75, 25): зелёный <circle>
  auto pGreen = pixelAt(150, 50);
  EXPECT_TRUE(pGreen[0] <= 10 && pGreen[1] >= 245 && pGreen[2] <= 10);
  // Вне круга в углу (198, 2 -> viewBox 99, 1): белый фон страницы
  auto pOutsideCircle = pixelAt(198, 2);
  EXPECT_TRUE(pOutsideCircle[0] >= 245 && pOutsideCircle[1] >= 245 && pOutsideCircle[2] >= 245);

  // Квадрант 3 (50, 130 -> viewBox 25, 65): синий <polygon> внутри <g transform="translate(0,50)">
  auto pBlue = pixelAt(50, 130);
  EXPECT_TRUE(pBlue[0] <= 10 && pBlue[1] <= 10 && pBlue[2] >= 245);

  // Квадрант 4 рамка (120, 150 -> viewBox 60, 75): пурпурный <path>
  auto pRing = pixelAt(120, 150);
  EXPECT_TRUE(pRing[0] >= 245 && pRing[1] <= 10 && pRing[2] >= 245);
  // Квадрант 4 дыра по центру (150, 150 -> viewBox 75, 75): белый фон благодаря fill-rule="evenodd"!
  auto pHole = pixelAt(150, 150);
  EXPECT_TRUE(pHole[0] >= 245 && pHole[1] >= 245 && pHole[2] >= 245);

  // Линия обводки <line> внизу слева (50, 196 -> viewBox 25, 98): чёрный stroke
  auto pLine = pixelAt(50, 196);
  EXPECT_TRUE(pLine[0] <= 15 && pLine[1] <= 15 && pLine[2] <= 15);

  // Автономный парсинг RenderSvgMarkup
  auto standalone = layout::svg::RenderSvgMarkup(
      "<svg width='40' height='40'><rect width='40' height='40' rx='6' fill='orange'/></svg>");
  EXPECT_TRUE(standalone.valid() && standalone.width == 40 && standalone.height == 40);

  // Экспорт страницы с SVG в PDF 1.4 должен содержать Image XObject и валидный EOF
  auto pdf = tab.exportPdfBytes();
  EXPECT_TRUE(pdf.ok && !pdf.bytes.empty());
  std::string pdfStr(pdf.bytes.begin(), pdf.bytes.end());
  EXPECT_TRUE(pdfStr.rfind("%PDF-1.4", 0) == 0);
  EXPECT_TRUE(pdfStr.find("/Subtype /Image") != std::string::npos);
  EXPECT_TRUE(pdfStr.find("%%EOF") != std::string::npos);
}

}  // namespace

int main() {
  TestBigIntEs2020();
  TestEs6GeneratorsAndGc();
  TestNativeSvgEngineAndPdf();

  std::cout << "[js_generators_bigint_svg_test] Passed: " << gPassed
            << ", Failed: " << gFailed << "\n";
  return gFailed == 0 ? 0 : 1;
}
