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
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>

// local sources
#include "dbgroup/index/art/component/common.hpp"
#include "dbgroup/index/art/component/node_header.hpp"
#include "dbgroup/index/art/component/payload_container.hpp"

namespace dbgroup::index::art::component
{

// forward declarations for node expansion/shrink
template <class Payload>
class Node16;

template <class Payload>
class Node256;

/**
 * @brief A class for representing nodes with a capacity of 48.
 *
 * @tparam Payload a payload class to be retained.
 */
template <class Payload>
class Node48
{
 public:
  /*##########################################################################*
   * Type aliases
   *##########################################################################*/

  using Container = PayloadContainer<Payload>;
  using Node = NodeHeader<Payload>;
  using Node16_t = Node16<Payload>;
  using Node256_t = Node256<Payload>;
  using Header = Node;

  /*##########################################################################*
   * Public internal classes
   *##########################################################################*/

  /**
   * @brief An internal class for range-based loops.
   *
   */
  class Iterator
  {
   public:
    /*########################################################################*
     * Public constructors and assignment operators
     *########################################################################*/

    /**
     * @brief Create an empty (indicating a header position) iterator.
     *
     * @param node a node to be scanned.
     */
    explicit constexpr Iterator(  //
        const Node48* node)
        : node_{node}
        , pos_{-1}
    {
    }

    /**
     * @brief Create a new iterator.
     *
     * @param node a node to be scanned.
     * @param pos an initial position of this iterator.
     */
    constexpr Iterator(  //
        const Node48* node,
        const size_t pos)
        : node_{node}
        , pos_{static_cast<int64_t>(pos)}
    {
      for (auto idx = node_->indexes_[pos_];
           pos_ < static_cast<int64_t>(k256) && (idx < 0 || node_->containers_[idx].IsEmpty());
           idx = node_->indexes_[++pos_]) {
        // forward until the next not empty key
      }
    }

    /**
     * @brief Create a new iterator.
     *
     * @param node a node to be scanned.
     * @param partial_key a search key for indicating a begin position.
     * @param closed a flag for indicating a closed-interval.
     */
    constexpr Iterator(  //
        const Node48* node,
        const uint8_t partial_key,
        const bool closed)
        : node_{node}
        , pos_{partial_key + (closed ? 0 : 1)}
    {
      for (auto idx = node_->indexes_[pos_];
           pos_ < static_cast<int64_t>(k256) && (idx < 0 || node_->containers_[idx].IsEmpty());
           idx = node_->indexes_[++pos_]) {
        // forward until the next not empty key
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
     * @param iter an iterator to be compared.
     * @retval true if the iterators are different.
     * @retval false otherwise.
     */
    constexpr auto
    operator!=(const Iterator& iter) const  //
        -> bool
    {
      return node_ != iter.node_ || pos_ != iter.pos_;
    }

    /**
     * @return A forwarded iterator.
     */
    constexpr auto
    operator++()  //
        -> Iterator&
    {
      for (auto idx = node_->indexes_[++pos_];
           pos_ < static_cast<int64_t>(k256) && (idx < 0 || node_->containers_[idx].IsEmpty());
           ++pos_, idx = node_->indexes_[pos_]) {
        // forward until the next not empty key
      }
      return *this;
    }

    /**
     * @retval 1st: a partial key of a current position.
     * @retval 2nd: a corresponding payload container.
     */
    constexpr auto
    operator*() const  //
        -> std::pair<uint8_t, Container>
    {
      return {pos_, node_->containers_[node_->indexes_[pos_]]};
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
    IsEmpty() const  //
        -> bool
    {
      return pos_ < 0;
    }

    /**
     * @retval true if this iterator reaches the end position of a corresponding node.
     * @retval false otherwise.
     */
    [[nodiscard]]
    constexpr auto
    IsEnd() const  //
        -> bool
    {
      return pos_ >= static_cast<int64_t>(k256);
    }

   private:
    /*########################################################################*
     * Internal member variables
     *########################################################################*/

    /// a node to be scanned.
    const Node48* node_{nullptr};

    /// a current position.
    int64_t pos_{0};
  };

  /*##########################################################################*
   * Public constructors and assignment operators
   *##########################################################################*/

  /**
   * @brief Create an expanded/shrinked node with a capacity of 48.
   *
   * @tparam Node16Or256 a class of node with a capacity of 16/256.
   * @param orig_node an original node.
   */
  template <class Node16Or256>
  explicit Node48(  //
      const Node16Or256* orig_node)
      : header_{kNode48, reinterpret_cast<const Header*>(orig_node)}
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
   * Public builders
   *##########################################################################*/

  /**
   * @brief Expand this node to a larger capacity.
   *
   * @return an expanded node.
   */
  auto
  Expand()  //
      -> Node*
  {
    return reinterpret_cast<Node*>(new Node256_t{this});
  }

  /**
   * @brief Shrink this node to a smaller capacity.
   *
   * @return a shrinked node.
   */
  auto
  Shrink()  //
      -> Node*
  {
    return reinterpret_cast<Node*>(new Node16_t{this});
  }

  /*##########################################################################*
   * Public utilities
   *##########################################################################*/

  /**
   * @brief Search records by using a given key.
   *
   * @param partial_key a search key.
   * @retval a container address if this node includes the given key.
   * @retval nullptr otherwise.
   */
  auto
  SearchContainer(                //
      const uint8_t partial_key)  //
      -> Container*
  {
    const auto idx = indexes_[partial_key];
    return (idx < 0) ? nullptr : &(containers_[idx]);
  }

  /**
   * @brief Insert a given key and payload pair to this node.
   *
   * Note that this function does not check key's uniqueness.
   *
   * @param key a partial key to be inserted.
   * @param payload a payload to be inserted.
   */
  template <class T>
  void
  InsertRecord(  //
      const uint8_t key,
      const T payload)
  {
    assert(header_.HasCapacity());

    const auto rec_count = header_.GetRecordCount();
    indexes_[key] = rec_count;
    containers_[rec_count] = Container{payload};
    header_.AddRecordCount();
  }

  /**
   * @brief Update a child node with a given key.
   *
   * @param key a partial key to be updated.
   * @param child a new child node.
   */
  void
  UpdateChild(  //
      const uint8_t key,
      Node* child)
  {
    const auto idx = indexes_[key];
    containers_[idx] = Container{child};
  }

  /**
   * @brief Create an iterator based on a search key.
   *
   * Note that if a target node does not have a search key, the position of an iterator
   * moves to the next record.
   *
   * @param partial_key a search key.
   * @param closed a flag for indicating closed-interval.
   * @return an iterator that indicates the position of a search key.
   */
  [[nodiscard]]
  constexpr auto
  GetIterator(  //
      const uint8_t partial_key,
      const bool closed) const  //
      -> Iterator
  {
    return Iterator{this, partial_key, closed};
  }

  /**
   * @return an iterator that indicates a header of the node.
   */
  [[nodiscard]]
  constexpr auto
  GetEmptyIterator() const  //
      -> Iterator
  {
    return Iterator{this};
  }

  /*##########################################################################*
   * Public iterator utilities for range-based loops
   *##########################################################################*/

  [[nodiscard]]
  constexpr auto
  begin() const  // NOLINT
      -> Iterator
  {
    return Iterator{this, 0};
  }

  [[nodiscard]]
  constexpr auto
  end() const  // NOLINT
      -> Iterator
  {
    return Iterator{this, k256};
  }

 private:
  /*##########################################################################*
   * Internal member variables
   *##########################################################################*/

  /// a node header.
  Header header_{};

  /// a key region.
  int8_t indexes_[k256]{};

  /// a container region.
  Container containers_[k48]{};
};

}  // namespace dbgroup::index::art::component

#endif  // ART_DBGROUP_INDEX_ART_COMPONENT_NODE_48_HPP_
