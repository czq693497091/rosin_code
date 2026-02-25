#include "rdma_server_types.hpp"

namespace rosin {

static const std::string kDefaultServer = "10.0.0.3"; // RDMA server address
constexpr static uint16_t kDefaultListenPort = 1234;
constexpr static uint32_t kDefaultNumConns = (1 << 10);
constexpr static auto kContAllocDelay = std::chrono::microseconds(100);
constexpr static bool kEnableBoundCheck = false;
constexpr static int TIMEOUT_IN_MS = 500; /* ms */

void die(const char* reason) {
  fprintf(stderr, "%s\n", reason);
  exit(EXIT_FAILURE);
  // std::terminate();
}

void handle_promise(std::promise<bool>* promise, bool value) {
  if (promise) {
    promise->set_value(value);
    promise = nullptr;
  }
}

std::vector<uint64_t> unpack_buffer(const void* buffer) {
  size_t buffer_size;
  memcpy(&buffer_size, buffer, sizeof(size_t));
  std::vector<uint64_t> data(buffer_size);
  memcpy(data.data(), static_cast<const char*>(buffer) + sizeof(size_t),
         buffer_size * sizeof(uint64_t));
  return data;
}

RDMAConnection::RDMAConnection()
    : id(nullptr),
      qp(nullptr),
      recv_mr(nullptr),
      send_mr(nullptr),
      rdma_local_mr(nullptr),
      rdma_remote_mr(nullptr),
      recv_msg(nullptr),
      send_msg(nullptr),
      rdma_local_region(nullptr),
      rdma_remote_region(nullptr) {}

RDMABase::RDMABase() : s_ctx(nullptr), _ec(nullptr), is_server(false) {}

RDMABase::~RDMABase() {
  rdma_destroy_event_channel(_ec);
  poll_cq_thd->join();
}

void* RDMABase::poll_cq(void* ctx) {
  struct ibv_cq* cq;
  struct ibv_wc wc;
  bool r = false;
  while (!r) {
    TEST_NZ(ibv_get_cq_event(s_ctx->comp_channel, &cq, &ctx));
    ibv_ack_cq_events(cq, 1);
    TEST_NZ(ibv_req_notify_cq(cq, 0));
    int count = 0;
    while ((count = ibv_poll_cq(cq, 1, &wc)) > 0) {
      r = on_completion(&wc);
    }
  }
  return NULL;
}

void RDMABase::build_connection(struct rdma_cm_id* id) {
  RDMAConnection* conn;
  struct ibv_qp_init_attr qp_attr;
  build_context(id->verbs);
  build_qp_attr(&qp_attr);

  TEST_NZ(rdma_create_qp(id, s_ctx->pd, &qp_attr));
  id->context = conn = (RDMAConnection*)malloc(sizeof(RDMAConnection));
  conn->id = id;
  conn->qp = id->qp;
  register_msg_memory(conn);
  _conn = conn;
  post_receives(conn);
}

void RDMABase::build_params(struct rdma_conn_param* params) {
  memset(params, 0, sizeof(*params));
  params->initiator_depth = params->responder_resources = 10;
  params->rnr_retry_count = 100; /* infinite retry */
  params->retry_count = 100;
}

void RDMABase::destroy_connection(struct rdma_cm_id* id) {
  // RDMAConnection* conn = (RDMAConnection*)context;

  RDMAConnection* conn = (RDMAConnection*)id->context;

  if (conn->id)
    rdma_destroy_qp(conn->id);
  if (conn->send_mr) {
    ROSIN_LOG_PRINTF(kDebug, "free send mr\n");
    ibv_dereg_mr(conn->send_mr);
    free(conn->send_msg);
  }
  if (conn->recv_mr) {
    ROSIN_LOG_PRINTF(kDebug, "free recv mr\n");
    ibv_dereg_mr(conn->recv_mr);
    free(conn->recv_msg);
  }

  if (!is_server && conn->rdma_local_mr) {
    ROSIN_LOG_PRINTF(kDebug, "free local mr\n");
    ibv_dereg_mr(conn->rdma_local_mr);
    free(conn->rdma_local_region);
  }

  // if (is_server && conn->rdma_remote_mr){
  //   ROSIN_LOG_PRINTF(kDebug, "free remote mr\n");
  //   ibv_dereg_mr(conn->rdma_remote_mr);
  //   // free(conn->rdma_remote_region);

  //   if (munmap(conn->rdma_remote_region, kHugePageSize) == -1) {
  //     die("Error munmap!\n");
  //   }
  // }

  if (conn->id)
    rdma_destroy_id(conn->id);

  if (conn)
    free(conn);
}

void RDMABase::build_context(struct ibv_context* verbs) {
  if (s_ctx) {
    if (s_ctx->ctx != verbs)
      die("cannot handle events in more than one context.");

    return;
  }

  s_ctx = std::make_shared<struct context>();
  s_ctx->ctx = verbs;

  TEST_Z(s_ctx->pd = ibv_alloc_pd(s_ctx->ctx));
  TEST_Z(s_ctx->comp_channel = ibv_create_comp_channel(s_ctx->ctx));
  TEST_Z(s_ctx->cq = ibv_create_cq(s_ctx->ctx, 10, NULL, s_ctx->comp_channel,
                                   0)); /* cqe=10 is arbitrary */
  TEST_NZ(ibv_req_notify_cq(s_ctx->cq, 0));

  poll_cq_thd =
      std::make_shared<std::thread>([this]() { this->poll_cq(NULL); });
}

void RDMABase::on_connect(void* context) {
  // ((RDMAConnection*)context)->connected = 1;
}

void RDMABase::build_qp_attr(struct ibv_qp_init_attr* qp_attr) {
  memset(qp_attr, 0, sizeof(*qp_attr));

  qp_attr->send_cq = s_ctx->cq;
  qp_attr->recv_cq = s_ctx->cq;
  qp_attr->qp_type = IBV_QPT_RC;

  qp_attr->cap.max_send_wr = 10;
  qp_attr->cap.max_recv_wr = 10;
  qp_attr->cap.max_send_sge = 1;
  qp_attr->cap.max_recv_sge = 1;
}

void RDMABase::post_receives(RDMAConnection* conn) {
  struct ibv_recv_wr wr, *bad_wr = NULL;
  struct ibv_sge sge;

  wr.wr_id = (uintptr_t)conn;
  wr.next = NULL;
  wr.sg_list = &sge;
  wr.num_sge = 1;

  sge.addr = (uintptr_t)conn->recv_msg;
  sge.length = sizeof(struct message);
  sge.lkey = conn->recv_mr->lkey;

  TEST_NZ(ibv_post_recv(conn->qp, &wr, &bad_wr));
}

void RDMABase::register_msg_memory(RDMAConnection* conn) {
  conn->send_msg = (message*)malloc(sizeof(struct message));
  conn->recv_msg = (message*)malloc(sizeof(struct message));
  TEST_Z(conn->send_mr =
             ibv_reg_mr(s_ctx->pd, conn->send_msg, sizeof(struct message),
                        IBV_ACCESS_LOCAL_WRITE));

  TEST_Z(conn->recv_mr =
             ibv_reg_mr(s_ctx->pd, conn->recv_msg, sizeof(struct message),
                        IBV_ACCESS_LOCAL_WRITE | IBV_ACCESS_REMOTE_WRITE |
                            IBV_ACCESS_REMOTE_READ));
}

void RDMABase::recv_done_handler(RDMAConnection* conn) {
  ROSIN_LOG_PRINTF(kDebug, "server_recv_done_handler\n");
}

void RDMABase::send_done_handler(RDMAConnection* conn) {}

void RDMABase::send_message(RDMAConnection* conn) {
  struct ibv_send_wr wr, *bad_wr = NULL;
  struct ibv_sge sge;
  memset(&wr, 0, sizeof(wr));
  wr.wr_id = (uintptr_t)conn;
  wr.opcode = IBV_WR_SEND;
  wr.sg_list = &sge;
  wr.num_sge = 1;
  wr.send_flags = IBV_SEND_SIGNALED;

  sge.addr = (uintptr_t)conn->send_msg;
  sge.length = sizeof(struct message);
  sge.lkey = conn->send_mr->lkey;
  TEST_NZ(ibv_post_send(conn->qp, &wr, &bad_wr));
}

void RDMABase::send_data(RDMAConnection* conn,
                         ibv_wr_opcode opcode,
                         uintptr_t addr,
                         uint32_t rkey,
                         uint32_t size) {
  struct ibv_send_wr wr, *bad_wr = NULL;
  struct ibv_sge sge;

  memset(&wr, 0, sizeof(wr));
  wr.wr_id = (uintptr_t)conn;
  ROSIN_LOG_PRINTF(kDebug, "send_data wr_id: %lx, opcode: %d\n", wr.wr_id,
                   opcode);
  ROSIN_LOG_PRINTF(kDebug, "addr: %p, rkey: %d\n", (void*)addr, rkey);
  wr.opcode = opcode;
  wr.sg_list = &sge;
  wr.num_sge = 1;
  wr.send_flags = IBV_SEND_SIGNALED;
  wr.wr.rdma.remote_addr = addr;
  wr.wr.rdma.rkey = rkey;

  sge.addr = (uintptr_t)conn->rdma_local_region;
  sge.length = size;
  sge.lkey = conn->rdma_local_mr->lkey;

  ROSIN_LOG_PRINTF(kDebug, "wr.opcode: %d\n", wr.opcode);
  TEST_NZ(ibv_post_send(conn->qp, &wr, &bad_wr));
}

RDMAServer::RDMAServer() : RDMABase() {
  struct sockaddr_in addr;
  struct rdma_event_channel* ec = NULL;
  struct rdma_cm_event* event = NULL;

  is_server = true;

  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_port = htons(kDefaultListenPort);

  TEST_Z(ec = rdma_create_event_channel());
  TEST_NZ(rdma_create_id(ec, &listener, NULL, RDMA_PS_TCP));
  TEST_NZ(rdma_bind_addr(listener, (struct sockaddr*)&addr));
  TEST_NZ(rdma_listen(listener, 10)); /* backlog=10 is arbitrary */
  auto port = ntohs(rdma_get_src_port(listener));
  ROSIN_LOG_PRINTF(kInfo, "listening on port %d\n", port);
  _ec = ec;
  while (rdma_get_cm_event(ec, &event) == 0) {
    ROSIN_LOG_PRINTF(kDebug, "event->event: %d\n", event->event);
    struct rdma_cm_event event_copy;
    memcpy(&event_copy, event, sizeof(*event));
    _event = event;
    rdma_ack_cm_event(event);
    if (on_event(&event_copy))
      break;
  }
  // rdma_destroy_event_channel(ec);
}

RDMAServer::~RDMAServer() {
  ROSIN_LOG_PRINTF(kDebug, "destroy RDMAServer\n");
  rdma_destroy_id(listener);
}

void RDMAServer::send_mr(void* context) {
  RDMAConnection* conn = (RDMAConnection*)context;
  memcpy(&conn->send_msg->data.mr, conn->rdma_remote_mr, sizeof(struct ibv_mr));
  send_message(conn);
}

void RDMAServer::do_alloc(RDMAConnection* conn) {
  int prot = PROT_READ | PROT_WRITE;
  int flags = MAP_PRIVATE | MAP_HUGETLB | MAP_ANONYMOUS;
  conn->rdma_remote_region = mmap(NULL, kHugePageSize, prot, flags, -1, 0);

  if (conn->rdma_remote_region == MAP_FAILED)
    ROSIN_LOG_PRINTF(kError, "Failed to allocate huge page memory!");
  conn->rdma_remote_mr =
      ibv_reg_mr(s_ctx->pd, conn->rdma_remote_region, kHugePageSize,
                 IBV_ACCESS_LOCAL_WRITE | IBV_ACCESS_REMOTE_WRITE |
                     IBV_ACCESS_REMOTE_READ);

  ROSIN_LOG_PRINTF(kDebug, "Alloc page@ %p, rkey: %u\n",
                   conn->rdma_remote_region, conn->rdma_remote_mr->rkey);
  conn->send_msg->stats = RDMA_ALLOC;
  send_mr(conn);
}

void RDMAServer::do_free(RDMAConnection* conn) {
  auto addr = conn->recv_msg->data.mr.addr;
  if (munmap(addr, kHugePageSize) == -1) {
    die("Error munmap!\n");
  }
  ROSIN_LOG_PRINTF(kDebug, "Free page @ 0x%p\n", addr);
  conn->send_msg->stats = RDMA_FREE;
  send_mr(conn);
}

void RDMAServer::do_offload(RDMAConnection* conn) {
  auto buffer = conn->recv_msg->data.mr.addr;
  auto plan = unpack_buffer(buffer);
  // ROSIN_LOG_PRINTF(kInfo, "Server do offload\n");
  size_t offload_bytes = 0;
  for (int i = 0; i < plan.size(); i += 2) {
    size_t from_size = get_size_from(plan[i]);
    void* from_data = reinterpret_cast<void*>(get_data_from(plan[i]));

    size_t to_size = get_size_from(plan[i + 1]);
    void* to_data = reinterpret_cast<void*>(get_data_from(plan[i + 1]));
    if (from_size != to_size)
      ROSIN_LOG_PRINTF(kError, "Wrong plan entry!");
    memcpy(to_data, from_data, from_size);
    offload_bytes += from_size;
  }
  conn->send_msg->stats = RDMA_OFFLOAD;
  send_mr(conn);
}

int RDMAServer::on_connect_request(struct rdma_cm_id* id) {
  struct rdma_conn_param cm_params;

  ROSIN_LOG_PRINTF(kInfo, "received connection request.\n");
  build_connection(id);
  build_params(&cm_params);
  TEST_NZ(rdma_accept(id, &cm_params));

  return 0;
}

int RDMAServer::on_connection(struct rdma_cm_id* id) {
  ROSIN_LOG_PRINTF(kInfo, "on_connection\n");
  on_connect(id->context);
  return 0;
}

int RDMAServer::on_disconnect(struct rdma_cm_id* id) {
  ROSIN_LOG_PRINTF(kInfo, "peer disconnected.\n");
  destroy_connection(id);
  return 0;
}

int RDMAServer::on_event(struct rdma_cm_event* event) {
  int r = 0;

  if (event->event == RDMA_CM_EVENT_CONNECT_REQUEST)
    r = on_connect_request(event->id);
  else if (event->event == RDMA_CM_EVENT_ESTABLISHED)
    r = on_connection(event->id);
  else if (event->event == RDMA_CM_EVENT_DISCONNECTED)
    r = on_disconnect(event->id);
  else {
    // RDMA_CM_EVENT_REJECTED
    ROSIN_LOG_PRINTF(kError, "unknown event->event: %d\n", event->event);
    die("on_event: unknown event.");
  }
  return r;
}

bool RDMAServer::on_completion(struct ibv_wc* wc) {
  RDMAConnection* conn = (RDMAConnection*)(uintptr_t)wc->wr_id;

  bool r = false;
  if (wc->status != IBV_WC_SUCCESS) {
    // ROSIN_LOG_PRINTF(kDebug, "mem_area_.size(): %lu\n", mem_area_.size());
    // ROSIN_LOG_PRINTF(kError, "server wc_id: %lx, opcode: %d, wc->status:
    // %d\n",
    //                  wc->wr_id, wc->opcode, wc->status);

    // std::string error_msg =
    //     "on_completion: status is not IBV_WC_SUCCESS: " +
    //     std::to_string(wc->status) +
    //     ", opcode = " + std::to_string(wc->opcode) +
    //     ", vendor error code = " + std::to_string(wc->vendor_err);
    // ROSIN_LOG_PRINTF(kError, "%s\n", error_msg.c_str());
    // throw std::runtime_error(error_msg);
    // die("on_completion: status is not IBV_WC_SUCCESS.");
    if (wc->opcode & IBV_WC_RECV) {
      switch (conn->recv_msg->stats) {
        case RDMA_ALLOC:
          ROSIN_LOG_PRINTF(kError, "server recv do_alloc failed\n");
          break;
        case RDMA_FREE:
          ROSIN_LOG_PRINTF(kError, "server recv do_free failed\n");
          break;
        case RDMA_OFFLOAD:
          ROSIN_LOG_PRINTF(kError, "server recv do_offload failed\n");
          break;
        case RDMA_DONE:
          ROSIN_LOG_PRINTF(kDebug, "done recv failed\n");
          break;
        default:
          die("unknown recv\n");
          break;
      }
    } else {  // SEND
      switch (conn->send_msg->stats) {
        case RDMA_ALLOC:
          ROSIN_LOG_PRINTF(kError, "alloc send failed\n");
          post_receives(conn);
          break;
        case RDMA_FREE:
          ROSIN_LOG_PRINTF(kError, "free send failed\n");
          post_receives(conn);
          break;
        case RDMA_OFFLOAD:
          ROSIN_LOG_PRINTF(kError, "offload send failed\n");
          post_receives(conn);
          break;
        case RDMA_DONE:
          ROSIN_LOG_PRINTF(kError, "done send failed\n");
          break;
        default:
          break;
      }
    }
  }
  // ROSIN_LOG_PRINTF(kDebug, "wc->opcode: %d\n", wc->opcode);
  if (wc->opcode & IBV_WC_RECV) {
    switch (conn->recv_msg->stats) {
      case RDMA_ALLOC:
        ROSIN_LOG_PRINTF(kDebug, "server do_alloc\n");
        do_alloc(conn);
        break;
      case RDMA_FREE:
        ROSIN_LOG_PRINTF(kDebug, "server do_free\n");
        do_free(conn);
        break;
      case RDMA_OFFLOAD:
        ROSIN_LOG_PRINTF(kDebug, "server do_offload\n");
        do_offload(conn);
        break;
      case RDMA_DONE:
        ROSIN_LOG_PRINTF(kDebug, "server recv\n");
        recv_done_handler(conn);  // disconnect
        break;
      default:
        die("unknown recv\n");
        break;
    }
  } else {  // SEND
    switch (conn->send_msg->stats) {
      case RDMA_ALLOC:
        ROSIN_LOG_PRINTF(kDebug, "alloc success\n");
        post_receives(conn);
        break;
      case RDMA_FREE:
        ROSIN_LOG_PRINTF(kDebug, "free success\n");
        post_receives(conn);
        break;
      case RDMA_OFFLOAD:
        ROSIN_LOG_PRINTF(kDebug, "offload success\n");
        post_receives(conn);
        break;
      case RDMA_DONE:
        send_done_handler(conn);
        break;
      default:
        break;
    }
  }
  return r;
}

RDMAClient::RDMAClient() : offload_buffer(0), offload_rkey(0), RDMABase() {
  // std::lock_guard<std::mutex> lock(daemon_client_mutex);
  struct addrinfo* addr;
  struct rdma_cm_event* event = NULL;
  struct rdma_event_channel* ec = NULL;
  TEST_NZ(getaddrinfo(kDefaultServer.c_str(),
                      std::to_string(kDefaultListenPort).c_str(), NULL, &addr));

  // _conn = (RDMAConnection*) malloc(sizeof(RDMAConnection));
  TEST_Z(ec = rdma_create_event_channel());
  TEST_NZ(rdma_create_id(ec, &client_id, NULL, RDMA_PS_TCP));
  TEST_NZ(rdma_resolve_addr(client_id, NULL, addr->ai_addr, TIMEOUT_IN_MS));

  freeaddrinfo(addr);
  ROSIN_LOG_PRINTF(kDebug, "RDMA init over\n");
  _ec = ec;
  while (rdma_get_cm_event(ec, &event) == 0) {
    struct rdma_cm_event event_copy;

    memcpy(&event_copy, event, sizeof(*event));
    rdma_ack_cm_event(event);
    _event = event;
    // memcpy(&_event, event, sizeof(*event));
    if (on_event(&event_copy))
      break;
  }
  // rdma_destroy_event_channel(ec);
}

RDMAClient::~RDMAClient() {
  ROSIN_LOG_PRINTF(kDebug, "destroy RDMAClient\n");
  // rdma_destroy_id(client_id);
  // rdma_destroy_event_channel(_ec);
  // on_disconnect(client_id);
}

int RDMAClient::on_addr_resolved(struct rdma_cm_id* id) {
  build_connection(id);
  TEST_NZ(rdma_resolve_route(id, TIMEOUT_IN_MS));
  return 0;
}

int RDMAClient::on_connection(struct rdma_cm_id* id) {
  on_connect(id->context);
  send_mr(id->context);  // send to the server and alloc a new region.
  return 0;
}

int RDMAClient::on_disconnect(struct rdma_cm_id* id) {
  ROSIN_LOG_PRINTF(kDebug, "disconnected.\n");
  if (id->context)
    destroy_connection(id);
  return 1; /* exit event loop */
}

int RDMAClient::on_event(struct rdma_cm_event* event) {
  int r = 0;
  ROSIN_LOG_PRINTF(kDebug, "event wr_id: %p\n", event->id->context);
  if (event->event == RDMA_CM_EVENT_ADDR_RESOLVED) {
    r = on_addr_resolved(event->id);

  } else if (event->event == RDMA_CM_EVENT_ROUTE_RESOLVED)
    r = on_route_resolved(event->id);
  else if (event->event == RDMA_CM_EVENT_ESTABLISHED) {
    // if (!_conn) _conn =(RDMAConnection*) event->id->context;
    register_local_data();
    r = 1;
  }
  // r = on_connection(event->id);

  else if (event->event == RDMA_CM_EVENT_DISCONNECTED)
    r = on_disconnect(event->id);
  else {
    ROSIN_LOG_PRINTF(kDebug, "event: %d\n", event->event);
    die("unknown event.");
  }
  ROSIN_LOG_PRINTF(kDebug, "event %d over\n", event->event);
  return r;
}

int RDMAClient::on_route_resolved(struct rdma_cm_id* id) {
  struct rdma_conn_param cm_params;

  ROSIN_LOG_PRINTF(kDebug, "route resolved.\n");
  memset(&cm_params, 0, sizeof(cm_params));
  build_params(&cm_params);
  TEST_NZ(rdma_connect(id, &cm_params));
  return 0;
}

void RDMAClient::register_local_data() {
  _conn->rdma_local_region = malloc(kHugePageSize);
  // int prot = PROT_READ | PROT_WRITE | PROT_EXEC;
  // int flags = MAP_PRIVATE | MAP_HUGETLB | MAP_ANONYMOUS;
  // _conn->rdma_local_region = mmap(NULL, kHugePageSize, prot, flags, -1, 0);
  // void* addr =
  // if (_conn->rdma_local_region == MAP_FAILED)
  //   ROSIN_LOG(kError) << "Failed to allocate huge page memory!";
  TEST_Z(_conn->rdma_local_mr =
             ibv_reg_mr(s_ctx->pd, _conn->rdma_local_region, kHugePageSize,
                        IBV_ACCESS_LOCAL_WRITE));
  ROSIN_LOG_PRINTF(kDebug, "rdma_local_region: %p, rkey: %d\n",
                   _conn->rdma_local_region, _conn->rdma_local_mr->rkey);
}

void RDMAClient::send_mr(void* context) {
  RDMAConnection* conn = (RDMAConnection*)context;

  conn->rdma_local_region = _conn->rdma_local_region;
  conn->rdma_local_mr = _conn->rdma_local_mr;

  memcpy(&conn->send_msg->data.mr, conn->rdma_local_mr, sizeof(struct ibv_mr));
  send_message(conn);
}

bool RDMAClient::on_completion(struct ibv_wc* wc) {
  RDMAConnection* conn = (RDMAConnection*)(uintptr_t)wc->wr_id;
  bool r = false;
  if (wc->status != IBV_WC_SUCCESS) {
    // caused when the far memory reclaimed by force gc.
    std::string error_msg =
        "on_completion: status is not IBV_WC_SUCCESS: " +
        std::to_string(wc->status) +
        ", opcode = " + std::to_string(wc->opcode) +
        ", vendor error code = " + std::to_string(wc->vendor_err);
    // throw std::runtime_error(error_msg);
    if (wc->opcode & IBV_WC_RECV) {
      switch (conn->recv_msg->stats) {
        // case RDMA_ALLOC:
        //   ROSIN_LOG_PRINTF(kError, "alloc failed\n");
        //   handle_promise(conn->promise, false);
        //   break;
        // case RDMA_FREE:
        //   ROSIN_LOG_PRINTF(kError, "free failed\n");
        //   handle_promise(conn->promise, false);
        //   break;
        // case RDMA_OFFLOAD:
        //   ROSIN_LOG_PRINTF(kError, "offload failed\n");
        //   handle_promise(conn->promise, false);
        //   break;
        case RDMA_ALLOC:
          ROSIN_LOG_PRINTF(kError, "alloc failed\n");
          msg_q[RDMA_ALLOC].enqueue(NULL);
          break;
        case RDMA_FREE:
          ROSIN_LOG_PRINTF(kError, "free failed\n");
          msg_q[RDMA_FREE].enqueue(NULL);
          break;
        case RDMA_OFFLOAD:
          msg_q[RDMA_OFFLOAD].enqueue(NULL);
          // offload_flag = 2;
          // r = true;
          ROSIN_LOG_PRINTF(kError, "%s\n", error_msg.c_str());
          ROSIN_LOG_PRINTF(kError, "offload failed, buffer = %p, rkey: %u\n", (void*) offload_buffer, offload_rkey);
          break;
        default:

          ROSIN_LOG_PRINTF(kDebug, "nothing\n");
          break;
      }
    } else {
      switch (wc->opcode) {
        case IBV_WC_SEND:
          post_receives(conn);
          // ROSIN_LOG_PRINTF(kError, "send failed\n");
          if (conn->send_msg->stats == RDMA_DONE) {
            // ROSIN_LOG_PRINTF(kInfo, "RDMA done\n");
            r = true;
            // msg_q[RDMA_DONE].enqueue((void*)true);
          }
          else if (conn->send_msg->stats == RDMA_OFFLOAD) {
            ROSIN_LOG_PRINTF(kError, "offload send failed!\n");
          }
          break;
        // case IBV_WC_RDMA_READ:
        //   ROSIN_LOG_PRINTF(kInfo, "RDMA read failed\n");
        //   handle_promise(conn->promise, false);
        //   break;
        // case IBV_WC_RDMA_WRITE:
        //   handle_promise(conn->promise, false);
        //   ROSIN_LOG_PRINTF(kInfo, "RDMA write failed\n");
        //   break;
        case IBV_WC_RDMA_READ:
          ROSIN_LOG_PRINTF(kDebug, "RDMA read failed\n");
          msg_q[RDMA_READ].enqueue(NULL);
          break;
        case IBV_WC_RDMA_WRITE:
          ROSIN_LOG_PRINTF(kError, "RDMA write failed\n");
          msg_q[RDMA_WRITE].enqueue(NULL);
          break;
        default:
          break;
      }
    }
    return r;
    // die("now the client crash\n");
  }

  // wc->opcode
  if (wc->opcode & IBV_WC_RECV) {
    switch (conn->recv_msg->stats) {
      // case RDMA_ALLOC:
      //   handle_promise(conn->promise, true);
      //   break;
      // case RDMA_FREE:
      //   handle_promise(conn->promise, true);
      //   break;
      // case RDMA_OFFLOAD:
      //   handle_promise(conn->promise, true);
      //   break;
      case RDMA_ALLOC:
        msg_q[RDMA_ALLOC].enqueue(conn->recv_msg);
        break;
      case RDMA_FREE:
        msg_q[RDMA_FREE].enqueue((void*)true);
        break;
      case RDMA_OFFLOAD:
        ROSIN_LOG_PRINTF(kDebug, "recv offload success\n");
        msg_q[RDMA_OFFLOAD].enqueue((void*)true);
        break;
      default:
        ROSIN_LOG_PRINTF(kError, "Unknwon stats: %d", conn->recv_msg->stats);
        break;
    }
  } else {  // SEND
    switch (wc->opcode) {
      case IBV_WC_SEND:
        post_receives(conn);
        if (conn->send_msg->stats == RDMA_DONE) {
          // ROSIN_LOG_PRINTF(kInfo, "seng msg with RDMA_DONE\n");
          r = true;
          // msg_q[RDMA_DONE].enqueue((void*)true);
        }
        else if (conn->send_msg->stats == RDMA_OFFLOAD) {
          // ROSIN_LOG_PRINTF(kInfo, "send offload success\n");
        }
        break;
      case IBV_WC_RDMA_READ:
        // ROSIN_LOG_PRINTF(kInfo, "RDMA read success\n");
        // handle_promise(conn->promise, true);
        msg_q[RDMA_READ].enqueue(conn->rdma_local_region);
        break;
      // case IBV_WC_RDMA_WRITE:
      //   handle_promise(conn->promise, true);
      //   break;
      case IBV_WC_RDMA_WRITE:
        msg_q[RDMA_WRITE].enqueue((void*)true);
        break;
      default:
        ROSIN_LOG_PRINTF(kError, "Unknwon send status\n");
        break;
    }
  }
  return r;
}

};  // namespace rosin