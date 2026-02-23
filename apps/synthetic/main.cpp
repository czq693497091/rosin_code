#include <chrono>
#include <iostream>
#include <memory>
#include <random>
#include <thread>
#include <vector>

// [Rosin]
#include "cache_manager.hpp"
#include "perf.hpp"
#include "time.hpp"
#include "utils.hpp"
#include "zipf.hpp"
#include "sync_kv.hpp"
// #include "smdk_opt_api.hpp"
#include "logging.hpp"

namespace synthetic {

constexpr static int kNumBuckets = 1 << 20;
constexpr static float kSkewness = 0.99;
constexpr static int kNumThds = 4;
// constexpr static int kNumThds = 1;

constexpr static int kComputeCost = 30;
constexpr static int64_t kVSize = 4000;
// constexpr static int64_t kNumValues = 2 * 1024 * 1024;
constexpr static int64_t kNumValues = 8 * 1024;

constexpr static int64_t kCacheSize = (sizeof(int) + kVSize) * kNumValues * 1.1; // 大约9GB
constexpr static float kCacheRatio = 0.2;

struct Value {
  char data[kVSize];
};

struct Req : public rosin::PerfRequest {
  int tid;
  int key;
};

class App : public rosin::PerfAdapter {
public:
  App(int recon_cost_ = 16) : recon_cost(recon_cost_) {
    auto cmanager = rosin::CacheManager::global_cache_manager();
    cmanager->create_pool("synthetic");
    pool = cmanager->get_pool("synthetic"); // cachepool
    assert(pool);
    // pool->update_limit(kCacheRatio * kCacheSize); // 2GB
    pool->set_construct_func([this](void* args) -> int {
      return my_reconstruct(args);
    });
    
    cache = std::make_unique<rosin::SyncKV<kNumBuckets>>(pool); // 直接从pool里创建一个数据结构

    // 这里是问为啥不能

    for (int i = 0; i < kNumThds; i++) {
      std::random_device rd;
      gens[i] = std::make_unique<std::mt19937>(rd());
      zipf_dists[i] = std::make_unique<rosin::zipf_table_distribution<>>( // 随机数模拟zipf分布
          kNumValues, kSkewness);
    }
  }

  std::unique_ptr<rosin::PerfRequest> gen_req(int tid) override {
    int key = (*zipf_dists[tid])(*gens[tid]);

    auto req = std::make_unique<Req>();
    req->tid = tid;
    req->key = key;

    return req;
  }

  bool serve_req(int tid, const rosin::PerfRequest *req_) override {
    auto *req = dynamic_cast<const Req *>(req_);
    compute(req->key);
    return true;
  }

  void compute(int key) {
    // rosin::MIDAS_LOG(rosin::kInfo) << "start get";
    auto v = cache->get<int, Value>(key);
    // if (!v) {
    //   reconstruct(key);
    //   // rosin::MIDAS_LOG(rosin::kInfo) << "nullptr";
    // }
    std::this_thread::sleep_for(std::chrono::microseconds(kComputeCost));
  }

  int my_reconstruct(void *arg){ // my_reconstruct里不包含重建操作，重建在reconstruct_里来做
    auto args_ = reinterpret_cast<rosin::ConstructArgs *>(arg);
    auto stt = rosin::Time::get_cycles_stt(); 
    while (true) { // 这段是在模拟开销
      volatile int tmp = 0;
      for (int i = 0; i < 50 * recon_cost; i++)
        tmp++;
      auto ts = rosin::Time::get_cycles_end();
      if ((ts - stt) >= recon_cost * rosin::kCPUFreq)
        break;
    }
    auto key = reinterpret_cast<const int*>(args_->key);
    auto v = reinterpret_cast<const Value* >(args_->value);

    args_->value = malloc(sizeof(Value));
    args_->value_len = sizeof(Value);
    return 0;
  }

  void reconstruct(int key) {
    // rosin::MIDAS_LOG(rosin::kInfo) << "reconstruct";
    auto stt = rosin::Time::get_cycles_stt();
    // std::this_thread::sleep_for(std::chrono::microseconds(recon_cost));
    // usleep(recon_cost);
    while (true) { // 这段是在模拟开销
      volatile int tmp = 0;
      for (int i = 0; i < 50 * recon_cost; i++)
        tmp++;
      auto ts = rosin::Time::get_cycles_end();
      if ((ts - stt) >= recon_cost * rosin::kCPUFreq)
        break;
    }
    Value v;
    // 这里也有set功能
    cache->set<int, Value>(key, v); // 这里实际上把值给穿进去了，只有这里是在实际操作，需要看下有没有办法把介质信息获取到
    auto end = rosin::Time::get_cycles_end();
    pool->record_miss_penalty(end - stt, rosin::kPageSize); // 这只会记录一个总的时间开销，不会记录具体的介质，似乎也没法记录介质
  }

  void warmup() {
    std::cout << "Start warm up..." << std::endl;
    for (int i = 0; i < kNumValues; i++) {
      Value v;
      // std::cout<< i << std::endl; // 520个值分配一个region
      cache->set<int, Value>(i, v);
    }
    std::cout << "Warm up done!" << std::endl;
  }

  int recon_cost;
  rosin::CachePool *pool;
  std::unique_ptr<rosin::SyncKV<kNumBuckets>> cache;

  std::unique_ptr<std::mt19937> gens[kNumThds];
  std::unique_ptr<rosin::zipf_table_distribution<>> zipf_dists[kNumThds];
};
} // namespace synthetic


int main() {
  // std::vector<int> recon_costs = {0,  1,   2,   4,   8,    16,   32,
  //                                 64, 128, 256, 512, 1024, 2048, 4096};
  std::vector<int> recon_costs = {16};
  synthetic::App app;
  // SmdkAllocator& allocator = SmdkAllocator::get_instance();
  // allocator.stats_print('K');
  app.warmup();
  // allocator.stats_print('K');
  for (auto recon_cost : recon_costs) { // czq: 用不同的recon cost来模拟
    app.recon_cost = recon_cost;
    rosin::Perf perf(app);
    auto target_kops = 200;
    auto duration_us = 20ull * rosin::to_us;
    auto warmup_us = 0ull * rosin::to_us;
    auto miss_ddl = 1ull * rosin::to_us;
    perf.run(synthetic::kNumThds, target_kops, duration_us, warmup_us, miss_ddl);
    std::cout << "Real Tput: " << perf.get_real_kops() << " Kops" << std::endl;
    // std::cout << "P99 Latency: " << perf.get_nth_lat(99) << " us" << std::endl;
  }
  // std::cout << "benchmark over" << std::endl;
  // allocator.stats_print('K');
}