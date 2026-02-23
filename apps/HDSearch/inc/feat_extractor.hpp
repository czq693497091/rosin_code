#pragma once

#include <memory>
#include <random>
#include <vector>

#include "constants.hpp"
#include "fake_backend.hpp"
#include "utils.hpp"

// [rosin]
#include "cache_manager.hpp"
#include "perf.hpp"
#include "sync_hashmap.hpp"
#include "zipf.hpp"

namespace hdsearch {

struct FeatReq : rosin::PerfRequest {
  int tid;
  int rid;
  std::string filename;
  Feature *feat;
};

class FeatExtractor : public rosin::PerfAdapter {
public:
  FeatExtractor();
  ~FeatExtractor();
  std::unique_ptr<rosin::PerfRequest> gen_req(int tid) override;
  bool serve_req(int tid, const rosin::PerfRequest *img_req) override;
  void warmup();

private:
  size_t load_imgs();
  size_t load_feats();

  // To re-construct cache-miss objects
  int construct_callback(void *arg);

  FakeBackend fakeGPUBackend;

  size_t nr_imgs;
  std::vector<std::string> imgs;
  char *raw_feats;
  std::vector<std::shared_ptr<Feature>> feats;

  std::unique_ptr<rosin::zipf_table_distribution<>> zipf_dist;
  std::unique_ptr<std::uniform_int_distribution<>> uni_dist;
  std::unique_ptr<std::mt19937> gens[kNrThd];

  struct {
    int nr_hit = 0;
    int nr_miss = 0;
  } perthd_cnts[kNrThd];
  void report_hit_rate();

  // rosin cache
  rosin::CachePool *cpool;
  std::shared_ptr<rosin::SyncHashMap<kNumBuckets, MD5Key, Feature>> feat_map;
};
} // namespace hdsearch