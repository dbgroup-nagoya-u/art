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

#ifndef ART_COMPONENT_NODE_4_HPP
#define ART_COMPONENT_NODE_4_HPP

// local sources
#include "common.hpp"
#include "payload_container.hpp"

namespace dbgroup::index::art::component
{

/**
 * @brief A class to represent nodes with four records.
 *
 */
class Node4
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
        const Node4 *node,
        const size_t pos)
        : node_{node}, pos_{pos}
    {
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
      ++pos_;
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
    const Node4 *node_{nullptr};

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
  constexpr Node4() = default;

  constexpr Node4(  //
      const uint8_t *key,
      const size_t offset,
      const size_t match_len)
      : level_{offset}
  {
    // set a key prefix
    prefix_.length = match_len;
    memcpy(prefix_.key, &(key[offset]), match_len);
  }

  Node4(const Node4 &) = delete;
  Node4(Node4 &&) = delete;

  auto operator=(const Node4 &) -> Node4 & = delete;
  auto operator=(Node4 &&) -> Node4 & = delete;

  /*####################################################################################
   * Public destructors
   *##################################################################################*/

  ~Node4() = default;

  /*####################################################################################
   * Public builders
   *##################################################################################*/

  static auto
  CreateNodes(  //
      const uint8_t *key,
      const size_t key_len,
      size_t offset,
      const Payload payload)  //
      -> Node *
  {
    constexpr size_t kMaxMatchLen = 7;

    // create the top node to be returned
    auto match_len = (offset + kMaxMatchLen < key_len) ? kMaxMatchLen : key_len - offset - 1;
    auto *top_node = new Node4{key, offset, match_len};
    offset += match_len;

    // create inner nodes with a compressed-prefix key
    auto *node = top_node;
    while (offset + 1 < key_len) {
      const auto partial_key = key[offset++];
      match_len = (offset + kMaxMatchLen < key_len) ? kMaxMatchLen : key_len - offset - 1;
      auto *child = new Node4{key, offset, match_len};
      node->InsertRecord(partial_key, child);
      offset += match_len;
      node = child;
    }

    // embed a payload into the bottom node
    node->InsertRecord(key[offset], payload);
    return reinterpret_cast<Node *>(top_node);
  }

  /*####################################################################################
   * Public getters
   *##################################################################################*/

  /**
   * @return the begin address of a key region.
   */
  constexpr auto
  GetKeysAddr() const  //
      -> const uint8_t *
  {
    return keys_;
  }

  /**
   * @return the begin address of a container region.
   */
  constexpr auto
  GetContainersAddr() const  //
      -> const Container *
  {
    return containers_;
  }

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
    // perform sequential search
    for (size_t i = 0; i < record_count_; ++i) {
      if (keys_[i] == partial_key) {
        out_container = &(containers_[i]);
        return true;
      }
    }
    return false;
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

    keys_[record_count_] = key;
    containers_[record_count_] = Container{payload};
    ++record_count_;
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
    for (size_t i = 0; i < record_count_; ++i) {
      if (keys_[i] == key) {
        containers_[i] = Container{child};
        break;
      }
    }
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
    return Iterator{this, record_count_};
  }

 private:
  /*####################################################################################
   * Internal member variables
   *##################################################################################*/

  /// the type of this node.
  NodeType node_type_{k4};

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
  uint8_t keys_[4]{};

  /// a container region.
  Container containers_[4]{};
};

static_assert(sizeof(Node4) == 64);

}  // namespace dbgroup::index::art::component

#endif  // ART_COMPONENT_NODE_4_HPP
