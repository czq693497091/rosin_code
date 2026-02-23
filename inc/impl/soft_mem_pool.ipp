#pragma once

namespace rosin {

template <typename T, typename... ReconArgs>
SoftMemPool<T, ReconArgs...>::SoftMemPool(std::string name, ReconFunc recon_fun)
  : recon_fun_(recon_fun) {
  name_ = name;
  
  enable_far_memory = true;
  gc_thresholds[0] = 0.85;
  gc_thresholds[1] = 0.95;
  gc_thresholds[2] = 0.99;

  vcache_ = std::make_unique<VictimCache>(kVCacheSizeLimit, kVCacheCountLimit);
  rmanager_ = std::make_shared<ResourceManager>(this);
  mmanager_ = std::make_shared<MetaSpaceManager>(this);
  allocator_ = std::make_shared<LogAllocator>(this, rmanager_, mmanager_);
  evacuator_ = std::make_unique<Evacuator>(this, rmanager_, allocator_);
  
  // initialize metaspace manager here.
  mmanager_->fix_by_obj(sizeof(T));
}

template <typename T, typename... ReconArgs>
SoftUniquePtr<T, ReconArgs...> SoftMemPool<T, ReconArgs...>::new_unique() {
  return SoftUniquePtr<T, ReconArgs...>(this);
}

template <typename T, typename... ReconArgs>
RetCode SoftMemPool<T, ReconArgs...>::challenge(T &obj, ObjectPtr &ptr) {
  GenericPtr gptr = ptr.gptr();
  if (!gptr.in_swap_p1())
    return RetCode::Fault_Swap;
  
  if (!gptr.is_large()) {
    if (!rmemcpy(&obj, gptr.data(), sizeof(T)))
      return RetCode::Fault_Swap;
  } else {
    uint64_t token = gptr.token();
    GenericPtr curr = gptr;
    uint8_t *dst = reinterpret_cast<uint8_t *>(&obj);
    size_t remaining_size = sizeof(T);

    // read head obj
    if (!curr.is_valid()) {
      gptr.free_all();
      return RetCode::Fault_Recon;
    }
    ssize_t copy_size = std::min<ssize_t>(curr.size(), remaining_size);
    if (!rmemcpy(dst, curr.data(), copy_size))
      return RetCode::Fault_Swap;
    dst += copy_size;
    remaining_size -= copy_size;
    curr = curr.next();

    // read contd objs
    while (remaining_size > 0) {
      if (curr.null() || (curr.flags() & RosinObjMeta::kTokenMask) != token) {
        gptr.free_all();
        return RetCode::Fault_Recon;
      }
      copy_size = std::min<ssize_t>(curr.size(), remaining_size);
      if (!rmemcpy(dst, curr.data(), copy_size))
        return RetCode::Fault_Swap;
      dst += copy_size;
      remaining_size -= copy_size;
      curr = curr.next();
    }
  }

  gptr.free_all();
  allocator_->alloc_to(sizeof(T), &ptr);
  return ptr.copy_from_(&obj, sizeof(T));
}

template <typename T, typename... ReconArgs>
RetCode SoftMemPool<T, ReconArgs...>::swap_in(T &obj, ObjectPtr &ptr) {
  GenericPtr gptr = ptr.gptr();
  if (gptr.in_swap_p2())
    gptr.wait_swap_end();

  if (!gptr.set_mutate())
    return RetCode::Fault_Recon;
  
  if (!gptr.is_remote())
    return RetCode::Retry;
  
  auto ctx = get_conncontext(false);
  if (!gptr.is_large()) {
    uint64_t data = reinterpret_cast<uint64_t>(gptr.data());
    if (!(data & (RosinObjMeta::kRemoteMask << kWordShift)))
      goto failed;
    auto addr = trim_remote_bit(data);
    if (!ctx->read(&obj, addr, sizeof(T), 0))
      goto failed;
  } else {
    uint64_t token = gptr.token();
    GenericPtr curr = gptr;
    uint8_t *dst = reinterpret_cast<uint8_t *>(&obj);
    size_t remaining_size = sizeof(T);

    if (!curr.is_valid())
      goto failed;
    ssize_t copy_size = std::min<ssize_t>(curr.size(), remaining_size);
    uint64_t data = reinterpret_cast<uint64_t>(curr.data());
    if (!(data & (RosinObjMeta::kRemoteMask << kWordShift)))
      goto failed;
    auto addr = trim_remote_bit(data);
    if (!ctx->read(dst, addr, copy_size, 0))
      goto failed;
    dst += copy_size;
    remaining_size -= copy_size;
    curr = curr.next();

    while (remaining_size > 0) {
      if (curr.null() || (curr.flags() & RosinObjMeta::kTokenMask) != token)
        goto failed;
      copy_size = std::min<ssize_t>(curr.size(), remaining_size);
      data = reinterpret_cast<uint64_t>(curr.data());
      if (!(data & (RosinObjMeta::kRemoteMask << kWordShift)))
        goto failed;
      addr = trim_remote_bit(data);
      if (!ctx->read(dst, addr, copy_size, 0))
        goto failed;
      dst += copy_size;
      remaining_size -= copy_size;
      curr = curr.next();
    }
  }

  gptr.free_all();
  allocator_->alloc_to(sizeof(T), &ptr);
  gptr.end_mutate();
  return ptr.copy_from_(&obj, sizeof(T));

failed:
  gptr.free_all();
  gptr.end_mutate();
  return RetCode::Fault_Recon;
}

template <typename T, typename... ReconArgs>
RetCode SoftMemPool<T, ReconArgs...>::reconstruct(T& obj, ReconArgs... args) {
  auto stt = Time::get_cycles_stt();
  obj = recon_fun_(args...);
  auto end = Time::get_cycles_end();
  record_miss_penalty(end - stt, sizeof(T));
  return RetCode::Succ;
}

template <typename T, typename... ReconArgs>
bool SoftMemPool<T, ReconArgs...>::alloc_to(size_t size, ObjectPtr *ptr) {
  return allocator_->alloc_to(size, ptr);
}

SoftMemPoolManager::~SoftMemPoolManager() { pools_.clear(); };

inline size_t SoftMemPoolManager::num_pools() noexcept {
  std::unique_lock<std::mutex> ul(mtx_);
  return pools_.size();
}

template <typename T, typename... ReconArgs>
bool SoftMemPoolManager::create_pool(
    std::string name,
    typename SoftMemPool<T, ReconArgs...>::ReconFunc recon_fun) {
  std::unique_lock<std::mutex> ul(mtx_);
  if (pools_.find(name) != pools_.cend()) {
    MIDAS_LOG(kError) << "SoftMemPool " << name << " has already been created!";
    return false;
  }
  auto pool = new SoftMemPool<T, ReconArgs...>(name, recon_fun);
  pools_[name] = std::unique_ptr<SoftMemPool<T, ReconArgs...>>(pool);
  return true;
}

template <typename T, typename... ReconArgs>
SoftMemPool<T, ReconArgs...> *SoftMemPoolManager::get_pool(std::string name) {
  std::unique_lock<std::mutex> ul(mtx_);
  auto it = pools_.find(name);
  if (it == pools_.cend()) {
    MIDAS_LOG(kError) << "SoftMemPool " << name << " does not exist!";
    return nullptr;
  }
  return dynamic_cast<SoftMemPool<T, ReconArgs...> *>(it->second.get());
}

bool SoftMemPoolManager::delete_pool(std::string name) {
  std::unique_lock<std::mutex> ul(mtx_);
  auto it = pools_.find(name);
  if (it == pools_.cend()) {
    MIDAS_LOG(kError) << "SoftMemPool " << name << " does not exist!";
    return false;
  }
  pools_.erase(it);
  MIDAS_LOG(kInfo) << "SoftMemPool " << name << " has been deleted!";
  return true;
}

inline SoftMemPoolManager *SoftMemPoolManager::global_soft_mem_pool_manager() {
  static std::mutex mtx_;
  static std::unique_ptr<SoftMemPoolManager> manager_;

  if (manager_.get())
    return manager_.get();
  std::unique_lock<std::mutex> ul(mtx_);
  if (manager_.get())
    return manager_.get();
  manager_ = std::make_unique<SoftMemPoolManager>();
  return manager_.get();
}

} // namespace rosin