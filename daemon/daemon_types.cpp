#include <sys/sysinfo.h>
#include <atomic>
#include <boost/interprocess/exceptions.hpp>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <future>
#include <memory>
#include <mutex>
#include <thread>

#include "cxl_op.hpp"
#include "inc/daemon_types.hpp"
#include "logging.hpp"
#include "qpair.hpp"
#include "shm_types.hpp"
#include "utils.hpp"

namespace rosin {

/** Global control flags */
/* by default set to "false" and Rosin deamon will automatically detect system
 * avail memory. Set it to "true" to simulate memory pressure by arbitrarily
 * update the memory cfg file. */
constexpr static bool kEnableMemPressureSimu = true;
constexpr static bool kEnableDynamicRebalance = true;
constexpr static Daemon::Policy kDefaultPolicy = Daemon::Policy::Rosin;
// WARNING: two flags below should always be enabled to adapt clients' memory
// usage to the amount of server's idle memory
constexpr static bool kEnableProfiler = true;
constexpr static bool kEnableRebalancer = true;
/** Monitor related */
constexpr static uint32_t kMonitorInteral = 1;  // in seconds
/** Profiler related */
constexpr static float kPerfZeroThresh = 1;
constexpr static uint32_t kProfInterval = 5;  // in seconds
constexpr static float KProfWDecay = 0.3;
/** Rebalancer related */
constexpr static float kExpandFactor = 0.5;
constexpr static uint32_t kMaxExpandThresh = 128;
constexpr static int32_t kWarmupRounds = 2;
/** Server related */
// constexpr static uint32_t kAliveTimeout = 3;   // in seconds
constexpr static uint32_t kAliveTimeout = 6000;  // in seconds

constexpr static uint32_t kDaemonReclaimTimeout = 5;  // in seconds
constexpr static uint32_t kServeTimeout = 1;          // in seconds

/** Region type control */
constexpr static bool kEnableFar = true;

constexpr static uint32_t kAppMinRegoions = 128;
/** Client */
Client::Client(Daemon* daemon,
               uint64_t id_,
               std::map<StorageType, uint64_t> region_limit_map_)
    : daemon_(daemon),
      status(ClientStatusCode::INIT),
      id(id_),
      region_limit_map(region_limit_map_),
      weight_(1),
      warmup_ttl_(0),
      lat_critical_(false),
      cq_(utils::get_ackq_name(kNameCtrlQ, id), false),
      txqp_(std::to_string(id), false),
      slown_down(false),
      enable_far_memory(false) {
  for (auto it : ST_MAP) {
    region_cnt_map[it.first] = 0;
    regions_map[it.first] = std::map<int64_t, std::shared_ptr<MemBlock>>();
  }

  for (auto it : ST_MAP) {
    daemon_->charge(region_limit_map[it.first], it.first);
  }
}

Client::~Client() {
  MIDAS_LOG_PRINTF(kInfo, "~Client %lu destroy\n", id);
  for (auto it : ST_MAP)
    daemon_->uncharge(region_limit_map[it.first], it.first);
  cq_.destroy();
  txqp_.destroy();
}

void Client::connect(StorageType st) {
  uint64_t limit = region_limit_map[st];
  MIDAS_LOG(kDebug) << "send the connect info: " << region_limit_map[st];
  CtrlMsg ack{.op = CtrlOpCode::CONNECT,
              .ret = CtrlRetCode::CONN_SUCC,
              .mmsg{.st = st, .size = limit * kRegionSize}};
  cq_.send(&ack, sizeof(ack));
  status = ClientStatusCode::CONNECTED;
}

void Client::disconnect() {
  status = ClientStatusCode::DISCONNECTED;
  CtrlMsg ret_msg{.op = CtrlOpCode::DISCONNECT, .ret = CtrlRetCode::CONN_SUCC};
  cq_.send(&ret_msg, sizeof(ret_msg));
}
/** @overcommit: evacuator might request several overcommitted regions for
 *    temporary usages. It will soon return more regions back.
 */
bool Client::alloc_region_(bool overcommit, StorageType st) {
  CtrlRetCode ret = CtrlRetCode::MEM_FAIL;
  MemMsg mm;

  if (overcommit || region_cnt_map[st] < region_limit_map[st]) {
    int64_t region_id = new_region_id_(st);
    const std::string region_name = utils::get_region_name(id, region_id, st);

    auto& st_regions = regions_map[st];
    if (st_regions.find(region_id) == st_regions.cend()) {
      auto region = daemon_->region_allocator_->build(st, region_name.c_str(),
                                                      kRegionSize);
      st_regions[region_id] = std::shared_ptr<MemBlock>(region);
      region_cnt_map[st]++;

      auto tmp = region->addr();
      ret = CtrlRetCode::MEM_SUCC;
      mm.region_id = region_id;
      mm.st = region->type();
      mm.adv_addr = region->addr();
      mm.rkey = region->rkey();

      MIDAS_LOG(kDebug) << "Client " << id << " allocated region " << region_id
                        << ", type: " << (int)mm.st;
      MIDAS_LOG_PRINTF(kDebug, "adv_addr: %lx, rkey: %d\n", mm.adv_addr,
                       mm.rkey);

    } else {
      /* region has already existed */
      MIDAS_LOG(kError) << "Client " << id << " has already allocated region "
                        << region_id;

      ret = CtrlRetCode::MEM_FAIL;
    }
  }

  CtrlMsg ret_msg{.op = CtrlOpCode::ALLOC, .ret = ret, .mmsg = mm};
  cq_.send(&ret_msg, sizeof(ret_msg));
  return ret == CtrlRetCode::MEM_SUCC;
}

bool Client::free_region(int64_t region_id, StorageType st) {
  CtrlRetCode ret = CtrlRetCode::MEM_FAIL;
  MemMsg mm;
  int64_t actual_size;

  auto& st_regions = regions_map[st];
  auto region_iter = st_regions.find(region_id);
  if (region_iter != st_regions.end()) {
    /* Successfully find the region to be freed */
    actual_size = region_iter->second->size();
    st_regions.erase(
        region_id);  // client的regions (map) 记录了所有已经分配的region
    region_cnt_map[st]--;

    ret = CtrlRetCode::MEM_SUCC;
    mm.region_id = region_id;
    mm.size = actual_size;
  } else {
    /* Failed to find corresponding region */
    MIDAS_LOG(kError) << "Client " << id << " doesn't have region "
                      << region_id;
    ret = CtrlRetCode::MEM_FAIL;
  }
  // MIDAS_LOG(kDebug) << "send free msg";
  CtrlMsg ack{.op = CtrlOpCode::FREE, .ret = ret, .mmsg = mm};
  cq_.send(&ack, sizeof(ack));
  // MIDAS_LOG(kDebug) << "msg send over";
  return ret == CtrlRetCode::MEM_SUCC;
}

void Client::set_weight(float weight) {
  weight_ = weight;
  MIDAS_LOG(kInfo) << "Client " << id << " set weight to " << weight_;
}

void Client::set_lat_critical(bool value) {
  lat_critical_ = value;
  MIDAS_LOG(kInfo) << "Client " << id << " set lat_critical to "
                   << lat_critical_;
}

bool Client::update_limit(uint64_t new_limit, StorageType st) {
  if (new_limit + kForceReclaimThresh < region_limit_map[st])
    return force_reclaim(new_limit, st);
  if (new_limit == region_limit_map[st])
    return true;
  daemon_->charge(new_limit - region_limit_map[st], st);
  region_limit_map[st] = new_limit;

  std::unique_lock<std::mutex> ul(tx_mtx_);
  CtrlMsg msg{.op = CtrlOpCode::UPDLIMIT,
              .ret = CtrlRetCode::MEM_FAIL,
              .mmsg{.st = st, .size = region_limit_map[st]}};
  txqp_.send(&msg, sizeof(msg));
  CtrlMsg ack;
  if (txqp_.timed_recv(&ack, sizeof(ack), kDaemonReclaimTimeout) != 0) {
    MIDAS_LOG(kError) << "Client " << id << " timed out!";
    return false;
  }
  if (ack.mmsg.size != region_cnt_map[st]) {
    MIDAS_LOG(kError) << ack.mmsg.size << " != " << region_cnt_map[st];
  }
  // assert(ack.mmsg.size <= region_cnt_map[st]);
  if (ack.ret != CtrlRetCode::MEM_SUCC) {
    MIDAS_LOG(kError) << "Client " << id << " failed to reclaim "
                      << region_cnt_map[st] << "/" << region_limit_map[st];
  }
  return true;
}

bool Client::force_reclaim(uint64_t new_limit, StorageType st) {
  if (new_limit == region_limit_map[st])
    return true;
  MIDAS_LOG_PRINTF(kInfo, "force reclaim\n");
  daemon_->charge(new_limit - region_limit_map[st], st);
  region_limit_map[st] = new_limit;

  std::unique_lock<std::mutex> ul(tx_mtx_);
  CtrlMsg msg{.op = CtrlOpCode::FORCE_RECLAIM,
              .ret = CtrlRetCode::MEM_FAIL,
              .mmsg{.st = st, .size = region_limit_map[st]}};
  txqp_.send(&msg, sizeof(msg));
  CtrlMsg ack;
  if (txqp_.timed_recv(&ack, sizeof(ack), kDaemonReclaimTimeout) != 0) {
    MIDAS_LOG(kError) << "Client " << id << " timed out!";
    return false;
  }
  // assert(ack.mmsg.size <= region_cnt_);
  if (ack.ret != CtrlRetCode::MEM_SUCC) {
    MIDAS_LOG(kError) << "Client " << id << " failed to force reclaim "
                      << region_cnt_map[st] << "/" << region_limit_map[st];
  }
  return true;
}

bool Client::profile_stats() {
  std::unique_lock<std::mutex> ul(tx_mtx_);

  CtrlMsg msg{.op = CtrlOpCode::PROF_STATS};
  // msg.mmsg.st = st;
  txqp_.send(
      &msg,
      sizeof(msg));  // 由daemon通过client向对应的resource_manager发起信息收集
  StatsMsg statsmsg;

  // 在指定时间内是否收到信号，如果没有收到信号就是没了
  int ret = txqp_.timed_recv(&statsmsg, sizeof(statsmsg), kAliveTimeout);
  if (ret != 0) {
    MIDAS_LOG(kWarning) << "Client " << id << " is dead!";
    return false;
  }

  if (enable_far_memory) {
    if (statsmsg.local_hits || statsmsg.far_hits || statsmsg.misses) {
      MIDAS_LOG(kDebug) << "Client " << id << "\n"
                        << "local hits: " << statsmsg.local_hits
                        << ", far hits: " << statsmsg.far_hits << "\n"
                        << "vhits:" << statsmsg.vhits << "\n"
                        << "misses: " << statsmsg.misses << "\n"
                        << "miss_penalty: " << statsmsg.miss_penalty << "\n";
    }
  } else {
    if (statsmsg.local_hits || statsmsg.misses)
      MIDAS_LOG(kDebug) << "Client " << id << "\n"
                        << "local hits: " << statsmsg.local_hits << "\n"
                        << "vhits:" << statsmsg.vhits << "\n"
                        << "misses: " << statsmsg.misses << "\n"
                        << "miss_penalty: " << statsmsg.miss_penalty << "\n";
  }

  stats_.hits =
      stats_.hits * KProfWDecay + statsmsg.local_hits * (1 - KProfWDecay);
  stats_.vhits =
      stats_.vhits * KProfWDecay + statsmsg.vhits * (1 - KProfWDecay);

  stats_.misses =
      stats_.misses * KProfWDecay + statsmsg.misses * (1 - KProfWDecay);
  stats_.recon_time =
      stats_.recon_time * KProfWDecay + statsmsg.recon_time * (1 - KProfWDecay);

  stats_.penalty =
      stats_.penalty * KProfWDecay + statsmsg.miss_penalty * (1 - KProfWDecay);

  stats_.local_perf_gain = weight_ * stats_.penalty * stats_.vhits;

  stats_.headroom = std::max<int32_t>(1, statsmsg.local_headroom);

  if (enable_far_memory) {
    stats_.far_access_cost = stats_.far_access_cost * KProfWDecay +
                             statsmsg.far_access_cost * (1 - KProfWDecay);
    stats_.far_perf_gain =
        weight_ * (stats_.penalty - stats_.far_access_cost) * stats_.vhits;
  }

  return true;
}

bool Client::almost_full(StorageType st) noexcept {
  auto threshold = std::max<int64_t>(kMaxExpandThresh, 4 * stats_.headroom);
  return region_cnt_map[st] >= region_limit_map[st] - threshold;
}

/** Daemon */
Daemon::Daemon(const std::string ctrlq_name)
    : ctrlq_name_(utils::get_rq_name(ctrlq_name, true)),
      ctrlq_(ctrlq_name_, true, kDaemonQDepth, kMaxMsgSize),
      region_cnt_(0),
      region_limit_(kMaxRegions),
      terminated_(false),
      status_{MemStatus::NORMAL, MemStatus::NORMAL},
      policy(kDefaultPolicy),
      monitor_(nullptr),
      profiler_(nullptr),
      local_rebalancer_(nullptr),
      // far_profiler_(nullptr),
      far_rebalancer_(nullptr),
      region_allocator_(nullptr),
      num_connected_clients(0) {
  region_allocator_ = std::make_shared<MemBlockFactories>();
  if constexpr (kEnableFar) {
    if (IS_CXL)
      region_allocator_->register_mbf(FAR_DRAM, new CxlMemBlockFactory());
    else
      region_allocator_->register_mbf(FAR_DRAM, new FarMemBlockFactory());
  }

  for (auto it : ST_MAP) {
    region_limit_map[it.first] = kMaxRegions;
    region_cnt_map[it.first] = 0;
    region_init_map[it.first] =
        it.first == LOCAL_DRAM ? kInitRegions : kFarInitRegions;
  }

  // 初始化的时候map是空的，因此region_limit_map的值对不上
  monitor_ = std::make_shared<std::thread>([&] { monitor(); });
  if (kEnableProfiler) {
    profiler_ = std::make_shared<std::thread>([&] { profiler(); });  // 定期执行
  }

  if (kEnableRebalancer) {
    local_rebalancer_ =
        std::make_shared<std::thread>([&] { local_rebalancer(); });
    if (kEnableFar)
      far_rebalancer_ =
          std::make_shared<std::thread>([&] { far_rebalancer(); });
  }
}

Daemon::~Daemon() {
  terminated_ = true;
  {
    std::unique_lock<std::mutex> ul(rbl_mtx_);
    rbl_cv_[LOCAL_DRAM].notify_all();
    rbl_cv_[FAR_DRAM].notify_all();
  }
  if (monitor_)
    monitor_->join();
  if (profiler_)
    profiler_->join();

  if (local_rebalancer_)
    local_rebalancer_->join();
  if (far_rebalancer_)
    far_rebalancer_->join();

  clients_.clear();
  MsgQueue::remove(ctrlq_name_.c_str());
}

double Daemon::get_perf_gain(std::shared_ptr<rosin::Client>& client,
                             StorageType st) {
  return st == LOCAL_DRAM ? client->stats_.local_perf_gain
                          : client->stats_.far_perf_gain;
  // return 1.0;
}

int Daemon::do_connect(const CtrlMsg& msg) {
  try {
    std::unique_lock<std::mutex> ul(mtx_);
    auto client_iter = clients_.find(msg.id);
    if (msg.mmsg.st == LOCAL_DRAM) {
      if (client_iter != clients_.cend()) {
        MIDAS_LOG_PRINTF(kError, "Client %lu connected twice!\n", msg.id);
        // MIDAS_LOG(kError) << "Client " << msg.id << " connected twice!";
        /* TODO: this might be some stale client. Probably we could try to
         * send the ack back */
        return -1;
      }
      ul.unlock();
      // auto tmp_map = region_limit_map;
      // tmp_map[FAR_DRAM] = 0;
      region_init_map[FAR_DRAM] = 0;
      auto client = std::make_shared<Client>(this, msg.id, region_init_map);
      client->connect(StorageType::LOCAL_DRAM);
      MIDAS_LOG_PRINTF(kInfo, "Client %lu connected\n", msg.id);
      ul.lock();
      clients_.insert(std::make_pair(msg.id, std::move(client)));
      ul.unlock();
      num_connected_clients++;
    } else if (msg.mmsg.st == FAR_DRAM) {
      if (client_iter == clients_.cend()) {
        /* TODO: same as in do_disconnect */
        MIDAS_LOG_PRINTF(kError, "Client: %lu doesn't exist!\n", msg.id);
        return -1;
      }
      ul.unlock();
      auto& client = client_iter->second;
      client->connect(StorageType::FAR_DRAM);
      // client->region_limit_map[FAR_DRAM] = region_limit_map[FAR_DRAM];
      client->enable_far_memory = true;
      MIDAS_LOG_PRINTF(kInfo, "Client %lu far connected\n", msg.id);
    }
  } catch (boost::interprocess::interprocess_exception& e) {
    MIDAS_LOG(kError) << e.what();
  }
  return 0;
}

int Daemon::do_disconnect(const CtrlMsg& msg) {
  try {
    std::unique_lock<std::mutex> ul(mtx_);
    auto client_iter = clients_.find(msg.id);
    if (client_iter == clients_.cend()) {
      /* TODO: this might be some unregistered client. Probably we could try to
       * connect to it and send the ack back */
      MIDAS_LOG(kError) << "Client " << msg.id << " doesn't exist!";
      return -1;
    }
    auto client = std::move(client_iter->second);
    clients_.erase(msg.id);
    ul.unlock();
    client->disconnect();
    MIDAS_LOG(kInfo) << "Client " << msg.id << " disconnected!";
  } catch (boost::interprocess::interprocess_exception& e) {
    MIDAS_LOG(kError) << e.what();
  }

  return 0;
}

int Daemon::do_alloc(const CtrlMsg& msg) {
  assert(msg.mmsg.size == kRegionSize);
  std::unique_lock<std::mutex> ul(mtx_);
  auto client_iter = clients_.find(msg.id);
  if (client_iter == clients_.cend()) {
    /* TODO: same as in do_disconnect */
    MIDAS_LOG(kError) << "Client " << msg.id << " doesn't exist!";
    return -1;
  }
  ul.unlock();
  auto& client = client_iter->second;
  assert(msg.id == client->id);

  StorageType st = msg.mmsg.st;
  MIDAS_LOG(kDebug) << "alloc in " << ST_MAP[st];
  client->alloc_region(st);
  return 0;
}

int Daemon::do_overcommit(const CtrlMsg& msg) {
  assert(msg.mmsg.size == kRegionSize);
  std::unique_lock<std::mutex> ul(mtx_);
  auto client_iter = clients_.find(msg.id);
  if (client_iter == clients_.cend()) {
    /* TODO: same as in do_disconnect */
    MIDAS_LOG(kError) << "Client " << msg.id << " doesn't exist!";
    return -1;
  }
  ul.unlock();
  auto& client = client_iter->second;
  assert(msg.id == client->id);
  client->overcommit_region(msg.mmsg.st);

  return 0;
}

int Daemon::do_free(const CtrlMsg& msg) {
  auto client_iter = clients_.find(msg.id);
  std::unique_lock<std::mutex> ul(mtx_);
  if (client_iter == clients_.cend()) {
    /* TODO: same as in do_disconnect */
    MIDAS_LOG(kError) << "Client " << msg.id << " doesn't exist!";
    return -1;
  }
  ul.unlock();
  uint64_t region_id = msg.mmsg.region_id;
  size_t region_size = msg.mmsg.size;
  auto& client = client_iter->second;
  client->free_region(region_id, msg.mmsg.st);

  return 0;
}

int Daemon::do_update_limit_req(const CtrlMsg& msg) {
  StorageType st = msg.mmsg.st;
  std::unique_lock<std::mutex> ul(mtx_);
  auto client_iter = clients_.find(msg.id);
  if (client_iter == clients_.cend()) {
    /* TODO: same as in do_disconnect */
    MIDAS_LOG(kError) << "Client " << msg.id << " doesn't exist!";
    return -1;
  }
  ul.unlock();
  // MIDAS_LOG_PRINTF(kInfo, "msg.mmsg.size / kRegionSize: %lu, region_limit:
  // %lu\n", msg.mmsg.size / kRegionSize, region_limit_map[st]);
  auto upd_region_lim =
      std::min(msg.mmsg.size / kRegionSize, region_limit_map[st]);
  auto& client = client_iter->second;

  // MIDAS_LOG(kInfo) << "do_update_limit_req: " << ST_MAP[msg.mmsg.st] << ",
  // limit: " << upd_region_lim; MIDAS_LOG(kInfo) << "msg.mmsg.size /
  // kRegionSize: " << msg.mmsg.size / kRegionSize << ", region_limit_map[st]: "
  // << region_limit_map[st];
  if (upd_region_lim != client->region_limit_map[st]) {
    MIDAS_LOG_PRINTF(kInfo, "update limit req: %ld in %s\n", upd_region_lim,
                     ST_MAP[st].c_str());
    bool succ = client->update_limit(upd_region_lim, st);
  }

  return 0;
}

int Daemon::do_set_weight(const CtrlMsg& msg) {
  std::unique_lock<std::mutex> ul(mtx_);
  auto client_iter = clients_.find(msg.id);
  if (client_iter == clients_.cend()) {
    /* TODO: same as in do_disconnect */
    MIDAS_LOG(kError) << "Client " << msg.id << " doesn't exist!";
    return -1;
  }
  ul.unlock();
  float weight = msg.mmsg.weight;
  auto& client = client_iter->second;
  client->set_weight(weight);
  return 0;
}

int Daemon::do_set_lat_critical(const CtrlMsg& msg) {
  std::unique_lock<std::mutex> ul(mtx_);
  auto client_iter = clients_.find(msg.id);
  if (client_iter == clients_.cend()) {
    /* TODO: same as in do_disconnect */
    MIDAS_LOG(kError) << "Client " << msg.id << " doesn't exist!";
    return -1;
  }
  ul.unlock();
  bool lat_critical = msg.mmsg.lat_critical;
  auto& client = client_iter->second;
  client->set_lat_critical(lat_critical);
  return 0;
}

void Daemon::charge(int64_t nr_regions, StorageType st) {
  // region_cnt_ += nr_regions;
  // if (region_cnt_ > region_limit_)
  // {
  //   std::unique_lock<std::mutex> ul(rbl_mtx_);
  //   status_ = MemStatus::NEED_SHRINK;
  //   rbl_cv_.notify_one();
  // }

  region_cnt_map[st] += nr_regions;
  if (region_cnt_map[st] > region_limit_map[st]) {
    std::unique_lock<std::mutex> ul(rbl_mtx_);
    MIDAS_LOG_PRINTF(kInfo, "Shrink in %s, cnt/limit: %lu/%lu\n",
                     ST_MAP[st].c_str(), region_cnt_map[st].load(),
                     region_limit_map[st]);
    status_[st] = MemStatus::NEED_SHRINK;
    rbl_cv_[st].notify_one();
  }
}

void Daemon::uncharge(int64_t nr_regions, StorageType st) {
  region_cnt_map[st] -= nr_regions;
  MIDAS_LOG_PRINTF(kInfo, "%s region cnt/limit: %lu/%lu\n", ST_MAP[st].c_str(),
                   region_cnt_map[st].load(), region_limit_map[st]);
  if (region_cnt_map[st] < region_limit_map[st]) {
    std::unique_lock<std::mutex> ul(rbl_mtx_);
    status_[st] = MemStatus::NEED_EXPAND;
    rbl_cv_[st].notify_one();
  }
}

void Daemon::monitor() {
  while (!terminated_) {
    // monitor & update mem limit
    std::map<StorageType, uint64_t> upd_region_limit_map;

    for (auto it : ST_MAP) {
      upd_region_limit_map[it.first] =
          kEnableMemPressureSimu ? utils::check_file_avail_mem(it.first)
                                 : utils::check_sys_avail_mem();
      upd_region_limit_map[it.first] /= kRegionSize;
    }

    // MIDAS_LOG(kDebug) << "region_limit_map.size(): " <<
    // region_limit_map.size();
    for (auto it : region_limit_map) {
      StorageType st = it.first;
      uint64_t region_limit_val = it.second;
      if (region_limit_val != upd_region_limit_map[st]) {
        if (kEnableMemPressureSimu)
          MIDAS_LOG_PRINTF(kInfo, "%s : %lu -> %lu\n", ST_MAP[st].c_str(),
                           region_limit_val, upd_region_limit_map[st]);
        region_limit_map[st] = upd_region_limit_map[st];
        if (region_cnt_map[st] > region_limit_val) {  // invoke rebalancer
          std::unique_lock<std::mutex> ul(rbl_mtx_);
          status_[st] = MemStatus::NEED_SHRINK;
          rbl_cv_[st].notify_one();
        }
      }
    }

    // monitor & update policy
    auto new_policy = utils::check_policy();

    if (new_policy >= Policy::Static && new_policy < Policy::NumPolicy &&
        new_policy != policy) {
      // MIDAS_LOG_PRINTF(kInfo, "Policy: %d\n", new_policy);
      MIDAS_LOG(kInfo) << "Policy changed " << policy << " -> " << new_policy;
      policy = static_cast<Policy>(new_policy);
    }

    if (policy == Policy::Static && num_connected_clients > 0) {
      // MIDAS_LOG_PRINTF(kInfo, "Current policy is Static!\n");
      int avg_local_region_limit =
          (int)(region_limit_map[LOCAL_DRAM] / num_connected_clients);
      // MIDAS_LOG_PRINTF(kInfo, "Average the local region limit: %d\n",
      // avg_local_region_limit);
      for (auto client : clients_) {
        client.second->update_limit(avg_local_region_limit, LOCAL_DRAM);
      }
      int avg_far_region_limit =
          (int)(region_limit_map[FAR_DRAM] / num_connected_clients);
      // MIDAS_LOG_PRINTF(kInfo, "Average the far region limit: %d\n",
      // avg_far_region_limit);
      for (auto client : clients_) {
        if (!client.second->enable_far_memory)
          continue;
        client.second->update_limit(avg_far_region_limit, FAR_DRAM);
      }
    }

    // MIDAS_LOG(kDebug) << "cxl_region_limit_: " << cxl_region_limit_;
    std::this_thread::sleep_for(
        std::chrono::seconds(kMonitorInteral));  // 每1us检查下内存额度是否变化
  }
}

// void Daemon::local_profiler() {
//   _profiler(LOCAL_DRAM);
// }

// void Daemon::far_profiler() {
//   _profiler(FAR_DRAM);
// }

void Daemon::profiler() {
  while (!terminated_) {
    std::this_thread::sleep_for(
        std::chrono::seconds(kProfInterval));  // 5s定期分析下
    std::atomic_int_fast32_t nr_active_clients{0};
    std::mutex dead_mtx;
    std::vector<uint64_t> dead_clients;
    std::vector<std::future<void>> futures;
    std::unique_lock<std::mutex> ul(mtx_);
    for (auto& [_, client] : clients_) {
      // 异步任务执行lambda表达式，这里相当于异步的给所有的client都进行profile_stats
      auto future = std::async(std::launch::async, [&, &client = client] {
        bool alive = client->profile_stats();
        if (!alive) {
          std::unique_lock<std::mutex> ul(dead_mtx);
          dead_clients.emplace_back(client->id);
          MIDAS_LOG_PRINTF(kInfo, "Client: %lu dead!\n", client->id);
          return;
        }
        if (client->stats_.local_perf_gain > kPerfZeroThresh ||
            client->stats_.far_perf_gain > kPerfZeroThresh)
          nr_active_clients++;
      });
      futures.emplace_back(
          std::move(future));  // future可以用于判定异步任务的执行情况，是否完成
    }
    ul.unlock();
    for (auto& f : futures)  // future.get会使得线程阻塞，直到所有的异步任务完成
      f.get();
    ul.lock();
    for (const auto& cid : dead_clients)
      clients_.erase(cid);
    dead_clients.clear();
    ul.unlock();

    invoke_rebalancer(LOCAL_DRAM, nr_active_clients);
    invoke_rebalancer(FAR_DRAM, nr_active_clients);
  }
}

void Daemon::invoke_rebalancer(StorageType st, int nr_active_clients) {
  // invoke rebalancer
  if (region_cnt_map[st] < region_limit_map[st]) {
    if (nr_active_clients > 0) {
      std::unique_lock<std::mutex> ul(rbl_mtx_);
      status_[st] = MemStatus::NEED_EXPAND;
      rbl_cv_[st].notify_one();
    }
  } else if (region_cnt_map[st] == region_limit_map[st]) {
    std::unique_lock<std::mutex> ul(rbl_mtx_);
    status_[st] = MemStatus::NEED_REBALANCE;
    rbl_cv_[st].notify_one();
  } else if (region_cnt_map[st] > region_limit_map[st]) {
    std::unique_lock<std::mutex> ul(rbl_mtx_);
    status_[st] = MemStatus::NEED_SHRINK;
    rbl_cv_[st].notify_one();
  } else {
    MIDAS_ABORT("Impossible to reach here!");
  }
}

void Daemon::local_rebalancer() {
  _rebalancer(LOCAL_DRAM);
}

void Daemon::far_rebalancer() {
  _rebalancer(FAR_DRAM);
}

// TODO: 同理这块仍然需要修改
void Daemon::_rebalancer(StorageType st) {
  while (!terminated_) {
    {
      std::unique_lock<std::mutex> lk(rbl_mtx_);
      rbl_cv_[st].wait(lk, [this, st] {
        return terminated_ || status_[st] != MemStatus::NORMAL;
      });
    }
    if (terminated_)
      break;
    switch (status_[st]) {
      case MemStatus::NEED_SHRINK:
        on_mem_shrink(st);
        break;
      case MemStatus::NEED_EXPAND:
        on_mem_expand(st);
        break;
      case MemStatus::NEED_REBALANCE:
        if (policy == Policy::Static) {
          // MIDAS_LOG_PRINTF(kInfo, "Need rebalance but static\n");
          /* do nothing */
        } else if (policy == Policy::Rosin)
          on_mem_rebalance(st);
        else if (policy == Policy::CliffHanger)
          on_mem_rebalance_cliffhanger(st);
        else
          on_mem_rebalance(st);
        break;
      default:
        MIDAS_LOG(kError) << "Memory rebalancer is waken up for unknown reason";
    }
    status_[st] = MemStatus::NORMAL;
  }
}

void Daemon::on_mem_shrink(StorageType st) {
  while (region_cnt_map[st] > region_limit_map[st]) {
    int64_t nr_to_reclaim = region_cnt_map[st] - region_limit_map[st];
    double nr_reclaim_ratio =
        static_cast<double>(nr_to_reclaim) / region_cnt_map[st];

    std::vector<std::shared_ptr<Client>> inactive_clients;
    std::vector<std::shared_ptr<Client>> active_clients;
    std::unique_lock<std::mutex> ul(mtx_);
    for (auto& [_, client] : clients_) {
      if (st == FAR_DRAM && !client->enable_far_memory)
        continue;
      if (get_perf_gain(client, LOCAL_DRAM) < kPerfZeroThresh)
        inactive_clients.emplace_back(client);
      else
        active_clients.emplace_back(client);
    }
    ul.unlock();
    for (auto client : inactive_clients) {
      int64_t old_limit = client->region_limit_map[st];
      int64_t nr_reclaimed = std::ceil(nr_reclaim_ratio * old_limit);
      int64_t new_limit = std::max(1l, old_limit - nr_reclaimed);
      // if (new_limit == 1)
      //   exit(-1);
      bool succ = client->update_limit(new_limit, st);
      nr_to_reclaim -= nr_reclaimed;
      MIDAS_LOG_PRINTF(
          kInfo, "Reclaimed inactive client %lu %ld %s regions, %lu -> %lu\n",
          client->id, nr_reclaimed, ST_MAP[st].c_str(), old_limit, new_limit);
    }
    if (region_cnt_map[st] <= region_limit_map[st])
      break;
    double total_reciprocal_gain = 0.0;
    for (auto client : active_clients) {
      total_reciprocal_gain += 1.0 / get_perf_gain(client, st);
    }

    for (auto client : active_clients) {
      // auto perf_gain = get_perf_gain(client, st);
      auto reciprocal_gain = 1.0 / get_perf_gain(client, st);
      int64_t old_limit = client->region_limit_map[st];
      int64_t nr_reclaimed = std::max<int64_t>(
          std::ceil(reciprocal_gain / total_reciprocal_gain * nr_to_reclaim),
          1);

      // nr_reclaimed =
      //     std::min<int64_t>(old_limit - kAppMinRegoions, nr_reclaimed);
      // nr_reclaimed = std::max<int64_t>(0, nr_reclaimed);

      int64_t new_limit = std::max(1l, old_limit - nr_reclaimed);
      bool succ = client->update_limit(new_limit, st);
      nr_to_reclaim -= nr_reclaimed;
      MIDAS_LOG_PRINTF(
          kInfo, "Reclaimed active client %lu %ld %s regions, %lu -> %lu\n",
          client->id, nr_reclaimed, ST_MAP[st].c_str(), old_limit, new_limit);
    }
  }
  MIDAS_LOG(kInfo) << "Memory shrink done! Total regions: "
                   << region_cnt_map[st] << "/" << region_limit_map[st];
  std::unique_lock<std::mutex> ul(mtx_);
  for (auto& [_, client] : clients_) {
    MIDAS_LOG(kInfo) << "Client " << client->id
                     << " regions: " << client->region_cnt_map[st] << "/"
                     << client->region_limit_map[st];
  }
}

void Daemon::on_mem_expand(StorageType st) {
  if (policy == Policy::Static)
    return;

  bool expanded = false;
  int64_t nr_to_grant = region_limit_map[st] - region_cnt_map[st];
  int interval = region_limit_map[st] - region_cnt_map[st];
  if (interval <= 0)
    return;

  // MIDAS_LOG_PRINTF(kInfo, "Memory expand in %s: cnt/limit: %lu/%lu\n",
  //                  ST_MAP[st].c_str(), region_cnt_map[st].load(),
  //                  region_limit_map[st]);

  std::vector<std::shared_ptr<Client>> active_clients;
  std::vector<std::shared_ptr<Client>> empty_clients;
  {
    std::unique_lock<std::mutex> ul(mtx_);
    for (auto& [_, client] : clients_) {
      if (st == FAR_DRAM && !client->enable_far_memory)
        continue;
      if (get_perf_gain(client, LOCAL_DRAM) > kPerfZeroThresh &&
          client->almost_full(LOCAL_DRAM))
        active_clients.emplace_back(client);
      else if (client->region_limit_map[LOCAL_DRAM] <= 10)
        empty_clients.emplace_back(client);
    }
  }

  if (policy == Policy::ExpandOnly) {
    if (!empty_clients.empty()) {  // re-enable an empty pool
      int64_t nr_per_client = nr_to_grant / empty_clients.size();
      nr_per_client = std::min<int64_t>(kMaxExpandThresh, nr_per_client);
      for (auto client : empty_clients) {
        nr_to_grant -= nr_per_client;
        auto old_limit = client->region_limit_map[st];
        auto new_limit = old_limit + nr_per_client;
        client->update_limit(new_limit, st);
        expanded = true;
        MIDAS_LOG_PRINTF(kInfo, "Grant client %lu %ld %s regions, %lu -> %lu\n",
                         client->id, nr_per_client, ST_MAP[st].c_str(),
                         old_limit, new_limit);
      }
    }

    int64_t nr_per_client = nr_to_grant / active_clients.size();
    double total_gain = 0.0;
    for (auto client : active_clients) {
      total_gain += std::log2(get_perf_gain(client, st));
    }

    for (auto client : active_clients) {
      auto gain = std::log2(get_perf_gain(client, st));
      int64_t nr_per_client = gain / total_gain * nr_to_grant;

      auto old_limit = client->region_limit_map[st];
      auto new_limit = old_limit + nr_per_client;
      client->update_limit(client->region_limit_map[st] + nr_per_client, st);
      expanded = true;
      MIDAS_LOG_PRINTF(kInfo, "Grant client %lu %ld %s regions, %lu -> %lu\n",
                       client->id, nr_per_client, ST_MAP[st].c_str(), old_limit,
                       new_limit);
    }
  } else {
    if (active_clients.empty()) {
      if (!empty_clients.empty()) {
        // re-enable an empty pool
        int64_t nr_per_client = nr_to_grant / empty_clients.size();
        nr_per_client = std::min<int64_t>(kMaxExpandThresh, nr_per_client);
        for (auto client : empty_clients) {
          MIDAS_LOG_PRINTF(kInfo, "empty client %lu update %s limit %ld->%ld\n",
                           client->id, ST_MAP[st].c_str(),
                           client->region_limit_map[st],
                           client->region_limit_map[st] + nr_per_client);
          client->update_limit(client->region_limit_map[st] + nr_per_client,
                               st);
          expanded = true;
        }
      }
    } else {  // expand soft memory grant among active clients
      double total_gain = 0.0;
      for (auto client : active_clients)
        total_gain += std::log2(get_perf_gain(client, st));

      for (auto client : active_clients) {
        auto gain = std::log2(get_perf_gain(client, st));
        auto old_limit = client->region_limit_map[st];
        int64_t nr_granted = std::min<int64_t>(
            std::min<int64_t>(std::ceil(gain / total_gain * nr_to_grant),
                              std::ceil(old_limit * (1 - kExpandFactor))),
            nr_to_grant);
        nr_granted = std::min<int64_t>(nr_granted, kMaxExpandThresh);
        nr_granted = std::max<int64_t>(nr_granted, 0);
        auto new_limit = old_limit + nr_granted;
        bool succ = client->update_limit(new_limit, st);
        nr_to_grant -= nr_granted;
        expanded = true;
        MIDAS_LOG_PRINTF(kInfo, "Grant client %lu %ld %s regions, %lu -> %lu\n",
                         client->id, nr_granted, ST_MAP[st].c_str(), old_limit,
                         new_limit);
      }
    }
  }

  if (expanded) {
    MIDAS_LOG(kInfo) << "Memory expansion done! Total regions: "
                     << region_cnt_map[st] << "/" << region_limit_map[st];
    std::unique_lock<std::mutex> ul(mtx_);
    for (auto& [_, client] : clients_) {
      auto mem_type = MIDAS_LOG(kInfo)
                      << "Client " << client->id << " " << ST_MAP[st]
                      << " regions: " << client->region_cnt_map[st] << "/"
                      << client->region_limit_map[st];
    }
  }
}

// TODO: rebalance应该是后面多种介质调度的关键part
void Daemon::on_mem_rebalance(StorageType st) {
  constexpr static int64_t kMaxReclaim = 64;
  int64_t kMaxGrant = 128;
  if (!kEnableDynamicRebalance)
    return;

  std::vector<std::shared_ptr<Client>> idles;
  std::vector<std::shared_ptr<Client>> candidates;
  {
    std::unique_lock<std::mutex> ul(mtx_);
    for (auto& [_, client] : clients_) {
      if (st == FAR_DRAM && !client->enable_far_memory)
        continue;
      if (client->region_limit_map[st] <= 1)
        continue;
      if (client->warmup_ttl_ > 0) {
        client->warmup_ttl_--;
        continue;
      }

      if (get_perf_gain(client, st) <= kPerfZeroThresh) {
        if (client->lat_critical_ && client->almost_full(st))
          continue;
        idles.emplace_back(client);
      } else
        candidates.emplace_back(client);
    }
  }
  if (candidates.empty())
    return;
  if (idles.empty())
    kMaxGrant /= 4;  // 32;

  // pre-process the gain of candidates
  // pre_process_perf_gain(candidates);

  // planning
  std::sort(
      candidates.begin(), candidates.end(),
      [this, &st](std::shared_ptr<Client> c1, std::shared_ptr<Client> c2) {
        return this->get_perf_gain(c1, st) > this->get_perf_gain(c2, st);
      });

  // for (auto client : candidates) {
  //   MIDAS_LOG_PRINTF(kInfo, "Rebalance, client %lu gain: %lf\n", client->id,
  //                    std::log2(get_perf_gain(client, st)));
  // }

  float max_gain = std::log2(get_perf_gain(candidates.front(), st));
  float min_gain = std::log2(get_perf_gain(candidates.back(), st));
  std::vector<int64_t> plan_idle_reclaims(idles.size());
  std::vector<int64_t> plan_adjusts(candidates.size());

  // planning
  int64_t nr_plan_reclaimed = 0;
  auto nr_idles = idles.size();
  auto nr_candidates = candidates.size();
  for (int i = 0; i < nr_idles; i++) {
    auto idle = idles[i];
    int64_t max_reclaim = idle->lat_critical_ ? kMaxReclaim / 8 : kMaxReclaim;
    int64_t nr_to_reclaim =
        std::min<int64_t>(max_reclaim, idle->region_limit_map[st] - 1);

    // if (st == LOCAL_DRAM) {
    //   nr_to_reclaim = std::min<int64_t>(
    //       idle->region_limit_map[LOCAL_DRAM] - kAppMinRegoions,
    //       nr_to_reclaim);
    //   nr_to_reclaim = std::max<int64_t>(0, nr_to_reclaim);
    // }

    plan_idle_reclaims[i] = -nr_to_reclaim;
    nr_plan_reclaimed += nr_to_reclaim;
  }

  int64_t nr_plan_granted = 0;
  int gainer_idx = 0;
  int victim_idx = candidates.size();
  while (gainer_idx < victim_idx) {
    if (nr_plan_granted < nr_plan_reclaimed) {
      auto candidate = candidates[gainer_idx];
      int64_t nr_to_grant =
          candidate->almost_full(st)
              ? kMaxGrant * std::log2(get_perf_gain(candidate, st)) / max_gain
              : 0;
      // slow_down the allocation to local dram if far memory has high gain.
      // if (st == LOCAL_DRAM && candidate->slown_down) {
      //   MIDAS_LOG_PRINTF(kInfo, "Client %lu slow down\n", candidate->id);
      //   nr_to_grant /= 8;
      // }

      // if (st == FAR_DRAM && get_perf_gain(candidate, st) < 0) {
      //   MIDAS_LOG_PRINTF(kInfo, "Far gain <= 0\n");
      //   nr_to_grant = 0;
      // }

      plan_adjusts[gainer_idx] = nr_to_grant;
      nr_plan_granted += nr_to_grant;
      gainer_idx++;
    } else {
      victim_idx--;
      auto victim = candidates[victim_idx];
      int64_t max_reclaim =
          victim->lat_critical_ ? kMaxReclaim / 8 : kMaxReclaim;
      int64_t nr_to_reclaim = std::min<int64_t>(
          max_reclaim * std::log2(get_perf_gain(victim, st)) / min_gain,
          victim->region_limit_map[st] - 1);

      // if (st == LOCAL_DRAM) {
      //   nr_to_reclaim = std::min<int64_t>(
      //       victim->region_limit_map[LOCAL_DRAM] - kAppMinRegoions,
      //       nr_to_reclaim);
      //   nr_to_reclaim = std::max<int64_t>(0, nr_to_reclaim);
      // }

      plan_adjusts[victim_idx] = -nr_to_reclaim;
      nr_plan_reclaimed += nr_to_reclaim;
    }
  }
  assert(gainer_idx == victim_idx);
  if (gainer_idx == candidates.size()) {
    if (nr_plan_granted < nr_plan_reclaimed) {
      // All active clients get their portion but still too much reclaimed
      // memory. So we return them back to idle clients evenly.
      int64_t nr_overchaged = nr_plan_reclaimed - nr_plan_granted;
      int64_t nr_remain = nr_overchaged;
      for (int i = 0; i < nr_idles; i++) {
        if (plan_idle_reclaims[i] == 0)
          continue;
        int64_t nr_to_return = std::min(
            nr_remain,
            (nr_overchaged * (-plan_idle_reclaims[i]) + nr_plan_reclaimed) /
                nr_plan_reclaimed);  // proportionally return over charged
                                     // memory
        nr_to_return = std::max<int64_t>(0, nr_to_return);
        plan_idle_reclaims[i] += nr_to_return;
        nr_remain -= nr_to_return;
        if (nr_remain <= 0)
          break;
      }
    } else {
      plan_adjusts[gainer_idx - 1] += nr_plan_reclaimed - nr_plan_granted;
    }
  } else {  // adjust the last client's grant
    // granted more than reclaimed. Try to reclaim more.
    if (!candidates[gainer_idx]->lat_critical_) {
      plan_adjusts[gainer_idx] += nr_plan_reclaimed - nr_plan_granted;
    } else {  // protect the lat-critical app
      int64_t nr_overgranted = nr_plan_granted - nr_plan_reclaimed;
      int64_t nr_remain = nr_overgranted;
      int64_t nr_per_client = (nr_remain + gainer_idx - 1) / gainer_idx;
      for (int i = gainer_idx - 1; i >= 0; i--) {
        auto candidate = candidates[i];
        plan_adjusts[i] -= std::min(nr_remain, nr_per_client);
        // if (st == LOCAL_DRAM) {
        //   if (candidate->region_limit_map[LOCAL_DRAM] + plan_adjusts[i] <
        //       kAppMinRegoions)
        //     plan_adjusts[i] =
        //         kAppMinRegoions - candidate->region_limit_map[LOCAL_DRAM];
        // }

        nr_remain -= nr_per_client;
        if (nr_remain <= 0)
          break;
      }
    }
  }

  // If the adjust exceed the kAppMinRegions, rebalance the local dram
  if (st == LOCAL_DRAM && kAppMinRegoions != 0) {
    keep_min_regions(plan_idle_reclaims, idles);
    keep_min_regions(plan_adjusts, candidates);
  }

  // applying
  bool rebalanced = false;
  for (int i = 0; i < nr_idles; i++) {
    auto idle = idles[i];
    if (plan_idle_reclaims[i] == 0)
      continue;
    MIDAS_LOG_PRINTF(kInfo, "Idle client %lu update %s limit: %ld->%ld\n",
                     idle->id, ST_MAP[st].c_str(), idle->region_limit_map[st],
                     idle->region_limit_map[st] + plan_idle_reclaims[i]);
    idle->update_limit(idle->region_limit_map[st] + plan_idle_reclaims[i], st);
    rebalanced = true;
  }
  for (int i = 0; i < nr_candidates; i++) {
    auto candidate = candidates[i];
    if (plan_adjusts[i] == 0)
      continue;
    MIDAS_LOG_PRINTF(kInfo, "Adjust client %lu update %s limit: %ld->%ld\n",
                     candidate->id, ST_MAP[st].c_str(),
                     candidate->region_limit_map[st],
                     candidate->region_limit_map[st] + plan_adjusts[i]);
    candidate->update_limit(candidate->region_limit_map[st] + plan_adjusts[i],
                            st);

    rebalanced = true;
  }

  if (rebalanced) {
    MIDAS_LOG(kInfo) << "Memory rebalance done! Total regions: "
                     << region_cnt_map[st] << "/" << region_limit_map[st];
    std::unique_lock<std::mutex> ul(mtx_);
    for (auto& [_, client] : clients_) {
      MIDAS_LOG_PRINTF(kInfo, "Client %lu %s regions: %ld/%ld\n", client->id,
                       ST_MAP[st].c_str(), client->region_cnt_map[st],
                       client->region_limit_map[st]);
    }
  }
}

void Daemon::pre_process_perf_gain(
    std::vector<std::shared_ptr<Client>>& candidates) {
  uint64_t local_region_sum = 0;

  for (auto client : candidates) {
    local_region_sum += get_perf_gain(client, LOCAL_DRAM);
  }
  // If local memory is under pressure,
  // slow down the grant to application with large far gain
  if (local_region_sum > 0.9 * region_cnt_map[LOCAL_DRAM] &&
      candidates.size() > 2) {
    // auto half_region_limit = get_perf_gain(candidates[candidates.size() / 2],
    // LOCAL_DRAM);
    for (int i = 0; i < candidates.size(); i++) {
      auto local_gain = get_perf_gain(candidates[i], LOCAL_DRAM);
      auto far_gain = get_perf_gain(candidates[i], FAR_DRAM);
      if (far_gain != 0 && far_gain / local_gain > 0.8) {
        MIDAS_LOG_PRINTF(
            kInfo, "Slowndown the local memory allocation for client: %lu\n",
            candidates[i]->id);
        // candidates[i]->stats_.local_perf_gain /= 8;
        candidates[i]->slown_down = true;
      }
    }
  }
}

void Daemon::keep_min_regions(std::vector<int64_t>& plans,
                              std::vector<std::shared_ptr<Client>> clients) {
  std::vector<size_t> indices(plans.size());
  std::iota(indices.begin(), indices.end(), 0);
  std::sort(indices.begin(), indices.end(), [&](size_t a, size_t b) {
    return plans[a] > plans[b];  // 降序排列
  });
  int64_t adjust_sum_positive = 0;
  int64_t nr_needs_reclaim = 0;
  int64_t nr_sum_compensate = 0;
  for (int i = 0; i < clients.size(); i++) {
    auto candidate = clients[i];

    if (candidate->region_limit_map[LOCAL_DRAM] + plans[i] < kAppMinRegoions) {
      auto tmp = plans[i];
      plans[i] = kAppMinRegoions - candidate->region_limit_map[LOCAL_DRAM];
      nr_needs_reclaim += plans[i] - tmp;
    }
    if (plans[i] > 0)
      adjust_sum_positive += plans[i];
  }
  for (int i = 0; i < clients.size(); i++) {
    auto idx = indices[i];
    auto nr_adjust = plans[idx];
    if (nr_adjust <= 0)
      break;
    int64_t nr_update =
        std::ceil(nr_adjust * nr_needs_reclaim * 1.0 / adjust_sum_positive);
    plans[idx] -= nr_update;
    nr_sum_compensate += nr_update;
    if (nr_sum_compensate >= nr_needs_reclaim) {
      MIDAS_LOG_PRINTF(kInfo, "Minium reallocate over\n");
      break;
    }
  }
}

void Daemon::on_mem_rebalance_cliffhanger(StorageType st) {
  if (!kEnableDynamicRebalance)
    return;
  static uint64_t kStepSize = 16ul;

  std::vector<std::shared_ptr<Client>> clients;
  {
    std::unique_lock<std::mutex> ul(mtx_);
    for (auto& [_, client] : clients_) {
      if (st == FAR_DRAM && !client->enable_far_memory)
        continue;
      if (client->region_limit_map[st] <= 1)
        continue;
      clients.emplace_back(client);
    }
  }

  if (clients.size() <= 1)
    return;

  std::sort(clients.begin(), clients.end(),
            [&st](std::shared_ptr<Client> c1, std::shared_ptr<Client> c2) {
              const auto& s1 = c1->stats_;
              const auto& s2 = c2->stats_;
              float h1 = -1., h2 = -1.;
              if (s1.hits + s1.misses > 0)
                h1 = static_cast<float>(s1.hits + s1.vhits) /
                         (s1.hits + s1.vhits + s1.misses) -
                     static_cast<float>(s1.hits) / (s1.hits + s1.misses);
              if (s2.hits + s2.misses)
                h2 = static_cast<float>(s2.hits + s2.vhits) /
                         (s2.hits + s2.vhits + s2.misses) -
                     static_cast<float>(s2.hits) / (s2.hits + s2.misses);

              return h1 < h2;
            });

  bool rebalanced = false;
  int victim_idx = 0;
  int winner_idx = clients.size() - 1;
  while (victim_idx < winner_idx) {
    // find a winner candidate
    while (winner_idx > victim_idx) {
      auto winner = clients[winner_idx];
      if (winner->almost_full(st))
        break;
      winner_idx--;
    }
    if (winner_idx == victim_idx)
      break;

    auto winner = clients[winner_idx];
    auto victim = clients[victim_idx];

    auto nr_to_reclaim = std::min(victim->region_limit_map[st] - 1, kStepSize);
    victim->update_limit(victim->region_limit_map[st] - nr_to_reclaim, st);
    winner->update_limit(winner->region_limit_map[st] + nr_to_reclaim, st);
    if (nr_to_reclaim)
      rebalanced = true;

    victim_idx++;
  }
  if (rebalanced) {
    MIDAS_LOG(kInfo) << "Memory rebalance done! Total regions: "
                     << region_cnt_map[st] << "/" << region_limit_map[st];
    std::unique_lock<std::mutex> ul(mtx_);
    for (auto& [_, client] : clients_) {
      MIDAS_LOG(kInfo) << "Client " << client->id << " " << ST_MAP[st]
                       << " regions: " << client->region_cnt_map[st] << "/"
                       << client->region_limit_map[st];
    }
  }
}

void Daemon::serve() {
  std::string backend;
  if (IS_CXL)
    backend = "CXL";
  else if (IS_RDMA)
    backend = "RDMA";
  else
    backend = "TCP";
  MIDAS_LOG_PRINTF(kInfo, "Daemon starts listening..., the backend is %s\n",
                   backend.c_str());

  while (!terminated_) {
    CtrlMsg msg;
    if (ctrlq_.timed_recv(&msg, sizeof(CtrlMsg), kServeTimeout) != 0)
      continue;

    // MIDAS_LOG(kInfo) << "Daemon recved msg " << msg.op;
    switch (msg.op) {
      case CONNECT:
        do_connect(msg);
        break;
      case DISCONNECT:
        do_disconnect(msg);
        break;
      case ALLOC:  // 2
        do_alloc(msg);
        break;
      case OVERCOMMIT:
        do_overcommit(msg);
        break;
      case FREE:  // 4
        do_free(msg);
        break;
      case UPDLIMIT_REQ:  // 6
        do_update_limit_req(msg);
        break;
      case SET_WEIGHT:
        do_set_weight(msg);
        break;
      case SET_LAT_CRITICAL:
        do_set_lat_critical(msg);
        break;
      default:
        MIDAS_LOG(kError) << "Recved unknown message: " << msg.op;
    }
  }

  MIDAS_LOG(kInfo) << "Daemon stopped to serve...";
}

namespace utils {

uint64_t check_sys_avail_mem() {
  struct sysinfo info;
  if (sysinfo(&info) != 0) {
    MIDAS_LOG(kError) << "Error when calling sysinfo()";
    return -1;
  }

  uint64_t avail_mem_bytes = info.freeram * info.mem_unit;
  MIDAS_LOG(kDebug) << "Available Memory: " << avail_mem_bytes / (1024 * 1024)
                    << " MB";
  return avail_mem_bytes;
}

uint64_t check_file_avail_mem(StorageType st) {
  auto filename = st == LOCAL_DRAM ? kMemoryCfgFile : kFarMemoryCfgFile;
  std::ifstream mem_cfg(filename);
  if (!mem_cfg.is_open()) {
    return check_sys_avail_mem();
  }
  uint64_t upd_mem_limit;
  mem_cfg >> upd_mem_limit;
  mem_cfg.close();
  return upd_mem_limit;
}

Daemon::Policy check_policy() {
  std::ifstream policy_cfg(kPolicyCfgFile);
  if (!policy_cfg.is_open()) {
    return kDefaultPolicy;
  }

  int new_policy;
  policy_cfg >> new_policy;
  policy_cfg.close();
  if (new_policy < Daemon::Policy::Static ||
      new_policy >= Daemon::Policy::NumPolicy)
    return Daemon::Policy::Invalid;
  return Daemon::Policy(new_policy);
}

}  // namespace utils

}  // namespace rosin