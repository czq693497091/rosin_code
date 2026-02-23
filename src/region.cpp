#include "region.hpp"
#include "cxl_op.hpp"
#include "conn_pool.hpp"
// #include "smdk_opt_api.hpp"

// #define MEMORY_TYPE SMDK_MEM_NORMAL

namespace rosin {

std::atomic_int64_t RegionBase::global_mapped_rid_{0};

RegionBase::RegionBase(uint64_t pid, uint64_t region_id) noexcept
  : pid_(pid), prid_(region_id), stt_addr_(0x0ull), size_(0) {}

Region::Region(uint64_t pid, uint64_t region_id) noexcept 
  : RegionBase(pid, region_id) {}

Region::~Region() {
  unmap();
  free();
}

void Region::map(void* addr) noexcept {
  const auto rwmode = boost::interprocess::read_write;
  const std::string shm_name_ = utils::get_region_name(pid_, prid_, LOCAL_DRAM);
  try {
    SharedMemObj shm_obj(boost::interprocess::open_only, shm_name_.c_str(), rwmode);
    shm_obj.get_size(size_);
    stt_addr_ = addr;
    if (!stt_addr_) {
      int64_t vrid_ = global_mapped_rid_.fetch_add(1);
      stt_addr_ = reinterpret_cast<void *>(kVolatileSttAddr + vrid_ * kRegionSize);
    }
    shm_region_ = std::make_unique<MappedRegion>(shm_obj, rwmode, 0, size_, stt_addr_);
  } catch (const boost::interprocess::interprocess_exception &e) {
    MIDAS_LOG(kInfo) << "shm_name_: " << shm_name_;
    std::cerr << "Error opening shared memory: " << e.what() << std::endl;
    MIDAS_ABORT("SharedMemObj shm_obj init failed");
  }
}

void Region::unmap() noexcept {
  stt_addr_ = 0x0ull;
  shm_region_.reset();
}

void Region::free() noexcept {
  SharedMemObj::remove(utils::get_region_name(pid_, prid_, LOCAL_DRAM).c_str());
}

StorageType Region::type() noexcept { return LOCAL_DRAM; }

CXLRegion::CXLRegion(uint64_t pid, uint64_t region_id) noexcept 
  : RegionBase(pid, region_id) {}

CXLRegion::~CXLRegion() {
  unmap();
  free();
}

void CXLRegion::map(void* addr) noexcept {
  const auto rwmode = boost::interprocess::read_write;
  const std::string shm_name_ = utils::get_region_name(pid_, prid_, FAR_DRAM);
  try {
    SharedMemObj shm_obj(boost::interprocess::open_only, shm_name_.c_str(), rwmode);
    // 使用共享内存的代码
    shm_obj.get_size(size_);
    stt_addr_ = addr;
    if (!stt_addr_) {
      int64_t vrid_ = global_mapped_rid_.fetch_add(1);
      stt_addr_ = reinterpret_cast<void *>(kVolatileSttAddr + vrid_ * kRegionSize);
    }
    shm_region_ = CXLAllocator::make_unique<MappedRegion>(shm_obj, rwmode, 0, size_, stt_addr_);
  } catch (const boost::interprocess::interprocess_exception &e) {
    MIDAS_LOG(kInfo) << "cxl shm_name_: " << shm_name_;
    std::cerr << "Error opening shared memory: " << e.what() << std::endl;
    MIDAS_ABORT("SharedMemObj shm_obj init failed");
  }
}

void CXLRegion::unmap() noexcept {
  stt_addr_ = 0x0ull;
  shm_region_.reset();
}

void CXLRegion::free() noexcept {
  SharedMemObj::remove(utils::get_region_name(pid_, prid_, FAR_DRAM).c_str());
}

StorageType CXLRegion::type() noexcept { return FAR_DRAM; }

FarRegion::FarRegion(uint64_t pid, uint64_t region_id) noexcept 
  : RegionBase(pid, region_id) {}

FarRegion::~FarRegion() {
  unmap();
  free();
}

void FarRegion::map(void* addr) noexcept {
  size_ = kHugePageSize;
  stt_addr_ = addr;
  if (!stt_addr_)
    stt_addr_ = reinterpret_cast<void *>(raddr_);
  raddr_ = reinterpret_cast<uint64_t>(stt_addr_);

  if (IS_RDMA) {
    auto key = ((uint64_t)addr & ~(RosinObjMeta::kRemoteMask << kWordShift)) >> kHugePageShift;
    std::unique_lock<std::mutex> ul(RDMAConnContext::mtx_);
    RDMAConnContext::chunk_map[key] = rkey_;
    ul.unlock();

  }
}

void FarRegion::unmap() noexcept {
  stt_addr_ = 0x0ull;
  if (IS_RDMA) {
    auto key = ((uint64_t)stt_addr_ & ~(RosinObjMeta::kRemoteMask << kWordShift)) >> kHugePageShift;
    std::unique_lock<std::mutex> ul(RDMAConnContext::mtx_);
    RDMAConnContext::chunk_map.erase(key);
    ul.unlock();
  }
  
}

void FarRegion::free() noexcept {
  raddr_ = 0x0ull;
}

void FarRegion::set_rkey(uint32_t rkey) noexcept{
  rkey_ = rkey;
}

uint32_t FarRegion::get_rkey() noexcept{
  return rkey_;
}


StorageType FarRegion::type() noexcept { return FAR_DRAM; }

} // namespace rosin