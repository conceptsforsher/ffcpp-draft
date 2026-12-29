/* MPL 2.0 - js/bigint
 *
 * Полная реализация типа BigInt произвольной точности (ES2020).
 */
#include "js/bigint.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>

namespace js {

namespace {

int DigitValue(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'z') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'Z') return 10 + (c - 'A');
  return -1;
}

}  // namespace

BigInt::BigInt(int64_t v) {
  if (v == 0) return;
  uint64_t mag = 0;
  if (v < 0) {
    mNeg = true;
    // Избегаем переполнения INT64_MIN (UBSan-safe)
    mag = static_cast<uint64_t>(-(v + 1)) + 1ULL;
  } else {
    mag = static_cast<uint64_t>(v);
  }
  while (mag != 0) {
    mLimbs.push_back(static_cast<uint32_t>(mag & 0xFFFFFFFFULL));
    mag >>= 32;
  }
}

BigInt BigInt::fromUint64(uint64_t v) {
  BigInt r;
  while (v != 0) {
    r.mLimbs.push_back(static_cast<uint32_t>(v & 0xFFFFFFFFULL));
    v >>= 32;
  }
  return r;
}

std::optional<BigInt> BigInt::fromDoubleExact(double d) {
  if (!std::isfinite(d) || std::floor(d) != d) return std::nullopt;
  if (d == 0.0) return BigInt{};
  bool neg = (d < 0.0);
  double mag = std::fabs(d);

  int exp = 0;
  double frac = std::frexp(mag, &exp);  // mag = frac * 2^exp, 0.5 <= frac < 1
  // Точная 53-битная мантисса IEEE 754 double
  uint64_t mantissa = static_cast<uint64_t>(std::ldexp(frac, 53));
  int shift = exp - 53;
  BigInt res = fromUint64(mantissa);
  if (shift > 0) {
    if (shift > 2048) return std::nullopt;
    res = shiftLeftBits(res, static_cast<uint64_t>(shift));
  } else if (shift < 0) {
    res = shiftRightMagBits(res, static_cast<uint64_t>(-shift));
  }
  res.mNeg = neg && !res.isZero();
  return res;
}

std::optional<BigInt> BigInt::parse(std::string_view input,
                                    bool allowSeparators) {
  size_t a = 0;
  while (a < input.size() && std::isspace(static_cast<unsigned char>(input[a]))) ++a;
  size_t b = input.size();
  while (b > a && std::isspace(static_cast<unsigned char>(input[b - 1]))) --b;
  std::string_view s = input.substr(a, b - a);
  if (s.empty()) return BigInt{};

  bool neg = false;
  bool hasSign = false;
  if (s[0] == '+' || s[0] == '-') {
    neg = (s[0] == '-');
    hasSign = true;
    s.remove_prefix(1);
  }
  if (s.empty()) return std::nullopt;

  int base = 10;
  if (s.size() >= 2 && s[0] == '0' &&
      (s[1] == 'x' || s[1] == 'X' || s[1] == 'o' || s[1] == 'O' ||
       s[1] == 'b' || s[1] == 'B')) {
    if (hasSign && !allowSeparators) {
      // В ES2020 BigInt("0xff") разрешено, но BigInt("-0xff") запрещено;
      // при знаке всё же отклоним для строгого соответствия StringToBigInt.
      return std::nullopt;
    }
    if (s[1] == 'x' || s[1] == 'X') base = 16;
    else if (s[1] == 'o' || s[1] == 'O') base = 8;
    else base = 2;
    s.remove_prefix(2);
    if (s.empty()) return std::nullopt;
  }

  BigInt acc;
  bool sawDigit = false;
  for (char c : s) {
    if (c == '_') {
      if (!allowSeparators) return std::nullopt;
      continue;
    }
    int dv = DigitValue(c);
    if (dv < 0 || dv >= base) return std::nullopt;
    sawDigit = true;
    // acc = acc * base + dv
    uint64_t carry = static_cast<uint64_t>(dv);
    for (uint32_t& limb : acc.mLimbs) {
      uint64_t prod = static_cast<uint64_t>(limb) * static_cast<uint64_t>(base) + carry;
      limb = static_cast<uint32_t>(prod & 0xFFFFFFFFULL);
      carry = prod >> 32;
    }
    if (carry != 0) {
      acc.mLimbs.push_back(static_cast<uint32_t>(carry));
    }
  }
  if (!sawDigit) return std::nullopt;
  acc.mNeg = neg;
  acc.normalize();
  return acc;
}

void BigInt::normalize() noexcept {
  while (!mLimbs.empty() && mLimbs.back() == 0) {
    mLimbs.pop_back();
  }
  if (mLimbs.empty()) mNeg = false;
}

size_t BigInt::bitLength() const noexcept {
  if (mLimbs.empty()) return 0;
  uint32_t top = mLimbs.back();
  size_t topBits = 0;
  while (top != 0) {
    ++topBits;
    top >>= 1;
  }
  return (mLimbs.size() - 1) * 32 + topBits;
}

std::string BigInt::toString(int radix) const {
  if (radix < 2 || radix > 36) radix = 10;
  if (isZero()) return "0";

  static constexpr const char* kDigits = "0123456789abcdefghijklmnopqrstuvwxyz";
  std::vector<uint32_t> tmp = mLimbs;
  std::string digits;
  const uint64_t r = static_cast<uint64_t>(radix);
  while (!tmp.empty()) {
    uint64_t rem = 0;
    for (size_t i = tmp.size(); i-- > 0;) {
      uint64_t cur = (rem << 32) | static_cast<uint64_t>(tmp[i]);
      tmp[i] = static_cast<uint32_t>(cur / r);
      rem = cur % r;
    }
    digits.push_back(kDigits[rem]);
    while (!tmp.empty() && tmp.back() == 0) tmp.pop_back();
  }
  if (mNeg) digits.push_back('-');
  std::reverse(digits.begin(), digits.end());
  return digits;
}

double BigInt::toDouble() const noexcept {
  if (isZero()) return 0.0;
  double acc = 0.0;
  for (size_t i = mLimbs.size(); i-- > 0;) {
    acc = std::ldexp(acc, 32) + static_cast<double>(mLimbs[i]);
  }
  return mNeg ? -acc : acc;
}

uint64_t BigInt::toUint64Wrap() const noexcept {
  if (isZero()) return 0;
  uint64_t mag = static_cast<uint64_t>(mLimbs[0]);
  if (mLimbs.size() > 1) {
    mag |= (static_cast<uint64_t>(mLimbs[1]) << 32);
  }
  return mNeg ? (0ULL - mag) : mag;
}

int64_t BigInt::toInt64Wrap() const noexcept {
  uint64_t u = toUint64Wrap();
  return static_cast<int64_t>(u);
}

int BigInt::compareMagnitude(const BigInt& a, const BigInt& b) noexcept {
  if (a.mLimbs.size() != b.mLimbs.size()) {
    return a.mLimbs.size() < b.mLimbs.size() ? -1 : 1;
  }
  for (size_t i = a.mLimbs.size(); i-- > 0;) {
    if (a.mLimbs[i] != b.mLimbs[i]) {
      return a.mLimbs[i] < b.mLimbs[i] ? -1 : 1;
    }
  }
  return 0;
}

int BigInt::compare(const BigInt& a, const BigInt& b) noexcept {
  if (a.isZero() && b.isZero()) return 0;
  if (a.mNeg != b.mNeg) return a.mNeg ? -1 : 1;
  int cm = compareMagnitude(a, b);
  return a.mNeg ? -cm : cm;
}

int BigInt::compareToDouble(double d) const noexcept {
  if (std::isinf(d)) return d > 0.0 ? -1 : 1;
  if (d == 0.0) {
    if (isZero()) return 0;
    return mNeg ? -1 : 1;
  }
  bool dNeg = (d < 0.0);
  if (isZero()) return dNeg ? 1 : -1;
  if (mNeg != dNeg) return mNeg ? -1 : 1;

  double fl = std::floor(d);
  bool hasFrac = (fl != d);
  auto exactFloor = fromDoubleExact(fl);
  if (!exactFloor.has_value()) {
    // d за пределами разумного диапазона — сравниваем по экспоненте
    double myD = toDouble();
    if (myD < d) return -1;
    if (myD > d) return 1;
    return 0;
  }
  int cmp = compare(*this, *exactFloor);
  if (cmp != 0) return cmp;
  // *this == floor(d): если у d есть дробная часть, то floor(d) < d -> *this < d
  return hasFrac ? -1 : 0;
}

BigInt BigInt::negate() const {
  BigInt r = *this;
  if (!r.isZero()) r.mNeg = !r.mNeg;
  return r;
}

BigInt BigInt::abs() const {
  BigInt r = *this;
  r.mNeg = false;
  return r;
}

BigInt BigInt::addMag(const BigInt& a, const BigInt& b) {
  BigInt r;
  size_t n = std::max(a.mLimbs.size(), b.mLimbs.size());
  r.mLimbs.resize(n);
  uint64_t carry = 0;
  for (size_t i = 0; i < n; ++i) {
    uint64_t av = (i < a.mLimbs.size()) ? a.mLimbs[i] : 0ULL;
    uint64_t bv = (i < b.mLimbs.size()) ? b.mLimbs[i] : 0ULL;
    uint64_t sum = av + bv + carry;
    r.mLimbs[i] = static_cast<uint32_t>(sum & 0xFFFFFFFFULL);
    carry = sum >> 32;
  }
  if (carry != 0) r.mLimbs.push_back(static_cast<uint32_t>(carry));
  r.normalize();
  return r;
}

BigInt BigInt::subMag(const BigInt& a, const BigInt& b) {
  BigInt r;
  r.mLimbs.resize(a.mLimbs.size());
  uint64_t borrow = 0;
  for (size_t i = 0; i < a.mLimbs.size(); ++i) {
    uint64_t av = a.mLimbs[i];
    uint64_t bv = ((i < b.mLimbs.size()) ? static_cast<uint64_t>(b.mLimbs[i]) : 0ULL) + borrow;
    if (av >= bv) {
      r.mLimbs[i] = static_cast<uint32_t>(av - bv);
      borrow = 0;
    } else {
      r.mLimbs[i] = static_cast<uint32_t>((1ULL << 32) + av - bv);
      borrow = 1;
    }
  }
  r.normalize();
  return r;
}

BigInt BigInt::add(const BigInt& a, const BigInt& b) {
  if (a.mNeg == b.mNeg) {
    BigInt r = addMag(a, b);
    r.mNeg = a.mNeg;
    r.normalize();
    return r;
  }
  int cm = compareMagnitude(a, b);
  if (cm == 0) return BigInt{};
  if (cm > 0) {
    BigInt r = subMag(a, b);
    r.mNeg = a.mNeg;
    r.normalize();
    return r;
  }
  BigInt r = subMag(b, a);
  r.mNeg = b.mNeg;
  r.normalize();
  return r;
}

BigInt BigInt::sub(const BigInt& a, const BigInt& b) {
  return add(a, b.negate());
}

BigInt BigInt::mul(const BigInt& a, const BigInt& b) {
  if (a.isZero() || b.isZero()) return BigInt{};
  BigInt r;
  r.mLimbs.assign(a.mLimbs.size() + b.mLimbs.size(), 0);
  for (size_t i = 0; i < a.mLimbs.size(); ++i) {
    uint64_t carry = 0;
    uint64_t av = a.mLimbs[i];
    for (size_t j = 0; j < b.mLimbs.size(); ++j) {
      uint64_t cur = static_cast<uint64_t>(r.mLimbs[i + j]) +
                     av * static_cast<uint64_t>(b.mLimbs[j]) + carry;
      r.mLimbs[i + j] = static_cast<uint32_t>(cur & 0xFFFFFFFFULL);
      carry = cur >> 32;
    }
    size_t k = i + b.mLimbs.size();
    while (carry != 0) {
      uint64_t cur = static_cast<uint64_t>(r.mLimbs[k]) + carry;
      r.mLimbs[k] = static_cast<uint32_t>(cur & 0xFFFFFFFFULL);
      carry = cur >> 32;
      ++k;
    }
  }
  r.mNeg = (a.mNeg != b.mNeg);
  r.normalize();
  return r;
}

BigInt BigInt::shiftLeftBits(const BigInt& a, uint64_t bits) {
  if (a.isZero() || bits == 0) return a;
  size_t wordShift = static_cast<size_t>(bits / 32);
  uint32_t bitShift = static_cast<uint32_t>(bits % 32);
  BigInt r;
  r.mLimbs.assign(wordShift + a.mLimbs.size() + 1, 0);
  uint32_t carry = 0;
  for (size_t i = 0; i < a.mLimbs.size(); ++i) {
    uint64_t v = (static_cast<uint64_t>(a.mLimbs[i]) << bitShift) | carry;
    r.mLimbs[i + wordShift] = static_cast<uint32_t>(v & 0xFFFFFFFFULL);
    carry = static_cast<uint32_t>(v >> 32);
  }
  if (carry != 0) r.mLimbs[wordShift + a.mLimbs.size()] = carry;
  r.mNeg = a.mNeg;
  r.normalize();
  return r;
}

BigInt BigInt::shiftRightMagBits(const BigInt& a, uint64_t bits) {
  if (a.isZero() || bits == 0) return a.abs();
  size_t wordShift = static_cast<size_t>(bits / 32);
  if (wordShift >= a.mLimbs.size()) return BigInt{};
  uint32_t bitShift = static_cast<uint32_t>(bits % 32);
  BigInt r;
  size_t outLen = a.mLimbs.size() - wordShift;
  r.mLimbs.resize(outLen, 0);
  for (size_t i = 0; i < outLen; ++i) {
    uint32_t lo = a.mLimbs[i + wordShift] >> bitShift;
    uint32_t hi = (bitShift > 0 && (i + wordShift + 1) < a.mLimbs.size())
                      ? (a.mLimbs[i + wordShift + 1] << (32 - bitShift))
                      : 0;
    r.mLimbs[i] = lo | hi;
  }
  r.normalize();
  return r;
}

std::optional<std::pair<BigInt, BigInt>> BigInt::divMod(const BigInt& a,
                                                        const BigInt& b) {
  if (b.isZero()) return std::nullopt;
  if (a.isZero()) return std::make_pair(BigInt{}, BigInt{});

  int cm = compareMagnitude(a, b);
  if (cm < 0) return std::make_pair(BigInt{}, a);
  if (cm == 0) {
    BigInt q(1);
    q.mNeg = (a.mNeg != b.mNeg);
    return std::make_pair(q, BigInt{});
  }

  // Быстрый путь для делителя в 1 машинное слово (uint32_t)
  if (b.mLimbs.size() == 1) {
    uint64_t d = b.mLimbs[0];
    BigInt q;
    q.mLimbs.resize(a.mLimbs.size(), 0);
    uint64_t rem = 0;
    for (size_t i = a.mLimbs.size(); i-- > 0;) {
      uint64_t cur = (rem << 32) | static_cast<uint64_t>(a.mLimbs[i]);
      q.mLimbs[i] = static_cast<uint32_t>(cur / d);
      rem = cur % d;
    }
    q.mNeg = (a.mNeg != b.mNeg);
    q.normalize();
    BigInt r = fromUint64(rem);
    r.mNeg = a.mNeg;
    r.normalize();
    return std::make_pair(std::move(q), std::move(r));
  }

  // Общее многословное бинарное деление столбиком (без переполнений и UB)
  BigInt absB = b.abs();
  size_t totalBits = a.bitLength();
  BigInt q;
  q.mLimbs.assign(a.mLimbs.size(), 0);
  BigInt rem;
  for (size_t bit = totalBits; bit-- > 0;) {
    // rem = (rem << 1) | bit_at(a, bit)
    rem = shiftLeftBits(rem, 1);
    uint32_t aBit = (a.mLimbs[bit / 32] >> (bit % 32)) & 1U;
    if (aBit) {
      if (rem.mLimbs.empty()) rem.mLimbs.push_back(1U);
      else rem.mLimbs[0] |= 1U;
    }
    if (compareMagnitude(rem, absB) >= 0) {
      rem = subMag(rem, absB);
      q.mLimbs[bit / 32] |= (1U << (bit % 32));
    }
  }
  q.mNeg = (a.mNeg != b.mNeg);
  q.normalize();
  rem.mNeg = a.mNeg;
  rem.normalize();
  return std::make_pair(std::move(q), std::move(rem));
}

std::optional<BigInt> BigInt::pow(const BigInt& base, const BigInt& exp,
                                  size_t maxResultBits) {
  if (exp.isNegative()) return std::nullopt;
  if (exp.isZero()) return BigInt(1);
  if (base.isZero()) return BigInt{};
  if (base == BigInt(1)) return BigInt(1);
  if (base == BigInt(-1)) {
    bool odd = !exp.mLimbs.empty() && ((exp.mLimbs[0] & 1U) != 0);
    return BigInt(odd ? -1 : 1);
  }
  if (exp.bitLength() > 30) return std::nullopt;
  uint64_t e = exp.toUint64Wrap();
  if (base.bitLength() > 0 && e > maxResultBits) return std::nullopt;

  BigInt result(1);
  BigInt cur = base;
  while (e > 0) {
    if (e & 1ULL) {
      if (result.bitLength() + cur.bitLength() > maxResultBits) return std::nullopt;
      result = mul(result, cur);
    }
    e >>= 1;
    if (e > 0) {
      if (cur.bitLength() * 2 > maxResultBits) return std::nullopt;
      cur = mul(cur, cur);
    }
  }
  return result;
}

BigInt BigInt::bitNot() const {
  // В дополнительном коде ~x == -(x + 1)
  return add(*this, BigInt(1)).negate();
}

std::vector<uint32_t> BigInt::toTwosComplement(size_t nLimbs) const {
  std::vector<uint32_t> w(nLimbs, 0);
  if (!mNeg) {
    for (size_t i = 0; i < std::min(nLimbs, mLimbs.size()); ++i) w[i] = mLimbs[i];
    return w;
  }
  // Для отрицательного -M: (~M) + 1
  uint64_t carry = 1;
  for (size_t i = 0; i < nLimbs; ++i) {
    uint32_t limb = (i < mLimbs.size()) ? mLimbs[i] : 0U;
    uint64_t inv = static_cast<uint64_t>(~limb) + carry;
    w[i] = static_cast<uint32_t>(inv & 0xFFFFFFFFULL);
    carry = inv >> 32;
  }
  return w;
}

BigInt BigInt::fromTwosComplement(const std::vector<uint32_t>& words,
                                  bool signBit) {
  BigInt r;
  if (!signBit) {
    r.mLimbs = words;
    r.mNeg = false;
    r.normalize();
    return r;
  }
  r.mLimbs.resize(words.size(), 0);
  uint64_t carry = 1;
  for (size_t i = 0; i < words.size(); ++i) {
    uint64_t inv = static_cast<uint64_t>(~words[i]) + carry;
    r.mLimbs[i] = static_cast<uint32_t>(inv & 0xFFFFFFFFULL);
    carry = inv >> 32;
  }
  if (carry != 0) r.mLimbs.push_back(static_cast<uint32_t>(carry));
  r.mNeg = true;
  r.normalize();
  return r;
}

BigInt BigInt::bitAnd(const BigInt& a, const BigInt& b) {
  size_t n = std::max(a.mLimbs.size(), b.mLimbs.size()) + 1;
  auto wa = a.toTwosComplement(n);
  auto wb = b.toTwosComplement(n);
  for (size_t i = 0; i < n; ++i) wa[i] &= wb[i];
  return fromTwosComplement(wa, a.isNegative() && b.isNegative());
}

BigInt BigInt::bitOr(const BigInt& a, const BigInt& b) {
  size_t n = std::max(a.mLimbs.size(), b.mLimbs.size()) + 1;
  auto wa = a.toTwosComplement(n);
  auto wb = b.toTwosComplement(n);
  for (size_t i = 0; i < n; ++i) wa[i] |= wb[i];
  return fromTwosComplement(wa, a.isNegative() || b.isNegative());
}

BigInt BigInt::bitXor(const BigInt& a, const BigInt& b) {
  size_t n = std::max(a.mLimbs.size(), b.mLimbs.size()) + 1;
  auto wa = a.toTwosComplement(n);
  auto wb = b.toTwosComplement(n);
  for (size_t i = 0; i < n; ++i) wa[i] ^= wb[i];
  return fromTwosComplement(wa, a.isNegative() != b.isNegative());
}

std::optional<BigInt> BigInt::shiftLeft(const BigInt& a, const BigInt& shift,
                                        size_t maxResultBits) {
  if (shift.isZero() || a.isZero()) return a;
  if (shift.isNegative()) return shiftRight(a, shift.negate(), maxResultBits);
  if (shift.bitLength() > 24) return std::nullopt;
  uint64_t s = shift.toUint64Wrap();
  if (a.bitLength() + s > maxResultBits) return std::nullopt;
  return shiftLeftBits(a, s);
}

std::optional<BigInt> BigInt::shiftRight(const BigInt& a, const BigInt& shift,
                                         size_t maxResultBits) {
  if (shift.isZero() || a.isZero()) return a;
  if (shift.isNegative()) return shiftLeft(a, shift.negate(), maxResultBits);
  if (shift.bitLength() > 30) {
    return a.isNegative() ? BigInt(-1) : BigInt{};
  }
  uint64_t s = shift.toUint64Wrap();
  if (!a.isNegative()) {
    return shiftRightMagBits(a, s);
  }
  // Для отрицательного x: floor(x / 2^s) == -((|x| - 1) >> s) - 1
  BigInt minusOne = subMag(a, BigInt(1));
  BigInt shifted = shiftRightMagBits(minusOne, s);
  BigInt res = addMag(shifted, BigInt(1));
  res.mNeg = true;
  res.normalize();
  return res;
}

BigInt BigInt::asUintN(uint64_t bits, const BigInt& x) {
  if (bits == 0 || x.isZero()) return BigInt{};
  if (bits > 65536) bits = 65536;
  size_t nLimbs = static_cast<size_t>((bits + 31) / 32);
  auto w = x.toTwosComplement(nLimbs);
  uint32_t remBits = static_cast<uint32_t>(bits % 32);
  if (remBits != 0) {
    w.back() &= ((1U << remBits) - 1U);
  }
  return fromTwosComplement(w, false);
}

BigInt BigInt::asIntN(uint64_t bits, const BigInt& x) {
  if (bits == 0 || x.isZero()) return BigInt{};
  if (bits > 65536) bits = 65536;
  BigInt mod = asUintN(bits, x);
  // Проверяем старший (знаковый) бит (bits - 1)
  size_t signWord = static_cast<size_t>((bits - 1) / 32);
  uint32_t signMask = 1U << static_cast<uint32_t>((bits - 1) % 32);
  bool isNeg = (signWord < mod.mLimbs.size()) && ((mod.mLimbs[signWord] & signMask) != 0);
  if (!isNeg) return mod;
  // mod - 2^bits
  BigInt twoPow = shiftLeftBits(BigInt(1), bits);
  return sub(mod, twoPow);
}

}  // namespace js
