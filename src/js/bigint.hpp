/* MPL 2.0 - js/bigint
 *
 * Реализация типа BigInt произвольной точности (ES2020 §6.1.6.2,
 * архитектурный аналог js/src/vm/BigIntType.{h,cpp} в SpiderMonkey):
 *   - Знаково-величинное представление (bool negative + вектор 32-битных слов base 2^32)
 *   - Полная арифметика: +, -, *, /, %, ** (возведение в степень), унарный -
 *   - Побитовые операции в дополнительном коде (two's complement): &, |, ^, ~, <<, >>
 *   - Сравнения BigInt <-> BigInt и точное сравнение BigInt <-> IEEE 754 double
 *   - Парсинг строк (decimal, 0x, 0o, 0b) и форматирование toString(radix 2..36)
 *   - BigInt.asIntN / BigInt.asUintN и преобразования int64/uint64 для BigInt64Array
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace js {

class BigInt {
 public:
  BigInt() = default;
  explicit BigInt(int64_t v);
  static BigInt fromUint64(uint64_t v);
  static std::optional<BigInt> fromDoubleExact(double d);
  static std::optional<BigInt> parse(std::string_view input,
                                     bool allowSeparators = false);

  bool isZero() const noexcept { return mLimbs.empty(); }
  bool isNegative() const noexcept { return mNeg && !mLimbs.empty(); }
  size_t bitLength() const noexcept;

  // Преобразования
  std::string toString(int radix = 10) const;
  double toDouble() const noexcept;
  int64_t toInt64Wrap() const noexcept;
  uint64_t toUint64Wrap() const noexcept;

  // Сравнение (-1, 0, +1)
  static int compare(const BigInt& a, const BigInt& b) noexcept;
  static int compareMagnitude(const BigInt& a, const BigInt& b) noexcept;
  // Точное сравнение BigInt с конечным double (NaN не допускается).
  int compareToDouble(double d) const noexcept;

  bool operator==(const BigInt& o) const noexcept { return compare(*this, o) == 0; }
  bool operator!=(const BigInt& o) const noexcept { return compare(*this, o) != 0; }
  bool operator<(const BigInt& o) const noexcept { return compare(*this, o) < 0; }
  bool operator<=(const BigInt& o) const noexcept { return compare(*this, o) <= 0; }
  bool operator>(const BigInt& o) const noexcept { return compare(*this, o) > 0; }
  bool operator>=(const BigInt& o) const noexcept { return compare(*this, o) >= 0; }

  // Арифметика произвольной точности
  BigInt negate() const;
  BigInt abs() const;
  static BigInt add(const BigInt& a, const BigInt& b);
  static BigInt sub(const BigInt& a, const BigInt& b);
  static BigInt mul(const BigInt& a, const BigInt& b);
  // Возвращает {quotient, remainder} с округлением к нулю (ES2020); nullopt при b == 0.
  static std::optional<std::pair<BigInt, BigInt>> divMod(const BigInt& a,
                                                         const BigInt& b);
  // Возведение в степень (nullopt если exp < 0 или превышен безопасный лимит бит).
  static std::optional<BigInt> pow(const BigInt& base, const BigInt& exp,
                                   size_t maxResultBits = 65536);

  // Побитовые операции в дополнительном коде (ES2020 §6.1.6.2)
  BigInt bitNot() const;
  static BigInt bitAnd(const BigInt& a, const BigInt& b);
  static BigInt bitOr(const BigInt& a, const BigInt& b);
  static BigInt bitXor(const BigInt& a, const BigInt& b);
  // Сдвиги (nullopt при переполнении лимита бит).
  static std::optional<BigInt> shiftLeft(const BigInt& a, const BigInt& shift,
                                         size_t maxResultBits = 65536);
  static std::optional<BigInt> shiftRight(const BigInt& a, const BigInt& shift,
                                          size_t maxResultBits = 65536);

  // BigInt.asIntN / BigInt.asUintN (ES2020 §21.2.2.1–2)
  static BigInt asUintN(uint64_t bits, const BigInt& x);
  static BigInt asIntN(uint64_t bits, const BigInt& x);

 private:
  void normalize() noexcept;
  static BigInt addMag(const BigInt& a, const BigInt& b);
  static BigInt subMag(const BigInt& a, const BigInt& b);  // |a| >= |b|
  static BigInt shiftLeftBits(const BigInt& a, uint64_t bits);
  static BigInt shiftRightMagBits(const BigInt& a, uint64_t bits);
  // Представление в дополнительном коде (little-endian слова длины nLimbs).
  std::vector<uint32_t> toTwosComplement(size_t nLimbs) const;
  static BigInt fromTwosComplement(const std::vector<uint32_t>& words,
                                   bool signBit);

  bool mNeg{false};
  std::vector<uint32_t> mLimbs;  // little-endian base 2^32, без ведущих нулей
};

}  // namespace js
