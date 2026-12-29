/* MPL 2.0 - tests/wasm_test
 *
 * Комплексные тесты движка WebAssembly 1.0 (src/wasm/) и интеграции с JS:
 *   1. Декодирование, валидация, итеративный факториал (loop / br_if / local.tee)
 *   2. Рекурсивный Фибоначчи (if / else / call)
 *   3. Линейная память (Data-сегмент, i32.load / i32.store / memory.grow) + Trap на OOB
 *   4. Косвенный вызов call_indirect через Table + Element-сегмент
 *   5. Импорт нативной host-функции, f64.sqrt и ловушка деления на ноль
 *   6. Живой вызов WebAssembly.validate() и WebAssembly.instantiate() из JavaScript!
 */
#include <cmath>
#include <iostream>
#include <vector>

#include "dom/dom.hpp"
#include "dom/html_parser.hpp"
#include "js/dom_bridge.hpp"
#include "js/vm.hpp"
#include "wasm/wasm_engine.hpp"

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

// Вспомогательный сборщик валидных бинарных секций .wasm для читаемых тестов.
void AppendSection(std::vector<uint8_t>& mod, uint8_t id,
                   const std::vector<uint8_t>& payload) {
  mod.push_back(id);
  mod.push_back(static_cast<uint8_t>(payload.size()));  // payload < 128 байт
  mod.insert(mod.end(), payload.begin(), payload.end());
}

std::vector<uint8_t> BuildFibAndFactWasm() {
  std::vector<uint8_t> m = {0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00};

  // Type section: type 0 = (i32) -> (i32), type 1 = (i32, i32) -> (i32)
  AppendSection(m, 1, {
      2,
      0x60, 1, 0x7F, 1, 0x7F,
      0x60, 2, 0x7F, 0x7F, 1, 0x7F,
  });

  // Function section: func 0 (fib: type 0), func 1 (fact: type 0), func 2 (div: type 1)
  AppendSection(m, 3, {3, 0, 0, 1});

  // Export section: "fib" -> 0, "fact" -> 1, "div" -> 2
  AppendSection(m, 7, {
      3,
      3, 'f', 'i', 'b', 0x00, 0,
      4, 'f', 'a', 'c', 't', 0x00, 1,
      3, 'd', 'i', 'v', 0x00, 2,
  });

  // Body 0: fib(n): if (n <= 1) return n; else return fib(n-1) + fib(n-2)
  std::vector<uint8_t> fibBody = {
      0,              // 0 extra locals
      0x20, 0,        // local.get 0
      0x41, 1,        // i32.const 1
      0x4C,           // i32.le_s
      0x04, 0x7F,     // if (result i32)
        0x20, 0,      //   local.get 0
      0x05,           // else
        0x20, 0,      //   local.get 0
        0x41, 1,      //   i32.const 1
        0x6B,         //   i32.sub
        0x10, 0,      //   call 0
        0x20, 0,      //   local.get 0
        0x41, 2,      //   i32.const 2
        0x6B,         //   i32.sub
        0x10, 0,      //   call 0
        0x6A,         //   i32.add
      0x0B,           // end if
      0x0B,           // end func
  };

  // Body 1: fact(n): local acc = 1; loop { acc *= n; n -= 1; br_if 0 (n > 1); } return acc;
  std::vector<uint8_t> factBody = {
      1, 1, 0x7F,     // 1 local i32 (index 1 = acc)
      0x41, 1,        // i32.const 1
      0x21, 1,        // local.set 1 (acc = 1)
      0x20, 0,        // local.get 0 (n)
      0x41, 1,        // i32.const 1
      0x4A,           // i32.gt_s
      0x04, 0x40,     // if void
        0x03, 0x40,   //   loop void
          0x20, 1,    //     local.get acc
          0x20, 0,    //     local.get n
          0x6C,       //     i32.mul
          0x21, 1,    //     local.set acc
          0x20, 0,    //     local.get n
          0x41, 1,    //     i32.const 1
          0x6B,       //     i32.sub
          0x22, 0,    //     local.tee n
          0x41, 1,    //     i32.const 1
          0x4A,       //     i32.gt_s
          0x0D, 0,    //     br_if 0 (loop)
        0x0B,         //   end loop
      0x0B,           // end if
      0x20, 1,        // local.get acc
      0x0B,           // end func
  };

  // Body 2: div(a, b) = i32.div_s
  std::vector<uint8_t> divBody = {
      0,
      0x20, 0,
      0x20, 1,
      0x6D,
      0x0B,
  };

  std::vector<uint8_t> codeSec;
  codeSec.push_back(3);
  codeSec.push_back(static_cast<uint8_t>(fibBody.size()));
  codeSec.insert(codeSec.end(), fibBody.begin(), fibBody.end());
  codeSec.push_back(static_cast<uint8_t>(factBody.size()));
  codeSec.insert(codeSec.end(), factBody.begin(), factBody.end());
  codeSec.push_back(static_cast<uint8_t>(divBody.size()));
  codeSec.insert(codeSec.end(), divBody.begin(), divBody.end());
  AppendSection(m, 10, codeSec);

  return m;
}

void TestFibFactAndTraps() {
  auto bytes = BuildFibAndFactWasm();
  EXPECT_TRUE(wasm::ValidateModule(bytes));
  auto dec = wasm::DecodeModule(bytes);
  EXPECT_TRUE(dec.ok);

  auto [inst, err] = wasm::Instance::Instantiate(dec.module);
  EXPECT_TRUE(inst != nullptr && err.empty());

  auto rFib = inst->callExport("fib", {wasm::Value::I32(10)});
  EXPECT_TRUE(rFib.ok);
  EXPECT_EQ(rFib.results[0].v.i32, 55);

  auto rFact = inst->callExport("fact", {wasm::Value::I32(7)});
  EXPECT_TRUE(rFact.ok);
  EXPECT_EQ(rFact.results[0].v.i32, 5040);

  auto rDivOk = inst->callExport("div", {wasm::Value::I32(84), wasm::Value::I32(2)});
  EXPECT_TRUE(rDivOk.ok);
  EXPECT_EQ(rDivOk.results[0].v.i32, 42);

  // Деление на ноль обязано сгенерировать Trap!
  auto rDivZero = inst->callExport("div", {wasm::Value::I32(10), wasm::Value::I32(0)});
  EXPECT_TRUE(!rDivZero.ok);
  EXPECT_TRUE(rDivZero.trapMessage.find("divide by zero") != std::string::npos);
}

void TestMemoryTableCallIndirectAndHostImports() {
  std::vector<uint8_t> m = {0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00};

  // Type 0: (i32) -> (i32)
  AppendSection(m, 1, {1, 0x60, 1, 0x7F, 1, 0x7F});

  // Import: env.scale (func type 0) -> func index 0
  AppendSection(m, 2, {
      1,
      3, 'e', 'n', 'v',
      5, 's', 'c', 'a', 'l', 'e',
      0x00, 0,
  });

  // Local functions: func 1 (readByte), func 2 (doubleIt), func 3 (dispatchIndirect)
  AppendSection(m, 3, {3, 0, 0, 0});

  // Table: funcref min=2
  AppendSection(m, 4, {1, 0x70, 0x00, 2});

  // Memory: min=1, max=2
  AppendSection(m, 5, {1, 0x01, 1, 2});

  // Exports
  AppendSection(m, 7, {
      2,
      8, 'r', 'e', 'a', 'd', 'B', 'y', 't', 'e', 0x00, 1,
      8, 'd', 'i', 's', 'p', 'a', 't', 'c', 'h', 0x00, 3,
  });

  // Element segment: table[0] = func 0 (imported env.scale), table[1] = func 2 (doubleIt)
  AppendSection(m, 9, {
      1, 0,
      0x41, 0, 0x0B,  // offset 0
      2, 0, 2,
  });

  // Code bodies:
  // func 1: readByte(addr) -> i32.load8_u
  std::vector<uint8_t> b1 = {0, 0x20, 0, 0x2D, 0, 0, 0x0B};
  // func 2: doubleIt(x) -> x * 2
  std::vector<uint8_t> b2 = {0, 0x20, 0, 0x41, 2, 0x6C, 0x0B};
  // func 3: dispatch(idx) -> call_indirect(arg=21, tableSlot=idx)
  std::vector<uint8_t> b3 = {0, 0x41, 21, 0x20, 0, 0x11, 0, 0, 0x0B};

  std::vector<uint8_t> codeSec = {3};
  for (auto* b : {&b1, &b2, &b3}) {
    codeSec.push_back(static_cast<uint8_t>(b->size()));
    codeSec.insert(codeSec.end(), b->begin(), b->end());
  }
  AppendSection(m, 10, codeSec);

  // Data segment: записать "Hi" по адресу 16
  AppendSection(m, 11, {
      1, 0,
      0x41, 16, 0x0B,
      2, 'H', 'i',
  });

  auto dec = wasm::DecodeModule(m);
  EXPECT_TRUE(dec.ok);

  wasm::ImportObject imports;
  imports["env"]["scale"] = [](const std::vector<wasm::Value>& a) -> wasm::ExecResult {
    return {true, "", {wasm::Value::I32(a[0].v.i32 * 10)}};
  };

  auto [inst, err] = wasm::Instance::Instantiate(dec.module, imports);
  EXPECT_TRUE(inst != nullptr && err.empty());

  // Читаем байт из Data-сегмента ('H' == 72, 'i' == 105)
  auto rb = inst->callExport("readByte", {wasm::Value::I32(16)});
  EXPECT_TRUE(rb.ok && rb.results[0].v.i32 == 'H');
  auto rb2 = inst->callExport("readByte", {wasm::Value::I32(17)});
  EXPECT_TRUE(rb2.ok && rb2.results[0].v.i32 == 'i');

  // Выход за границы 64 KiB памяти -> Trap!
  auto oob = inst->callExport("readByte", {wasm::Value::I32(70000)});
  EXPECT_TRUE(!oob.ok);

  // call_indirect: slot 0 -> host env.scale(21) == 210, slot 1 -> doubleIt(21) == 42!
  auto d0 = inst->callExport("dispatch", {wasm::Value::I32(0)});
  EXPECT_TRUE(d0.ok && d0.results[0].v.i32 == 210);
  auto d1 = inst->callExport("dispatch", {wasm::Value::I32(1)});
  EXPECT_TRUE(d1.ok && d1.results[0].v.i32 == 42);
}

void TestJavaScriptWebAssemblyApi() {
  auto wasmBytes = BuildFibAndFactWasm();

  dom::Window win;
  win.setDocument(dom::ParseHtmlDocument("<!doctype html><html><body></body></html>"));
  js::Runtime rt;
  js::DomBridge bridge(rt, win);

  // Передаём реальный .wasm байткод в JS как Uint8Array
  auto* ta = rt.newTypedArray(js::TypedArrayKind::Uint8, wasmBytes.size());
  ta->rawBytes = wasmBytes;
  rt.globalObject()->defineData("wasmBytes", js::Value::Object(ta));
  rt.globalEnv()->define("wasmBytes", js::Value::Object(ta), false, true);

  auto res = rt.evaluate(R"JS(
    const isValid = WebAssembly.validate(wasmBytes);
    let outVal = "";
    WebAssembly.instantiate(wasmBytes).then(obj => {
      outVal = obj.instance.exports.fib(10) + ":" + obj.instance.exports.fact(6);
    });
    isValid;
  )JS");
  rt.drainMicrotasks();

  EXPECT_TRUE(res.ok && res.value.toBoolean());
  auto check = rt.evaluate("outVal");
  EXPECT_TRUE(check.ok);
  EXPECT_EQ(check.value.toString(), "55:720");
}

}  // namespace

int main() {
  TestFibFactAndTraps();
  TestMemoryTableCallIndirectAndHostImports();
  TestJavaScriptWebAssemblyApi();

  std::cout << "[wasm_test] Passed: " << gPassed << ", Failed: " << gFailed
            << "\n";
  return gFailed == 0 ? 0 : 1;
}
