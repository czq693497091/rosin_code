#pragma once

#include <cstdint>
#include <cassert>
#include <thread>
#include <memory>
#include <cstring>
#include <vector>
#include <mutex>
#include <unordered_set>
#include <sys/mman.h>

namespace rosin {

class Server {
public:
  Server();
  ~Server();
  void serve();

  static Server* get_server() noexcept;
private:
  void slave_fn(int fd);

  // Concrete Region Operation Functions
  void do_read(int fd);
  void do_dread(int fd);
  void do_bread(int fd);
  void do_write(int fd); 
  void do_dwrite(int fd);
  void do_bwrite(int fd);
  void do_alloc(int fd);
  void do_balloc(int fd);
  void do_free(int fd);
  void do_bfree(int fd);
  void do_offload(int fd);

  bool terminated_;
  int server_fd_;
  std::vector<std::thread> threads_;

  std::mutex mtx_;
  std::unordered_set<uint64_t> mem_area_;
};

} // namespace rosin

#include "impl/server_types.ipp"