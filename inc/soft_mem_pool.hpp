#pragma once

#include <memory>
#include <mutex>

#include "base_soft_mem_pool.hpp"
#include "soft_unique_ptr.hpp"
#include "conn_pool.hpp"
#include "resilient_func.hpp"

namespace rosin {

template <typename T, typename... ReconArgs>
class SoftMemPool : public BaseSoftMemPool {
public:
  using ReconFunc = std::function<T(ReconArgs...)>;

  SoftUniquePtr<T, ReconArgs...> new_unique();
  bool alloc_to(size_t size, ObjectPtr *ptr);
  RetCode challenge(T& obj, ObjectPtr &ptr);
  RetCode swap_in(T& obj, ObjectPtr &ptr);
  RetCode reconstruct(T& obj, ReconArgs... args);

private:
  SoftMemPool(std::string name, ReconFunc recon_fun);
  friend class SoftMemPoolManager;

  ReconFunc recon_fun_;
};

class SoftMemPoolManager {
public:
  SoftMemPoolManager() = default;
  ~SoftMemPoolManager();

  size_t num_pools() noexcept;
  template <typename T, typename... ReconArgs>
  bool create_pool(std::string name,
                   typename SoftMemPool<T, ReconArgs...>::ReconFunc recon_fun);
  template <typename T, typename... ReconArgs>
  SoftMemPool<T, ReconArgs...> *get_pool(std::string name);
  bool delete_pool(std::string name);

  static SoftMemPoolManager *global_soft_mem_pool_manager();

private:
  std::mutex mtx_;
  std::unordered_map<std::string, std::unique_ptr<BaseSoftMemPool>> pools_;
};

} // namespace rosin

#include "impl/soft_mem_pool.ipp"