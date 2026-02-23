#pragma once

#include <cstdint>
#include <atomic>

#include "utils.hpp"  
#include "shm_types.hpp"

namespace rosin {

// Rosin Object Metadata Format:
//  |V(1b)|L(1b)|C(1b)|00..00(7b)|S2(1b)|S1(1b)|E(1b)|M(1b)|A(3b)|Reverse Ref(47b)|
//  |0(1b)|     Size(18b)     |R(1b)|                 Data(44b)                   |
// [|                                 next(64b)                                   |]
//                     V: Valid bit.
//                     L: Large bit.
//                     C: Continue bit. In case of `1`, this object 
//                        is a large one and the current segment
//                        is a continued segment.
//                    S2: Swap Phase-2 bit. In case of `1`, this object
//                        has been swapped out. And evacuator is doing
//                        pointer update.
//                    S1: Swap Phase-1 bit. In case of `1`, this object
//                        is going to be swapped out.
//                     E: Evacuate bit. In case of `1`, this object
//                        is being evacuated.
//                     M: Mutate bit.
//                     A: Accessed bits.
//     Reverse Reference: The only pointer referencing this object.
//                        For the continued segments, `rref` stores 
//                        the pointer to the head segment.
//                  Size: The size of this object. If object spans
//                        multiple segments, then size only represents 
//                        the partial object size in the current segment.
//                        (size <= 2^18 * 8B == 2MB).
//                     R: Remote bit.
//                  Data: The pointer referencing the object data.
//        Next(Optional): The pointer referencing the next segment.
//                        For the tail segments, `next` remains 0.
class RosinObjMeta {
public:
  constexpr static uint32_t kFlagsField = sizeof(uint64_t) * 8/*bits*/;
  constexpr static uint32_t kEntryField = sizeof(uint64_t) * 8/*bits*/;
  constexpr static uint32_t kReserveField = 7;
  constexpr static uint32_t kAccessField = 3;
  constexpr static uint32_t kRrefField = 47;
  constexpr static uint32_t kSizeField = 18;
  constexpr static uint32_t kDataField = 45;  // including R-bit
  constexpr static uint32_t kValidBit = kFlagsField - 1;
  constexpr static uint32_t kLargeBit = kValidBit - 1;
  constexpr static uint32_t kContinueBit = kLargeBit - 1;
  constexpr static uint32_t kSwapP2Bit = kContinueBit - kReserveField - 1;
  constexpr static uint32_t kSwapP1Bit = kSwapP2Bit - 1;
  constexpr static uint32_t kEvacuateBit = kSwapP1Bit - 1;
  constexpr static uint32_t kMutateBit = kEvacuateBit - 1;
  constexpr static uint32_t kAccessBit = kMutateBit - kAccessField;
  constexpr static uint32_t kRrefBit = kAccessBit - kRrefField;
  constexpr static uint32_t kSizeBit = kEntryField - kSizeField - 1;
  constexpr static uint32_t kRemoteBit = kSizeBit - 1;
  constexpr static uint32_t kDataBit = kSizeBit - kDataField;
  constexpr static uint64_t kValidMask = 1ull << kValidBit;
  constexpr static uint64_t kLargeMask = 1ull << kLargeBit;
  constexpr static uint64_t kContinueMask = 1ull << kContinueBit;
  constexpr static uint64_t kSwapP2Mask = 1ull << kSwapP2Bit;
  constexpr static uint64_t kSwapP1Mask = 1ull << kSwapP1Bit;
  constexpr static uint64_t kEvacuateMask = 1ull << kEvacuateBit;
  constexpr static uint64_t kMutateMask = 1ull << kMutateBit;
  constexpr static uint64_t kAccessMask = (1ull << kAccessField) - 1 << kAccessBit;
  constexpr static uint64_t kRrefMask = (1ull << kRrefField) - 1 << kRrefBit;
  constexpr static uint64_t kSizeMask = (1ull << kSizeField) - 1 << kSizeBit;
  constexpr static uint64_t kRemoteMask = 1ull << kRemoteBit;
  constexpr static uint64_t kDataMask = (1ull << kDataField) - 1 << kDataBit;

  constexpr static uint64_t kTokenMask = kValidMask | kLargeMask | kContinueMask | kRrefMask;
  constexpr static uint64_t kStateMask = kSwapP2Mask | kSwapP1Mask | kEvacuateMask | kMutateMask;

  FORCE_INLINE RosinObjMeta(): flags_{0ull}, entry_{0ull} {}

  FORCE_INLINE uint64_t get_flags() const noexcept {
    return flags_.u64;
  }

  FORCE_INLINE void set_flags(uint64_t flags) noexcept {
    flags_.u64 = flags;
  }

  FORCE_INLINE bool is_valid() const noexcept {
    return flags_.u64 & kValidMask;
  }

  FORCE_INLINE bool is_large() const noexcept {
    return flags_.u64 & kLargeMask;
  }

  FORCE_INLINE bool is_continue() const noexcept { 
    return flags_.u64 & kContinueMask;
  }

  FORCE_INLINE bool in_swap_p2() const noexcept {
    return flags_.u64 & kSwapP2Mask;
  }

  FORCE_INLINE bool try_set_swap_p2() noexcept {
    do {
      uint64_t flags = flags_.au64.load(std::memory_order_acquire);

      if (!(flags & kSwapP1Mask))
        return false; // challenge succeeded.

      if (flags_.au64.compare_exchange_strong(
        flags, flags & ~kSwapP1Mask | kSwapP2Mask))
        return true;
      
      cpu_relax();
    } while (true);
  }

  FORCE_INLINE void end_swap() noexcept {
    flags_.au64 &= ~kSwapP2Mask;
  }

  FORCE_INLINE void wait_swap_end() const noexcept {
    do {
      uint64_t flags = flags_.au64.load(std::memory_order_acquire);
      
      if (!(flags & kSwapP2Mask))
        return;

      cpu_relax();
    } while (true);
  }

  FORCE_INLINE bool in_swap_p1() const noexcept {
    return flags_.u64 & kSwapP1Mask;
  }

  FORCE_INLINE bool try_set_swap_p1() noexcept {
    do {
      uint64_t flags = flags_.au64.load(std::memory_order_acquire);
      
      if (!(flags & kRrefMask))
        return false;
      
      if (flags & kMutateMask) {
        cpu_relax();
        continue;
      }

      if (flags_.au64.compare_exchange_strong(flags, flags | kSwapP1Mask))
        return true;

      cpu_relax();
    } while (true);
  }

  FORCE_INLINE bool try_set_evacuate() noexcept {
    do {
      uint64_t flags = flags_.au64.load(std::memory_order_acquire);

      if (!(flags & kRrefMask))
        return false;
      
      if (flags & (kMutateMask | kEvacuateMask)) {
        cpu_relax();
        continue;
      }

      if (flags_.au64.compare_exchange_strong(flags, flags | kEvacuateMask))
        return true;

      cpu_relax();
    } while (true);
  }

  FORCE_INLINE void clr_evacuate() noexcept {
    flags_.au64 &= ~kEvacuateMask;
  }

  FORCE_INLINE bool try_set_mutate() noexcept {
    do {
      uint64_t flags = flags_.au64.load(std::memory_order_acquire);
      
      if (!(flags & kRrefMask))
        return false;
      
      if (flags & (kMutateMask | kEvacuateMask)) {
        cpu_relax();
        continue;
      }

      if (flags_.au64.compare_exchange_strong(flags, flags | kMutateMask))
        return true;
      
      cpu_relax();
    } while (true);
  }

  FORCE_INLINE void clr_mutate() noexcept {
    flags_.au64 &= ~kMutateMask;
  }

  FORCE_INLINE int get_accessed() const noexcept {
    return (flags_.u64 & kAccessMask) >> kAccessBit;
  }

  FORCE_INLINE bool try_inc_accessed() noexcept {
    do {
      uint64_t flags = flags_.au64.load(std::memory_order_acquire);

      if (!(flags & kRrefMask))
        return false;
      
      int64_t access = (flags & kAccessMask) >> kAccessBit;
      access = std::min<int64_t>(access + 1, kAccessMask >> kAccessBit);

      uint64_t new_flags = flags & ~kAccessMask;
      new_flags |= access << kAccessBit;

      if (flags_.au64.compare_exchange_strong(flags, new_flags))
        return true;

      cpu_relax();
    } while (true);
  }

  FORCE_INLINE bool try_dec_accessed() noexcept {
    do {
      uint64_t flags = flags_.au64.load(std::memory_order_acquire);

      if (!(flags & kRrefMask))
        return false;
      
      int64_t access = (flags & kAccessMask) >> kAccessBit;
      access = std::max<int64_t>(access - 1, 0ll);

      uint64_t new_flags = flags & ~kAccessMask;
      new_flags |= access << kAccessBit;

      if (flags_.au64.compare_exchange_strong(flags, new_flags))
        return true;

      cpu_relax();
    } while (true);
  }

  FORCE_INLINE uint64_t get_rref() const noexcept {
    return (flags_.u64 & kRrefMask) >> kRrefBit;
  }

  FORCE_INLINE bool try_set_rref(uint64_t rref) noexcept {
    do {
      uint64_t flags = flags_.au64.load(std::memory_order_acquire);

      if (!(flags & kRrefMask))
        return false;

      uint64_t new_flags = flags & ~kRrefMask;
      new_flags |= (rref << kRrefBit) & kRrefMask;

      if (flags_.au64.compare_exchange_strong(flags, new_flags))
        return true;

      cpu_relax();
    } while (true);
  }

  FORCE_INLINE void clr_rref() noexcept {
    flags_.au64 &= ~kRrefMask;
  }

  FORCE_INLINE uint64_t get_entry() const noexcept {
    return entry_;
  }

  FORCE_INLINE void set_entry(uint64_t entry) noexcept {
    entry_ = entry;
  }

  FORCE_INLINE size_t get_size() const noexcept {
    size_t size = (entry_ & kSizeMask) >> kSizeBit;
    size = size + 1 << kWordShift;
    return size;
  }

  FORCE_INLINE void set_size(size_t size) noexcept {
    size = (size >> kWordShift) - 1 << kSizeBit;
    size = (size ^ entry_) & kSizeMask;
    entry_ ^= size;
  }

  FORCE_INLINE bool is_remote() const noexcept {
    return entry_ & kRemoteMask;
  }

  FORCE_INLINE uint64_t get_data() const noexcept {
    return (entry_ & kDataMask) >> kDataBit << kWordShift;
  }

  FORCE_INLINE void set_data(uint64_t data) noexcept {
    data = data >> kWordShift << kDataBit;
    data = (data ^ entry_) & kDataMask;
    entry_ ^= data;
  }

  FORCE_INLINE uint64_t get_next() const noexcept {
    return optionals_[0];
  }

  FORCE_INLINE void set_next(uint64_t next) noexcept {
    optionals_[0] = next;
  }

// private:
public: // TODO: bad implementation.
  union flags_t {
    uint64_t u64;
    std::atomic_uint64_t au64;
  } flags_;
  uint64_t entry_;
  uint64_t optionals_[0];
};

static_assert(sizeof(RosinObjMeta) == sizeof(uint64_t) * 2,
              "RosinObjMeta size mismatch!");

class GenericPtr {
public:
  GenericPtr(): meta_(nullptr) {}

  GenericPtr(void *p): meta_(reinterpret_cast<RosinObjMeta *>(p)) {}

  GenericPtr(void *p, uint64_t flags)
    : meta_(reinterpret_cast<RosinObjMeta *>(p)) {
    meta_->set_flags(flags);
  }

  void init(uint64_t flags, void *data, size_t size) {
    meta_->set_flags(flags);
    meta_->set_data(reinterpret_cast<uint64_t>(data));
    meta_->set_size(size);
  }

  bool contains(GenericPtr part) {
    GenericPtr gptr = *this;
    uint64_t token = gptr.token();
    if (part == gptr)
      return true;
    
    if (gptr.is_large()) {
      gptr = gptr.next();
      while (!gptr.null()) {
        if (token != (gptr.flags() & RosinObjMeta::kTokenMask))
          return false;
        if (part == gptr)
          return true;
        gptr = gptr.next();
      }
    }
    return false;
  }

  uint64_t to_u64() const noexcept {
    return reinterpret_cast<uint64_t>(this);
  }

  uint64_t token() const noexcept {
    return 
      RosinObjMeta::kValidMask | 
      RosinObjMeta::kLargeMask |
      RosinObjMeta::kContinueMask | 
      reinterpret_cast<uint64_t>(meta_);
  }

  bool null() const noexcept {
    return meta_ == nullptr;
  }

  void reset() noexcept {
    meta_ = nullptr;
  }

  bool is_valid() const noexcept {
    return !null() && meta_->is_valid();
  }

  bool is_alive() const noexcept {
    return 0ull != meta_->get_rref();
  }

  bool is_owner() const noexcept {
    return to_u64() == meta_->get_rref();
  }

  void free() noexcept {
    meta_->clr_rref();
  }

  void free_all() noexcept {
    GenericPtr gptr = *this;
    uint64_t token = gptr.token();

    gptr.free();
    if (gptr.is_large()) {
      gptr = gptr.next();
      while (!gptr.null()) {
        if (token != (gptr.flags() & RosinObjMeta::kTokenMask))
          return;
        gptr.free();
        gptr = gptr.next();
      }
    }
  }

  bool full_size(size_t &size) noexcept {
    GenericPtr gptr = *this;
    uint64_t token = gptr.token();

    size += gptr.size();
    if (gptr.is_large()) {
      gptr = gptr.next();
      while (!gptr.null()) {
        if (token != (gptr.flags() & RosinObjMeta::kTokenMask))
          return false;
        size += gptr.size();
        gptr = gptr.next();
      }
    }
    return true;
  }

  bool is_remote() const noexcept {
    return meta_->is_remote();
  }

  bool is_large() const noexcept {
    return meta_->is_large();
  }

  bool is_head() const noexcept {
    return !meta_->is_continue();
  }

  bool set_mutate() noexcept {
    do {
      uint64_t flags = meta_->flags_.au64.load(std::memory_order_acquire);
      
      if (!(flags & RosinObjMeta::kRrefMask))
        return false;
      
      if (flags & (RosinObjMeta::kMutateMask | RosinObjMeta::kEvacuateMask)) {
        cpu_relax();
        continue;
      }

      if (meta_->flags_.au64.compare_exchange_strong(flags, flags | RosinObjMeta::kMutateMask))
        return true;
      
      cpu_relax();
    } while (true);
  }

  void end_mutate() noexcept {
    meta_->flags_.au64 &= ~RosinObjMeta::kMutateMask;
  }

  bool set_evacuate() noexcept {
    return meta_->try_set_evacuate();
  }

  void end_evacuate() noexcept {
    meta_->clr_evacuate();
  }

  bool in_swap_p1() const noexcept {
    return meta_->in_swap_p1();
  }

  bool set_swap_p1() noexcept {
    return meta_->try_set_swap_p1();
  }

  bool in_swap_p2() const noexcept {
    return meta_->in_swap_p2();
  }

  bool set_swap_p2() noexcept {
    return meta_->try_set_swap_p2();
  }

  void wait_swap_end() noexcept {
    meta_->wait_swap_end();
  }

  void end_swap() noexcept {
    meta_->end_swap();
  }

  int hotness() const noexcept {
    return meta_->get_accessed();
  }

  void heat_up() noexcept {
    meta_->try_inc_accessed();
  }

  void cool_down() noexcept {
    meta_->try_dec_accessed();
  }

  GenericPtr *owner() const noexcept {
    return reinterpret_cast<GenericPtr *>(meta_->get_rref());
  }

  void set_owner(const GenericPtr &owner) noexcept {
    meta_->try_set_rref(owner.to_u64());
  }

  GenericPtr head() const noexcept {
    return is_head() 
      ? *this 
      : GenericPtr(reinterpret_cast<void *>(meta_->get_rref()));
  }

  void set_head(const GenericPtr &head) noexcept {
    meta_->try_set_rref(reinterpret_cast<uint64_t>(head.meta_));
  }

  GenericPtr next() const noexcept {
    return GenericPtr(reinterpret_cast<void *>(meta_->get_next()));
  }

  void set_next(const GenericPtr &next) noexcept {
    meta_->set_next(reinterpret_cast<uint64_t>(next.meta_));
  }

  size_t msize() const noexcept {
    return sizeof(RosinObjMeta) + meta_->is_large() * sizeof(uint64_t);
  }

  uint64_t flags() const noexcept {
    return meta_->get_flags();
  }

  uint64_t entry() const noexcept {
    return meta_->get_entry();
  }

  uint8_t *data() const noexcept {
    return reinterpret_cast<uint8_t *>(meta_->get_data());
  }

  void set_data(uint64_t data) noexcept {
    meta_->set_data(data);
  }

  size_t size() const noexcept {
    return meta_->get_size();
  }

  GenericPtr &operator++() noexcept {
    meta_ = reinterpret_cast<RosinObjMeta *>(
      reinterpret_cast<uint8_t *>(meta_) + msize());
    return *this;
  }

  GenericPtr operator++(int) noexcept {
    GenericPtr old(meta_);
    ++(*this);
    return old;
  }

  GenericPtr &operator=(const GenericPtr &gptr) noexcept {
    meta_ = gptr.meta_;
    return *this;
  }

  bool operator==(const GenericPtr &gptr) const noexcept {
    return meta_ == gptr.meta_;
  }

  bool operator!=(const GenericPtr &gptr) const noexcept {
    return !(*this == gptr);
  }

private:
  RosinObjMeta *meta_;
};

class ObjectPtr {
public:
  ObjectPtr();
  ObjectPtr(GenericPtr gptr);

  void init(GenericPtr gptr) noexcept;
  uint64_t to_u64() const noexcept;
  GenericPtr gptr() noexcept;

  bool null() const noexcept;
  void reset() noexcept;

  void free() noexcept;

  bool copy_from(const void *src, size_t size, int64_t offset = 0) noexcept {
    return copy_from_(src, size, offset) == RetCode::Succ;
  }
  bool copy_to(void *dst, size_t size, int64_t offset = 0) noexcept {
    return copy_to_(dst, size, offset) == RetCode::Succ;
  }
  enum class RetCode {
    Fault_Recon = 0,
    Fault_Challenge,
    Fault_Swap,
    Retry,
    Succ,
  };
  RetCode copy_from_(const void *src, size_t size, int64_t offset = 0) noexcept;
  RetCode copy_to_(void *dst, size_t size, int64_t offset = 0) noexcept;

  // bad implementation.
  StorageType get_storage_type() const noexcept;
  size_t data_size_in_segment() const noexcept;
  // not implemented yet!
  bool is_victim() const noexcept;
  void set_victim(bool victim) noexcept;

private:
  GenericPtr gptr_;
};

using RetCode = ObjectPtr::RetCode;

static_assert(sizeof(ObjectPtr) <= sizeof(uint64_t), 
              "ObjectPtr is not correctly aligned!");

uint64_t get_data_from(uint64_t entry) noexcept;

uint64_t trim_remote_bit(uint64_t data) noexcept;

size_t get_size_from(uint64_t entry) noexcept;

uint64_t form_entry(uint64_t data, size_t size) noexcept;

} // namespace rosin

#include "impl/object.ipp"