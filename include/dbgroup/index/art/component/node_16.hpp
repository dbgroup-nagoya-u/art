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

#ifndef ART_DBGROUP_INDEX_ART_COMPONENT_NODE_16_HPP_
#define ART_DBGROUP_INDEX_ART_COMPONENT_NODE_16_HPP_

// C++ standard libraries
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <utility>

// external libraries
#ifdef ART_USE_SSE2
#include <emmintrin.h>
#endif

// our libraries
#include <dbgroup/constants.hpp>

// local sources
#include "dbgroup/index/art/component/common.hpp"
#include "dbgroup/index/art/component/node_header.hpp"

namespace dbgroup::index::art::component
{

// forward declarations for node expansion/shrink
template <class Payload, class Lock>
class Node4;

template <class Payload, class Lock>
class Node48;

/**
 * @brief A class for representing nodes with a capacity of 16.
 *
 * @tparam Payload A payload class to be retained.
 * @tparam Lock A class for locking each node.
 */
template <class Payload, class Lock>
class alignas(kCacheLineSize) Node16 : public NodeHeader<Payload, Lock>
{
  /*##########################################################################*
   * Type aliases
   *##########################################################################*/

  using Node = NodeHeader<Payload, Lock>;
  using Container = typename Node::Container;
  using Record = typename Node::Record;
  using RecordRef = typename Node::RecordRef;
  using Smaller = Node4<Payload, Lock>;
  using Larger = Node48<Payload, Lock>;

  // header members used in this class
  using Node::AddDeletedCount;
  using Node::AddRecordCount;
  using Node::GetLiveRecordCount;
  using Node::GetRecordCount;
  using Node::HasFreeSlot;

 public:
  /*##########################################################################*
   * Public type declarations
   *##########################################################################*/

  /**
   * @brief An internal class for range-based loops.
   *
   */
  class Iterator;

  /*##########################################################################*
   * Public constructors and assignment operators
   *##########################################################################*/

  /**
   * @brief Create a node without initialization.
   *
   * Note that this constructor is trivial to make nodes implicit-lifetime types
   * (i.e., nodes can be copied into snapshots with `std::memcpy`).
   */
  Node16() = default;

  /**
   * @brief Create a node with a given prefix.
   *
   * @param key The original key.
   * @param offset An offset to a key prefix.
   * @param match_len The length of a key prefix.
   */
  Node16(  //
      const uint8_t* key,
      const size_t offset,
      const size_t match_len) noexcept
      : Node{kNode16, key, offset, match_len}
      , keys_{}
      , containers_{}
  {
  }

  /**
   * @brief Create an expanded/shrunk node with a capacity of 16.
   *
   * @tparam Orig A class of original nodes (i.e., Node4 or Node48).
   * @param orig_node An original node.
   */
  template <class Orig>
  explicit constexpr Node16(  //
      const Orig* orig_node) noexcept
      : Node{kNode16, orig_node}
      , keys_{}
      , containers_{}
  {
    for (auto [key, payload] : *orig_node) {
      InsertRecord(key, payload);
    }
  }

  Node16(const Node16&) = delete;
  Node16(Node16&&) = delete;

  auto operator=(const Node16&) -> Node16& = delete;
  auto operator=(Node16&&) -> Node16& = delete;

  /*##########################################################################*
   * Public destructors
   *##########################################################################*/

  ~Node16() = default;

  /*##########################################################################*
   * Public SMO utilities
   *##########################################################################*/

  /**
   * @brief Expand this node to a larger capacity.
   *
   * @return An expanded node.
   */
  auto
  Expand()  //
      -> Node*
  {
    return new Larger{this};
  }

  /**
   * @brief Shrink this node to a smaller capacity.
   *
   * @return A shrunk node.
   */
  auto
  Shrink()  //
      -> Node*
  {
    return new Smaller{this};
  }

  /*##########################################################################*
   * Public utilities
   *##########################################################################*/

  /**
   * @return The actual usage of this node.
   * @note The usage includes the header and live records (i.e., partial keys
   * and containers).
   */
  [[nodiscard]]
  auto
  Usage() const noexcept  //
      -> size_t
  {
    return sizeof(Node) + GetLiveRecordCount() * (sizeof(uint8_t) + sizeof(Container));
  }

  /**
   * @brief Copy this node into a given buffer without locks.
   *
   * The copy contains the records that had been published before the copy,
   * each of which is read atomically (i.e., concurrent modifications of each
   * record are either included or not).
   *
   * @param buf A buffer with the size and alignment of this class.
   * @return The copied node in the buffer.
   */
  auto
  CopyTo(                  //
      void* buf) noexcept  //
      -> Node16*
  {
    auto* copy = Node::CopyNodeTo(this, buf);
    const auto rec_num = copy->GetRecordCount();
    for (size_t i = 0; i < kKeyWordNum; ++i) {
      copy->keys_[i] = KeyWordRef(i).load(kRelaxed);
    }
    for (size_t i = 0; i < rec_num; ++i) {
      copy->containers_[i] = containers_[i].Load();
    }
    return copy;
  }

  /**
   * @brief Search records by using a given key.
   *
   * @param key A search key.
   * @retval A reference to a record if this node includes the given key.
   * @retval A null reference otherwise.
   */
  auto
  SearchRecord(                    //
      const uint8_t key) noexcept  //
      -> RecordRef
  {
    const auto pos = SearchPosition(key);
    return (pos < 0) ? RecordRef{} : GetRecordRef(pos);
  }

  /**
   * @brief Insert a given key and payload pair into this node.
   *
   * This function uses the next unused slot, and the slots of deleted records
   * are not reused because readers may access them concurrently. Note that
   * this function does not check key's uniqueness.
   *
   * @param key A partial key to be inserted.
   * @param payload A child node or a payload record to be inserted.
   */
  template <class T>
  void
  InsertRecord(  //
      const uint8_t key,
      const T& payload) noexcept
  {
    assert(HasFreeSlot());

    // publish the record by incrementing the number of records
    const auto pos = GetRecordCount();
    SetKey(pos, key);
    GetRecordRef(pos).Store(payload);
    AddRecordCount();
  }

  /**
   * @brief Update a child node with a given key.
   *
   * @param key A partial key to be updated.
   * @param child A new child node.
   */
  void
  UpdateChild(  //
      const uint8_t key,
      Node* child) noexcept
  {
    const auto pos = SearchPosition(key);
    GetRecordRef(pos).SetChild(child);
  }

  /**
   * @brief Mark the record with a given key as deleted.
   *
   * The partial key remains in this node, so only inserting the same key
   * reuses the slot.
   *
   * @param key The partial key of a deleted record.
   */
  void
  DeleteRecord(  //
      [[maybe_unused]] const uint8_t key) noexcept
  {
    AddDeletedCount(1);
  }

  /**
   * @brief Create an iterator based on a search key.
   *
   * Note that if a target node does not have a search key, the position of an
   * iterator moves to the next record.
   *
   * @param part_key A search key.
   * @param closed A flag for indicating closed-interval.
   * @return An iterator that indicates the position of a search key.
   */
  [[nodiscard]]
  auto
  GetIterator(  //
      const uint8_t part_key,
      const bool closed) const noexcept  //
      -> Iterator
  {
    return Iterator{this, part_key, closed};
  }

  /**
   * @return An iterator that indicates a header of the node.
   */
  [[nodiscard]]
  auto
  GetEmptyIterator() const noexcept  //
      -> Iterator
  {
    return Iterator{this};
  }

  /*##########################################################################*
   * Public iterator utilities for range-based loops
   *##########################################################################*/

  [[nodiscard]]
  auto
  begin() const noexcept  //
      -> Iterator
  {
    return Iterator{this, 0};
  }

  [[nodiscard]]
  auto
  end() const noexcept  //
      -> Iterator
  {
    return Iterator{this, GetRecordCount()};
  }

  /*##########################################################################*
   * Public type definitions
   *##########################################################################*/

  class Iterator
  {
   public:
    /*########################################################################*
     * Public constructors and assignment operators
     *########################################################################*/

    /**
     * @brief Create an empty (indicating a header position) iterator.
     *
     * @param node A node to be scanned.
     */
    explicit Iterator(  //
        const Node16* node) noexcept
        : node_{node}
        , pos_{-1}
        , end_pos_{static_cast<int64_t>(node_->GetRecordCount())}
    {
      ConstructSortedIndexes();
    }

    /**
     * @brief Create a new iterator.
     *
     * @param node A node to be scanned.
     * @param pos An initial position of this iterator.
     */
    Iterator(  //
        const Node16* node,
        const size_t pos) noexcept
        : node_{node}
        , pos_{std::min(static_cast<int64_t>(pos), static_cast<int64_t>(node->GetRecordCount()))}
        , end_pos_{static_cast<int64_t>(node_->GetRecordCount())}
    {
      ConstructSortedIndexes();
      while (pos_ < end_pos_ && node_->GetRecord(indexes_[pos_].second).IsEmpty()) {
        // forward until the next non-empty key
        ++pos_;
      }
    }

    /**
     * @brief Create a new iterator.
     *
     * @param node A node to be scanned.
     * @param part_key A search key for indicating a begin position.
     * @param closed A flag for indicating a closed-interval.
     */
    Iterator(  //
        const Node16* node,
        const uint8_t part_key,
        const bool closed) noexcept
        : node_{node}
        , end_pos_{static_cast<int64_t>(node_->GetRecordCount())}
    {
      ConstructSortedIndexes();
      while (pos_ < end_pos_) {
        // forward until the next non-empty key
        if (const auto [key, idx] = indexes_[pos_];
            !node_->GetRecord(idx).IsEmpty() && (key > part_key || (closed && key >= part_key))) {
          break;
        }
        ++pos_;
      }
    }

    Iterator(const Iterator&) = default;
    Iterator(Iterator&&) noexcept = default;

    auto operator=(const Iterator&) -> Iterator& = default;
    auto operator=(Iterator&&) noexcept -> Iterator& = default;

    /*########################################################################*
     * Public destructors
     *########################################################################*/

    ~Iterator() = default;

    /*########################################################################*
     * Public operators
     *########################################################################*/

    /**
     * @param iter An iterator to be compared.
     * @retval true if the iterators are different.
     * @retval false otherwise.
     */
    constexpr auto
    operator!=(const Iterator& iter) const noexcept  //
        -> bool
    {
      return node_ != iter.node_ || pos_ != iter.pos_;
    }

    /**
     * @return A forward iterator.
     */
    constexpr auto
    operator++() noexcept  //
        -> Iterator&
    {
      for (++pos_; pos_ < end_pos_ && node_->GetRecord(indexes_[pos_].second).IsEmpty(); ++pos_) {
        // forward until the next key
      }
      return *this;
    }

    /**
     * @return A backward iterator.
     * @note If there is no previous record, this iterator indicates a header.
     */
    constexpr auto
    operator--() noexcept  //
        -> Iterator&
    {
      for (--pos_; pos_ >= 0 && node_->GetRecord(indexes_[pos_].second).IsEmpty(); --pos_) {
        // backward until the previous key
      }
      return *this;
    }

    /**
     * @retval 1st: A partial key of a current position.
     * @retval 2nd: A copy of a corresponding record.
     */
    constexpr auto
    operator*() const noexcept  //
        -> std::pair<uint8_t, Record>
    {
      const auto [key, idx] = indexes_[pos_];
      return {key, node_->GetRecord(idx)};
    }

    /*########################################################################*
     * Public utilities
     *########################################################################*/

    /**
     * @retval true if this iterator does not indicate any position.
     * @retval false otherwise.
     */
    [[nodiscard]]
    constexpr auto
    IsEmpty() const noexcept  //
        -> bool
    {
      return pos_ < 0;
    }

    /**
     * @retval true if this iterator reaches the end position of a corresponding
     * node.
     * @retval false otherwise.
     */
    [[nodiscard]]
    constexpr auto
    IsEnd() const noexcept  //
        -> bool
    {
      return pos_ >= end_pos_;
    }

   private:
    /*########################################################################*
     * Internal utilities
     *########################################################################*/

    /**
     * @brief Sort an index array for sequential access.
     *
     */
    constexpr void
    ConstructSortedIndexes() noexcept
    {
      const auto keys = node_->LoadKeys();
      for (int64_t i = 0; i < end_pos_; ++i) {
        indexes_[i] = std::make_pair(keys[i], i);
      }
      std::sort(indexes_.begin(), std::next(indexes_.begin(), end_pos_));
    }

    /*########################################################################*
     * Internal member variables
     *########################################################################*/

    /// @brief A node to be scanned.
    const Node16* node_{nullptr};

    /// @brief A current position.
    int64_t pos_{0};

    /// @brief The end position of iteration.
    int64_t end_pos_{0};

    /// @brief An index array for accessing sequentially.
    std::array<std::pair<uint8_t, uint8_t>, k16> indexes_{};
  };

 private:
  /*##########################################################################*
   * Internal constants
   *##########################################################################*/

  /// @brief The number of partial keys in each key word.
  static constexpr size_t kKeysPerWord = sizeof(uint64_t);

  /// @brief The number of key words.
  static constexpr size_t kKeyWordNum = k16 / kKeysPerWord;

  /// @brief The number of bits in each partial key.
  static constexpr size_t kKeyBits = 8 * sizeof(uint8_t);

  /// @brief A bit mask for extracting a partial key from a key word.
  static constexpr uint64_t kKeyMask = 0xFFUL;

  /*##########################################################################*
   * Internal utilities
   *##########################################################################*/

  /**
   * @param part_key A search key.
   * @retval The corresponding position of a search key if this node has it.
   * @retval A negative value otherwise.
   */
  [[nodiscard]]
  auto
  SearchPosition(                       //
      const uint8_t part_key) noexcept  //
      -> int64_t
  {
    // the keys within the number of records have been published
    const auto rec_num = GetRecordCount();
#ifdef ART_USE_SSE2
    // use SIMD (the keys of unused slots are masked)
    const auto node_key = _mm_set_epi64x(static_cast<int64_t>(KeyWordRef(1).load(kRelaxed)),
                                         static_cast<int64_t>(KeyWordRef(0).load(kRelaxed)));
    const auto search_key = _mm_set1_epi8(static_cast<char>(part_key));
    const auto cmp = _mm_cmpeq_epi8(search_key, node_key);
    const auto used = (1U << rec_num) - 1U;
    const auto bit_field = static_cast<uint32_t>(_mm_movemask_epi8(cmp)) & used;
    if (bit_field > 0) return std::countr_zero(bit_field);
#else
    // perform linear search
    const auto keys = LoadKeys();
    for (size_t i = 0; i < rec_num; ++i) {
      if (keys[i] == part_key) return i;
    }
#endif

    return -1;
  }

  /**
   * @param i The position of a key word.
   * @return An atomic reference to the key word.
   */
  [[nodiscard]]
  auto
  KeyWordRef(                         //
      const size_t i) const noexcept  //
      -> std::atomic_ref<uint64_t>
  {
    return std::atomic_ref{keys_[i]};
  }

  /**
   * @brief Load all the partial keys by reading each key word atomically.
   *
   * @return The partial keys (including those of unused slots).
   */
  [[nodiscard]]
  auto
  LoadKeys() const noexcept  //
      -> std::array<uint8_t, k16>
  {
    std::array<uint8_t, k16> keys{};
    for (size_t i = 0; i < kKeyWordNum; ++i) {
      auto word = KeyWordRef(i).load(kRelaxed);
      for (size_t j = 0; j < kKeysPerWord; ++j, word >>= kKeyBits) {
        keys[(i * kKeysPerWord) + j] = static_cast<uint8_t>(word);
      }
    }
    return keys;
  }

  /**
   * @brief Set a key by overwriting its word atomically.
   *
   * Only writers holding a lock call this function, so they need not use
   * read-modify-write operations. The key is published by the following
   * increment of the number of records.
   *
   * @param pos The position of a key.
   * @param key A partial key to be set.
   */
  void
  SetKey(  //
      const size_t pos,
      const uint8_t key) noexcept
  {
    const auto shift = kKeyBits * (pos % kKeysPerWord);
    auto ref = KeyWordRef(pos / kKeysPerWord);
    auto word = ref.load(kRelaxed);
    word &= ~(kKeyMask << shift);
    word |= static_cast<uint64_t>(key) << shift;
    ref.store(word, kRelaxed);
  }

  /**
   * @param pos The position of a record.
   * @return A copy of the record.
   */
  [[nodiscard]]
  auto
  GetRecord(                            //
      const size_t pos) const noexcept  //
      -> Record
  {
    return Record{containers_[pos]};
  }

  /**
   * @param pos The position of a record.
   * @return A reference to the record.
   */
  [[nodiscard]]
  auto
  GetRecordRef(                   //
      const size_t pos) noexcept  //
      -> RecordRef
  {
    return RecordRef{&(containers_[pos])};
  }

  /*##########################################################################*
   * Static assertions
   *##########################################################################*/

  // the key words must hold all the partial keys
  static_assert(kKeyWordNum * kKeysPerWord == k16);
  static_assert(std::atomic_ref<uint64_t>::is_always_lock_free);

  /*##########################################################################*
   * Internal member variables
   *##########################################################################*/

  /// @brief A key region, whose words are accessed atomically (i.e., each
  /// word holds eight partial keys from its lowest byte).
  alignas(std::atomic_ref<uint64_t>::required_alignment) mutable uint64_t keys_[kKeyWordNum];

  /// @brief A container region.
  Container containers_[k16];
};

}  // namespace dbgroup::index::art::component

#endif  // ART_DBGROUP_INDEX_ART_COMPONENT_NODE_16_HPP_
