#pragma once

namespace rosin {

template <size_t NBuckets,
          typename Key,
          typename Tp,
          typename Hash,
          typename Pred,
          typename Alloc,
          typename Lock>
SyncHashMap<NBuckets, Key, Tp, Hash, Pred, Alloc, Lock>::SyncHashMap() {
  pool_ = CachePool::global_cache_pool();
  memset(buckets_, 0, sizeof(buckets_));
  pool_->get_mmanager()->fix_by_obj(sizeof(Key) + sizeof(Tp));
}

template <size_t NBuckets,
          typename Key,
          typename Tp,
          typename Hash,
          typename Pred,
          typename Alloc,
          typename Lock>
SyncHashMap<NBuckets, Key, Tp, Hash, Pred, Alloc, Lock>::SyncHashMap(
    CachePool* pool)
    : pool_(pool) {
  memset(buckets_, 0, sizeof(buckets_));
  pool_->get_mmanager()->fix_by_obj(sizeof(Key) + sizeof(Tp));
}

template <size_t NBuckets,
          typename Key,
          typename Tp,
          typename Hash,
          typename Pred,
          typename Alloc,
          typename Lock>
SyncHashMap<NBuckets, Key, Tp, Hash, Pred, Alloc, Lock>::~SyncHashMap() {
  clear();
}

template <size_t NBuckets,
          typename Key,
          typename Tp,
          typename Hash,
          typename Pred,
          typename Alloc,
          typename Lock>
template <typename K1>
std::unique_ptr<Tp>
SyncHashMap<NBuckets, Key, Tp, Hash, Pred, Alloc, Lock>::get(K1&& k) {
  Tp* stored_v = reinterpret_cast<Tp*>(::operator new(sizeof(Tp)));
  if (get(std::forward<K1>(k), *stored_v))
    return std::unique_ptr<Tp>(stored_v);
  if (stored_v)
    ::operator delete(stored_v);
  return nullptr;
}

template <size_t NBuckets,
          typename Key,
          typename Tp,
          typename Hash,
          typename Pred,
          typename Alloc,
          typename Lock>
template <typename K1>
bool SyncHashMap<NBuckets, Key, Tp, Hash, Pred, Alloc, Lock>::get(K1&& k,
                                                                  Tp& v) {
  auto start = Time::get_cycles_stt();
  auto end = start;

  auto hasher = Hash();
  auto key_hash = hasher(k);
  auto bucket_idx = key_hash % NBuckets;

  auto ul = std::unique_lock(locks_[bucket_idx]);

  auto prev_next = &buckets_[bucket_idx];
  BNPtr node = buckets_[bucket_idx];
  FoundStats found = NOT_FOUND;
  RetCode ret;
  while (node) {  // node->pair.st如果不为空是能记录到存储介质信息的
    found = iterate_list(key_hash, k, prev_next, node);
    if (found != NOT_FOUND)
      break;
  }
  if (found == NOT_FOUND) {
    ul.unlock();
    // ROSIN_LOG(kDebug) << "node not found";
    pool_->inc_cache_miss();
    goto failed;
  }
  assert(node);

  do {
    ret = node->pair.copy_to_(&v, sizeof(Tp), sizeof(Key));
    if (ret == RetCode::Succ) {
      if (found != FAR_FOUND)
        found = LOCAL_FOUND;
      break;
    }

    if (ret == RetCode::Fault_Challenge)
      ret = pool_->challenge(node->pair, sizeof(Key) + sizeof(Tp));

    if (ret == RetCode::Fault_Swap) {
      auto swap_stt = Time::get_cycles_stt();
      ret = pool_->swap_in(node->pair, sizeof(Key) + sizeof(Tp));
      auto swap_end = Time::get_cycles_end();
      if (ret == RetCode::Succ) {
        pool_->record_swap_in_cost(swap_end - swap_stt, sizeof(Key) + sizeof(Tp));
        found = FAR_FOUND;
      }
    }

    if (ret == RetCode::Fault_Recon) {
      pool_->inc_cache_victim_hit(&node->pair);
      node = delete_node(prev_next, node);
      ul.unlock();
      goto failed;
    }
  } while (true);

  ul.unlock();
  pool_->inc_cache_hit(found == LOCAL_FOUND ? LOCAL_DRAM : FAR_DRAM);
  LogAllocator::count_access();
  end = Time::get_cycles_end();
  pool_->record_access_cost(end - start, sizeof(v), found == LOCAL_FOUND ? LOCAL_DRAM : FAR_DRAM);
  return true;

failed:
  if (kEnableConstruct && pool_->get_construct_func()) {
    ConstructArgs args = {&k, sizeof(k), &v, sizeof(v)};
    ConstructPlug plug;
    pool_->construct_stt(plug);
    bool succ = pool_->construct(&args) == 0;
    if (!succ)  // failed to re-construct
      return false;
    // successfully re-constructed
    set(k, v);
    pool_->construct_add(sizeof(v), plug);
    pool_->construct_end(plug);
    return succ;
  }
  return false;
}

template <size_t NBuckets,
          typename Key,
          typename Tp,
          typename Hash,
          typename Pred,
          typename Alloc,
          typename Lock>
template <typename K1>
bool SyncHashMap<NBuckets, Key, Tp, Hash, Pred, Alloc, Lock>::remove(K1&& k) {
  auto hasher = Hash();
  auto key_hash = hasher(k);
  auto bucket_idx = key_hash % NBuckets;

  auto ul = std::unique_lock(locks_[bucket_idx]);

  auto prev_next = &buckets_[bucket_idx];
  BNPtr node = buckets_[bucket_idx];
  FoundStats found = NOT_FOUND;

  while (node) {
    found = iterate_list(key_hash, k, prev_next, node);
    if (found != NOT_FOUND)
      break;
  }
  if (found == NOT_FOUND)
    return false;
  assert(node);
  delete_node(prev_next, node);
  /* should not count access for remove() */
  // LogAllocator::count_access();
  return true;
}

template <size_t NBuckets,
          typename Key,
          typename Tp,
          typename Hash,
          typename Pred,
          typename Alloc,
          typename Lock>
template <typename K1, typename Tp1>
bool SyncHashMap<NBuckets, Key, Tp, Hash, Pred, Alloc, Lock>::set(
    const K1& k,
    const Tp1& v) {
  auto hasher = Hash();
  auto key_hash = hasher(k);
  auto bucket_idx = key_hash % NBuckets;

  auto ul = std::unique_lock(locks_[bucket_idx]);

  auto prev_next = &buckets_[bucket_idx];
  auto node = buckets_[bucket_idx];
  while (node) {
    FoundStats found = iterate_list(key_hash, k, prev_next, node);
    if (found != NOT_FOUND) {
      // Tp tmp_v = v;
      assert(sizeof(v) <= sizeof(Tp));
      // try to set in place
      RetCode ret;
      do {
        ret = node->pair.copy_from_(&v, sizeof(Tp1), sizeof(Key));

        if (ret == RetCode::Succ)
          break;

        if (ret == RetCode::Fault_Challenge)
          ret = pool_->challenge(node->pair, sizeof(Key) + sizeof(Tp));

        if (ret == RetCode::Fault_Swap)
          ret = pool_->swap_in(node->pair, sizeof(Key) + sizeof(Tp));

        if (ret == RetCode::Fault_Recon) {
          node = delete_node(prev_next, node);
          goto faulted;
        }
      } while (true);

      ul.unlock();
      LogAllocator::count_access();
      return true;
    }
  }

faulted:
  auto new_node = create_node(key_hash, k, v);
  if (!new_node)
    return false;
  *prev_next = new_node;
  ul.unlock();
  LogAllocator::count_access();
  return true;
}

template <size_t NBuckets,
          typename Key,
          typename Tp,
          typename Hash,
          typename Pred,
          typename Alloc,
          typename Lock>
bool SyncHashMap<NBuckets, Key, Tp, Hash, Pred, Alloc, Lock>::clear() {
  for (int idx = 0; idx < NBuckets; idx++) {
    auto ul = std::unique_lock(locks_[idx]);
    auto prev_next = &buckets_[idx];
    auto node = buckets_[idx];
    while (node)
      node = delete_node(prev_next, node);
  }
  return true;
}

template <size_t NBuckets,
          typename Key,
          typename Tp,
          typename Hash,
          typename Pred,
          typename Alloc,
          typename Lock>
using BNPtr = typename SyncHashMap<NBuckets, Key, Tp, Hash, Pred, Alloc, Lock>::
    BucketNode*;

/** Utility functions */
template <size_t NBuckets,
          typename Key,
          typename Tp,
          typename Hash,
          typename Pred,
          typename Alloc,
          typename Lock>
template <typename K1, typename Tp1>
inline BNPtr<NBuckets, Key, Tp, Hash, Pred, Alloc, Lock>
SyncHashMap<NBuckets, Key, Tp, Hash, Pred, Alloc, Lock>::create_node(
    uint64_t key_hash,
    K1&& k,
    Tp1&& v) {
  // Tp tmp_v = v;
  assert(sizeof(k) <= sizeof(Key));
  assert(sizeof(v) <= sizeof(Tp));
  // auto allocator = pool_->get_allocator();

  auto* new_node = new BucketNode();
  if (!pool_->alloc_to(sizeof(Key) + sizeof(Tp), &new_node->pair) ||
      !new_node->pair.copy_from(&k, sizeof(Key)) ||
      !new_node->pair.copy_from(&v, sizeof(Tp1), sizeof(Key))) {
    delete new_node;
    return nullptr;
  }
  // assert(!new_node->pair.null());
  if (new_node->pair.null()) {
    ROSIN_LOG(kError) << "new node KV pair is freed!";
    delete new_node;
    return nullptr;
  }
  new_node->key_hash = key_hash;
  new_node->next = nullptr;
  return new_node;
}

/** remove bucket_node from the list */
// should always use as `node = delete_node()` when iterating the list
template <size_t NBuckets,
          typename Key,
          typename Tp,
          typename Hash,
          typename Pred,
          typename Alloc,
          typename Lock>
inline BNPtr<NBuckets, Key, Tp, Hash, Pred, Alloc, Lock>
SyncHashMap<NBuckets, Key, Tp, Hash, Pred, Alloc, Lock>::delete_node(
    BNPtr* prev_next,
    BNPtr node) {
  assert(*prev_next == node);
  if (!node)
    return nullptr;
  auto next = node->next;

  // node->pair.free();
  // if (node->pair.is_victim())
  //   pool_->get_vcache()->remove(&node->pair);
  pool_->free(node->pair);
  delete node;

  *prev_next = next;
  return next;
}

/** return: <equal, valid> */
template <size_t NBuckets,
          typename Key,
          typename Tp,
          typename Hash,
          typename Pred,
          typename Alloc,
          typename Lock>
template <typename K1>
inline FoundStats
SyncHashMap<NBuckets, Key, Tp, Hash, Pred, Alloc, Lock>::iterate_list(
    uint64_t key_hash,
    K1&& k,
    BNPtr*& prev_next,
    BNPtr& node) {
  if (key_hash != node->key_hash) {
    prev_next = &(node->next);
    node = node->next;
    return NOT_FOUND;
  }
  FoundStats found = LOCAL_FOUND;
  std::byte k_buf[sizeof(Key)];
  auto tmp_k = std::launder(reinterpret_cast<Key*>(&k_buf));

  RetCode ret;
  do {
    ret = node->pair.copy_to_(tmp_k, sizeof(Key));

    if (ret == RetCode::Succ)
      break;

    if (ret == RetCode::Fault_Challenge)
      ret = pool_->challenge(node->pair, sizeof(Key) + sizeof(Tp));

    if (ret == RetCode::Fault_Swap) {
      auto swap_stt = Time::get_cycles_stt();
      ret = pool_->swap_in(node->pair, sizeof(Key) + sizeof(Tp));
      auto swap_end = Time::get_cycles_end();
      if (ret == RetCode::Succ) {
        pool_->record_swap_in_cost(swap_end - swap_stt, sizeof(Key) + sizeof(Tp));
        found = FAR_FOUND;
      }
    }

    if (ret == RetCode::Fault_Recon) {
      pool_->inc_cache_victim_hit(&node->pair);
      // prev remains the same when current node is deleted.
      node = delete_node(prev_next, node);
      return NOT_FOUND;
    }
  } while (true);

  if (!Pred()(k, *tmp_k)) {
    prev_next = &(node->next);
    node = node->next;
    return NOT_FOUND;
  }

  return found;
}

}  // namespace rosin
