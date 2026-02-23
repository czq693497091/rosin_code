#include <chrono>
#include <fstream>
#include <iostream>
#include <memory>
#include <random>
#include <thread>
#include <vector>
#include "nlohmann/json.hpp"

// [Rosin]
#include <variant>
#include "cache_manager.hpp"
#include "perf.hpp"
#include "sync_hashmap.hpp"
#include "time.hpp"
#include "utils.hpp"
#include "zipf.hpp"

#define IS_WARMUP false

using json = nlohmann::json;
using namespace std;
using namespace rosin;

namespace synthetic {

constexpr static int kNumBuckets = 1 << 20;
constexpr static float kSkewness = 0.99;

constexpr static int64_t static_kVSize = 4000;

constexpr static int64_t k_hdsearch_VSize = 4096;
constexpr static int64_t k_storageserver_VSize = 4096;
constexpr static int64_t k_wiredtiger_VSize = 612;
constexpr static int64_t k_socialnet_VSize = 10240;

static random_device rd; 
static mt19937 gen(rd());

    // 定义均匀分布的范围
static uniform_int_distribution<> recon_distr(0, 1); 
static uniform_int_distribution<> compute_distr(0, 1); 



static int64_t kVSize = 4000;
static int64_t kNumValues = 128000;
static float kCacheRatio = 0.5;

static int kNumThds = 12;
static string application_name = "synthetic";
static int kComputeCost = 10;
static int kReconCost = 10;

// static int64_t kCacheSize = (sizeof(int) + kVSize) * kNumValues * 1.1;
static int64_t kCacheSize = 0;
// static int64_t kPeakCacheSize = (sizeof(int) + kVSize) * kNumValues * 1.1;
static int64_t kFarCacheSize = 0;
static int64_t kPeakCacheSize = 0;
static bool enable_far_memory = false;

static float kGCThresh1 = 0.85;
static float kGCThresh2 = 0.95;
static float kGCThresh3 = 0.99;

static int target_kops = 2000;
static int64_t duration_us = 20ull * to_us;
static int64_t warmup_us = 0ull * to_us;
static int64_t miss_ddl = 1ull * to_us;

struct SyntheticValue {
  char data[static_kVSize];
};

struct HDSearchValue {
  char data[k_hdsearch_VSize];
};

struct StorageServerValue {
  char data[k_storageserver_VSize];
};

struct WiredTigerValue {
  char data[k_wiredtiger_VSize];
};

struct SocialNetValue {
  char data[k_socialnet_VSize];
};

struct Req : public PerfRequest {
  int tid;
  int key;
};

void init_params(char* file_path) {
  ifstream file(file_path);
  if (!file.is_open()) {
    cerr << "Unable to open the file" << endl;
    return;
  }
  string content((istreambuf_iterator<char>(file)),
                 istreambuf_iterator<char>());
  json j;
  try {
    j = json::parse(content);
  } catch (json::parse_error& e) {
    cerr << "Unable to analyze the json: " << e.what() << endl;
    return;
  }

  application_name = j["name"].get<string>();
  kCacheSize = j["init_local_mem_size"].get<double>() * 1024 * 1024 * 1024;
  kFarCacheSize = j["init_far_mem_size"].get<double>() * 1024 * 1024 * 1024;
  kPeakCacheSize = j["peak_memory_size"].get<double>() * 1024 * 1024 * 1024;
  kVSize = j["obj_size"].get<int>();
  kComputeCost = j["compute_cost"].get<int>();
  if (kComputeCost == -1) {
    int k_compute_min = j["compute_cost_min"].get<int>();
    int k_compute_max = j["compute_cost_max"].get<int>();
    uniform_int_distribution<> _compute_distr(k_compute_min, k_compute_max); 
    compute_distr = _compute_distr;
  }
  kReconCost = j["recon_cost"].get<int>();
  if (kReconCost == -1) {
    int k_recon_min = j["recon_cost_min"].get<int>();
    int k_recon_max = j["recon_cost_max"].get<int>();
    uniform_int_distribution<> _recon_distr(k_recon_min, k_recon_max); 
    recon_distr = _recon_distr;
  }

  kNumValues = kPeakCacheSize * 1.1 / (sizeof(int) + kVSize);

  target_kops = j["target_kops"].get<int>();
  duration_us = j["duration"].get<int>() * to_us;
  warmup_us = j["warmup"].get<int>() * to_us;
  miss_ddl = j["miss"].get<int>() * to_us;
  kNumThds = j["num_thds"].get<int>();

  enable_far_memory = j["enable_far_memory"].get<bool>();
  kGCThresh1 = j["gc_thresh_1"].get<float>();
  kGCThresh2 = j["gc_thresh_2"].get<float>();
  kGCThresh3 = j["gc_thresh_3"].get<float>();

  std::cout << "Application Name: " << application_name << std::endl;
  std::cout << "Num threads: " << kNumThds << std::endl;
  std::cout << "Cache Size (GB): " << kCacheSize << std::endl;
  std::cout << "Far Cache Size (GB): " << kFarCacheSize << std::endl;
  std::cout << "Peak Size (GB): " << kPeakCacheSize << std::endl;
  std::cout << "Object Size: " << kVSize << std::endl;
  std::cout << "Compute Cost: " << kComputeCost << std::endl;
  std::cout << "Number of Values: " << kNumValues << std::endl;
  std::cout << "Target KOPS: " << target_kops << std::endl;
  std::cout << "Duration (us): " << duration_us << std::endl;
  std::cout << "Warmup (us): " << warmup_us << std::endl;
  std::cout << "Miss DDL (us): " << miss_ddl << std::endl;
  std::cout << "Enable far memory: " << enable_far_memory << std::endl;
  // exit(0);
}

class App : public PerfAdapter {
 public:
  App(int recon_cost_ = 16) : recon_cost(recon_cost_) {
    auto cmanager = CacheManager::global_cache_manager();
    cmanager->create_pool(application_name,nullptr,enable_far_memory);
    pool = cmanager->get_pool(application_name);
    assert(pool);
    pool->set_gc_threshold(kGCThresh1, kGCThresh2, kGCThresh3);
    pool->update_limit(kCacheSize);
    if (enable_far_memory) pool->update_far_limit(kFarCacheSize);
    if (application_name == "hdsearch") {
      hdsearch_cache = make_unique<SyncHashMap<kNumBuckets,int,HDSearchValue>>(pool);
    } else if (application_name == "storageserver") {
      storageserver_cache = make_unique<SyncHashMap<kNumBuckets,int,StorageServerValue>>(pool);
    } else if (application_name == "wiredtiger") {
      wiredtiger_cache = make_unique<SyncHashMap<kNumBuckets,int,WiredTigerValue>>(pool);
    } else if (application_name == "socialnet") {
      socialnet_cache = make_unique<SyncHashMap<kNumBuckets,int,SocialNetValue>>(pool);
    } else {
      synthetic_cache = make_unique<SyncHashMap<kNumBuckets,int,SyntheticValue>>(pool);
    }

    gens.resize(kNumThds);
    zipf_dists.resize(kNumThds);

    for (int i = 0; i < kNumThds; i++) {
      random_device rd;
      gens[i] = make_unique<mt19937>(rd());
      zipf_dists[i] =
          make_unique<zipf_table_distribution<>>(kNumValues, kSkewness);
    }
  }

  unique_ptr<PerfRequest> gen_req(int tid) override {
    int key = (*zipf_dists[tid])(*gens[tid]);

    auto req = make_unique<Req>();
    req->tid = tid;
    req->key = key;

    return req;
  }

  void my_lantency(int us_latency) {
    auto start = chrono::high_resolution_clock::now();
    chrono::microseconds duration;
    while (true) {
      auto end = chrono::high_resolution_clock::now();
      duration = chrono::duration_cast<chrono::microseconds>(end - start);
      if (duration.count() > us_latency) {
        break;
      }
    }
    // cout << "duration: " << duration.count() << ", random numbebr: " << us_latency << endl;
  }

  bool serve_req(int tid, const PerfRequest* req_) override {
    auto* req = dynamic_cast<const Req*>(req_);
    compute(req->key);
    return true;
  }

  void compute(int key) {
    if (application_name == "hdsearch") {
      auto v = hdsearch_cache->get(key);
      if (!v)
        reconstruct(key);
    } else if (application_name == "storageserver") {
      auto v = storageserver_cache->get(key);
      if (!v)
        reconstruct(key);
    } else if (application_name == "wiredtiger") {
      auto v = wiredtiger_cache->get(key);
      if (!v)
        reconstruct(key);
    } else if (application_name == "socialnet") {
      auto v = socialnet_cache->get(key);
      if (!v)
        reconstruct(key);
    } else {
      auto v = synthetic_cache->get(key);
      if (!v)
        reconstruct(key);
    }

    my_lantency(kComputeCost == -1 ? compute_distr(gen) : kComputeCost);
  }

  void reconstruct(int key) {
    size_t size = 0;
    auto stt = Time::get_cycles_stt();
    my_lantency(kReconCost == -1 ? recon_distr(gen) : kReconCost);
    
    if (application_name == "hdsearch") {
      HDSearchValue v;
      hdsearch_cache->set(key,v);
      size = sizeof(key) + sizeof(v);
    } else if (application_name == "storageserver") {
      StorageServerValue v;
      storageserver_cache->set(key, v);
      size = sizeof(key) + sizeof(v);
    } else if (application_name == "wiredtiger") {
      WiredTigerValue v;
      wiredtiger_cache->set(key, v);
      size = sizeof(key) + sizeof(v);
    } else if (application_name == "socialnet") {
      SocialNetValue v;
      socialnet_cache->set(key, v);
      size = sizeof(key) + sizeof(v);
    } else {
      SyntheticValue v;
      synthetic_cache->set(key, v);
      size = sizeof(key) + sizeof(v);
    }

    auto end = Time::get_cycles_end();
    pool->record_miss_penalty(end - stt, kPageSize);
    pool->record_recon_cost(end - stt, size);
  }

  void warmup() {
    cout << "Start warm up..." << endl;
    cout << "kNumValues: " << kNumValues << endl;
    for (int i = 0; i < kNumValues; i++) {
      int key = i;
      if (application_name == "hdsearch") {
      HDSearchValue v;
      hdsearch_cache->set(key,v);
    } else if (application_name == "storageserver") {
      StorageServerValue v;
      storageserver_cache->set(key, v);
    } else if (application_name == "wiredtiger") {
      WiredTigerValue v;
      wiredtiger_cache->set(key, v);
    } else if (application_name == "socialnet") {
      SocialNetValue v;
      socialnet_cache->set(key, v);
    } else {
      SyntheticValue v;
      synthetic_cache->set(key, v);
    }
    }
    cout << "Warm up done!" << endl;
  }

  int recon_cost;
  CachePool* pool;

  unique_ptr<SyncHashMap<kNumBuckets,int,HDSearchValue>> hdsearch_cache;
  unique_ptr<SyncHashMap<kNumBuckets,int,StorageServerValue>> storageserver_cache;
  unique_ptr<SyncHashMap<kNumBuckets,int,WiredTigerValue>> wiredtiger_cache;
  unique_ptr<SyncHashMap<kNumBuckets,int,SocialNetValue>> socialnet_cache;
  unique_ptr<SyncHashMap<kNumBuckets,int,SyntheticValue>> synthetic_cache;

  vector<unique_ptr<mt19937>> gens;
  

  // unique_ptr<mt19937> gens[kNumThds];
  vector<unique_ptr<zipf_table_distribution<>>> zipf_dists;
  
  // unique_ptr<zipf_table_distribution<>> zipf_dists[kNumThds];
};
}  // namespace synthetic

int main(int argc, char* argv[]) {
  if (argc <= 1) {
    cout << "Usage: ./" << argv[0] << " config path" << endl;
    exit(-1);
  }
  char* file_path = argv[1];
  synthetic::init_params(file_path);

  synthetic::App app;

  if (IS_WARMUP) app.warmup();

  app.recon_cost = synthetic::kReconCost;
  Perf perf(app);
  perf.name = synthetic::application_name;
  perf.run(synthetic::kNumThds, synthetic::target_kops, synthetic::duration_us,
           synthetic::warmup_us, synthetic::miss_ddl);
  cout << "Real Tput: " << perf.get_real_kops() << " Kops" << endl;
  cout << "latency, 50th: " << perf.get_nth_lat(50)
       << ", 90th: " << perf.get_nth_lat(90)
       << ", 99th: " << perf.get_nth_lat(99) << endl;
}