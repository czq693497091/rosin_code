#include "inc/server_types.hpp"
#include "shm_types.hpp"
#include "utils.hpp"
#include "logging.hpp"
#include "object.hpp"

namespace rosin {

/** Global settings */
constexpr static uint16_t kDefaultListenPort = 1234;
constexpr static uint32_t kDefaultNumConns = (1 << 10);
constexpr static auto kContAllocDelay = std::chrono::microseconds(100);
constexpr static bool kEnableBoundCheck = false;

Server::Server() : server_fd_(-1), terminated_(false) {
  server_fd_ = utils::open_socket();
  if (server_fd_ == -1)
    MIDAS_ABORT("Failed to create server socket!");

  struct sockaddr_in server_addr = utils::get_sockaddr("0.0.0.0", kDefaultListenPort);

  bind(server_fd_, (struct sockaddr*)&server_addr, sizeof(server_addr));
  if (listen(server_fd_, kDefaultNumConns) == -1)
    MIDAS_ABORT("Failed to listen on server socket!");
}

Server::~Server() {
  terminated_ = true;
  close(server_fd_);

  for (auto& thread : threads_)
    thread.join();
  threads_.clear();
}

void Server::serve() {
  MIDAS_LOG(kInfo) << "Server starts listening...";

  int client_fd;
  struct sockaddr_in client_addr;
  socklen_t client_addr_len = sizeof(client_addr);

  while (!terminated_) {
    client_fd = accept(server_fd_, (struct sockaddr*)&client_addr, &client_addr_len);
    if (client_fd < 0) continue;
    threads_.emplace_back(
      std::thread([this](int fd) { slave_fn(fd); }, client_fd)
    );
  }
}

void Server::slave_fn(int fd) {
  uint8_t opcode;
  ssize_t ret;
  while (!terminated_ && (ret = read(fd, &opcode, sizeof(FarMemOpCode))) > 0) {
    assert(ret == sizeof(FarMemOpCode));
    switch (opcode) {
      case FAR_READ:
        do_read(fd);
        break;
      case FAR_DISCRETE_READ:
        do_dread(fd);
        break;
      case FAR_BATCH_READ:
        do_bread(fd);
        break;
      case FAR_WRITE:
        do_write(fd);
        break;
      case FAR_DISCRETE_WRITE:
        do_dwrite(fd);
        break;
      case FAR_BATCH_WRITE:
        do_bwrite(fd);
        break;
      case FAR_ALLOC:
        do_alloc(fd);
        break;
      case FAR_BATCH_ALLOC:
        do_balloc(fd);
        break;
      case FAR_FREE:
        do_free(fd);
        break;
      case FAR_BATCH_FREE:
        do_bfree(fd);
        break;
      case FAR_OFFLOAD:
        do_offload(fd);
        break;
      default: 
        MIDAS_LOG_PRINTF(kError, "Recved unknown opcode: %d\n", opcode);
    }
  }
  close(fd);
}

// Request:
// | opcode = FAR_READ(1B) | addr(8B) | size(8B) | offset(8B) |
// Response:
// | data(Size B) |
void Server::do_read(int fd) {
  uint8_t req[kAddressLen + kSizeLen + kOffsetLen];
  uint8_t* cursor = req;

  utils::recv_until(fd, req, sizeof(req));
  auto addr = *reinterpret_cast<uint64_t*>(cursor);
  cursor += kAddressLen;
  auto size = *reinterpret_cast<size_t*>(cursor);
  cursor += kSizeLen;
  auto offset = *reinterpret_cast<int64_t*>(cursor);

  if constexpr (kEnableBoundCheck) {  // bound check
    if (mem_area_.find(round_to_align(addr, kHugePageSize)) == mem_area_.end() 
        || offset + size > kHugePageSize)
      MIDAS_ABORT("Out of boundary @ 0x%lx", addr);
  }
  utils::send_until(fd, reinterpret_cast<void*>(ptr_offset(addr, offset)), size);

  MIDAS_LOG_PRINTF(kDebug, "Read %ld bytes of Object @ 0x%lx\n", size, addr);
}

// Request:
// | opcode = FAR_DISCRETE_READ(1B) | addr(8B) | n(4B) |
// | size(8B) | ... n ... | size(8B) | offset(8B) | ... n ... | offset(8B) |
// Response:
// | data(Size B) |
// Note: No bound check here.
void Server::do_dread(int fd) {
  uint8_t req[kAddressLen + kNumberLen];
  uint8_t* cursor = req;

  utils::recv_until(fd, &req, sizeof(req));
  auto stt_addr = *reinterpret_cast<uint64_t*>(cursor);
  cursor += kAddressLen;
  auto n = *reinterpret_cast<int*>(cursor);

  std::vector<void*> addrs(n, reinterpret_cast<void*>(stt_addr));
  std::vector<size_t> sizes(n);
  std::vector<int64_t> offsets(n);

  utils::recv_2_until(fd, sizes.data(), n * sizeof(size_t),
                          offsets.data(), n * sizeof(int64_t));
  
  for (int i = 0; i < n; ++i)
    addrs[i] = reinterpret_cast<uint8_t*>(addrs[i]) + offsets[i];
  
  size_t total = utils::send_n_until(
    fd, n, const_cast<const void**>(addrs.data()), sizes.data());

  MIDAS_LOG_PRINTF(kDebug, "Read %ld bytes of Objects @ 0x%lx\n", total, stt_addr);
}

// Request:
// | opcode = FAR_BATCH_READ(1B) | ...
// Response:
// | data(size B) |
void Server::do_bread(int fd) {
  MIDAS_ABORT("Not implemented yet!");
}

// Request:
// | opcode = FAR_WRITE(1B) | addr(8B) | size(8B) | offset(8B) |
// | data(size B) |
// Response:
// | ack(1B) |
void Server::do_write(int fd) {
  uint8_t req[kAddressLen + kSizeLen + kOffsetLen];
  uint8_t* cursor = req;

  utils::recv_until(fd, req, sizeof(req));
  auto addr = *reinterpret_cast<uint64_t*>(cursor);
  cursor += kAddressLen;
  auto size = *reinterpret_cast<uint32_t*>(cursor);
  cursor += kSizeLen;
  auto offset = *reinterpret_cast<uint32_t*>(cursor);

  if constexpr (kEnableBoundCheck) {
    if (mem_area_.find(round_to_align(addr, kHugePageSize)) == mem_area_.end() 
        || offset + size > kHugePageSize)
      MIDAS_ABORT("Out of boundary @ 0x%lx", addr);
  }
  utils::recv_until(fd, reinterpret_cast<void*>(ptr_offset(addr, offset)), size);

  uint8_t ack;
  utils::send_until(fd, &ack, sizeof(ack));

  MIDAS_LOG_PRINTF(kDebug, "Write %u bytes of Object @ 0x%lx\n", size, addr);
}

// Request:
// | opcode = FAR_DISCRETE_WRITE(1B) | addr(8B) | n(4B) |
// | size(8B) | ... n ... | size(8B) | offset(8B) | ... n ... | offset(8B) |
// Response:
// | ack(1B) |
// Note: No bound check here.
void Server::do_dwrite(int fd) {
  uint8_t req[kAddressLen + kNumberLen];
  uint8_t* cursor = req;

  utils::recv_until(fd, &req, sizeof(req));
  auto stt_addr = *reinterpret_cast<uint64_t*>(cursor);
  cursor += kAddressLen;
  auto n = *reinterpret_cast<int*>(cursor);

  std::vector<void*> addrs(n, reinterpret_cast<void*>(stt_addr));
  std::vector<size_t> sizes(n);
  std::vector<int64_t> offsets(n);

  utils::recv_2_until(fd, sizes.data(), n * sizeof(size_t),
                          offsets.data(), n * sizeof(int64_t));

  for (int i = 0; i < n; ++i)
    addrs[i] = reinterpret_cast<uint8_t*>(addrs[i]) + offsets[i];

  size_t total = utils::recv_n_until(fd, n, addrs.data(), sizes.data()); 

  uint8_t ack;
  utils::send_until(fd, &ack, sizeof(ack));

  MIDAS_LOG_PRINTF(kDebug, "Write %ld bytes of Objects @ 0x%lx\n", total, stt_addr);
}

// Request:
// | opcode = FAR_BATCH_WRITE(1B) | ...
// Response:
// | ack(1B) |
void Server::do_bwrite(int fd) {
  MIDAS_ABORT("Not implemented yet!");
}

// Request:
// | opcode = FAR_ALLOC(1B) |
// Response:
// | addr(8B) |
void Server::do_alloc(int fd) {
  // allocate huge page (config /sys/kernel/mm/hugepages-2048kB/nr_hugepages)
  int prot = PROT_READ | PROT_WRITE;
  int flags = MAP_PRIVATE | MAP_HUGETLB | MAP_ANONYMOUS;
  void* addr = mmap(NULL, kHugePageSize, prot, flags, -1, 0);
  if (addr == MAP_FAILED)
    MIDAS_LOG(kError) << "Failed to allocate huge page memory!";

  mtx_.lock();
  mem_area_.emplace(reinterpret_cast<uint64_t>(addr));
  mtx_.unlock();

  utils::send_until(fd, &addr, sizeof(addr));

  MIDAS_LOG_PRINTF(kDebug, "Alloc page @ 0x%lx\n", (long unsigned int) addr);
}

// Request:
// | opcode = FAR_BATCH_ALLOC(1B) | n(4B) |
// Response:
// | nr_allocated(4B) | addr(8B) | ... nr_allocated ... | addr(8B) |
void Server::do_balloc(int fd) {
  uint8_t req[kNumberLen];

  utils::recv_until(fd, req, sizeof(req));
  auto n = *reinterpret_cast<uint16_t*>(req);

  std::vector<void*> addrs;

  uint16_t nr_allocated = 0;
  int prot = PROT_READ | PROT_WRITE;
  int flags = MAP_PRIVATE | MAP_HUGETLB | MAP_ANONYMOUS;
  for (int i = 0; i < n; ++i) {
    void* addr = mmap(NULL, kHugePageSize, prot, flags, -1, 0);
    if (addr == MAP_FAILED) {
      std::this_thread::sleep_for(kContAllocDelay);
      continue;
    }
    addrs.push_back(addr);
    nr_allocated++;
  }

  mtx_.lock();
  for (int i = 0; i < nr_allocated; ++i)
    mem_area_.emplace(reinterpret_cast<uint64_t>(addrs[i]));
  mtx_.unlock();

  utils::send_2_until(fd, &nr_allocated, sizeof(nr_allocated), 
                          addrs.data(), nr_allocated * sizeof(void*));

  MIDAS_LOG_PRINTF(kDebug, "Alloc pages %d/%d\n", nr_allocated, n);
}

// Request:
// | opcode = FAR_FREE(1B) | addr(8B) |
// Response:
// | ack(1B) |
void Server::do_free(int fd) {
  uint8_t req[kAddressLen];
  
  utils::recv_until(fd, req, sizeof(req));
  auto addr = *reinterpret_cast<uint64_t*>(req);

  munmap(reinterpret_cast<void *>(addr), kHugePageSize);

  mtx_.lock();
  uint8_t ack = mem_area_.erase(addr);
  mtx_.unlock();

  utils::send_until(fd, &ack, sizeof(ack));

  MIDAS_LOG_PRINTF(kDebug, "Free page @ 0x%lx\n", addr);
}

// Request:
// | opcode = FAR_BATCH_FREE(1B) | n(4B) |
// | addr(8B) | ... n ... | addr(8B) |
// Response:
// | nr_freed(4B) |
void Server::do_bfree(int fd) {
  uint8_t req[kNumberLen];

  utils::recv_until(fd, req, sizeof(req));
  auto n = *reinterpret_cast<uint32_t*>(req);
  
  std::vector<uint64_t> addrs(n);
  utils::recv_until(fd, addrs.data(), n * sizeof(uint64_t));

  uint32_t nr_freed = 0;
  mtx_.lock();
  for (int i = 0; i < n; ++i)
    nr_freed += mem_area_.erase(addrs[i]);
  mtx_.unlock();

  utils::send_until(fd, &nr_freed, sizeof(nr_freed));

  MIDAS_LOG_PRINTF(kDebug, "Free pages %d/%d\n", nr_freed, n);
}

// Request:
// | opcode = FAR_OFFLOAD(1B) | n(4B) |
// | old entry(8B) | new entry(8B) | ... | old entry(8B) | new entry(8B) |
// Response:
// | ack(1B) |
void Server::do_offload(int fd) {
  uint8_t req[kNumberLen];
  uint8_t *cursor = req;

  utils::recv_until(fd, req, sizeof(req));
  auto n = *reinterpret_cast<uint32_t *>(req);

  std::vector<uint64_t> plan(n, 0);
  utils::recv_until(fd, plan.data(), n * sizeof(uint64_t));

  size_t offload_bytes = 0;
  for (int i = 0; i < n; i += 2) {
    size_t from_size = get_size_from(plan[i]);
    void *from_data = reinterpret_cast<void *>(get_data_from(plan[i]));

    size_t to_size = get_size_from(plan[i + 1]);
    void *to_data = reinterpret_cast<void *>(get_data_from(plan[i + 1]));

    if (from_size != to_size)
      MIDAS_ABORT("Wrong offload entry!");

    memcpy(to_data, from_data, from_size);
    offload_bytes += from_size;
  }

  uint8_t ack;
  utils::send_until(fd, &ack, sizeof(ack));

  MIDAS_LOG_PRINTF(kDebug, "Offload %ld bytes\n", offload_bytes);
}

} // namespace rosin