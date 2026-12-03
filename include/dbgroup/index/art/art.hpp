/*
 * Copyright 2022 Database Group, Nagoya University
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef ART_DBGROUP_INDEX_ART_ART_HPP_
#define ART_DBGROUP_INDEX_ART_ART_HPP_

// C++ standard libraries
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <optional>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

// our libraries
#include <dbgroup/constants.hpp>
#include <dbgroup/index/fix_len_wrapper.hpp>
#include <dbgroup/index/utility.hpp>
#include <dbgroup/lock/omcs_lock.hpp>
#include <dbgroup/lock/utility.hpp>
#include <dbgroup/memory/epoch_based_gc.hpp>
#include <dbgroup/memory/utility.hpp>
#include <dbgroup/thread/epoch_guard.hpp>

// local sources
#include "dbgroup/index/art/component/common.hpp"
#include "dbgroup/index/art/component/node.hpp"
#include "dbgroup/index/art/component/node_16.hpp"
#include "dbgroup/index/art/component/node_256.hpp"
#include "dbgroup/index/art/component/node_4.hpp"
#include "dbgroup/index/art/component/node_48.hpp"
#include "dbgroup/index/art/component/node_header.hpp"
#include "dbgroup/index/art/utility.hpp"

namespace dbgroup::index::art
{
/**
 * @brief A class for representing adaptive radix trees (ARTs).
 *
 * This class provides the standard APIs, which output payloads via
 * `PayloadBuf`. See `ArtFixLen` for APIs returning `std::optional`.
 *
 * @tparam Key A class of stored keys.
 * @tparam Payload A class of stored payloads.
 * @tparam GC A garbage collector for releasing nodes and payloads (it must
 * have `component::NodePage` and, for fixed-length payloads that are not
 * inlined, `component::Block<Payload>`).
 * @tparam Lock A class for locking each node.
 * @tparam Delta A class for representing delta updates.
 * @note By default, only `std::byte *` keys and payloads are treated as
 * variable-length data (specialize `::dbgroup::index::IsVarLenData` for other
 * types). Payloads accepted by `IsInlinable` (by default, pointers and
 * fixed-length payloads shorter than eight bytes) are embedded into nodes, and
 * the other payloads are allocated separately.
 * @note Nodes and variable-length payloads are released (not reused) after GC,
 * and only the blocks of fixed-length payloads are reused.
 * @note All the APIs except bulkload are thread-safe: they use optimistic lock
 * coupling, where readers only verify node versions and writers lock the nodes
 * to be modified. Scans guarantee consistency per node: each node is copied
 * into a consistent snapshot, and modifications after the copy may not be
 * returned. Bulkload must not be called concurrently with other APIs.
 */
template <class Key,
          class Payload,
          class GC = std::conditional_t<
              IsInlinable<Payload>() || IsVarLenData<Payload>(),
              ::dbgroup::memory::EpochBasedGC<component::NodePage>,
              ::dbgroup::memory::EpochBasedGC<component::NodePage, component::Block<Payload>>>,
          ::dbgroup::lock::OptimisticallyLockable Lock = ::dbgroup::lock::OMCSLock,
          class Delta = Payload>
class Art
{
  /*##########################################################################*
   * Internal types
   *##########################################################################*/

  using ScanKey = std::optional<std::tuple<Key, size_t, bool>>;
  using GCGuard = ::dbgroup::thread::EpochGuard;
  using NodeType = component::NodeType;
  using Node = component::NodeHeader<Payload, Lock>;
  using Record = typename Node::Record;
  using RecordRef = typename Node::RecordRef;
  using PayWOPtr = WOPtr<Payload>;
  using Node4 = component::Node4<Payload, Lock>;
  using Node16 = component::Node16<Payload, Lock>;
  using Node48 = component::Node48<Payload, Lock>;
  using Node256 = component::Node256<Payload, Lock>;
  using NodeIter = component::NodeIterator<Payload, Lock>;
  using NodeSnapshot = component::NodeSnapshot<Payload, Lock>;
  using NodePage = component::NodePage;
  using BlockPage = component::Block<Payload>;
  using OptGuard = typename Lock::OptGuard;
  using XGuard = typename Lock::XGuard;
  using Stack = std::vector<std::tuple<Node*, size_t, OptGuard, uint32_t>>;

 public:
  /*##########################################################################*
   * Public type declarations
   *##########################################################################*/

  /// @brief A class of keys.
  using KeyType = Key;

  /// @brief A class of payloads.
  using PayloadType = Payload;

  /// @brief A buffer for receiving payloads from this index.
  using PayloadBuf = ::dbgroup::index::PayloadBuf<Payload, kMaxVarPaySize>;

  /**
   * @brief A class for iterating through scan results.
   *
   * This class scans the snapshots of nodes, each of which is a consistent
   * copy of a node. Since published nodes never change their prefixes and
   * payload blocks are never overwritten, the snapshot of a child is consistent
   * with that of its parent even if the child has been removed from the tree.
   * However, this class searches the current position again if a child has been
   * removed (i.e., swapped or deleted) to read the latest nodes, reusing the
   * snapshots of upper nodes that have not been removed.
   *
   * @tparam kForward A flag for indicating forward or backward order.
   */
  template <bool kForward = true>
  class Iterator;

  /**
   * @brief A class for constructing ARTs with given parameters.
   *
   * If a garbage collector is given, the built ART shares it, and so the
   * parameters of garbage collection are ignored.
   *
   * @tparam T A class to be constructed (this class or a class whose
   * constructors receive the same arguments, such as `ArtFixLen`).
   */
  template <class T>
  class BuilderFor;

  /// @brief A class for constructing ARTs with given parameters.
  using Builder = BuilderFor<Art>;

  /*##########################################################################*
   * Public constructors and assignment operators
   *##########################################################################*/

  /**
   * @brief Construct a new adaptive radix tree.
   *
   * @param gc_interval_ms The interval of garbage collection in milliseconds
   * (default: `kDefaultGCTime`).
   * @param gc_thread_num The number of worker threads for garbage collection
   * (default: `kDefaultGCThreadNum`).
   */
  explicit Art(  //
      const size_t gc_interval_ms = kDefaultGCTime,
      const size_t gc_thread_num = kDefaultGCThreadNum)
      : gc_{std::make_shared<GC>(gc_interval_ms, gc_thread_num)}
  {
  }

  /**
   * @brief Construct a new adaptive radix tree.
   *
   * @param gc A garbage collector shared with other indexes.
   * @throws std::invalid_argument if the garbage collector is `nullptr`.
   */
  explicit Art(  //
      std::shared_ptr<GC> gc)
      : gc_{VerifyGC(std::move(gc))}
  {
  }

  Art(const Art&) = delete;
  Art(Art&&) = delete;

  auto operator=(const Art&) -> Art& = delete;
  auto operator=(Art&&) -> Art& = delete;

  /*##########################################################################*
   * Public destructors
   *##########################################################################*/

  /**
   * @brief Destroy the object.
   *
   */
  ~Art() { DeleteTree(root_.load(kRelaxed)); }

  /*##########################################################################*
   * Public read APIs
   *##########################################################################*/

  /**
   * @brief Read the payload corresponding to a given key if it exists.
   *
   * @param[in] key A search key.
   * @param[in] key_len The length of a target key.
   * @param[out] out A buffer for storing a read payload (ignored if nullptr).
   * @retval true if the key exists.
   * @retval false otherwise.
   * @throws std::invalid_argument if the key length is invalid.
   * @note If this function returns false, the contents of `out` are
   * unspecified.
   */
  auto
  Read(  //
      const Key& key,
      const size_t key_len,
      PayloadBuf* const out)  //
      -> bool
  {
    VerifyKeyLength(key_len);
    const auto gc_grd = gc_->CreateEpochGuard();
    const auto* bin_key = ConvertToBinaryData(key);

    Stack stack{};
    stack.reserve(sizeof(Key));
    while (true) {
      const auto offset = SearchTargetNode(stack, bin_key, key_len);
      if (!std::get<0>(stack.back())) {
        stack.pop_back();  // remove a dummy element (i.e., the key does not exist)
      }
      auto* node = std::get<0>(stack.back());
      auto& grd = std::get<2>(stack.back());

      Record record{};
      if (offset + 1 >= key_len && offset >= node->GetLevel()) {
        // the prefix matched, so search a payload in the current node
        assert(offset < key_len);
        if (const auto rec_ref = node->SearchRecord(bin_key[offset]); rec_ref) {
          record = rec_ref.Load();
        }
      }

      if (record.HasChild()) {
        // the child node may have a payload in its header
        auto* child = record.GetChild();
        auto child_grd = child->GetGuard();
        if (!grd.VerifyVersion(kInsDelMask)) continue;

        const auto exist = CopyPayload(child->GetPayloadRef().Load(), out);
        if (child_grd.VerifyVersion()) return exist;
        continue;
      }

      const auto exist = CopyPayload(record, out);
      if (grd.VerifyVersion()) return exist;
    }
  }

  /**
   * @brief Perform a range scan in forward order with given keys.
   *
   * @param begin_key A pair of a begin key and its openness (true=closed).
   * @param end_key A pair of an end key and its openness (true=closed).
   * @return An iterator for accessing the records in forward order.
   * @throws std::invalid_argument if the length of a given key is invalid.
   * @note The iterator holds a guard for GC, so it must be destroyed before
   * this index (long-lived iterators delay the release of garbage). Since GC
   * guards cannot be nested, a thread holding the iterator must not call the
   * other APIs.
   */
  [[nodiscard]]
  auto
  Scan(  //
      const ScanKey& begin_key = std::nullopt,
      const ScanKey& end_key = std::nullopt)  //
      -> Iterator<true>
  {
    VerifyScanKeys(begin_key, end_key);
    return Iterator<true>{begin_key, end_key, &root_, gc_->CreateEpochGuard()};
  }

  /**
   * @brief Perform a range scan in backward order with given keys.
   *
   * @param begin_key A pair of a begin key and its openness (true=closed).
   * @param end_key A pair of an end key and its openness (true=closed).
   * @return An iterator for accessing the records in backward order.
   * @throws std::invalid_argument if the length of a given key is invalid.
   * @note The iterator holds a guard for GC, so it must be destroyed before
   * this index (long-lived iterators delay the release of garbage). Since GC
   * guards cannot be nested, a thread holding the iterator must not call the
   * other APIs.
   */
  [[nodiscard]]
  auto
  ScanBackward(  //
      const ScanKey& begin_key = std::nullopt,
      const ScanKey& end_key = std::nullopt)  //
      -> Iterator<false>
  {
    VerifyScanKeys(begin_key, end_key);
    return Iterator<false>{begin_key, end_key, &root_, gc_->CreateEpochGuard()};
  }

  /*##########################################################################*
   * Public write APIs
   *##########################################################################*/

  /**
   * @brief Write (i.e., put) a given key/payload pair.
   *
   * @param key A target key.
   * @param key_len The length of a target key.
   * @param payload A target payload.
   * @param pay_len The length of a target payload.
   * @param merger A function for merging payloads.
   * @throws std::invalid_argument if the key or payload length is invalid.
   * @note This function is the alias of `Upsert`.
   */
  void
  Write(  //
      const Key& key,
      const size_t key_len,
      const Payload& payload,
      const size_t pay_len,
      Merger<Payload, Payload> merger = nullptr)
  {
    Put<kUpsert>(key, key_len, payload, pay_len, nullptr, merger);
  }

  /**
   * @brief Upsert (update or insert) a given key/payload pair.
   *
   * @param[in] key A target key.
   * @param[in] key_len The length of a target key.
   * @param[in] payload A target payload.
   * @param[in] pay_len The length of a target payload.
   * @param[out] old A buffer for storing a previous payload (ignored if
   * nullptr).
   * @param[in] merger A function for merging payloads (only used if the key
   * exists).
   * @retval true if an existing record is updated.
   * @retval false if a new record is inserted.
   * @throws std::invalid_argument if the key or payload length is invalid.
   */
  auto
  Upsert(  //
      const Key& key,
      const size_t key_len,
      const Payload& payload,
      const size_t pay_len,
      PayloadBuf* const old = nullptr,
      Merger<Payload, Payload> merger = nullptr)  //
      -> bool
  {
    return Put<kUpsert>(key, key_len, payload, pay_len, old, merger);
  }

  /**
   * @brief Insert a given key/payload pair.
   *
   * @param[in] key A target key.
   * @param[in] key_len The length of a target key.
   * @param[in] payload A target payload.
   * @param[in] pay_len The length of a target payload.
   * @param[out] old A buffer for storing an existing payload (ignored if
   * nullptr).
   * @retval true if a new record is inserted.
   * @retval false if the key exists.
   * @throws std::invalid_argument if the key or payload length is invalid.
   */
  auto
  Insert(  //
      const Key& key,
      const size_t key_len,
      const Payload& payload,
      const size_t pay_len,
      PayloadBuf* const old = nullptr)  //
      -> bool
  {
    return !Put<!kUpsert>(key, key_len, payload, pay_len, old);
  }

  /**
   * @brief Update a record using a given key/payload pair.
   *
   * @tparam T A delta-payload class (`Payload` or `Delta`).
   * @param[in] key A target key.
   * @param[in] key_len The length of a target key.
   * @param[in] payload A target payload or delta.
   * @param[in] pay_len The length of a target payload or delta.
   * @param[out] old A buffer for storing a previous payload (ignored if
   * nullptr).
   * @param[in] merger A function for merging payloads.
   * @retval true if the key exists (i.e., succeeded).
   * @retval false otherwise.
   * @throws std::invalid_argument if the key or payload length is invalid.
   * @note A delta (i.e., `T` is not `Payload`) requires `merger`.
   */
  template <class T = Payload>
  auto
  Update(  //
      const Key& key,
      const size_t key_len,
      const std::type_identity_t<T>& payload,
      const size_t pay_len,
      PayloadBuf* const old = nullptr,
      Merger<Payload, T> merger = nullptr)  //
      -> bool
  {
    static_assert(                                               //
        std::is_same_v<T, Payload> || std::is_same_v<T, Delta>,  //
        "The update API requires the pre-defined Payload or Delta types.");
    VerifyKeyLength(key_len);
    VerifyPayloadLength<T>(pay_len);
    const auto gc_grd = gc_->CreateEpochGuard();
    const auto* bin_key = ConvertToBinaryData(key);
    const void* src = GetSrcAddr(payload);

    Stack stack{};
    stack.reserve(sizeof(Key));
    while (true) {
      const auto [rec_ref, in_hdr] = SearchPayload(stack, bin_key, key_len);
      if (!rec_ref) return false;  // the key does not exist

      // overwrite the payload (unlocking increments the update version)
      if (auto x_grd = std::get<2>(stack.back()).TryLockX(kInsDelMask); x_grd) {
        StorePayload<T>(rec_ref, src, pay_len, old, merger);
        return true;
      }
      if (in_hdr) {
        stack.pop_back();  // retry from the node with the record
      }
    }
  }

  /**
   * @brief Delete a record using a given key.
   *
   * @param[in] key A target key.
   * @param[in] key_len The length of a target key.
   * @param[out] old A buffer for storing a deleted payload (ignored if
   * nullptr).
   * @retval true if the key exists (i.e., succeeded).
   * @retval false otherwise.
   * @throws std::invalid_argument if the key length is invalid.
   */
  auto
  Delete(  //
      const Key& key,
      const size_t key_len,
      PayloadBuf* const old = nullptr)  //
      -> bool
  {
    VerifyKeyLength(key_len);
    const auto gc_grd = gc_->CreateEpochGuard();
    const auto* bin_key = ConvertToBinaryData(key);

    Stack stack{};
    stack.reserve(sizeof(Key));
    while (true) {
      const auto [rec_ref, in_hdr] = SearchPayload(stack, bin_key, key_len);
      if (!rec_ref) return false;  // the key does not exist

      if (DeletePayload(stack, bin_key, rec_ref, old, in_hdr)) return true;
      if (in_hdr) {
        stack.pop_back();  // retry from the node with the record
      }
    }
  }

  /*##########################################################################*
   * Public utilities
   *##########################################################################*/

  /**
   * @brief Bulkload specified key/payload pairs.
   *
   * This function constructs a tree from sorted entries in a top-down manner,
   * so the entries must be unique and sorted in ascending order.
   *
   * @tparam Entry A container of a key/payload pair.
   * @param entries All entries for bulkload.
   * @param thread_num The number of threads used for bulkload.
   * @param leaf_fill Ignored (only for compatibility with other indexes).
   * @param inner_fill Ignored (only for compatibility with other indexes).
   * @throws std::invalid_argument if the entries have invalid key/payload
   * lengths or are not sorted without duplicates.
   * @throws std::logic_error if this index is not empty.
   * @note For variable-length payloads, each entry must be a tuple of a key, a
   * payload, the length of the key, and the length of the payload. If an
   * exception is thrown, this index remains empty and the nodes constructed so
   * far are released.
   */
  template <class Entry>
  void
  Bulkload(  //
      const std::vector<Entry>& entries,
      const size_t thread_num = 1,
      [[maybe_unused]] const double leaf_fill = 1.0,
      [[maybe_unused]] const double inner_fill = 1.0)
  {
    static_assert(  //
        !IsVarLenData<Payload>() || std::tuple_size_v<Entry> == 4,
        "Bulkload entries for variable-length payloads must include their lengths.");
    VerifyEmptiness();
    if (entries.empty()) return;

    // copy binary keys because ConvertToBinaryData may reuse its buffer
    auto&& keys = CopyBinaryKeys(entries);
    auto* root = BuildRecords(entries, keys, 0, entries.size(), 0, 0, thread_num);
    try {
      // GC may allocate a new list for garbage
      gc_->template AddGarbage<NodePage>(root_.load(kRelaxed));
    } catch (...) {
      DeleteTree(root);
      throw;
    }
    root_.store(root, kRelease);
  }

  /**
   * @retval 1st: The actual usage of this index.
   * @retval 2nd: The allocated memory amount for this index.
   */
  [[nodiscard]]
  auto
  MemoryUsage() const  //
      -> std::pair<size_t, size_t>
  {
    size_t total_used{};
    size_t total_alloc{};
    const auto& usage = MemoryUsageDetailed();
    for (const auto& [used, allocated] : usage) {
      total_used += used;
      total_alloc += allocated;
    }
    return {total_used, total_alloc};
  }

  /**
   * @return The memory usage of each depth (i.e., the root is at zero).
   * @retval 1st: The actual usage of nodes and payload blocks.
   * @retval 2nd: The allocated memory amount for nodes and payload blocks.
   * @note Payloads that are not inlined into nodes (i.e., long or
   * variable-length payloads) are counted at the depths of their nodes.
   */
  [[nodiscard]]
  auto
  MemoryUsageDetailed() const  //
      -> std::vector<std::pair<size_t, size_t>>
  {
    std::vector<std::pair<size_t, size_t>> usage{};
    TraverseAllNodes(root_.load(kAcquire), 0, [&](Node* node, const size_t depth) {
      if (usage.size() <= depth) {
        usage.resize(depth + 1);
      }
      auto& [used, allocated] = usage[depth];
      node->Visit([&](auto* n) {
        used += n->Usage();
        allocated += sizeof(*n);
        for (auto [key, record] : *n) {
          const auto block_size = record.GetBlockSize();  // zero for child nodes
          used += block_size;
          allocated += block_size;
        }
      });
      const auto block_size = node->GetRecord().GetBlockSize();
      used += block_size;
      allocated += block_size;
    });
    return usage;
  }

  /*##########################################################################*
   * Public type definitions
   *##########################################################################*/

  template <bool kForward>
  class Iterator
  {
    /*########################################################################*
     * Internal types
     *########################################################################*/

    /**
     * @brief A node snapshot, an iterator over it, and its relation to the end
     * key.
     *
     */
    struct Level {
      /// @brief A snapshot of a node.
      NodeSnapshot snapshot;

      /// @brief An iterator over the snapshot.
      NodeIter iter;

      /// @brief A flag for indicating the node is on the path of the end key
      /// (i.e., the preceding partial keys match the end key).
      bool on_end_path;

      /// @brief The source node of the snapshot.
      Node* node;
    };

    using IterStack = std::vector<Level>;

   public:
    /*########################################################################*
     * Public constructors and assignment operators
     *########################################################################*/

    /**
     * @brief Construct an empty iterator.
     *
     */
    Iterator() = default;

    /**
     * @brief Construct a new iterator object.
     *
     * @param begin_key A pair of a begin key and its openness (true=closed).
     * @param end_key A pair of an end key and its openness (true=closed).
     * @param root The root pointer of a tree.
     * @param gc_grd A guard for protecting nodes and payloads from GC.
     */
    Iterator(  //
        const ScanKey& begin_key,
        const ScanKey& end_key,
        const std::atomic<Node*>* root,
        GCGuard&& gc_grd)
        : gc_grd_{std::move(gc_grd)}
        , root_{root}
    {
      if constexpr (kForward) {
        SetEndKey(end_key);
        if (begin_key) {
          // copy the search key to this instance
          const auto& [key, key_len, closed] = *begin_key;
          std::memcpy(key_, ConvertToBinaryData(key), key_len);
          SearchBeginPath(static_cast<int64_t>(key_len), closed);
        } else {
          MoveToLeftmost();
        }
        MoveToLiveRecord();  // the begin position may not have a live record

        // an open begin key may be found in the header of a child node
        if (begin_key && !std::get<2>(*begin_key) && !stack_.empty()) {
          const auto& [key, key_len, closed] = *begin_key;
          if (GetKeyLength() == key_len
              && std::memcmp(key_, ConvertToBinaryData(key), key_len) == 0) {
            ++(*this);
          }
        }
        FetchPayload();
      } else {
        // backward scans end at the begin key
        SetEndKey(begin_key);
        if (end_key) {
          // copy the search key to this instance
          const auto& [key, key_len, closed] = *end_key;
          std::memcpy(key_, ConvertToBinaryData(key), key_len);
          SearchEndPath(static_cast<int64_t>(key_len), closed);
        } else {
          MoveToRightmost();
        }
        MoveToLiveRecord();  // the begin position may not have a live record
        FetchPayload();
      }
    }

    Iterator(Iterator&&) noexcept = default;
    auto operator=(Iterator&&) noexcept -> Iterator& = default;

    // forbid copying
    Iterator(const Iterator&) = delete;
    auto operator=(const Iterator&) -> Iterator& = delete;

    /*########################################################################*
     * Public destructors
     *########################################################################*/

    ~Iterator() = default;

    /*########################################################################*
     * Public operators for iterators
     *########################################################################*/

    /**
     * @retval true if this iterator indicates a live record.
     * @retval false otherwise.
     */
    [[nodiscard]]
    constexpr explicit
    operator bool() const noexcept
    {
      return !stack_.empty();
    }

    /**
     * @retval 1st: A key indicated by the iterator.
     * @retval 2nd: A payload indicated by the iterator.
     */
    [[nodiscard]]
    auto
    operator*() const noexcept  //
        -> std::pair<ReadOnly<Key>, ReadOnly<Payload>>
    {
      return {GetKey(), GetPayload()};
    }

    /**
     * @brief Forward the iterator to the next live record.
     *
     */
    void
    operator++()
    {
      if constexpr (kForward) {
        Forward();
      } else {
        Backward();
      }
      MoveToLiveRecord();
      FetchPayload();
    }

    /*########################################################################*
     * Public APIs
     *########################################################################*/

    /**
     * @return A key indicated by the iterator.
     * @note For variable-length keys, this function returns the pointer to an
     * internal buffer, which is invalidated by forwarding or destructing this
     * iterator.
     */
    [[nodiscard]]
    auto
    GetKey() const noexcept  //
        -> ReadOnly<Key>
    {
      if constexpr (kIsVarKey) {
        return reinterpret_cast<ReadOnly<Key>>(&(key_[0]));
      } else {
        return ConvertFromBinaryData<Key>(key_);
      }
    }

    /**
     * @return A payload indicated by the iterator.
     * @note For variable-length payloads, this function returns the pointer to
     * an internal buffer, which is invalidated by forwarding or destructing
     * this iterator.
     */
    [[nodiscard]]
    auto
    GetPayload() const noexcept  //
        -> ReadOnly<Payload>
    {
      if constexpr (kIsVarPay) {
        return reinterpret_cast<ReadOnly<Payload>>(&(payload_[0]));
      } else {
        Payload payload{};
        std::memcpy(&payload, &(payload_[0]), sizeof(Payload));
        return payload;
      }
    }

    /**
     * @return The length of a key indicated by the iterator.
     */
    [[nodiscard]]
    constexpr auto
    GetKeyLength() const noexcept  //
        -> size_t
    {
      return static_cast<size_t>(offset_ + 1);
    }

    /**
     * @return The length of a payload indicated by the iterator.
     */
    [[nodiscard]]
    constexpr auto
    GetPayloadLength() const noexcept  //
        -> size_t
    {
      return pay_len_;
    }

   private:
    /*########################################################################*
     * Internal constants
     *########################################################################*/

    /// @brief The maximum size of keys.
    static constexpr size_t kMaxKeySize = component::MaxKeySize<Key>();

    /// @brief The maximum size of payloads.
    static constexpr size_t kMaxPaySize = component::MaxPaySize<Payload>();

    /// @brief A flag for beginning from the last record of a child node.
    static constexpr bool kDescend = true;

    /*########################################################################*
     * Internal utilities for initialization
     *########################################################################*/

    /**
     * @brief Copy a given end key into this iterator if it exists.
     *
     * @param end_key A pair of an end key and its openness (true=closed).
     */
    void
    SetEndKey(  //
        const ScanKey& end_key)
    {
      if (!end_key) return;

      const auto& [e_key, e_len, e_closed] = *end_key;
      std::memcpy(end_key_, ConvertToBinaryData(e_key), e_len);
      end_key_len_ = static_cast<int64_t>(e_len);
      end_is_closed_ = e_closed;
    }

    /**
     * @brief Begin scanning from the header of a root node.
     *
     */
    void
    MoveToLeftmost()
    {
      auto&& level = MakeRootLevel(end_key_len_ > 0);
      record_ = level.iter.GetNode()->GetRecord();
      stack_.emplace_back(std::move(level));
      offset_ = -1;
    }

    /**
     * @brief Begin backward scanning from the last record of a root node.
     *
     */
    void
    MoveToRightmost()
    {
      stack_.emplace_back(MakeRootLevel());
      MoveToLastRecord();
    }

    /**
     * @brief Search the begin position along the path of the begin key.
     *
     * If this iterator has levels (i.e., it restarts scanning), this function
     * resumes the search from the last level. If a traversed child node has
     * been removed from the tree, this function retries the search from the
     * deepest node that has not been removed (see `RewindLevels`).
     *
     * @param key_len The length of the begin key.
     * @param closed A flag for indicating the begin position is
     * closed-interval.
     * @note This function assumes that the begin key is copied in `key_`
     * before calling this function.
     */
    void
    SearchBeginPath(  //
        const int64_t key_len,
        const bool closed)
    {
      auto stack = std::move(stack_);
      stack_.clear();
      while (!TrySearchBeginPath(stack, key_len, closed)) {
        RewindLevels(stack);
      }
      TrimStackWithEndKey(std::move(stack));
    }

    /**
     * @brief Try to search the begin position along the path of the begin key.
     *
     * Note that this function does not overwrite the begin key in `key_` before
     * going down to a child node, so the search can be retried with it.
     *
     * @param[in,out] stack A stack of the snapshots of traversed nodes, whose
     * last level is the header position of a node to begin the search (the
     * search begins from the root if the stack is empty).
     * @param[in] key_len The length of the begin key.
     * @param[in] closed A flag for indicating the begin position is
     * closed-interval.
     * @retval true if the begin position is found.
     * @retval false if a child node has been removed (i.e., retry is required).
     */
    auto
    TrySearchBeginPath(  //
        IterStack& stack,
        const int64_t key_len,
        const bool closed)  //
        -> bool
    {
      auto level = PopOrMakeRootLevel(stack, offset_);
      while (true) {
        // check a compressed key in the snapshot of a current node
        auto* snapshot = level.iter.GetNode();
        const auto p_cmp = snapshot->PrefixCmp(key_, key_len);
        if (p_cmp < 0) {
          // the prefix is smaller than the begin key
          pool_.emplace_back(std::move(level.snapshot));
          record_ = Record{};  // ignore the current position in a parent node
          --offset_;
          break;
        }

        // the prefix is larger than or equal to the begin key
        snapshot->CopyPrefixTo(key_, offset_);
        if (p_cmp > 0 || offset_ >= key_len) {
          // the prefix exceeds the begin key
          level.iter = NodeIter{snapshot, size_t{0}};
          GetRecordFrom(stack.emplace_back(std::move(level)).iter);  // update key_ and record_
          break;
        }

        // the current node has the same prefix, so search a record region
        const auto part_key = key_[offset_];
        level.iter = NodeIter{snapshot, part_key, kClosed};
        const auto& iter = stack.emplace_back(std::move(level)).iter;
        const auto is_end = iter.IsEnd();
        GetRecordFrom(iter);  // update key_ and record_

        // check a current record
        if (is_end || key_[offset_] > part_key) break;  // exceed the search key
        if (offset_ + 1 == key_len) {
          // found the search key
          if (closed) break;
          if (!record_.HasChild()) {
            record_ = Record{};  // ignore the current position
          }
          // otherwise, go down to the child because its header may have the
          // search key (the constructor skips it for open intervals)
          break;
        }

        // go down to the next level
        if (!record_.HasChild()) {
          // there is no child node, so begin from the next record
          record_ = Record{};  // ignore the current position
          break;
        }
        auto&& child = CopyChild(record_.GetChild());
        if (!child) return false;
        level = std::move(*child);
        ++offset_;
      }

      return true;
    }

    /**
     * @brief Search the begin position of backward scans along the end key.
     *
     * If this iterator has levels (i.e., it restarts scanning), this function
     * resumes the search from the last level. If a traversed child node has
     * been removed from the tree, this function retries the search from the
     * deepest node that has not been removed (see `RewindLevels`).
     *
     * @param key_len The length of the end key.
     * @param closed A flag for indicating the end key is closed-interval.
     * @param descend A flag for beginning from the last record of the child
     * node of the end key (i.e., the subtree of the end key is included).
     * @note This function assumes that the end key is copied in `key_` before
     * calling this function.
     */
    void
    SearchEndPath(  //
        const int64_t key_len,
        const bool closed,
        const bool descend = false)
    {
      while (!TrySearchEndPath(key_len, closed, descend)) {
        RewindLevels(stack_);
      }
    }

    /**
     * @brief Try to search the begin position of backward scans along the end
     * key.
     *
     * The search begins from the header position of the last level in this
     * iterator (or the root if there are no levels). Note that this function
     * does not overwrite the end key in `key_` before going down to a child
     * node, so the search can be retried with it.
     *
     * @param key_len The length of the end key.
     * @param closed A flag for indicating the end key is closed-interval.
     * @param descend A flag for beginning from the last record of the child
     * node of the end key.
     * @retval true if the begin position is found.
     * @retval false if a child node has been removed (i.e., retry is required).
     */
    auto
    TrySearchEndPath(  //
        const int64_t key_len,
        const bool closed,
        const bool descend)  //
        -> bool
    {
      int64_t offset{};
      auto level = PopOrMakeRootLevel(stack_, offset);
      while (true) {
        // check a compressed key in the snapshot of a current node
        auto* snapshot = level.iter.GetNode();
        const auto p_cmp = snapshot->PrefixCmp(key_, key_len);
        const auto ends_in_prefix = snapshot->GetLevel() >= static_cast<size_t>(key_len);
        if (p_cmp < 0 || (p_cmp == 0 && descend && ends_in_prefix)) {
          // all the records in the subtree precede the end key (or belong to
          // the subtree of the end key to be descended)
          snapshot->CopyPrefixTo(key_, offset);
          stack_.emplace_back(std::move(level));
          MoveToLastRecord();
          return true;
        }
        if (p_cmp > 0 || ends_in_prefix) {
          // the records in the subtree exceed the end key (or the end key ends
          // in the prefix), so only the header precedes it
          stack_.emplace_back(std::move(level));
          LoadPosition();
          return true;
        }

        // the current node has the same prefix, so search a record region
        snapshot->CopyPrefixTo(key_, offset);
        const auto part_key = key_[offset];
        level.iter = NodeIter{snapshot, part_key, kClosed};
        auto& iter = stack_.emplace_back(std::move(level)).iter;
        if (iter.IsEnd() || (*iter).first != part_key) {
          // the end key does not exist in this node
          MoveToPrevRecord();
          return true;
        }

        LoadPosition();
        if (offset + 1 == key_len) {
          // found the end key
          if (record_.HasChild()) {
            if (!closed) {
              MoveToPrevRecord();  // the child node only has larger keys
              return true;
            }
            if (descend) return GoDownToLastRecord();

            // the header of the child node may have the end key
            auto&& child = CopyChild(record_.GetChild());
            if (!child) return false;
            stack_.emplace_back(std::move(*child));
            LoadPosition();
          } else if (!closed) {
            MoveToPrevRecord();
          }
          return true;
        }

        // go down to the next level if possible
        if (!record_.HasChild()) return true;  // the current key precedes the end key
        auto&& child = CopyChild(record_.GetChild());
        if (!child) return false;
        level = std::move(*child);
        ++offset;
      }
    }

    /**
     * @brief Move the levels of a given stack into this iterator, removing
     * upper levels that are not required for the scan range.
     *
     * @param stack A stack of the snapshots of traversed nodes.
     * @note This function assumes that this iterator has no levels.
     */
    void
    TrimStackWithEndKey(  //
        IterStack&& stack)
    {
      assert(stack_.empty());
      if (stack.empty() || !stack.front().on_end_path) {
        // all the traversed nodes are in the scan range
        stack_ = std::move(stack);
        return;
      }

      for (auto&& level : stack) {
        if (!stack_.empty()) {
          // parents' prefix is smaller than the end key, so copy all the remaining nodes
          stack_.emplace_back(std::move(level));
          continue;
        }

        const auto* node = level.iter.GetNode();
        const auto p_cmp = node->PrefixCmp(end_key_, end_key_len_);
        const auto r_cmp = CompareWithEndKey(node->GetLevel());
        if (p_cmp > 0 || (p_cmp >= 0 && r_cmp > 0)) {
          // the prefix is larger than the end key
          break;
        }
        if (p_cmp < 0 || r_cmp < 0 || &level == &stack.back()) {
          // the prefix is smaller than the end key (or the current record matches the
          // closed end key in the bottom node), so the partial tree is to be scanned
          level.on_end_path = p_cmp == 0;
          stack_.emplace_back(std::move(level));
          continue;
        }
        // the prefix is the same as the end key, so we can ignore a current node in scanning
      }
    }

    /*########################################################################*
     * Internal utilities for forward scans
     *########################################################################*/

    /**
     * @brief Forward this iterator to the next position.
     *
     * Note that the next position may not have a live record.
     */
    void
    Forward()
    {
      if (record_.HasChild()) {
        // stop at the header position because it may include a payload
        if (!GoDown()) {
          Restart();  // the child node has been removed
        }
        return;
      }

      auto& iter = stack_.back().iter;
      if (iter.IsEmpty() && !EnterNode(iter.GetNode())) return;  // exceed the end key
      if (!MoveToNextRecord()) return;                           // scanning has finished

      // update a current record and check the end condition
      const auto& level = stack_.back();
      GetRecordFrom(level.iter);
      if (level.on_end_path && CompareWithEndKey(offset_) > 0) {
        stack_.clear();  // a current position exceeds the end key
      }
    }

    /**
     * @brief Go down to the child node of a current record.
     *
     * Note that this iterator stops at the header position of the child node.
     *
     * @retval true if the iterator goes down to the child node.
     * @retval false if the child node has been removed.
     */
    auto
    GoDown()  //
        -> bool
    {
      auto& parent = stack_.back();
      const auto on_end_path = parent.on_end_path && CompareWithEndKey(offset_) >= 0;
      auto&& level = CopyChild(record_.GetChild(), on_end_path);
      if (!level) return false;

      record_ = level->iter.GetNode()->GetRecord();
      if (on_end_path) {
        // the remaining records in the parent exceed the end key, so release it
        pool_.emplace_back(std::move(parent.snapshot));
        parent = std::move(*level);
      } else {
        // keep the parent node for backtracking
        stack_.emplace_back(std::move(*level));
      }
      return true;
    }

    /**
     * @brief Move from the header position into the records of a given node.
     *
     * If the node is on the path of the end key, this function compares its
     * prefix with the end key. The prefix is then copied into the current key.
     *
     * @param node The node at a current header position.
     * @retval true if the records of the node can be scanned.
     * @retval false if the node exceeds the end key (i.e., scanning has
     * finished).
     */
    auto
    EnterNode(       //
        Node* node)  //
        -> bool
    {
      if (auto& level = stack_.back(); level.on_end_path) {
        const auto cmp = node->PrefixCmp(end_key_, end_key_len_);
        if (cmp > 0) {  // a current position exceeds the end key
          stack_.clear();
          return false;
        }
        if (cmp < 0) {  // all the remaining records are in the scan range
          level.on_end_path = false;
        }
      }

      // copy a prefix to a current key
      node->CopyPrefixTo(key_, ++offset_);
      return true;
    }

    /**
     * @brief Move to the next record, backtracking to upper levels if needed.
     *
     * @retval true if there is the next record.
     * @retval false if scanning has finished.
     */
    auto
    MoveToNextRecord()  //
        -> bool
    {
      auto* iter = &(stack_.back().iter);
      ++(*iter);
      while (iter->IsEnd()) {
        // backtrack to the upper level
        pool_.emplace_back(std::move(stack_.back().snapshot));
        stack_.pop_back();
        if (stack_.empty()) return false;
        iter = &(stack_.back().iter);
        offset_ = iter->GetNode()->GetLevel();
        ++(*iter);
      }
      return true;
    }

    /**
     * @param offset The offset of a current partial key.
     * @retval A negative value if the iterator does not reach the end key.
     * @retval A positive value if the iterator has exceeded the end key.
     * @retval zero if the iterator partially/completely matches the end key.
     * @note This function assumes that the end key exists and the preceding
     * partial keys match it (i.e., a current level is on the path of the end
     * key).
     */
    [[nodiscard]]
    auto
    CompareWithEndKey(              //
        const size_t offset) const  //
        -> int
    {
      if (offset >= static_cast<size_t>(end_key_len_)) return 1;  // longer than the end key

      const int cur_key = key_[offset];
      const int end_key = end_key_[offset];
      const auto cmp = cur_key - end_key;
      const size_t last_offset = end_key_len_ - 1;
      return (!end_is_closed_ && offset == last_offset && cmp == 0) ? 1 : cmp;
    }

    /*########################################################################*
     * Internal utilities for backward scans
     *########################################################################*/

    /**
     * @brief Backward this iterator to the previous position.
     *
     * Note that the previous position may not have a live record.
     */
    void
    Backward()
    {
      if (record_.HasChild()) {
        if (!GoDownToLastRecord()) {
          Restart(kDescend);  // the child node has been removed
        }
        return;
      }

      if (stack_.back().iter.IsEmpty()) {
        // the header has been visited, so backtrack to the upper level
        pool_.emplace_back(std::move(stack_.back().snapshot));
        stack_.pop_back();
        if (stack_.empty()) return;  // scanning has finished
      }
      MoveToPrevRecord();
    }

    /**
     * @brief Go down to the last record of the child node of a current record.
     *
     * Note that this iterator stops at the header position of the child node
     * if it has no records.
     *
     * @retval true if the iterator goes down to the child node.
     * @retval false if the child node has been removed.
     */
    auto
    GoDownToLastRecord()  //
        -> bool
    {
      auto&& level = CopyChild(record_.GetChild());
      if (!level) return false;

      auto offset = offset_ + 1;
      level->iter.GetNode()->CopyPrefixTo(key_, offset);
      stack_.emplace_back(std::move(*level));
      MoveToLastRecord();
      return true;
    }

    /**
     * @brief Move the iterator of the top level to its previous record (or its
     * header if there are no previous records).
     *
     */
    void
    MoveToPrevRecord()
    {
      --(stack_.back().iter);
      LoadPosition();
    }

    /**
     * @brief Stop backward scanning if a current key precedes the begin key.
     *
     */
    void
    StopIfBeyondEndKey()
    {
      if (stack_.empty() || end_key_len_ == 0) return;

      const auto len = static_cast<int64_t>(GetKeyLength());
      const auto cmp = std::memcmp(key_, end_key_, std::min(len, end_key_len_));
      const auto beyond = (cmp != 0)              ? cmp < 0
                          : (len != end_key_len_) ? len < end_key_len_
                                                  : !end_is_closed_;
      if (beyond) {
        stack_.clear();
      }
    }

    /**
     * @brief Move the iterator of the top level to its last record (or its
     * header if there are no records).
     *
     */
    void
    MoveToLastRecord()
    {
      auto& level = stack_.back();
      level.iter = NodeIter{level.iter.GetNode(), size_t{k256}};
      MoveToPrevRecord();
    }

    /**
     * @brief Load the key and record at the position of the top level.
     *
     * Note that the header of a node corresponds to the partial key in its
     * parent node.
     */
    void
    LoadPosition()
    {
      const auto& iter = stack_.back().iter;
      const auto* node = iter.GetNode();
      if (iter.IsEmpty()) {
        offset_ = static_cast<int64_t>(node->GetLevel() - node->GetPrefixLength()) - 1;
        record_ = node->GetRecord();
      } else {
        offset_ = static_cast<int64_t>(node->GetLevel());
        GetRecordFrom(iter);
      }
    }

    /*########################################################################*
     * Internal utilities
     *########################################################################*/

    /**
     * @brief Copy a key/value pair from the record region of a corresponding
     * node.
     *
     * @param iter The internal iterator of a current position.
     */
    void
    GetRecordFrom(  //
        const NodeIter& iter)
    {
      if (iter.IsEnd()) {
        record_ = Record{};
        return;
      }
      std::tie(key_[offset_], record_) = *iter;
    }

    /**
     * @brief Move this iterator to the next live record if the current
     * position does not have a payload.
     *
     */
    void
    MoveToLiveRecord()
    {
      if constexpr (kForward) {
        while (!stack_.empty() && !record_.HasPayload()) {
          Forward();
        }
      } else {
        while (!stack_.empty() && !record_.HasPayload()) {
          Backward();
        }
        StopIfBeyondEndKey();
      }
    }

    /**
     * @brief Copy the payload of a current record into this iterator.
     *
     * Note that payload blocks are never modified after being published, so
     * the payloads in snapshots can be copied without verification.
     */
    void
    FetchPayload()
    {
      if (stack_.empty()) return;
      pay_len_ = record_.CopyPayload(&(payload_[0]));
    }

    /**
     * @brief Search the current position again.
     *
     * This function is called if a child node has been removed from the tree.
     * Since the records preceding the current position have already been
     * returned, the search begins from the current key (inclusive). The search
     * resumes from the deepest level whose node has not been removed (see
     * `RewindLevels`).
     *
     * @param descend A flag for beginning from the last record of the child
     * node of the current key in backward scans.
     */
    void
    Restart(  //
        const bool descend = false)
    {
      const auto key_len = static_cast<int64_t>(GetKeyLength());
      assert(key_len > 0);
      record_ = Record{};
      RewindLevels(stack_);
      if constexpr (kForward) {
        SearchBeginPath(key_len, kClosed);
      } else {
        SearchEndPath(key_len, kClosed, descend);
      }
    }

    /**
     * @brief Remove levels whose nodes have been removed from a given stack.
     *
     * Since published nodes never change their prefixes, a node that has not
     * been removed remains at the same position in the tree. Thus, this
     * function copies the node of the last level again, and removes the level
     * if the node has been removed (repeating it for the upper levels). Note
     * that the last level must be copied again because its snapshot may point
     * to a removed child, but the snapshots of the upper levels are reused.
     *
     * @param stack A stack of the snapshots of traversed nodes.
     * @note The last level of the returned stack indicates the header of a
     * new snapshot (the stack may become empty).
     */
    void
    RewindLevels(  //
        IterStack& stack)
    {
      while (!stack.empty()) {
        auto& level = stack.back();
        auto&& copy = CopyChild(level.node, level.on_end_path);
        pool_.emplace_back(std::move(level.snapshot));
        if (copy) {
          level = std::move(*copy);
          return;
        }
        stack.pop_back();
      }
    }

    /**
     * @brief Pop the last level of a given stack to resume a search from it,
     * or create the level of the root node if the stack is empty.
     *
     * @param[in,out] stack A stack of the snapshots of traversed nodes.
     * @param[out] offset The begin position of the prefix of the returned
     * level.
     * @return A level whose iterator indicates the header of the snapshot.
     */
    auto
    PopOrMakeRootLevel(  //
        IterStack& stack,
        int64_t& offset)  //
        -> Level
    {
      if (stack.empty()) {
        offset = 0;
        return MakeRootLevel(kForward && end_key_len_ > 0);
      }

      auto level = std::move(stack.back());
      stack.pop_back();
      const auto* node = level.iter.GetNode();
      offset = static_cast<int64_t>(node->GetLevel() - node->GetPrefixLength());
      return level;
    }

    /**
     * @brief Create a level with a consistent snapshot of a given node.
     *
     * Note that this function reuses the buffers of released levels.
     *
     * @param node A source node.
     * @param on_end_path A flag for indicating the node is on the path of the
     * end key.
     * @return A level whose iterator indicates the header of the snapshot.
     */
    auto
    CopyNode(  //
        Node* node,
        const bool on_end_path)  //
        -> Level
    {
      NodeSnapshot snapshot{};
      if (!pool_.empty()) {
        snapshot = std::move(pool_.back());
        pool_.pop_back();
      }

      auto grd = node->GetGuard();
      Node* copy{};
      do {
        copy = snapshot.Copy(node);
      } while (!grd.VerifyVersion());
      return Level{std::move(snapshot), NodeIter{copy}, on_end_path, node};
    }

    /**
     * @brief Create a level with the snapshot of the current root node.
     *
     * @param on_end_path A flag for indicating the node is on the path of the
     * end key.
     * @return A level whose iterator indicates the header of the snapshot.
     */
    auto
    MakeRootLevel(                       //
        const bool on_end_path = false)  //
        -> Level
    {
      while (true) {
        auto level = CopyNode(root_->load(kAcquire), on_end_path);
        if (!level.iter.GetNode()->IsRemoved()) return level;
        pool_.emplace_back(std::move(level.snapshot));  // the root has been swapped
      }
    }

    /**
     * @brief Create a level with the snapshot of a child node.
     *
     * Since published nodes never change their prefixes, the snapshot of a
     * removed child is still consistent with that of its parent. However, this
     * function rejects removed children to read the latest nodes.
     *
     * @param node A child node.
     * @param on_end_path A flag for indicating the node is on the path of the
     * end key.
     * @return A level whose iterator indicates the header of the snapshot if
     * the child has not been removed, or `std::nullopt` otherwise.
     */
    auto
    CopyChild(  //
        Node* node,
        const bool on_end_path = false)  //
        -> std::optional<Level>
    {
      auto level = CopyNode(node, on_end_path);
      if (!level.iter.GetNode()->IsRemoved()) return level;
      pool_.emplace_back(std::move(level.snapshot));
      return std::nullopt;
    }

    /*########################################################################*
     * Internal member variables
     *########################################################################*/

    /// @brief A guard for protecting nodes and payloads from GC.
    GCGuard gc_grd_{};

    /// @brief The root pointer of a tree.
    const std::atomic<Node*>* root_{};

    /// @brief The stack of node snapshots and their iterators for each level.
    IterStack stack_{};

    /// @brief Released snapshots for reusing their buffers.
    std::vector<NodeSnapshot> pool_{};

    /// @brief A copy of the record in a current position.
    Record record_{};

    /// @brief The offset value of a current position.
    int64_t offset_{};

    /// @brief The length of the end key if it exists (zero otherwise).
    int64_t end_key_len_{};

    /// @brief A flag for indicating the end position is closed-interval.
    bool end_is_closed_{};

    /// @brief The actual key data of a current position.
    uint8_t key_[kMaxKeySize];

    /// @brief The actual key data of the end key.
    uint8_t end_key_[kMaxKeySize];

    /// @brief The payload of a current record.
    alignas(PayWOPtr) std::byte payload_[kMaxPaySize];

    /// @brief The length of the payload of a current record.
    size_t pay_len_{};
  };

  template <class T>
  class BuilderFor
  {
   public:
    /*########################################################################*
     * Public constructors and assignment operators
     *########################################################################*/

    BuilderFor() = default;

    BuilderFor(const BuilderFor&) = default;
    BuilderFor(BuilderFor&&) noexcept = default;

    auto operator=(const BuilderFor&) -> BuilderFor& = default;
    auto operator=(BuilderFor&&) noexcept -> BuilderFor& = default;

    /*########################################################################*
     * Public destructors
     *########################################################################*/

    ~BuilderFor() = default;

    /*########################################################################*
     * Public utilities
     *########################################################################*/

    /**
     * @brief Construct an ART with the set parameters.
     *
     * @return A constructed ART.
     * @note If a garbage collector is set, the ART uses it instead of creating
     * a new one with the set parameters.
     */
    [[nodiscard]]
    auto
    Build() const  //
        -> std::unique_ptr<T>
    {
      if (gc_) return std::make_unique<T>(gc_);
      return std::make_unique<T>(gc_interval_, gc_thread_num_);
    }

    /*########################################################################*
     * Public setters
     *########################################################################*/

    /**
     * @param gc_interval_ms The interval of garbage collection [ms].
     * @return Oneself.
     * @note This value is ignored if a garbage collector is set.
     */
    auto
    SetGCInterval(                             //
        const size_t gc_interval_ms) noexcept  //
        -> BuilderFor&
    {
      gc_interval_ = gc_interval_ms;
      return *this;
    }

    /**
     * @param gc_thread_num The number of threads for garbage collection.
     * @return Oneself.
     * @note This value is ignored if a garbage collector is set.
     */
    auto
    SetGCThreadNum(                           //
        const size_t gc_thread_num) noexcept  //
        -> BuilderFor&
    {
      gc_thread_num_ = gc_thread_num;
      return *this;
    }

    /**
     * @param gc A garbage collector shared with other indexes.
     * @return Oneself.
     * @note A set garbage collector takes priority over the parameters of
     * garbage collection.
     */
    auto
    SetGC(                                //
        std::shared_ptr<GC> gc) noexcept  //
        -> BuilderFor&
    {
      gc_ = std::move(gc);
      return *this;
    }

   private:
    /*########################################################################*
     * Internal member variables
     *########################################################################*/

    /// @brief The interval of garbage collection [ms].
    size_t gc_interval_{kDefaultGCTime};

    /// @brief The number of threads for garbage collection.
    size_t gc_thread_num_{kDefaultGCThreadNum};

    /// @brief A garbage collector shared with other indexes (if set).
    std::shared_ptr<GC> gc_{};
  };

 private:
  /*##########################################################################*
   * Internal constants
   *##########################################################################*/

  /// @brief A flag for indicating variable-length keys.
  static constexpr bool kIsVarKey = IsVarLenData<Key>();

  /// @brief The maximum size of keys.
  static constexpr size_t kMaxKeySize = component::MaxKeySize<Key>();

  /// @brief A flag for indicating variable-length payloads.
  static constexpr bool kIsVarPay = IsVarLenData<Payload>();

  /// @brief The maximum size of payloads.
  static constexpr size_t kMaxPaySize = component::MaxPaySize<Payload>();

  /// @brief A flag for indicating a header contains a payload.
  static constexpr bool kInHeader = true;

  /// @brief A flag for overwriting existing records in `Put`.
  static constexpr bool kUpsert = true;

  /// @brief The number of bits for representing node levels.
  static constexpr size_t kLevelBitNum = component::kLevelBitNum;

  /// @brief The maximum length of compressed prefixes embedded in node headers.
  static constexpr size_t kMaxPrefixLen = component::kMaxPrefixLen;

  /// @brief The capacity of Node48.
  static constexpr size_t k48 = component::k48;

  /*##########################################################################*
   * Internal classes
   *##########################################################################*/

  /**
   * @brief A class for retaining the binary representations of keys.
   *
   * This class stores keys in a list of chunks, so it does not reallocate
   * existing keys. Each chunk is released when all of its keys are consumed
   * (see `Release`), which bounds the total memory usage during bulkloading.
   */
  class BinaryKeys
  {
   public:
    /*########################################################################*
     * Public constructors and assignment operators
     *########################################################################*/

    /**
     * @brief Create an empty container.
     *
     * @param key_num The expected number of keys.
     */
    explicit BinaryKeys(  //
        const size_t key_num)
    {
      addrs_.reserve(key_num);
      lens_.reserve(key_num);
    }

    /*########################################################################*
     * Public APIs
     *########################################################################*/

    /**
     * @brief Copy a given binary key into this container.
     *
     * @param key A binary key.
     * @param key_len The length of the key.
     */
    void
    Append(  //
        const uint8_t* key,
        const size_t key_len)
    {
      if (chunks_.empty() || chunk_used_ + key_len > kChunkSize) {
        // a key must not span chunks, so prepare a new chunk
        auto& chunk = chunks_.emplace_back(std::make_unique<Chunk>());
        chunk->data = std::make_unique_for_overwrite<uint8_t[]>(kChunkSize);
        chunk->first_key = addrs_.size();
        chunk_used_ = 0;
      }

      auto& chunk = *chunks_.back();
      auto* addr = &(chunk.data[chunk_used_]);
      std::memcpy(addr, key, key_len);
      chunk_used_ += key_len;
      chunk.remaining.fetch_add(1, std::memory_order_relaxed);
      addrs_.emplace_back(addr);
      lens_.emplace_back(static_cast<uint16_t>(key_len));
    }

    /**
     * @brief Mark a given key as consumed.
     *
     * If all the keys in a chunk are consumed, the chunk is released.
     *
     * @param pos The position of a key.
     * @note This function is thread-safe, but a consumed key must not be
     * accessed anymore.
     */
    void
    Release(  //
        const size_t pos)
    {
      // find the last chunk whose first key precedes the given position
      auto&& iter = std::upper_bound(
          chunks_.begin(), chunks_.end(), pos,
          [](const size_t p, const std::unique_ptr<Chunk>& c) { return p < c->first_key; });
      auto& chunk = **std::prev(iter);
      if (chunk.remaining.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        chunk.data.reset();
      }
    }

    /**
     * @param pos The position of a key.
     * @return The binary key at the position.
     */
    [[nodiscard]]
    auto
    Get(                         //
        const size_t pos) const  //
        -> const uint8_t*
    {
      return addrs_[pos];
    }

    /**
     * @param pos The position of a key.
     * @return The length of the key at the position.
     */
    [[nodiscard]]
    auto
    GetLength(                   //
        const size_t pos) const  //
        -> size_t
    {
      return lens_[pos];
    }

    /**
     * @param lhs The position of a key.
     * @param rhs The position of another key.
     * @retval true if the left key is less than the right one.
     * @retval false otherwise.
     */
    [[nodiscard]]
    auto
    IsLess(  //
        const size_t lhs,
        const size_t rhs) const  //
        -> bool
    {
      const auto l_len = GetLength(lhs);
      const auto r_len = GetLength(rhs);
      const auto cmp = std::memcmp(Get(lhs), Get(rhs), std::min(l_len, r_len));
      return cmp < 0 || (cmp == 0 && l_len < r_len);
    }

   private:
    /*########################################################################*
     * Internal classes
     *########################################################################*/

    /**
     * @brief A chunk for retaining consecutive keys.
     *
     */
    struct Chunk {
      /// @brief A buffer for keys.
      std::unique_ptr<uint8_t[]> data;

      /// @brief The position of the first key in this chunk.
      size_t first_key;

      /// @brief The number of keys that are not consumed yet.
      std::atomic_size_t remaining;
    };

    /*########################################################################*
     * Internal constants
     *########################################################################*/

    /// @brief The size of each chunk (i.e., 1 MiB).
    /// @note Keys are much smaller than chunks (see the static assertion on
    /// `kMaxKeySize`), so each key fits into one chunk.
    static constexpr size_t kChunkSize = 1UL << 20UL;

    /*########################################################################*
     * Internal member variables
     *########################################################################*/

    /// @brief Chunks for retaining keys.
    std::vector<std::unique_ptr<Chunk>> chunks_{};

    /// @brief The used size of the last chunk.
    size_t chunk_used_{};

    /// @brief The addresses of keys.
    std::vector<const uint8_t*> addrs_{};

    /// @brief The lengths of keys.
    std::vector<uint16_t> lens_{};
  };

  /*##########################################################################*
   * Internal utility functions
   *##########################################################################*/

  /**
   * @brief Release all the nodes and payloads in a subtree.
   *
   * @param node The root node of a subtree.
   */
  static void
  DeleteTree(  //
      Node* node)
  {
    TraverseAllNodes(node, 0, [](Node* n, size_t /*depth*/) {
      n->Visit([](auto* actual) {
        for (auto [key, record] : *actual) {
          record.ReleasePayload();  // child nodes have already been released
        }
      });
      n->GetPayloadRef().Clear();
      Node::Delete(n);
    });
  }

  /**
   * @brief Visit all the nodes in a subtree in post-order.
   *
   * Since child nodes are visited before their parent, a given function can
   * release each node.
   *
   * @tparam Func A class of functions that receive a node and its depth.
   * @param node A root node of a subtree.
   * @param depth The depth of the root node.
   * @param func A function to be called for each node.
   */
  template <class Func>
  static void
  TraverseAllNodes(  //
      Node* node,
      const size_t depth,
      const Func& func)
  {
    node->Visit([&](auto* n) {
      for (auto [key, record] : *n) {
        if (record.HasChild()) {
          TraverseAllNodes(record.GetChild(), depth + 1, func);
        }
      }
    });
    func(node, depth);
  }

  /**
   * @brief Search a leaf node by using a given key optimistically.
   *
   * This function traverses a tree with optimistic lock coupling: it gets the
   * version of a child node before verifying that of its parent. If the
   * verification fails or a given stack is not empty (i.e., a caller retries
   * its operation), this function resumes the traversal from the deepest node
   * in the stack whose prefix has not been modified (see `RewindStack`). Note
   * that if there is no completely matched path with the given key, a
   * returned stack will contain only nodes with the same prefix as the given
   * key.
   *
   * @param[in,out] stack A stack of traversed nodes with their offsets (i.e.,
   * the begin positions of their prefixes), guards, and versions at the time
   * they were reached.
   * @param[in] key A binary key.
   * @param[in] key_len The length of a key.
   * @param[out] record A record that is not a child node at the end of the
   * returned stack (ignored if nullptr).
   * @return The offset just after the prefix of the last node if the prefix
   * matches the given key, or the begin position of the prefix otherwise.
   * @note The guard of the last node is not verified after reading its
   * contents, so callers must verify it (or lock the node with it).
   * @note `record` is set only if the returned stack ends with a dummy element
   * (i.e., there is no child node for the given key in an intermediate level).
   */
  auto
  SearchTargetNode(  //
      Stack& stack,
      const uint8_t* key,
      const int64_t key_len,
      RecordRef* const record = nullptr) const  //
      -> size_t
  {
    while (true) {
      RewindStack(stack);
      if (stack.empty()) {
        auto* root = root_.load(kAcquire);
        auto grd = root->GetGuard();
        if (root->IsRemoved()) continue;  // the root has been swapped
        const auto ver = grd.GetVersion();
        stack.emplace_back(root, 0, std::move(grd), ver);
      }

      while (true) {
        auto& [node, node_offset, grd, ver] = stack.back();
        int64_t offset = node_offset;
        if (!node->HasSamePrefixWith(key, key_len, offset)) return offset;  // prefix mismatch
        if (offset + 1 >= key_len) return offset;  // reach the leaf node for the key

        // go down to the next level
        const auto rec_ref = node->SearchRecord(key[offset]);
        const auto rec = rec_ref ? rec_ref.Load() : Record{};
        if (!rec.HasChild()) {
          stack.emplace_back(nullptr, offset, OptGuard{}, 0U);  // a dummy element
          if (record) {
            *record = rec_ref;  // reuse the result in InsertNewNodes
          }
          return offset;
        }
        auto* child = rec.GetChild();
        auto child_grd = child->GetGuard();
        if (!grd.VerifyVersion(kInsDelMask)) break;

        const auto child_ver = child_grd.GetVersion();
        stack.emplace_back(child, offset + 1, std::move(child_grd), child_ver);
      }
    }
  }

  /**
   * @brief Remove nodes whose prefixes may have been modified from a stack.
   *
   * Since nodes are reached from the root via their prefixes, a node can be
   * reused for retries while its SMO version (i.e., its prefix and existence)
   * has not changed from the time it was reached. This function checks the
   * nodes in a given stack from the root, removes the first node whose SMO
   * version has changed and its descendants, and renews the guards of the
   * remaining nodes (note that guards may become empty after locking or
   * overwrite their versions after failed verification).
   *
   * @param stack A stack of traversed nodes.
   */
  static void
  RewindStack(  //
      Stack& stack)
  {
    if (!stack.empty() && !std::get<0>(stack.back())) {
      stack.pop_back();  // remove a dummy element
    }
    for (auto it = stack.begin(); it != stack.end(); ++it) {
      auto& [node, offset, grd, ver] = *it;
      grd = node->GetGuard();
      if (VerNE<kSMOMask>(grd, ver)) {
        stack.erase(it, stack.end());
        return;
      }
    }
  }

  /**
   * @brief Search the payload of a given key.
   *
   * If the payload exists, the last node in a given stack contains it (i.e.,
   * the child node is pushed if the payload is in its header), and the guard
   * of the node can be used to lock it.
   *
   * @param stack A stack of traversed nodes.
   * @param key A binary key.
   * @param key_len The length of the key.
   * @return A pair of a reference to the payload (empty if the key does not
   * exist) and a flag for indicating the payload is in a header.
   */
  auto
  SearchPayload(  //
      Stack& stack,
      const uint8_t* key,
      const size_t key_len) const  //
      -> std::pair<RecordRef, bool>
  {
    while (true) {
      const auto offset = SearchTargetNode(stack, key, key_len);
      if (!std::get<0>(stack.back())) {
        stack.pop_back();  // remove a dummy element (i.e., the key does not exist)
      }
      auto* node = std::get<0>(stack.back());
      auto& grd = std::get<2>(stack.back());

      Record record{};
      RecordRef rec_ref{};
      if (offset + 1 >= key_len && offset >= node->GetLevel()) {
        // the prefix matched, so search a payload in the current node
        assert(offset < key_len);
        rec_ref = node->SearchRecord(key[offset]);
        if (rec_ref) {
          record = rec_ref.Load();
        }
      }

      if (record.HasPayload()) return {rec_ref, !kInHeader};
      if (!record.HasChild()) {  // the key does not exist
        if (grd.VerifyVersion(kInsDelMask)) return {};
        continue;
      }

      // the child node may have a payload in its header
      auto* child = record.GetChild();
      auto child_grd = child->GetGuard();
      if (!grd.VerifyVersion(kInsDelMask)) continue;

      auto hdr_ref = child->GetPayloadRef();
      if (!hdr_ref.Load().HasPayload()) {
        if (child_grd.VerifyVersion(kInsDelMask)) return {};
        continue;
      }
      const auto child_ver = child_grd.GetVersion();
      stack.emplace_back(child, offset + 1, std::move(child_grd), child_ver);
      return {hdr_ref, kInHeader};
    }
  }

  /**
   * @brief Insert a given key/payload pair, or handle an existing record.
   *
   * @tparam kIsUpsert A flag for overwriting an existing record.
   * @param[in] key A target key.
   * @param[in] key_len The length of a target key.
   * @param[in] payload A target payload.
   * @param[in] pay_len The length of a target payload.
   * @param[out] old A buffer for storing an existing payload (ignored if
   * nullptr).
   * @param[in] merger A function for merging payloads (only used for upserts).
   * @retval true if the key exists (i.e., the record is updated for upserts).
   * @retval false if a new record is inserted.
   * @throws std::invalid_argument if the key or payload length is invalid.
   */
  template <bool kIsUpsert>
  auto
  Put(  //
      const Key& key,
      const size_t key_len,
      const Payload& payload,
      const size_t pay_len,
      PayloadBuf* const old,
      Merger<Payload, Payload> merger = nullptr)  //
      -> bool
  {
    VerifyKeyLength(key_len);
    VerifyPayloadLength(pay_len);
    const auto gc_grd = gc_->CreateEpochGuard();
    auto* gc = gc_.get();
    const auto* bin_key = ConvertToBinaryData(key);
    const void* src = GetSrcAddr(payload);
    auto create_pay = [&]() { return Record::FromPayload(gc, src, pay_len); };

    Stack stack{};
    stack.reserve(sizeof(Key));
    while (true) {
      RecordRef rec_ref{};
      const auto offset = SearchTargetNode(stack, bin_key, key_len, &rec_ref);
      auto* node = std::get<0>(stack.back());
      if (!node || offset + 1 < key_len || offset < node->GetLevel()) {
        // prefix matching failed
        if (InsertNewNodes(stack, rec_ref, bin_key, key_len, create_pay)) return false;
        continue;
      }

      // the key ends in the current node
      assert(offset < key_len);
      auto& grd = std::get<2>(stack.back());
      const auto part_key = bin_key[offset];
      rec_ref = node->SearchRecord(part_key);
      if (!rec_ref) {
        // the key does not exist, so insert a new record
        if (InsertRecord(stack, bin_key, part_key, create_pay)) return false;
        continue;
      }

      // there is a duplicate key, so check uniqueness or overwrite it
      const auto record = rec_ref.Load();
      if (record.HasPayload()) {
        if (StoreOrCopyPayload<kIsUpsert>(grd, rec_ref, record, src, pay_len, old, merger)) {
          return true;
        }
        continue;
      }
      if (!record.HasChild()) {
        // a record has been deleted, so reuse it
        auto x_grd = grd.TryLockX(kInsDelMask);
        if (!x_grd) continue;
        rec_ref.SetPayload(gc, src, pay_len);
        node->AddDeletedCount(-1);
        VerIncrement<kInsDelMask>(x_grd);
        return false;
      }

      // the child node may have a payload in its header
      auto* child = record.GetChild();
      auto child_grd = child->GetGuard();
      if (!grd.VerifyVersion(kInsDelMask)) continue;

      auto hdr_ref = child->GetPayloadRef();
      if (const auto header = hdr_ref.Load(); header.HasPayload()) {
        if (StoreOrCopyPayload<kIsUpsert>(child_grd, hdr_ref, header, src, pay_len, old, merger)) {
          return true;
        }
        continue;
      }
      auto x_grd = child_grd.TryLockX(kInsDelMask);
      if (!x_grd) continue;
      hdr_ref.SetPayload(gc, src, pay_len);
      VerIncrement<kInsDelMask>(x_grd);
      return false;
    }
  }

  /**
   * @brief Overwrite or copy an existing payload found with a given guard.
   *
   * For upserts, this function locks the node with the guard and overwrites the
   * payload (unlocking increments the update version). Otherwise, it copies the
   * payload and verifies that the node has not been modified.
   *
   * @tparam kIsUpsert A flag for overwriting the payload.
   * @param[in] grd The guard of the node containing the payload.
   * @param[in] rec_ref A reference to the payload.
   * @param[in] record The payload loaded from `rec_ref`.
   * @param[in] payload The address of a given payload.
   * @param[in] pay_len The length of the given payload.
   * @param[out] old A buffer for storing the existing payload (ignored if
   * nullptr).
   * @param[in] merger A function for merging payloads.
   * @retval true if succeeded.
   * @retval false if the node has been modified (i.e., retry is required).
   */
  template <bool kIsUpsert>
  auto
  StoreOrCopyPayload(  //
      OptGuard& grd,
      RecordRef rec_ref,
      const Record& record,
      const void* payload,
      const size_t pay_len,
      PayloadBuf* const old,
      Merger<Payload, Payload> merger)  //
      -> bool
  {
    if constexpr (kIsUpsert) {
      auto x_grd = grd.TryLockX(kInsDelMask);
      if (!x_grd) return false;
      StorePayload(rec_ref, payload, pay_len, old, merger);
      return true;
    } else {
      CopyPayload(record, old);
      return grd.VerifyVersion();
    }
  }

  /**
   * @brief Copy the payload in a given record into a buffer if it exists.
   *
   * @param[in] record A target record.
   * @param[out] out A buffer for storing the payload (ignored if nullptr).
   * @retval true if the payload exists.
   * @retval false otherwise.
   */
  static auto
  CopyPayload(  //
      const Record& record,
      PayloadBuf* const out)  //
      -> bool
  {
    if (!record.HasPayload()) return false;
    if (out) {
      out->len = record.CopyPayload(&(out->data[0]));
    }
    return true;
  }

  /**
   * @brief Overwrite the payload in a record with a given payload.
   *
   * If `merger` is given, this function stores a merged payload instead. The
   * current payload is copied into `old` only once and reused for merging.
   *
   * @tparam T A delta-payload class (`Payload` or `Delta`).
   * @param[in] record A target record that contains a payload.
   * @param[in] payload The address of a given payload or delta.
   * @param[in] pay_len The length of the given payload or delta.
   * @param[out] old A buffer for storing the previous payload (ignored if
   * nullptr).
   * @param[in] merger A function for merging payloads.
   * @note A delta (i.e., `T` is not `Payload`) requires `merger`.
   */
  template <class T = Payload>
  void
  StorePayload(  //
      RecordRef record,
      const void* payload,
      const size_t pay_len,
      PayloadBuf* const old,
      Merger<Payload, T> merger)
  {
    assert(record.HasPayload());
    if (!merger) {
      assert((std::is_same_v<T, Payload>));  // a delta requires a merger
      CopyPayload(record.Load(), old);
      record.SetPayload(gc_.get(), payload, pay_len);
      return;
    }

    // copy the current payload to pass an aligned object to the merger
    alignas(PayWOPtr) std::byte buf[kMaxPaySize];
    alignas(PayWOPtr) std::byte merged[kMaxPaySize];
    auto* cur = old ? &(old->data[0]) : &(buf[0]);
    const auto cur_len = record.CopyPayload(cur);
    if (old) {
      old->len = cur_len;
    }
    const auto merged_len = merger(reinterpret_cast<const PayWOPtr*>(cur), cur_len,
                                   static_cast<const WOPtr<T>*>(payload), pay_len,
                                   reinterpret_cast<PayWOPtr*>(&(merged[0])));
    assert(merged_len <= kMaxPaySize);
    record.SetPayload(gc_.get(), &(merged[0]), merged_len);
  }

  /*##########################################################################*
   * Internal structure modification operations
   *##########################################################################*/

  /**
   * @brief Insert a new record into the last node in a given stack.
   *
   * If the node is full, this function swaps it for a new node with more
   * capacity. In this case, the parent node (or the root pointer) is also
   * updated, so the parent node is locked before the target node.
   *
   * @tparam Func A class of functions for creating a record to be inserted.
   * @param stack A stack of traversed nodes.
   * @param key A binary key.
   * @param part_key A partial key to be inserted.
   * @param create A function for creating a payload record or a child node
   * (called only after the required nodes are locked).
   * @retval true if the record is inserted.
   * @retval false if the nodes have been modified (i.e., retry is required).
   */
  template <class Func>
  auto
  InsertRecord(  //
      Stack& stack,
      const uint8_t* key,
      const uint8_t part_key,
      const Func& create)  //
      -> bool
  {
    auto& [node, offset, grd, ver] = stack.back();
    if (node->HasCapacity()) {
      auto x_grd = grd.TryLockX(kInsDelMask);
      if (!x_grd) return false;
      node->InsertRecord(part_key, create());
      VerIncrement<kInsDelMask>(x_grd);
      return true;
    }

    // the node is full, so lock the parent node to swap the node
    Node* parent{};
    size_t p_key_pos{};
    XGuard p_x_grd{};
    if (stack.size() > 1) {
      auto& [p_node, p_offset, p_grd, p_ver] = stack[stack.size() - 2];
      p_x_grd = p_grd.TryLockX(kInsDelMask);
      if (!p_x_grd) return false;
      parent = p_node;
      p_key_pos = p_offset + parent->GetPrefixLength();
    }
    auto x_grd = grd.TryLockX(kInsDelMask);
    if (!x_grd) {
      p_x_grd.ResetVersion();  // the parent node has not been modified
      return false;
    }

    // create an expanded node with a new record before publishing it
    auto* new_node = node->Expand();
    new_node->InsertRecord(part_key, create());

    // apply the changes to the tree
    if (parent) {
      parent->UpdateChild(key[p_key_pos], new_node);
      VerIncrement<kInsDelMask>(p_x_grd);
    } else {
      root_.store(new_node, kRelease);  // the root node has been expanded
    }
    node->SetRemoved();
    VerIncrement<kSMOMask>(x_grd);

    gc_->template AddGarbage<NodePage>(node);
    return true;
  }

  /**
   * @brief Delete a payload in the last node of a given stack.
   *
   * If the node becomes small enough, this function swaps it for a smaller
   * node, or removes it if it becomes empty. Since removing a node deletes a
   * record from its parent, shrinking may propagate to ancestors. Thus, this
   * function first finds the highest node to be modified based on the current
   * record counts, and then locks the nodes from the highest one to the last
   * one (i.e., in a top-down order). Since the locks verify that the nodes
   * have not been modified, the predicted modifications are applied as is.
   *
   * @param stack A stack of traversed nodes.
   * @param key A binary key.
   * @param rec_ref A reference to the payload to be deleted.
   * @param old A buffer for storing a deleted payload (ignored if nullptr).
   * @param in_header A flag for indicating the payload is in a header.
   * @retval true if the payload is deleted.
   * @retval false if the nodes have been modified (i.e., retry is required).
   */
  auto
  DeletePayload(  //
      Stack& stack,
      const uint8_t* key,
      RecordRef rec_ref,
      PayloadBuf* const old,
      const bool in_header = false)  //
      -> bool
  {
    // find the highest node to be modified
    const auto last = stack.size() - 1;
    auto top = last;
    auto del_num = in_header ? 0UL : 1UL;
    auto del_hdr = in_header;
    while (top > 0) {
      auto* node = std::get<0>(stack[top]);
      if (!node->CanShrink(del_num, del_hdr)) break;

      // the parent node is also modified to swap or remove the node
      --top;
      if (node->GetNodeType() != NodeType::kNode4) break;  // the node is only swapped

      // the node will be removed, so its parent loses a record
      del_num = 1;
      del_hdr = false;
    }

    // lock the nodes in a top-down order
    std::vector<XGuard> x_grds{};
    x_grds.reserve(last - top + 1);
    for (auto i = top; i <= last; ++i) {
      if (!x_grds.emplace_back(std::get<2>(stack[i]).TryLockX(kInsDelMask))) {
        // the locked ancestors have not been modified
        for (auto& x_grd : x_grds) {
          x_grd.ResetVersion();
        }
        return false;
      }
    }

    // delete the payload
    auto* node = std::get<0>(stack[last]);
    CopyPayload(rec_ref.Load(), old);
    rec_ref.Retire(gc_.get());
    if (!in_header) {
      node->AddDeletedCount(1);
    }
    VerIncrement<kInsDelMask>(x_grds.back());

    // shrink the nodes in a bottom-up order (note that the SMO versions must be
    // incremented after the insert/delete ones)
    for (auto i = last; node->CanShrink(); --i) {
      auto* new_node = node->Shrink();
      if (i == 0) {
        if (!new_node) break;  // keep a root node even if it is empty

        // the root node has been shrunk
        root_.store(new_node, kRelease);
      } else {
        // swap the node for the new one in the parent node
        assert(i > top);
        auto* parent = std::get<0>(stack[i - 1]);
        const auto p_key = key[std::get<1>(stack[i - 1]) + parent->GetPrefixLength()];
        parent->UpdateChild(p_key, new_node);
        if (!new_node) {
          parent->AddDeletedCount(1);  // the empty node has been removed
        }
        VerIncrement<kInsDelMask>(x_grds[i - 1 - top]);
      }
      node->SetRemoved();
      VerIncrement<kSMOMask>(x_grds[i - top]);
      gc_->template AddGarbage<NodePage>(node);

      if (new_node || i == 0) break;
      node = std::get<0>(stack[i - 1]);  // the parent node may become small
    }
    return true;
  }

  /**
   * @brief Create and insert new nodes for a given key/payload pair.
   *
   * @tparam Func A class of functions for creating a payload record.
   * @param stack A stack of traversed nodes.
   * @param record A record for the given key in the current node (only used
   * if the stack ends with a dummy element).
   * @param key A binary key.
   * @param key_len The length of a key.
   * @param create_pay A function for creating a payload record to be
   * inserted (called only after the required nodes are locked).
   * @retval true if the new nodes are inserted.
   * @retval false if the nodes have been modified (i.e., retry is required).
   */
  template <class Func>
  auto
  InsertNewNodes(  //
      Stack& stack,
      RecordRef record,
      const uint8_t* key,
      const size_t key_len,
      const Func& create_pay)  //
      -> bool
  {
    if (!std::get<0>(stack.back())) {
      // the current node has the same prefix
      // create new nodes and insert them into the current node
      const auto offset = std::get<1>(stack.back());  // the position of a partial key
      stack.pop_back();                               // remove a dummy element
      auto create = [&]() { return Node4::CreateNodes(key, key_len, offset + 1, create_pay()); };
      if (!record) return InsertRecord(stack, key, key[offset], create);

      // there is an existing record, so swap it for new nodes
      auto& [node, node_offset, grd, ver] = stack.back();
      auto x_grd = grd.TryLockX(kInsDelMask);
      if (!x_grd) return false;
      auto* new_node = create();
      if (record.HasPayload()) {
        // the existing key is a prefix of the new key, so move its payload
        // into the header of the new child
        new_node->GetPayloadRef().Move(record.Load());
        record.Move(Record{});
      } else {
        // there is a deleted record, so reuse it
        node->AddDeletedCount(-1);
      }
      record.SetChild(new_node);
      VerIncrement<kInsDelMask>(x_grd);
      return true;
    }

    // the current node does not have the same prefix, so lock the parent node
    // to insert a new inner node between them (note that the root node does
    // not have any prefix)
    assert(stack.size() > 1);
    auto& [parent, p_offset, p_grd, p_ver] = stack[stack.size() - 2];
    auto p_x_grd = p_grd.TryLockX(kInsDelMask);
    if (!p_x_grd) return false;
    auto& [node, node_offset, grd, ver] = stack.back();
    auto x_grd = grd.TryLockX(kInsDelMask);
    if (!x_grd) {
      p_x_grd.ResetVersion();  // the parent node has not been modified
      return false;
    }

    // create a new inner node with a partial-prefix key and a payload record
    auto offset = node_offset;
    const auto match_len = node->GetMatchLengthWithPrefix(key, key_len, offset);
    auto* new_inner = new Node4{key, offset, match_len};
    auto payload = create_pay();
    offset += match_len;
    const auto part_key = key[offset++];
    Node* new_node{};
    if (offset < key_len) {
      new_node = Node4::CreateNodes(key, key_len, offset, payload);
    }

    // copy the original node with a shorter prefix because published nodes
    // must not change their prefixes, and move the header payload because it
    // corresponds to the parent's partial key
    const auto node_key = node->GetPrefixAt(match_len);
    auto* new_child = node->CopyWithShorterPrefix(match_len + 1);
    new_inner->MovePayloadFrom(new_child);
    new_inner->InsertRecord(node_key, new_child);

    // insert new inner/leaf nodes
    if (new_node) {
      new_inner->InsertRecord(part_key, new_node);
    } else if (part_key == node_key) {
      // the key ends at the original node, so embed the payload in its header
      new_child->GetPayloadRef().Move(payload);
    } else {
      new_inner->InsertRecord(part_key, payload);
    }

    // update a child pointer in the parent node and remove the original node
    parent->UpdateChild(key[p_offset + parent->GetPrefixLength()], new_inner);
    VerIncrement<kInsDelMask>(p_x_grd);
    node->SetRemoved();
    VerIncrement<kSMOMask>(x_grd);
    gc_->template AddGarbage<NodePage>(node);
    return true;
  }

  /*##########################################################################*
   * Internal utilities for bulkload
   *##########################################################################*/

  /**
   * @brief Copy the binary representations of the keys in given entries.
   *
   * @tparam Entry A container of a key/payload pair.
   * @param entries All entries for bulkload.
   * @return The binary keys of the entries.
   * @throws std::invalid_argument if the entries have invalid key/payload
   * lengths or are not sorted without duplicates.
   */
  template <class Entry>
  static auto
  CopyBinaryKeys(                         //
      const std::vector<Entry>& entries)  //
      -> BinaryKeys
  {
    BinaryKeys keys{entries.size()};
    for (size_t i = 0; i < entries.size(); ++i) {
      const auto& [key, payload, key_len, pay_len] = ParseEntry(entries[i]);
      VerifyKeyLength(key_len);
      VerifyPayloadLength(pay_len);
      keys.Append(ConvertToBinaryData(key), key_len);
      if (i > 0 && !keys.IsLess(i - 1, i)) [[unlikely]] {
        throw std::invalid_argument{"Bulkload entries must be sorted without duplicates."};
      }
    }
    return keys;
  }

  /**
   * @brief Construct a subtree for given sorted entries.
   *
   * @tparam Entry A container of a key/payload pair.
   * @param entries All entries for bulkload.
   * @param keys The binary keys of the entries.
   * @param begin The begin position of target entries.
   * @param end The end position of target entries.
   * @param depth The length of the key bytes shared by the target entries.
   * @return The root node of the constructed subtree.
   */
  template <class Entry>
  auto
  BuildNode(  //
      const std::vector<Entry>& entries,
      BinaryKeys& keys,
      size_t begin,
      const size_t end,
      const size_t depth) const  //
      -> Node*
  {
    // a key that ends at the parent's partial key is embedded in the header
    const auto has_header = keys.GetLength(begin) == depth;
    const auto hdr_pos = begin;
    if (has_header) {
      ++begin;
    }

    // compute the prefix shared by the remaining keys (since the keys are
    // sorted, the first one is the shortest if it is a prefix of the others)
    const auto* first = keys.Get(begin);
    const auto* last = keys.Get(end - 1);
    const auto max_len = std::min(keys.GetLength(begin) - depth - 1,  // keep a partial key
                                  keys.GetLength(end - 1) - depth);
    size_t len = 0;
    while (len < max_len && first[depth + len] == last[depth + len]) {
      ++len;
    }

    Node* node{};
    if (len > kMaxPrefixLen) {
      // the prefix is too long, so create a chain of nodes (note that the keys
      // must be read before building a subtree because it consumes them)
      const auto pos = depth + kMaxPrefixLen;
      const auto part_key = first[pos];
      auto* top = new Node4{first, depth, kMaxPrefixLen};
      Node* child{};
      try {
        child = BuildNode(entries, keys, begin, end, pos + 1);
      } catch (...) {
        Node::Delete(top);
        throw;
      }
      top->InsertRecord(part_key, child);
      node = top;
    } else {
      node = BuildRecords(entries, keys, begin, end, depth, len);
    }

    if (has_header) {
      try {
        node->GetPayloadRef().Move(MakePayloadRecord(entries, keys, hdr_pos));
      } catch (...) {
        DeleteTree(node);
        throw;
      }
    }
    return node;
  }

  /**
   * @brief Construct a node and the subtrees of its records.
   *
   * @tparam Entry A container of a key/payload pair.
   * @param entries All entries for bulkload.
   * @param keys The binary keys of the entries.
   * @param begin The begin position of target entries.
   * @param end The end position of target entries.
   * @param depth The begin position of the prefix of a node.
   * @param pfx_len The length of the prefix.
   * @param thread_num The number of threads for constructing subtrees.
   * @return The constructed node.
   */
  template <class Entry>
  auto
  BuildRecords(  //
      const std::vector<Entry>& entries,
      BinaryKeys& keys,
      const size_t begin,
      const size_t end,
      const size_t depth,
      const size_t pfx_len,
      const size_t thread_num = 1) const  //
      -> Node*
  {
    // group the entries by their partial keys
    const auto pos = depth + pfx_len;
    std::vector<std::tuple<uint8_t, size_t, size_t>> groups{};
    for (size_t i = begin; i < end; ++i) {
      const auto part_key = keys.Get(i)[pos];
      if (i == begin || part_key != std::get<0>(groups.back())) {
        groups.emplace_back(part_key, i, i + 1);
      } else {
        std::get<2>(groups.back()) = i + 1;
      }
    }

    // create a node before building subtrees because they consume keys
    std::vector<Node*> children(groups.size(), nullptr);
    std::vector<Record> records(groups.size());
    auto* node = CreateNode(groups.size(), keys.Get(begin), depth, pfx_len);

    // construct records (in parallel if required)
    try {
      BuildChildren(entries, keys, groups, pos, thread_num, children, records);
    } catch (...) {
      // release the subtrees and payloads constructed so far
      for (auto* child : children) {
        if (child) {
          DeleteTree(child);
        }
      }
      for (auto&& record : records) {
        record.ReleasePayload();
      }
      Node::Delete(node);
      throw;
    }

    // insert the records into the node
    for (size_t i = 0; i < groups.size(); ++i) {
      const auto part_key = std::get<0>(groups[i]);
      if (children[i]) {
        node->InsertRecord(part_key, children[i]);
      } else {
        node->InsertRecord(part_key, records[i]);
      }
    }
    return node;
  }

  /**
   * @brief Construct the child nodes and payload records of a node.
   *
   * If `thread_num` is greater than one, this function constructs them with
   * multiple threads. If any thread throws an exception, this function
   * rethrows it after all the threads finish. Note that the records
   * constructed so far remain in the given vectors so that a caller can
   * release them.
   *
   * @tparam Entry A container of a key/payload pair.
   * @param entries All entries for bulkload.
   * @param keys The binary keys of the entries.
   * @param groups Entry groups (i.e., partial keys and their begin/end
   * positions).
   * @param pos The position of the partial keys in the binary keys.
   * @param thread_num The number of threads for constructing subtrees.
   * @param children The output vector of child nodes.
   * @param records The output vector of payload records.
   */
  template <class Entry>
  void
  BuildChildren(  //
      const std::vector<Entry>& entries,
      BinaryKeys& keys,
      const std::vector<std::tuple<uint8_t, size_t, size_t>>& groups,
      const size_t pos,
      const size_t thread_num,
      std::vector<Node*>& children,
      std::vector<Record>& records) const
  {
    auto build = [&](const size_t id, const size_t step) {
      for (size_t i = id; i < groups.size(); i += step) {
        const auto [part_key, g_begin, g_end] = groups[i];
        if (g_end - g_begin == 1 && keys.GetLength(g_begin) == pos + 1) {
          records[i] = MakePayloadRecord(entries, keys, g_begin);
        } else {
          children[i] = BuildNode(entries, keys, g_begin, g_end, pos + 1);
        }
      }
    };
    if (thread_num <= 1 || groups.size() <= 1) {
      build(0, 1);
      return;
    }

    // construct subtrees with worker threads
    const auto worker_num = std::min(thread_num, groups.size());
    std::vector<std::exception_ptr> errors(worker_num);
    std::vector<std::thread> workers{};
    std::exception_ptr error{};
    try {
      workers.reserve(worker_num);
      for (size_t id = 0; id < worker_num; ++id) {
        workers.emplace_back([&, id] {
          try {
            build(id, worker_num);
          } catch (...) {
            errors[id] = std::current_exception();
          }
        });
      }
    } catch (...) {
      error = std::current_exception();  // failed to create a thread
    }

    for (auto&& worker : workers) {
      worker.join();
    }
    for (auto&& e : errors) {
      if (!error && e) {
        error = e;
      }
    }
    if (error) {
      std::rethrow_exception(error);
    }
  }

  /**
   * @brief Create an empty node that can retain a given number of records.
   *
   * @param rec_num The number of records to be inserted.
   * @param key A key that includes a prefix.
   * @param offset An offset to the prefix.
   * @param pfx_len The length of the prefix.
   * @return The created node.
   */
  static auto
  CreateNode(  //
      const size_t rec_num,
      const uint8_t* key,
      const size_t offset,
      const size_t pfx_len)  //
      -> Node*
  {
    if (rec_num <= k4) return new Node4{key, offset, pfx_len};
    if (rec_num <= k16) return new Node16{key, offset, pfx_len};
    if (rec_num <= k48) return new Node48{key, offset, pfx_len};
    return new Node256{key, offset, pfx_len};
  }

  /**
   * @brief Create a payload record from a given entry and consume its key.
   *
   * @tparam Entry A container of a key/payload pair.
   * @param entries All entries for bulkload.
   * @param keys The binary keys of the entries.
   * @param pos The position of a target entry.
   * @return A record that owns the payload of the entry.
   */
  template <class Entry>
  auto
  MakePayloadRecord(  //
      const std::vector<Entry>& entries,
      BinaryKeys& keys,
      const size_t pos) const  //
      -> Record
  {
    keys.Release(pos);
    const auto& [key, payload, key_len, pay_len] = ParseEntry(entries[pos]);
    return Record::FromPayload(gc_.get(), GetSrcAddr(payload), pay_len);
  }

  /*##########################################################################*
   * Internal verifiers
   *##########################################################################*/

  /**
   * @brief Verify a shared garbage collector.
   *
   * @param gc A garbage collector shared with other indexes.
   * @return The verified garbage collector.
   * @throws std::invalid_argument if the garbage collector is `nullptr`.
   */
  [[nodiscard]]
  static auto
  VerifyGC(                    //
      std::shared_ptr<GC> gc)  //
      -> std::shared_ptr<GC>
  {
    if (!gc) [[unlikely]] {
      throw std::invalid_argument{"The garbage collector must not be nullptr."};
    }
    return gc;
  }

  /**
   * @brief Check whether this index is empty.
   *
   * @throws std::logic_error if this index has any records.
   */
  void
  VerifyEmptiness() const
  {
    if (root_.load(kAcquire)->GetLiveRecordCount() > 0) [[unlikely]] {
      throw std::logic_error{"Bulkloading requires an empty index."};
    }
  }

  /**
   * @brief Check whether a given key length is valid.
   *
   * Variable-length keys must have from one to `kMaxVarKeySize` bytes, and
   * fixed-length keys must have just `sizeof(Key)` bytes.
   *
   * @param key_len The length of a target key.
   * @throws std::invalid_argument if the key length is invalid.
   */
  static void
  VerifyKeyLength(  //
      const size_t key_len)
  {
    if constexpr (kIsVarKey) {
      if (key_len == 0 || key_len > kMaxVarKeySize) [[unlikely]] {
        throw std::invalid_argument{"The key length must be in [1, kMaxVarKeySize]."};
      }
    } else {
      if (key_len != sizeof(Key)) [[unlikely]] {
        throw std::invalid_argument{"The key length must be equal to sizeof(Key)."};
      }
    }
  }

  /**
   * @brief Check whether a given payload length is valid.
   *
   * Variable-length payloads must have at most `kMaxVarPaySize` bytes, and
   * fixed-length payloads must have just `sizeof(T)` bytes.
   *
   * @tparam T A payload class (`Payload` or `Delta`).
   * @param pay_len The length of a target payload.
   * @throws std::invalid_argument if the payload length is invalid.
   */
  template <class T = Payload>
  static void
  VerifyPayloadLength(  //
      const size_t pay_len)
  {
    if constexpr (IsVarLenData<T>()) {
      if (pay_len > kMaxVarPaySize) [[unlikely]] {
        throw std::invalid_argument{"The payload length must be in [0, kMaxVarPaySize]."};
      }
    } else {
      if (pay_len != sizeof(T)) [[unlikely]] {
        throw std::invalid_argument{"The payload length must be equal to sizeof(Payload)."};
      }
    }
  }

  /**
   * @brief Check whether given scan keys have valid lengths.
   *
   * @param begin_key A begin key of a range scan (if it exists).
   * @param end_key An end key of a range scan (if it exists).
   * @throws std::invalid_argument if the length of a given key is invalid.
   */
  static void
  VerifyScanKeys(  //
      const ScanKey& begin_key,
      const ScanKey& end_key)
  {
    if (begin_key) {
      VerifyKeyLength(std::get<1>(*begin_key));
    }
    if (end_key) {
      VerifyKeyLength(std::get<1>(*end_key));
    }
  }

  /*##########################################################################*
   * Static assertions
   *##########################################################################*/

  static_assert(  //
      IsTriviallyCopyable<Key>(),
      "A key type must be trivially copyable (i.e., copyable with std::memcpy).");

  static_assert(  //
      IsTriviallyCopyable<Payload>(),
      "A payload type must be trivially copyable (i.e., copyable with std::memcpy).");

  static_assert(  //
      IsTriviallyCopyable<Delta>(),
      "A delta type must be trivially copyable (i.e., copyable with std::memcpy).");

  static_assert(  //
      kMaxKeySize < (1UL << kLevelBitNum),
      "The maximum key length must be less than the capacity of node levels.");

  static_assert(  //
      GC::template HasTarget<NodePage>(),
      "A garbage collector must have `NodePage` for nodes.");

  static_assert(  //
      IsInlinable<Payload>() || IsVarLenData<Payload>() || GC::template HasTarget<BlockPage>(),
      "A garbage collector must have `Block<Payload>` for fixed-length payloads.");

  /*##########################################################################*
   * Internal member variables
   *##########################################################################*/

  /// @brief A garbage collector for releasing nodes and payloads.
  std::shared_ptr<GC> gc_{};

  /// @brief The root node of this tree.
  std::atomic<Node*> root_{new Node4{}};
};

/**
 * @brief ARTs with APIs returning `std::optional`.
 *
 * @tparam Key A class of stored keys.
 * @tparam Payload A class of stored payloads.
 * @tparam GC A garbage collector for releasing nodes and payloads (it must
 * have `component::NodePage` and, for fixed-length payloads that are not
 * inlined, `component::Block<Payload>`).
 * @tparam Lock A class for locking each node.
 * @tparam Delta A class for representing delta updates.
 * @note This class is defined by inheritance instead of an alias template so
 * that it can receive pack expansions as its template arguments.
 */
template <class Key,
          class Payload,
          class GC = std::conditional_t<
              IsInlinable<Payload>() || IsVarLenData<Payload>(),
              ::dbgroup::memory::EpochBasedGC<component::NodePage>,
              ::dbgroup::memory::EpochBasedGC<component::NodePage, component::Block<Payload>>>,
          ::dbgroup::lock::OptimisticallyLockable Lock = ::dbgroup::lock::OMCSLock,
          class Delta = Payload>
class ArtFixLen : public FixLenWrapper<Art<Key, Payload, GC, Lock, Delta>>
{
  /*##########################################################################*
   * Type aliases
   *##########################################################################*/

  using Index = Art<Key, Payload, GC, Lock, Delta>;
  using Wrapper = FixLenWrapper<Index>;

 public:
  /*##########################################################################*
   * Public type declarations
   *##########################################################################*/

  /// @brief A class for constructing ARTs with given parameters.
  using Builder = typename Index::template BuilderFor<ArtFixLen>;

  /*##########################################################################*
   * Public constructors and assignment operators
   *##########################################################################*/

  using Wrapper::Wrapper;
};

}  // namespace dbgroup::index::art

#endif  // ART_DBGROUP_INDEX_ART_ART_HPP_
