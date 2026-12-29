/* MPL 2.0 - platform/mfbt
 *
 * BumpArena — выровненный slab-аллокатор арены.
 * Выделяет память последовательным сдвигом указателя внутри слэбов, не
 * инвалидируя ранее выданные указатели при росте арены. Освобождает все слэбы
 * в деструкторе и при Reset(); полностью безопасен под ASan/UBSan.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <new>
#include <utility>
#include <vector>

#include "platform/mfbt/checked_int.hpp"

namespace platform {

class BumpArena {
 public:
  static constexpr size_t kDefaultSlabSize = 64u * 1024u;

  explicit BumpArena(size_t aDefaultSlabSize = kDefaultSlabSize) noexcept
      : default_slab_size_(aDefaultSlabSize > 0 ? aDefaultSlabSize : kDefaultSlabSize) {}

  ~BumpArena() { Reset(); }

  BumpArena(const BumpArena&) = delete;
  BumpArena& operator=(const BumpArena&) = delete;

  BumpArena(BumpArena&& aOther) noexcept
      : slabs_(std::move(aOther.slabs_)),
        current_(aOther.current_),
        default_slab_size_(aOther.default_slab_size_),
        total_bytes_used_(aOther.total_bytes_used_) {
    aOther.slabs_.clear();
    aOther.current_ = 0;
    aOther.total_bytes_used_ = 0;
  }

  BumpArena& operator=(BumpArena&& aOther) noexcept {
    if (this != &aOther) {
      Reset();
      slabs_ = std::move(aOther.slabs_);
      current_ = aOther.current_;
      default_slab_size_ = aOther.default_slab_size_;
      total_bytes_used_ = aOther.total_bytes_used_;
      aOther.slabs_.clear();
      aOther.current_ = 0;
      aOther.total_bytes_used_ = 0;
    }
    return *this;
  }

  // Выделяет size байт с выравниванием alignment (степень двойки).
  // Возвращает nullptr при некорректном выравнивании или нехватке памяти.
  [[nodiscard]] void* Alloc(size_t aSize,
                            size_t aAlignment = alignof(std::max_align_t)) noexcept {
    if (aAlignment == 0 || (aAlignment & (aAlignment - 1)) != 0) {
      return nullptr;
    }

    // Проверяем, достаточно ли места в текущем слэбе.
    if (!slabs_.empty()) {
      Slab& slab = slabs_[current_];
      if (aAlignment <= slab.alloc_alignment) {
        const size_t padding =
            (aAlignment - (slab.used % aAlignment)) % aAlignment;
        auto total = CheckedInt<size_t>(slab.used) + padding + aSize;
        if (total.isValid() && total.value() <= slab.capacity) {
          std::byte* ptr = slab.data + slab.used + padding;
          slab.used += padding + aSize;
          total_bytes_used_ += aSize;
          return static_cast<void*>(ptr);
        }
      }
    }

    // Выделяем новый слэб с достаточным выравниванием.
    const size_t alloc_alignment =
        aAlignment > alignof(std::max_align_t) ? aAlignment : alignof(std::max_align_t);

    auto min_cap = CheckedInt<size_t>(aSize) + alloc_alignment;
    if (!min_cap.isValid()) {
      return nullptr;
    }
    const size_t capacity =
        min_cap.value() > default_slab_size_ ? min_cap.value() : default_slab_size_;

    std::byte* mem = static_cast<std::byte*>(
        ::operator new(capacity, std::align_val_t{alloc_alignment}, std::nothrow));
    if (mem == nullptr) {
      return nullptr;
    }

    slabs_.push_back(Slab{mem, capacity, 0, alloc_alignment});
    current_ = slabs_.size() - 1;
    slabs_[current_].used = aSize;
    total_bytes_used_ += aSize;
    return static_cast<void*>(mem);
  }

  // Выделяет неинициализированный массив из count элементов типа T.
  // Для count == 0 возвращает nullptr; при переполнении размера — nullptr.
  // Конструкторы T не вызываются (plain raw storage).
  template <typename T>
  [[nodiscard]] T* AllocArray(size_t aCount) noexcept {
    if (aCount == 0) {
      return nullptr;
    }
    auto bytes = CheckedInt<size_t>(aCount) * sizeof(T);
    if (!bytes.isValid()) {
      return nullptr;
    }
    return static_cast<T*>(Alloc(bytes.value(), alignof(T)));
  }

  // Освобождает все слэбы арены.
  void Reset() noexcept {
    for (Slab& slab : slabs_) {
      ::operator delete(slab.data, std::align_val_t{slab.alloc_alignment});
    }
    slabs_.clear();
    current_ = 0;
    total_bytes_used_ = 0;
  }

  size_t BytesUsed() const noexcept { return total_bytes_used_; }
  size_t SlabCount() const noexcept { return slabs_.size(); }
  size_t DefaultSlabSize() const noexcept { return default_slab_size_; }

 private:
  struct Slab {
    std::byte* data;
    size_t capacity;
    size_t used;
    size_t alloc_alignment;
  };

  std::vector<Slab> slabs_;
  size_t current_ = 0;
  size_t default_slab_size_;
  size_t total_bytes_used_ = 0;
};

}  // namespace platform
