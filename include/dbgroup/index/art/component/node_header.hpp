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

#ifndef ART_DBGROUP_INDEX_ART_COMPONENT_NODE_HEADER_HPP_
#define ART_DBGROUP_INDEX_ART_COMPONENT_NODE_HEADER_HPP_

// C++ standard libraries
#include <atomic>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>  // IWYU pragma: keep (placement new)
#include <type_traits>

// our libraries
#include <dbgroup/constants.hpp>
#include <dbgroup/index/utility.hpp>
#include <dbgroup/memory/utility.hpp>

// local sources
#include "dbgroup/index/art/component/common.hpp"
#include "dbgroup/index/art/utility.hpp"

namespace dbgroup::index::art::component
{

/**
 * @brief A class for representing the common header of ART nodes.
 *
 * @tparam Payload A payload class to be retained.
 * @tparam Lock A class for locking each node.
 * @note All the node types (i.e., Node4/16/48/256) inherit this class, and
 * traversal code accesses each node through this class. The actual node type
 * is identified by `GetNodeType()`.
 */
template <class Payload, class Lock>
class NodeHeader
{
 public:
  /*##########################################################################*
   * Public type declarations
   *##########################################################################*/

  /**
   * @brief A class for representing a word that contains a node pointer or a
   * payload.
   *
   * If a payload class is inlinable (see `IsInlinable`), this class embeds a
   * payload into its word. Otherwise, this class allocates a memory block for a
   * payload and retains its address. A block for a variable-length payload
   * begins with the length of the payload.
   *
   * @note The MSB of a word indicates that the word contains a payload (i.e.,
   * an inlined payload or the address of a payload block). Thus, inlined
   * payloads must not use the MSB (see `IsInlinable`), and node pointers never
   * set it.
   */
  class Container;

  /**
   * @brief A class for representing a copy of a record (i.e., a word).
   */
  class Record;

  /**
   * @brief A class for referring to a record (i.e., a word) in a node.
   */
  class RecordRef;

  /*##########################################################################*
   * Public constructors and assignment operators
   *##########################################################################*/

  /**
   * @brief Create a header without initialization.
   *
   * Note that this constructor is trivial to make nodes implicit-lifetime
   * types (i.e., nodes can be copied into snapshots with `std::memcpy`). A
   * value-initialized header (e.g., `Node4{}`) represents an empty Node4.
   */
  NodeHeader() = default;

  /**
   * @brief Create an expanded node header.
   *
   * @param type The expanded node type.
   * @param orig_node A node pointer before expansion.
   */
  constexpr NodeHeader(  //
      const NodeType type,
      const NodeHeader* orig_node) noexcept
      : lock_{}
      , prefix_{orig_node->prefix_}
      , payload_{orig_node->payload_}
      , node_type_{type}
      , level_{orig_node->level_}
      , status_{}
      , keys_{}
  {
  }

  /**
   * @brief Create a node header with a given prefix.
   *
   * @param type The type of a node.
   * @param key An original key.
   * @param offset An offset to a prefix.
   * @param match_len The length of a prefix.
   */
  NodeHeader(  //
      const NodeType type,
      const uint8_t* key,
      const size_t offset,
      const size_t match_len) noexcept
      : lock_{}
      , prefix_{}
      , payload_{}
      , node_type_{type}
      , level_{static_cast<uint16_t>(offset + match_len)}
      , status_{}
      , keys_{}
  {
    // set a key prefix
    prefix_.length = match_len;
    std::memcpy(prefix_.key, &(key[offset]), match_len);
  }

  NodeHeader(const NodeHeader&) = delete;
  NodeHeader(NodeHeader&&) = delete;

  auto operator=(const NodeHeader&) -> NodeHeader& = delete;
  auto operator=(NodeHeader&&) -> NodeHeader& = delete;

  /*##########################################################################*
   * Public getters
   *##########################################################################*/

  /**
   * @retval true if this node has an unused slot for a new key.
   * @retval false otherwise.
   * @note Since readers may access the slots of deleted records concurrently,
   * Node4/16/48 reuse them only for the same keys. Thus, this function
   * compares the number of records including deleted ones with the capacity.
   * Node256 has a slot for each key, and its number of records does not
   * include deleted ones (see `AddDeletedCount`).
   */
  [[nodiscard]]
  auto
  HasFreeSlot() const noexcept  //
      -> bool
  {
    const auto rec_num = GetRecordCount();
    switch (GetNodeType()) {
      case kNode4:
        return rec_num < k4;
      case kNode16:
        return rec_num < k16;
      case kNode48:
        return rec_num < k48;
      case kNode256:
      default:
        return rec_num < k256;
    }
  }

  /**
   * @retval true if this node can retain a new record (i.e., a copy of this
   * node without deleted records has an unused slot).
   * @retval false otherwise.
   */
  [[nodiscard]]
  auto
  HasCapacity() const noexcept  //
      -> bool
  {
    const auto rec_num = GetLiveRecordCount();
    switch (GetNodeType()) {
      case kNode4:
        return rec_num < k4;
      case kNode16:
        return rec_num < k16;
      case kNode48:
        return rec_num < k48;
      case kNode256:
      default:
        return rec_num < k256;
    }
  }

  /**
   * @param del_num The number of records to be deleted.
   * @param del_hdr A flag for indicating the payload in a header will be
   * deleted.
   * @retval true if this node can shrink to a smaller one (after the given
   * deletion).
   * @retval false otherwise.
   * @note Node4 can shrink (i.e., be removed) only if it has neither records
   * nor a payload in its header. The other nodes shrink only if the number of
   * live records is reduced to `kShrink16`, `kShrink48`, or `kShrink256`,
   * which is less than the capacity of the smaller nodes.
   */
  [[nodiscard]]
  auto
  CanShrink(  //
      const size_t del_num = 0,
      const bool del_hdr = false) const noexcept  //
      -> bool
  {
    const auto rec_num = GetLiveRecordCount() - del_num;
    switch (GetNodeType()) {
      case kNode4:
        return rec_num == 0 && (del_hdr || !payload_.Load().HasPayload());
      case kNode16:
        return rec_num <= kShrink16;
      case kNode48:
        return rec_num <= kShrink48;
      case kNode256:
      default:
        return rec_num <= kShrink256;
    }
  }

  /**
   * @param del_num The number of records to be deleted.
   * @param del_hdr A flag for indicating the payload in a header will be
   * deleted.
   * @retval true if this node may be merged with its only child (after the
   * given deletion).
   * @retval false otherwise.
   * @note Only Node4 that will have exactly one record and no payload in its
   * header can be merged. Callers must also check that the record is a child
   * node without a header payload and that the merged prefix fits into
   * `kMaxPrefixLen` bytes.
   */
  [[nodiscard]]
  auto
  CanMerge(  //
      const size_t del_num = 0,
      const bool del_hdr = false) const noexcept  //
      -> bool
  {
    return GetNodeType() == kNode4 && GetLiveRecordCount() - del_num == 1
           && (del_hdr || !payload_.Load().HasPayload());
  }

  /**
   * @return A node type (kNode4/16/48/256).
   */
  [[nodiscard]]
  constexpr auto
  GetNodeType() const noexcept  //
      -> NodeType
  {
    return static_cast<NodeType>(node_type_);
  }

  /**
   * @return The number of records in this node (includes deleted ones).
   */
  [[nodiscard]]
  auto
  GetRecordCount() const noexcept  //
      -> size_t
  {
    return StatusRef().load(kAcquire).record_count;
  }

  /**
   * @retval true if this node has been removed from a tree.
   * @retval false otherwise.
   */
  [[nodiscard]]
  auto
  IsRemoved() const noexcept  //
      -> bool
  {
    return StatusRef().load(kAcquire).is_removed != 0;
  }

  /**
   * @return The number of live records in this node.
   */
  [[nodiscard]]
  auto
  GetLiveRecordCount() const noexcept  //
      -> size_t
  {
    const auto status = StatusRef().load(kAcquire);  // read both the numbers at once
    return status.record_count - status.deleted_count;
  }

  /**
   * @return The level of this node (i.e., the end position of its prefix).
   */
  [[nodiscard]]
  constexpr auto
  GetLevel() const noexcept  //
      -> size_t
  {
    return level_;
  }

  /**
   * @return The length of a prefix-key.
   */
  [[nodiscard]]
  constexpr auto
  GetPrefixLength() const noexcept  //
      -> size_t
  {
    return prefix_.length;
  }

  /**
   * @param pos The position to be extracted.
   * @return A partial prefix-key.
   */
  [[nodiscard]]
  constexpr auto
  GetPrefixAt(                          //
      const size_t pos) const noexcept  //
      -> uint8_t
  {
    return prefix_.key[pos];
  }

  /**
   * @return A copy of the embedded record in a header.
   */
  [[nodiscard]]
  constexpr auto
  GetRecord() const noexcept  //
      -> Record
  {
    return Record{payload_};
  }

  /**
   * @return A reference to the embedded record in a header.
   */
  [[nodiscard]]
  constexpr auto
  GetPayloadRef() noexcept  //
      -> RecordRef
  {
    return RecordRef{&payload_};
  }

  /**
   * @brief Get the current version of this node for optimistic traversals.
   *
   * @return A guard instance for verifying the version or locking this node.
   */
  [[nodiscard]]
  auto
  GetGuard() noexcept  //
      -> typename Lock::OptGuard
  {
    return lock_.GetVersion();
  }

  /*##########################################################################*
   * Public setters
   *##########################################################################*/

  /**
   * @brief Mark this node as removed from a tree.
   *
   */
  void
  SetRemoved() noexcept
  {
    UpdateStatus([](Status& status) { status.is_removed = 1; });
  }

  /**
   * @brief Update the number of deleted records in this node.
   *
   * Node256 accesses its records directly by partial keys and does not leave
   * deleted records. Thus, for Node256, this function decreases the number of
   * records instead, so that the empty slots can accept new records.
   *
   * @param diff The difference of the number of deleted records.
   */
  void
  AddDeletedCount(  //
      const int64_t diff) noexcept
  {
    UpdateStatus([&](Status& status) {
      if (GetNodeType() == kNode256) {
        status.record_count -= diff;
      } else {
        status.deleted_count += diff;
      }
    });
  }

  /**
   * @brief Remove the leading bytes of the prefix-key.
   *
   * @param reduce_len The length of the prefix to be removed from the front.
   * @note Published nodes must not change their prefixes, so use this function
   * only for unpublished nodes (e.g., copies created by `Copy`).
   */
  void
  ReducePrefix(  //
      const size_t reduce_len) noexcept
  {
    prefix_.length -= reduce_len;
    std::memmove(&(prefix_.key[0]), &(prefix_.key[reduce_len]), prefix_.length);
  }

  /**
   * @brief Extend the prefix-key with that of a parent node.
   *
   * The new prefix consists of the parent's prefix, the partial key of this
   * node in the parent, and the original prefix.
   *
   * @param parent A parent node.
   * @param part_key The partial key of this node in the parent.
   * @note Published nodes must not change their prefixes, so use this function
   * only for unpublished nodes (e.g., copies created by `Copy`).
   */
  void
  ExtendPrefix(  //
      const NodeHeader* parent,
      const uint8_t part_key) noexcept
  {
    const auto p_len = parent->prefix_.length;
    assert(p_len + 1 + prefix_.length <= kMaxPrefixLen);

    std::memmove(&(prefix_.key[p_len + 1]), &(prefix_.key[0]), prefix_.length);
    std::memcpy(&(prefix_.key[0]), &(parent->prefix_.key[0]), p_len);
    prefix_.key[p_len] = part_key;
    prefix_.length += p_len + 1;
  }

  /**
   * @brief Move the payload in the header of a given node into this header.
   *
   * Note that the payload is not copied, and the given header becomes empty.
   *
   * @param node A node whose header payload is moved.
   */
  constexpr void
  MovePayloadFrom(  //
      NodeHeader* node) noexcept
  {
    payload_ = node->payload_;
    node->payload_.Clear();
  }

  /*##########################################################################*
   * Public utilities
   *##########################################################################*/

  /**
   * @param key A key to be compared.
   * @param key_len The length of the given key.
   * @retval A negative value if the compressed key is smaller than the given
   * key.
   * @retval A positive value if the compressed key is larger than the given
   * key.
   * @retval zero otherwise.
   */
  [[nodiscard]]
  constexpr auto
  PrefixCmp(  //
      const uint8_t* key,
      const size_t key_len) const noexcept  //
      -> int
  {
    if (prefix_.length == 0) return 0;

    const auto offset = level_ - prefix_.length;
    const auto sfx_len = key_len - offset;
    const auto comp_len = (prefix_.length < sfx_len) ? prefix_.length : sfx_len;
    return std::memcmp(prefix_.key, &(key[offset]), comp_len);
  }

  /**
   * @brief Check a given key and the embedded key have the same prefix.
   *
   * Note that a given offset is incremented if the keys have the same prefix.
   * The given key must have at least one byte after the prefix because a key
   * that ends at the prefix does not belong to this node (the header payload
   * corresponds to the partial key in a parent node).
   *
   * @param key An original key.
   * @param key_len The length of the key.
   * @param offset An offset to the start position.
   * @retval true if the keys have the same prefix and the given key continues.
   * @retval false otherwise.
   */
  auto
  HasSamePrefixWith(  //
      const uint8_t* key,
      const size_t key_len,
      int64_t& offset) const noexcept  //
      -> bool
  {
    if (key_len - offset > prefix_.length
        && std::memcmp(&(key[offset]), prefix_.key, prefix_.length) == 0) {
      // the prefix of a given key matches a compressed key
      offset += prefix_.length;
      return true;
    }
    return false;
  }

  /**
   * @param key An original key.
   * @param key_len The length of the key.
   * @param offset An offset to the start position.
   * @return The matching length of a given key and the embedded key.
   */
  constexpr auto
  GetMatchLengthWithPrefix(  //
      const uint8_t* key,
      const size_t key_len,
      size_t offset) const noexcept  //
      -> size_t
  {
    const auto sfx_key_len = key_len - offset - 1;
    const auto check_len = (sfx_key_len < prefix_.length) ? sfx_key_len : prefix_.length;

    size_t match_len = 0;
    while (match_len < check_len && key[offset] == prefix_.key[match_len]) {
      ++match_len;
      ++offset;
    }

    return match_len;
  }

  /**
   * @brief Copy the compressed key of this node to a given key.
   *
   * @param key A target key region.
   * @param offset An offset value for indicating the begin position.
   */
  void
  CopyPrefixTo(  //
      uint8_t* key,
      int64_t& offset) noexcept
  {
    std::memcpy(&(key[offset]), prefix_.key, prefix_.length);
    offset += prefix_.length;
  }

  /*##########################################################################*
   * Public utilities dispatched to each node type
   *##########################################################################*/

  // Note that the following functions are defined in "node.hpp" because they
  // depend on all the node types.

  /**
   * @brief Call a given function with this node cast to its actual type.
   *
   * @tparam Func A class of functions that receive a pointer to each node type.
   * @param func A function to be called.
   * @return The return value of the given function.
   */
  template <class Func>
  auto Visit(            //
      const Func& func)  //
      -> decltype(auto);

  /**
   * @brief Search records by using a given key.
   *
   * @param part_key A search key.
   * @retval A reference to a record if this node includes the given key.
   * @retval A null reference otherwise.
   */
  auto SearchRecord(              //
      uint8_t part_key) noexcept  //
      -> RecordRef;

  /**
   * @brief Insert a given key and payload pair into this node.
   *
   * Note that this function does not check key's uniqueness.
   *
   * @tparam T A target class (NodeHeader * or Record).
   * @param key A partial key to be inserted.
   * @param payload A child node or a payload record to be inserted.
   */
  template <class T>
  void InsertRecord(  //
      uint8_t key,
      const T& payload) noexcept;

  /**
   * @brief Update a child node with a given key.
   *
   * @param key A partial key to be updated.
   * @param child A new child node.
   */
  void UpdateChild(  //
      uint8_t key,
      NodeHeader* child) noexcept;

  /**
   * @brief Mark the record with a given key as deleted.
   *
   * @param key The partial key of a deleted record.
   * @note The record must have been cleared (i.e., its payload has been retired
   * or its child node has been removed) before calling this function.
   */
  void DeleteRecord(  //
      uint8_t key) noexcept;

  /**
   * @brief Expand this node to a larger capacity.
   *
   * @return An expanded node.
   */
  auto Expand()  //
      -> NodeHeader*;

  /**
   * @brief Create a copy of this node.
   *
   * Since a published node never changes its prefix (i.e., the snapshots of
   * its parent remain consistent with it), modifying a prefix (e.g., splitting
   * or merging nodes) requires a copy of the node. The copy has the same type,
   * prefix, live records, and header payload, but it does not have deleted
   * records, so this function also compacts a node whose slots have been used
   * up.
   *
   * @return A copied node.
   */
  auto Copy()  //
      -> NodeHeader*;

  /**
   * @brief Shrink this node to a smaller capacity.
   *
   * @retval A shrunk node.
   * @retval nullptr if this node is Node4.
   */
  auto Shrink()  //
      -> NodeHeader*;

  /**
   * @brief Release a given node as its actual type.
   *
   * @param node A node to be released.
   */
  static void Delete(  //
      NodeHeader* node) noexcept;

  /*##########################################################################*
   * Public type definitions
   *##########################################################################*/

  class Container
  {
   public:
    /*########################################################################*
     * Public getters
     *########################################################################*/

    /**
     * @return A copy of this word read atomically (acquire).
     * @note Use this function to read the words in published nodes without
     * locks.
     */
    [[nodiscard]]
    auto
    Load() const noexcept  //
        -> Container
    {
      Container copy{};
      copy.word_ = Word().load(kAcquire);
      return copy;
    }

    /**
     * @retval true if this word is zero (i.e., an empty record or a null
     * child).
     * @retval false otherwise.
     */
    [[nodiscard]]
    constexpr auto
    IsNull() const noexcept  //
        -> bool
    {
      return word_ == 0;
    }

    /**
     * @retval true if this word contains a node pointer.
     * @retval false otherwise.
     */
    [[nodiscard]]
    constexpr auto
    HasChild() const noexcept  //
        -> bool
    {
      return word_ != 0 && (word_ & kPayloadFlag) == 0;
    }

    /**
     * @retval true if this word contains a payload.
     * @retval false otherwise.
     */
    [[nodiscard]]
    constexpr auto
    HasPayload() const noexcept  //
        -> bool
    {
      return (word_ & kPayloadFlag) != 0;
    }

    /**
     * @return The node pointer in this word.
     */
    [[nodiscard]]
    auto
    GetChild() const noexcept  //
        -> NodeHeader*
    {
      return reinterpret_cast<NodeHeader*>(word_);
    }

    /**
     * @return The length of the payload represented by this word.
     */
    [[nodiscard]]
    auto
    GetPayloadLength() const noexcept  //
        -> size_t
    {
      if constexpr (kIsVarLen) {
        uint64_t len{};
        std::memcpy(&len, GetBlock(), kBlockHeaderLen);
        return len;
      } else {
        return sizeof(Payload);
      }
    }

    /**
     * @return The size of the block allocated for the payload represented by
     * this word (zero for inlined payloads).
     */
    [[nodiscard]]
    auto
    GetBlockSize() const noexcept  //
        -> size_t
    {
      if constexpr (kIsInline) {
        return 0;
      } else {
        return kBlockHeaderLen + GetPayloadLength();
      }
    }

    /**
     * @brief Copy the payload represented by this word into a given buffer.
     *
     * @param out A destination address.
     * @return The length of the copied payload.
     */
    auto
    CopyPayload(                   //
        void* out) const noexcept  //
        -> size_t
    {
      if constexpr (kIsInline) {
        const auto val = word_ & ~kPayloadFlag;
        std::memcpy(out, &val, sizeof(Payload));
        return sizeof(Payload);
      } else {
        const auto len = GetPayloadLength();
        if (len > 0) {
          std::memcpy(out, GetBlock() + kBlockHeaderLen, len);
        }
        return len;
      }
    }

    /*########################################################################*
     * Public setters
     *########################################################################*/

    /**
     * @brief Copy a given word into this word atomically.
     *
     * @param word A word to be stored.
     */
    void
    Store(  //
        const Container& word) noexcept
    {
      Word().store(word.word_, kRelease);
    }

    /**
     * @brief Store a given node pointer into this word.
     *
     * @param child A node pointer to be stored (nullptr clears this word).
     */
    void
    SetChild(  //
        const NodeHeader* child) noexcept
    {
      const auto word = reinterpret_cast<uint64_t>(child);
      assert((word & kPayloadFlag) == 0);
      Word().store(word, kRelease);
    }

    /**
     * @brief Store a new payload into this word.
     *
     * If payloads cannot be inlined, this function allocates a memory block
     * (fixed-length payloads reuse released blocks if possible).
     *
     * @tparam GC A garbage collector class.
     * @param gc A garbage collector.
     * @param payload The address of a payload to be stored.
     * @param pay_len The length of the payload.
     */
    template <class GC>
    void
    InitPayload(  //
        GC* gc,
        const void* payload,
        const size_t pay_len)
    {
      uint64_t word = 0;
      if constexpr (kIsInline) {
        std::memcpy(&word, payload, sizeof(Payload));
      } else {
        auto* block = AllocBlock(gc, kBlockHeaderLen + pay_len);
        if constexpr (kIsVarLen) {
          const uint64_t len = pay_len;
          std::memcpy(block, &len, kBlockHeaderLen);
        }
        if (pay_len > 0) {
          std::memcpy(block + kBlockHeaderLen, payload, pay_len);
        }
        word = reinterpret_cast<uint64_t>(block);
      }
      assert((word & kPayloadFlag) == 0);  // inlined payloads must not use the MSB
      Word().store(word | kPayloadFlag, kRelease);
    }

    /**
     * @brief Overwrite the payload in this word.
     *
     * Non-inlined payloads are stored into newly allocated blocks, and the old
     * blocks are passed to GC (i.e., blocks are immutable once published, so
     * readers can copy payloads without verifying node versions).
     *
     * @tparam GC A garbage collector class.
     * @param gc A garbage collector.
     * @param payload The address of a payload to be stored.
     * @param pay_len The length of the payload.
     */
    template <class GC>
    void
    UpdatePayload(  //
        GC* gc,
        const void* payload,
        const size_t pay_len)
    {
      if constexpr (kIsInline) {
        InitPayload(gc, payload, pay_len);
      } else {
        auto old = *this;
        InitPayload(gc, payload, pay_len);
        old.Retire(gc);
      }
    }

    /**
     * @brief Pass the payload block in this word to GC and clear the word.
     *
     * @tparam GC A garbage collector class.
     * @param gc A garbage collector.
     */
    template <class GC>
    void
    Retire(  //
        GC* gc)
    {
      if constexpr (kIsVarLen) {
        gc->AddGarbage(GetBlock());  // release without reuse
      } else if constexpr (!kIsInline) {
        gc->template AddGarbage<Block<Payload>>(GetBlock());
      }
      Word().store(0, kRelease);
    }

    /**
     * @brief Release the payload in this word immediately and clear the word.
     *
     * Note that this function must be used only if no other threads can refer
     * to the payload (e.g., destructing a tree).
     */
    void
    ReleasePayload() noexcept
    {
      if constexpr (kIsVarLen) {
        ::dbgroup::memory::Release(GetBlock());
      } else if constexpr (!kIsInline) {
        ::dbgroup::memory::Release<Block<Payload>>(GetBlock());
      }
      Word().store(0, kRelease);
    }

    /**
     * @brief Clear this word without releasing a payload.
     *
     */
    void
    Clear() noexcept
    {
      Word().store(0, kRelease);
    }

   private:
    /*########################################################################*
     * Internal constants
     *########################################################################*/

    /// @brief A flag for indicating payloads are embedded into words.
    static constexpr bool kIsInline = IsInlinable<Payload>();

    /// @brief A flag for indicating variable-length payloads.
    static constexpr bool kIsVarLen = IsVarLenData<Payload>();

    /// @brief The length of headers in payload blocks (i.e., payload lengths).
    static constexpr size_t kBlockHeaderLen = kIsVarLen ? sizeof(uint64_t) : 0;

    /// @brief A flag (i.e., the MSB) for indicating a word contains a payload.
    static constexpr uint64_t kPayloadFlag = 1UL << 63UL;

    /*########################################################################*
     * Internal utilities
     *########################################################################*/

    /**
     * @brief Allocate a memory block for a payload.
     *
     * @tparam GC A garbage collector class.
     * @param gc A garbage collector.
     * @param size The size of the block.
     * @return An allocated memory block.
     */
    template <class GC>
    [[nodiscard]]
    static auto
    AllocBlock(  //
        GC* gc,
        const size_t size)  //
        -> std::byte*
    {
      if constexpr (kIsVarLen) {
        return ::dbgroup::memory::Allocate<std::byte>(size);
      } else {
        auto* block = gc->template GetPageIfPossible<Block<Payload>>();
        if (!block) {
          block = ::dbgroup::memory::Allocate<Block<Payload>>();
        }
        return static_cast<std::byte*>(block);
      }
    }

    /**
     * @return The address of a payload block.
     */
    [[nodiscard]]
    auto
    GetBlock() const noexcept  //
        -> std::byte*
    {
      return reinterpret_cast<std::byte*>(word_ & ~kPayloadFlag);
    }

    /**
     * @return An atomic reference to this word.
     * @note Since readers access the words in published nodes without locks,
     * all the stores must be done via this function.
     */
    [[nodiscard]]
    auto
    Word() const noexcept  //
        -> std::atomic_ref<uint64_t>
    {
      return std::atomic_ref{word_};
    }

    /*########################################################################*
     * Static assertions
     *########################################################################*/

    // inlined payloads are stored in the lower bytes of words, so their MSBs
    // are unused only in little-endian
    static_assert(std::endian::native == std::endian::little);

    static_assert(std::atomic_ref<uint64_t>::is_always_lock_free);

    /*########################################################################*
     * Internal member variables
     *########################################################################*/

    /// @brief An inlined payload, the address of a payload block, or a node
    /// pointer (the MSB is set only for payloads).
    alignas(std::atomic_ref<uint64_t>::required_alignment) mutable uint64_t word_;
  };

  class Record
  {
   public:
    /*########################################################################*
     * Public constructors and assignment operators
     *########################################################################*/

    /**
     * @brief Create an empty record.
     *
     */
    constexpr Record() = default;

    /**
     * @brief Create a copy of a record.
     *
     * @param container A word in a node.
     */
    constexpr explicit Record(  //
        const Container& container) noexcept
        : container_{container}
    {
    }

    /*########################################################################*
     * Public builders
     *########################################################################*/

    /**
     * @brief Create a record with a new payload.
     *
     * Note that the created record owns the payload, so it must be moved into
     * a node (see `RecordRef::Move`).
     *
     * @tparam GC A garbage collector class.
     * @param gc A garbage collector.
     * @param payload The address of a payload to be stored.
     * @param pay_len The length of the payload.
     * @return A record with the payload.
     */
    template <class GC>
    static auto
    FromPayload(  //
        GC* gc,
        const void* payload,
        const size_t pay_len)  //
        -> Record
    {
      Record record{};
      record.container_.InitPayload(gc, payload, pay_len);
      return record;
    }

    /*########################################################################*
     * Public getters
     *########################################################################*/

    /**
     * @retval true if this record does not have any values.
     * @retval false otherwise.
     */
    [[nodiscard]]
    constexpr auto
    IsEmpty() const noexcept  //
        -> bool
    {
      return container_.IsNull();
    }

    /**
     * @retval true if this record contains a node pointer.
     * @retval false otherwise.
     */
    [[nodiscard]]
    constexpr auto
    HasChild() const noexcept  //
        -> bool
    {
      return container_.HasChild();
    }

    /**
     * @retval true if this record contains a payload.
     * @retval false otherwise.
     */
    [[nodiscard]]
    constexpr auto
    HasPayload() const noexcept  //
        -> bool
    {
      return container_.HasPayload();
    }

    /**
     * @return The node pointer in this record.
     */
    [[nodiscard]]
    auto
    GetChild() const noexcept  //
        -> NodeHeader*
    {
      return container_.GetChild();
    }

    /**
     * @return The length of the payload in this record.
     * @note This record must contain a payload.
     */
    [[nodiscard]]
    auto
    GetPayloadLength() const noexcept  //
        -> size_t
    {
      return container_.GetPayloadLength();
    }

    /**
     * @return The size of the block allocated for the payload in this record
     * (zero if this record does not have a separately allocated payload).
     */
    [[nodiscard]]
    auto
    GetBlockSize() const noexcept  //
        -> size_t
    {
      return HasPayload() ? container_.GetBlockSize() : 0;
    }

    /**
     * @brief Copy the payload in this record into a given buffer.
     *
     * @param out A destination address.
     * @return The length of the copied payload.
     * @note This record must contain a payload.
     */
    auto
    CopyPayload(                   //
        void* out) const noexcept  //
        -> size_t
    {
      return container_.CopyPayload(out);
    }

    /**
     * @return The word in this record.
     */
    [[nodiscard]]
    constexpr auto
    GetContainer() const noexcept  //
        -> const Container&
    {
      return container_;
    }

    /*########################################################################*
     * Public utilities
     *########################################################################*/

    /**
     * @brief Release the payload referred to by this record if it exists.
     *
     * Note that this function is used to destruct a tree, so the original
     * record in a node is not modified.
     */
    void
    ReleasePayload() noexcept
    {
      if (!HasPayload()) return;
      container_.ReleasePayload();
    }

   private:
    /*########################################################################*
     * Internal member variables
     *########################################################################*/

    /// @brief A copied word.
    Container container_{};
  };

  class RecordRef
  {
   public:
    /*########################################################################*
     * Public constructors and assignment operators
     *########################################################################*/

    /**
     * @brief Create a null reference (i.e., the record does not exist).
     *
     */
    constexpr RecordRef() = default;

    /**
     * @brief Create a reference to a record in a node.
     *
     * @param container A word in a node.
     */
    constexpr explicit RecordRef(  //
        Container* container) noexcept
        : container_{container}
    {
    }

    /*########################################################################*
     * Public operators
     *########################################################################*/

    /**
     * @retval true if this reference refers to a record.
     * @retval false otherwise.
     */
    [[nodiscard]]
    constexpr explicit
    operator bool() const
    {
      return container_;
    }

    /*########################################################################*
     * Public getters
     *########################################################################*/

    /**
     * @return A copy of the record.
     * @note This function reads the record atomically (acquire), so a node or
     * a payload block in the record is visible to readers without locks.
     */
    [[nodiscard]]
    auto
    Load() const noexcept  //
        -> Record
    {
      return Record{container_->Load()};
    }

    /**
     * @retval true if the record contains a node pointer.
     * @retval false otherwise.
     */
    [[nodiscard]]
    auto
    HasChild() const noexcept  //
        -> bool
    {
      return Load().HasChild();
    }

    /**
     * @retval true if the record contains a payload.
     * @retval false otherwise.
     */
    [[nodiscard]]
    auto
    HasPayload() const noexcept  //
        -> bool
    {
      return Load().HasPayload();
    }

    /**
     * @return The node pointer in the record.
     */
    [[nodiscard]]
    auto
    GetChild() const noexcept  //
        -> NodeHeader*
    {
      return Load().GetChild();
    }

    /**
     * @brief Copy the payload in the record into a given buffer.
     *
     * @param out A destination address.
     * @return The length of the copied payload.
     * @note The record must contain a payload.
     */
    auto
    CopyPayload(                   //
        void* out) const noexcept  //
        -> size_t
    {
      return Load().CopyPayload(out);
    }

    /*########################################################################*
     * Public setters
     *########################################################################*/

    /**
     * @brief Set a given payload into the record.
     *
     * Note that the record must not contain a node pointer.
     *
     * @tparam GC A garbage collector class.
     * @param gc A garbage collector.
     * @param payload The address of a payload to be stored.
     * @param pay_len The length of the payload.
     */
    template <class GC>
    void
    SetPayload(  //
        GC* gc,
        const void* payload,
        const size_t pay_len)
    {
      if (HasPayload()) {
        container_->UpdatePayload(gc, payload, pay_len);
      } else {
        container_->InitPayload(gc, payload, pay_len);
      }
    }

    /**
     * @brief Set a given node pointer into the record.
     *
     * This function overwrites the record by one store, so readers see either
     * the previous record or the given child. Thus, a payload in the record
     * must be moved elsewhere (e.g., into the header of the child) in advance
     * because readers may still access it.
     *
     * @param child A node pointer to be stored (nullptr clears the record).
     */
    void
    SetChild(  //
        const NodeHeader* child) noexcept
    {
      container_->SetChild(child);
    }

    /**
     * @brief Move a given record into the record.
     *
     * Note that the record must be empty, and the ownership of a payload is
     * transferred from the given record.
     *
     * @param record A record to be moved.
     */
    void
    Move(  //
        const Record& record) noexcept
    {
      container_->Store(record.GetContainer());
    }

    /**
     * @brief Store a node pointer or a record into the record.
     *
     * @tparam T A class of values (NodeHeader * or Record).
     * @param value A value to be stored.
     */
    template <class T>
    void
    Store(  //
        const T& value) noexcept
    {
      static_assert(std::is_same_v<T, Record> || std::is_same_v<T, NodeHeader*>);
      if constexpr (std::is_same_v<T, Record>) {
        Move(value);
      } else {
        SetChild(value);
      }
    }

    /**
     * @brief Clear the record and retire its payload via garbage collection.
     *
     * This function does not release the payload immediately because
     * concurrent readers may refer to it.
     *
     * @tparam GC A class of garbage collectors.
     * @param gc A garbage collector for retiring the payload.
     * @note The record must have a payload.
     */
    template <class GC>
    void
    Retire(  //
        GC* gc)
    {
      assert(HasPayload());
      container_->Retire(gc);
    }

   private:
    /*########################################################################*
     * Internal member variables
     *########################################################################*/

    /// @brief A word in a node.
    Container* container_{};
  };

 protected:
  /*##########################################################################*
   * Protected destructors
   *##########################################################################*/

  /**
   * @brief Destroy the node object.
   *
   * Note that this destructor is protected to forbid releasing nodes via the
   * pointers to this class. Use `Delete()` instead.
   */
  ~NodeHeader() = default;

  /*##########################################################################*
   * Internal utilities for subclasses
   *##########################################################################*/

  /**
   * @brief Increment the number of records in this node.
   *
   */
  void
  AddRecordCount() noexcept
  {
    UpdateStatus([](Status& status) { ++status.record_count; });
  }

  /**
   * @brief Copy the header of a given node into a given buffer without locks.
   *
   * This function loads the status of the node before copying its header, so
   * the copy has the number of records that had been published before the
   * copy. The header payload is read atomically, and the other fields are
   * immutable after publication. The lock is not copied (i.e., it is reset)
   * because writers modify it concurrently. The fields of the actual class
   * (including Node4 keys) are not copied, so subclasses must copy their
   * published keys and read their published records atomically (see
   * `Container::Load`).
   *
   * @tparam Actual The actual class of the node.
   * @param node A source node.
   * @param buf A buffer with the size and alignment of the actual class.
   * @return The copied node in the buffer.
   */
  template <class Actual>
  static auto
  CopyNodeTo(  //
      Actual* node,
      void* buf) noexcept  //
      -> Actual*
  {
    const NodeHeader* src = node;
    auto* copy = ::new (buf) Actual;  // trivial default-initialization
    NodeHeader* dst = copy;
    dst->status_ = src->StatusRef().load(kAcquire);
    ::new (&(dst->lock_)) Lock{};
    dst->prefix_ = src->prefix_;
    dst->payload_ = src->payload_.Load();
    dst->node_type_ = src->node_type_;
    dst->level_ = src->level_;
    return copy;
  }

 private:
  /*##########################################################################*
   * Internal types
   *##########################################################################*/

  /**
   * @brief The numbers of records and a removed flag in a node.
   *
   * These values are packed into one word so that writers can update them at
   * once and readers can read them consistently via `std::atomic_ref`.
   */
  struct alignas(sizeof(uint16_t)) Status {
    /// @brief The number of records (includes deleted ones) in a node.
    uint16_t record_count : kRecCountBitNum;

    /// @brief The number of deleted records.
    uint16_t deleted_count : kDelCountBitNum;

    /// @brief A flag for indicating a node has been removed.
    uint16_t is_removed : 1;
  };

  /*##########################################################################*
   * Internal utilities
   *##########################################################################*/

  /**
   * @return An atomic reference to the status of this node.
   * @note All the accesses to the status must be done via this function.
   */
  [[nodiscard]]
  auto
  StatusRef() const noexcept  //
      -> std::atomic_ref<Status>
  {
    return std::atomic_ref{status_};
  }

  /**
   * @brief Update the status of this node with a given function.
   *
   * Since only the owner of an exclusive lock (or the creator of an
   * unpublished node) modifies the status, this function does not need any
   * read-modify-write instruction. The release store publishes the
   * modifications of records before it.
   *
   * @tparam Func A function type for modifying a given status.
   * @param func A function for modifying a given status.
   */
  template <class Func>
  void
  UpdateStatus(  //
      const Func& func) noexcept
  {
    auto ref = StatusRef();
    auto status = ref.load(kRelaxed);
    func(status);
    ref.store(status, kRelease);
  }

  /*##########################################################################*
   * Static assertions
   *##########################################################################*/

  static_assert(  //
      sizeof(Lock) <= kWordSize,
      "A lock must be embedded into one word of node headers.");

  // the status must not have padding bits (i.e., compare-and-swap operations
  // can compare statuses by their values)
  static_assert(sizeof(Status) == sizeof(uint16_t));
  static_assert(kRecCountBitNum + kDelCountBitNum + 1 == 8 * sizeof(Status));
  static_assert(std::atomic_ref<Status>::is_always_lock_free);

  // the status must represent the numbers of records in any node
  static_assert(k256 < (1UL << kRecCountBitNum));
  static_assert(k48 < (1UL << kDelCountBitNum));

  /*##########################################################################*
   * Internal member variables
   *##########################################################################*/

  /// @brief A lock for concurrency control (the first word of headers).
  /// @note This member is not initialized by the default constructor so that
  /// nodes remain trivially default constructible.
  Lock lock_;

  /// @brief A compressed key.
  CompressedKey prefix_;

  /// @brief An embedded payload.
  Container payload_;

  /// @brief The type of this node.
  uint16_t node_type_ : 2;

  /// @brief The level of this node in an entire tree.
  uint16_t level_ : kLevelBitNum;

  /// @brief The status of this node (accessed only via `StatusRef`).
  /// @note This member is not a bit-field so that it is a separate memory
  /// location from the immutable bit-fields above.
  alignas(std::atomic_ref<Status>::required_alignment) mutable Status status_;

 protected:
  /*##########################################################################*
   * Internal member variables for subclasses
   *##########################################################################*/

  /// @brief A key region for Node4.
  /// @note Node4 places its keys in the rest of the last word of headers
  /// (non-static members are laid out in declaration order).
  uint8_t keys_[k4];
};

}  // namespace dbgroup::index::art::component

#endif  // ART_DBGROUP_INDEX_ART_COMPONENT_NODE_HEADER_HPP_
