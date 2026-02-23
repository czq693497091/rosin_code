#include "object.hpp"
#include "resilient_func.hpp"

namespace rosin {

void ObjectPtr::free() noexcept {
  if (!gptr_.is_valid() || !gptr_.is_owner())
    return;
  gptr_.free_all();
  reset();
}

ObjectPtr::RetCode ObjectPtr::copy_from_(const void* src, size_t size, int64_t offset) noexcept {
  if (!gptr_.is_valid() || !gptr_.is_owner())
    return RetCode::Fault_Recon;
  
  if (gptr_.in_swap_p1())
    return RetCode::Fault_Challenge;
  
  if (gptr_.in_swap_p2())
    gptr_.wait_swap_end();

  if (gptr_.is_remote())
    return RetCode::Fault_Swap;

  if (!gptr_.set_mutate())
    return RetCode::Fault_Recon;
  
  gptr_.heat_up();
  
  if (!gptr_.is_large()) {
    if (!rmemcpy(gptr_.data() + offset, src, size))
      goto failed;
  } else {
    GenericPtr curr = gptr_;
    uint64_t token = curr.token();

    // skip offset
    while (offset > 0) {
      if (curr.null())
        goto failed;
      if (offset < curr.size())
        break;
      offset -= curr.size();
      curr = curr.next();
    }
    
    // write head obj
    if (!curr.is_valid())
      goto failed;
    ssize_t copy_size = std::min<ssize_t>(curr.size() - offset, size);
    if (!rmemcpy(curr.data() + offset, src, copy_size))
      goto failed;
    src = reinterpret_cast<const uint8_t *>(src) + copy_size;
    size -= copy_size;
    curr = curr.next();

    // write contd objs
    while (size > 0) {
      if (curr.null() || (curr.flags() & RosinObjMeta::kTokenMask) != token)
        goto failed;
      copy_size = std::min<ssize_t>(curr.size(), size);
      if (!rmemcpy(curr.data(), src, copy_size))
        goto failed;
      src = reinterpret_cast<const uint8_t *>(src) + copy_size;
      size -= copy_size;
      curr = curr.next();
    }
  }

  gptr_.end_mutate();
  return RetCode::Succ;

failed:
  gptr_.free_all();
  gptr_.end_mutate();
  return RetCode::Fault_Recon;
}

ObjectPtr::RetCode ObjectPtr::copy_to_(void* dst, size_t size, int64_t offset) noexcept {
  if (!gptr_.is_valid() || !gptr_.is_owner())
    return RetCode::Fault_Recon;
  
  if (gptr_.in_swap_p1())
    return RetCode::Fault_Challenge;
  
  if (gptr_.in_swap_p2())
    gptr_.wait_swap_end();

  if (gptr_.is_remote())
    return RetCode::Fault_Swap;

  if (!gptr_.set_mutate())
    return RetCode::Fault_Recon;

  gptr_.heat_up();
  
  if (!gptr_.is_large()) {
    if (!rmemcpy(dst, gptr_.data() + offset, size))
      goto failed;
  } else {
    GenericPtr curr = gptr_;
    uint64_t token = gptr_.token();

    // skip offset
    while (offset > 0) {
      if (curr.null())
        goto failed;
      if (offset < curr.size())
        break;
      offset -= curr.size();
      curr = curr.next();
    }

    // read head obj
    if (!curr.is_valid())
      goto failed;
    ssize_t copy_size = std::min<ssize_t>(curr.size() - offset, size);
    if (!rmemcpy(dst, curr.data() + offset, copy_size))
      goto failed;
    dst = reinterpret_cast<uint8_t *>(dst) + copy_size;
    size -= copy_size;
    curr = curr.next();

    // read contd objs
    while (size > 0) {
      if (curr.null() || (curr.flags() & RosinObjMeta::kTokenMask) != token)
        goto failed;
      copy_size = std::min<ssize_t>(curr.size(), size);
      if (!rmemcpy(dst, curr.data(), copy_size))
        goto failed;
      dst = reinterpret_cast<uint8_t *>(dst) + copy_size;
      size -= copy_size;
      curr = curr.next();
    }
  }

  gptr_.end_mutate();
  return RetCode::Succ;

failed:
  gptr_.free_all();
  gptr_.end_mutate();
  return RetCode::Fault_Recon;
}

uint64_t get_data_from(uint64_t entry) noexcept {
  return (entry & RosinObjMeta::kDataMask) >> RosinObjMeta::kDataBit << kWordShift;
}

uint64_t trim_remote_bit(uint64_t data) noexcept {
  return data & ~(RosinObjMeta::kRemoteMask << kWordShift);
}

size_t get_size_from(uint64_t entry) noexcept {
  size_t size = (entry & RosinObjMeta::kSizeMask) >> RosinObjMeta::kSizeBit;
  size = size + 1 << kWordShift;
  return size;
}

uint64_t form_entry(uint64_t data, size_t size) noexcept {
  size = ((size >> kWordShift) - 1 << RosinObjMeta::kSizeBit) & RosinObjMeta::kSizeMask;
  data = (data >> kWordShift << RosinObjMeta::kDataBit) & RosinObjMeta::kDataMask;
  return size | data;
}

} // namespace rosin