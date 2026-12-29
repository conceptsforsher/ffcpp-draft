/* MPL 2.0 - platform/mfbt
 *
 * C++20 translation of mfbt/HashFunctions.h.
 * Реализует детерминированные хеш-функции Gecko (Fibonacci hashing с
 * RotateLeft5 и золотым сечением kGoldenRatioU32), а также FNV-1a 64-bit.
 */
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <type_traits>

namespace platform {

using HashNumber = uint32_t;

inline constexpr uint32_t kHashNumberBits = 32;
inline constexpr HashNumber kGoldenRatioU32 = 0x9E3779B9u;

namespace detail {

// Беззнаковое умножение по модулю 2^32 без предупреждений UBSan.
constexpr HashNumber WrappingMultiplyU32(HashNumber aA, HashNumber aB) noexcept {
  return static_cast<HashNumber>(static_cast<uint64_t>(aA) * static_cast<uint64_t>(aB));
}

// Поворот 32-битного значения влево на 5 бит (как в mfbt/HashFunctions.h).
constexpr HashNumber RotateLeft5(HashNumber aValue) noexcept {
  return static_cast<HashNumber>((aValue << 5) | (aValue >> 27));
}

// Основная функция смешивания Gecko: golden ratio * (RotateLeft5(hash) ^ value).
constexpr HashNumber AddU32ToHash(HashNumber aHash, uint32_t aValue) noexcept {
  return WrappingMultiplyU32(kGoldenRatioU32, RotateLeft5(aHash) ^ aValue);
}

// Добавляет целое значение размером Size байт в хеш.
// 8-байтовые значения обрабатываются как два 32-битных слова (low, high).
template <size_t Size>
constexpr HashNumber AddUintNToHash(HashNumber aHash, uint64_t aValue) noexcept {
  return AddU32ToHash(aHash, static_cast<uint32_t>(aValue));
}

template <>
constexpr HashNumber AddUintNToHash<8>(HashNumber aHash, uint64_t aValue) noexcept {
  const uint32_t v1 = static_cast<uint32_t>(aValue);
  const uint32_t v2 = static_cast<uint32_t>(aValue >> 32);
  return AddU32ToHash(AddU32ToHash(aHash, v1), v2);
}

}  // namespace detail

// Перемешивание сырого хеш-кода для выбора корзины в хеш-таблице (Fibonacci hashing).
constexpr HashNumber ScrambleHashCode(HashNumber aHash) noexcept {
  return detail::WrappingMultiplyU32(aHash, kGoldenRatioU32);
}

// Добавляет указатель в хеш (как uintptr_t).
template <typename T>
inline HashNumber AddToHash(HashNumber aHash, T* aPtr) noexcept {
  static_assert(sizeof(aPtr) == sizeof(uintptr_t), "Unsupported pointer size");
  return detail::AddUintNToHash<sizeof(uintptr_t)>(
      aHash, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(aPtr)));
}

// Добавляет nullptr в хеш.
inline HashNumber AddToHash(HashNumber aHash, std::nullptr_t) noexcept {
  return detail::AddUintNToHash<sizeof(uintptr_t)>(aHash, 0);
}

// Добавляет целое значение (включая bool, signed/unsigned, 8/16/32/64 бит).
template <typename T, std::enable_if_t<std::is_integral_v<T>, int> = 0>
constexpr HashNumber AddToHash(HashNumber aHash, T aValue) noexcept {
  if constexpr (std::is_signed_v<T>) {
    // Преобразование через беззнаковый тип той же ширины сохраняет дополнение
    // до двух (дополнительный код), соответствующее mfbt/CheckedInt и mfbt/HashFunctions.
    using U = std::make_unsigned_t<T>;
    return detail::AddUintNToHash<sizeof(T)>(
        aHash, static_cast<uint64_t>(static_cast<U>(aValue)));
  } else {
    return detail::AddUintNToHash<sizeof(T)>(
        aHash, static_cast<uint64_t>(aValue));
  }
}

// Добавляет enum через его нижележащий тип.
template <typename T, std::enable_if_t<std::is_enum_v<T>, int> = 0>
constexpr HashNumber AddToHash(HashNumber aHash, T aValue) noexcept {
  using Underlying = std::underlying_type_t<T>;
  return AddToHash(aHash, static_cast<Underlying>(aValue));
}

// Добавляет пользовательский тип, неявно приводимый к uint32_t.
template <typename T,
          std::enable_if_t<!std::is_integral_v<T> && !std::is_enum_v<T> &&
                               !std::is_pointer_v<T>,
                           int> = 0>
inline HashNumber AddToHash(HashNumber aHash, const T& aValue) noexcept {
  return detail::AddU32ToHash(aHash, static_cast<uint32_t>(aValue));
}

// Рекурсивная вариативная версия для набора аргументов.
template <typename A, typename... Args,
          std::enable_if_t<(sizeof...(Args) > 0), int> = 0>
inline HashNumber AddToHash(HashNumber aHash, A aArg, Args... aArgs) noexcept {
  return AddToHash(AddToHash(aHash, aArg), aArgs...);
}

// Хеширует один или несколько аргументов с начальным хешем 0.
template <typename... Args>
inline HashNumber HashGeneric(Args... aArgs) noexcept {
  return AddToHash(static_cast<HashNumber>(0), aArgs...);
}

// Хеширует aLength байт, начиная с aStartingHash (по 4 байта за шаг).
inline HashNumber HashBytes(const uint8_t* aBytes, size_t aLength,
                            HashNumber aStartingHash = 0) noexcept {
  HashNumber hash = aStartingHash;
  size_t i = 0;

  const size_t fullWords = aLength - (aLength % sizeof(uint32_t));
  for (; i < fullWords; i += sizeof(uint32_t)) {
    uint32_t data = 0;
    std::memcpy(&data, aBytes + i, sizeof(uint32_t));
    hash = AddToHash(hash, data);
  }

  for (; i < aLength; ++i) {
    hash = AddToHash(hash, aBytes[i]);
  }
  return hash;
}

inline HashNumber HashBytes(const void* aBytes, size_t aLength,
                            HashNumber aStartingHash = 0) noexcept {
  return HashBytes(reinterpret_cast<const uint8_t*>(aBytes), aLength, aStartingHash);
}

inline HashNumber HashString(const char* aStr, size_t aLength) noexcept {
  return HashBytes(aStr, aLength, 0);
}

template <size_t N>
inline HashNumber HashString(const char (&aStr)[N]) noexcept {
  // Отбрасываем завершающий нулевой байт строкового литерала.
  return HashString(aStr, N > 0 ? N - 1 : 0);
}

inline HashNumber HashString(const unsigned char* aStr, size_t aLength) noexcept {
  return HashBytes(aStr, aLength, 0);
}

inline HashNumber HashString(std::string_view aStr) noexcept {
  return HashBytes(aStr.data(), aStr.size(), 0);
}

// Константы FNV-1a 64-bit (дополнительный 64-битный хеш-алгоритм).
inline constexpr uint64_t kFnvOffsetBasis64 = 14695981039346656037ull;
inline constexpr uint64_t kFnvPrime64 = 1099511628211ull;

inline uint64_t Fnv1a64(const uint8_t* aData, size_t aLength,
                        uint64_t aSeed = kFnvOffsetBasis64) noexcept {
  uint64_t hash = aSeed;
  for (size_t i = 0; i < aLength; ++i) {
    hash ^= static_cast<uint64_t>(aData[i]);
    hash *= kFnvPrime64;
  }
  return hash;
}

inline uint64_t Fnv1a64(const void* aData, size_t aLength,
                        uint64_t aSeed = kFnvOffsetBasis64) noexcept {
  return Fnv1a64(reinterpret_cast<const uint8_t*>(aData), aLength, aSeed);
}

inline uint64_t Fnv1a64(const char* aData, size_t aLength,
                        uint64_t aSeed = kFnvOffsetBasis64) noexcept {
  return Fnv1a64(reinterpret_cast<const uint8_t*>(aData), aLength, aSeed);
}

inline uint64_t Fnv1a64(std::string_view aStr,
                        uint64_t aSeed = kFnvOffsetBasis64) noexcept {
  return Fnv1a64(aStr.data(), aStr.size(), aSeed);
}

inline uint64_t Fnv1a64(const char* aStr) noexcept {
  if (aStr == nullptr) {
    return kFnvOffsetBasis64;
  }
  return Fnv1a64(aStr, std::strlen(aStr), kFnvOffsetBasis64);
}

}  // namespace platform
