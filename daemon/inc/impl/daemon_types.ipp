#pragma once

namespace rosin {

inline int64_t Client::new_region_id_(StorageType st) noexcept {
  static std::atomic_int_fast64_t region_id_ = 0;
  return region_id_++;
}

inline bool Client::alloc_region(StorageType st) {
  return alloc_region_(false, st);
}

/* for evacuator to temporarily overcommit memory during evacuation. It will
 * return more regions afterwards. */
inline bool Client::overcommit_region(StorageType st) {
  return alloc_region_(true, st);
}

inline Daemon *Daemon::get_daemon() {
  static std::mutex mtx_;
  static std::shared_ptr<Daemon> daemon_;
  if (daemon_)
    return daemon_.get();
  std::unique_lock<std::mutex> ul(mtx_);
  if (daemon_)
    return daemon_.get();
  daemon_ = std::make_shared<Daemon>();
  return daemon_.get();
}

} // namespace rosin