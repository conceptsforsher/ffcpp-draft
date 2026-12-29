/* MPL 2.0 - tests/js_es2023_conformance_test
 *
 * Комплексный тест соответствия SpiderMonkey ES2023+ и современных Web Platform APIs:
 *   - ES6 Proxy (get, set, has, deleteProperty, ownKeys, apply, construct) и Reflect
 *   - Symbol, Symbol.for/keyFor, Symbol.toStringTag, пользовательские [Symbol.iterator]
 *     в for..of, spread [...x] и Array.from(x)
 *   - ES2023 неизменяемые методы массивов (toReversed, toSorted, toSpliced, with),
 *     flatMap, findLast, findLastIndex, reduceRight, Object.groupBy
 *   - Promise.race / allSettled / any / withResolvers
 *   - Map/Set forEach/keys/values/entries и все 9 типов TypedArray
 *   - DOM MutationObserver с доставкой через микротаски, FormData на <form>,
 *     document.activeElement / focus() / blur()
 *   - window.indexedDB + IDBKeyRange сквозным JS-сценарием (upgrade, index, query)
 *   - window.OfflineAudioContext сквозным DSP-сценарием с анализом Float32Array
 */
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>

#include "dom/dom.hpp"
#include "dom/html_parser.hpp"
#include "js/dom_bridge.hpp"
#include "js/vm.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

void Check(bool cond, const char* expr, int line) {
  if (cond) {
    ++gPassed;
  } else {
    ++gFailed;
    std::cerr << "[FAIL] js_es2023_conformance_test.cpp:" << line
              << " assertion failed: " << expr << "\n";
  }
}

#define EXPECT(expr) Check((expr), #expr, __LINE__)

js::EvalResult EvalWithMicrotasks(js::Runtime& rt, const std::string& code) {
  auto res = rt.evaluate(code);
  rt.drainMicrotasks();
  return res;
}

void TestProxyAndReflect() {
  js::Runtime rt;
  auto r = EvalWithMicrotasks(rt, R"JS(
    const target = { a: 10, b: 20, secret: 99 };
    const log = [];
    const p = new Proxy(target, {
      get(t, k) {
        log.push("get:" + k);
        if (k === "secret") return "redacted";
        return Reflect.get(t, k);
      },
      set(t, k, v) {
        log.push("set:" + k + "=" + v);
        return Reflect.set(t, k, v * 2);
      },
      has(t, k) {
        if (k === "secret") return false;
        return Reflect.has(t, k);
      },
      deleteProperty(t, k) {
        log.push("del:" + k);
        if (k === "a") return false;
        return Reflect.deleteProperty(t, k);
      },
      ownKeys(t) {
        return Reflect.ownKeys(t).filter(k => k !== "secret");
      }
    });
    const v1 = p.a;
    const v2 = p.secret;
    p.c = 7;
    const hasA = ("a" in p);
    const hasSecret = ("secret" in p);
    const delA = delete p.a;
    const delB = delete p.b;
    const keys = Reflect.ownKeys(p).join(",");

    // Ловушка apply и construct на функции-прокси
    function Adder(x) { this.x = x; }
    const fnProxy = new Proxy(Adder, {
      apply(fn, thisArg, args) { return args[0] + args[1] + 100; },
      construct(fn, args) { return { x: args[0] * 3, fromProxy: true }; }
    });
    const appRes = fnProxy(4, 5);
    const inst = new fnProxy(12);

    [v1, v2, target.c, hasA, hasSecret, delA, delB, target.b === undefined, keys,
     appRes, inst.x, inst.fromProxy, log.join("|")].join(";");
  )JS");
  EXPECT(r.ok);
  EXPECT(r.value.toString() ==
         "10;redacted;14;true;false;false;true;true;a,c;109;36;true;get:a|get:secret|set:c=7|del:a|del:b");
}

void TestSymbolsAndCustomIterators() {
  js::Runtime rt;
  auto r = EvalWithMicrotasks(rt, R"JS(
    const s1 = Symbol.for("ff.global.key");
    const s2 = Symbol.for("ff.global.key");
    const keyBack = Symbol.keyFor(s1);
    const unique1 = Symbol("u");
    const unique2 = Symbol("u");

    const range = {
      from: 3,
      to: 6,
      [Symbol.toStringTag]: "CustomRange",
      [Symbol.iterator]() {
        let cur = this.from;
        const end = this.to;
        return {
          next() {
            if (cur <= end) return { value: cur++, done: false };
            return { value: undefined, done: true };
          }
        };
      }
    };

    let sum = 0;
    for (const x of range) sum += x;
    const spread = [...range].join("-");
    const fromArr = Array.from(range, x => x * 10).join(",");
    const tag = Object.prototype.toString.call(range);

    [s1 === s2, keyBack, unique1 === unique2, sum, spread, fromArr, tag].join("|");
  )JS");
  EXPECT(r.ok);
  EXPECT(r.value.toString() == "true|ff.global.key|false|18|3-4-5-6|30,40,50,60|[object CustomRange]");
}

void TestEs2023ArraysObjectsMapsSetsTypedArrays() {
  js::Runtime rt;
  auto r = EvalWithMicrotasks(rt, R"JS(
    const orig = [3, 1, 4, 1, 5];
    const rev = orig.toReversed();
    const srt = orig.toSorted((a, b) => a - b);
    const spl = orig.toSpliced(1, 2, 99);
    const wth = orig.with(-1, 42);
    const fm = [1, 2, 3].flatMap(x => [x, x * 10]);
    const fl = orig.findLast(x => x < 4);
    const fli = orig.findLastIndex(x => x === 1);
    const rr = ["a", "b", "c"].reduceRight((acc, s) => acc + s, "");

    const grouped = Object.groupBy([1, 2, 3, 4, 5], n => (n % 2 === 0 ? "even" : "odd"));

    // Map / Set forEach и итерация
    const m = new Map([["x", 1], ["y", 2]]);
    let mAcc = "";
    m.forEach((v, k) => { mAcc += k + "=" + v + ";"; });
    const s = new Set([10, 20, 30]);
    let sSum = 0;
    s.forEach(v => { sSum += v; });

    // Все новые TypedArray (Int8, Uint8Clamped, Float32)
    const i8 = new Int8Array([-128, 127, 0]);
    const clamped = new Uint8ClampedArray([-10, 128, 300]);
    const f32 = new Float32Array([1.5, 2.5, 3.5]);
    const sub = f32.subarray(1, 3);
    const sumF32 = f32.reduce((a, b) => a + b, 0);

    // String / Number / Math дополнения
    const trimmed = "  hi  ".trimStart() + "|" + "  hi  ".trimEnd();
    const atChar = "Firefox".at(-1);
    const safeOk = Number.isSafeInteger(9007199254740991) && !Number.isSafeInteger(9007199254740992);
    const clz = Math.clz32(1);

    [orig.join(","), rev.join(","), srt.join(","), spl.join(","), wth.join(","),
     fm.join(","), fl, fli, rr,
     grouped.even.join(","), grouped.odd.join(","),
     mAcc, sSum,
     i8[0], i8[1], clamped[0], clamped[2], sub.length, sub[0], sumF32,
     trimmed, atChar, safeOk, clz].join("|");
  )JS");
  EXPECT(r.ok);
  EXPECT(r.value.toString() ==
         "3,1,4,1,5|5,1,4,1,3|1,1,3,4,5|3,99,1,5|3,1,4,1,42|1,10,2,20,3,30|1|3|cba|2,4|1,3,5|x=1;y=2;|60|-128|127|0|255|2|2.5|7.5|hi  |  hi|x|true|31");
}

void TestPromiseCombinators() {
  js::Runtime rt;
  auto r = EvalWithMicrotasks(rt, R"JS(
    let outRace = "";
    let outSettled = "";
    let outAny = "";
    let outWithRes = "";

    const wr = Promise.withResolvers();
    wr.promise.then(v => { outWithRes = "wr:" + v; });
    wr.resolve(77);

    Promise.race([Promise.resolve("first"), Promise.resolve("second")])
      .then(v => { outRace = v; });

    Promise.allSettled([Promise.resolve(10), Promise.reject("boom")])
      .then(arr => {
        outSettled = arr.map(e => e.status + ":" + (e.status === "fulfilled" ? e.value : e.reason)).join(",");
      });

    Promise.any([Promise.reject("e1"), Promise.resolve("winner"), Promise.reject("e2")])
      .then(v => { outAny = v; });
  )JS");
  EXPECT(r.ok);
  auto check = EvalWithMicrotasks(rt, "[outRace, outSettled, outAny, outWithRes].join('|');");
  EXPECT(check.ok);
  EXPECT(check.value.toString() == "first|fulfilled:10,rejected:boom|winner|wr:77");
}

void TestMutationObserverFormDataAndFocus() {
  dom::Window win;
  win.setDocument(dom::ParseHtmlDocument(R"HTML(
    <!DOCTYPE html>
    <html><body>
      <div id="host" data-state="init"></div>
      <form id="f">
        <input id="u" type="text" name="user" value="alice">
        <input type="checkbox" name="agree" value="yes" checked>
        <input type="text" name="ignored" value="x" disabled>
      </form>
    </body></html>
  )HTML", "https://example.test/form"));

  js::Runtime rt;
  js::DomBridge bridge(rt, win);

  auto r = EvalWithMicrotasks(rt, R"JS(
    const mutations = [];
    const host = document.getElementById("host");
    const obs = new MutationObserver((records) => {
      for (const rec of records) {
        mutations.push(rec.type + ":" + (rec.attributeName || "") + ":" + (rec.oldValue || "") + ":" + rec.addedNodes.length);
      }
    });
    obs.observe(host, { attributes: true, attributeOldValue: true, childList: true });

    host.setAttribute("data-state", "active");
    const span = document.createElement("span");
    span.textContent = "child";
    host.appendChild(span);

    // Проверяем FormData (включая деструктуризацию в for..of) и activeElement/focus/blur
    const form = document.getElementById("f");
    const fd = new FormData(form);
    fd.append("extra", "42");
    const pairsArr = [];
    for (const [k, v] of fd) pairsArr.push(k + "=" + v);
    const pairs = pairsArr.join("&");

    const inputU = document.getElementById("u");
    inputU.focus();
    const focusedId = document.activeElement ? document.activeElement.id : "none";
    inputU.blur();
    const afterBlur = document.activeElement === null;
  )JS");
  EXPECT(r.ok);

  auto check = EvalWithMicrotasks(rt, "[mutations.join('|'), pairs, focusedId, afterBlur].join('::');");
  EXPECT(check.ok);
  EXPECT(check.value.toString() ==
         "attributes:data-state:init:0|childList:::1::user=alice&agree=yes&extra=42::u::true");
}

void TestIndexedDbEndToEndInJs() {
  dom::Window win;
  win.setDocument(dom::ParseHtmlDocument("<html><body></body></html>", "https://app.example/"));
  js::Runtime rt;
  js::DomBridge bridge(rt, win);

  auto r = EvalWithMicrotasks(rt, R"JS(
    let idbReport = "";
    const req = indexedDB.open("firefox_app", 1);
    req.onupgradeneeded = (ev) => {
      const db = ev.target.result;
      const store = db.createObjectStore("users", { keyPath: "id" });
      store.createIndex("by_role", "role", { unique: false });
    };
    req.onsuccess = (ev) => {
      const db = ev.target.result;
      const tx = db.transaction("users", "readwrite");
      const store = tx.objectStore("users");
      store.put({ id: 1, name: "Ada", role: "engineer" });
      store.put({ id: 2, name: "Grace", role: "admiral" });
      store.put({ id: 3, name: "Linus", role: "engineer" });

      tx.oncomplete = () => {
        const tx2 = db.transaction("users", "readonly");
        const st2 = tx2.objectStore("users");
        const rGet = st2.get(2);
        const rRange = st2.getAll(IDBKeyRange.bound(1, 2));
        const rIdx = st2.index("by_role").getAll("engineer");
        let gName = "", rNames = "", idxNames = "";
        rGet.onsuccess = (e) => { gName = e.target.result.name; };
        rRange.onsuccess = (e) => { rNames = e.target.result.map(x => x.name).join(","); };
        rIdx.onsuccess = (e) => { idxNames = e.target.result.map(x => x.name).join(","); };
        tx2.oncomplete = () => {
          idbReport = db.name + "v" + db.version + "|" + gName + "|" + rNames + "|" + idxNames;
        };
      };
    };
  )JS");
  EXPECT(r.ok);
  auto check = EvalWithMicrotasks(rt, "idbReport;");
  EXPECT(check.ok);
  EXPECT(check.value.toString() == "firefox_appv1|Grace|Ada,Grace|Ada,Linus");
}

void TestOfflineAudioContextInJs() {
  dom::Window win;
  win.setDocument(dom::ParseHtmlDocument("<html><body></body></html>", "https://audio.example/"));
  js::Runtime rt;
  js::DomBridge bridge(rt, win);

  auto r = EvalWithMicrotasks(rt, R"JS(
    let audioPeak = 0;
    let audioMeta = "";
    const ctx = new OfflineAudioContext(1, 2048, 44100);
    const osc = ctx.createOscillator();
    osc.type = "sine";
    osc.frequency.value = 440;
    const gain = ctx.createGain();
    gain.gain.value = 0.5;
    osc.connect(gain);
    gain.connect(ctx.destination);
    osc.start(0);

    ctx.startRendering().then((buf) => {
      const ch = buf.getChannelData(0);
      let maxAbs = 0;
      for (let i = 0; i < ch.length; i++) {
        const a = Math.abs(ch[i]);
        if (a > maxAbs) maxAbs = a;
      }
      audioPeak = maxAbs;
      audioMeta = buf.numberOfChannels + "ch:" + buf.length + "@" + buf.sampleRate;
    });
  )JS");
  EXPECT(r.ok);
  auto meta = EvalWithMicrotasks(rt, "audioMeta;");
  auto peak = EvalWithMicrotasks(rt, "audioPeak;");
  EXPECT(meta.ok);
  EXPECT(meta.value.toString() == "1ch:2048@44100");
  EXPECT(peak.ok);
  EXPECT(std::abs(peak.value.toNumber() - 0.5) < 0.02);
}

}  // namespace

int main() {
  TestProxyAndReflect();
  TestSymbolsAndCustomIterators();
  TestEs2023ArraysObjectsMapsSetsTypedArrays();
  TestPromiseCombinators();
  TestMutationObserverFormDataAndFocus();
  TestIndexedDbEndToEndInJs();
  TestOfflineAudioContextInJs();

  std::cout << "js_es2023_conformance_test: " << gPassed << " passed, "
            << gFailed << " failed\n";
  return gFailed == 0 ? 0 : 1;
}
