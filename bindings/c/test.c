#include <stdio.h>
#include <unistd.h>

#include <resource_manager.h>
#include <softmem.h>

int main(int argc, char *argv[]) {
  resource_manager_t rmanager = rosin_get_global_manager();
  printf("get rosin resource manager @ %p\n", rmanager);
  bool succ = rosin_create_cache_pool("test");
  cache_pool_t pool;
  pool = rosin_get_cache_pool("test");
  object_ptr_t optr = rosin_alloc_soft(pool, 10);
  sleep(1); // leave some time for rmanager to establish connections.
  return 0;
}