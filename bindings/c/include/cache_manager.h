#ifndef __MIDAS_CACHE_MANAGER_H__
#define __MIDAS_CACHE_MANAGER_H__

#include <stdbool.h>

#include "rosin_utils.h"
#include "softmem.h"
#include "../inc/shm_types.hpp"

// #include "../.."

#ifdef __cplusplus
extern "C" {
#endif

typedef void *cache_pool_t;

bool rosin_create_cache_pool(const char name[]);
bool rosin_delete_cache_pool(const char name[]);
cache_pool_t rosin_get_cache_pool(const char name[]);
cache_pool_t rosin_get_global_cache_pool(void);
int rosin_pool_update_limit(cache_pool_t pool, uint64_t limit_in_bytes);
int rosin_pool_set_weight(cache_pool_t pool, float weight);

typedef int (*rosin_construct_func_t)(void *arg);

void rosin_pool_set_construct_func(cache_pool_t pool,
                                   rosin_construct_func_t callback);
bool rosin_pool_get_construct_func(cache_pool_t pool);
int rosin_pool_construct(cache_pool_t pool, void *arg);

void rosin_inc_cache_hit(cache_pool_t pool, StorageType st);
void rosin_inc_cache_miss(cache_pool_t pool);
void rosin_inc_cache_victim_hit(cache_pool_t pool, object_ptr_t optr);
void rosin_record_miss_penalty(cache_pool_t pool, uint64_t cycles,
                               uint64_t bytes);

#ifdef __cplusplus
}
#endif

#endif // __MIDAS_CACHE_MANAGER_H__