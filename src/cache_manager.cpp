#include <chrono>

#include "cache_manager.hpp"
#include "conn_pool.hpp"
#include "sig_handler.hpp"
#include "utils.hpp"

namespace rosin {

RetCode CachePool::challenge(ObjectPtr& ptr, size_t size) {
  RetCode ret;
  void *obj = nullptr;

  GenericPtr gptr = ptr.gptr();
  if (!gptr.in_swap_p1())
    return RetCode::Fault_Swap;
  
  obj = malloc(size);

  if (!gptr.is_large()) {
    if (!rmemcpy(obj, gptr.data(), size)) {
      ret = RetCode::Fault_Swap;
      goto failed;
    }
  } else {
    uint64_t token = gptr.token();
    GenericPtr curr = gptr;
    uint8_t *dst = reinterpret_cast<uint8_t *>(obj);
    size_t remaining_size = size;

    // read head obj
    if (!curr.is_valid()) {
      gptr.free_all();
      ret = RetCode::Fault_Recon;
      goto failed;
    }
    ssize_t copy_size = std::min<ssize_t>(curr.size(), remaining_size);
    if (!rmemcpy(dst, curr.data(), copy_size)) {
      ret = RetCode::Fault_Swap;
      goto failed;
    }
    dst += copy_size;
    remaining_size -= copy_size;
    curr = curr.next();

    // read contd objs
    while (remaining_size > 0) {
      if (curr.null() || (curr.flags() & RosinObjMeta::kTokenMask) != token) {
        gptr.free_all();
        ret = RetCode::Fault_Recon;
        goto failed;
      }
      copy_size = std::min<ssize_t>(curr.size(), remaining_size);
      if (!rmemcpy(dst, curr.data(), copy_size)) {
        ret = RetCode::Fault_Swap;
        goto failed;
      }
      dst += copy_size;
      remaining_size -= copy_size;
      curr = curr.next();
    }
  }

  gptr.free_all();
  allocator_->alloc_to(size, &ptr);
  ret = ptr.copy_from_(obj, size);
  if (obj) ::free(obj);
  return ret;
  
failed:
  if (obj) ::free(obj);
  return ret;
}

RetCode CachePool::swap_in(ObjectPtr& ptr, size_t size) {
  RetCode ret;
  void *obj = nullptr;

  GenericPtr gptr = ptr.gptr();
  if (gptr.in_swap_p2())
    gptr.wait_swap_end();
  
  if (!gptr.set_mutate())
    return RetCode::Fault_Recon;

  if (!gptr.is_remote())
    return RetCode::Retry;
  
  obj = malloc(size);

  auto ctx = get_conncontext(false);
  if (!gptr.is_large()) {
    uint64_t data = reinterpret_cast<uint64_t>(gptr.data());
    if (!(data & (RosinObjMeta::kRemoteMask << kWordShift)))
      goto failed;
    auto addr = trim_remote_bit(data);
    if (!ctx->read(obj, addr, size, 0))
      goto failed;
  } else {
    uint64_t token = gptr.token();
    GenericPtr curr = gptr;
    uint8_t *dst = reinterpret_cast<uint8_t *>(obj);
    size_t remaining_size = size;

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
  allocator_->alloc_to(size, &ptr);
  ret = ptr.copy_from_(obj, size);
  gptr.end_mutate();
  if (obj) ::free(obj);
  return ret;

failed:
  gptr.free_all();
  gptr.end_mutate();
  if (obj) ::free(obj);
  return RetCode::Fault_Recon;
}

CacheManager::CacheManager() : terminated_(false), profiler_(nullptr) {
  // assert(create_pool(default_pool_name));
  auto sig_handler = SigHandler::global_sighandler();
  sig_handler->init();
}

// 这个函数实际都没有被执行过
StatsMsg CacheManager::profile_pools() {
  StatsMsg stats{0};
  std::unique_lock<std::mutex> ul(mtx_);
  for (auto& [_, pool] : pools_) {
    uint64_t curr_ts = Time::get_us_stt();
    uint64_t prev_ts = pool->stats.timestamp;
    if (pool->stats.hits || pool->stats.misses) {
      pool->profile_stats(&stats);
    }
    pool->stats.reset();
    pool->stats.timestamp = curr_ts;
  }
  ul.unlock();
  return stats;
}

bool CacheManager::create_pool(std::string name, ConstructFunc construct, bool enable_far_memory) {
  std::unique_lock<std::mutex> ul(mtx_);
  if (pools_.find(name) != pools_.cend()) {
    MIDAS_LOG(kError) << "CachePool " << name << " has already been created!";
    return false;
  }
  auto pool = std::make_unique<CachePool>(name, construct, enable_far_memory);
  MIDAS_LOG(kInfo) << "Create cache pool " << name;
  pools_[name] = std::move(pool);
  return true;
}

bool CacheManager::delete_pool(std::string name) {
  std::unique_lock<std::mutex> ul(mtx_);
  if (pools_.find(name) == pools_.cend()) {
    MIDAS_LOG(kError) << "CachePool " << name << " has already been deleted!";
    return false;
  }
  pools_.erase(name);
  return true;
}
}  // namespace rosin