#include "wt_internal.h"

#include "rosin/cache_pool.h"
// [Rosin]
#include "resource_manager.h"
#include "cache_manager.h"

void
rosin_runtime_init(WT_SESSION_IMPL *session)
{
    resource_manager_t manager = rosin_get_global_manager();
    cache_pool_t pool = rosin_get_global_cache_pool();
    rosin_pool_update_limit(pool, 5ull * 1024 * 1024 * 1024); // GB
    rosin_pool_set_weight(pool, 10);
    // rosin_pool_set_construct_func(pool, __construct_from_disk);

    fprintf(stderr, "get rosin global manager @ %p, global cache pool @ %p\n", manager, pool);
    if (__wt_log_printf(
          session, "get rosin global manager @ %p, global cache pool @ %p\n", manager, pool)) {
        ;
    }
}

void
rosin_runtime_destroy(WT_SESSION_IMPL *session)
{
    resource_manager_t manager = rosin_get_global_manager();
    cache_pool_t pool = rosin_get_global_cache_pool();
    // rosin_pool_set_construct_func(pool, NULL);
    fprintf(stderr, "going to destroy rosin global manager @ %p, global cache pool @ %p\n", manager,
      pool);
    if (__wt_log_printf(session,
          "going to destroy rosin global manager @ %p, global cache pool @ %p\n", manager, pool)) {
        ;
    }
}
