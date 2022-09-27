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

#ifndef ART_COMPONENT_NODE_16_HPP
#define ART_COMPONENT_NODE_16_HPP

// local sources
#include "common.hpp"
#include "node_header.hpp"
#include "payload_container.hpp"

namespace dbgroup::index::art::component
{

// forward declarations for node expansion/shrink
template <class Payload>
class Node4;

template <class Payload>
class Node48;

/**
 * @brief A class for representing nodes with a capacity of 16.
 *
 * @tparam Payload a payload class to be retained.
 */
template <class Payload>
class Node16
{
 public:
  /*####################################################################################
   * Type aliases
   *##################################################################################*/

  using Container = PayloadContainer<Payload>;
  using Node = NodeHeader<Payload>;
  using Node4_t = Node4<Payload>;
  using Node48_t = Node48<Payload>;
  using Header = Node;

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
        const Node16 *node,
        const size_t pos)
        : node_{node}, pos_{pos}
    {
      const auto rec_count = node_->header_.GetRecordCount();
      while (pos_ < rec_count && node_->containers_[pos_].IsEmpty()) {
        // forward until the next not empty key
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
      return node_ != iter.node_ || pos_ != iter.pos_;
    }

    /**
     * @return A forwarded iterator.
     */
    constexpr auto
    operator++()  //
        -> Iterator &
    {
      const auto rec_count = node_->header_.GetRecordCount();
      while (++pos_ < rec_count && node_->containers_[pos_].IsEmpty()) {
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
      return {node_->keys_[pos_], node_->containers_[pos_]};
    }

   private:
    /*##################################################################################
     * Internal member variables
     *################################################################################*/

    /// a node to be scanned.
    const Node16 *node_{nullptr};

    /// a current position.
    size_t pos_{0};
  };

  /*####################################################################################
   * Public constructors and assignment operators
   *##################################################################################*/

  /**
   * @brief Create an expanded/shrinked node with a capacity of 16.
   *
   * @tparam Node4Or48 a class of node with a capacity of 4/48.
   * @param orig_node an original node.
   */
  template <class Node4Or48>
  explicit constexpr Node16(const Node4Or48 *orig_node)
      : header_{kNode16, reinterpret_cast<const Header *>(orig_node)}
  {
    for (auto [key, payload] : *orig_node) {
      InsertRecord(key, payload);
    }
  }

  Node16(const Node16 &) = delete;
  Node16(Node16 &&) = delete;

  auto operator=(const Node16 &) -> Node16 & = delete;
  auto operator=(Node16 &&) -> Node16 & = delete;

  /*####################################################################################
   * Public destructors
   *##################################################################################*/

  ~Node16() = default;

  /*####################################################################################
   * Public builders
   *##################################################################################*/

  /**
   * @brief Expand this node to a larger capacity.
   *
   * @return an expanded node.
   */
  auto
  Expand()  //
      -> Node *
  {
    return reinterpret_cast<Node *>(new Node48_t{this});
  }

  /**
   * @brief Shrink this node to a smaller capacity.
   *
   * @return a shrinked node.
   */
  auto
  Shrink()  //
      -> Node *
  {
    return reinterpret_cast<Node *>(new Node4_t{this});
  }

  /*####################################################################################
   * Public utilities
   *##################################################################################*/

  /**
   * @brief Search records by using a given key.
   *
   * @param partial_key a search key.
   * @retval a container address if this node includes the given key.
   * @retval nullptr otherwise.
   */
  auto
  SearchContainer(const uint8_t partial_key)  //
      -> Container *
  {
    // perform sequential search
    Container *container = nullptr;
    const auto rec_count = header_.GetRecordCount();
    for (size_t i = 0; i < rec_count; ++i) {
      if (keys_[i] == partial_key) {
        container = &(containers_[i]);
        break;
      }
    }
    return container;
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
    keys_[rec_count] = key;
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
      Node *child)
  {
    const auto rec_count = header_.GetRecordCount();
    for (size_t i = 0; i < rec_count; ++i) {
      if (keys_[i] == key) {
        containers_[i] = Container{child};
        break;
      }
    }
  }

  /*####################################################################################
   * Public iterator utilities for range-based loops
   *##################################################################################*/

  [[nodiscard]] constexpr auto
  begin() const  // NOLINT
      -> Iterator
  {
    return Iterator{this, 0};
  }

  [[nodiscard]] constexpr auto
  end() const  // NOLINT
      -> Iterator
  {
    return Iterator{this, header_.GetRecordCount()};
  }

 private:
  /*####################################################################################
   * Internal member variables
   *##################################################################################*/

  /// a node header.
  Header header_{};

  /// a key region.
  uint8_t keys_[k16]{};

  /// a container region.
  Container containers_[k16]{};
};

}  // namespace dbgroup::index::art::component

#endif  // ART_COMPONENT_NODE_16_HPP
