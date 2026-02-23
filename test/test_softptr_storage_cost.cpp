// 需要分配出足够多的数据，使数据既有在本地的，也有在远端的

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <memory>
#include <numeric>
#include <optional>
#include <random>
#include <thread>
#include <vector>

#include "cache_manager.hpp"
#include "object.hpp"
#include "time.hpp"
#include "shm_types.hpp"

#define ACCESS_ONCE(x) \
    (*static_cast<std::remove_reference<decltype(x)>::type volatile *>(&(x)))

using data_t = uint64_t;

constexpr static data_t kWriteContent = 0x1f1f1f1f'1f1f1f1full;
constexpr static int kMeasureTimes = 1'000'000; // 1M times
constexpr static uint64_t kRawMemAccessCycles = 170;
constexpr static uint64_t kCachePoolSize = 100ull * 1024 * 1024 * 1024;

constexpr static int kNumSmallObjs = 1'000'000; // 1M objs
constexpr static int kSmallObjSize = 64;

constexpr static int kNumLargeObjs = 10'000;          // 10K objs
constexpr static int kLargeObjSize = 4 * 1024 * 1024; // 4MB

static std::random_device rd;
static std::mt19937 mt(rd());
static std::uniform_int_distribution<int> dist(0, kNumSmallObjs - 1);

struct SmallObject
{
    char data[kSmallObjSize];

    SmallObject()
    {
        static std::random_device rd;
        static std::mt19937 mt(rd());
        static std::uniform_int_distribution<int> dist('A', 'z');

        for (uint32_t i = 0; i < kSmallObjSize; i++)
        {
            data[i] = dist(mt);
        }
    }
};

void print_lats(std::vector<uint64_t> &durs)
{
    std::sort(durs.begin(), durs.end());
    uint64_t avg = std::reduce(durs.begin(), durs.end(), 0.0) / durs.size();
    auto median = durs[durs.size() / 2];
    auto p90 = durs[durs.size() * 9 / 10];
    auto p99 = durs[durs.size() * 99 / 100];

    printf("avg: %lu, median: %lu, p90: %lu, p99: %lu\n", avg, median, p90, p99);
}

void copy_test(std::vector<rosin::ObjectPtr> objs)
{
    std::vector<uint64_t> durs;
    uint64_t stt, end;
    for (auto &it : objs)
    {
        // stt = rosin::Time::get_cycles_stt();
        // {
            SmallObject obj;
            auto succ = it.copy_from(obj.data, kSmallObjSize);
        // }
        // end = rosin::Time::get_cycles_end();
    }
    // durs.push_back(end - stt);
    // return durs;
}

std::vector<uint64_t> read_test(std::vector<rosin::ObjectPtr> objs){
    uint64_t stt, end;
    std::vector<uint64_t> durs;

    static std::uniform_int_distribution<int> my_dist(0, objs.size() - 1);

    for (int i = 0; i < kMeasureTimes; i++)
    {
        auto idx = my_dist(mt); // 这个索引炸了

        stt = rosin::Time::get_cycles_stt();
        {
            data_t dst;
            objs[idx].copy_to(&dst, sizeof(dst)); // 读数据，拷贝到dst里
        }
        end = rosin::Time::get_cycles_end();
        auto dur_cycles = end - stt;
        if (dur_cycles > kRawMemAccessCycles)
            durs.push_back(dur_cycles);
    }
    return durs;
}


void softptr_read_small_cost()
{
    auto cmanager = rosin::CacheManager::global_cache_manager();
    cmanager->create_pool("small");
    auto pool = cmanager->get_pool("small");
    pool->update_limit(kCachePoolSize);
    auto allocator = pool->get_allocator();

    std::vector<rosin::ObjectPtr> objs, local_objs, far_objs; // 分别用于存放本地和remote的far_obj
    for (int i = 0; i < kNumSmallObjs; i++)
    {
        objs.emplace_back(rosin::ObjectPtr()); // 初始声明的时候这个Objectptr是不含任何东西的
    }
    for (int i = 0; i < kNumSmallObjs; i++)
    {
        auto succ = allocator->alloc_to(kSmallObjSize, &objs[i]); // 这个环节是没有所谓的copy_from和copy_to的
        assert(succ);
        objs[i].get_storage_type() == rosin::LOCAL_DRAM ? local_objs.push_back(objs[i]) : far_objs.push_back(objs[i]);
    }

    std::cout << "copy local objs" << std::endl;
    copy_test(local_objs);
    
    std::cout << "copy far objs" << std::endl;
    copy_test(far_objs);

    std::cout << "local.size(): " << local_objs.size() << ", far.size(): " << far_objs.size() << std::endl;

    auto small_local_durs = read_test(local_objs);
    printf("small_local_durs:\n");
    print_lats(small_local_durs);

    auto small_far_durs = read_test(far_objs);
    printf("small_far_durs:\n");
    print_lats(small_far_durs);
}

int main(){
    softptr_read_small_cost();
}
