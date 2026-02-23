#pragma once

namespace rosin {

inline CachePool::CachePool(std::string name, ConstructFunc construct_func, bool _enable_far_memory) : construct_(construct_func) {
  name_ = name;
  
  enable_far_memory = _enable_far_memory;
  gc_thresholds[0] = 0.85;
  gc_thresholds[1] = 0.95;
  gc_thresholds[2] = 0.99;

  vcache_ = std::make_unique<VictimCache>(kVCacheSizeLimit, kVCacheCountLimit);
  rmanager_ = std::make_shared<ResourceManager>(this);
  mmanager_ = std::make_shared<MetaSpaceManager>(this);
  allocator_ = std::make_shared<LogAllocator>(this, rmanager_, mmanager_);
  evacuator_ = std::make_unique<Evacuator>(this, rmanager_, allocator_);

  // for (auto it: ST_MAP){
  //   _stats_map[it.first] = std::make_unique<CacheStats>();
  // }

  // NOTE: we can not initialize metaspace manager here.
  //       since we have no information about object.
}

inline CachePool::~CachePool() {
  // MIDAS_LOG_PRINTF(kInfo, "~CachePool\n");
}

inline CachePool *CachePool::global_cache_pool() {
  static std::mutex mtx_;
  static CachePool *pool_ = nullptr;
  if (pool_)
    return pool_;
  std::unique_lock<std::mutex> ul(mtx_);
  if (pool_)
    return pool_;
  ul.unlock();
  auto cache_mgr = CacheManager::global_cache_manager();
  if (!cache_mgr)
    return nullptr;
  auto pool = cache_mgr->get_pool(CacheManager::default_pool_name);
  if (pool)
    return pool;
  else if (!cache_mgr->create_pool(CacheManager::default_pool_name))
    return nullptr;
  ul.lock();
  pool_ = cache_mgr->get_pool(CacheManager::default_pool_name);
  return pool_;
}

inline void CachePool::set_construct_func(ConstructFunc callback) {
  if (construct_)
    MIDAS_LOG(kWarning) << "Cache pool " << name_
                        << " has already set its construct callback";
  else
    construct_ = callback;
}

inline ConstructFunc CachePool::get_construct_func() const noexcept {
  return construct_;
}

inline int CachePool::construct(void *arg) { return construct_(arg); };

inline void CachePool::construct_stt(ConstructPlug &plug) noexcept {
  plug.reset();
  plug.stt_cycles = Time::get_cycles_stt();
}


inline void CachePool::construct_end(ConstructPlug &plug) noexcept {
  plug.end_cycles = Time::get_cycles_end();
  auto cycles = plug.end_cycles - plug.stt_cycles;
  if (plug.bytes && cycles) // 每次重建都会有这么个东西，标记开销，假设重建的内容都在本地内存，就没问题
    record_miss_penalty(cycles, plug.bytes);
}

inline void CachePool::construct_add(uint64_t bytes,
                                     ConstructPlug &plug) noexcept {
  plug.bytes += bytes;
}

inline bool CachePool::alloc_to(size_t size, ObjectPtr *dst) {
  return allocator_->alloc_to(size, dst);
}

inline bool CachePool::free(ObjectPtr &ptr) {
  if (ptr.is_victim())
    vcache_->remove(&ptr);
  return allocator_->free(ptr);
}


inline CacheManager::~CacheManager() {
  terminated_ = true;
  if (profiler_)
    profiler_->join();
  pools_.clear();
}

inline CachePool *CacheManager::get_pool(std::string name) {
  std::unique_lock<std::mutex> ul(mtx_);
  auto found = pools_.find(name);
  if (found == pools_.cend())
    return nullptr;
  return found->second.get();
}

inline size_t CacheManager::num_pools() const noexcept { return pools_.size(); }

inline CacheManager *CacheManager::global_cache_manager() {
  static std::mutex mtx_;
  static std::unique_ptr<CacheManager> manager_;

  if (manager_.get())
    return manager_.get();
  std::unique_lock<std::mutex> ul(mtx_);
  if (manager_.get())
    return manager_.get();
  manager_ = std::make_unique<CacheManager>();
  return manager_.get();
}

} // namespace rosin