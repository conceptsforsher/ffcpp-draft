/* MPL 2.0 - platform/mfbt
 *
 * C++20 translation of mfbt/CheckedInt.h.
 * Обеспечивает переполнение-безопасную целочисленную арифметику с проверкой
 * диапазона при преобразовании типов, переполнения при +, -, *, /, %, унарном
 * минусе и делении на ноль.
 */
#pragma once

#include <cstdint>
#include <cstdlib>
#include <cstddef>
#include <limits>
#include <type_traits>
#include <utility>

namespace platform {

namespace detail {

// Проверяет, представимо ли значение типа From в типе To без потери данных.
template <typename To, typename From>
constexpr bool FitsIn(From aValue) noexcept {
  static_assert(std::is_integral_v<To> && std::is_integral_v<From>,
                "FitsIn requires integral types");
  if constexpr (std::is_same_v<To, From>) {
    return true;
  } else if constexpr (std::is_signed_v<From> == std::is_signed_v<To>) {
    // Одинаковая знаковость: если From не шире To, любое значение помещается.
    if constexpr (sizeof(From) <= sizeof(To)) {
      return true;
    } else {
      // From шире To: границы To гарантированно представимы в From.
      return aValue >= static_cast<From>(std::numeric_limits<To>::min()) &&
             aValue <= static_cast<From>(std::numeric_limits<To>::max());
    }
  } else if constexpr (!std::is_signed_v<From> && std::is_signed_v<To>) {
    // From беззнаковый -> To знаковый.
    if constexpr (sizeof(From) < sizeof(To)) {
      return true;
    } else {
      return aValue <= static_cast<From>(std::numeric_limits<To>::max());
    }
  } else {
    // From знаковый -> To беззнаковый.
    if (aValue < 0) {
      return false;
    }
    if constexpr (sizeof(From) <= sizeof(To)) {
      return true;
    } else {
      using UFrom = std::make_unsigned_t<From>;
      using UTo = std::make_unsigned_t<To>;
      return static_cast<UFrom>(aValue) <= static_cast<UFrom>(std::numeric_limits<UTo>::max());
    }
  }
}

template <typename T>
constexpr bool IsAddValid(T aLhs, T aRhs) noexcept {
  if constexpr (std::is_unsigned_v<T>) {
    return aLhs <= std::numeric_limits<T>::max() - aRhs;
  } else {
    // aRhs >= 0: max - aRhs в [0, max]; aRhs < 0: min - aRhs в [min+1, 0].
    return aRhs >= 0 ? (aLhs <= std::numeric_limits<T>::max() - aRhs)
                     : (aLhs >= std::numeric_limits<T>::min() - aRhs);
  }
}

template <typename T>
constexpr bool IsSubValid(T aLhs, T aRhs) noexcept {
  if constexpr (std::is_unsigned_v<T>) {
    return aLhs >= aRhs;
  } else {
    // aRhs >= 0: min + aRhs в [min, -1]; aRhs < 0: max + aRhs в [-1, max-1].
    return aRhs >= 0 ? (aLhs >= std::numeric_limits<T>::min() + aRhs)
                     : (aLhs <= std::numeric_limits<T>::max() + aRhs);
  }
}

template <typename T>
constexpr bool IsMulValid(T aLhs, T aRhs) noexcept {
  constexpr T kMin = std::numeric_limits<T>::min();
  constexpr T kMax = std::numeric_limits<T>::max();

  if (aLhs == 0 || aRhs == 0) {
    return true;
  }

  if constexpr (std::is_unsigned_v<T>) {
    return aLhs <= kMax / aRhs;
  } else {
    if (aLhs > 0) {
      if (aRhs > 0) {
        return aLhs <= kMax / aRhs;
      }
      // aLhs > 0, aRhs < 0: деление min / aLhs безопасно (aLhs > 0).
      return aRhs >= kMin / aLhs;
    }
    if (aRhs > 0) {
      // aLhs < 0, aRhs > 0: деление min / aRhs безопасно (aRhs > 0).
      return aLhs >= kMin / aRhs;
    }
    // Оба отрицательны. Если хотя бы один равен min, произведение переполнено
    // (мин. значение не может быть умножено на отрицательное без переполнения).
    if (aLhs == kMin || aRhs == kMin) {
      return false;
    }
    // Оба < 0 и != min, поэтому kMax / aRhs не вызывает переполнения.
    return aLhs >= kMax / aRhs;
  }
}

template <typename T>
constexpr bool IsDivValid(T aLhs, T aRhs) noexcept {
  if (aRhs == 0) {
    return false;
  }
  if constexpr (std::is_signed_v<T>) {
    if (aLhs == std::numeric_limits<T>::min() && aRhs == static_cast<T>(-1)) {
      return false;
    }
  }
  return true;
}

template <typename T>
constexpr bool IsModValid(T aLhs, T aRhs) noexcept {
  return IsDivValid(aLhs, aRhs);
}

template <typename T>
constexpr T NegateValue(T aValue) noexcept {
  using UnsignedT = std::make_unsigned_t<T>;
  return static_cast<T>(static_cast<UnsignedT>(0) - static_cast<UnsignedT>(aValue));
}

template <typename T>
constexpr bool IsNegateValid(T aValue) noexcept {
  if constexpr (std::is_unsigned_v<T>) {
    return aValue == 0;
  } else {
    return aValue != std::numeric_limits<T>::min();
  }
}

}  // namespace detail

template <typename T>
class CheckedInt {
  static_assert(std::is_integral_v<T> && !std::is_same_v<T, bool>,
                "CheckedInt requires a non-bool integral type");

 public:
  using value_type = T;

  // Конструктор по умолчанию: валидный ноль.
  constexpr CheckedInt() noexcept : mValue(0), mIsValid(true) {}

  // Конструктор из другого целого типа (не enum и не bool) с проверкой диапазона.
  template <typename U,
            std::enable_if_t<std::is_integral_v<U> && !std::is_same_v<U, bool>,
                             int> = 0>
  constexpr CheckedInt(U aValue) noexcept
      : mValue(static_cast<T>(aValue)), mIsValid(detail::FitsIn<T, U>(aValue)) {}

  // Конструктор из enum — через нижележащий целый тип.
  template <typename U, std::enable_if_t<std::is_enum_v<U>, int> = 0>
  constexpr CheckedInt(U aValue) noexcept
      : CheckedInt(static_cast<std::underlying_type_t<U>>(aValue)) {}

  // Конструктор из bool (как в mfbt/CheckedInt.h).
  template <typename U, std::enable_if_t<std::is_same_v<U, bool>, int> = 0>
  constexpr CheckedInt(U aValue) noexcept
      : CheckedInt(static_cast<uint8_t>(aValue ? 1 : 0)) {}

  template <typename U>
  friend class CheckedInt;

  // Преобразование в CheckedInt<U> с сохранением статуса валидности.
  template <typename U>
  constexpr CheckedInt<U> toChecked() const noexcept {
    CheckedInt<U> result(static_cast<U>(mValue));
    if (!detail::FitsIn<U, T>(mValue)) {
      result.mIsValid = false;
    }
    result.mIsValid = result.mIsValid && mIsValid;
    return result;
  }

  constexpr T value() const noexcept {
    if (!mIsValid) {
      // Аналог MOZ_RELEASE_ASSERT в mfbt/CheckedInt.h.
      std::abort();
    }
    return mValue;
  }

  constexpr bool isValid() const noexcept { return mIsValid; }

  constexpr CheckedInt& operator+=(const CheckedInt& aOther) noexcept {
    *this = *this + aOther;
    return *this;
  }

  template <typename U>
  constexpr CheckedInt& operator+=(U aOther) noexcept {
    *this = *this + CheckedInt(aOther);
    return *this;
  }

  constexpr CheckedInt& operator-=(const CheckedInt& aOther) noexcept {
    *this = *this - aOther;
    return *this;
  }

  template <typename U>
  constexpr CheckedInt& operator-=(U aOther) noexcept {
    *this = *this - CheckedInt(aOther);
    return *this;
  }

  constexpr CheckedInt& operator*=(const CheckedInt& aOther) noexcept {
    *this = *this * aOther;
    return *this;
  }

  template <typename U>
  constexpr CheckedInt& operator*=(U aOther) noexcept {
    *this = *this * CheckedInt(aOther);
    return *this;
  }

  constexpr CheckedInt& operator/=(const CheckedInt& aOther) noexcept {
    *this = *this / aOther;
    return *this;
  }

  template <typename U>
  constexpr CheckedInt& operator/=(U aOther) noexcept {
    *this = *this / CheckedInt(aOther);
    return *this;
  }

  constexpr CheckedInt& operator%=(const CheckedInt& aOther) noexcept {
    *this = *this % aOther;
    return *this;
  }

  template <typename U>
  constexpr CheckedInt& operator%=(U aOther) noexcept {
    *this = *this % CheckedInt(aOther);
    return *this;
  }

  // Унарный минус с проверкой переполнения (в т.ч. min для знаковых, != 0 для беззнаковых).
  constexpr CheckedInt operator-() const noexcept {
    if (!mIsValid || !detail::IsNegateValid(mValue)) {
      return CheckedInt(static_cast<T>(0), false);
    }
    return CheckedInt(detail::NegateValue(mValue), true);
  }

  constexpr CheckedInt& operator++() noexcept {
    *this += static_cast<T>(1);
    return *this;
  }

  constexpr CheckedInt operator++(int) noexcept {
    CheckedInt tmp = *this;
    *this += static_cast<T>(1);
    return tmp;
  }

  constexpr CheckedInt& operator--() noexcept {
    *this -= static_cast<T>(1);
    return *this;
  }

  constexpr CheckedInt operator--(int) noexcept {
    CheckedInt tmp = *this;
    *this -= static_cast<T>(1);
    return tmp;
  }

  // Сравнения: невалидный CheckedInt никогда не равен и не упорядочен ни с чем
  // (семантика, аналогичная NaN в IEEE 754, соответствует комментарию mfbt/CheckedInt.h).
  constexpr bool operator==(const CheckedInt& aOther) const noexcept {
    return mIsValid && aOther.mIsValid && mValue == aOther.mValue;
  }

  constexpr bool operator!=(const CheckedInt& aOther) const noexcept {
    return mIsValid && aOther.mIsValid && mValue != aOther.mValue;
  }

  constexpr bool operator<(const CheckedInt& aOther) const noexcept {
    return mIsValid && aOther.mIsValid && mValue < aOther.mValue;
  }

  constexpr bool operator<=(const CheckedInt& aOther) const noexcept {
    return mIsValid && aOther.mIsValid && mValue <= aOther.mValue;
  }

  constexpr bool operator>(const CheckedInt& aOther) const noexcept {
    return mIsValid && aOther.mIsValid && mValue > aOther.mValue;
  }

  constexpr bool operator>=(const CheckedInt& aOther) const noexcept {
    return mIsValid && aOther.mIsValid && mValue >= aOther.mValue;
  }

 private:
  // Внутренний конструктор для результатов арифметических операций.
  constexpr CheckedInt(T aValue, bool aIsValid) noexcept
      : mValue(aValue), mIsValid(aIsValid) {}

  T mValue;
  bool mIsValid;

  template <typename U>
  friend constexpr CheckedInt<U> operator+(const CheckedInt<U>&, const CheckedInt<U>&) noexcept;
  template <typename U>
  friend constexpr CheckedInt<U> operator-(const CheckedInt<U>&, const CheckedInt<U>&) noexcept;
  template <typename U>
  friend constexpr CheckedInt<U> operator*(const CheckedInt<U>&, const CheckedInt<U>&) noexcept;
  template <typename U>
  friend constexpr CheckedInt<U> operator/(const CheckedInt<U>&, const CheckedInt<U>&) noexcept;
  template <typename U>
  friend constexpr CheckedInt<U> operator%(const CheckedInt<U>&, const CheckedInt<U>&) noexcept;
};

template <typename T>
constexpr CheckedInt<T> operator+(const CheckedInt<T>& aLhs,
                                  const CheckedInt<T>& aRhs) noexcept {
  if (!detail::IsAddValid(aLhs.mValue, aRhs.mValue)) {
    return CheckedInt<T>(static_cast<T>(0), false);
  }
  return CheckedInt<T>(static_cast<T>(aLhs.mValue + aRhs.mValue),
                       aLhs.mIsValid && aRhs.mIsValid);
}

template <typename T>
constexpr CheckedInt<T> operator-(const CheckedInt<T>& aLhs,
                                  const CheckedInt<T>& aRhs) noexcept {
  if (!detail::IsSubValid(aLhs.mValue, aRhs.mValue)) {
    return CheckedInt<T>(static_cast<T>(0), false);
  }
  return CheckedInt<T>(static_cast<T>(aLhs.mValue - aRhs.mValue),
                       aLhs.mIsValid && aRhs.mIsValid);
}

template <typename T>
constexpr CheckedInt<T> operator*(const CheckedInt<T>& aLhs,
                                  const CheckedInt<T>& aRhs) noexcept {
  if (!detail::IsMulValid(aLhs.mValue, aRhs.mValue)) {
    return CheckedInt<T>(static_cast<T>(0), false);
  }
  return CheckedInt<T>(static_cast<T>(aLhs.mValue * aRhs.mValue),
                       aLhs.mIsValid && aRhs.mIsValid);
}

template <typename T>
constexpr CheckedInt<T> operator/(const CheckedInt<T>& aLhs,
                                  const CheckedInt<T>& aRhs) noexcept {
  if (!detail::IsDivValid(aLhs.mValue, aRhs.mValue)) {
    return CheckedInt<T>(static_cast<T>(0), false);
  }
  return CheckedInt<T>(static_cast<T>(aLhs.mValue / aRhs.mValue),
                       aLhs.mIsValid && aRhs.mIsValid);
}

template <typename T>
constexpr CheckedInt<T> operator%(const CheckedInt<T>& aLhs,
                                  const CheckedInt<T>& aRhs) noexcept {
  if (!detail::IsModValid(aLhs.mValue, aRhs.mValue)) {
    return CheckedInt<T>(static_cast<T>(0), false);
  }
  return CheckedInt<T>(static_cast<T>(aLhs.mValue % aRhs.mValue),
                       aLhs.mIsValid && aRhs.mIsValid);
}

// Смешанные арифметические операторы (CheckedInt<T> op U и U op CheckedInt<T>),
// соответствующие mfbt/CheckedInt.h в Mozilla Firefox.
#define FFCPP_CHECKEDINT_MIXED_OP(OP)                                          \
  template <typename T, typename U,                                            \
            std::enable_if_t<std::is_integral_v<U> || std::is_enum_v<U>, int> = 0> \
  constexpr CheckedInt<T> operator OP(const CheckedInt<T>& aLhs,               \
                                      U aRhs) noexcept {                       \
    return aLhs OP CheckedInt<T>(aRhs);                                        \
  }                                                                            \
  template <typename U, typename T,                                            \
            std::enable_if_t<std::is_integral_v<U> || std::is_enum_v<U>, int> = 0> \
  constexpr CheckedInt<T> operator OP(U aLhs,                                  \
                                      const CheckedInt<T>& aRhs) noexcept {    \
    return CheckedInt<T>(aLhs) OP aRhs;                                        \
  }

FFCPP_CHECKEDINT_MIXED_OP(+)
FFCPP_CHECKEDINT_MIXED_OP(-)
FFCPP_CHECKEDINT_MIXED_OP(*)
FFCPP_CHECKEDINT_MIXED_OP(/)
FFCPP_CHECKEDINT_MIXED_OP(%)
#undef FFCPP_CHECKEDINT_MIXED_OP

}  // namespace platform
