#include <cstddef>
#include <iostream>

#include "object.hpp"
#include "transient_ptr.hpp"

int main() {
  // int *x = nullptr;
  // void *ref = nullptr;
  // std::cout << "ref pointer addr: " << &ref << std::endl;

  // rosin::SmallObjectHdr small_obj;
  // small_obj.init(32, reinterpret_cast<uint64_t>(&ref));
  // std::cout << std::hex << small_obj.get_size() << " " << small_obj.get_rref()
  //           << std::endl;
  // std::cout << std::hex << *(reinterpret_cast<uint64_t *>(&small_obj))
  //           << std::endl;
  // std::cout << "small obj 2" << std::endl;
  // //  这个本来就是会报错的，不是small obj的size
  // small_obj.init(32 * 1024 - 8, reinterpret_cast<uint64_t>(&ref));
  // std::cout << small_obj.get_size() << " " << std::hex << small_obj.get_rref()
  //           << std::endl;
  // std::cout << std::hex << *(reinterpret_cast<uint64_t *>(&small_obj))
  //           << std::endl;
  /* size is too large, failed */
  // small_obj.init(32 * 1024 - 7, reinterpret_cast<uint64_t>(&ref)); // failed
  // std::cout << small_obj.get_size() << " " << std::hex << small_obj.get_rref()
  //           << std::endl;
  // std::cout << std::hex << *(reinterpret_cast<uint64_t *>(&small_obj))
  //           << std::endl;

  // std::cout << "Large obj test" << std::endl;
  // rosin::LargeObjectHdr large_obj;

  // void *ref = nullptr;
  // auto head = rosin::TransientPtr(reinterpret_cast<uint64_t>(ref),
  //                                        sizeof(rosin::LargeObjectHdr)); // 24
  // std::cout << head.get() << " " << head.null() << std::endl;
  // auto next = rosin::TransientPtr();
  // large_obj.init(32 * 1024 - 7, true, head, next);

  // std::cout << large_obj.get_size() << " " << std::hex << large_obj.get_rref()
  //           << std::endl;
  // std::cout << std::hex << *(reinterpret_cast<uint32_t *>(&large_obj)) << " "
  //           << *(reinterpret_cast<uint32_t *>(&large_obj) + 1) << " "
  //           << *(reinterpret_cast<uint64_t *>(&large_obj) + 1) << std::endl;

  return 0;
}