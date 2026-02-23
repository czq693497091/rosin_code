#pragma once

#include <cstddef>
#include <cstdint>

namespace rosin {

class TransientPtr {
public:
  TransientPtr();
  TransientPtr(uint64_t addr);
  bool null() const noexcept;
  bool set(uint64_t addr); /* point to a transient addr. */
  bool reset() noexcept;
  TransientPtr slice(int64_t offset) const;
  size_t size() const noexcept;
  /**
   * Atomic operations
   */
  bool cmpxchg(int64_t offset, uint64_t oldval, uint64_t newval);
  int64_t atomic_add(int64_t offset, int64_t val);
  /**
   * Ops with single transient reference (this).
   */
  bool copy_from(const void *src, size_t len, int64_t offset = 0);
  bool copy_to(void *dst, size_t len, int64_t offset = 0);
  bool copy_from(int n, const void* srcs[], size_t sizes[], int64_t offsets[]);
  bool copy_to(int n, void* dsts[], size_t sizes[], int64_t offsets[]);
  /**
   * Ops with two transient references (this & src/dst).
   */
  bool copy_from(const TransientPtr &src, size_t len, int64_t from_offset = 0,
                 int64_t to_offset = 0);
  bool copy_to(TransientPtr &dst, size_t len, int64_t from_offset = 0,
               int64_t to_offset = 0);
  /**
   * Assign this pointer to dst. The location of dst is checked to make sure the
   * correct method is called.
   */
  bool assign_to_non_volatile(TransientPtr *dst);
  bool assign_to_local_region(TransientPtr *dst);
  bool assign_to_foreign_region(TransientPtr *dst);

  /**
   *  CAUTION! get raw address
   */
  uint64_t to_normal_address() const noexcept;
  uint64_t ptr_;
private:
  
  friend class ObjLocker;
};

} // namespace rosin

#include "impl/transient_ptr.ipp"