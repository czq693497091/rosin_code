
#include "conn_pool.hpp"
#include "rdma_server_types.hpp"
#include "resilient_func.hpp"
#include "msg_queue.hpp"

namespace rosin {
static std::mutex static_mtx_;

void* pack_vector(const std::vector<uint64_t>& data) {
    size_t size = data.size();
    size_t buffer_size = sizeof(size_t) + size * sizeof(uint64_t);
    void* buffer = malloc(buffer_size);
    if (!buffer) {
        throw std::bad_alloc();
    }
    std::memcpy(buffer, &size, sizeof(size_t));
    std::memcpy(static_cast<char*>(buffer) + sizeof(size_t), data.data(), size * sizeof(uint64_t));
    return buffer;
}


RDMAConnPool::RDMAConnPool() {}
RDMAConnPool::~RDMAConnPool() {
  MIDAS_LOG_PRINTF(kDebug, "data clinet disconnect over and start client disconnect\n");
  while (!client_freelist.empty()) {
    auto client = client_freelist.front();
    client_freelist.pop_front();
    auto conn = client->_conn;
    conn->send_msg->stats = RDMA_DONE;
    client->send_mr(conn);
    // QueueMessage msg;
    // client->msg_q[RDMA_DONE].dequeue(msg);
    rdma_disconnect(conn->id);
    client->on_disconnect(conn->id);
  }
  MIDAS_LOG_PRINTF(kDebug, "daemon clinet disconnect over\n");
 }


std::shared_ptr<RDMAClient> RDMAConnPool::pop_client() {
  std::unique_lock<std::mutex> ul(mtx_);
  MIDAS_LOG_PRINTF(kDebug, "pop_client\n");

  if (UNLIKELY(client_freelist.empty())) {
    auto client = std::make_shared<RDMAClient>();
    ul.unlock();
    
    return client;
  }
  auto client = client_freelist.front();
  client_freelist.pop_front();
  ul.unlock();
  return client;
}

void RDMAConnPool::push_client(
    std::shared_ptr<RDMAClient> client) {
  MIDAS_LOG_PRINTF(kDebug, "push_client\n");
  std::unique_lock<std::mutex> ul(mtx_);
  client_freelist.push_back(client);
}

RDMAConnPool* RDMAConnPool::get_rdma_global_conn_pool() {
  
  static std::unique_ptr<RDMAConnPool> pool_;

  if (pool_.get())
    return pool_.get();

  std::unique_lock<std::mutex> ul(static_mtx_);
  if (pool_.get())
    return pool_.get();

  pool_ = std::make_unique<RDMAConnPool>();
  return pool_.get();
}

std::shared_ptr<ConnContext> get_conncontext(bool is_lazy) {
  if (IS_RDMA)
    return std::make_shared<RDMAConnContext>();
  else {
    if (is_lazy)
      return std::make_shared<TCPConnContext<true>>();
    else
      return std::make_shared<TCPConnContext<false>>();
  }
}

void CXLConnContext::alloc(uint64_t* addr, uint32_t* rkey) {
  MIDAS_LOG_PRINTF(kError, "alloc not implemented yet.");
}

void CXLConnContext::free(uint64_t addr) {
  MIDAS_LOG_PRINTF(kError, "alloc not implemented yet.");
}

bool CXLConnContext::read(void* dst,
                          uint64_t addr,
                          size_t size,
                          int64_t offset) {
  return rmemcpy(dst, (void*)(addr + offset), size);
}

bool CXLConnContext::read(int n,
                          void* dst[],
                          uint64_t addr,
                          size_t size[],
                          int64_t offset[]) {
  MIDAS_LOG_PRINTF(kError, "batch read not implemented yet.");
  return true;
}

bool CXLConnContext::write(const void* src,
                           uint64_t addr,
                           size_t size,
                           int64_t offset) {
  return rmemcpy((void*)(addr + offset), src, size);
}

bool CXLConnContext::write(int n,
                           const void* src[],
                           uint64_t addr,
                           size_t size[],
                           int64_t offset[]) {
  MIDAS_LOG_PRINTF(kError, "batch write not implemented yet.");
  return true;
}

// void RDMAConnContext::alloc(uint64_t* addr, uint32_t* rkey) {
//   MIDAS_LOG_PRINTF(kDebug, "RDMA alloc\n");
//   // auto client = client.get();

//   if (!client)
//     client = pool_->pop_client();

//   RDMAConnection* conn = client->_conn;
//   conn->send_msg->stats = RDMA_ALLOC;

//   std::promise<bool> promise;
//   std::future<bool> future = promise.get_future();

//   conn->promise = &promise;

//   client->send_mr(conn);
//   bool succ = future.get();
//   if (!succ) {
//     addr = nullptr;
//     rkey = nullptr;
//   } else {
//     struct message* recv_msg = conn->recv_msg;
//     *addr = (uint64_t)recv_msg->data.mr.addr;
//     *rkey = recv_msg->data.mr.rkey;
//     uint64_t key = (uintptr_t)(*addr) >> kHugePageShift;
//   }
// }

void RDMAConnContext::alloc(uint64_t* addr, uint32_t* rkey) {
  MIDAS_LOG_PRINTF(kDebug, "RDMA alloc\n");
  // auto client = client.get();

  if (!client)
    client = pool_->pop_client();

  RDMAConnection* conn = client->_conn;
  conn->send_msg->stats = RDMA_ALLOC;

  QueueMessage msg;

  client->send_mr(conn);
  client->msg_q[RDMA_ALLOC].dequeue(msg);
  if (!msg.data) {
    addr = nullptr;
    rkey = nullptr;
  } else {
    struct message* recv_msg = (struct message*)msg.data;
    *addr = (uint64_t)recv_msg->data.mr.addr;
    *rkey = recv_msg->data.mr.rkey;
    uint64_t key = (uintptr_t)(*addr) >> kHugePageShift;
  }
}

void RDMAConnContext::disconnect() {
}

// void RDMAConnContext::free(const uint64_t addr) {

//   if (!client)
//     client = pool_->pop_client();

//   RDMAConnection* conn = client->_conn;
//   conn->send_msg->stats = RDMA_FREE;
//   conn->rdma_local_mr->addr = (void*)addr;
//   MIDAS_LOG_PRINTF(kDebug, "start free\n");

//   std::promise<bool> promise;
//   std::future<bool> future = promise.get_future();
//   conn->promise = &promise;

//   client->send_mr(conn);
//   bool succ = future.get();
//   if (succ)  MIDAS_LOG_PRINTF(kDebug, "free success\n");
//   else MIDAS_LOG_PRINTF(kDebug, "free failed\n");
// }

void RDMAConnContext::free(const uint64_t addr) {

  if (!client)
    client = pool_->pop_client();

  RDMAConnection* conn = client->_conn;
  conn->send_msg->stats = RDMA_FREE;
  conn->rdma_local_mr->addr = (void*)addr;
  MIDAS_LOG_PRINTF(kDebug, "start free\n");
  client->send_mr(conn);
  QueueMessage msg;
  client->msg_q[RDMA_FREE].dequeue(msg);
  MIDAS_LOG_PRINTF(kDebug, "free over\n");
}


bool RDMAConnContext::read(int n,
                           void* dst[],
                           uint64_t addr,
                           size_t size[],
                           int64_t offset[]) {
  MIDAS_LOG_PRINTF(kInfo, "read(n) not implemented yet.");
  return true;
}

// bool RDMAConnContext::write(const void* src,
//                             uint64_t addr,
//                             size_t size,
//                             int64_t offset) {
//   if (!client)
//     client = pool_->pop_client();

//   auto high = addr >> kHugePageShift;
//   auto rkey = chunk_map[high];
//   RDMAConnection* conn = client->_conn;
//   MIDAS_LOG_PRINTF(kDebug, "write addr: %p, rkey: %u, size: %lu, high: %lu\n",
//                    (void*)addr, rkey, size, high);

//   memcpy(conn->rdma_local_region, src, size);
//   MIDAS_LOG_PRINTF(kDebug, "conn->rdma_local_region: %p, mr: %p, first data: %d\n",
//                    conn->rdma_local_region, conn->rdma_local_mr, *(int*)conn->rdma_local_region);
//   std::promise<bool> promise;
//   std::future<bool> future = promise.get_future();
//   conn->promise = &promise;

//   client->send_data(conn, IBV_WR_RDMA_WRITE, addr, rkey, size);
//   bool succ = future.get();
//   return succ;
// }

bool RDMAConnContext::write(const void* src,
                            uint64_t addr,
                            size_t size,
                            int64_t offset) {
  if (!client)
    client = pool_->pop_client();

  auto high = addr >> kHugePageShift;
  std::unique_lock<std::mutex> ul(mtx_);
  if (chunk_map.find(high) == chunk_map.end()) return false;
  auto rkey = chunk_map.at(high);
  ul.unlock();

  RDMAConnection* conn = client->_conn;
  
  MIDAS_LOG_PRINTF(kDebug, "write addr: %p, rkey: %u, size: %lu, high: %lu\n",
                   (void*)addr, rkey, size, high);

  memcpy(conn->rdma_local_region, src, size);
  MIDAS_LOG_PRINTF(kDebug, "conn->rdma_local_region: %p, mr: %p, first data: %d\n",
                   conn->rdma_local_region, conn->rdma_local_mr, *(int*)conn->rdma_local_region);
  client->send_data(conn, IBV_WR_RDMA_WRITE, addr, rkey, size);
  
  QueueMessage msg;
  client->msg_q[RDMA_WRITE].dequeue(msg);
  if (msg.data) {
    MIDAS_LOG_PRINTF(kDebug, "rdma write ok\n");
    return true;
  } else
    MIDAS_LOG_PRINTF(kError ,"rdma write failed, addr: %p, rkey: %u\n", (void*) addr, rkey);
    return false;
}


bool RDMAConnContext::write(int n,
                            const void* src[],
                            uint64_t addr,
                            size_t size[],
                            int64_t offset[]) {
  MIDAS_LOG_PRINTF(kInfo, "write(n) not implemented yet.");
  return true;
}

RDMAConnContext::RDMAConnContext(): pool_(nullptr) {
  if (!pool_)
    pool_ = RDMAConnPool::get_rdma_global_conn_pool();
}

RDMAConnContext::~RDMAConnContext() {
  if (client)
    pool_->push_client(client);
}

// bool RDMAConnContext::read(void* dst,
//                            uint64_t addr,
//                            size_t size,
//                            int64_t offset) {
//   if (!client) client = pool_->pop_client();
//   auto high = addr >> kHugePageShift;
//   auto rkey = chunk_map[high];

//   RDMAConnection* conn = client->_conn;
//   std::shared_ptr<std::promise<bool>> promise = std::make_shared<std::promise<bool>>();
//   std::future<bool> future = promise->get_future();
//   conn->promise = promise.get();
//   client->send_data(conn, IBV_WR_RDMA_READ, addr, rkey, size);
//   bool succ = future.get();
//   if (succ) memcpy(dst,conn->rdma_local_region, size);
//   promise = nullptr;
//   return succ;
// }

bool RDMAConnContext::read(void* dst,
                           uint64_t addr,
                           size_t size,
                           int64_t offset) {
  if (!client) client = pool_->pop_client();
  auto high = addr >> kHugePageShift;

  std::unique_lock<std::mutex> ul(mtx_);
  if (chunk_map.find(high) == chunk_map.end()) return false;
  auto rkey = chunk_map.at(high);
  ul.unlock();


  RDMAConnection* conn = client->_conn;
  QueueMessage msg;
  // auto s1 = std::chrono::high_resolution_clock::now();

  client->send_data(conn, IBV_WR_RDMA_READ, addr, rkey, size);

  // auto s2 = std::chrono::high_resolution_clock::now();
  client->msg_q[RDMA_READ].dequeue(msg);
  // auto s3 = std::chrono::high_resolution_clock::now();
  // auto d1 = std::chrono::duration_cast<std::chrono::microseconds>(
  //     client->d_on_comp - s1);
  // auto d2 = std::chrono::duration_cast<std::chrono::microseconds>(s3 - s2);
  // MIDAS_LOG_PRINTF(kInfo, "d1: %d, d2: %d\n", d1.count(), d2.count());
  if (msg.data) {
    memcpy(dst, msg.data, size);
    return true;
  } else {
    // MIDAS_LOG_PRINTF(kInfo, "RDMA read failed: addr: %lu, rkey: %u\n", addr, rkey);
    return false;
  }
}


// void RDMAConnContext::offload(std::vector<uint64_t>& plan) {

//   if (!client)
//     client = pool_->pop_client();

//   auto plan_size_in_bytes = plan.size() * sizeof(uint64_t) + sizeof(size_t);
//   assert(plan_size_in_bytes <= 2 * 1024 * 1024);

//   uint64_t addr;
//   uint32_t rkey;
//   if (!client->offload_buffer) {
//     alloc(&addr, &rkey);
//     client->offload_buffer = addr;
//     client->offload_rkey = rkey;
//     chunk_map[addr >> kHugePageShift] = rkey;
//   }
//   void* buffer = pack_vector(plan);

//   write(buffer, client->offload_buffer, plan_size_in_bytes, 0);
//   RDMAConnection* conn = client->_conn;
//   conn->rdma_local_mr->addr = (void*) client->offload_buffer;
//   conn->send_msg->stats = RDMA_OFFLOAD;
  
//   std::promise<bool> promise;
//   std::future<bool> future = promise.get_future();
//   conn->promise = &promise;

//   client->send_mr(conn);
//   bool succ = future.get();
//   if (succ) MIDAS_LOG_PRINTF(kDebug, "Offload success\n");
//   else MIDAS_LOG_PRINTF(kDebug, "Offload failed\n");
// }

void RDMAConnContext::offload(std::vector<uint64_t>& plan) {

  if (!client)
    client = pool_->pop_client();

  auto plan_size_in_bytes = plan.size() * sizeof(uint64_t) + sizeof(size_t);
  assert(plan_size_in_bytes <= 2 * 1024 * 1024);

  uint64_t addr;
  uint32_t rkey;
  if (!client->offload_buffer) {
    alloc(&addr, &rkey);
    client->offload_buffer = addr;
    client->offload_rkey = rkey;
    std::unique_lock<std::mutex> ul(mtx_);
    chunk_map[addr >> kHugePageShift] = rkey;
    ul.unlock();
    MIDAS_LOG_PRINTF(kInfo, "alloc the offload buffer, addr: %p, rkey: %u\n", (void*)addr, rkey);
  }
  void* buffer = pack_vector(plan);

  bool write_result = write(buffer, client->offload_buffer, plan_size_in_bytes, 0);
  std::free(buffer);
  // if (!write_result) {
  //   MIDAS_LOG_PRINTF(kError, "RDMA write in offload pharse failed!\n");
  //   return;
  // }

  RDMAConnection* conn = client->_conn;
  conn->rdma_local_mr->addr = (void*) client->offload_buffer;
  conn->send_msg->stats = RDMA_OFFLOAD;
  // client->offload_flag = 0;
  QueueMessage msg;
  client->send_mr(conn);
  client->msg_q[RDMA_OFFLOAD].dequeue(msg);
  if (!msg.data) {
    MIDAS_LOG_PRINTF(kInfo, "Offload failed result, addr: %ld, rkey: %u, len bytes: %ld\n", addr, rkey, plan_size_in_bytes);
  }
  else {
    MIDAS_LOG_PRINTF(kDebug, "Offload success!\n");
  }

  // while(!client->offload_flag) {}
  // if (client->offload_flag == 1) MIDAS_LOG_PRINTF(kInfo, "Offload success!\n");
  // else if (client->offload_flag == 2) MIDAS_LOG_PRINTF(kInfo, "Context offload fail!\n");
}

std::unordered_map<uint64_t, uint32_t> RDMAConnContext::chunk_map;
std::mutex RDMAConnContext::mtx_;
}  // namespace rosin
