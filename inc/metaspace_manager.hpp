#pragma once

#include "meta_chunk.hpp"
#include "object.hpp"

namespace rosin {

class BaseSoftMemPool; // defined in base_soft_mem_pool.hpp

class MetaSpaceManager {
public:
  constexpr static int32_t kNumLevels = 3;

  MetaSpaceManager(BaseSoftMemPool *pool)
    : pool_(pool), lut_{72, 1008, 7128} {}
  ~MetaSpaceManager() = default;

  PtrBumpAllocator alloc(int32_t level);
  void free(PtrBumpAllocators &pbas);

  inline void fix_by_obj(size_t obj_size) noexcept {
    obj_size = round_up_to_align(obj_size, kWordSize);
    int supplement = obj_size > kSmallObjThreshold;
    size_t size = 
      (supplement + kLogSegmentSize / obj_size + supplement) * 
      (sizeof(RosinObjMeta) + supplement * sizeof(uint64_t));
    for (int i = 0; i < kNumLevels; ++i)
      lut_[i] = size;
  }

  static std::shared_ptr<MetaSpaceManager> global_manager_shared_ptr();
  static MetaSpaceManager *global_manager();
  
private:
  BaseSoftMemPool *pool_;

  MetaChunkList freelist_[kNumLevels];
  size_t lut_[kNumLevels];
};

} // namespace rosin