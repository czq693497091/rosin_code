#pragma once

#include "shm_types.hpp"

namespace rosin {

inline Server* Server::get_server() noexcept {
  static std::mutex mtx_;
  static std::shared_ptr<Server> server_;

  if (server_)
    return server_.get();
  std::unique_lock<std::mutex> ul(mtx_);
  if (server_)
    return server_.get();
  server_ = std::make_shared<Server>();
  return server_.get();
}

} // namespace rosin