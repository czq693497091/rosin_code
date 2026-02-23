#pragma once

#include <cassert>
#include <string>

#include "logging.hpp"

namespace rosin {

/** ObjectPtr */
inline ObjectPtr::ObjectPtr(): gptr_() {}
inline ObjectPtr::ObjectPtr(GenericPtr gptr): gptr_(gptr) {}

inline void ObjectPtr::init(GenericPtr gptr) noexcept { gptr_ = gptr; }

inline uint64_t ObjectPtr::to_u64() const noexcept { return gptr_.to_u64(); }

inline GenericPtr ObjectPtr::gptr() noexcept { return gptr_; }

inline bool ObjectPtr::null() const noexcept { return !gptr_.is_valid(); }

inline void ObjectPtr::reset() noexcept { gptr_.reset(); }

inline StorageType ObjectPtr::get_storage_type() const noexcept {
  return gptr_.is_remote() ? FAR_DRAM : LOCAL_DRAM;
}
inline size_t ObjectPtr::data_size_in_segment() const noexcept {
  return gptr_.size();
}
inline void ObjectPtr::set_victim(bool victim) noexcept { ; }
inline bool ObjectPtr::is_victim() const noexcept { return false; }

} // namespace rosin