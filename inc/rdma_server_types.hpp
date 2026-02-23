#pragma once

#include <netdb.h>
#include <rdma/rdma_cma.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <memory>
#include <mutex>
#include <unordered_set>
#include <vector>
#include <future>
#include "logging.hpp"
#include "object.hpp"
#include "utils.hpp"
#include "msg_queue.hpp"

#define TEST_NZ(x)                                      \
  do {                                                  \
    if ((x))                                            \
      die("error: " #x " failed (returned non-zero)."); \
  } while (0)
#define TEST_Z(x)                                        \
  do {                                                   \
    if (!(x))                                            \
      die("error: " #x " failed (returned zero/null)."); \
  } while (0)

namespace rosin {

void die(const char* reason);
typedef enum {
  RDMA_ALLOC,
  RDMA_FREE,
  RDMA_OFFLOAD,
  RDMA_READ,
  RDMA_WRITE,
  RDMA_DONE,
  RDMA_NUM
} STATS;

struct message {
  STATS stats;
  union {
    struct ibv_mr mr;
  } data;
};

struct context {
  struct ibv_context* ctx;
  struct ibv_pd* pd;
  struct ibv_cq* cq;
  struct ibv_comp_channel* comp_channel;
};

class RDMAConnection {
 public:
  RDMAConnection();
  // ~RDMAConnection();
  // private:
  struct rdma_cm_id* id;
  struct ibv_qp* qp;  // queue_pair
  struct ibv_mr* recv_mr;
  struct ibv_mr* send_mr;
  struct ibv_mr* rdma_local_mr;
  struct ibv_mr* rdma_remote_mr;

  struct ibv_mr peer_mr;

  struct message* recv_msg;
  struct message* send_msg;

  void* rdma_local_region;
  void* rdma_remote_region;

  std::promise<bool>* promise;
};

class RDMABase {
 public:
  RDMABase();
  ~RDMABase();

  virtual int on_event(struct rdma_cm_event* event) = 0;
  virtual bool on_completion(struct ibv_wc* wc) = 0;

  void recv_done_handler(RDMAConnection* conn);
  void send_done_handler(RDMAConnection* conn);

  virtual void send_mr(void* context) = 0;
  void send_message(RDMAConnection* conn);
  void send_data(RDMAConnection* conn,
                 ibv_wr_opcode opcode,
                 uintptr_t addr,
                 uint32_t rkey,
                 uint32_t size);


  void* poll_cq(void* ctx);
  void build_connection(struct rdma_cm_id* id);
  void build_params(struct rdma_conn_param* params);
  void destroy_connection(struct rdma_cm_id* id);
  void build_context(struct ibv_context* verbs);

  void build_qp_attr(struct ibv_qp_init_attr* qp_attr);
  void on_connect(void* context);
  void post_receives(RDMAConnection* conn);
  void register_msg_memory(RDMAConnection* conn);

  std::shared_ptr<struct context> s_ctx;
  std::mutex mtx_;
  RDMAConnection* _conn;
  struct rdma_event_channel* _ec;
  struct rdma_cm_event* _event;
  bool is_server;
  std::shared_ptr<std::thread> poll_cq_thd;
};

class RDMAServer : public RDMABase {
 public:
  RDMAServer();
  ~RDMAServer();
  // private:
  int on_connect_request(struct rdma_cm_id* id);
  int on_connection(struct rdma_cm_id* id);
  int on_disconnect(struct rdma_cm_id* id);
  int on_event(struct rdma_cm_event* event) override;

  void do_alloc(RDMAConnection* conn);
  void do_free(RDMAConnection* conn);
  void do_offload(RDMAConnection* conn);
  bool on_completion(struct ibv_wc* wc);
  void send_mr(void* context) override;

  struct rdma_cm_id* listener;
};

class RDMAClient : public RDMABase {
 public:
  RDMAClient();
  ~RDMAClient();
  // private:
  int on_addr_resolved(struct rdma_cm_id* id);
  int on_connection(struct rdma_cm_id* id);
  int on_disconnect(struct rdma_cm_id* id);
  int on_event(struct rdma_cm_event* event) override;
  int on_route_resolved(struct rdma_cm_id* id);
  bool on_completion(struct ibv_wc* wc);
  void send_mr(void* context) override;
  void register_local_data();
  struct rdma_cm_id* client_id;
  ThreadSafeQueue msg_q[RDMA_NUM];
  std::mutex daemon_client_mutex;
  int offload_flag;
  uint64_t offload_buffer;
  uint32_t offload_rkey;
};
}  // namespace rosin

#include "impl/rdma_server_types.ipp"