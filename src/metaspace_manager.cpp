#include "metaspace_manager.hpp"

namespace rosin {

PtrBumpAllocator MetaSpaceManager::alloc(int32_t level) {
  level = std::min<int>(level, kNumLevels - 1);
  MetaChunkPtr meta_chunk = freelist_[level].pop_front();
  if (!meta_chunk)
    meta_chunk = std::make_unique<MetaChunk>(lut_[level]);
  assert(meta_chunk);
  PtrBumpAllocator pba = meta_chunk->to_pba();
  assert(meta_chunk->idle());
  return pba;
}

void MetaSpaceManager::free(PtrBumpAllocators &pbas) {
  int level = 0;
  for (auto it = pbas.begin(); it != pbas.end(); ++it) {
    MetaChunkPtr meta_chunk = std::make_unique<MetaChunk>(*it);
    meta_chunk->flush();
    freelist_[level].push_back(std::move(meta_chunk));
    level = std::min<int>(level + 1, kNumLevels - 1);
  }
}

std::shared_ptr<MetaSpaceManager> 
MetaSpaceManager::global_manager_shared_ptr() {
  static std::mutex mtx_;
  static std::shared_ptr<MetaSpaceManager> mmanager_;

  if (LIKELY(mmanager_.get() != nullptr))
    return mmanager_;
  std::unique_lock<std::mutex> ul(mtx_);
  if (UNLIKELY(mmanager_.get() != nullptr))
    return mmanager_;
  mmanager_ = std::make_shared<MetaSpaceManager>(nullptr);
  return mmanager_;
}

MetaSpaceManager *MetaSpaceManager::global_manager() {
  return global_manager_shared_ptr().get();
}

} // namespace rosin