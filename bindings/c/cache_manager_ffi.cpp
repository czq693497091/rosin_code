#include "cache_manager.h"
#include "../../inc/cache_manager.hpp"

bool rosin_create_cache_pool(const char name[]) {
  auto c_mgr = rosin::CacheManager::global_cache_manager();
  return c_mgr->create_pool(name);
}

bool rosin_delete_cache_pool(const char name[]) {
  auto c_mgr = rosin::CacheManager::global_cache_manager();
  return c_mgr->delete_pool(name);
}

cache_pool_t rosin_get_cache_pool(const char name[]) {
  auto c_mgr = rosin::CacheManager::global_cache_manager();
  return c_mgr->get_pool(name);
}

cache_pool_t rosin_get_global_cache_pool(void) {
  return rosin::CachePool::global_cache_pool();
}

void rosin_pool_set_construct_func(cache_pool_t pool,
                                   rosin_construct_func_t callback) {
  auto pool_ = reinterpret_cast<rosin::CachePool *>(pool);
  if (pool_)
    pool_->set_construct_func(callback);
}

bool rosin_pool_has_construct_func(cache_pool_t pool) {
  auto pool_ = reinterpret_cast<rosin::CachePool *>(pool);
  if (!pool_)
    return false;
  return (bool)pool_->get_construct_func();
}

int rosin_pool_construct(cache_pool_t pool, void *arg) {
  auto pool_ = reinterpret_cast<rosin::CachePool *>(pool);
  if (!pool_)
    return -1;
  return pool_->construct(arg);
}

int rosin_pool_update_limit(cache_pool_t pool, uint64_t limit_in_bytes) {
  auto pool_ = reinterpret_cast<rosin::CachePool *>(pool);
  if (!pool_)
    return -1;
  pool_->update_limit(limit_in_bytes);
  return 0;
}

int rosin_pool_set_weight(cache_pool_t pool, float weight) {
  auto pool_ = reinterpret_cast<rosin::CachePool *>(pool);
  if (!pool_)
    return -1;
  pool_->set_weight(weight);
  return 0;
}

// TODO: rosin_inc_cache_hit暂时无法确认inc_cache_hit到底增加的是哪个存储介质的hit，wiredriger中使用了该API
void rosin_inc_cache_hit(cache_pool_t pool, StorageType st) {
  auto pool_ = reinterpret_cast<rosin::CachePool *>(pool);
  if (pool_)
    pool_->inc_cache_hit();
}
// TODO: rosin_inc_cache_miss暂时无法确认inc_cache_hit到底增加的是哪个存储介质的hit，wiredriger中使用了该API
void rosin_inc_cache_miss(cache_pool_t pool) {
  auto pool_ = reinterpret_cast<rosin::CachePool *>(pool);
  if (pool_)
    pool_->inc_cache_miss();
}

void rosin_inc_cache_victim_hit(cache_pool_t pool, object_ptr_t optr) {
  auto pool_ = reinterpret_cast<rosin::CachePool *>(pool);
  auto optr_ = reinterpret_cast<rosin::ObjectPtr *>(optr);
  if (pool_)
    pool_->inc_cache_victim_hit(optr_);
}

void rosin_record_miss_penalty(cache_pool_t pool, uint64_t cycles,
                               uint64_t bytes) {
  auto pool_ = reinterpret_cast<rosin::CachePool *>(pool);
  assert(pool_);
  if (pool_)
    pool_->record_miss_penalty(cycles, bytes);
}
