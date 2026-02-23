#pragma once

#include <boost/interprocess/shared_memory_object.hpp>
#include <cstdint>
#include <cstddef>
#include <cassert>
#include <memory>
#include <cstring>

#include "shm_types.hpp"
#include "conn_pool.hpp"
#include "cxl_op.hpp"

namespace rosin {

using SharedMemObj = boost::interprocess::shared_memory_object;
using Mode         = boost::interprocess::mode_t;
using Permissions  = boost::interprocess::permissions;

/** Memory Block Interface */
class MemBlock {
public:
  virtual ~MemBlock() = default;

  virtual StorageType type() = 0;
  virtual uint64_t addr() = 0;
  virtual size_t size() = 0;
  virtual uint32_t rkey() = 0;
};

class MemBlockFactory {
public:
  virtual MemBlock* build(const char* name, size_t size) = 0;
};

/** Local Memory Block */
class LocMemBlock: public MemBlock {
public:
  ~LocMemBlock();

  virtual StorageType type();
  virtual uint64_t addr();
  virtual size_t size();
  virtual uint32_t rkey();
private:
  LocMemBlock(const char* name, size_t size);
  friend class LocMemBlockFactory;
private:
  std::shared_ptr<SharedMemObj> shm_ptr_;
};

class LocMemBlockFactory: public MemBlockFactory {
public:
  virtual MemBlock* build(const char* name, size_t size);
};

/** Cxl Memory Block */
class CxlMemBlock: public MemBlock {
public:
  ~CxlMemBlock();

  virtual StorageType type();
  virtual uint64_t addr();
  virtual size_t size();
  virtual uint32_t rkey();
private:
  CxlMemBlock(const char* name, size_t size);
  friend class CxlMemBlockFactory;
private:
  std::shared_ptr<SharedMemObj> shm_ptr_;
};

class CxlMemBlockFactory: public MemBlockFactory {
public:
  virtual MemBlock* build(const char* name, size_t size);
};

/** Far Memory Block */
class FarMemBlock: public MemBlock {
public:
  ~FarMemBlock();

  virtual StorageType type();
  virtual uint64_t addr();
  virtual size_t size();
  virtual uint32_t rkey();
private:
  FarMemBlock(const char* name, size_t size);
  friend class FarMemBlockFactory;
private:
  uint64_t addr_;
  uint32_t rkey_;
};

class FarMemBlockFactory: public MemBlockFactory {
public:
  virtual MemBlock* build(const char* name, size_t size);
};

/** Memory Block Factory */
class MemBlockFactories {
public:
  MemBlockFactories();
  ~MemBlockFactories() = default;
  
  void register_mbf(StorageType type, MemBlockFactory* factory);

  MemBlock* build(StorageType type, const char* name, size_t size);
private:
  std::unique_ptr<MemBlockFactory> factories_[NR_DRAMS];
};

// std::shared_ptr<ConnContext> daemon_get_conncontext(bool is_lazy);

} // namespace rosin

#include "impl/mem_block.ipp"