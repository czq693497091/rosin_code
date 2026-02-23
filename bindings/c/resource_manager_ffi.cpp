#include "resource_manager.h"
#include "../../inc/resource_manager.hpp"

resource_manager_t rosin_get_global_manager(void) {
  return rosin::ResourceManager::global_manager();
};
