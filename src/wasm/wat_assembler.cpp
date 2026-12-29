/* MPL 2.0 - wasm/wat_assembler
 *
 * Полноценный ассемблер WebAssembly Text Format (WAT -> бинарный .wasm \0asm v1):
 *   - S-expression лексер и рекурсивный парсер (поддержка плоской и folded-записи,
 *     строковых литералов с escape-последовательностями, блочных `(; ... ;)` и
 *     строчных `;;` комментариев)
 *   - Секции: type, import, func, table, memory, global, export, start, elem, code, data
 *   - Именованные идентификаторы ($func, $param, $local, $global, $type, $label)
 *   - Поддержка WebAssembly 1.0 + Sign-Extension + Saturating Truncation +
 *     Bulk Memory (memory.copy / memory.fill / memory.init / data.drop) +
 *     Reference Types (funcref / ref.null / ref.is_null / ref.func / table.get/set/size/grow/fill) +
 *     Multi-value returns & block types!
 */
#include "wasm/wasm_engine.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <unordered_map>

namespace wasm {

namespace {

//-----------------------------------------------------------------------------
// LEB128 и бинарная запись секций .wasm
//-----------------------------------------------------------------------------

void WriteU32(std::vector<uint8_t>& out, uint32_t v) {
  do {
    uint8_t b = static_cast<uint8_t>(v & 0x7Fu);
    v >>= 7;
    if (v != 0) b |= 0x80u;
    out.push_back(b);
  } while (v != 0);
}

void WriteI32(std::vector<uint8_t>& out, int32_t v) {
  bool more = true;
  while (more) {
    uint8_t b = static_cast<uint8_t>(v & 0x7F);
    v >>= 7;
    bool signBit = (b & 0x40) != 0;
    if ((v == 0 && !signBit) || (v == -1 && signBit)) {
      more = false;
    } else {
      b |= 0x80u;
    }
    out.push_back(b);
  }
}

void WriteI64(std::vector<uint8_t>& out, int64_t v) {
  bool more = true;
  while (more) {
    uint8_t b = static_cast<uint8_t>(v & 0x7F);
    v >>= 7;
    bool signBit = (b & 0x40) != 0;
    if ((v == 0 && !signBit) || (v == -1 && signBit)) {
      more = false;
    } else {
      b |= 0x80u;
    }
    out.push_back(b);
  }
}

void WriteF32(std::vector<uint8_t>& out, float v) {
  uint8_t buf[4];
  std::memcpy(buf, &v, 4);
  out.insert(out.end(), buf, buf + 4);
}

void WriteF64(std::vector<uint8_t>& out, double v) {
  uint8_t buf[8];
  std::memcpy(buf, &v, 8);
  out.insert(out.end(), buf, buf + 8);
}

void WriteStr(std::vector<uint8_t>& out, std::string_view s) {
  WriteU32(out, static_cast<uint32_t>(s.size()));
  out.insert(out.end(), s.begin(), s.end());
}

void WriteSection(std::vector<uint8_t>& out, uint8_t id,
                  const std::vector<uint8_t>& body) {
  if (body.empty()) return;
  out.push_back(id);
  WriteU32(out, static_cast<uint32_t>(body.size()));
  out.insert(out.end(), body.begin(), body.end());
}

//-----------------------------------------------------------------------------
// S-expression AST и лексер WAT
//-----------------------------------------------------------------------------

struct SExpr {
  bool isList{false};
  bool isString{false};
  std::string atom;
  std::vector<uint8_t> strBytes;
  std::vector<SExpr> list;
};

int HexDigit(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

class WatParser {
 public:
  explicit WatParser(std::string_view src) : mSrc(src) {}

  bool parseAll(std::vector<SExpr>& out, std::string& err) {
    skipWs();
    while (mPos < mSrc.size()) {
      SExpr e;
      if (!parseExpr(e, err)) return false;
      out.push_back(std::move(e));
      skipWs();
    }
    return true;
  }

 private:
  void skipWs() {
    while (mPos < mSrc.size()) {
      char c = mSrc[mPos];
      if (std::isspace(static_cast<unsigned char>(c))) {
        ++mPos;
      } else if (c == ';' && mPos + 1 < mSrc.size() && mSrc[mPos + 1] == ';') {
        mPos += 2;
        while (mPos < mSrc.size() && mSrc[mPos] != '\n') ++mPos;
      } else if (c == '(' && mPos + 1 < mSrc.size() && mSrc[mPos + 1] == ';') {
        mPos += 2;
        int depth = 1;
        while (mPos + 1 < mSrc.size() && depth > 0) {
          if (mSrc[mPos] == '(' && mSrc[mPos + 1] == ';') { ++depth; mPos += 2; }
          else if (mSrc[mPos] == ';' && mSrc[mPos + 1] == ')') { --depth; mPos += 2; }
          else { ++mPos; }
        }
      } else {
        break;
      }
    }
  }

  bool parseExpr(SExpr& out, std::string& err) {
    skipWs();
    if (mPos >= mSrc.size()) {
      err = "Unexpected EOF in WAT";
      return false;
    }
    if (mSrc[mPos] == '(') {
      ++mPos;
      out.isList = true;
      skipWs();
      while (mPos < mSrc.size() && mSrc[mPos] != ')') {
        SExpr child;
        if (!parseExpr(child, err)) return false;
        out.list.push_back(std::move(child));
        skipWs();
      }
      if (mPos >= mSrc.size() || mSrc[mPos] != ')') {
        err = "Unterminated '(' in WAT";
        return false;
      }
      ++mPos;
      return true;
    }
    if (mSrc[mPos] == '"') {
      ++mPos;
      out.isString = true;
      while (mPos < mSrc.size() && mSrc[mPos] != '"') {
        if (mSrc[mPos] == '\\' && mPos + 1 < mSrc.size()) {
          ++mPos;
          char esc = mSrc[mPos++];
          if (esc == 'n') out.strBytes.push_back('\n');
          else if (esc == 'r') out.strBytes.push_back('\r');
          else if (esc == 't') out.strBytes.push_back('\t');
          else if (esc == '\\') out.strBytes.push_back('\\');
          else if (esc == '"') out.strBytes.push_back('"');
          else if (esc == '\'') out.strBytes.push_back('\'');
          else if (mPos < mSrc.size() && HexDigit(esc) >= 0 && HexDigit(mSrc[mPos]) >= 0) {
            uint8_t b = static_cast<uint8_t>((HexDigit(esc) << 4) | HexDigit(mSrc[mPos++]));
            out.strBytes.push_back(b);
          } else {
            out.strBytes.push_back(static_cast<uint8_t>(esc));
          }
        } else {
          out.strBytes.push_back(static_cast<uint8_t>(mSrc[mPos++]));
        }
      }
      if (mPos >= mSrc.size() || mSrc[mPos] != '"') {
        err = "Unterminated string literal in WAT";
        return false;
      }
      ++mPos;
      out.atom.assign(reinterpret_cast<const char*>(out.strBytes.data()), out.strBytes.size());
      return true;
    }
    size_t st = mPos;
    while (mPos < mSrc.size() && !std::isspace(static_cast<unsigned char>(mSrc[mPos])) &&
           mSrc[mPos] != '(' && mSrc[mPos] != ')' && mSrc[mPos] != '"') {
      if (mSrc[mPos] == ';' && mPos + 1 < mSrc.size() && mSrc[mPos + 1] == ';') break;
      ++mPos;
    }
    if (mPos == st) {
      err = "Unexpected character in WAT";
      return false;
    }
    out.atom.assign(mSrc.substr(st, mPos - st));
    return true;
  }

  std::string_view mSrc;
  size_t mPos{0};
};

std::optional<ValType> ParseValType(std::string_view s) {
  if (s == "i32") return ValType::I32;
  if (s == "i64") return ValType::I64;
  if (s == "f32") return ValType::F32;
  if (s == "f64") return ValType::F64;
  if (s == "funcref") return ValType::FuncRef;
  return std::nullopt;
}

bool ParseInt64(std::string_view s, int64_t& out) {
  std::string clean;
  clean.reserve(s.size());
  for (char c : s) {
    if (c != '_') clean.push_back(c);
  }
  if (clean.empty()) return false;
  char* end = nullptr;
  int base = 10;
  std::string_view sv = clean;
  bool neg = false;
  if (sv[0] == '-') { neg = true; sv.remove_prefix(1); }
  else if (sv[0] == '+') { sv.remove_prefix(1); }
  if (sv.size() > 2 && sv[0] == '0' && (sv[1] == 'x' || sv[1] == 'X')) {
    base = 16;
    sv.remove_prefix(2);
  }
  std::string tmp(sv);
  unsigned long long uv = std::strtoull(tmp.c_str(), &end, base);
  if (!end || *end != '\0') return false;
  out = neg ? static_cast<int64_t>(0ULL - uv) : static_cast<int64_t>(uv);
  return true;
}

bool ParseDouble(std::string_view s, double& out) {
  if (s == "nan" || s == "+nan") { out = std::numeric_limits<double>::quiet_NaN(); return true; }
  if (s == "-nan") { out = -std::numeric_limits<double>::quiet_NaN(); return true; }
  if (s == "inf" || s == "+inf") { out = std::numeric_limits<double>::infinity(); return true; }
  if (s == "-inf") { out = -std::numeric_limits<double>::infinity(); return true; }
  std::string clean;
  for (char c : s) if (c != '_') clean.push_back(c);
  char* end = nullptr;
  out = std::strtod(clean.c_str(), &end);
  return end && *end == '\0';
}

struct WatFuncDecl {
  std::string name;
  FuncType sig;
  uint32_t typeIndex{0};
  std::unordered_map<std::string, uint32_t> localNames;
  std::vector<ValType> extraLocals;
  std::vector<SExpr> bodyExprs;
  std::vector<std::string> inlineExports;
};

struct WatGlobalDecl {
  std::string name;
  ValType type{ValType::I32};
  bool mut{false};
  std::vector<SExpr> initExpr;
  std::vector<std::string> inlineExports;
};

struct WatDataDecl {
  bool passive{false};
  std::vector<SExpr> offsetExpr;
  std::vector<uint8_t> bytes;
};

struct WatElemDecl {
  std::vector<SExpr> offsetExpr;
  std::vector<std::string> funcRefs;
};

class WatAssembler {
 public:
  WatResult assemble(const SExpr& modExpr) {
    WatResult res;
    if (!modExpr.isList || modExpr.list.empty() || modExpr.list[0].atom != "module") {
      res.error = "Top-level WAT form must be (module ...)";
      return res;
    }

    // Проход 1: сбор объявлений (types, imports, funcs, memory, table, globals, exports, start, elem, data)
    for (size_t i = 1; i < modExpr.list.size(); ++i) {
      const SExpr& item = modExpr.list[i];
      if (!item.isList || item.list.empty()) continue;
      const std::string& kw = item.list[0].atom;

      if (kw == "type") {
        size_t p = 1;
        std::string tname;
        if (p < item.list.size() && !item.list[p].isList && !item.list[p].isString &&
            !item.list[p].atom.empty() && item.list[p].atom[0] == '$') {
          tname = item.list[p++].atom;
        }
        FuncType ft;
        if (p < item.list.size() && item.list[p].isList && !item.list[p].list.empty() &&
            item.list[p].list[0].atom == "func") {
          const auto& fl = item.list[p].list;
          for (size_t k = 1; k < fl.size(); ++k) {
            if (!fl[k].isList || fl[k].list.empty()) continue;
            if (fl[k].list[0].atom == "param") {
              for (size_t m = 1; m < fl[k].list.size(); ++m) {
                if (auto vt = ParseValType(fl[k].list[m].atom)) ft.params.push_back(*vt);
              }
            } else if (fl[k].list[0].atom == "result") {
              for (size_t m = 1; m < fl[k].list.size(); ++m) {
                if (auto vt = ParseValType(fl[k].list[m].atom)) ft.results.push_back(*vt);
              }
            }
          }
        }
        uint32_t idx = static_cast<uint32_t>(mTypes.size());
        mTypes.push_back(std::move(ft));
        if (!tname.empty()) mTypeNames[tname] = idx;
      } else if (kw == "import") {
        if (item.list.size() >= 4 && item.list[1].isString && item.list[2].isString &&
            item.list[3].isList && !item.list[3].list.empty() &&
            item.list[3].list[0].atom == "func") {
          ImportDesc imp;
          imp.module = item.list[1].atom;
          imp.name = item.list[2].atom;
          imp.kind = ExternalKind::Func;
          const auto& fl = item.list[3].list;
          size_t k = 1;
          std::string fname;
          if (k < fl.size() && !fl[k].isList && !fl[k].atom.empty() && fl[k].atom[0] == '$') {
            fname = fl[k++].atom;
          }
          FuncType ft;
          for (; k < fl.size(); ++k) {
            if (!fl[k].isList || fl[k].list.empty()) continue;
            if (fl[k].list[0].atom == "param") {
              for (size_t m = 1; m < fl[k].list.size(); ++m) {
                if (auto vt = ParseValType(fl[k].list[m].atom)) ft.params.push_back(*vt);
              }
            } else if (fl[k].list[0].atom == "result") {
              for (size_t m = 1; m < fl[k].list.size(); ++m) {
                if (auto vt = ParseValType(fl[k].list[m].atom)) ft.results.push_back(*vt);
              }
            }
          }
          imp.typeIndex = internType(ft);
          uint32_t fidx = static_cast<uint32_t>(mImports.size());
          if (!fname.empty()) mFuncNames[fname] = fidx;
          mImports.push_back(std::move(imp));
        }
      } else if (kw == "memory") {
        mHasMemory = true;
        size_t p = 1;
        if (p < item.list.size() && !item.list[p].isList && !item.list[p].isString &&
            !item.list[p].atom.empty() && item.list[p].atom[0] == '$') {
          ++p;
        }
        while (p < item.list.size() && item.list[p].isList && !item.list[p].list.empty() &&
               item.list[p].list[0].atom == "export" && item.list[p].list.size() >= 2) {
          mExports.push_back({item.list[p].list[1].atom, ExternalKind::Memory, 0});
          ++p;
        }
        int64_t mn = 0, mx = 0;
        if (p < item.list.size() && ParseInt64(item.list[p].atom, mn)) {
          mMemLimits.minPages = static_cast<uint32_t>(mn);
          ++p;
          if (p < item.list.size() && ParseInt64(item.list[p].atom, mx)) {
            mMemLimits.maxPages = static_cast<uint32_t>(mx);
          }
        }
      } else if (kw == "table") {
        mHasTable = true;
        size_t p = 1;
        if (p < item.list.size() && !item.list[p].isList && !item.list[p].isString &&
            !item.list[p].atom.empty() && item.list[p].atom[0] == '$') {
          ++p;
        }
        while (p < item.list.size() && item.list[p].isList && !item.list[p].list.empty() &&
               item.list[p].list[0].atom == "export" && item.list[p].list.size() >= 2) {
          mExports.push_back({item.list[p].list[1].atom, ExternalKind::Table, 0});
          ++p;
        }
        int64_t mn = 0, mx = 0;
        if (p < item.list.size() && ParseInt64(item.list[p].atom, mn)) {
          mTableLimits.minPages = static_cast<uint32_t>(mn);
          ++p;
          if (p < item.list.size() && ParseInt64(item.list[p].atom, mx)) {
            mTableLimits.maxPages = static_cast<uint32_t>(mx);
          }
        }
      } else if (kw == "global") {
        WatGlobalDecl gd;
        size_t p = 1;
        if (p < item.list.size() && !item.list[p].isList && !item.list[p].isString &&
            !item.list[p].atom.empty() && item.list[p].atom[0] == '$') {
          gd.name = item.list[p++].atom;
        }
        while (p < item.list.size() && item.list[p].isList && !item.list[p].list.empty() &&
               item.list[p].list[0].atom == "export" && item.list[p].list.size() >= 2) {
          gd.inlineExports.push_back(item.list[p].list[1].atom);
          ++p;
        }
        if (p < item.list.size()) {
          if (item.list[p].isList && item.list[p].list.size() >= 2 &&
              item.list[p].list[0].atom == "mut") {
            gd.mut = true;
            if (auto vt = ParseValType(item.list[p].list[1].atom)) gd.type = *vt;
          } else if (auto vt = ParseValType(item.list[p].atom)) {
            gd.type = *vt;
          }
          ++p;
        }
        for (; p < item.list.size(); ++p) gd.initExpr.push_back(item.list[p]);
        uint32_t gidx = static_cast<uint32_t>(mGlobals.size());
        if (!gd.name.empty()) mGlobalNames[gd.name] = gidx;
        for (const auto& ex : gd.inlineExports) {
          mExports.push_back({ex, ExternalKind::Global, gidx});
        }
        mGlobals.push_back(std::move(gd));
      } else if (kw == "func") {
        WatFuncDecl fd;
        size_t p = 1;
        if (p < item.list.size() && !item.list[p].isList && !item.list[p].isString &&
            !item.list[p].atom.empty() && item.list[p].atom[0] == '$') {
          fd.name = item.list[p++].atom;
        }
        uint32_t localIdx = 0;
        std::optional<uint32_t> explicitTypeIdx;
        while (p < item.list.size() && item.list[p].isList && !item.list[p].list.empty()) {
          const auto& sub = item.list[p].list;
          const std::string& skw = sub[0].atom;
          if (skw == "export" && sub.size() >= 2) {
            fd.inlineExports.push_back(sub[1].atom);
            ++p;
          } else if (skw == "type" && sub.size() >= 2) {
            uint32_t ti = 0;
            if (resolveIndex(sub[1].atom, mTypeNames, ti)) explicitTypeIdx = ti;
            ++p;
          } else if (skw == "param") {
            if (sub.size() >= 3 && !sub[1].atom.empty() && sub[1].atom[0] == '$') {
              if (auto vt = ParseValType(sub[2].atom)) {
                fd.localNames[sub[1].atom] = localIdx++;
                fd.sig.params.push_back(*vt);
              }
            } else {
              for (size_t m = 1; m < sub.size(); ++m) {
                if (auto vt = ParseValType(sub[m].atom)) {
                  ++localIdx;
                  fd.sig.params.push_back(*vt);
                }
              }
            }
            ++p;
          } else if (skw == "result") {
            for (size_t m = 1; m < sub.size(); ++m) {
              if (auto vt = ParseValType(sub[m].atom)) fd.sig.results.push_back(*vt);
            }
            ++p;
          } else if (skw == "local") {
            if (sub.size() >= 3 && !sub[1].atom.empty() && sub[1].atom[0] == '$') {
              if (auto vt = ParseValType(sub[2].atom)) {
                fd.localNames[sub[1].atom] = localIdx++;
                fd.extraLocals.push_back(*vt);
              }
            } else {
              for (size_t m = 1; m < sub.size(); ++m) {
                if (auto vt = ParseValType(sub[m].atom)) {
                  ++localIdx;
                  fd.extraLocals.push_back(*vt);
                }
              }
            }
            ++p;
          } else {
            break;
          }
        }
        for (; p < item.list.size(); ++p) fd.bodyExprs.push_back(item.list[p]);
        fd.typeIndex = explicitTypeIdx.value_or(internType(fd.sig));
        mFuncs.push_back(std::move(fd));
      } else if (kw == "export" && item.list.size() >= 3 && item.list[1].isString &&
                 item.list[2].isList && item.list[2].list.size() >= 2) {
        mDeferredExports.push_back({item.list[1].atom, item.list[2].list[0].atom,
                                    item.list[2].list[1].atom});
      } else if (kw == "start" && item.list.size() >= 2) {
        mStartName = item.list[1].atom;
      } else if (kw == "elem") {
        WatElemDecl ed;
        size_t p = 1;
        if (p < item.list.size() && item.list[p].isList) {
          if (!item.list[p].list.empty() && item.list[p].list[0].atom == "offset") {
            for (size_t k = 1; k < item.list[p].list.size(); ++k) {
              ed.offsetExpr.push_back(item.list[p].list[k]);
            }
          } else {
            ed.offsetExpr.push_back(item.list[p]);
          }
          ++p;
        }
        if (p < item.list.size() && item.list[p].atom == "func") ++p;
        for (; p < item.list.size(); ++p) ed.funcRefs.push_back(item.list[p].atom);
        mElems.push_back(std::move(ed));
      } else if (kw == "data") {
        WatDataDecl dd;
        size_t p = 1;
        if (p < item.list.size() && !item.list[p].isList && !item.list[p].isString &&
            !item.list[p].atom.empty() && item.list[p].atom[0] == '$') {
          ++p;  // опциональное имя сегмента
        }
        if (p < item.list.size() && item.list[p].isList) {
          dd.passive = false;
          if (!item.list[p].list.empty() && item.list[p].list[0].atom == "offset") {
            for (size_t k = 1; k < item.list[p].list.size(); ++k) {
              dd.offsetExpr.push_back(item.list[p].list[k]);
            }
          } else {
            dd.offsetExpr.push_back(item.list[p]);
          }
          ++p;
        } else {
          dd.passive = true;
        }
        for (; p < item.list.size(); ++p) {
          if (item.list[p].isString) {
            dd.bytes.insert(dd.bytes.end(), item.list[p].strBytes.begin(),
                            item.list[p].strBytes.end());
          }
        }
        mDatas.push_back(std::move(dd));
      }
    }

    // Присваиваем индексы локальным функциям (после импортированных)
    uint32_t importedFuncs = static_cast<uint32_t>(mImports.size());
    for (size_t i = 0; i < mFuncs.size(); ++i) {
      uint32_t fidx = importedFuncs + static_cast<uint32_t>(i);
      if (!mFuncs[i].name.empty()) mFuncNames[mFuncs[i].name] = fidx;
      for (const auto& ex : mFuncs[i].inlineExports) {
        mExports.push_back({ex, ExternalKind::Func, fidx});
      }
    }

    // Разрешаем отложенные (export "name" (func/memory/table/global $id))
    for (const auto& de : mDeferredExports) {
      ExternalKind k = ExternalKind::Func;
      uint32_t idx = 0;
      if (de.kind == "func") {
        k = ExternalKind::Func;
        if (!resolveIndex(de.target, mFuncNames, idx)) {
          res.error = "Unknown exported func: " + de.target;
          return res;
        }
      } else if (de.kind == "global") {
        k = ExternalKind::Global;
        if (!resolveIndex(de.target, mGlobalNames, idx)) {
          res.error = "Unknown exported global: " + de.target;
          return res;
        }
      } else if (de.kind == "memory") {
        k = ExternalKind::Memory;
        idx = 0;
      } else if (de.kind == "table") {
        k = ExternalKind::Table;
        idx = 0;
      }
      mExports.push_back({de.name, k, idx});
    }

    // Сначала компилируем тела функций, чтобы все multi-value blocktype успели
    // интернироваться в mTypes до сериализации Type-секции!
    std::vector<uint8_t> codeSec;
    if (!mFuncs.empty()) {
      WriteU32(codeSec, static_cast<uint32_t>(mFuncs.size()));
      for (const auto& fd : mFuncs) {
        std::vector<uint8_t> body;
        std::vector<std::pair<uint32_t, ValType>> groups;
        for (ValType vt : fd.extraLocals) {
          if (!groups.empty() && groups.back().second == vt) groups.back().first++;
          else groups.emplace_back(1u, vt);
        }
        WriteU32(body, static_cast<uint32_t>(groups.size()));
        for (const auto& [cnt, vt] : groups) {
          WriteU32(body, cnt);
          body.push_back(static_cast<uint8_t>(vt));
        }
        std::vector<std::string> labels;
        if (!emitExprList(fd.bodyExprs, fd.localNames, labels, body, res.error)) return res;
        body.push_back(0x0B);

        WriteU32(codeSec, static_cast<uint32_t>(body.size()));
        codeSec.insert(codeSec.end(), body.begin(), body.end());
      }
    }

    // Формируем бинарный модуль \0asm v1
    std::vector<uint8_t> bin = {0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00};

    // Section 1: Type
    if (!mTypes.empty()) {
      std::vector<uint8_t> sec;
      WriteU32(sec, static_cast<uint32_t>(mTypes.size()));
      for (const auto& ft : mTypes) {
        sec.push_back(0x60);
        WriteU32(sec, static_cast<uint32_t>(ft.params.size()));
        for (auto t : ft.params) sec.push_back(static_cast<uint8_t>(t));
        WriteU32(sec, static_cast<uint32_t>(ft.results.size()));
        for (auto t : ft.results) sec.push_back(static_cast<uint8_t>(t));
      }
      WriteSection(bin, 1, sec);
    }

    // Section 2: Import
    if (!mImports.empty()) {
      std::vector<uint8_t> sec;
      WriteU32(sec, static_cast<uint32_t>(mImports.size()));
      for (const auto& imp : mImports) {
        WriteStr(sec, imp.module);
        WriteStr(sec, imp.name);
        sec.push_back(static_cast<uint8_t>(imp.kind));
        WriteU32(sec, imp.typeIndex);
      }
      WriteSection(bin, 2, sec);
    }

    // Section 3: Function
    if (!mFuncs.empty()) {
      std::vector<uint8_t> sec;
      WriteU32(sec, static_cast<uint32_t>(mFuncs.size()));
      for (const auto& fd : mFuncs) WriteU32(sec, fd.typeIndex);
      WriteSection(bin, 3, sec);
    }

    // Section 4: Table
    if (mHasTable) {
      std::vector<uint8_t> sec;
      WriteU32(sec, 1);
      sec.push_back(0x70);  // funcref
      if (mTableLimits.maxPages) {
        sec.push_back(0x01);
        WriteU32(sec, mTableLimits.minPages);
        WriteU32(sec, *mTableLimits.maxPages);
      } else {
        sec.push_back(0x00);
        WriteU32(sec, mTableLimits.minPages);
      }
      WriteSection(bin, 4, sec);
    }

    // Section 5: Memory
    if (mHasMemory) {
      std::vector<uint8_t> sec;
      WriteU32(sec, 1);
      if (mMemLimits.maxPages) {
        sec.push_back(0x01);
        WriteU32(sec, mMemLimits.minPages);
        WriteU32(sec, *mMemLimits.maxPages);
      } else {
        sec.push_back(0x00);
        WriteU32(sec, mMemLimits.minPages);
      }
      WriteSection(bin, 5, sec);
    }

    // Section 6: Global
    if (!mGlobals.empty()) {
      std::vector<uint8_t> sec;
      WriteU32(sec, static_cast<uint32_t>(mGlobals.size()));
      for (const auto& g : mGlobals) {
        sec.push_back(static_cast<uint8_t>(g.type));
        sec.push_back(g.mut ? 1 : 0);
        std::vector<std::string> noLabels;
        std::unordered_map<std::string, uint32_t> noLocals;
        if (!emitExprList(g.initExpr, noLocals, noLabels, sec, res.error)) return res;
        sec.push_back(0x0B);
      }
      WriteSection(bin, 6, sec);
    }

    // Section 7: Export
    if (!mExports.empty()) {
      std::vector<uint8_t> sec;
      WriteU32(sec, static_cast<uint32_t>(mExports.size()));
      for (const auto& ex : mExports) {
        WriteStr(sec, ex.name);
        sec.push_back(static_cast<uint8_t>(ex.kind));
        WriteU32(sec, ex.index);
      }
      WriteSection(bin, 7, sec);
    }

    // Section 8: Start
    if (!mStartName.empty()) {
      uint32_t sidx = 0;
      if (!resolveIndex(mStartName, mFuncNames, sidx)) {
        res.error = "Unknown start function: " + mStartName;
        return res;
      }
      std::vector<uint8_t> sec;
      WriteU32(sec, sidx);
      WriteSection(bin, 8, sec);
    }

    // Section 9: Element
    if (!mElems.empty()) {
      std::vector<uint8_t> sec;
      WriteU32(sec, static_cast<uint32_t>(mElems.size()));
      for (const auto& el : mElems) {
        WriteU32(sec, 0);
        std::vector<std::string> noLabels;
        std::unordered_map<std::string, uint32_t> noLocals;
        if (!emitExprList(el.offsetExpr, noLocals, noLabels, sec, res.error)) return res;
        sec.push_back(0x0B);
        WriteU32(sec, static_cast<uint32_t>(el.funcRefs.size()));
        for (const auto& fr : el.funcRefs) {
          uint32_t fi = 0;
          if (!resolveIndex(fr, mFuncNames, fi)) {
            res.error = "Unknown elem func: " + fr;
            return res;
          }
          WriteU32(sec, fi);
        }
      }
      WriteSection(bin, 9, sec);
    }

    // Section 12: DataCount (если есть passive data сегменты)
    bool hasPassive = false;
    for (const auto& d : mDatas) if (d.passive) hasPassive = true;
    if (hasPassive) {
      std::vector<uint8_t> sec;
      WriteU32(sec, static_cast<uint32_t>(mDatas.size()));
      WriteSection(bin, 12, sec);
    }

    // Section 10: Code
    if (!codeSec.empty()) {
      WriteSection(bin, 10, codeSec);
    }

    // Section 11: Data
    if (!mDatas.empty()) {
      std::vector<uint8_t> sec;
      WriteU32(sec, static_cast<uint32_t>(mDatas.size()));
      for (const auto& d : mDatas) {
        if (d.passive) {
          WriteU32(sec, 1);  // passive segment flag
        } else {
          WriteU32(sec, 0);  // active memory 0
          std::vector<std::string> noLabels;
          std::unordered_map<std::string, uint32_t> noLocals;
          if (!emitExprList(d.offsetExpr, noLocals, noLabels, sec, res.error)) return res;
          sec.push_back(0x0B);
        }
        WriteU32(sec, static_cast<uint32_t>(d.bytes.size()));
        sec.insert(sec.end(), d.bytes.begin(), d.bytes.end());
      }
      WriteSection(bin, 11, sec);
    }

    res.ok = true;
    res.wasmBytes = std::move(bin);
    return res;
  }

 private:
  struct DeferredExport {
    std::string name;
    std::string kind;
    std::string target;
  };

  uint32_t internType(const FuncType& ft) {
    for (size_t i = 0; i < mTypes.size(); ++i) {
      if (mTypes[i] == ft) return static_cast<uint32_t>(i);
    }
    uint32_t idx = static_cast<uint32_t>(mTypes.size());
    mTypes.push_back(ft);
    return idx;
  }

  static bool resolveIndex(const std::string& tok,
                           const std::unordered_map<std::string, uint32_t>& map,
                           uint32_t& out) {
    if (!tok.empty() && tok[0] == '$') {
      auto it = map.find(tok);
      if (it == map.end()) return false;
      out = it->second;
      return true;
    }
    int64_t v = 0;
    if (!ParseInt64(tok, v) || v < 0) return false;
    out = static_cast<uint32_t>(v);
    return true;
  }

  static bool resolveLabel(const std::string& tok,
                           const std::vector<std::string>& labels,
                           uint32_t& out) {
    if (!tok.empty() && tok[0] == '$') {
      for (size_t i = labels.size(); i-- > 0;) {
        if (labels[i] == tok) {
          out = static_cast<uint32_t>(labels.size() - 1 - i);
          return true;
        }
      }
      return false;
    }
    int64_t v = 0;
    if (!ParseInt64(tok, v) || v < 0) return false;
    out = static_cast<uint32_t>(v);
    return true;
  }

  void emitBlockType(const std::vector<ValType>& results, std::vector<uint8_t>& out) {
    if (results.empty()) {
      out.push_back(0x40);
    } else if (results.size() == 1) {
      out.push_back(static_cast<uint8_t>(results[0]));
    } else {
      FuncType bt;
      bt.results = results;
      uint32_t ti = internType(bt);
      WriteI32(out, static_cast<int32_t>(ti));
    }
  }

  bool emitFoldedExpr(const SExpr& expr,
                      const std::unordered_map<std::string, uint32_t>& localNames,
                      std::vector<std::string>& labels,
                      std::vector<uint8_t>& out, std::string& err) {
    if (!expr.isList || expr.list.empty()) {
      err = "Empty S-expression in instruction stream";
      return false;
    }
    const std::string& op = expr.list[0].atom;

    if (op == "block" || op == "loop") {
      size_t p = 1;
      std::string lbl;
      if (p < expr.list.size() && !expr.list[p].isList && !expr.list[p].atom.empty() &&
          expr.list[p].atom[0] == '$') {
        lbl = expr.list[p++].atom;
      }
      std::vector<ValType> results;
      while (p < expr.list.size() && expr.list[p].isList && !expr.list[p].list.empty() &&
             expr.list[p].list[0].atom == "result") {
        for (size_t k = 1; k < expr.list[p].list.size(); ++k) {
          if (auto vt = ParseValType(expr.list[p].list[k].atom)) results.push_back(*vt);
        }
        ++p;
      }
      out.push_back(op == "block" ? 0x02 : 0x03);
      emitBlockType(results, out);
      labels.push_back(lbl);
      std::vector<SExpr> inner(expr.list.begin() + static_cast<ptrdiff_t>(p), expr.list.end());
      bool ok = emitExprList(inner, localNames, labels, out, err);
      labels.pop_back();
      if (!ok) return false;
      out.push_back(0x0B);
      return true;
    }

    if (op == "if") {
      size_t p = 1;
      std::string lbl;
      if (p < expr.list.size() && !expr.list[p].isList && !expr.list[p].atom.empty() &&
          expr.list[p].atom[0] == '$') {
        lbl = expr.list[p++].atom;
      }
      std::vector<ValType> results;
      while (p < expr.list.size() && expr.list[p].isList && !expr.list[p].list.empty() &&
             expr.list[p].list[0].atom == "result") {
        for (size_t k = 1; k < expr.list[p].list.size(); ++k) {
          if (auto vt = ParseValType(expr.list[p].list[k].atom)) results.push_back(*vt);
        }
        ++p;
      }
      // В folded if: сначала условия (до (then ...)), затем (then ...), опционально (else ...)
      std::vector<SExpr> conds;
      const SExpr* thenNode = nullptr;
      const SExpr* elseNode = nullptr;
      for (; p < expr.list.size(); ++p) {
        if (expr.list[p].isList && !expr.list[p].list.empty() &&
            expr.list[p].list[0].atom == "then") {
          thenNode = &expr.list[p];
        } else if (expr.list[p].isList && !expr.list[p].list.empty() &&
                   expr.list[p].list[0].atom == "else") {
          elseNode = &expr.list[p];
        } else {
          conds.push_back(expr.list[p]);
        }
      }
      if (!emitExprList(conds, localNames, labels, out, err)) return false;
      out.push_back(0x04);
      emitBlockType(results, out);
      labels.push_back(lbl);
      if (thenNode) {
        std::vector<SExpr> tb(thenNode->list.begin() + 1, thenNode->list.end());
        if (!emitExprList(tb, localNames, labels, out, err)) { labels.pop_back(); return false; }
      }
      if (elseNode) {
        out.push_back(0x05);
        std::vector<SExpr> eb(elseNode->list.begin() + 1, elseNode->list.end());
        if (!emitExprList(eb, localNames, labels, out, err)) { labels.pop_back(); return false; }
      }
      labels.pop_back();
      out.push_back(0x0B);
      return true;
    }

    // Обычная folded-инструкция: (op imm... (arg1) (arg2) ...)
    // Сначала собираем непосредственные аргументы-атомы, затем выполняем дочерние S-expr, затем саму инструкцию!
    std::vector<std::string> imms;
    std::vector<SExpr> children;
    for (size_t i = 1; i < expr.list.size(); ++i) {
      if (expr.list[i].isList) children.push_back(expr.list[i]);
      else imms.push_back(expr.list[i].atom);
    }
    for (const auto& ch : children) {
      if (!emitFoldedExpr(ch, localNames, labels, out, err)) return false;
    }
    size_t consumed = 0;
    return emitFlatOp(op, imms, consumed, localNames, labels, out, err);
  }

  bool emitExprList(const std::vector<SExpr>& exprs,
                    const std::unordered_map<std::string, uint32_t>& localNames,
                    std::vector<std::string>& labels,
                    std::vector<uint8_t>& out, std::string& err) {
    for (size_t i = 0; i < exprs.size();) {
      if (exprs[i].isList) {
        if (!emitFoldedExpr(exprs[i], localNames, labels, out, err)) return false;
        ++i;
      } else {
        const std::string& op = exprs[i].atom;
        if (op == "block" || op == "loop" || op == "if") {
          out.push_back(op == "block" ? 0x02 : (op == "loop" ? 0x03 : 0x04));
          ++i;
          std::string lbl;
          if (i < exprs.size() && !exprs[i].isList && !exprs[i].atom.empty() &&
              exprs[i].atom[0] == '$') {
            lbl = exprs[i++].atom;
          }
          std::vector<ValType> results;
          while (i < exprs.size() && exprs[i].isList && !exprs[i].list.empty() &&
                 exprs[i].list[0].atom == "result") {
            for (size_t k = 1; k < exprs[i].list.size(); ++k) {
              if (auto vt = ParseValType(exprs[i].list[k].atom)) results.push_back(*vt);
            }
            ++i;
          }
          emitBlockType(results, out);
          labels.push_back(lbl);
          continue;
        }
        if (op == "else") {
          out.push_back(0x05);
          ++i;
          continue;
        }
        if (op == "end") {
          out.push_back(0x0B);
          if (!labels.empty()) labels.pop_back();
          ++i;
          continue;
        }
        // Собираем последующие не-списочные токены как кандидаты в операнды
        std::vector<std::string> imms;
        size_t j = i + 1;
        while (j < exprs.size() && !exprs[j].isList) {
          imms.push_back(exprs[j].atom);
          ++j;
          if (imms.size() >= 8) break;
        }
        size_t consumed = 0;
        if (!emitFlatOp(op, imms, consumed, localNames, labels, out, err)) return false;
        i += 1 + consumed;
      }
    }
    return true;
  }

  bool emitFlatOp(const std::string& op, const std::vector<std::string>& imms,
                  size_t& consumed,
                  const std::unordered_map<std::string, uint32_t>& localNames,
                  const std::vector<std::string>& labels,
                  std::vector<uint8_t>& out, std::string& err) {
    consumed = 0;

    // Простые 0-операндные инструкции
    static const std::unordered_map<std::string, uint8_t> kSimpleOps = {
        {"unreachable", 0x00}, {"nop", 0x01}, {"return", 0x0F},
        {"drop", 0x1A}, {"select", 0x1B},
        {"i32.eqz", 0x45}, {"i32.eq", 0x46}, {"i32.ne", 0x47}, {"i32.lt_s", 0x48},
        {"i32.lt_u", 0x49}, {"i32.gt_s", 0x4A}, {"i32.gt_u", 0x4B}, {"i32.le_s", 0x4C},
        {"i32.le_u", 0x4D}, {"i32.ge_s", 0x4E}, {"i32.ge_u", 0x4F},
        {"i64.eqz", 0x50}, {"i64.eq", 0x51}, {"i64.ne", 0x52}, {"i64.lt_s", 0x53},
        {"i64.lt_u", 0x54}, {"i64.gt_s", 0x55}, {"i64.gt_u", 0x56}, {"i64.le_s", 0x57},
        {"i64.le_u", 0x58}, {"i64.ge_s", 0x59}, {"i64.ge_u", 0x5A},
        {"f64.eq", 0x61}, {"f64.ne", 0x62}, {"f64.lt", 0x63}, {"f64.gt", 0x64},
        {"f64.le", 0x65}, {"f64.ge", 0x66},
        {"i32.clz", 0x67}, {"i32.ctz", 0x68}, {"i32.popcnt", 0x69},
        {"i32.add", 0x6A}, {"i32.sub", 0x6B}, {"i32.mul", 0x6C}, {"i32.div_s", 0x6D},
        {"i32.div_u", 0x6E}, {"i32.rem_s", 0x6F}, {"i32.rem_u", 0x70}, {"i32.and", 0x71},
        {"i32.or", 0x72}, {"i32.xor", 0x73}, {"i32.shl", 0x74}, {"i32.shr_s", 0x75},
        {"i32.shr_u", 0x76}, {"i32.rotl", 0x77}, {"i32.rotr", 0x78},
        {"i64.add", 0x7C}, {"i64.sub", 0x7D}, {"i64.mul", 0x7E}, {"i64.div_s", 0x7F},
        {"i64.div_u", 0x80}, {"i64.rem_s", 0x81}, {"i64.rem_u", 0x82}, {"i64.and", 0x83},
        {"i64.or", 0x84}, {"i64.xor", 0x85}, {"i64.shl", 0x86}, {"i64.shr_s", 0x87},
        {"i64.shr_u", 0x88}, {"i64.rotl", 0x89}, {"i64.rotr", 0x8A},
        {"f32.add", 0x92}, {"f32.sub", 0x93}, {"f32.mul", 0x94}, {"f32.div", 0x95},
        {"f64.abs", 0x99}, {"f64.neg", 0x9A}, {"f64.ceil", 0x9B}, {"f64.floor", 0x9C},
        {"f64.trunc", 0x9D}, {"f64.sqrt", 0x9F}, {"f64.add", 0xA0}, {"f64.sub", 0xA1},
        {"f64.mul", 0xA2}, {"f64.div", 0xA3}, {"f64.min", 0xA4}, {"f64.max", 0xA5},
        {"i32.wrap_i64", 0xA7}, {"i32.trunc_f64_s", 0xAA},
        {"i64.extend_i32_s", 0xAC}, {"i64.extend_i32_u", 0xAD},
        {"f32.demote_f64", 0xB6}, {"f64.convert_i32_s", 0xB7},
        {"f64.convert_i32_u", 0xB8}, {"f64.convert_i64_s", 0xB9},
        {"f64.promote_f32", 0xBB},
        // Sign-extension ops (0xC0..0xC4)
        {"i32.extend8_s", 0xC0}, {"i32.extend16_s", 0xC1},
        {"i64.extend8_s", 0xC2}, {"i64.extend16_s", 0xC3}, {"i64.extend32_s", 0xC4},
        // Reference types
        {"ref.is_null", 0xD1},
    };
    if (auto it = kSimpleOps.find(op); it != kSimpleOps.end()) {
      out.push_back(it->second);
      return true;
    }

    // 0xFC Saturating truncation (0..7)
    static const std::unordered_map<std::string, uint32_t> kSatTruncOps = {
        {"i32.trunc_sat_f32_s", 0}, {"i32.trunc_sat_f32_u", 1},
        {"i32.trunc_sat_f64_s", 2}, {"i32.trunc_sat_f64_u", 3},
        {"i64.trunc_sat_f32_s", 4}, {"i64.trunc_sat_f32_u", 5},
        {"i64.trunc_sat_f64_s", 6}, {"i64.trunc_sat_f64_u", 7},
    };
    if (auto it = kSatTruncOps.find(op); it != kSatTruncOps.end()) {
      out.push_back(0xFC);
      WriteU32(out, it->second);
      return true;
    }

    // Bulk memory & table ops (0xFC)
    if (op == "memory.copy") {
      out.push_back(0xFC); WriteU32(out, 10); out.push_back(0x00); out.push_back(0x00);
      return true;
    }
    if (op == "memory.fill") {
      out.push_back(0xFC); WriteU32(out, 11); out.push_back(0x00);
      return true;
    }
    if (op == "memory.init") {
      if (imms.empty()) { err = "memory.init requires segment index"; return false; }
      int64_t seg = 0;
      if (!ParseInt64(imms[0], seg) || seg < 0) { err = "Bad memory.init index"; return false; }
      consumed = 1;
      out.push_back(0xFC); WriteU32(out, 8); WriteU32(out, static_cast<uint32_t>(seg)); out.push_back(0x00);
      return true;
    }
    if (op == "data.drop") {
      if (imms.empty()) { err = "data.drop requires segment index"; return false; }
      int64_t seg = 0;
      if (!ParseInt64(imms[0], seg) || seg < 0) { err = "Bad data.drop index"; return false; }
      consumed = 1;
      out.push_back(0xFC); WriteU32(out, 9); WriteU32(out, static_cast<uint32_t>(seg));
      return true;
    }
    if (op == "table.grow" || op == "table.size" || op == "table.fill") {
      uint32_t sub = (op == "table.grow") ? 15 : (op == "table.size" ? 16 : 17);
      uint32_t tidx = 0;
      if (!imms.empty()) {
        int64_t v = 0;
        if (ParseInt64(imms[0], v) && v >= 0) { tidx = static_cast<uint32_t>(v); consumed = 1; }
      }
      out.push_back(0xFC); WriteU32(out, sub); WriteU32(out, tidx);
      return true;
    }
    if (op == "table.get" || op == "table.set") {
      uint32_t tidx = 0;
      if (!imms.empty()) {
        int64_t v = 0;
        if (ParseInt64(imms[0], v) && v >= 0) { tidx = static_cast<uint32_t>(v); consumed = 1; }
      }
      out.push_back(op == "table.get" ? 0x25 : 0x26);
      WriteU32(out, tidx);
      return true;
    }
    if (op == "ref.null") {
      out.push_back(0xD0);
      out.push_back(0x70);  // funcref
      if (!imms.empty() && (imms[0] == "func" || imms[0] == "funcref")) consumed = 1;
      return true;
    }
    if (op == "ref.func") {
      if (imms.empty()) { err = "ref.func requires function index"; return false; }
      uint32_t fi = 0;
      if (!resolveIndex(imms[0], mFuncNames, fi)) { err = "Unknown ref.func: " + imms[0]; return false; }
      consumed = 1;
      out.push_back(0xD2);
      WriteU32(out, fi);
      return true;
    }

    // Константы
    if (op == "i32.const") {
      if (imms.empty()) { err = "i32.const missing operand"; return false; }
      int64_t v = 0;
      if (!ParseInt64(imms[0], v)) { err = "Bad i32.const: " + imms[0]; return false; }
      consumed = 1;
      out.push_back(0x41);
      WriteI32(out, static_cast<int32_t>(v));
      return true;
    }
    if (op == "i64.const") {
      if (imms.empty()) { err = "i64.const missing operand"; return false; }
      int64_t v = 0;
      if (!ParseInt64(imms[0], v)) { err = "Bad i64.const: " + imms[0]; return false; }
      consumed = 1;
      out.push_back(0x42);
      WriteI64(out, v);
      return true;
    }
    if (op == "f32.const") {
      if (imms.empty()) { err = "f32.const missing operand"; return false; }
      double v = 0;
      if (!ParseDouble(imms[0], v)) { err = "Bad f32.const: " + imms[0]; return false; }
      consumed = 1;
      out.push_back(0x43);
      WriteF32(out, static_cast<float>(v));
      return true;
    }
    if (op == "f64.const") {
      if (imms.empty()) { err = "f64.const missing operand"; return false; }
      double v = 0;
      if (!ParseDouble(imms[0], v)) { err = "Bad f64.const: " + imms[0]; return false; }
      consumed = 1;
      out.push_back(0x44);
      WriteF64(out, v);
      return true;
    }

    // Переменные и вызовы
    if (op == "local.get" || op == "local.set" || op == "local.tee") {
      if (imms.empty()) { err = op + " missing local index"; return false; }
      uint32_t idx = 0;
      if (!resolveIndex(imms[0], localNames, idx)) { err = "Unknown local: " + imms[0]; return false; }
      consumed = 1;
      out.push_back(op == "local.get" ? 0x20 : (op == "local.set" ? 0x21 : 0x22));
      WriteU32(out, idx);
      return true;
    }
    if (op == "global.get" || op == "global.set") {
      if (imms.empty()) { err = op + " missing global index"; return false; }
      uint32_t idx = 0;
      if (!resolveIndex(imms[0], mGlobalNames, idx)) { err = "Unknown global: " + imms[0]; return false; }
      consumed = 1;
      out.push_back(op == "global.get" ? 0x23 : 0x24);
      WriteU32(out, idx);
      return true;
    }
    if (op == "call") {
      if (imms.empty()) { err = "call missing func index"; return false; }
      uint32_t idx = 0;
      if (!resolveIndex(imms[0], mFuncNames, idx)) { err = "Unknown func: " + imms[0]; return false; }
      consumed = 1;
      out.push_back(0x10);
      WriteU32(out, idx);
      return true;
    }
    if (op == "br" || op == "br_if") {
      if (imms.empty()) { err = op + " missing label"; return false; }
      uint32_t depth = 0;
      if (!resolveLabel(imms[0], labels, depth)) { err = "Unknown label: " + imms[0]; return false; }
      consumed = 1;
      out.push_back(op == "br" ? 0x0C : 0x0D);
      WriteU32(out, depth);
      return true;
    }
    if (op == "memory.size" || op == "memory.grow") {
      out.push_back(op == "memory.size" ? 0x3F : 0x40);
      out.push_back(0x00);
      return true;
    }

    // Load / Store с опциональными offset=N align=M
    static const std::unordered_map<std::string, uint8_t> kMemOps = {
        {"i32.load", 0x28}, {"i64.load", 0x29}, {"f32.load", 0x2A}, {"f64.load", 0x2B},
        {"i32.load8_s", 0x2C}, {"i32.load8_u", 0x2D}, {"i32.load16_s", 0x2E}, {"i32.load16_u", 0x2F},
        {"i32.store", 0x36}, {"i64.store", 0x37}, {"f32.store", 0x38}, {"f64.store", 0x39},
        {"i32.store8", 0x3A}, {"i32.store16", 0x3B},
    };
    if (auto it = kMemOps.find(op); it != kMemOps.end()) {
      uint32_t align = 0;
      uint32_t offset = 0;
      while (consumed < imms.size()) {
        if (imms[consumed].rfind("offset=", 0) == 0) {
          int64_t v = 0;
          if (ParseInt64(imms[consumed].substr(7), v) && v >= 0) offset = static_cast<uint32_t>(v);
          ++consumed;
        } else if (imms[consumed].rfind("align=", 0) == 0) {
          int64_t v = 0;
          if (ParseInt64(imms[consumed].substr(6), v) && v > 0) {
            uint32_t a = static_cast<uint32_t>(v);
            while ((1u << align) < a && align < 8) ++align;
          }
          ++consumed;
        } else {
          break;
        }
      }
      out.push_back(it->second);
      WriteU32(out, align);
      WriteU32(out, offset);
      return true;
    }

    err = "Unsupported WAT instruction: " + op;
    return false;
  }

  std::vector<FuncType> mTypes;
  std::unordered_map<std::string, uint32_t> mTypeNames;
  std::vector<ImportDesc> mImports;
  std::vector<WatFuncDecl> mFuncs;
  std::unordered_map<std::string, uint32_t> mFuncNames;
  bool mHasMemory{false};
  MemoryLimits mMemLimits{};
  bool mHasTable{false};
  MemoryLimits mTableLimits{};
  std::vector<WatGlobalDecl> mGlobals;
  std::unordered_map<std::string, uint32_t> mGlobalNames;
  std::vector<ExportDesc> mExports;
  std::vector<DeferredExport> mDeferredExports;
  std::string mStartName;
  std::vector<WatElemDecl> mElems;
  std::vector<WatDataDecl> mDatas;
};

}  // namespace

WatResult AssembleWat(std::string_view watSource) {
  WatResult res;
  WatParser parser(watSource);
  std::vector<SExpr> forms;
  if (!parser.parseAll(forms, res.error) || forms.empty()) {
    if (res.error.empty()) res.error = "Empty WAT input";
    return res;
  }
  WatAssembler assembler;
  return assembler.assemble(forms[0]);
}

}  // namespace wasm
