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

#ifndef ART_DBGROUP_INDEX_ART_COMPONENT_NODE_48_HPP_
#define ART_DBGROUP_INDEX_ART_COMPONENT_NODE_48_HPP_

// C++ standard libraries
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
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

template <class Payload, class Lock>
class Node256;

/**
 * @brief A class for representing nodes with a capacity of 48.
 *
 * @tparam Payload A payload class to be retained.
 * @tparam Lock A class for locking each node.
 */
template <class Payload, class Lock>
class alignas(kCacheLineSize) Node48 : public NodeHeader<Payload, Lock>
{
  /*##########################################################################*
   * Type aliases
   *##########################################################################*/

  using Node = NodeHeader<Payload, Lock>;
  using Container = typename Node::Container;
  using Record = typename Node::Record;
  using RecordRef = typename Node::RecordRef;
  using Smaller = Node16<Payload, Lock>;
  using Larger = Node256<Payload, Lock>;

  // header members used in this class
  using Node::AddDeletedCount;
  using Node::AddRecordCount;
  using Node::GetLiveRecordCount;
  using Node::GetRecordCount;
  using Node::HasCapacity;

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
  Node48() = default;

  /**
   * @brief Create a node with a given prefix.
   *
   * @param key The original key.
   * @param offset An offset to a key prefix.
   * @param match_len The length of a key prefix.
   */
  Node48(  //
      const uint8_t* key,
      const size_t offset,
      const size_t match_len) noexcept
      : Node{kNode48, key, offset, match_len}
      , used_{0}
      , containers_{}
  {
    std::memset(indexes_, -1, k256);
  }

  /**
   * @brief Create an expanded/shrunk node with a capacity of 48.
   *
   * @tparam Orig A class of original nodes (i.e., Node16 or Node256).
   * @param orig_node An original node.
   */
  template <class Orig>
  explicit Node48(  //
      const Orig* orig_node) noexcept
      : Node{kNode48, orig_node}
      , used_{0}
      , containers_{}
  {
    std::memset(indexes_, -1, k256);
    for (auto [key, payload] : *orig_node) {
      InsertRecord(key, payload);
    }
  }

  Node48(const Node48&) = delete;
  Node48(Node48&&) = delete;

  auto operator=(const Node48&) -> Node48& = delete;
  auto operator=(Node48&&) -> Node48& = delete;

  /*##########################################################################*
   * Public destructors
   *##########################################################################*/

  ~Node48() = default;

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
   * @note The usage includes the header, the index array, and live records
   * (i.e., containers).
   */
  [[nodiscard]]
  auto
  Usage() const noexcept  //
      -> size_t
  {
    return sizeof(Node) + sizeof(indexes_) + GetLiveRecordCount() * sizeof(Container);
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
    const auto idx = indexes_[part_key];
    return (idx < 0) ? RecordRef{} : GetRecordRef(idx);
  }

  /**
   * @brief Insert a given key and payload pair into this node.
   *
   * This function uses the first empty slot (i.e., reuses the slot of a
   * deleted record if it exists). Note that this function does not check
   * key's uniqueness.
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
    assert(HasCapacity());

    const auto pos = static_cast<size_t>(std::countr_one(used_));
    indexes_[key] = static_cast<int8_t>(pos);
    GetRecordRef(pos).Store(payload);
    used_ |= 1UL << pos;
    if (pos < GetRecordCount()) {
      AddDeletedCount(-1);  // the slot of a deleted record is reused
    } else {
      AddRecordCount();
    }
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
    const auto idx = indexes_[key];
    GetRecordRef(idx).SetChild(child);
  }

  /**
   * @brief Mark the record with a given key as deleted.
   *
   * This function removes the key from the index array and the slot from the
   * bitmap of used slots, so the empty slot is reused for inserting any key
   * (see `InsertRecord`).
   *
   * @param key The partial key of a deleted record.
   */
  void
  DeleteRecord(  //
      const uint8_t key) noexcept
  {
    const auto idx = indexes_[key];
    assert(idx >= 0);
    used_ &= ~(1UL << static_cast<size_t>(idx));
    indexes_[key] = -1;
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
  constexpr auto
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
  constexpr auto
  GetEmptyIterator() const noexcept  //
      -> Iterator
  {
    return Iterator{this};
  }

  /*##########################################################################*
   * Public iterator utilities for range-based loops
   *##########################################################################*/

  [[nodiscard]]
  constexpr auto
  begin() const noexcept  //
      -> Iterator
  {
    return Iterator{this, 0};
  }

  [[nodiscard]]
  constexpr auto
  end() const noexcept  //
      -> Iterator
  {
    return Iterator{this, k256};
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
    explicit constexpr Iterator(  //
        const Node48* node) noexcept
        : node_{node}
        , pos_{-1}
    {
    }

    /**
     * @brief Create a new iterator.
     *
     * @param node A node to be scanned.
     * @param pos An initial position of this iterator.
     */
    constexpr Iterator(  //
        const Node48* node,
        const size_t pos) noexcept
        : node_{node}
        , pos_{static_cast<int64_t>(pos)}
    {
      SkipEmptyRecords();
    }

    /**
     * @brief Create a new iterator.
     *
     * @param node A node to be scanned.
     * @param part_key A search key for indicating a begin position.
     * @param closed A flag for indicating a closed-interval.
     */
    constexpr Iterator(  //
        const Node48* node,
        const uint8_t part_key,
        const bool closed) noexcept
        : node_{node}
        , pos_{part_key + (closed ? 0 : 1)}
    {
      SkipEmptyRecords();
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
      ++pos_;
      SkipEmptyRecords();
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
      for (--pos_; pos_ >= 0; --pos_) {
        const auto idx = node_->indexes_[pos_];
        if (idx >= 0 && !node_->GetRecord(idx).IsEmpty()) break;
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
      return {pos_, node_->GetRecord(node_->indexes_[pos_])};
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
      return pos_ >= static_cast<int64_t>(k256);
    }

   private:
    /*########################################################################*
     * Internal utilities
     *########################################################################*/

    /**
     * @brief Forward this iterator until the next non-empty record.
     *
     * Note that this function checks the end position before reading the index
     * array to avoid out-of-bounds accesses.
     */
    constexpr void
    SkipEmptyRecords() noexcept
    {
      for (; pos_ < static_cast<int64_t>(k256); ++pos_) {
        const auto idx = node_->indexes_[pos_];
        if (idx >= 0 && !node_->GetRecord(idx).IsEmpty()) break;
      }
    }

    /*########################################################################*
     * Internal member variables
     *########################################################################*/

    /// @brief A node to be scanned.
    const Node48* node_{nullptr};

    /// @brief A current position.
    int64_t pos_{0};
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
   * Static assertions
   *##########################################################################*/

  static_assert(  //
      AlignUp(AlignUp(sizeof(Node) + k256 + sizeof(uint64_t), alignof(Container))
                  + (k48 * sizeof(Container)),
              kCacheLineSize)
          == AlignUp(sizeof(Node) + k256 + (k48 * sizeof(Container)), kCacheLineSize),
      "The bitmap of used slots must fit into the padding for cache-line alignment.");

  /*##########################################################################*
   * Internal member variables
   *##########################################################################*/

  /// @brief A key region.
  int8_t indexes_[k256];

  /// @brief A bitmap of used slots (i.e., the slots of live records).
  /// @note This bitmap uses the padding for cache-line alignment.
  uint64_t used_;

  /// @brief A container region.
  Container containers_[k48];
};

}  // namespace dbgroup::index::art::component

#endif  // ART_DBGROUP_INDEX_ART_COMPONENT_NODE_48_HPP_
