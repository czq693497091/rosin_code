#include <csignal>

#include "inc/server_types.hpp"
#include "rdma_server_types.hpp"
#include "shm_utils.hpp"
void signalHandler(int signum) {
  // Let the process exit normally so that server can be naturally destroyed.
  exit(signum);
}

int main(int argc, char* argv[]) {
  signal(SIGINT, signalHandler);
  if (IS_RDMA)
    auto rdma_server = std::make_shared<rosin::RDMAServer>();
  else {
    auto server = rosin::Server::get_server();
    server->serve();
  }

  return 0;
}