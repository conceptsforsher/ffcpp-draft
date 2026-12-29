/* MPL 2.0 - js/frontend
 *
 * Фронтенд JavaScript (аналог js/src/frontend/TokenStream.cpp, Parser.cpp,
 * BytecodeEmitter.cpp из SpiderMonkey):
 *   - лексер ES2023 (числа, строки, template literals `${...}`, RegExp, все операторы)
 *   - рекурсивно-нисходящий AST-парсер (выражения, деструктуризация, классы,
 *     стрелочные функции, async/await, try/catch/finally, switch, for..in/for..of)
 *   - генератор байткода BytecodeChunk и дизассемблер
 */
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "js/value.hpp"

namespace js {

//-----------------------------------------------------------------------------
// Набор инструкций стековой виртуальной машины (аналог JSOp)
//-----------------------------------------------------------------------------

enum class OpCode : uint8_t {
  Nop = 0,
  Pop,
  Dup,
  Swap,

  // Константы
  PushConst,
  PushUndefined,
  PushNull,
  PushTrue,
  PushFalse,
  PushThis,

  // Переменные и лексические области видимости
  PushScope,
  PopScope,
  DeclareVar,    // operand = constIdx (имя), flags: 0=let, 1=const, 2=var
  GetVar,        // operand = constIdx (имя)
  SetVar,        // operand = constIdx (имя); оставляет значение на стеке
  TypeOfVar,     // operand = constIdx (имя); не кидает ReferenceError

  // Свойства и объекты
  NewObject,
  NewArray,      // operand = count
  ArrayPush,
  ArraySpread,
  ObjectSpread,
  GetProp,       // operand = constIdx (ключ)
  GetPropOpt,    // optional chaining ?.prop
  SetProp,       // operand = constIdx (ключ); стек: obj, val -> val
  GetElem,       // стек: obj, key -> val
  GetElemOpt,    // optional chaining ?.[key]
  SetElem,       // стек: obj, key, val -> val
  DeleteProp,    // operand = constIdx
  DeleteElem,    // стек: obj, key -> bool
  DefineMethod,  // operand = constIdx; стек: obj, fn -> obj
  DefineGetter,  // operand = constIdx; стек: obj, fn -> obj
  DefineSetter,  // operand = constIdx; стек: obj, fn -> obj
  CreateClosure, // operand = funcIdx (индекс дочернего FunctionProto)
  CreateClass,   // operand = constIdx (имя), flags: hasSuper; стек: [super,] ctor -> ctor
  NewRegExp,     // operand = constIdx ("pattern\0flags")

  // Арифметика, логика, битовые операции, сравнения
  Add,
  Sub,
  Mul,
  Div,
  Mod,
  Pow,
  Neg,
  Pos,
  BitNot,
  Not,
  TypeOf,
  Void,
  BitAnd,
  BitOr,
  BitXor,
  Shl,
  Shr,
  UShr,
  Eq,
  Neq,
  StrictEq,
  StrictNeq,
  Lt,
  Lte,
  Gt,
  Gte,
  In,
  InstanceOf,

  // Управление потоком
  Jump,            // operand = target ip
  JumpIfFalse,     // снимает вершину
  JumpIfTrue,      // снимает вершину
  JumpIfFalseKeep, // НЕ снимает (для &&)
  JumpIfTrueKeep,  // НЕ снимает (для ||)
  JumpIfNotNullishKeep, // НЕ снимает (для ??)
  JumpIfNullish,   // НЕ снимает (для ?. call)

  // Вызовы и возврат
  Call,            // operand = argc; стек: fn, arg0..argN-1 -> ret
  CallMethod,      // operand = argc; стек: thisVal, fn, arg0..argN-1 -> ret
  CallSpread,      // стек: thisVal, fn, argsArray -> ret
  Construct,       // operand = argc; стек: ctor, arg0..argN-1 -> obj
  ConstructSpread, // стек: ctor, argsArray -> obj
  Return,
  Await,
  Yield,           // приостанавливает генератор, отдавая вершину стека
  YieldStar,       // делегирование yield* вложенному итератору/генератору

  // Исключения
  PushTry,         // operand = catchIp
  PopTry,
  Throw,

  // Итерация (for..in / for..of)
  GetKeysArray,    // стек: obj -> keysArray (for..in)
  ToArrayIter,     // стек: iterable -> array (for..of)
};

struct Instruction {
  OpCode op{OpCode::Nop};
  int32_t operand{0};
  uint8_t flags{0};
  uint32_t line{1};
};

struct FunctionProto {
  std::string name;
  std::vector<std::string> params;
  std::string restParam;
  bool isArrow{false};
  bool isAsync{false};
  bool isGenerator{false};
  std::shared_ptr<BytecodeChunk> chunk;
};

struct BytecodeChunk {
  std::vector<Instruction> code;
  std::vector<Value> constants;
  std::vector<FunctionProto> functions;
  std::vector<std::string> hoistedVars;
  std::vector<std::pair<std::string, int32_t>> hoistedFuncs;

  int32_t addConst(Value v);
  int32_t addString(const std::string& s);
  int32_t emit(OpCode op, int32_t operand = 0, uint8_t flags = 0, uint32_t line = 1);
  void patchJump(int32_t instrIdx, int32_t targetIp);
};

// Результат компиляции исходного кода JS -> BytecodeChunk.
struct CompileResult {
  bool ok{false};
  std::shared_ptr<BytecodeChunk> chunk;
  std::string errorMessage;
  uint32_t errorLine{0};
};

CompileResult CompileScript(std::string_view source);
std::string Disassemble(const BytecodeChunk& chunk);

}  // namespace js
