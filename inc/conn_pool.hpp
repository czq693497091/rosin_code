#pragma once

#include <cstdint>
#include <memory>
#include <vector>
#include <list>
#include <thread>
#include <chrono>

#include "shm_types.hpp"
#include "rdma_server_types.hpp"
#include "resource_manager.hpp"

namespace rosin {
using SocketFd = int32_t;

static constexpr char kDefaultIP[] = "192.168.11.118";
// static constexpr char kDefaultIP[] = "127.0.0.1";
static constexpr uint16_t kDefaultPort = 1234;

class ConnPool {
private:
  static constexpr double kInitAvailRatio = 0.2;
public:
  ConnPool(const char* ip, uint16_t port);
  ~ConnPool();

  SocketFd pop();
  void push(SocketFd fd);

  static ConnPool* get_global_conn_pool();
private:
  const std::string ip_;
  uint16_t port_;
  std::mutex mtx_;
  std::list<SocketFd> freelist_;
};

class RDMAConnPool {
// private:
//   static constexpr double kInitAvailRatio = 0.2;
public:
  RDMAConnPool();
  ~RDMAConnPool();

  std::shared_ptr<RDMAClient> pop_client();

  void push_client(std::shared_ptr<RDMAClient> client);

  static RDMAConnPool* get_rdma_global_conn_pool();
private:
  std::mutex mtx_;
  std::mutex global_pool_mtx_;
  std::list<std::shared_ptr<RDMAClient>> client_freelist;
};


class ConnContext {
public:
  // ConnContext();
  // ~ConnContext();

  virtual void alloc(uint64_t* addr, uint32_t *rkey = nullptr) = 0;
  virtual void free(const uint64_t addr) = 0;
  virtual bool read(void* dst, uint64_t addr, size_t size, int64_t offset) = 0;
  virtual bool read(int n, void* dst[], uint64_t addr, size_t size[], int64_t offset[]) = 0;
  virtual bool write(const void* src, uint64_t addr, size_t size, int64_t offset) = 0;
  virtual bool write(int n, const void* src[], uint64_t addr, size_t size[], int64_t offset[]) = 0;
  virtual void offload(std::vector<uint64_t> &plan) { /* Not implemented! */}
};

/**
 * This is a simulated CXL device since we do not have CXL switch now.
 * We use the simulated latency defined in shm_types.hpp
 */
class CXLConnContext : public ConnContext{
public:
  // ConnContext();
  // ~ConnContext();
  void alloc(uint64_t* addr, uint32_t *rkey = nullptr) override;
  void free(const uint64_t addr) override;
  bool read(void* dst, uint64_t addr, size_t size, int64_t offset) override;
  bool read(int n, void* dst[], uint64_t addr, size_t size[], int64_t offset[]) override;
  bool write(const void* src, uint64_t addr, size_t size, int64_t offset) override;
  bool write(int n, const void* src[], uint64_t addr, size_t size[], int64_t offset[]) override;
};



template<bool Lazy = false> class TCPConnContext : public ConnContext {
public:
  TCPConnContext(ConnPool* pool = nullptr);
  ~TCPConnContext();

  void alloc(uint64_t* addr, uint32_t *rkey = nullptr) override;
  void free(const uint64_t addr) override;
  bool read(void* dst, uint64_t addr, size_t size, int64_t offset) override;
  bool read(int n, void* dst[], uint64_t addr, size_t size[], int64_t offset[]);
  bool write(const void* src, uint64_t addr, size_t size, int64_t offset) override;
  bool write(int n, const void* src[], uint64_t addr, size_t size[], int64_t offset[]);
  void offload(std::vector<uint64_t> &plan) override;
private:
  SocketFd fd_;
  ConnPool* pool_;
};

class RDMAConnContext : public ConnContext {
public:
  RDMAConnContext();
  ~RDMAConnContext();

  void alloc(uint64_t* addr, uint32_t *rkey = nullptr) override;
  void free(const uint64_t addr) override;
  void disconnect();
  bool read(void* dst, uint64_t addr, size_t size, int64_t offset) override;
  bool read(int n, void* dst[], uint64_t addr, size_t size[], int64_t offset[]) override;
  bool write(const void* src, uint64_t addr, size_t size, int64_t offset) override;
  bool write(int n, const void* src[], uint64_t addr, size_t size[], int64_t offset[]) override;
  void offload(std::vector<uint64_t> &plan) override;
  

private:
  std::shared_ptr<RDMAClient> client;
  static std::mutex mtx_;
  static std::unordered_map<u_int64_t, uint32_t> chunk_map;
  RDMAConnPool* pool_;
friend class FarRegion;
};

std::shared_ptr<ConnContext> get_conncontext(bool is_lazy = false);
} // namespace rosin

#include "impl/conn_pool.ipp"