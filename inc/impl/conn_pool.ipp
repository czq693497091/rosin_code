#pragma once

#include "logging.hpp"

namespace rosin {

/** Connection Pool */
inline ConnPool::ConnPool(const char* ip, uint16_t port)
  : ip_(ip), port_(port) {}

inline ConnPool::~ConnPool() {
  for (const auto &fd : freelist_)
    close(fd);
}

inline SocketFd ConnPool::pop() {
  std::unique_lock<std::mutex> ul(mtx_);
  SocketFd fd = -1;
  if (UNLIKELY(freelist_.empty())) {
    fd = utils::open_and_connect(ip_.c_str(), port_);  // open socket (lazy)
    return fd;
  }
  fd = freelist_.front();
  freelist_.pop_front();
  return fd;
}

inline void ConnPool::push(SocketFd fd) {
  std::unique_lock<std::mutex> ul(mtx_);
  freelist_.push_back(fd);
}

inline ConnPool* ConnPool::get_global_conn_pool() {
  static std::mutex mtx_;
  static std::unique_ptr<ConnPool> pool_;

  if (pool_.get())
    return pool_.get();
  std::unique_lock<std::mutex> ul(mtx_);
  if (pool_.get())
    return pool_.get();
  pool_ = std::make_unique<ConnPool>(kDefaultIP, kDefaultPort);
  return pool_.get();
}

// inline ConnContext::ConnContext()  {}

/** Connection Context */
template <bool Lazy>
inline TCPConnContext<Lazy>::TCPConnContext(ConnPool* pool) : fd_(-1), pool_(pool) {
  if (!pool_)
    pool_ = ConnPool::get_global_conn_pool();
  if constexpr (!Lazy) {
    fd_ = pool_->pop();
  }
}

template <bool Lazy>
inline TCPConnContext<Lazy>::~TCPConnContext() {
  if (fd_ == -1)
    return;
  pool_->push(fd_);
}

template <bool Lazy>
inline void TCPConnContext<Lazy>::alloc(uint64_t* addr, uint32_t* rkey) {
  if constexpr (Lazy) {
    if (UNLIKELY(fd_ == -1))
      fd_ = pool_->pop();
  }

  std::this_thread::sleep_for(std::chrono::microseconds(15));
  uint8_t req = FAR_ALLOC;
  utils::send_until(fd_, &req, sizeof(req));
  utils::recv_until(fd_, addr, sizeof(*addr));
}

template <bool Lazy>
inline void TCPConnContext<Lazy>::free(const uint64_t addr) {
  if constexpr (Lazy) {
    if (UNLIKELY(fd_ == -1))
      fd_ = pool_->pop();
  }

  std::this_thread::sleep_for(std::chrono::microseconds(15));
  uint8_t req = FAR_FREE;
  utils::send_2_until(fd_, &req, sizeof(req), &addr, sizeof(addr));
  uint8_t ack;
  utils::recv_until(fd_, &ack, sizeof(ack));
}

template <bool Lazy>
inline bool TCPConnContext<Lazy>::read(void* dst,
                                    uint64_t addr,
                                    size_t size,
                                    int64_t offset) {
  if constexpr (Lazy) {
    if (UNLIKELY(fd_ == -1))
      fd_ = pool_->pop();
  }

  std::this_thread::sleep_for(std::chrono::microseconds(15));
  uint8_t req[kFarMemOpCodeLen + kAddressLen + kSizeLen + kOffsetLen];
  uint8_t* cursor = req;

  *cursor = FAR_READ;
  cursor += kFarMemOpCodeLen;
  *reinterpret_cast<uint64_t*>(cursor) = addr;
  cursor += kAddressLen;
  *reinterpret_cast<size_t*>(cursor) = size;
  cursor += kSizeLen;
  *reinterpret_cast<int64_t*>(cursor) = offset;

  utils::send_until(fd_, req, sizeof(req));
  utils::recv_until(fd_, dst, size);

  return true;
}
template <bool Lazy>
inline bool TCPConnContext<Lazy>::read(int n,
                                    void* dst[],
                                    uint64_t addr,
                                    size_t size[],
                                    int64_t offset[]) {
  if constexpr (Lazy) {
    if (UNLIKELY(fd_ == -1))
      fd_ = pool_->pop();
  }

  // merge adjacent objects with offset 0
  std::vector<size_t> merged_sizes(1, size[0]);
  std::vector<int64_t> merged_offsets(1, offset[0]);
  for (int i = 1; i < n; ++i) {
    if (offset[i] != 0) {
      merged_offsets.push_back(offset[i]);
      merged_sizes.push_back(size[i]);
    } else {  // merge
      merged_sizes.back() += size[i];
    }
  }
  uint32_t merged_n = merged_sizes.size();  // after merge

  uint8_t req[kFarMemOpCodeLen + kAddressLen + kNumberLen];
  uint8_t* cursor = req;

  *cursor = FAR_DISCRETE_READ;
  cursor += kFarMemOpCodeLen;
  *reinterpret_cast<uint64_t*>(cursor) = addr;
  cursor += kAddressLen;
  *reinterpret_cast<uint32_t*>(cursor) = merged_n;

  const void* t_bufs[3] = {req, merged_sizes.data(), merged_offsets.data()};
  size_t t_expects[3] = {sizeof(req), merged_n * sizeof(size_t),
                         merged_n * sizeof(int64_t)};
  utils::send_n_until(fd_, 3, t_bufs, t_expects);
  utils::recv_n_until(fd_, n, dst, size);

  return true;
}

template <bool Lazy>
inline bool TCPConnContext<Lazy>::write(const void* src,
                                     uint64_t addr,
                                     size_t size,
                                     int64_t offset) {
  if constexpr (Lazy) {
    if (UNLIKELY(fd_ == -1))
      fd_ = pool_->pop();
  }

  std::this_thread::sleep_for(std::chrono::microseconds(15));
  uint8_t req[kFarMemOpCodeLen + kAddressLen + kSizeLen + kOffsetLen];
  uint8_t* cursor = req;

  *cursor = FAR_WRITE;
  cursor += kFarMemOpCodeLen;
  *reinterpret_cast<uint64_t*>(cursor) = addr;
  cursor += kAddressLen;
  *reinterpret_cast<size_t*>(cursor) = size;
  cursor += kSizeLen;
  *reinterpret_cast<int64_t*>(cursor) = offset;

  utils::send_2_until(fd_, req, sizeof(req), src, size);
  uint8_t ack;
  utils::recv_until(fd_, &ack, sizeof(ack));

  return true;
}

template <bool Lazy>
inline void TCPConnContext<Lazy>::offload(std::vector<uint64_t> &plan) {
  if constexpr (Lazy) {
    if (UNLIKELY(fd_ == -1))
      fd_ = pool_->pop();
  }
  
  std::this_thread::sleep_for(std::chrono::microseconds(15));
  uint8_t req[kFarMemOpCodeLen + kNumberLen];
  uint8_t *cursor = req;

  *cursor = FAR_OFFLOAD;
  cursor += kFarMemOpCodeLen;
  *reinterpret_cast<uint32_t *>(cursor) = plan.size();

  utils::send_2_until(fd_, req, sizeof(req), plan.data(), plan.size() * sizeof(uint64_t));
  uint8_t ack;
  utils::recv_until(fd_, &ack, sizeof(ack));
}

template <bool Lazy>
inline bool TCPConnContext<Lazy>::write(int n,
                                     const void* src[],
                                     uint64_t addr,
                                     size_t size[],
                                     int64_t offset[]) {
  if constexpr (Lazy) {
    if (UNLIKELY(fd_ == -1))
      fd_ = pool_->pop();
  }

  // merge adjacent objects with offset 0
  std::vector<size_t> merged_sizes(1, size[0]);
  std::vector<int64_t> merged_offsets(1, offset[0]);
  for (int i = 1; i < n; ++i) {
    if (offset[i] != 0) {
      merged_offsets.push_back(offset[i]);
      merged_sizes.push_back(size[i]);
    } else {  // merge
      merged_sizes.back() += size[i];
    }
  }
  uint32_t merged_n = merged_sizes.size();  // after merge

  uint8_t req[kFarMemOpCodeLen + kAddressLen + kNumberLen];
  uint8_t* cursor = req;

  *cursor = FAR_DISCRETE_WRITE;
  cursor += kFarMemOpCodeLen;
  *reinterpret_cast<uint64_t*>(cursor) = addr;
  cursor += kAddressLen;
  *reinterpret_cast<uint32_t*>(cursor) = merged_n;

  const void* t_bufs[3] = {req, merged_sizes.data(), merged_offsets.data()};
  size_t t_expects[3] = {sizeof(req), merged_n * sizeof(size_t),
                         merged_n * sizeof(int64_t)};
  utils::send_n_until(fd_, 3, t_bufs, t_expects);
  utils::send_n_until(fd_, n, src, size);
  uint8_t ack;
  utils::recv_until(fd_, &ack, sizeof(ack));

  return true;
}
}  // namespace rosin