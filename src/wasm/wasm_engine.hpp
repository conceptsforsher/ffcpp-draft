/* MPL 2.0 - wasm/wasm_engine
 *
 * Полноценный движок WebAssembly 1.0 (архитектурный перевод js/src/wasm/
 * из Mozilla Firefox / SpiderMonkey: WasmBinary.cpp, WasmValidate.cpp,
 * WasmInstance.cpp, WasmModule.cpp):
 *   - Бинарный декодер .wasm (\0asm v1, LEB128 u32/i32/i64, все 11 стандартных секций)
 *   - Валидатор модуля (проверка заголовка, сигнатур типов, индексов, границ)
 *   - Линейная память (страницы по 64 KiB, memory.size / memory.grow, load/store
 *     с проверкой границ и генерацией Trap при выходе за пределы)
 *   - Таблицы функций и косвенные вызовы (call_indirect)
 *   - Стековая виртуальная машина со всеми базовыми инструкциями i32/i64/f32/f64,
 *     структурированным потоком управления (block/loop/if/else/br/br_if/br_table/return)
 *     и импортом нативных host-функций
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace wasm {

constexpr uint32_t kWasmPageSize = 65536;
constexpr uint32_t kWasmMaxPages = 65536;

enum class ValType : uint8_t {
  I32 = 0x7F,
  I64 = 0x7E,
  F32 = 0x7D,
  F64 = 0x7C,
  FuncRef = 0x70,
  Void = 0x40,
};

struct Value {
  ValType type{ValType::I32};
  union {
    int32_t i32;
    int64_t i64;
    float f32;
    double f64;
  } v{};

  static Value I32(int32_t x) noexcept { Value r; r.type = ValType::I32; r.v.i32 = x; return r; }
  static Value I64(int64_t x) noexcept { Value r; r.type = ValType::I64; r.v.i64 = x; return r; }
  static Value F32(float x) noexcept { Value r; r.type = ValType::F32; r.v.f32 = x; return r; }
  static Value F64(double x) noexcept { Value r; r.type = ValType::F64; r.v.f64 = x; return r; }
  static Value FuncRef(int32_t funcIdx) noexcept { Value r; r.type = ValType::FuncRef; r.v.i32 = funcIdx; return r; }
};

struct FuncType {
  std::vector<ValType> params;
  std::vector<ValType> results;

  bool operator==(const FuncType& o) const noexcept {
    return params == o.params && results == o.results;
  }
};

enum class ExternalKind : uint8_t {
  Func = 0,
  Table = 1,
  Memory = 2,
  Global = 3,
};

struct ImportDesc {
  std::string module;
  std::string name;
  ExternalKind kind{ExternalKind::Func};
  uint32_t typeIndex{0};
};

struct ExportDesc {
  std::string name;
  ExternalKind kind{ExternalKind::Func};
  uint32_t index{0};
};

struct MemoryLimits {
  uint32_t minPages{0};
  std::optional<uint32_t> maxPages;
};

struct GlobalDef {
  ValType type{ValType::I32};
  bool mutableFlag{false};
  Value initValue{};
};

struct LocalGroup {
  uint32_t count{0};
  ValType type{ValType::I32};
};

struct CodeBody {
  std::vector<LocalGroup> locals;
  std::vector<uint8_t> exprBytes;  // сырой байткод тела функции до завершающего 0x0B
};

struct ElementSegment {
  uint32_t tableIndex{0};
  uint32_t offset{0};
  std::vector<uint32_t> funcIndices;
};

struct DataSegment {
  bool passive{false};
  uint32_t memIndex{0};
  uint32_t offset{0};
  std::vector<uint8_t> bytes;
};

// Декодированный и провалидированный WebAssembly модуль.
struct Module {
  std::vector<FuncType> types;
  std::vector<ImportDesc> imports;
  std::vector<uint32_t> funcTypeIndices;  // локальные (не импортированные) функции
  MemoryLimits tableLimits{};
  bool hasTable{false};
  MemoryLimits memoryLimits{};
  bool hasMemory{false};
  std::vector<GlobalDef> globals;
  std::vector<ExportDesc> exports;
  std::optional<uint32_t> startFunc;
  std::vector<ElementSegment> elements;
  std::vector<CodeBody> codes;
  std::vector<DataSegment> dataSegments;
  std::optional<uint32_t> dataCount;

  uint32_t importedFuncCount() const noexcept {
    uint32_t c = 0;
    for (const auto& imp : imports) {
      if (imp.kind == ExternalKind::Func) ++c;
    }
    return c;
  }
};

struct DecodeResult {
  bool ok{false};
  std::string error;
  std::shared_ptr<Module> module;
};

// Быстрая проверка валидности .wasm модуля (WebAssembly.validate).
bool ValidateModule(const uint8_t* data, size_t size, std::string* outError = nullptr);
bool ValidateModule(const std::vector<uint8_t>& bytes, std::string* outError = nullptr);

// Декодирование бинарного модуля WebAssembly (1.0 + Bulk Memory / Sign-Ext / Sat-Trunc / Multi-value / RefTypes).
DecodeResult DecodeModule(const uint8_t* data, size_t size);
DecodeResult DecodeModule(const std::vector<uint8_t>& bytes);

// Результат ассемблирования WebAssembly Text Format (WAT -> .wasm бинарный модуль).
struct WatResult {
  bool ok{false};
  std::string error;
  std::vector<uint8_t> wasmBytes;
};

WatResult AssembleWat(std::string_view watSource);

struct ExecResult {
  bool ok{true};
  std::string trapMessage;
  std::vector<Value> results;
};

using HostFunction = std::function<ExecResult(const std::vector<Value>&)>;
using ImportObject = std::unordered_map<std::string, std::unordered_map<std::string, HostFunction>>;

// Исполняемый экземпляр WebAssembly модуля (WebAssembly.Instance).
class Instance {
 public:
  static std::pair<std::shared_ptr<Instance>, std::string> Instantiate(
      std::shared_ptr<Module> module, ImportObject imports = {});

  // Вызов экспортированной функции по имени.
  ExecResult callExport(std::string_view name, const std::vector<Value>& args = {});

  // Доступ к линейной памяти и глобалам (для хоста и тестов).
  std::vector<uint8_t>& memory() noexcept { return mMemory; }
  const std::vector<uint8_t>& memory() const noexcept { return mMemory; }
  uint32_t memoryPages() const noexcept {
    return static_cast<uint32_t>(mMemory.size() / kWasmPageSize);
  }
  std::optional<Value> getExportedGlobal(std::string_view name) const;
  std::vector<std::string> exportedFunctionNames() const;

  void setStepLimit(uint64_t limit) noexcept { mStepLimit = limit; }

 private:
  explicit Instance(std::shared_ptr<Module> module);
  ExecResult ExecuteFunction(uint32_t funcIndex, const std::vector<Value>& args,
                             uint32_t callDepth);
  const FuncType* GetFuncType(uint32_t funcIndex) const noexcept;

  std::shared_ptr<Module> mModule;
  std::vector<HostFunction> mImportedFuncs;
  std::vector<uint8_t> mMemory;
  std::vector<int32_t> mTable;  // индексы функций (-1 = null)
  std::vector<Value> mGlobals;
  std::vector<std::vector<uint8_t>> mDataSegments;
  std::vector<bool> mDataDropped;
  std::unordered_map<std::string, ExportDesc> mExports;
  uint64_t mStepLimit{10000000};
  uint64_t mSteps{0};
};

}  // namespace wasm
