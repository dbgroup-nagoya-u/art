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

#ifndef ART_DBGROUP_INDEX_ART_COMPONENT_NODE_4_HPP_
#define ART_DBGROUP_INDEX_ART_COMPONENT_NODE_4_HPP_

// C++ standard libraries
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <utility>

// our libraries
#include <dbgroup/constants.hpp>

// local sources
#include "dbgroup/index/art/component/common.hpp"
#include "dbgroup/index/art/component/node_header.hpp"

namespace dbgroup::index::art::component
{

// forward declarations for node expansion/shrink
template <class Payload, class Lock>
class Node16;

/**
 * @brief A class for representing nodes with a capacity of 4.
 *
 * @tparam Payload A payload class to be retained.
 * @tparam Lock A class for locking each node.
 */
template <class Payload, class Lock>
class alignas(kCacheLineSize) Node4 : public NodeHeader<Payload, Lock>
{
  /*##########################################################################*
   * Type aliases
   *##########################################################################*/

  using Node = NodeHeader<Payload, Lock>;
  using Container = typename Node::Container;
  using Record = typename Node::Record;
  using RecordRef = typename Node::RecordRef;
  using Larger = Node16<Payload, Lock>;

  // header members used in this class
  using Node::AddDeletedCount;
  using Node::AddRecordCount;
  using Node::GetLiveRecordCount;
  using Node::GetRecordCount;
  using Node::HasFreeSlot;
  using Node::keys_;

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
   * A value-initialized node (i.e., `Node4{}`) represents an empty node.
   *
   * Note that this constructor is trivial to make nodes implicit-lifetime types
   * (i.e., nodes can be copied into snapshots with `std::memcpy`).
   */
  Node4() = default;

  /**
   * @brief Construct a new node object with a key prefix.
   *
   * @param key The original key.
   * @param offset An offset to a key prefix.
   * @param match_len The length of a key prefix.
   */
  Node4(  //
      const uint8_t* key,
      const size_t offset,
      const size_t match_len) noexcept
      : Node{kNode4, key, offset, match_len}
      , containers_{}
  {
  }

  /**
   * @brief Create a shrunk node with a capacity of 4.
   *
   * @tparam Orig A class of original nodes (i.e., Node16).
   * @param orig_node An original node with 4 records.
   */
  template <class Orig>
  explicit constexpr Node4(  //
      const Orig* orig_node) noexcept
      : Node{kNode4, orig_node}
      , containers_{}
  {
    for (auto [key, payload] : *orig_node) {
      InsertRecord(key, payload);
    }
  }

  Node4(const Node4&) = delete;
  Node4(Node4&&) = delete;

  auto operator=(const Node4&) -> Node4& = delete;
  auto operator=(Node4&&) -> Node4& = delete;

  /*##########################################################################*
   * Public destructors
   *##########################################################################*/

  ~Node4() = default;

  /*##########################################################################*
   * Public SMO utilities
   *##########################################################################*/

  /**
   * @brief Create new nodes with key prefixes.
   *
   * @param key The original key.
   * @param key_len The length of the original key.
   * @param offset An offset to a key prefix.
   * @param payload A payload record to be embedded (moved into a new node).
   * @return The top of nodes to be created.
   */
  static auto
  CreateNodes(  //
      const uint8_t* key,
      const size_t key_len,
      size_t offset,
      const Record& payload)  //
      -> Node*
  {
    // create the top node to be returned
    auto match_len = (offset + kMaxPrefixLen < key_len) ? kMaxPrefixLen : key_len - offset - 1;
    auto* top_node = new Node4{key, offset, match_len};
    offset += match_len;

    // create inner nodes with a compressed-prefix key
    auto* node = top_node;
    while (offset + 1 < key_len) {
      const auto part_key = key[offset++];
      match_len = (offset + kMaxPrefixLen < key_len) ? kMaxPrefixLen : key_len - offset - 1;
      auto* child = new Node4{key, offset, match_len};
      node->InsertRecord(part_key, static_cast<Node*>(child));
      offset += match_len;
      node = child;
    }

    // embed a payload into the bottom node
    node->InsertRecord(key[offset], payload);
    return top_node;
  }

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
   * @brief Do nothing because the Node4 is the smallest node.
   *
   * @return nullptr.
   */
  auto
  Shrink()  //
      -> Node*
  {
    return nullptr;
  }

  /*##########################################################################*
   * Public utilities
   *##########################################################################*/

  /**
   * @return The actual usage of this node.
   * @note The usage includes the header (which contains partial keys) and live
   * records (i.e., containers).
   */
  [[nodiscard]]
  auto
  Usage() const noexcept  //
      -> size_t
  {
    return sizeof(Node) + GetLiveRecordCount() * sizeof(Container);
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
      -> Node4*
  {
    auto* copy = Node::CopyNodeTo(this, buf);
    const auto rec_num = copy->GetRecordCount();
    for (size_t i = 0; i < rec_num; ++i) {
      copy->keys_[i] = keys_[i];  // published keys are immutable
      copy->containers_[i] = containers_[i].Load();
    }
    return copy;
  }

  /**
   * @brief Search records by using a given key.
   *
   * @param part_key A search key.
   * @retval A reference to a record if this node includes the given key.
   * @retval A null reference otherwise.
   */
  auto
  SearchRecord(                         //
      const uint8_t part_key) noexcept  //
      -> RecordRef
  {
    // perform sequential search
    const auto rec_num = GetRecordCount();
    for (size_t i = 0; i < rec_num; ++i) {
      if (keys_[i] == part_key) return GetRecordRef(i);
    }
    return RecordRef{};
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
    keys_[pos] = key;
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
    const auto rec_num = GetRecordCount();
    for (size_t i = 0; i < rec_num; ++i) {
      if (keys_[i] == key) {
        GetRecordRef(i).SetChild(child);
        break;
      }
    }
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
   * @return A pair of the partial key and the record of the first live record.
   * @note This function is used for merging a node that has only one record
   * with its child, so the node must have a live record.
   */
  [[nodiscard]]
  auto
  GetFirstLiveRecord() const noexcept  //
      -> std::pair<uint8_t, Record>
  {
    const auto rec_num = GetRecordCount();
    for (size_t i = 0; i < rec_num; ++i) {
      if (const auto rec = GetRecord(i); !rec.IsEmpty()) return {keys_[i], rec};
    }
    assert(false);
    return {};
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
        const Node4* node) noexcept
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
        const Node4* node,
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
        const Node4* node,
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
      for (int64_t i = 0; i < end_pos_; ++i) {
        indexes_[i] = std::make_pair(node_->keys_[i], i);
      }
      std::sort(indexes_.begin(), std::next(indexes_.begin(), end_pos_));
    }

    /*########################################################################*
     * Internal member variables
     *########################################################################*/

    /// @brief A node to be scanned.
    const Node4* node_{nullptr};

    /// @brief A current position.
    int64_t pos_{0};

    /// @brief The end position of iteration.
    int64_t end_pos_{0};

    /// @brief An index array for accessing sequentially.
    std::array<std::pair<uint8_t, uint8_t>, k4> indexes_{};
  };

 private:
  /*##########################################################################*
   * Internal utilities
   *##########################################################################*/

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
   * Internal member variables
   *##########################################################################*/

  /// @brief A container region.
  Container containers_[k4];
};

}  // namespace dbgroup::index::art::component

#endif  // ART_DBGROUP_INDEX_ART_COMPONENT_NODE_4_HPP_
