/* MPL 2.0 - wasm/wasm_engine
 *
 * Реализация бинарного декодера, валидатора и стековой виртуальной машины
 * WebAssembly 1.0 (аналог js/src/wasm/ в SpiderMonkey / Firefox).
 */
#include "wasm/wasm_engine.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <sstream>

namespace wasm {

namespace {

//-----------------------------------------------------------------------------
// Поток чтения бинарного .wasm формата (LEB128 + IEEE-754)
//-----------------------------------------------------------------------------

struct BinaryReader {
  const uint8_t* data{nullptr};
  size_t size{0};
  size_t pos{0};

  bool eof() const noexcept { return pos >= size; }
  size_t remaining() const noexcept { return pos <= size ? (size - pos) : 0; }

  bool readByte(uint8_t& out) noexcept {
    if (pos >= size) return false;
    out = data[pos++];
    return true;
  }

  bool readBytes(uint8_t* dst, size_t n) noexcept {
    if (pos + n > size) return false;
    std::memcpy(dst, data + pos, n);
    pos += n;
    return true;
  }

  bool readVarU32(uint32_t& out) noexcept {
    uint32_t result = 0;
    uint32_t shift = 0;
    for (int i = 0; i < 5; ++i) {
      uint8_t b = 0;
      if (!readByte(b)) return false;
      result |= static_cast<uint32_t>(b & 0x7Fu) << shift;
      if ((b & 0x80u) == 0) {
        out = result;
        return true;
      }
      shift += 7;
    }
    return false;
  }

  bool readVarI32(int32_t& out) noexcept {
    uint32_t result = 0;
    uint32_t shift = 0;
    uint8_t b = 0;
    for (int i = 0; i < 5; ++i) {
      if (!readByte(b)) return false;
      result |= static_cast<uint32_t>(b & 0x7Fu) << shift;
      shift += 7;
      if ((b & 0x80u) == 0) {
        if (shift < 32 && (b & 0x40u)) {
          result |= (~0u << shift);
        }
        out = static_cast<int32_t>(result);
        return true;
      }
    }
    return false;
  }

  bool readVarI64(int64_t& out) noexcept {
    uint64_t result = 0;
    uint32_t shift = 0;
    uint8_t b = 0;
    for (int i = 0; i < 10; ++i) {
      if (!readByte(b)) return false;
      result |= static_cast<uint64_t>(b & 0x7Fu) << shift;
      shift += 7;
      if ((b & 0x80u) == 0) {
        if (shift < 64 && (b & 0x40u)) {
          result |= (~0ULL << shift);
        }
        out = static_cast<int64_t>(result);
        return true;
      }
    }
    return false;
  }

  bool readF32(float& out) noexcept {
    uint8_t buf[4];
    if (!readBytes(buf, 4)) return false;
    std::memcpy(&out, buf, 4);
    return true;
  }

  bool readF64(double& out) noexcept {
    uint8_t buf[8];
    if (!readBytes(buf, 8)) return false;
    std::memcpy(&out, buf, 8);
    return true;
  }

  bool readString(std::string& out) {
    uint32_t len = 0;
    if (!readVarU32(len) || pos + len > size) return false;
    out.assign(reinterpret_cast<const char*>(data + pos), len);
    pos += len;
    return true;
  }

  bool readValType(ValType& out) noexcept {
    uint8_t b = 0;
    if (!readByte(b)) return false;
    if (b == 0x7F || b == 0x7E || b == 0x7D || b == 0x7C || b == 0x70) {
      out = static_cast<ValType>(b);
      return true;
    }
    return false;
  }

  bool readLimits(MemoryLimits& out) noexcept {
    uint8_t flags = 0;
    if (!readByte(flags)) return false;
    if (!readVarU32(out.minPages)) return false;
    if (flags & 0x01u) {
      uint32_t mx = 0;
      if (!readVarU32(mx) || mx < out.minPages) return false;
      out.maxPages = mx;
    } else {
      out.maxPages = std::nullopt;
    }
    return true;
  }

  // Чтение константного выражения инициализации (i32/i64/f32/f64.const ... end).
  bool readInitExpr(Value& out) noexcept {
    uint8_t op = 0;
    if (!readByte(op)) return false;
    switch (op) {
      case 0x41: {
        int32_t v = 0;
        if (!readVarI32(v)) return false;
        out = Value::I32(v);
        break;
      }
      case 0x42: {
        int64_t v = 0;
        if (!readVarI64(v)) return false;
        out = Value::I64(v);
        break;
      }
      case 0x43: {
        float v = 0;
        if (!readF32(v)) return false;
        out = Value::F32(v);
        break;
      }
      case 0x44: {
        double v = 0;
        if (!readF64(v)) return false;
        out = Value::F64(v);
        break;
      }
      default:
        return false;
    }
    uint8_t endOp = 0;
    return readByte(endOp) && endOp == 0x0B;
  }
};

// Пропуск операндов одной инструкции (для быстрого поиска парных else / end).
bool SkipInstruction(BinaryReader& r, uint8_t op) noexcept {
  uint32_t u = 0;
  int32_t s32 = 0;
  int64_t s64 = 0;
  float f32 = 0;
  double f64 = 0;
  uint8_t b = 0;

  switch (op) {
    case 0x02:  // block
    case 0x03:  // loop
    case 0x04:  // if
      return r.readVarI32(s32);  // blocktype (0x40 / valtype / typeidx)
    case 0x0C:  // br
    case 0x0D:  // br_if
    case 0x10:  // call
    case 0x20:  // local.get
    case 0x21:  // local.set
    case 0x22:  // local.tee
    case 0x23:  // global.get
    case 0x24:  // global.set
    case 0x25:  // table.get
    case 0x26:  // table.set
    case 0xD2:  // ref.func
      return r.readVarU32(u);
    case 0xD0:  // ref.null heaptype
      return r.readByte(b);
    case 0xFC: {  // Префиксные инструкции (sat-trunc, bulk memory, table.*)
      uint32_t sub = 0;
      if (!r.readVarU32(sub)) return false;
      if (sub <= 7) return true;  // trunc_sat_*
      if (sub == 8) return r.readVarU32(u) && r.readByte(b);  // memory.init
      if (sub == 9) return r.readVarU32(u);                   // data.drop
      if (sub == 10) return r.readByte(b) && r.readByte(b);   // memory.copy
      if (sub == 11) return r.readByte(b);                    // memory.fill
      if (sub == 15 || sub == 16 || sub == 17) return r.readVarU32(u);  // table.grow/size/fill
      return true;
    }
    case 0x0E: {  // br_table
      uint32_t count = 0;
      if (!r.readVarU32(count)) return false;
      for (uint32_t i = 0; i <= count; ++i) {
        if (!r.readVarU32(u)) return false;
      }
      return true;
    }
    case 0x11:  // call_indirect
      return r.readVarU32(u) && r.readByte(b);
    case 0x3F:  // memory.size
    case 0x40:  // memory.grow
      return r.readByte(b);
    case 0x41:  // i32.const
      return r.readVarI32(s32);
    case 0x42:  // i64.const
      return r.readVarI64(s64);
    case 0x43:  // f32.const
      return r.readF32(f32);
    case 0x44:  // f64.const
      return r.readF64(f64);
    default:
      if (op >= 0x28 && op <= 0x3E) {
        // load / store: memarg (align, offset)
        return r.readVarU32(u) && r.readVarU32(u);
      }
      return true;
  }
}

// Находит позицию парного `else` (если есть) и парного `end` для блока,
// начинающегося сразу после байта blocktype на позиции `bodyStart`.
struct BlockTargets {
  size_t elsePos{0};
  bool hasElse{false};
  size_t endPos{0};
  bool found{false};
};

BlockTargets ScanBlockTargets(const std::vector<uint8_t>& code, size_t bodyStart) {
  BlockTargets res;
  BinaryReader r{code.data(), code.size(), bodyStart};
  int depth = 1;
  while (!r.eof()) {
    size_t opPos = r.pos;
    uint8_t op = 0;
    if (!r.readByte(op)) break;
    if (op == 0x02 || op == 0x03 || op == 0x04) {
      ++depth;
      if (!SkipInstruction(r, op)) break;
    } else if (op == 0x05) {  // else
      if (depth == 1 && !res.hasElse) {
        res.hasElse = true;
        res.elsePos = r.pos;  // первая инструкция ветки else
      }
    } else if (op == 0x0B) {  // end
      --depth;
      if (depth == 0) {
        res.endPos = opPos;
        res.found = true;
        return res;
      }
    } else {
      if (!SkipInstruction(r, op)) break;
    }
  }
  return res;
}

template <typename T>
bool ReadMem(const std::vector<uint8_t>& mem, uint64_t addr, T& out) noexcept {
  if (addr > mem.size() || sizeof(T) > mem.size() - addr) return false;
  std::memcpy(&out, mem.data() + addr, sizeof(T));
  return true;
}

template <typename T>
bool WriteMem(std::vector<uint8_t>& mem, uint64_t addr, T val) noexcept {
  if (addr > mem.size() || sizeof(T) > mem.size() - addr) return false;
  std::memcpy(mem.data() + addr, &val, sizeof(T));
  return true;
}

uint32_t Rotl32(uint32_t x, uint32_t n) noexcept {
  n &= 31u;
  return n == 0 ? x : ((x << n) | (x >> (32u - n)));
}
uint32_t Rotr32(uint32_t x, uint32_t n) noexcept {
  n &= 31u;
  return n == 0 ? x : ((x >> n) | (x << (32u - n)));
}
uint64_t Rotl64(uint64_t x, uint64_t n) noexcept {
  n &= 63u;
  return n == 0 ? x : ((x << n) | (x >> (64u - n)));
}
uint64_t Rotr64(uint64_t x, uint64_t n) noexcept {
  n &= 63u;
  return n == 0 ? x : ((x >> n) | (x << (64u - n)));
}

}  // namespace

//-----------------------------------------------------------------------------
// Бинарный декодер и валидатор WebAssembly 1.0
//-----------------------------------------------------------------------------

DecodeResult DecodeModule(const uint8_t* data, size_t size) {
  DecodeResult res;
  if (!data || size < 8) {
    res.error = "Wasm binary too short (< 8 bytes)";
    return res;
  }
  if (data[0] != 0x00 || data[1] != 0x61 || data[2] != 0x73 || data[3] != 0x6D) {
    res.error = "Invalid Wasm magic header";
    return res;
  }
  if (data[4] != 0x01 || data[5] != 0x00 || data[6] != 0x00 || data[7] != 0x00) {
    res.error = "Unsupported Wasm version (expected 1)";
    return res;
  }

  auto mod = std::make_shared<Module>();
  BinaryReader r{data, size, 8};

  while (!r.eof()) {
    uint8_t secId = 0;
    uint32_t secLen = 0;
    if (!r.readByte(secId) || !r.readVarU32(secLen) || secLen > r.remaining()) {
      res.error = "Malformed section header";
      return res;
    }
    BinaryReader sr{r.data + r.pos, secLen, 0};
    r.pos += secLen;

    switch (secId) {
      case 0:  // Custom section — пропускаем
        break;

      case 1: {  // Type section
        uint32_t count = 0;
        if (!sr.readVarU32(count)) { res.error = "Malformed type section"; return res; }
        for (uint32_t i = 0; i < count; ++i) {
          uint8_t form = 0;
          if (!sr.readByte(form) || form != 0x60) {
            res.error = "Invalid function type marker";
            return res;
          }
          FuncType ft;
          uint32_t nParams = 0, nRes = 0;
          if (!sr.readVarU32(nParams)) { res.error = "Bad param count"; return res; }
          ft.params.resize(nParams);
          for (uint32_t p = 0; p < nParams; ++p) {
            if (!sr.readValType(ft.params[p])) { res.error = "Bad param type"; return res; }
          }
          if (!sr.readVarU32(nRes)) { res.error = "Bad result count"; return res; }
          ft.results.resize(nRes);
          for (uint32_t q = 0; q < nRes; ++q) {
            if (!sr.readValType(ft.results[q])) { res.error = "Bad result type"; return res; }
          }
          mod->types.push_back(std::move(ft));
        }
        break;
      }

      case 2: {  // Import section
        uint32_t count = 0;
        if (!sr.readVarU32(count)) { res.error = "Malformed import section"; return res; }
        for (uint32_t i = 0; i < count; ++i) {
          ImportDesc imp;
          uint8_t kind = 0;
          if (!sr.readString(imp.module) || !sr.readString(imp.name) ||
              !sr.readByte(kind)) {
            res.error = "Malformed import entry";
            return res;
          }
          imp.kind = static_cast<ExternalKind>(kind);
          if (imp.kind == ExternalKind::Func) {
            if (!sr.readVarU32(imp.typeIndex) || imp.typeIndex >= mod->types.size()) {
              res.error = "Invalid imported function type index";
              return res;
            }
          } else if (imp.kind == ExternalKind::Table) {
            uint8_t elemType = 0;
            MemoryLimits lim{};
            if (!sr.readByte(elemType) || !sr.readLimits(lim)) {
              res.error = "Malformed imported table";
              return res;
            }
            mod->hasTable = true;
            mod->tableLimits = lim;
          } else if (imp.kind == ExternalKind::Memory) {
            MemoryLimits lim{};
            if (!sr.readLimits(lim)) { res.error = "Malformed imported memory"; return res; }
            mod->hasMemory = true;
            mod->memoryLimits = lim;
          } else if (imp.kind == ExternalKind::Global) {
            ValType vt{};
            uint8_t mut = 0;
            if (!sr.readValType(vt) || !sr.readByte(mut)) {
              res.error = "Malformed imported global";
              return res;
            }
          }
          mod->imports.push_back(std::move(imp));
        }
        break;
      }

      case 3: {  // Function section
        uint32_t count = 0;
        if (!sr.readVarU32(count)) { res.error = "Malformed function section"; return res; }
        for (uint32_t i = 0; i < count; ++i) {
          uint32_t tidx = 0;
          if (!sr.readVarU32(tidx) || tidx >= mod->types.size()) {
            res.error = "Function type index out of range";
            return res;
          }
          mod->funcTypeIndices.push_back(tidx);
        }
        break;
      }

      case 4: {  // Table section
        uint32_t count = 0;
        if (!sr.readVarU32(count)) { res.error = "Malformed table section"; return res; }
        for (uint32_t i = 0; i < count; ++i) {
          uint8_t elemType = 0;
          if (!sr.readByte(elemType) || elemType != 0x70 ||
              !sr.readLimits(mod->tableLimits)) {
            res.error = "Malformed table definition";
            return res;
          }
          mod->hasTable = true;
        }
        break;
      }

      case 5: {  // Memory section
        uint32_t count = 0;
        if (!sr.readVarU32(count) || count > 1) {
          res.error = "Malformed memory section";
          return res;
        }
        if (count == 1) {
          if (!sr.readLimits(mod->memoryLimits)) {
            res.error = "Malformed memory limits";
            return res;
          }
          mod->hasMemory = true;
        }
        break;
      }

      case 6: {  // Global section
        uint32_t count = 0;
        if (!sr.readVarU32(count)) { res.error = "Malformed global section"; return res; }
        for (uint32_t i = 0; i < count; ++i) {
          GlobalDef g;
          uint8_t mut = 0;
          if (!sr.readValType(g.type) || !sr.readByte(mut) ||
              !sr.readInitExpr(g.initValue)) {
            res.error = "Malformed global definition";
            return res;
          }
          g.mutableFlag = (mut != 0);
          mod->globals.push_back(g);
        }
        break;
      }

      case 7: {  // Export section
        uint32_t count = 0;
        if (!sr.readVarU32(count)) { res.error = "Malformed export section"; return res; }
        for (uint32_t i = 0; i < count; ++i) {
          ExportDesc exp;
          uint8_t kind = 0;
          if (!sr.readString(exp.name) || !sr.readByte(kind) ||
              !sr.readVarU32(exp.index)) {
            res.error = "Malformed export entry";
            return res;
          }
          exp.kind = static_cast<ExternalKind>(kind);
          mod->exports.push_back(std::move(exp));
        }
        break;
      }

      case 8: {  // Start section
        uint32_t idx = 0;
        if (!sr.readVarU32(idx)) { res.error = "Malformed start section"; return res; }
        mod->startFunc = idx;
        break;
      }

      case 9: {  // Element section
        uint32_t count = 0;
        if (!sr.readVarU32(count)) { res.error = "Malformed element section"; return res; }
        for (uint32_t i = 0; i < count; ++i) {
          ElementSegment seg;
          Value offVal;
          uint32_t nFuncs = 0;
          if (!sr.readVarU32(seg.tableIndex) || !sr.readInitExpr(offVal) ||
              offVal.type != ValType::I32 || !sr.readVarU32(nFuncs)) {
            res.error = "Malformed element segment";
            return res;
          }
          seg.offset = static_cast<uint32_t>(offVal.v.i32);
          seg.funcIndices.resize(nFuncs);
          for (uint32_t f = 0; f < nFuncs; ++f) {
            if (!sr.readVarU32(seg.funcIndices[f])) {
              res.error = "Malformed element func index";
              return res;
            }
          }
          mod->elements.push_back(std::move(seg));
        }
        break;
      }

      case 10: {  // Code section
        uint32_t count = 0;
        if (!sr.readVarU32(count)) { res.error = "Malformed code section"; return res; }
        for (uint32_t i = 0; i < count; ++i) {
          uint32_t bodySize = 0;
          if (!sr.readVarU32(bodySize) || bodySize > sr.remaining()) {
            res.error = "Malformed function body size";
            return res;
          }
          BinaryReader br{sr.data + sr.pos, bodySize, 0};
          sr.pos += bodySize;

          CodeBody body;
          uint32_t localGroups = 0;
          if (!br.readVarU32(localGroups)) { res.error = "Malformed locals"; return res; }
          for (uint32_t g = 0; g < localGroups; ++g) {
            LocalGroup lg;
            if (!br.readVarU32(lg.count) || !br.readValType(lg.type)) {
              res.error = "Malformed local group";
              return res;
            }
            body.locals.push_back(lg);
          }
          body.exprBytes.assign(br.data + br.pos, br.data + br.size);
          if (body.exprBytes.empty() || body.exprBytes.back() != 0x0B) {
            res.error = "Function body missing terminating end (0x0B)";
            return res;
          }
          mod->codes.push_back(std::move(body));
        }
        break;
      }

      case 11: {  // Data section (active + passive bulk-memory сегменты)
        uint32_t count = 0;
        if (!sr.readVarU32(count)) { res.error = "Malformed data section"; return res; }
        for (uint32_t i = 0; i < count; ++i) {
          DataSegment ds;
          uint32_t mode = 0;
          if (!sr.readVarU32(mode)) { res.error = "Malformed data segment mode"; return res; }
          if (mode == 1) {
            ds.passive = true;
          } else {
            ds.passive = false;
            if (mode == 2) {
              if (!sr.readVarU32(ds.memIndex)) { res.error = "Malformed data memidx"; return res; }
            } else if (mode == 0) {
              ds.memIndex = 0;
            } else {
              res.error = "Unsupported data segment mode: " + std::to_string(mode);
              return res;
            }
            Value offVal;
            if (!sr.readInitExpr(offVal) || offVal.type != ValType::I32) {
              res.error = "Malformed data segment offset";
              return res;
            }
            ds.offset = static_cast<uint32_t>(offVal.v.i32);
          }
          uint32_t len = 0;
          if (!sr.readVarU32(len) || len > sr.remaining()) {
            res.error = "Malformed data segment bytes";
            return res;
          }
          ds.bytes.assign(sr.data + sr.pos, sr.data + sr.pos + len);
          sr.pos += len;
          mod->dataSegments.push_back(std::move(ds));
        }
        break;
      }

      case 12: {  // DataCount section (Bulk Memory proposal)
        uint32_t dc = 0;
        if (!sr.readVarU32(dc)) { res.error = "Malformed datacount section"; return res; }
        mod->dataCount = dc;
        break;
      }

      default:
        res.error = "Unknown Wasm section id: " + std::to_string(secId);
        return res;
    }
  }

  if (mod->funcTypeIndices.size() != mod->codes.size()) {
    res.error = "Function count does not match code section count";
    return res;
  }

  res.ok = true;
  res.module = std::move(mod);
  return res;
}

DecodeResult DecodeModule(const std::vector<uint8_t>& bytes) {
  return DecodeModule(bytes.data(), bytes.size());
}

bool ValidateModule(const uint8_t* data, size_t size, std::string* outError) {
  auto r = DecodeModule(data, size);
  if (!r.ok && outError) *outError = r.error;
  return r.ok;
}

bool ValidateModule(const std::vector<uint8_t>& bytes, std::string* outError) {
  return ValidateModule(bytes.data(), bytes.size(), outError);
}

//-----------------------------------------------------------------------------
// WebAssembly Instance & Стековая виртуальная машина
//-----------------------------------------------------------------------------

Instance::Instance(std::shared_ptr<Module> module)
    : mModule(std::move(module)) {}

std::pair<std::shared_ptr<Instance>, std::string> Instance::Instantiate(
    std::shared_ptr<Module> module, ImportObject imports) {
  if (!module) return {nullptr, "Null Wasm module"};

  std::shared_ptr<Instance> inst(new Instance(module));

  // Связываем импортируемые host-функции
  for (const auto& imp : module->imports) {
    if (imp.kind == ExternalKind::Func) {
      auto mit = imports.find(imp.module);
      if (mit == imports.end() || mit->second.find(imp.name) == mit->second.end()) {
        return {nullptr, "Missing Wasm import: " + imp.module + "." + imp.name};
      }
      inst->mImportedFuncs.push_back(mit->second.at(imp.name));
    }
  }

  // Инициализируем линейную память и Data-сегменты (active копируем сразу, passive сохраняем для memory.init)
  if (module->hasMemory) {
    inst->mMemory.assign(static_cast<size_t>(module->memoryLimits.minPages) * kWasmPageSize, 0);
  }
  inst->mDataSegments.reserve(module->dataSegments.size());
  inst->mDataDropped.assign(module->dataSegments.size(), false);
  for (size_t di = 0; di < module->dataSegments.size(); ++di) {
    const auto& ds = module->dataSegments[di];
    inst->mDataSegments.push_back(ds.bytes);
    if (!ds.passive) {
      if (static_cast<uint64_t>(ds.offset) + ds.bytes.size() > inst->mMemory.size()) {
        return {nullptr, "Data segment out of bounds of linear memory"};
      }
      std::copy(ds.bytes.begin(), ds.bytes.end(), inst->mMemory.begin() + ds.offset);
      inst->mDataDropped[di] = true;
    }
  }

  // Инициализируем таблицу функций и Element-сегменты
  if (module->hasTable) {
    inst->mTable.assign(module->tableLimits.minPages, -1);
  }
  for (const auto& el : module->elements) {
    if (static_cast<uint64_t>(el.offset) + el.funcIndices.size() > inst->mTable.size()) {
      return {nullptr, "Element segment out of bounds of table"};
    }
    for (size_t i = 0; i < el.funcIndices.size(); ++i) {
      inst->mTable[el.offset + i] = static_cast<int32_t>(el.funcIndices[i]);
    }
  }

  // Глобальные переменные
  for (const auto& g : module->globals) {
    inst->mGlobals.push_back(g.initValue);
  }

  // Индекс экспортов
  for (const auto& exp : module->exports) {
    inst->mExports[exp.name] = exp;
  }

  // Автоматический запуск start-функции при наличии
  if (module->startFunc) {
    auto sr = inst->ExecuteFunction(*module->startFunc, {}, 0);
    if (!sr.ok) return {nullptr, "Start function trapped: " + sr.trapMessage};
  }

  return {inst, ""};
}

const FuncType* Instance::GetFuncType(uint32_t funcIndex) const noexcept {
  uint32_t numImported = static_cast<uint32_t>(mImportedFuncs.size());
  if (funcIndex < numImported) {
    uint32_t seen = 0;
    for (const auto& imp : mModule->imports) {
      if (imp.kind == ExternalKind::Func) {
        if (seen == funcIndex && imp.typeIndex < mModule->types.size()) {
          return &mModule->types[imp.typeIndex];
        }
        ++seen;
      }
    }
    return nullptr;
  }
  uint32_t localIdx = funcIndex - numImported;
  if (localIdx >= mModule->funcTypeIndices.size()) return nullptr;
  return &mModule->types[mModule->funcTypeIndices[localIdx]];
}

std::optional<Value> Instance::getExportedGlobal(std::string_view name) const {
  auto it = mExports.find(std::string(name));
  if (it == mExports.end() || it->second.kind != ExternalKind::Global) {
    return std::nullopt;
  }
  if (it->second.index >= mGlobals.size()) return std::nullopt;
  return mGlobals[it->second.index];
}

std::vector<std::string> Instance::exportedFunctionNames() const {
  std::vector<std::string> out;
  for (const auto& exp : mModule->exports) {
    if (exp.kind == ExternalKind::Func) out.push_back(exp.name);
  }
  return out;
}

ExecResult Instance::callExport(std::string_view name,
                                const std::vector<Value>& args) {
  auto it = mExports.find(std::string(name));
  if (it == mExports.end() || it->second.kind != ExternalKind::Func) {
    return {false, "Exported function not found: " + std::string(name), {}};
  }
  mSteps = 0;
  return ExecuteFunction(it->second.index, args, 0);
}

ExecResult Instance::ExecuteFunction(uint32_t funcIndex,
                                     const std::vector<Value>& args,
                                     uint32_t callDepth) {
  if (callDepth > 512) {
    return {false, "Wasm call stack exhausted", {}};
  }

  uint32_t numImported = static_cast<uint32_t>(mImportedFuncs.size());
  if (funcIndex < numImported) {
    return mImportedFuncs[funcIndex](args);
  }

  uint32_t localFuncIdx = funcIndex - numImported;
  if (localFuncIdx >= mModule->codes.size()) {
    return {false, "Function index out of bounds", {}};
  }

  const FuncType* ft = GetFuncType(funcIndex);
  if (!ft || args.size() != ft->params.size()) {
    return {false, "Argument count mismatch", {}};
  }

  const CodeBody& body = mModule->codes[localFuncIdx];
  std::vector<Value> locals = args;
  for (const auto& lg : body.locals) {
    Value zero{};
    zero.type = lg.type;
    for (uint32_t i = 0; i < lg.count; ++i) locals.push_back(zero);
  }

  struct Label {
    bool isLoop{false};
    size_t startPos{0};   // для loop: куда прыгает br
    size_t endPos{0};     // позиция `end` блока
    size_t stackHeight{0};
    size_t arity{0};      // число возвращаемых значений блока
  };

  std::vector<Value> stack;
  std::vector<Label> labels;
  // Корневой фрейм самой функции
  labels.push_back({false, 0, body.exprBytes.size() - 1, 0, ft->results.size()});

  auto pop = [&]() -> std::optional<Value> {
    if (stack.empty()) return std::nullopt;
    Value v = stack.back();
    stack.pop_back();
    return v;
  };

  auto branchTo = [&](uint32_t depth, size_t& ip) -> bool {
    if (depth >= labels.size()) return false;
    size_t targetIdx = labels.size() - 1 - depth;
    Label target = labels[targetIdx];
    size_t keep = target.isLoop ? 0 : target.arity;
    std::vector<Value> carried;
    if (keep > 0) {
      if (stack.size() < keep) return false;
      carried.assign(stack.end() - static_cast<ptrdiff_t>(keep), stack.end());
    }
    if (stack.size() >= target.stackHeight) {
      stack.resize(target.stackHeight);
    }
    for (auto& v : carried) stack.push_back(v);

    if (target.isLoop) {
      labels.resize(targetIdx + 1);
      ip = target.startPos;
    } else {
      labels.resize(targetIdx);
      ip = target.endPos + 1;
    }
    return true;
  };

  BinaryReader r{body.exprBytes.data(), body.exprBytes.size(), 0};

  while (!r.eof()) {
    if (++mSteps > mStepLimit) {
      return {false, "Wasm execution step limit exceeded", {}};
    }
    uint8_t op = 0;
    if (!r.readByte(op)) break;

    switch (op) {
      case 0x00:  // unreachable
        return {false, "unreachable executed", {}};
      case 0x01:  // nop
        break;

      case 0x02:  // block
      case 0x03:  // loop
      case 0x04: {  // if
        int32_t bt = 0;
        if (!r.readVarI32(bt)) return {false, "Truncated blocktype", {}};
        size_t paramArity = 0;
        size_t arity = 0;
        if (bt == -64) {  // 0x40 (empty blocktype)
          arity = 0;
        } else if (bt < 0) {  // single value type (i32/i64/f32/f64/funcref)
          arity = 1;
        } else {
          uint32_t tidx = static_cast<uint32_t>(bt);
          if (tidx >= mModule->types.size()) {
            return {false, "Blocktype type index out of bounds", {}};
          }
          paramArity = mModule->types[tidx].params.size();
          arity = mModule->types[tidx].results.size();
        }
        auto targets = ScanBlockTargets(body.exprBytes, r.pos);
        if (!targets.found) return {false, "Unmatched block/loop/if", {}};

        if (op == 0x04) {  // if
          auto cond = pop();
          if (!cond) return {false, "Stack underflow on if", {}};
          size_t baseH = stack.size() >= paramArity ? (stack.size() - paramArity) : 0;
          if (cond->v.i32 != 0) {
            labels.push_back({false, r.pos, targets.endPos, baseH, arity});
          } else if (targets.hasElse) {
            labels.push_back({false, targets.elsePos, targets.endPos, baseH, arity});
            r.pos = targets.elsePos;
          } else {
            r.pos = targets.endPos + 1;
          }
        } else {
          size_t baseH = stack.size() >= paramArity ? (stack.size() - paramArity) : 0;
          labels.push_back({op == 0x03, r.pos, targets.endPos, baseH, arity});
        }
        break;
      }

      case 0x05: {  // else (дошли до конца ветки then -> прыгаем за end)
        if (labels.empty()) return {false, "Unexpected else", {}};
        size_t endP = labels.back().endPos;
        labels.pop_back();
        r.pos = endP + 1;
        break;
      }

      case 0x0B: {  // end
        if (labels.size() <= 1) {
          // Конец тела функции
          std::vector<Value> results;
          if (ft->results.size() > stack.size()) {
            return {false, "Stack underflow on function return", {}};
          }
          results.assign(stack.end() - static_cast<ptrdiff_t>(ft->results.size()), stack.end());
          return {true, "", std::move(results)};
        }
        labels.pop_back();
        break;
      }

      case 0x0C: {  // br
        uint32_t d = 0;
        if (!r.readVarU32(d) || !branchTo(d, r.pos)) {
          return {false, "Invalid br target", {}};
        }
        if (labels.empty()) {
          std::vector<Value> results;
          results.assign(stack.end() - static_cast<ptrdiff_t>(ft->results.size()), stack.end());
          return {true, "", std::move(results)};
        }
        break;
      }

      case 0x0D: {  // br_if
        uint32_t d = 0;
        if (!r.readVarU32(d)) return {false, "Malformed br_if", {}};
        auto cond = pop();
        if (!cond) return {false, "Stack underflow on br_if", {}};
        if (cond->v.i32 != 0) {
          if (!branchTo(d, r.pos)) return {false, "Invalid br_if target", {}};
          if (labels.empty()) {
            std::vector<Value> results;
            results.assign(stack.end() - static_cast<ptrdiff_t>(ft->results.size()), stack.end());
            return {true, "", std::move(results)};
          }
        }
        break;
      }

      case 0x0E: {  // br_table
        uint32_t count = 0;
        if (!r.readVarU32(count)) return {false, "Malformed br_table", {}};
        std::vector<uint32_t> table(count);
        for (uint32_t i = 0; i < count; ++i) {
          if (!r.readVarU32(table[i])) return {false, "Malformed br_table entry", {}};
        }
        uint32_t defTarget = 0;
        if (!r.readVarU32(defTarget)) return {false, "Malformed br_table default", {}};
        auto idxVal = pop();
        if (!idxVal) return {false, "Stack underflow on br_table", {}};
        uint32_t idx = static_cast<uint32_t>(idxVal->v.i32);
        uint32_t chosen = (idx < table.size()) ? table[idx] : defTarget;
        if (!branchTo(chosen, r.pos)) return {false, "Invalid br_table target", {}};
        if (labels.empty()) {
          std::vector<Value> results;
          results.assign(stack.end() - static_cast<ptrdiff_t>(ft->results.size()), stack.end());
          return {true, "", std::move(results)};
        }
        break;
      }

      case 0x0F: {  // return
        std::vector<Value> results;
        if (ft->results.size() > stack.size()) {
          return {false, "Stack underflow on return", {}};
        }
        results.assign(stack.end() - static_cast<ptrdiff_t>(ft->results.size()), stack.end());
        return {true, "", std::move(results)};
      }

      case 0x10: {  // call
        uint32_t targetIdx = 0;
        if (!r.readVarU32(targetIdx)) return {false, "Malformed call", {}};
        const FuncType* calleeType = GetFuncType(targetIdx);
        if (!calleeType || stack.size() < calleeType->params.size()) {
          return {false, "Call signature or stack error", {}};
        }
        std::vector<Value> callArgs(
            stack.end() - static_cast<ptrdiff_t>(calleeType->params.size()), stack.end());
        stack.resize(stack.size() - calleeType->params.size());
        auto cr = ExecuteFunction(targetIdx, callArgs, callDepth + 1);
        if (!cr.ok) return cr;
        for (auto& rv : cr.results) stack.push_back(rv);
        break;
      }

      case 0x11: {  // call_indirect
        uint32_t typeIdx = 0;
        uint8_t tblIdx = 0;
        if (!r.readVarU32(typeIdx) || !r.readByte(tblIdx) ||
            typeIdx >= mModule->types.size()) {
          return {false, "Malformed call_indirect", {}};
        }
        auto elemIdx = pop();
        if (!elemIdx) return {false, "Stack underflow on call_indirect", {}};
        uint32_t slot = static_cast<uint32_t>(elemIdx->v.i32);
        if (slot >= mTable.size() || mTable[slot] < 0) {
          return {false, "Undefined element in call_indirect", {}};
        }
        uint32_t targetFunc = static_cast<uint32_t>(mTable[slot]);
        const FuncType* actual = GetFuncType(targetFunc);
        if (!actual || !(*actual == mModule->types[typeIdx])) {
          return {false, "Indirect call signature mismatch", {}};
        }
        if (stack.size() < actual->params.size()) {
          return {false, "Stack underflow for call_indirect args", {}};
        }
        std::vector<Value> callArgs(
            stack.end() - static_cast<ptrdiff_t>(actual->params.size()), stack.end());
        stack.resize(stack.size() - actual->params.size());
        auto cr = ExecuteFunction(targetFunc, callArgs, callDepth + 1);
        if (!cr.ok) return cr;
        for (auto& rv : cr.results) stack.push_back(rv);
        break;
      }

      case 0x1A:  // drop
        if (!pop()) return {false, "Stack underflow on drop", {}};
        break;

      case 0x1B: {  // select
        auto c = pop(), v2 = pop(), v1 = pop();
        if (!c || !v2 || !v1) return {false, "Stack underflow on select", {}};
        stack.push_back(c->v.i32 != 0 ? *v1 : *v2);
        break;
      }

      case 0x20: {  // local.get
        uint32_t idx = 0;
        if (!r.readVarU32(idx) || idx >= locals.size()) return {false, "Bad local.get", {}};
        stack.push_back(locals[idx]);
        break;
      }
      case 0x21: {  // local.set
        uint32_t idx = 0;
        if (!r.readVarU32(idx) || idx >= locals.size()) return {false, "Bad local.set", {}};
        auto v = pop();
        if (!v) return {false, "Stack underflow on local.set", {}};
        locals[idx] = *v;
        break;
      }
      case 0x22: {  // local.tee
        uint32_t idx = 0;
        if (!r.readVarU32(idx) || idx >= locals.size() || stack.empty()) {
          return {false, "Bad local.tee", {}};
        }
        locals[idx] = stack.back();
        break;
      }
      case 0x23: {  // global.get
        uint32_t idx = 0;
        if (!r.readVarU32(idx) || idx >= mGlobals.size()) return {false, "Bad global.get", {}};
        stack.push_back(mGlobals[idx]);
        break;
      }
      case 0x24: {  // global.set
        uint32_t idx = 0;
        if (!r.readVarU32(idx) || idx >= mGlobals.size()) return {false, "Bad global.set", {}};
        auto v = pop();
        if (!v) return {false, "Stack underflow on global.set", {}};
        mGlobals[idx] = *v;
        break;
      }

      // --- Инструкции доступа к линейной памяти (0x28..0x40) ---
      case 0x28: case 0x29: case 0x2A: case 0x2B:
      case 0x2C: case 0x2D: case 0x2E: case 0x2F: {
        uint32_t align = 0, offset = 0;
        if (!r.readVarU32(align) || !r.readVarU32(offset)) {
          return {false, "Bad memarg", {}};
        }
        auto base = pop();
        if (!base) return {false, "Stack underflow on load", {}};
        uint64_t addr = static_cast<uint64_t>(static_cast<uint32_t>(base->v.i32)) + offset;
        if (op == 0x28) { int32_t x = 0; if (!ReadMem(mMemory, addr, x)) return {false, "Memory access out of bounds", {}}; stack.push_back(Value::I32(x)); }
        else if (op == 0x29) { int64_t x = 0; if (!ReadMem(mMemory, addr, x)) return {false, "Memory access out of bounds", {}}; stack.push_back(Value::I64(x)); }
        else if (op == 0x2A) { float x = 0; if (!ReadMem(mMemory, addr, x)) return {false, "Memory access out of bounds", {}}; stack.push_back(Value::F32(x)); }
        else if (op == 0x2B) { double x = 0; if (!ReadMem(mMemory, addr, x)) return {false, "Memory access out of bounds", {}}; stack.push_back(Value::F64(x)); }
        else if (op == 0x2C) { int8_t x = 0; if (!ReadMem(mMemory, addr, x)) return {false, "Memory access out of bounds", {}}; stack.push_back(Value::I32(x)); }
        else if (op == 0x2D) { uint8_t x = 0; if (!ReadMem(mMemory, addr, x)) return {false, "Memory access out of bounds", {}}; stack.push_back(Value::I32(x)); }
        else if (op == 0x2E) { int16_t x = 0; if (!ReadMem(mMemory, addr, x)) return {false, "Memory access out of bounds", {}}; stack.push_back(Value::I32(x)); }
        else if (op == 0x2F) { uint16_t x = 0; if (!ReadMem(mMemory, addr, x)) return {false, "Memory access out of bounds", {}}; stack.push_back(Value::I32(x)); }
        break;
      }

      case 0x36: case 0x37: case 0x38: case 0x39:
      case 0x3A: case 0x3B: {
        uint32_t align = 0, offset = 0;
        if (!r.readVarU32(align) || !r.readVarU32(offset)) {
          return {false, "Bad store memarg", {}};
        }
        auto val = pop(), base = pop();
        if (!val || !base) return {false, "Stack underflow on store", {}};
        uint64_t addr = static_cast<uint64_t>(static_cast<uint32_t>(base->v.i32)) + offset;
        bool ok = false;
        if (op == 0x36) ok = WriteMem(mMemory, addr, val->v.i32);
        else if (op == 0x37) ok = WriteMem(mMemory, addr, val->v.i64);
        else if (op == 0x38) ok = WriteMem(mMemory, addr, val->v.f32);
        else if (op == 0x39) ok = WriteMem(mMemory, addr, val->v.f64);
        else if (op == 0x3A) ok = WriteMem(mMemory, addr, static_cast<uint8_t>(val->v.i32 & 0xFF));
        else if (op == 0x3B) ok = WriteMem(mMemory, addr, static_cast<uint16_t>(val->v.i32 & 0xFFFF));
        if (!ok) return {false, "Memory store out of bounds", {}};
        break;
      }

      case 0x3F: {  // memory.size
        uint8_t zero = 0;
        if (!r.readByte(zero)) return {false, "Malformed memory.size", {}};
        stack.push_back(Value::I32(static_cast<int32_t>(memoryPages())));
        break;
      }
      case 0x40: {  // memory.grow
        uint8_t zero = 0;
        if (!r.readByte(zero)) return {false, "Malformed memory.grow", {}};
        auto delta = pop();
        if (!delta) return {false, "Stack underflow on memory.grow", {}};
        uint32_t oldPages = memoryPages();
        uint32_t addPages = static_cast<uint32_t>(delta->v.i32);
        uint64_t newPages = static_cast<uint64_t>(oldPages) + addPages;
        uint32_t maxAllowed = mModule->memoryLimits.maxPages.value_or(1024u);
        if (newPages > maxAllowed || newPages > 1024u) {
          stack.push_back(Value::I32(-1));
        } else {
          mMemory.resize(static_cast<size_t>(newPages) * kWasmPageSize, 0);
          stack.push_back(Value::I32(static_cast<int32_t>(oldPages)));
        }
        break;
      }

      // --- Константы ---
      case 0x41: { int32_t x = 0; if (!r.readVarI32(x)) return {false, "Bad i32.const", {}}; stack.push_back(Value::I32(x)); break; }
      case 0x42: { int64_t x = 0; if (!r.readVarI64(x)) return {false, "Bad i64.const", {}}; stack.push_back(Value::I64(x)); break; }
      case 0x43: { float x = 0; if (!r.readF32(x)) return {false, "Bad f32.const", {}}; stack.push_back(Value::F32(x)); break; }
      case 0x44: { double x = 0; if (!r.readF64(x)) return {false, "Bad f64.const", {}}; stack.push_back(Value::F64(x)); break; }

      // --- Сравнения i32 (0x45..0x4F) ---
      case 0x45: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::I32(a->v.i32 == 0 ? 1 : 0)); break; }
      case 0x46: case 0x47: case 0x48: case 0x49: case 0x4A:
      case 0x4B: case 0x4C: case 0x4D: case 0x4E: case 0x4F: {
        auto b = pop(), a = pop();
        if (!a || !b) return {false, "Underflow", {}};
        int32_t x = a->v.i32, y = b->v.i32;
        uint32_t ux = static_cast<uint32_t>(x), uy = static_cast<uint32_t>(y);
        bool c = false;
        switch (op) {
          case 0x46: c = (x == y); break;
          case 0x47: c = (x != y); break;
          case 0x48: c = (x < y); break;
          case 0x49: c = (ux < uy); break;
          case 0x4A: c = (x > y); break;
          case 0x4B: c = (ux > uy); break;
          case 0x4C: c = (x <= y); break;
          case 0x4D: c = (ux <= uy); break;
          case 0x4E: c = (x >= y); break;
          case 0x4F: c = (ux >= uy); break;
        }
        stack.push_back(Value::I32(c ? 1 : 0));
        break;
      }

      // --- Сравнения i64 (0x50..0x5A) ---
      case 0x50: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::I32(a->v.i64 == 0 ? 1 : 0)); break; }
      case 0x51: case 0x52: case 0x53: case 0x54: case 0x55:
      case 0x56: case 0x57: case 0x58: case 0x59: case 0x5A: {
        auto b = pop(), a = pop();
        if (!a || !b) return {false, "Underflow", {}};
        int64_t x = a->v.i64, y = b->v.i64;
        uint64_t ux = static_cast<uint64_t>(x), uy = static_cast<uint64_t>(y);
        bool c = false;
        switch (op) {
          case 0x51: c = (x == y); break;
          case 0x52: c = (x != y); break;
          case 0x53: c = (x < y); break;
          case 0x54: c = (ux < uy); break;
          case 0x55: c = (x > y); break;
          case 0x56: c = (ux > uy); break;
          case 0x57: c = (x <= y); break;
          case 0x58: c = (ux <= uy); break;
          case 0x59: c = (x >= y); break;
          case 0x5A: c = (ux >= uy); break;
        }
        stack.push_back(Value::I32(c ? 1 : 0));
        break;
      }

      // --- Сравнения f64 (0x61..0x66) ---
      case 0x61: case 0x62: case 0x63: case 0x64: case 0x65: case 0x66: {
        auto b = pop(), a = pop();
        if (!a || !b) return {false, "Underflow", {}};
        double x = a->v.f64, y = b->v.f64;
        bool c = false;
        switch (op) {
          case 0x61: c = (x == y); break;
          case 0x62: c = (x != y); break;
          case 0x63: c = (x < y); break;
          case 0x64: c = (x > y); break;
          case 0x65: c = (x <= y); break;
          case 0x66: c = (x >= y); break;
        }
        stack.push_back(Value::I32(c ? 1 : 0));
        break;
      }

      // --- Унарные и бинарные i32 (0x67..0x78) ---
      case 0x67: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::I32(std::countl_zero(static_cast<uint32_t>(a->v.i32)))); break; }
      case 0x68: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::I32(std::countr_zero(static_cast<uint32_t>(a->v.i32)))); break; }
      case 0x69: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::I32(std::popcount(static_cast<uint32_t>(a->v.i32)))); break; }

      case 0x6A: case 0x6B: case 0x6C: case 0x6D: case 0x6E:
      case 0x6F: case 0x70: case 0x71: case 0x72: case 0x73:
      case 0x74: case 0x75: case 0x76: case 0x77: case 0x78: {
        auto b = pop(), a = pop();
        if (!a || !b) return {false, "Underflow", {}};
        int32_t x = a->v.i32, y = b->v.i32;
        uint32_t ux = static_cast<uint32_t>(x), uy = static_cast<uint32_t>(y);
        int32_t resVal = 0;
        switch (op) {
          case 0x6A: resVal = static_cast<int32_t>(ux + uy); break;
          case 0x6B: resVal = static_cast<int32_t>(ux - uy); break;
          case 0x6C: resVal = static_cast<int32_t>(ux * uy); break;
          case 0x6D:
            if (y == 0) return {false, "Integer divide by zero", {}};
            if (x == std::numeric_limits<int32_t>::min() && y == -1)
              return {false, "Integer overflow in i32.div_s", {}};
            resVal = x / y;
            break;
          case 0x6E:
            if (uy == 0) return {false, "Integer divide by zero", {}};
            resVal = static_cast<int32_t>(ux / uy);
            break;
          case 0x6F:
            if (y == 0) return {false, "Integer divide by zero", {}};
            resVal = (x == std::numeric_limits<int32_t>::min() && y == -1) ? 0 : (x % y);
            break;
          case 0x70:
            if (uy == 0) return {false, "Integer divide by zero", {}};
            resVal = static_cast<int32_t>(ux % uy);
            break;
          case 0x71: resVal = static_cast<int32_t>(ux & uy); break;
          case 0x72: resVal = static_cast<int32_t>(ux | uy); break;
          case 0x73: resVal = static_cast<int32_t>(ux ^ uy); break;
          case 0x74: resVal = static_cast<int32_t>(ux << (uy & 31u)); break;
          case 0x75: resVal = x >> (uy & 31u); break;
          case 0x76: resVal = static_cast<int32_t>(ux >> (uy & 31u)); break;
          case 0x77: resVal = static_cast<int32_t>(Rotl32(ux, uy)); break;
          case 0x78: resVal = static_cast<int32_t>(Rotr32(ux, uy)); break;
        }
        stack.push_back(Value::I32(resVal));
        break;
      }

      // --- Бинарные i64 (0x7C..0x8A) ---
      case 0x7C: case 0x7D: case 0x7E: case 0x7F: case 0x80:
      case 0x81: case 0x82: case 0x83: case 0x84: case 0x85:
      case 0x86: case 0x87: case 0x88: case 0x89: case 0x8A: {
        auto b = pop(), a = pop();
        if (!a || !b) return {false, "Underflow", {}};
        int64_t x = a->v.i64, y = b->v.i64;
        uint64_t ux = static_cast<uint64_t>(x), uy = static_cast<uint64_t>(y);
        int64_t resVal = 0;
        switch (op) {
          case 0x7C: resVal = static_cast<int64_t>(ux + uy); break;
          case 0x7D: resVal = static_cast<int64_t>(ux - uy); break;
          case 0x7E: resVal = static_cast<int64_t>(ux * uy); break;
          case 0x7F:
            if (y == 0) return {false, "Integer divide by zero", {}};
            if (x == std::numeric_limits<int64_t>::min() && y == -1)
              return {false, "Integer overflow in i64.div_s", {}};
            resVal = x / y;
            break;
          case 0x80:
            if (uy == 0) return {false, "Integer divide by zero", {}};
            resVal = static_cast<int64_t>(ux / uy);
            break;
          case 0x81:
            if (y == 0) return {false, "Integer divide by zero", {}};
            resVal = (x == std::numeric_limits<int64_t>::min() && y == -1) ? 0 : (x % y);
            break;
          case 0x82:
            if (uy == 0) return {false, "Integer divide by zero", {}};
            resVal = static_cast<int64_t>(ux % uy);
            break;
          case 0x83: resVal = static_cast<int64_t>(ux & uy); break;
          case 0x84: resVal = static_cast<int64_t>(ux | uy); break;
          case 0x85: resVal = static_cast<int64_t>(ux ^ uy); break;
          case 0x86: resVal = static_cast<int64_t>(ux << (uy & 63u)); break;
          case 0x87: resVal = x >> (uy & 63u); break;
          case 0x88: resVal = static_cast<int64_t>(ux >> (uy & 63u)); break;
          case 0x89: resVal = static_cast<int64_t>(Rotl64(ux, uy)); break;
          case 0x8A: resVal = static_cast<int64_t>(Rotr64(ux, uy)); break;
        }
        stack.push_back(Value::I64(resVal));
        break;
      }

      // --- Арифметика f32 (0x92..0x95) и f64 (0x99..0xA6) ---
      case 0x92: { auto b = pop(), a = pop(); if (!a || !b) return {false, "Underflow", {}}; stack.push_back(Value::F32(a->v.f32 + b->v.f32)); break; }
      case 0x93: { auto b = pop(), a = pop(); if (!a || !b) return {false, "Underflow", {}}; stack.push_back(Value::F32(a->v.f32 - b->v.f32)); break; }
      case 0x94: { auto b = pop(), a = pop(); if (!a || !b) return {false, "Underflow", {}}; stack.push_back(Value::F32(a->v.f32 * b->v.f32)); break; }
      case 0x95: { auto b = pop(), a = pop(); if (!a || !b) return {false, "Underflow", {}}; stack.push_back(Value::F32(a->v.f32 / b->v.f32)); break; }

      case 0x99: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::F64(std::abs(a->v.f64))); break; }
      case 0x9A: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::F64(-a->v.f64)); break; }
      case 0x9B: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::F64(std::ceil(a->v.f64))); break; }
      case 0x9C: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::F64(std::floor(a->v.f64))); break; }
      case 0x9D: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::F64(std::trunc(a->v.f64))); break; }
      case 0x9F: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::F64(std::sqrt(a->v.f64))); break; }
      case 0xA0: { auto b = pop(), a = pop(); if (!a || !b) return {false, "Underflow", {}}; stack.push_back(Value::F64(a->v.f64 + b->v.f64)); break; }
      case 0xA1: { auto b = pop(), a = pop(); if (!a || !b) return {false, "Underflow", {}}; stack.push_back(Value::F64(a->v.f64 - b->v.f64)); break; }
      case 0xA2: { auto b = pop(), a = pop(); if (!a || !b) return {false, "Underflow", {}}; stack.push_back(Value::F64(a->v.f64 * b->v.f64)); break; }
      case 0xA3: { auto b = pop(), a = pop(); if (!a || !b) return {false, "Underflow", {}}; stack.push_back(Value::F64(a->v.f64 / b->v.f64)); break; }
      case 0xA4: { auto b = pop(), a = pop(); if (!a || !b) return {false, "Underflow", {}}; stack.push_back(Value::F64(std::min(a->v.f64, b->v.f64))); break; }
      case 0xA5: { auto b = pop(), a = pop(); if (!a || !b) return {false, "Underflow", {}}; stack.push_back(Value::F64(std::max(a->v.f64, b->v.f64))); break; }

      // --- Преобразования типов (wrap / extend / convert / trunc / promote / demote) ---
      case 0xA7: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::I32(static_cast<int32_t>(a->v.i64))); break; }
      case 0xAC: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::I64(static_cast<int64_t>(a->v.i32))); break; }
      case 0xAD: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::I64(static_cast<int64_t>(static_cast<uint32_t>(a->v.i32)))); break; }
      case 0xAA: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::I32(static_cast<int32_t>(a->v.f64))); break; }
      case 0xB7: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::F64(static_cast<double>(a->v.i32))); break; }
      case 0xB8: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::F64(static_cast<double>(static_cast<uint32_t>(a->v.i32)))); break; }
      case 0xB9: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::F64(static_cast<double>(a->v.i64))); break; }
      case 0xBB: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::F64(static_cast<double>(a->v.f32))); break; }
      case 0xB6: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::F32(static_cast<float>(a->v.f64))); break; }

      // --- Sign-Extension Operators (0xC0..0xC4) ---
      case 0xC0: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::I32(static_cast<int32_t>(static_cast<int8_t>(a->v.i32)))); break; }
      case 0xC1: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::I32(static_cast<int32_t>(static_cast<int16_t>(a->v.i32)))); break; }
      case 0xC2: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::I64(static_cast<int64_t>(static_cast<int8_t>(a->v.i64)))); break; }
      case 0xC3: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::I64(static_cast<int64_t>(static_cast<int16_t>(a->v.i64)))); break; }
      case 0xC4: { auto a = pop(); if (!a) return {false, "Underflow", {}}; stack.push_back(Value::I64(static_cast<int64_t>(static_cast<int32_t>(a->v.i64)))); break; }

      // --- Reference Types (funcref) & Table Get/Set ---
      case 0x25: {  // table.get
        uint32_t tidx = 0;
        if (!r.readVarU32(tidx) || tidx != 0) return {false, "Invalid table.get index", {}};
        auto idxV = pop();
        if (!idxV) return {false, "Underflow on table.get", {}};
        uint32_t idx = static_cast<uint32_t>(idxV->v.i32);
        if (idx >= mTable.size()) return {false, "table.get out of bounds", {}};
        stack.push_back(Value::FuncRef(mTable[idx]));
        break;
      }
      case 0x26: {  // table.set
        uint32_t tidx = 0;
        if (!r.readVarU32(tidx) || tidx != 0) return {false, "Invalid table.set index", {}};
        auto valV = pop(), idxV = pop();
        if (!valV || !idxV) return {false, "Underflow on table.set", {}};
        uint32_t idx = static_cast<uint32_t>(idxV->v.i32);
        if (idx >= mTable.size()) return {false, "table.set out of bounds", {}};
        mTable[idx] = valV->v.i32;
        break;
      }
      case 0xD0: {  // ref.null
        uint8_t ht = 0;
        if (!r.readByte(ht)) return {false, "Malformed ref.null", {}};
        stack.push_back(Value::FuncRef(-1));
        break;
      }
      case 0xD1: {  // ref.is_null
        auto v = pop();
        if (!v) return {false, "Underflow on ref.is_null", {}};
        stack.push_back(Value::I32(v->v.i32 < 0 ? 1 : 0));
        break;
      }
      case 0xD2: {  // ref.func
        uint32_t fi = 0;
        if (!r.readVarU32(fi)) return {false, "Malformed ref.func", {}};
        stack.push_back(Value::FuncRef(static_cast<int32_t>(fi)));
        break;
      }

      // --- 0xFC Префикс: Saturating Truncation, Bulk Memory, Table Ops ---
      case 0xFC: {
        uint32_t sub = 0;
        if (!r.readVarU32(sub)) return {false, "Malformed 0xFC opcode", {}};
        switch (sub) {
          case 0: {  // i32.trunc_sat_f32_s
            auto a = pop(); if (!a) return {false, "Underflow", {}};
            float x = a->v.f32;
            int32_t out = 0;
            if (!std::isnan(x)) {
              if (x >= 2147483648.0f) out = std::numeric_limits<int32_t>::max();
              else if (x <= -2147483648.0f) out = std::numeric_limits<int32_t>::min();
              else out = static_cast<int32_t>(std::trunc(x));
            }
            stack.push_back(Value::I32(out));
            break;
          }
          case 1: {  // i32.trunc_sat_f32_u
            auto a = pop(); if (!a) return {false, "Underflow", {}};
            float x = a->v.f32;
            uint32_t out = 0;
            if (!std::isnan(x) && x > 0.0f) {
              if (x >= 4294967296.0f) out = std::numeric_limits<uint32_t>::max();
              else out = static_cast<uint32_t>(std::trunc(x));
            }
            stack.push_back(Value::I32(static_cast<int32_t>(out)));
            break;
          }
          case 2: {  // i32.trunc_sat_f64_s
            auto a = pop(); if (!a) return {false, "Underflow", {}};
            double x = a->v.f64;
            int32_t out = 0;
            if (!std::isnan(x)) {
              if (x >= 2147483647.0) out = std::numeric_limits<int32_t>::max();
              else if (x <= -2147483648.0) out = std::numeric_limits<int32_t>::min();
              else out = static_cast<int32_t>(std::trunc(x));
            }
            stack.push_back(Value::I32(out));
            break;
          }
          case 3: {  // i32.trunc_sat_f64_u
            auto a = pop(); if (!a) return {false, "Underflow", {}};
            double x = a->v.f64;
            uint32_t out = 0;
            if (!std::isnan(x) && x > 0.0) {
              if (x >= 4294967295.0) out = std::numeric_limits<uint32_t>::max();
              else out = static_cast<uint32_t>(std::trunc(x));
            }
            stack.push_back(Value::I32(static_cast<int32_t>(out)));
            break;
          }
          case 4: {  // i64.trunc_sat_f32_s
            auto a = pop(); if (!a) return {false, "Underflow", {}};
            float x = a->v.f32;
            int64_t out = 0;
            if (!std::isnan(x)) {
              if (x >= 9223372036854775808.0f) out = std::numeric_limits<int64_t>::max();
              else if (x <= -9223372036854775808.0f) out = std::numeric_limits<int64_t>::min();
              else out = static_cast<int64_t>(std::trunc(x));
            }
            stack.push_back(Value::I64(out));
            break;
          }
          case 5: {  // i64.trunc_sat_f32_u
            auto a = pop(); if (!a) return {false, "Underflow", {}};
            float x = a->v.f32;
            uint64_t out = 0;
            if (!std::isnan(x) && x > 0.0f) {
              if (x >= 18446744073709551616.0f) out = std::numeric_limits<uint64_t>::max();
              else out = static_cast<uint64_t>(std::trunc(x));
            }
            stack.push_back(Value::I64(static_cast<int64_t>(out)));
            break;
          }
          case 6: {  // i64.trunc_sat_f64_s
            auto a = pop(); if (!a) return {false, "Underflow", {}};
            double x = a->v.f64;
            int64_t out = 0;
            if (!std::isnan(x)) {
              if (x >= 9223372036854775808.0) out = std::numeric_limits<int64_t>::max();
              else if (x <= -9223372036854775808.0) out = std::numeric_limits<int64_t>::min();
              else out = static_cast<int64_t>(std::trunc(x));
            }
            stack.push_back(Value::I64(out));
            break;
          }
          case 7: {  // i64.trunc_sat_f64_u
            auto a = pop(); if (!a) return {false, "Underflow", {}};
            double x = a->v.f64;
            uint64_t out = 0;
            if (!std::isnan(x) && x > 0.0) {
              if (x >= 18446744073709551616.0) out = std::numeric_limits<uint64_t>::max();
              else out = static_cast<uint64_t>(std::trunc(x));
            }
            stack.push_back(Value::I64(static_cast<int64_t>(out)));
            break;
          }
          case 8: {  // memory.init segidx memidx
            uint32_t segIdx = 0;
            uint8_t memIdx = 0;
            if (!r.readVarU32(segIdx) || !r.readByte(memIdx)) {
              return {false, "Malformed memory.init", {}};
            }
            auto lenV = pop(), srcV = pop(), dstV = pop();
            if (!lenV || !srcV || !dstV) return {false, "Underflow on memory.init", {}};
            if (segIdx >= mDataSegments.size()) {
              return {false, "memory.init invalid segment index", {}};
            }
            uint64_t dst = static_cast<uint32_t>(dstV->v.i32);
            uint64_t src = static_cast<uint32_t>(srcV->v.i32);
            uint64_t n = static_cast<uint32_t>(lenV->v.i32);
            const auto& seg = mDataSegments[segIdx];
            size_t segAvail = mDataDropped[segIdx] ? 0 : seg.size();
            if (src + n > segAvail || dst + n > mMemory.size()) {
              return {false, "memory.init out of bounds", {}};
            }
            if (n > 0) std::memcpy(mMemory.data() + dst, seg.data() + src, static_cast<size_t>(n));
            break;
          }
          case 9: {  // data.drop segidx
            uint32_t segIdx = 0;
            if (!r.readVarU32(segIdx) || segIdx >= mDataDropped.size()) {
              return {false, "Malformed data.drop", {}};
            }
            mDataDropped[segIdx] = true;
            break;
          }
          case 10: {  // memory.copy dstMem srcMem
            uint8_t m1 = 0, m2 = 0;
            if (!r.readByte(m1) || !r.readByte(m2)) return {false, "Malformed memory.copy", {}};
            auto lenV = pop(), srcV = pop(), dstV = pop();
            if (!lenV || !srcV || !dstV) return {false, "Underflow on memory.copy", {}};
            uint64_t dst = static_cast<uint32_t>(dstV->v.i32);
            uint64_t src = static_cast<uint32_t>(srcV->v.i32);
            uint64_t n = static_cast<uint32_t>(lenV->v.i32);
            if (dst + n > mMemory.size() || src + n > mMemory.size()) {
              return {false, "memory.copy out of bounds", {}};
            }
            if (n > 0) std::memmove(mMemory.data() + dst, mMemory.data() + src, static_cast<size_t>(n));
            break;
          }
          case 11: {  // memory.fill memIdx
            uint8_t m = 0;
            if (!r.readByte(m)) return {false, "Malformed memory.fill", {}};
            auto lenV = pop(), valV = pop(), dstV = pop();
            if (!lenV || !valV || !dstV) return {false, "Underflow on memory.fill", {}};
            uint64_t dst = static_cast<uint32_t>(dstV->v.i32);
            uint64_t n = static_cast<uint32_t>(lenV->v.i32);
            if (dst + n > mMemory.size()) {
              return {false, "memory.fill out of bounds", {}};
            }
            if (n > 0) std::memset(mMemory.data() + dst, valV->v.i32 & 0xFF, static_cast<size_t>(n));
            break;
          }
          case 15: {  // table.grow
            uint32_t tidx = 0;
            if (!r.readVarU32(tidx) || tidx != 0) return {false, "Invalid table.grow", {}};
            auto deltaV = pop(), initV = pop();
            if (!deltaV || !initV) return {false, "Underflow on table.grow", {}};
            uint32_t oldSz = static_cast<uint32_t>(mTable.size());
            uint32_t add = static_cast<uint32_t>(deltaV->v.i32);
            uint64_t newSz = static_cast<uint64_t>(oldSz) + add;
            uint32_t maxAllowed = mModule->tableLimits.maxPages.value_or(65536u);
            if (newSz > maxAllowed || newSz > 65536u) {
              stack.push_back(Value::I32(-1));
            } else {
              mTable.resize(static_cast<size_t>(newSz), initV->v.i32);
              stack.push_back(Value::I32(static_cast<int32_t>(oldSz)));
            }
            break;
          }
          case 16: {  // table.size
            uint32_t tidx = 0;
            if (!r.readVarU32(tidx) || tidx != 0) return {false, "Invalid table.size", {}};
            stack.push_back(Value::I32(static_cast<int32_t>(mTable.size())));
            break;
          }
          case 17: {  // table.fill
            uint32_t tidx = 0;
            if (!r.readVarU32(tidx) || tidx != 0) return {false, "Invalid table.fill", {}};
            auto lenV = pop(), valV = pop(), dstV = pop();
            if (!lenV || !valV || !dstV) return {false, "Underflow on table.fill", {}};
            uint64_t dst = static_cast<uint32_t>(dstV->v.i32);
            uint64_t n = static_cast<uint32_t>(lenV->v.i32);
            if (dst + n > mTable.size()) return {false, "table.fill out of bounds", {}};
            for (uint64_t k = 0; k < n; ++k) mTable[static_cast<size_t>(dst + k)] = valV->v.i32;
            break;
          }
          default:
            return {false, "Unsupported 0xFC sub-opcode: " + std::to_string(sub), {}};
        }
        break;
      }

      default:
        return {false, "Unsupported Wasm opcode: " + std::to_string(op), {}};
    }
  }

  std::vector<Value> results;
  if (ft->results.size() <= stack.size()) {
    results.assign(stack.end() - static_cast<ptrdiff_t>(ft->results.size()), stack.end());
  }
  return {true, "", std::move(results)};
}

}  // namespace wasm
