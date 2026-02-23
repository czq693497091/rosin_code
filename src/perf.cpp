#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <memory>
#include <numeric>
#include <random>
#include <thread>
#include <vector>

#include "cache_manager.hpp"
#include "logging.hpp"
#include "perf.hpp"
#include "time.hpp"
// #include "smdk_opt_api.hpp"

namespace rosin {

Trace::Trace() : absl_start_us(0), start_us(0), duration_us(0) {}
Trace::Trace(uint64_t absl_start_us_, uint64_t start_us_, uint64_t duration_us_)
    : absl_start_us(absl_start_us_),
      start_us(start_us_),
      duration_us(duration_us_) {}

Perf::Perf(PerfAdapter& adapter)
    : adapter_(adapter), trace_format_(kUnsorted), real_kops_(0), succ_ops(0) {}

void Perf::reset() {
  traces_.clear();
  trace_format_ = kUnsorted;
  real_kops_ = 0;
  tputs_.clear();
}

uint64_t Perf::gen_reqs(std::vector<PerfRequestWithTime>* all_reqs,
                        uint32_t num_threads,
                        double target_kops,
                        uint64_t duration_us,
                        uint64_t start_us) {
  std::vector<std::thread> threads;

  for (uint32_t i = 0; i < num_threads; i++) {
    threads.emplace_back([&, &reqs = all_reqs[i], tid = i] {
      std::random_device rd;
      std::mt19937 gen(rd());
      std::exponential_distribution<double> d(target_kops / 1000 / num_threads);
      uint64_t cur_us = start_us;
      uint64_t end_us = cur_us + duration_us;

      while (cur_us < end_us) {
        auto interval = std::max(1l, std::lround(d(gen)));
        PerfRequestWithTime req_with_time;
        req_with_time.start_us = cur_us;
        req_with_time.req = adapter_.gen_req(tid);
        reqs.emplace_back(std::move(req_with_time));
        cur_us += interval;
      }
    });
  }

  for (auto& thread : threads) {
    thread.join();
  }
  return start_us + duration_us;
}

uint64_t Perf::gen_phased_reqs(std::vector<PerfRequestWithTime>* all_reqs,
                               uint32_t num_threads,
                               std::vector<double>& target_kops_vec,
                               std::vector<uint64_t>& duration_us_vec,
                               std::vector<uint64_t>& transition_us_vec,
                               uint64_t start_us) {
  const auto nr_phases = target_kops_vec.size();
  auto cur_us = start_us;
  for (uint32_t phase = 0; phase < nr_phases; phase++) {
    auto target_kops = target_kops_vec[phase];
    auto duration_us = duration_us_vec[phase];
    cur_us = gen_reqs(all_reqs, num_threads, target_kops_vec[phase],
                      duration_us, cur_us);
    if (phase == nr_phases - 1)
      break;
    // transition phase
    const auto trans_dur_step_us = transition_us_vec[phase] / kTransSteps;
    const auto next_target_kops = target_kops_vec[phase + 1];
    const auto trans_step_kops = (next_target_kops - target_kops) / kTransSteps;
    auto transition_kops = target_kops;
    for (uint32_t step = 0; step < kTransSteps; step++) {
      cur_us = gen_reqs(all_reqs, num_threads, transition_kops,
                        trans_dur_step_us, cur_us);
      transition_kops += trans_step_kops;
    }
  }

  return cur_us;
}

std::vector<Trace> Perf::benchmark(std::vector<PerfRequestWithTime>* all_reqs,
                                   uint32_t num_threads,
                                   uint64_t miss_ddl_thresh_us) {
  std::vector<std::thread> threads;
  std::vector<Trace> all_traces[num_threads];

  for (uint32_t i = 0; i < num_threads; i++) {
    all_traces[i].reserve(all_reqs[i].size());
  }

  for (uint32_t i = 0; i < num_threads; i++) {
    threads.emplace_back(
        [&, &reqs = all_reqs[i], &traces = all_traces[i], tid = i] {
          int nr_succ = 0;
          auto start_us = Time::get_us();

          for (const auto& req : reqs) {
            auto relative_us = Time::get_us() - start_us;
            if (req.start_us > relative_us) {
              std::this_thread::sleep_for(
                  std::chrono::microseconds(req.start_us - relative_us));
            } else if (req.start_us + miss_ddl_thresh_us < relative_us) {
              continue;
            }
            Trace trace;
            trace.absl_start_us = Time::get_us();
            trace.start_us = trace.absl_start_us - start_us;
            bool ok = adapter_.serve_req(tid, req.req.get());
            trace.duration_us = Time::get_us() - start_us - trace.start_us;
            if (ok) {
              traces.push_back(trace);
              nr_succ++;
              if (nr_succ % kReportBatch == 0) {
                succ_ops += nr_succ;
                nr_succ = 0;
              }
            }
          }
        });
  }

  for (auto& thread : threads) {
    thread.join();
  }

  std::vector<Trace> gathered_traces;
  for (uint32_t i = 0; i < num_threads; i++) {
    gathered_traces.insert(gathered_traces.end(), all_traces[i].begin(),
                           all_traces[i].end());
  }
  return gathered_traces;
}

void Perf::run(uint32_t num_threads,
               double target_kops,
               uint64_t duration_us,
               uint64_t warmup_us,
               uint64_t miss_ddl_thresh_us) {
  init_time = std::chrono::high_resolution_clock::now();
  std::vector<PerfRequestWithTime> all_warmup_reqs[num_threads];
  std::vector<PerfRequestWithTime> all_perf_reqs[num_threads];

  MIDAS_LOG(kInfo) << "Start generating requests...";
  gen_reqs(all_warmup_reqs, num_threads, target_kops, warmup_us);
  gen_reqs(all_perf_reqs, num_threads, target_kops, duration_us);

  MIDAS_LOG(kInfo) << "Start warm up...";
  benchmark(all_warmup_reqs, num_threads, miss_ddl_thresh_us);

  bool stop = false;
  std::unique_ptr<std::thread> report_thd;
  if (kEnableReporter) {
    report_thd = std::make_unique<std::thread>([&] {
      while (!stop) {
        uint64_t duration_us = kReportInterval * to_us;
        std::this_thread::sleep_for(std::chrono::microseconds(duration_us));
        report_tput(duration_us);
        record_mem();
        record_gced();
        record_costs();
      }
      dump_tput();
      dump_mem();
      dump_gced();
      dump_costs();
    });
  }

  MIDAS_LOG(kInfo) << "Start perf test...";
  start_perf_time = std::chrono::high_resolution_clock::now();
  dump_perf_start();

  traces_ =
      std::move(benchmark(all_perf_reqs, num_threads, miss_ddl_thresh_us));

  stop = true;
  if (report_thd)
    report_thd->join();

  if (kEnableReporter) {
    dump_avg_lat();
    dump_nth_lat(50);
    dump_nth_lat(90);
    dump_nth_lat(99);
  }

  auto real_duration_us =
      std::accumulate(traces_.begin(), traces_.end(), static_cast<uint64_t>(0),
                      [](uint64_t ret, Trace t) {
                        return std::max(ret, t.start_us + t.duration_us);
                      });
  real_kops_ = static_cast<double>(traces_.size()) / (real_duration_us / 1000);
}

void Perf::run_phased(uint32_t num_threads,
                      std::vector<double> target_kops_vec,
                      std::vector<uint64_t>& duration_us_vec,
                      std::vector<uint64_t>& transition_us_vec,
                      double warmup_kops,
                      uint64_t warmup_us,
                      uint64_t miss_ddl_thresh_us) {
  std::vector<PerfRequestWithTime> all_warmup_reqs[num_threads];
  std::vector<PerfRequestWithTime> all_perf_reqs[num_threads];
  auto cur_us = gen_reqs(all_warmup_reqs, num_threads, warmup_kops, warmup_us);
  gen_phased_reqs(all_perf_reqs, num_threads, target_kops_vec, duration_us_vec,
                  transition_us_vec, cur_us);

  benchmark(all_warmup_reqs, num_threads, miss_ddl_thresh_us);

  bool stop = false;
  std::unique_ptr<std::thread> report_thd;
  if (kEnableReporter) {
    report_thd = std::make_unique<std::thread>([&] {
      while (!stop) {
        uint64_t duration_us = kReportInterval * to_us;
        std::this_thread::sleep_for(std::chrono::microseconds(duration_us));
        report_tput(duration_us);
      }
      dump_tput();
    });
  }

  traces_ =
      std::move(benchmark(all_perf_reqs, num_threads, miss_ddl_thresh_us));

  stop = true;
  if (report_thd)
    report_thd->join();

  auto real_duration_us =
      std::accumulate(traces_.begin(), traces_.end(), static_cast<uint64_t>(0),
                      [](uint64_t ret, Trace t) {
                        return std::max(ret, t.start_us + t.duration_us);
                      });
  real_kops_ = static_cast<double>(traces_.size()) / (real_duration_us / 1000);
}

uint64_t Perf::get_average_lat() {
  if (trace_format_ != kSortedByDuration) {
    std::sort(traces_.begin(), traces_.end(),
              [](const Trace& x, const Trace& y) {
                return x.duration_us < y.duration_us;
              });
    trace_format_ = kSortedByDuration;
  }

  auto sum = std::accumulate(
      traces_.begin(), traces_.end(), 0ULL,
      [](uint64_t sum, const Trace& t) { return sum + t.duration_us; });
  return sum / traces_.size();
}

std::vector<Trace> Perf::get_timeseries_avg_lats(uint64_t interval_us) {
  std::vector<Trace> timeseries;
  if (trace_format_ != kSortedByStart) {
    std::sort(
        traces_.begin(), traces_.end(),
        [](const Trace& x, const Trace& y) { return x.start_us < y.start_us; });
    trace_format_ = kSortedByStart;
  }

  auto cur_win_us = traces_.front().start_us;
  auto absl_cur_win_us = traces_.front().absl_start_us;
  std::vector<uint64_t> win_durations;
  for (auto& trace : traces_) {
    if (cur_win_us + interval_us < trace.start_us) {
      if (win_durations.size() >= 100) {
        auto avg =
            std::reduce(win_durations.begin(), win_durations.end(), 0ULL) /
            win_durations.size();
        timeseries.emplace_back(absl_cur_win_us, cur_win_us, avg);
      }
      cur_win_us += interval_us;
      absl_cur_win_us += interval_us;
      win_durations.clear();
    }
    win_durations.push_back(trace.duration_us);
  }

  return timeseries;
}

uint64_t Perf::get_nth_lat(double nth) {
  if (trace_format_ != kSortedByDuration) {
    std::sort(traces_.begin(), traces_.end(),
              [](const Trace& x, const Trace& y) {
                return x.duration_us < y.duration_us;
              });
    trace_format_ = kSortedByDuration;
  }

  size_t idx = nth / 100.0 * traces_.size();
  return traces_[idx].duration_us;
}

std::vector<Trace> Perf::get_timeseries_nth_lats(uint64_t interval_us,
                                                 double nth) {
  std::vector<Trace> timeseries;
  if (trace_format_ != kSortedByStart) {
    std::sort(
        traces_.begin(), traces_.end(),
        [](const Trace& x, const Trace& y) { return x.start_us < y.start_us; });
    trace_format_ = kSortedByStart;
  }

  auto cur_win_us = traces_.front().start_us;
  auto absl_cur_win_us = traces_.front().absl_start_us;
  std::vector<uint64_t> win_durations;
  for (auto& trace : traces_) {
    if (cur_win_us + interval_us < trace.start_us) {
      if (win_durations.size() >= 100) {
        std::sort(win_durations.begin(), win_durations.end());
        size_t idx = nth / 100.0 * win_durations.size();
        timeseries.emplace_back(absl_cur_win_us, cur_win_us,
                                win_durations[idx]);
      }
      cur_win_us += interval_us;
      absl_cur_win_us += interval_us;
      win_durations.clear();
    }
    win_durations.push_back(trace.duration_us);
  }

  return timeseries;
}

double Perf::get_real_kops() const {
  return real_kops_;
}

const std::vector<Trace>& Perf::get_traces() const {
  return traces_;
}

void Perf::report_tput(uint64_t duration_us) {
  float tput = succ_ops * 1000.0 / duration_us;
  MIDAS_LOG(kInfo) << "Tput: " << tput << " Kops";
  tputs_.emplace_back(tput);
  succ_ops = 0;
}

void Perf::record_mem() {
  CachePool *pool = CacheManager::global_cache_manager()->get_pool(name);
  auto rmanager = pool->get_rmanager();

  uint64_t nr_local_mem = rmanager->NumRegionInUse(LOCAL_DRAM);
  uint64_t nr_local_mem_limit = rmanager->NumRegionLimit(LOCAL_DRAM);
  uint64_t nr_far_mem = rmanager->NumRegionInUse(FAR_DRAM);
  uint64_t nr_far_mem_limit = rmanager->NumRegionLimit(FAR_DRAM);
  
  total_mem_usage_.emplace_back(nr_local_mem + nr_far_mem, nr_local_mem_limit + nr_far_mem_limit);
  local_mem_usage_.emplace_back(nr_local_mem, nr_local_mem_limit);
  far_mem_usage_.emplace_back(nr_far_mem, nr_far_mem_limit);
}

void Perf::dump_perf_start() {
  std::ofstream perf_start_file(name + "_perf_start.txt");
  std::chrono::duration<double> duration = start_perf_time - init_time;
  MIDAS_LOG(kInfo) << "duration: " << duration.count();
  // MIDAS_LOG_PRINTF(kInfo, "duration: %lf\n", duration.count());
  perf_start_file << (int)duration.count();
  perf_start_file.close();
}

void Perf::record_gced() {
  CachePool *pool = CacheManager::global_cache_manager()->get_pool(name);
  auto evacuator = pool->get_evacuator();

  swap_mem_.emplace_back(evacuator->nr_local_gced[0]);
  local_recl_mem_.emplace_back(evacuator->nr_local_gced[1]);
  local_force_mem_.emplace_back(evacuator->nr_local_gced[2]);
  far_recl_mem_.emplace_back(evacuator->nr_far_gced[0]);
  far_force_mem_.emplace_back(evacuator->nr_far_gced[2]);

  MB_swap_mem_.emplace_back(evacuator->B_local_gced[0] * 2 / kHugePageSize);
  MB_local_recl_mem_.emplace_back(evacuator->B_local_gced[1] * 2 / kHugePageSize);
  MB_local_force_mem_.emplace_back(evacuator->B_local_gced[2] * 2 / kHugePageSize);
  MB_far_recl_mem_.emplace_back(evacuator->B_far_gced[0] * 2 / kHugePageSize);
  MB_far_force_mem_.emplace_back(evacuator->nr_far_gced[2] * 2 / kHugePageSize);

  evacuator->reset_nr_gced();
}

void Perf::record_costs() {
  CachePool *pool = CacheManager::global_cache_manager()->get_pool(name);

  uint64_t swap_in_cycles = pool->stats.swap_in_cycles;
  uint64_t swap_in_bytes = pool->stats.swap_in_bytes;

  uint64_t swap_out_cycles = pool->stats.swap_out_cycles;
  uint64_t swap_out_bytes = pool->stats.swap_out_bytes;

  uint64_t recon_cycles = pool->stats.recon_cycles;
  uint64_t recon_bytes = pool->stats.recon_bytes;

  float swap_in_cost = swap_in_bytes ? static_cast<float>(swap_in_cycles) / swap_in_bytes : 0.0f;
  float swap_out_cost = swap_out_bytes ? static_cast<float>(swap_out_cycles) / swap_out_bytes : 0.0f;
  float recon_cost = recon_bytes ? static_cast<float>(recon_cycles) / recon_bytes : 0.0f;

  swap_in_costs_.emplace_back(swap_in_cost);
  swap_out_costs_.emplace_back(swap_out_cost);
  recon_costs_.emplace_back(recon_cost);

  pool->stats.reset_costs();
}

void Perf::dump_tput() {
  std::ofstream tput_file(name + "_tput.txt");
  if (!tput_file.good())
    return;
  for (auto tput : tputs_)
    tput_file << tput << "\t";
  tput_file << std::endl;
  tput_file.close();
}

void Perf::dump_mem() {
  std::ofstream mem_file(name + "_mem.txt");
  if (!mem_file.good())
    return;

  for (auto usage : total_mem_usage_)
    mem_file << usage.first << "\t";
  mem_file << std::endl;
  for (auto usage : total_mem_usage_)
    mem_file << usage.second << "\t";
  mem_file << std::endl;

  for (auto usage : local_mem_usage_)
    mem_file << usage.first << "\t";
  mem_file << std::endl;
  for (auto usage : local_mem_usage_)
    mem_file << usage.second << "\t";
  mem_file << std::endl;

  for (auto usage : far_mem_usage_)
    mem_file << usage.first << "\t";
  mem_file << std::endl;
  for (auto usage : far_mem_usage_)
    mem_file << usage.second << "\t";
  mem_file << std::endl;

  mem_file.close();
}

void Perf::dump_gced() {
  std::ofstream gced_file(name + "_gced_mem.txt");
  if (!gced_file.good())
    return;

  for (auto gced : swap_mem_)
    gced_file << gced << "\t";
  gced_file << std::endl;

  for (auto gced : local_recl_mem_)
    gced_file << gced << "\t";
  gced_file << std::endl;

  for (auto gced : local_force_mem_)
    gced_file << gced << "\t";
  gced_file << std::endl;

  for (auto gced : far_recl_mem_)
    gced_file << gced << "\t";
  gced_file << std::endl;

  for (auto gced : far_force_mem_)
    gced_file << gced << "\t";
  gced_file << std::endl;


  gced_file << std::fixed << std::setprecision(2);
  for (auto gced : MB_swap_mem_)
    gced_file << gced << "\t";
  gced_file << std::endl;

  for (auto gced : MB_local_recl_mem_)
    gced_file << gced << "\t";
  gced_file << std::endl;

  for (auto gced : MB_local_force_mem_)
    gced_file << gced << "\t";
  gced_file << std::endl;

  for (auto gced : MB_far_recl_mem_)
    gced_file << gced << "\t";
  gced_file << std::endl;

  for (auto gced : MB_far_force_mem_)
    gced_file << gced << "\t";
  gced_file << std::endl;
  
  gced_file.close();
}

void Perf::dump_costs() {
  std::ofstream costs_file(name + "_costs.txt");
  if (!costs_file.good())
    return;

  for (auto cost : swap_in_costs_)
    costs_file << cost << "\t";
  costs_file << std::endl;

  for (auto cost : swap_out_costs_)
    costs_file << cost << "\t";
  costs_file << std::endl;

  for (auto cost : recon_costs_)
    costs_file << cost << "\t";
  costs_file << std::endl;

  costs_file.close();
}

void Perf::dump_avg_lat() {
  std::ofstream avg_lat_file(name + "_avg_lat.txt");
  if (!avg_lat_file.good())
    return;
  std::vector<Trace> avg_lat_traces =
      std::move(get_timeseries_avg_lats(5 * to_us));
  for (auto& trace : avg_lat_traces)
    avg_lat_file << trace.duration_us << "\t";
  avg_lat_file << std::endl;
  avg_lat_file.close();
}

void Perf::dump_nth_lat(double nth) {
  std::string dump_file_name =
      name + "_p" + std::to_string(int(nth)) + "_lat.txt";
  std::ofstream nth_lat_file(dump_file_name);
  if (!nth_lat_file.good())
    return;
  std::vector<Trace> nth_lat_traces =
      std::move(get_timeseries_nth_lats(5 * to_us, nth));
  for (auto& trace : nth_lat_traces)
    nth_lat_file << trace.duration_us << "\t";
  nth_lat_file << std::endl;
  nth_lat_file.close();
}
}  // namespace rosin