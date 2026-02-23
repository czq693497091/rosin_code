#pragma once

#include <cstdint>
#include <cstddef>
#include <cassert>
#include <vector>

namespace rosin {

class PtrBumpAllocator;

using PtrBumpAllocators = std::vector<PtrBumpAllocator>;

class PtrBumpAllocator {
public:
  inline PtrBumpAllocator(): base_(nullptr), size_(0), used_bytes_(0) {}
  inline PtrBumpAllocator(void *base, size_t size)
    : base_(reinterpret_cast<uint8_t *>(base)), size_(size), used_bytes_(0) {}
  inline PtrBumpAllocator(PtrBumpAllocator &&other)
    : base_(other.base_), size_(other.size_), used_bytes_(other.used_bytes_) {
    other.reset();
  }
  
  ~PtrBumpAllocator() = default;

  inline void *alloc(size_t size) noexcept {
    if (size == 0 || top() + size > limit())
      return nullptr;
    void *ptr = top();
    used_bytes_ += size;
    return ptr;
  }

  inline void rewind() noexcept { used_bytes_ = 0; }

  inline void reset() noexcept {
    base_ = nullptr;
    size_ = 0;
    used_bytes_ = 0;
  }

  inline uint8_t *bottom() const noexcept { return base_; }
  inline uint8_t *top() const noexcept { return bottom() + used_bytes_; }
  inline uint8_t *limit() const noexcept { return bottom() + size_; }

  inline bool is_valid() const noexcept { 
    return bottom() != nullptr && size_ != 0;
  }

  inline size_t size_in_bytes() const noexcept { return size_; }
  inline size_t used_in_bytes() const noexcept { return used_bytes_; }
  inline size_t left_in_bytes() const noexcept { 
    return size_in_bytes() - used_in_bytes();
  }

  inline PtrBumpAllocator &operator=(PtrBumpAllocator &&other) noexcept {
    if (this != &other) {
      base_ = other.base_;
      size_ = other.size_;
      used_bytes_ = other.used_bytes_;
      other.reset();
    }
    return *this;
  }

  PtrBumpAllocator(const PtrBumpAllocator &other) = delete;
  PtrBumpAllocator &operator=(const PtrBumpAllocator &other) = delete;

private:
  uint8_t *base_;
  uint32_t size_;
  uint32_t used_bytes_;
};

} // namespace rosin
