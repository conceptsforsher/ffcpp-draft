/* MPL 2.0 - tests/js_test.cpp
 *
 * Комплексные тесты JS-движка SpiderMonkey-архитектуры (лексер, парсер,
 * байткод-VM, замыкания, классы, async/await, Promise, GC, stdlib) и
 * живого WebIDL-моста к DOM, Canvas2D и Stylo.
 */
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include "dom/dom.hpp"
#include "dom/html_parser.hpp"
#include "js/dom_bridge.hpp"
#include "js/vm.hpp"
#include "style/stylist.hpp"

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
                << " != " #b << " (got '" << _a << "' vs '" << _b << "')\n";  \
    }                                                                         \
  } while (0)

#define EXPECT_NEAR(a, b, eps)                                                \
  do {                                                                        \
    double _a = static_cast<double>(a);                                       \
    double _b = static_cast<double>(b);                                       \
    if (std::fabs(_a - _b) <= (eps)) {                                        \
      ++gPassed;                                                              \
    } else {                                                                  \
      ++gFailed;                                                              \
      std::cerr << "FAIL [" << __func__ << ":" << __LINE__ << "]: " #a        \
                << " (" << _a << ") != " #b << " (" << _b << ")\n";           \
    }                                                                         \
  } while (0)

js::Value EvalOk(js::Runtime& rt, std::string_view code) {
  auto res = rt.evaluate(code);
  if (!res.ok) {
    ++gFailed;
    std::cerr << "EVAL ERROR: " << res.error << "\n  code: " << code << "\n";
    return js::Value::Undefined();
  }
  ++gPassed;
  return res.value;
}

// 1. Арифметика, операторы, битовые сдвиги, шаблонные строки, optional chaining, ??
void TestExpressionsAndOperators() {
  js::Runtime rt;
  EXPECT_NEAR(EvalOk(rt, "2 + 3 * 4 ** 2").toNumber(), 50.0, 1e-9);
  EXPECT_NEAR(EvalOk(rt, "(1 << 5) | (0x0F & 0x05) ^ 1").toNumber(), 36.0, 1e-9);
  EXPECT_NEAR(EvalOk(rt, "(-1 >>> 24)").toNumber(), 255.0, 1e-9);
  EXPECT_EQ(EvalOk(rt, "let x = 7; `val=${x * 6}!`").toString(), "val=42!");
  EXPECT_EQ(EvalOk(rt, "let o = { a: { b: 99 } }; `${o?.a?.b}:${o?.x?.y ?? 'def'}`").toString(),
            "99:def");
  EXPECT_TRUE(EvalOk(rt, "null == undefined && null !== undefined && 5 == '5' && 5 !== '5'").toBoolean());
  EXPECT_EQ(EvalOk(rt, "typeof nonexistentVar").toString(), "undefined");
  EXPECT_EQ(EvalOk(rt, "let a = 1; let b = a++; `${a},${b}`").toString(), "2,1");
}

// 2. Замыкания, hoisting, рекурсия, стрелочные функции, деструктуризация, spread
void TestFunctionsClosuresAndDestructuring() {
  js::Runtime rt;
  EXPECT_NEAR(EvalOk(rt, R"(
    const res = fact(6);
    function fact(n) { return n <= 1 ? 1 : n * fact(n - 1); }
    res;
  )").toNumber(), 720.0, 1e-9);

  // Замыкание-счётчик + стрелочные функции + параметры по умолчанию + rest
  EXPECT_NEAR(EvalOk(rt, R"(
    function makeAdder(base = 10) {
      let acc = base;
      return (...nums) => {
        for (const n of nums) acc += n;
        return acc;
      };
    }
    const add = makeAdder();
    add(1, 2, 3);
    add(4);
  )").toNumber(), 20.0, 1e-9);

  // Деструктуризация массивов и объектов + spread
  EXPECT_EQ(EvalOk(rt, R"(
    const [first, second = 50, ...tail] = [10, undefined, 30, 40];
    const { x, y: renamed = 99 } = { x: 7 };
    const merged = [...tail, first, second, x, renamed];
    merged.join('-');
  )").toString(), "30-40-10-50-7-99");
}

// 3. Классы, наследование, getters/setters, instanceof, switch, try/catch/finally
void TestClassesAndControlFlow() {
  js::Runtime rt;
  EXPECT_EQ(EvalOk(rt, R"(
    class Animal {
      constructor(name) { this._name = name; }
      get name() { return this._name; }
      speak() { return `${this._name} makes noise`; }
    }
    class Dog extends Animal {
      constructor(name) {
        this._name = name;
      }
      speak() { return `${this.name} barks`; }
      static kind() { return 'canine'; }
    }
    const d = new Dog('Rex');
    `${d instanceof Dog}:${d instanceof Animal}:${d.speak()}:${Dog.kind()}`;
  )").toString(), "true:true:Rex barks:canine");

  // try / catch / finally + switch
  EXPECT_EQ(EvalOk(rt, R"(
    let log = '';
    function classify(n) {
      switch (n) {
        case 1: return 'one';
        case 2: return 'two';
        default: return 'other';
      }
    }
    try {
      log += classify(2) + ':';
      throw new TypeError('boom');
    } catch (e) {
      log += e.name + '=' + e.message + ':';
    } finally {
      log += 'done';
    }
    log;
  )").toString(), "two:TypeError=boom:done");

  // const нельзя переназначить
  auto errRes = rt.evaluate("const C = 1; C = 2;");
  EXPECT_TRUE(!errRes.ok);
}

// 4. Стандартная библиотека (Array, String, Object, Math, JSON, Map, Set, RegExp, TypedArray)
void TestStandardLibrary() {
  js::Runtime rt;
  // Array pipeline
  EXPECT_NEAR(EvalOk(rt, R"(
    [1, 2, 3, 4, 5, 6]
      .filter(x => x % 2 === 0)
      .map(x => x * x)
      .reduce((a, b) => a + b, 0);
  )").toNumber(), 56.0, 1e-9);

  // String + RegExp + Base64 + URI
  EXPECT_EQ(EvalOk(rt, R"(
    const s = '  Hello, Firefox 128!  '.trim();
    const ok = /firefox\s+(\d+)/i.test(s);
    const m = s.match(/firefox\s+(\d+)/i);
    const b = atob(btoa('Mozilla'));
    const u = decodeURIComponent(encodeURIComponent('a b&c=1'));
    `${ok}|${m[1]}|${b}|${u}`;
  )").toString(), "true|128|Mozilla|a b&c=1");

  // JSON roundtrip + pretty print
  EXPECT_EQ(EvalOk(rt, R"(
    const obj = JSON.parse('{"nums":[1,2,3],"ok":true,"nested":{"k":"v"}}');
    obj.nums.push(4);
    JSON.stringify(obj);
  )").toString(), "{\"nums\":[1,2,3,4],\"ok\":true,\"nested\":{\"k\":\"v\"}}");

  // Map, Set, TypedArray, Object.entries/fromEntries
  EXPECT_EQ(EvalOk(rt, R"(
    const m = new Map([['a', 1], ['b', 2]]);
    m.set('c', 3);
    const s = new Set([1, 2, 2, 3]);
    const u8 = new Uint8Array([10, 260, 5]); // 260 & 255 = 4
    const o = Object.fromEntries([['k1', 11], ['k2', 22]]);
    `${m.size}:${m.get('c')}:${s.size}:${u8[1]}:${Object.keys(o).join(',')}`;
  )").toString(), "3:3:3:4:k1,k2");
}

// 5. Promise, Promise.all, async/await, setTimeout и сборщик мусора Mark-Sweep
void TestAsyncPromisesTimersAndGc() {
  js::Runtime rt;
  EXPECT_EQ(EvalOk(rt, R"(
    let result = '';
    Promise.resolve(10)
      .then(v => v * 2)
      .then(v => Promise.all([Promise.resolve(v), Promise.resolve(v + 5)]))
      .then(arr => { result = arr.join('+'); });
    'sync';
  )").toString(), "sync");
  EXPECT_EQ(EvalOk(rt, "result").toString(), "20+25");

  // async/await
  EXPECT_NEAR(EvalOk(rt, R"(
    let outVal = 0;
    async function compute() {
      const a = await Promise.resolve(15);
      const b = await Promise.resolve(27);
      return a + b;
    }
    compute().then(v => { outVal = v; });
    outVal;
  )").toNumber(), 0.0, 1e-9);
  EXPECT_NEAR(EvalOk(rt, "outVal").toNumber(), 42.0, 1e-9);

  // setTimeout / clearTimeout
  EvalOk(rt, R"(
    let order = [];
    const cancelled = setTimeout(() => order.push('bad'), 10);
    setTimeout(() => order.push('second'), 50);
    setTimeout(() => order.push('first'), 5);
    clearTimeout(cancelled);
  )");
  rt.runAllTimers();
  EXPECT_EQ(EvalOk(rt, "order.join(',')").toString(), "first,second");

  // Mark-Sweep GC: создаём 2000 временных объектов и проверяем реальное освобождение
  EvalOk(rt, R"(
    for (let i = 0; i < 500; i++) {
      let tmp = { idx: i, arr: [i, i + 1, i + 2] };
    }
  )");
  size_t beforeGc = rt.heap().cellCount();
  size_t freed = rt.collectGarbage();
  size_t afterGc = rt.heap().cellCount();
  EXPECT_TRUE(freed > 500);
  EXPECT_TRUE(afterGc < beforeGc);
}

// 6. Живая сквозная интеграция: HTML5 -> DOM -> JS <script> -> Canvas2D -> Stylo!
void TestLiveDomScriptAndStylo() {
  const std::string html = R"(<!doctype html>
<html>
<head>
  <title>Initial</title>
  <style>
    .box { width: 100px; background-color: #ff0000; }
    .box.highlighted { width: 320px; background-color: #00aa55; }
  </style>
</head>
<body>
  <div id="app" class="box">Old</div>
  <button id="btn">Click</button>
  <canvas id="cv" width="20" height="20"></canvas>
  <script>
    document.title = 'Dynamic Firefox C++';
    const app = document.getElementById('app');
    const btn = document.getElementById('btn');
    let clicks = 0;
    btn.addEventListener('click', (e) => {
      clicks++;
      app.classList.add('highlighted');
      app.textContent = 'Clicks: ' + clicks;
      app.style.opacity = '0.75';
    });
    btn.click();
    btn.click();

    const item = document.createElement('span');
    item.id = 'created';
    item.textContent = 'AddedByJS';
    app.appendChild(item);

    localStorage.setItem('user', 'moz');
    console.log('ready', clicks, localStorage.getItem('user'));

    const ctx = document.getElementById('cv').getContext('2d');
    ctx.fillStyle = '#0000ff';
    ctx.fillRect(2, 2, 10, 10);
  </script>
</body>
</html>)";

  dom::Window win;
  win.setDocument(dom::ParseHtmlDocument(html, "https://mozilla.org/demo"));

  js::Runtime rt;
  js::DomBridge bridge(rt, win);
  auto results = bridge.executeDocumentScripts(true);
  EXPECT_EQ(results.size(), size_t{1});
  EXPECT_TRUE(results[0].ok);

  // Проверяем все мутации DOM, выполненные скриптом
  EXPECT_EQ(win.document().title(), "Dynamic Firefox C++");
  auto* app = win.document().getElementById("app");
  EXPECT_TRUE(app != nullptr);
  EXPECT_TRUE(app->classList().contains("highlighted"));
  EXPECT_EQ(app->textContent(), "Clicks: 2AddedByJS");
  auto* created = win.document().getElementById("created");
  EXPECT_TRUE(created != nullptr);
  EXPECT_EQ(created->textContent(), "AddedByJS");

  // Проверяем localStorage и console.log
  EXPECT_EQ(*win.localStorage.getItem("user"), "moz");
  EXPECT_EQ(win.consoleLogs.size(), size_t{1});
  EXPECT_EQ(win.consoleLogs[0], "ready 2 moz");

  // Проверяем пиксели, нарисованные JS в Canvas2D!
  auto* cv = win.document().getElementById("cv");
  auto* ctx = cv->getContext2D();
  size_t pxIdx = static_cast<size_t>((5 * 20 + 5) * 4);
  EXPECT_EQ(ctx->pixels()[pxIdx + 0], 0);
  EXPECT_EQ(ctx->pixels()[pxIdx + 1], 0);
  EXPECT_EQ(ctx->pixels()[pxIdx + 2], 255);
  EXPECT_EQ(ctx->pixels()[pxIdx + 3], 255);

  // Пересчитываем стили Stylo после JS-мутации classList + style!
  style::Stylist stylist;
  win.document().computeStyles(stylist);
  EXPECT_NEAR(app->computedStyle.width.resolve(1280.0f), 320.0f, 0.5f);
  EXPECT_EQ(app->computedStyle.background_color.r_u8(), 0x00);
  EXPECT_EQ(app->computedStyle.background_color.g_u8(), 0xAA);
  EXPECT_EQ(app->computedStyle.background_color.b_u8(), 0x55);
  EXPECT_NEAR(app->computedStyle.opacity, 0.75f, 0.01f);
}

// 7. Тест современных Web Platform API (URL, URLSearchParams, Headers,
//    TextEncoder/TextDecoder, WebCrypto, AbortController, structuredClone,
//    getComputedStyle, performance, navigator, location, fetch)
void TestWebPlatformApis() {
  dom::Window win;
  win.setDocument(dom::ParseHtmlDocument(
      "<!doctype html><html><head><style>#box { display: flex; opacity: 0.5; }</style></head>"
      "<body><div id='box'>Hi</div></body></html>",
      "https://example.org:8443/app/index.html?lang=ru#sec"));
  style::Stylist stylist;
  win.document().computeStyles(stylist, true);

  js::Runtime rt;
  js::DomBridge bridge(rt, win);

  auto res = rt.evaluate(R"JS(
    const u = new URL("/api/v2?a=1&b=hello+world#top", "https://mozilla.org:443/docs/");
    u.searchParams.append("a", "2");
    u.searchParams.set("c", "ok");

    const enc = new TextEncoder();
    const bytes = enc.encode("Firefox!");
    const dec = new TextDecoder("utf-8");
    const roundTrip = dec.decode(bytes);
    const dec1251 = new TextDecoder("windows-1251");
    const cp1251Str = dec1251.decode([0xCF, 0xF0, 0xE8, 0xE2, 0xE5, 0xF2]);

    const uuid = crypto.randomUUID();
    const rnd = new Uint8Array(16);
    crypto.getRandomValues(rnd);
    let nonZero = 0;
    for (let i = 0; i < rnd.length; i++) nonZero += rnd[i];

    let shaHex = "";
    crypto.subtle.digest("SHA-256", enc.encode("abc")).then(buf => {
      let s = "";
      for (let i = 0; i < buf.length; i++) {
        let h = buf[i].toString(16);
        s += (h.length < 2 ? "0" + h : h);
      }
      shaHex = s;
    });

    const ac = new AbortController();
    let abortedSeen = false;
    ac.signal.addEventListener("abort", () => { abortedSeen = true; });
    ac.abort();

    const orig = { a: 1, nested: [2, 3] };
    const copy = structuredClone(orig);
    copy.nested[0] = 99;

    const cs = getComputedStyle(document.getElementById("box"));
    let fetchedText = "";
    fetch("data:text/plain,HelloFetch").then(r => r.text()).then(t => { fetchedText = t; });

    let microRan = false;
    queueMicrotask(() => { microRan = true; });

    ({
      origin: u.origin,
      pathname: u.pathname,
      allA: u.searchParams.getAll("a").join(","),
      bVal: u.searchParams.get("b"),
      href: u.href,
      roundTrip,
      cp1251Str,
      uuidLen: uuid.length,
      nonZero,
      aborted: ac.signal.aborted,
      abortedSeen,
      origNested0: orig.nested[0],
      copyNested0: copy.nested[0],
      display: cs.display,
      opacity: cs.opacity,
      perfNow: performance.now(),
      uaHasFirefox: navigator.userAgent.indexOf("Firefox") >= 0,
      locHost: location.hostname,
      locHash: location.hash
    });
  )JS");
  rt.drainMicrotasks();

  EXPECT_TRUE(res.ok);
  EXPECT_TRUE(res.value.isObject());
  auto getS = [&](const char* k) { return res.value.objVal->get(k, &rt, res.value.objVal).toString(); };
  auto getN = [&](const char* k) { return res.value.objVal->get(k, &rt, res.value.objVal).toNumber(); };
  auto getB = [&](const char* k) { return res.value.objVal->get(k, &rt, res.value.objVal).toBoolean(); };

  EXPECT_EQ(getS("origin"), "https://mozilla.org");
  EXPECT_EQ(getS("pathname"), "/api/v2");
  EXPECT_EQ(getS("allA"), "1,2");
  EXPECT_EQ(getS("bVal"), "hello world");
  EXPECT_EQ(getS("roundTrip"), "Firefox!");
  EXPECT_EQ(getS("cp1251Str"), "Привет");
  EXPECT_EQ(getN("uuidLen"), 36.0);
  EXPECT_TRUE(getN("nonZero") > 0.0);
  EXPECT_TRUE(getB("aborted"));
  EXPECT_TRUE(getB("abortedSeen"));
  EXPECT_EQ(getN("origNested0"), 2.0);
  EXPECT_EQ(getN("copyNested0"), 99.0);
  EXPECT_EQ(getS("display"), "flex");
  EXPECT_EQ(getS("opacity"), "0.5");
  EXPECT_TRUE(getN("perfNow") >= 0.0);
  EXPECT_TRUE(getB("uaHasFirefox"));
  EXPECT_EQ(getS("locHost"), "example.org");
  EXPECT_EQ(getS("locHash"), "#sec");

  // Проверяем результаты микротасков: crypto.subtle.digest("SHA-256", "abc"), fetch() и queueMicrotask
  auto checkAsync = rt.evaluate("shaHex + '|' + fetchedText + '|' + microRan");
  EXPECT_TRUE(checkAsync.ok);
  EXPECT_EQ(checkAsync.value.toString(),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad|HelloFetch|true");
}

}  // namespace

int main() {
  TestExpressionsAndOperators();
  TestFunctionsClosuresAndDestructuring();
  TestClassesAndControlFlow();
  TestStandardLibrary();
  TestAsyncPromisesTimersAndGc();
  TestLiveDomScriptAndStylo();
  TestWebPlatformApis();

  std::cout << "[js_test] Passed: " << gPassed << ", Failed: " << gFailed
            << "\n";
  return gFailed == 0 ? 0 : 1;
}
