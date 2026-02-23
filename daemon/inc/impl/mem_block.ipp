#pragma once
// #include "conn_pool.hpp"

namespace rosin {

// std::shared_ptr<ConnContext> daemon_get_conncontext(bool is_lazy) {
//   std::shared_ptr<ConnContext> ctx;
//   if (IS_RDMA)
//     ctx = std::make_shared<RDMAConnContext>();
//   else {
//     if (is_lazy)
//       ctx = std::make_shared<TCPConnContext<true>>();
//     else
//       ctx = std::make_shared<TCPConnContext<false>>();
//   }
//   return ctx;
// }


/** Local Memory Block */
inline LocMemBlock::LocMemBlock(const char* name, uint64_t size) {
  Mode rwmode = boost::interprocess::read_write;
  Permissions perms;
  perms.set_unrestricted();

  shm_ptr_ = std::make_shared<SharedMemObj>(
    boost::interprocess::create_only, name, rwmode, perms);
  shm_ptr_->truncate(size);
}

inline LocMemBlock::~LocMemBlock() {
  if (shm_ptr_) 
    SharedMemObj::remove(shm_ptr_->get_name());
}

inline StorageType LocMemBlock::type() { return LOCAL_DRAM; }

inline uint64_t LocMemBlock::addr() { return 0x0ull; }

inline uint32_t LocMemBlock::rkey() { return 0; }

inline size_t LocMemBlock::size() { 
  int64_t size;
  shm_ptr_->get_size(size);
  return size;
}

inline MemBlock* LocMemBlockFactory::build(const char* name, size_t size) {
  return new LocMemBlock(name, size);
}

/** Cxl Memory Block */
inline CxlMemBlock::CxlMemBlock(const char* name, uint64_t size) {
  // TODO: Cxl Allocation here.
  Mode rwmode = boost::interprocess::read_write;
  Permissions perms;
  shm_ptr_ = CXLAllocator::make_share<SharedMemObj>(boost::interprocess::create_only, name, rwmode, perms);
  shm_ptr_->truncate(size);
}

inline CxlMemBlock::~CxlMemBlock() {
  if (shm_ptr_) 
    SharedMemObj::remove(shm_ptr_->get_name());
}

inline StorageType CxlMemBlock::type() { return FAR_DRAM; }

inline uint64_t CxlMemBlock::addr() { return 0x0ull; }

inline uint32_t CxlMemBlock::rkey() { return 0; }

inline size_t CxlMemBlock::size() {
  int64_t size;
  shm_ptr_->get_size(size);
  return size;
}

inline MemBlock* CxlMemBlockFactory::build(const char* name, size_t size) {
  return new CxlMemBlock(name, size);
}

/** Far Memory Block */
inline FarMemBlock::FarMemBlock(/* unused */const char* name, uint64_t size) {
  std::shared_ptr<ConnContext> ctx = get_conncontext(false);
  ctx->alloc(&addr_, &rkey_);
}

inline FarMemBlock::~FarMemBlock() {
  std::shared_ptr<ConnContext> ctx = get_conncontext(false);
  ctx->free(addr_);
}

inline StorageType FarMemBlock::type() { return FAR_DRAM; }

inline uint64_t FarMemBlock::addr() { return addr_; }

inline uint32_t FarMemBlock::rkey() { return rkey_; }

inline size_t FarMemBlock::size() { return kHugePageSize; }

inline MemBlock* FarMemBlockFactory::build(const char* name, size_t size) {
  return new FarMemBlock(name, size);
}

/** Memory Block Factory */
inline MemBlockFactories::MemBlockFactories() {
  register_mbf(LOCAL_DRAM, new LocMemBlockFactory());
}

inline void MemBlockFactories::register_mbf(StorageType type, MemBlockFactory* factory) {
  assert(!factories_[type].get());
  factories_[type] = std::unique_ptr<MemBlockFactory>(factory);
}

inline MemBlock* MemBlockFactories::build(StorageType type, const char* name, size_t size) {
  auto factory = factories_[type].get();
  assert(factory);  // abort
  return factory->build(name, size);
}

} // namespace rosin