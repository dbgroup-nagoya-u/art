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

#ifndef ART_COMPONENT_NODE_48_HPP
#define ART_COMPONENT_NODE_48_HPP

// local sources
#include "common.hpp"
#include "payload_container.hpp"

namespace dbgroup::index::art::component
{

class Node48
{
 public:
  /*####################################################################################
   * Type aliases
   *##################################################################################*/

  using Container = PayloadContainer<Payload>;

  /*####################################################################################
   * Public internal classes
   *##################################################################################*/

  /**
   * @brief An internal class for range-based loops.
   *
   */
  class Iterator
  {
   public:
    /*##################################################################################
     * Public constructors and assignment operators
     *################################################################################*/

    /**
     * @brief Create a new iterator.
     *
     * @param node a node to be scanned.
     * @param pos an initial position of this iterator.
     */
    constexpr Iterator(  //
        const Node48 *node,
        const size_t pos)
        : node_{node}, pos_{pos}
    {
      while (pos_ < 256 && node_->indexes_[pos_] < 0) {
        ++pos_;
      }
    }

    Iterator(const Iterator &) = delete;
    Iterator(Iterator &&) = delete;

    auto operator=(const Iterator &) -> Iterator & = delete;
    auto operator=(Iterator &&) -> Iterator & = delete;

    /*##################################################################################
     * Public destructors
     *################################################################################*/

    ~Iterator() = default;

    /*##################################################################################
     * Public utilities
     *################################################################################*/

    /**
     * @param iter an iterator to be compared.
     * @retval true if the iterators are different.
     * @retval false otherwise.
     */
    constexpr auto
    operator!=(const Iterator &iter) const  //
        -> bool
    {
      return node_ == iter.node_ && pos_ == iter.pos_;
    }

    /**
     * @return A forwarded iterator.
     */
    constexpr auto
    operator++()  //
        -> Iterator &
    {
      while (++pos_ < 256 && node_->indexes_[pos_] < 0) {
        // forward until the next key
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

   private:
    /*##################################################################################
     * Internal member variables
     *################################################################################*/

    /// a node to be scanned.
    const Node48 *node_{nullptr};

    /// a current position.
    size_t pos_{0};
  };

  /*####################################################################################
   * Public constructors and assignment operators
   *##################################################################################*/

  /**
   * @brief Create a new node object with four records.
   *
   */
  Node48() { memset(indexes_, -1, 256); }

  Node48(const Node48 &) = delete;
  Node48(Node48 &&) = delete;

  auto operator=(const Node48 &) -> Node48 & = delete;
  auto operator=(Node48 &&) -> Node48 & = delete;

  /*####################################################################################
   * Public destructors
   *##################################################################################*/

  ~Node48() = default;

  /*####################################################################################
   * Public utilities
   *##################################################################################*/

  /**
   * @brief Search records by using a given key.
   *
   * If this node has the given key as a partial key, this function sets a corresponding
   * container to `out_container`.
   *
   * @param partial_key a search key.
   * @param out_container a container reference to output.
   * @retval true if this node includes the given key.
   * @retval false otherwise.
   */
  auto
  HasContainer(  //
      const uint8_t partial_key,
      Container *&out_container)  //
      -> bool
  {
    const auto idx = indexes_[partial_key];
    if (idx < 0) return false;

    out_container = &(containers_[idx]);
    return true;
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
      const T &payload)
  {
    static_assert(std::is_same_v<T, Payload> || std::is_same_v<T, Node *>);
    assert(record_count_ <= node_type_);

    indexes_[key] = record_count_;
    containers_[record_count_++] = Container{payload};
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
      Node *child)
  {
    const auto idx = indexes_[key];
    containers_[idx] = Container{child};
  }

  /*####################################################################################
   * Public iterator utilities for range-based loops
   *##################################################################################*/

  constexpr auto
  begin() const  //
      -> Iterator
  {
    return Iterator{this, 0};
  }

  constexpr auto
  end() const  //
      -> Iterator
  {
    return Iterator{this, 256};
  }

 private:
  /*####################################################################################
   * Internal member variables
   *##################################################################################*/

  /// the type of this node.
  NodeType node_type_{k48};

  /// the level of this node in an entire tree.
  uint8_t level_{0};

  /// the number of records (includes deleted ones) in this node.
  uint8_t record_count_{0};

  /// the number of deleted records.
  uint8_t deleted_count_{0};

  uint64_t : 0;

  /// a compressed key.
  CompressedKey prefix_{};

  /// an embedded payload.
  Container payload_{};

  /// a key region.
  int8_t indexes_[256]{};

  /// a container region.
  Container containers_[48]{};
};

}  // namespace dbgroup::index::art::component

#endif  // ART_COMPONENT_NODE_48_HPP
