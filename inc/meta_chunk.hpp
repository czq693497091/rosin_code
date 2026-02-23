#pragma once

#include <memory>
#include <mutex>
#include <cstring>
#include <list>

#include "ptr_bump_allocator.hpp"
#include "utils.hpp"

namespace rosin {

class MetaChunk {
public:
  inline MetaChunk(): base_(nullptr), size_(0ull) {}
  inline MetaChunk(size_t size)
    : base_(nullptr), size_(0ull) { request(size); }
  inline MetaChunk(PtrBumpAllocator &pba)
    : base_(pba.bottom()), size_(pba.size_in_bytes()) {}
  
  inline ~MetaChunk() { destroy(); }

  inline PtrBumpAllocator to_pba() noexcept {
    PtrBumpAllocator pba(base_, size_);
    reset();
    return pba;
  }

  inline void request(size_t size) {
    assert(idle());
    base_ = aligned_alloc(kWordSize, size);
    assert(base_);
    size_ = size;
  }

  inline void destroy() noexcept {
    if (!idle())
      free(base_);
  }

  inline void flush() noexcept { 
    assert(!idle());
    memset(base_, 0, size_);
  }

  inline void reset() noexcept {
    base_ = nullptr;
    size_ = 0ull;
  }

  inline bool idle() const noexcept { 
    return base_ == nullptr && size_ == 0;
  }

private:
  void *base_;
  size_t size_;
};

using MetaChunkPtr = std::unique_ptr<MetaChunk>;

class MetaChunkList {
public:
  MetaChunkList() = default;

  inline void push_back(MetaChunkPtr meta_chunk) noexcept {
    std::unique_lock<std::mutex> ul(mtx_);
    if (meta_chunk)
      list_.emplace_back(std::move(meta_chunk));
  }

  inline MetaChunkPtr pop_front() noexcept {
    std::unique_lock<std::mutex> ul(mtx_);
    if (empty())
      return nullptr;
    MetaChunkPtr meta_chunk = std::move(list_.front());
    list_.pop_front();
    return meta_chunk;
  }

  inline size_t size() const noexcept { return list_.size(); }
  inline bool empty() const noexcept { return list_.empty(); }

private:
  std::mutex mtx_;
  std::list<MetaChunkPtr> list_;
};

} // namespace rosin