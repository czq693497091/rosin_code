#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>
#include <cstddef>
#include <cstdint>
#include <string>

#include "utils.hpp"

#include <cassert>
#include <chrono>
#include <map>
#include <thread>
#include <vector>
#include "time.hpp"

#define EXIT_TEST -1
#define ENABLE_SIMULATE_LATENCY false
#define SIMULATE_LATENCY 1
#define IS_RDMA true
#define IS_CXL false

namespace rosin {

enum CtrlOpCode {
  CONNECT,
  DISCONNECT,
  ALLOC,
  OVERCOMMIT,
  FREE,
  UPDLIMIT,
  UPDLIMIT_REQ,
  FORCE_RECLAIM,
  PROF_STATS,
  SET_WEIGHT,
  SET_LAT_CRITICAL,

  STRATEGY_DECISION,
};

enum CtrlRetCode {
  CONN_SUCC,
  CONN_FAIL,
  MEM_SUCC,
  MEM_FAIL,
};

enum StorageType : uint8_t {
  LOCAL_DRAM,
  FAR_DRAM,
  ALL_DRAM,  // 所有介质相加
  ERROR_DRAM,
  NR_DRAMS = ALL_DRAM,
};

// std::vector<std::pair<StorageType, std::string>> st_vec = {};
static std::map<StorageType, std::string> ST_MAP{
    {LOCAL_DRAM, "local_dram"},
    {FAR_DRAM, "far_dram"},
};

extern std::vector<uint64_t> ctx_write_durs;
extern std::vector<uint64_t> p1_durs;
extern std::vector<uint64_t> p2_durs;
extern std::vector<uint64_t> alloc_durs;
extern std::vector<uint64_t> swap_durs;


struct MemMsg {
  int64_t region_id;
  StorageType st;
  union {
    uint64_t size;
    uint64_t adv_addr;
    float weight;
    bool lat_critical;
  };
  uint32_t rkey;
};

struct CtrlMsg {
  uint64_t id;
  CtrlOpCode op;
  CtrlRetCode ret;
  MemMsg mmsg;

  uint8_t padding[24];
};

// 包含一些不必要信息，后面可以剔除
struct StatsMsg {
  // cache stats
  uint64_t local_hits;
  uint64_t far_hits;
  uint64_t misses;
  
  double miss_penalty;
  // double far_miss_penalty;

  // double local_access_time;
  double recon_time;


  // double far_access_time;
  double local_access_cost;
  double far_access_cost;

  // victim cache stats
  uint32_t vhits;

  // full threshold
  uint32_t local_headroom;
  uint32_t far_headroom;
  StorageType st = LOCAL_DRAM;
};
// int a = sizeof(CtrlMsg);
// int b = sizeof(StatsMsg);
static_assert(sizeof(CtrlMsg) == sizeof(StatsMsg),
              "CtrlMsg and StatsMsg have different size!");

static_assert(!(IS_RDMA && IS_CXL),
              "Only one kind of far memory can be chosen.");
struct VRange {
  VRange() = default;
  VRange(void* addr_, size_t size_) : stt_addr(addr_), size(size_) {}
  VRange(void* addr_, size_t size_, StorageType st_)
      : stt_addr(addr_), size(size_), st(st_) {}

  void* stt_addr;
  size_t size;
  StorageType st;  // 注明存储介质类型

  bool contains(const void* ptr) const noexcept {
    return ptr > stt_addr && ptr < reinterpret_cast<char*>(stt_addr) + size;
  }
};

struct RegionList {
  RegionList() = delete;
  uint64_t size;       // number of elements
  uint64_t regions[];  // a list of region start addresses
};

constexpr static uint32_t kFarMemOpCodeLen = sizeof(uint8_t);
constexpr static uint32_t kAddressLen = sizeof(uint64_t);
constexpr static uint32_t kSizeLen = sizeof(size_t);
constexpr static uint32_t kOffsetLen = sizeof(int64_t);
constexpr static uint32_t kNumberLen = sizeof(uint32_t);
enum FarMemOpCode : uint8_t {
  FAR_READ,
  FAR_DISCRETE_READ,
  FAR_BATCH_READ,
  FAR_WRITE,
  FAR_DISCRETE_WRITE,
  FAR_BATCH_WRITE,
  FAR_ALLOC,
  FAR_BATCH_ALLOC,
  FAR_FREE,
  FAR_BATCH_FREE,
  FAR_OFFLOAD,
};

namespace utils {

static inline bool enable_far() {
  return ST_MAP.find(FAR_DRAM) != ST_MAP.cend();
}

static inline const std::string get_region_name(uint64_t pid,
                                                uint64_t rid,
                                                StorageType st) {
  return "region-" + ST_MAP[st] + "-" + std::to_string(pid) + "-" +
         std::to_string(rid);
}

static inline const std::string get_region_list_shm_name(uint64_t uuid) {
  return "regions-" + std::to_string(uuid);
}

static inline int open_socket() {
  return socket(AF_INET, SOCK_STREAM, 0);
}

static inline struct sockaddr_in get_sockaddr(const char* ip, uint16_t port) {
  return {.sin_family = AF_INET,
          .sin_port = htons(port),
          .sin_addr = {.s_addr = inet_addr(ip)}};
}

static inline int open_and_connect(const char* ip, uint16_t port) {
  int sockfd = open_socket();
  assert(sockfd >= 0);
  struct sockaddr_in addr_in = get_sockaddr(ip, port);
  assert(connect(sockfd, (struct sockaddr*)&addr_in, sizeof(addr_in)) >= 0);
  return sockfd;
}

static inline size_t send_until(int sockfd, const void* buf, size_t expect) {
  size_t real = write(sockfd, reinterpret_cast<const uint8_t*>(buf), expect);
  if (UNLIKELY(real != expect)) {
    // Slow path.
    do {
      real += write(sockfd, reinterpret_cast<const uint8_t*>(buf) + real,
                    expect - real);
    } while (real < expect);
  }
  return real;
}

static inline size_t send_2_until(int sockfd,
                                  const void* buf_0,
                                  size_t expect_0,
                                  const void* buf_1,
                                  size_t expect_1) {
  iovec iovecs[2];
  iovecs[0] = {.iov_base = const_cast<void*>(buf_0), .iov_len = expect_0};
  iovecs[1] = {.iov_base = const_cast<void*>(buf_1), .iov_len = expect_1};

  size_t real = writev(sockfd, iovecs, 2);
  if (UNLIKELY(real != expect_0 + expect_1)) {
    // Slow path.
    do {
      if (LIKELY(real >= expect_0)) {
        real += write(
            sockfd, reinterpret_cast<const uint8_t*>(buf_1) + (real - expect_0),
            expect_1 - (real - expect_0));
      } else {
        iovecs[0].iov_base =
            reinterpret_cast<uint8_t*>(iovecs[0].iov_base) + real;
        iovecs[0].iov_len -= real;
        real += writev(sockfd, iovecs, 2);
      }
    } while (real < expect_0 + expect_1);
  }
  return real;
}

static inline size_t send_n_until(int sockfd,
                                  int n,
                                  const void* bufs[],
                                  size_t expects[],
                                  size_t total = 0) {
  if (n == 0)
    return 0;

  if (n == 1)
    return send_until(sockfd, bufs[0], expects[0]);

  // In case n >= 2.
  iovec* iovecs = (iovec*)malloc(n * sizeof(iovec));
  for (int i = 0; i < n; ++i)
    iovecs[i] = {.iov_base = const_cast<void*>(bufs[i]), .iov_len = expects[i]};

  // `total` is not given. Compute total expects.
  if (total == 0) {
    for (int i = 0; i < n; ++i)
      total += expects[i];
  }

  size_t real = writev(sockfd, iovecs, n);
  if (UNLIKELY(real != total)) {
    // Slow path.
    int iovec_idx = 0;
    size_t last = 0;
    do {
      for (; iovec_idx < n; ++iovec_idx) {
        if (real - last < iovecs[iovec_idx].iov_len) {
          iovecs[iovec_idx].iov_base =
              reinterpret_cast<uint8_t*>(iovecs[iovec_idx].iov_base) +
              (real - last);
          iovecs[iovec_idx].iov_len -= real - last;
          last = real;
          break;
        }
        last += iovecs[iovec_idx].iov_len;
      }
      real += writev(sockfd, iovecs + iovec_idx, n - iovec_idx);
    } while (real < total);
  }

  if (iovecs)
    free(iovecs);
  return real;
}

static inline size_t recv_until(int sockfd, void* buf, size_t expect) {
  size_t real = read(sockfd, reinterpret_cast<uint8_t*>(buf), expect);
  if (UNLIKELY(real != expect)) {
    // Slow path.
    do {
      real +=
          read(sockfd, reinterpret_cast<uint8_t*>(buf) + real, expect - real);
    } while (real < expect);
  }
  return real;
}

static inline size_t recv_2_until(int sockfd,
                                  void* buf_0,
                                  size_t expect_0,
                                  void* buf_1,
                                  size_t expect_1) {
  iovec iovecs[2];
  iovecs[0] = {.iov_base = buf_0, .iov_len = expect_0};
  iovecs[1] = {.iov_base = buf_1, .iov_len = expect_1};

  size_t real = readv(sockfd, iovecs, 2);
  if (UNLIKELY(real != expect_0 + expect_1)) {
    // Slow path.
    do {
      if (LIKELY(real >= expect_0)) {
        real +=
            read(sockfd, reinterpret_cast<uint8_t*>(buf_1) + (real - expect_0),
                 expect_1 - (real - expect_0));
      } else {
        iovecs[0].iov_base =
            reinterpret_cast<uint8_t*>(iovecs[0].iov_base) + real;
        iovecs[0].iov_len -= real;
        real += readv(sockfd, iovecs, 2);
      }
    } while (real < expect_0 + expect_1);
  }
  return real;
}

static inline size_t recv_n_until(int sockfd,
                                  int n,
                                  void* bufs[],
                                  size_t expects[],
                                  size_t total = 0) {
  if (n == 0)
    return 0;

  if (n == 1)
    return recv_until(sockfd, bufs[0], expects[0]);

  // In case n >= 2.
  iovec* iovecs = (iovec*)malloc(n * sizeof(iovec));
  for (int i = 0; i < n; ++i)
    iovecs[i] = {.iov_base = bufs[i], .iov_len = expects[i]};

  // `total` is not given. Compute total expects.
  if (total == 0) {
    for (int i = 0; i < n; ++i)
      total += expects[i];
  }

  size_t real = readv(sockfd, iovecs, n);
  if (UNLIKELY(real != total)) {
    // Slow path.
    int iovec_idx = 0;
    size_t last = 0;
    do {
      for (; iovec_idx < n; ++iovec_idx) {
        if (real - last < iovecs[iovec_idx].iov_len) {
          iovecs[iovec_idx].iov_base =
              reinterpret_cast<uint8_t*>(iovecs[iovec_idx].iov_base) +
              (real - last);
          iovecs[iovec_idx].iov_len -= real - last;
          last = real;
          break;
        }
        last += iovecs[iovec_idx].iov_len;
      }
      real += readv(sockfd, iovecs + iovec_idx, n - iovec_idx);
    } while (real < total);
  }

  if (iovecs)
    free(iovecs);
  return real;
}

static const inline void simulate_lantency() {
  // std::this_thread::sleep_for(std::chrono::nanoseconds(SIMULATE_LATENCY_NS));
  auto stt = rosin::Time::get_cycles_stt();
  // std::this_thread::sleep_for(std::chrono::microseconds(recon_cost));
  // usleep(recon_cost);
  if (!ENABLE_SIMULATE_LATENCY)
    return;

  while (true) {
    volatile int tmp = 0;
    for (int i = 0; i < 10 * SIMULATE_LATENCY; i++)
      tmp++;
    auto ts = rosin::Time::get_cycles_end();
    if ((ts - stt) >= SIMULATE_LATENCY * rosin::kCPUFreq)
      break;
  }
}

}  // namespace utils

}  // namespace rosin