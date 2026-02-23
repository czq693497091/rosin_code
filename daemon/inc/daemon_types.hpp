#pragma once

#include <cstdint>
#include <boost/interprocess/ipc/message_queue.hpp>
#include <boost/interprocess/mapped_region.hpp>
#include <boost/interprocess/permissions.hpp>
#include <boost/interprocess/shared_memory_object.hpp>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <map>
#include <utility>

#include "qpair.hpp"
#include "shm_types.hpp"
#include "utils.hpp"
#include "mem_block.hpp"

namespace rosin {

using SharedMemObj = boost::interprocess::shared_memory_object;
using MsgQueue     = boost::interprocess::message_queue;

enum class ClientStatusCode {
  INIT,
  CONNECTED,
  DISCONNECTED,
};

struct CacheStats {
  uint64_t hits{0};

  uint64_t misses{0};
  double recon_time{0.};
  double penalty{0.};

  double local_access_cost{0.};
  double far_access_cost{0.};

  uint64_t vhits{0};

  double local_perf_gain{0.};
  double far_perf_gain{0.};

  int32_t headroom{0};
};

class Daemon;

class Client {
public:
  Client(Daemon *daemon, uint64_t id_, std::map<StorageType, uint64_t> region_limits);
  ~Client();

  uint64_t id;
  ClientStatusCode status;

  void connect(StorageType st);
  void disconnect();
  bool alloc_region(StorageType st);
  bool overcommit_region(StorageType st);
  bool free_region(int64_t region_id, StorageType st);
  bool update_limit(uint64_t new_limit,StorageType st);
  void set_weight(float weight);
  void set_lat_critical(bool value);
  bool force_reclaim(uint64_t new_limit,StorageType st);
  bool profile_stats();
  bool almost_full(StorageType st) noexcept;

private:
  inline int64_t new_region_id_(StorageType st) noexcept;

  bool alloc_region_(bool overcommit, StorageType st);

  bool enable_far_memory;
  std::mutex tx_mtx_;
  QSingle cq_; // per-client completion queue for the ctrl queue
  QPair txqp_;

  CacheStats stats_;

  Daemon *daemon_;

  std::map<StorageType, uint64_t> region_cnt_map;
  std::map<StorageType, uint64_t> region_limit_map;
  std::map<StorageType, std::map<int64_t, std::shared_ptr<MemBlock>>> regions_map;
  
  float weight_;
  int32_t warmup_ttl_;
  bool lat_critical_;
  bool slown_down;

  friend class Daemon;
};

class Daemon {
public:
  Daemon(const std::string ctrlq_name = kNameCtrlQ);
  ~Daemon();
  void serve();

  static Daemon *get_daemon();

  enum Policy {
    Invalid = -1,
    Static = 0,
    Rosin,
    Rosin,
    CliffHanger,
    RobinHood,
    ExpandOnly,
    NumPolicy,
  };

private:
  int do_connect(const CtrlMsg &msg);
  // int do_far_connect(const CtrlMsg &msg);
  int do_disconnect(const CtrlMsg &msg);
  int do_alloc(const CtrlMsg &msg);
  // int do_cxl_alloc(const CtrlMsg &msg);
  int do_overcommit(const CtrlMsg &msg);
  int do_free(const CtrlMsg &msg);
  int do_update_limit_req(const CtrlMsg &msg);
  int do_set_weight(const CtrlMsg &msg);
  int do_set_lat_critical(const CtrlMsg &msg);

  void charge(int64_t nr_regions, StorageType st = StorageType::LOCAL_DRAM);
  void uncharge(int64_t nr_regions, StorageType st = StorageType::LOCAL_DRAM);
  // void cxl_charge(int64_t nr_regions);
  // void cxl_uncharge(int64_t nr_regions);

  // TODO: 这三个函数需要单独关照一下，虽然换成map但是逻辑不是对的
  void monitor();
  // void local_profiler();
  void local_rebalancer();

  // void far_profiler();
  void far_rebalancer();

  void profiler();
  void _rebalancer(StorageType st);

  void on_mem_shrink(StorageType st);
  void on_mem_expand(StorageType st);
  void on_mem_rebalance(StorageType st);
  void on_mem_rebalance_cliffhanger(StorageType st);


  void invoke_rebalancer(StorageType st, int nr_active_clients);
  void pre_process_perf_gain(std::vector<std::shared_ptr<Client>> &candidates);
  void keep_min_regions(std::vector<int64_t> &plans, std::vector<std::shared_ptr<Client>> clients);

  double get_perf_gain(std::shared_ptr<rosin::Client> &client, StorageType st);


  enum class MemStatus {
    NORMAL,
    NEED_SHRINK,
    NEED_EXPAND,
    NEED_REBALANCE
  } status_[2];
  std::mutex rbl_mtx_;
  std::condition_variable rbl_cv_[2];

  bool terminated_;
  Policy policy;
  std::shared_ptr<std::thread> monitor_;
  std::shared_ptr<std::thread> profiler_;
  std::shared_ptr<std::thread> local_rebalancer_;

  // std::shared_ptr<std::thread> far_profiler_;
  std::shared_ptr<std::thread> far_rebalancer_;


  const std::string ctrlq_name_;
  QSingle ctrlq_;
  std::mutex mtx_;
  std::map<uint64_t, std::shared_ptr<Client>> clients_;

  /** Client shared resources */
  std::shared_ptr<MemBlockFactories> region_allocator_;

  // local_dram
  std::atomic_int_fast64_t region_cnt_;
  uint64_t region_limit_;
  int num_connected_clients;

  // cxl_dram
  // std::atomic_int_fast64_t cxl_region_cnt_;
  // uint64_t cxl_region_limit_;

  std::map<StorageType, std::atomic_int_fast64_t> region_cnt_map; // k: resource_type, v: 
  std::map<StorageType, uint64_t> region_limit_map;

  std::map<StorageType, uint64_t> region_init_map;

  // For simluation
  constexpr static uint64_t kInitRegions = (100ull << 20) / kRegionSize;// 100MB = 50 regions
  constexpr static uint64_t kMaxRegions = (100ull << 30) / kRegionSize; // 100GB = 51200 regions

  constexpr static uint64_t kFarInitRegions = (100ull << 20) / kRegionSize;
  constexpr static uint64_t kFarMaxRegions = (100ull << 30) / kRegionSize;
  friend class Client;
};

namespace utils {

uint64_t check_sys_avail_mem();
uint64_t check_file_avail_mem(StorageType st = StorageType::LOCAL_DRAM);
// uint64_t check_file_cxl_avail_mem();

Daemon::Policy check_policy();

constexpr static char kMemoryCfgFile[] = "config/mem.config";
constexpr static char kPolicyCfgFile[] = "config/policy.config";
constexpr static char kCXLMemoryCfgFile[] = "config/cxl_mem.config";
constexpr static char kFarMemoryCfgFile[] = "config/far_mem.config";

} // namespace utils

} // namespace rosin

#include "impl/daemon_types.ipp"