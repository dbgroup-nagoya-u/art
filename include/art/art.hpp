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

#ifndef ART_ART_HPP
#define ART_ART_HPP

#include <optional>
#include <vector>

// local sources
#include "component/node.hpp"
#include "component/node_16.hpp"
#include "component/node_256.hpp"
#include "component/node_4.hpp"
#include "component/node_48.hpp"

namespace dbgroup::index::art
{

class Art
{
 public:
  /*####################################################################################
   * Type aliases
   *##################################################################################*/

  using NodeType = component::NodeType;
  using Container = component::PayloadContainer<Payload>;
  using Node = component::Node;
  using Node4 = component::Node4;
  using Node16 = component::Node16;
  using Node48 = component::Node48;
  using Node256 = component::Node256;

  /*####################################################################################
   * Public constructors and assignment operators
   *##################################################################################*/

  Art() = default;

  /*####################################################################################
   * Public destructors
   *##################################################################################*/

  ~Art() = default;

  /*####################################################################################
   * Public utilities
   *##################################################################################*/

  /**
   * @brief The entity of a function for reading records.
   *
   * @param key a target key.
   * @retval the payload of a given key wrapped with std::optional if it is in this tree.
   * @retval std::nullopt otherwise.
   */
  auto
  Read(  //
      const Key &key,
      const size_t key_len = sizeof(Key))  //
      -> std::optional<Payload>
  {
    const auto *binary_key = component::ConvertToBinaryKey(key);
    auto &&stack = SearchTargetNode(binary_key, key_len);
    auto [node, offset] = stack.back();
    if (offset < key_len - 1) return std::nullopt;  // prefix matching failed

    if (offset < key_len) {
      // search a payload in a current node
      Container *container{};
      if (!HasContainer(node, binary_key[offset], container)) return std::nullopt;
      if (!container->HasChild()) return container->GetPayload();
      node = container->GetChild();  // check child's header
    }

    // a node may have a payload in its header
    return node->GetPayload();
  }

  /**
   * @brief The entity of a function for scanning records.
   *
   * @param begin_key a pair of a begin key and its openness (true=closed).
   * @param end_key a pair of an end key and its openness (true=closed).
   * @return an iterator to access scanned records.
   */
  auto
  Scan(  //
      const std::optional<std::pair<const Key &, bool>> &begin_key = std::nullopt,
      const std::optional<std::pair<const Key &, bool>> &end_key = std::nullopt)  //
  // -> RecordIterator_t
  {
    return kSuccess;
  }

  /*####################################################################################
   * Public write APIs
   *##################################################################################*/

  /**
   * @brief The entity of a function for putting records.
   *
   * @param key a target key to be written.
   * @param payload a target payload to be written.
   * @param key_len the length of a target key.
   * @return kSuccess.
   */
  auto
  Write(  //
      const Key &key,
      const Payload &payload,
      const size_t key_len = sizeof(Key))  //
      -> ReturnCode
  {
    return kSuccess;
  }

  /**
   * @brief The entity of a function for inserting records.
   *
   * @param key a target key to be inserted.
   * @param payload a target payload to be inserted.
   * @param key_len the length of a target key.
   * @retval.kSuccess if inserted.
   * @retval kKeyExist otherwise.
   */
  auto
  Insert(  //
      const Key &key,
      const Payload &payload,
      const size_t key_len = sizeof(Key))  //
      -> ReturnCode
  {
    const auto *binary_key = component::ConvertToBinaryKey(key);
    auto &&stack = SearchTargetNode(binary_key, key_len);
    auto [node, offset] = stack.back();
    if (offset < key_len - 1) {
      // prefix mathing failed
      InsertNewNodes(stack, binary_key, key_len, payload);
      return kSuccess;
    }
    stack.pop_back();

    if (offset < key_len) {
      // a node may have a payload in its record region
      Container *container{};
      const auto partial_key = binary_key[offset];
      if (!HasContainer(node, partial_key, container)) {
        // there is no the same key, so insert a new record
        if (!node->HasCapacity()) {
          // the node is full, so swap to a new node with more capacity
          node = ExpandNode(node);
          auto [parent, prev_offset] = stack.back();
          prev_offset += parent->GetPrefixLength();
          UpdateChild(parent, binary_key[prev_offset], node);
        }
        InsertRecord(node, partial_key, payload);
        return kSuccess;
      }

      // there is a duplicate key, so check uniqueness
      if (container->HasPayload()) return kKeyExist;  // a payload has been embedded
      if (!container->HasChild()) {
        // a payload has been deleted
        container->SetPayload(payload);
        return kSuccess;
      }
      node = container->GetChild();  // check child's header
    }

    // a node may have a payload in its header
    return node->SetPayloadIfEmpty(payload);
  }

  /**
   * @brief The entity of a function for updating records.
   *
   * @param key a target key to be updated.
   * @param payload a payload for updating.
   * @param key_len the length of a target key.
   * @retval kSuccess if updated.
   * @retval kKeyNotExist otherwise.
   */
  auto
  Update(  //
      const Key &key,
      const Payload &payload,
      const size_t key_len = sizeof(Key))  //
      -> ReturnCode
  {
    return kSuccess;
  }

  /**
   * @brief The entity of a function for deleting records.
   *
   * @param key a target key to be deleted.
   * @param key_len the length of a target key.
   * @retval kSuccess if deleted.
   * @retval kKeyNotExist otherwise.
   */
  auto
  Delete(  //
      const Key &key,
      const size_t key_len = sizeof(Key))  //
      -> ReturnCode
  {
    return kSuccess;
  }

 private:
  /*####################################################################################
   * Internal wrapper functions for each node type
   *##################################################################################*/

  static auto
  HasContainer(  //
      Node *node,
      const uint8_t partial_key,
      Container *&container)  //
      -> bool
  {
    switch (node->GetNodeType()) {
      case NodeType::k4: {
        auto *node_4 = reinterpret_cast<Node4 *>(node);
        return node_4->HasContainer(partial_key, container);
      }
      case NodeType::k16: {
        auto *node_16 = reinterpret_cast<Node16 *>(node);
        return node_16->HasContainer(partial_key, container);
      }
      case NodeType::k48: {
        auto *node_48 = reinterpret_cast<Node48 *>(node);
        return node_48->HasContainer(partial_key, container);
      }
      case NodeType::k256:
      default: {
        auto *node_256 = reinterpret_cast<Node256 *>(node);
        return node_256->HasContainer(partial_key, container);
      }
    }
    return false;
  }

  template <class T>
  static void
  InsertRecord(  //
      Node *node,
      const uint8_t key,
      const T &payload)
  {
    switch (node->GetNodeType()) {
      case NodeType::k4: {
        auto *node_4 = reinterpret_cast<Node4 *>(node);
        node_4->InsertRecord(key, payload);
        break;
      }
      case NodeType::k16: {
        auto *node_16 = reinterpret_cast<Node16 *>(node);
        node_16->InsertRecord(key, payload);
        break;
      }
      case NodeType::k48: {
        auto *node_48 = reinterpret_cast<Node48 *>(node);
        node_48->InsertRecord(key, payload);
        break;
      }
      case NodeType::k256:
      default: {
        auto *node_256 = reinterpret_cast<Node256 *>(node);
        node_256->InsertRecord(key, payload);
        break;
      }
    }
  }

  static void
  UpdateChild(  //
      Node *node,
      const uint8_t key,
      Node *child)
  {
    switch (node->GetNodeType()) {
      case NodeType::k4: {
        auto *node_4 = reinterpret_cast<Node4 *>(node);
        node_4->UpdateChild(key, child);
        break;
      }
      case NodeType::k16: {
        auto *node_16 = reinterpret_cast<Node16 *>(node);
        node_16->UpdateChild(key, child);
        break;
      }
      case NodeType::k48: {
        auto *node_48 = reinterpret_cast<Node48 *>(node);
        node_48->UpdateChild(key, child);
        break;
      }
      case NodeType::k256:
      default: {
        auto *node_256 = reinterpret_cast<Node256 *>(node);
        node_256->UpdateChild(key, child);
        break;
      }
    }
  }

  static auto
  ExpandNode(const Node *node)  //
      -> Node *
  {
    Node *new_node{};
    switch (node->GetNodeType()) {
      case NodeType::k4: {
        const auto *node_4 = reinterpret_cast<const Node4 *>(node);
        auto *node_16 = new Node16{};
        memcpy(node_16->GetKeysAddr(), node_4->GetKeysAddr(), 4);
        memcpy(node_16->GetContainersAddr(), node_4->GetContainersAddr(), 4 * sizeof(Container));
        new_node = reinterpret_cast<Node *>(node_16);
        break;
      }
      case NodeType::k16: {
        const auto *node_16 = reinterpret_cast<const Node16 *>(node);
        auto *node_48 = new Node48{};
        for (auto [key, payload] : *node_16) {
          node_48->InsertRecord(key, payload);
        }
        break;
      }
      case NodeType::k48: {
        const auto *node_48 = reinterpret_cast<const Node48 *>(node);
        auto *node_256 = new Node256{};
        for (auto [key, payload] : *node_48) {
          node_256->InsertRecord(key, payload);
        }
        break;
      }
      case NodeType::k256:
      default:
        break;  // do nothing (codes do not reach here)
    }

    // copy the original node header
    memcpy(new_node, node, sizeof(Node));

    delete node;
    return new_node;
  }

  /*####################################################################################
   * Internal utilities
   *##################################################################################*/

  auto
  SearchTargetNode(  //
      const uint8_t *key,
      const size_t key_len) const  //
      -> std::vector<std::pair<Node *, size_t>>
  {
    std::vector<std::pair<Node *, size_t>> stack{};
    stack.reserve(sizeof(Key));
    auto *node = root_;
    size_t offset = 0;
    stack.emplace_back(node, offset);

    Container *container{};
    while (node->CompressedKeyHasSamePrifixWith(key, key_len, offset) && offset + 1 < key_len) {
      // go down to the next level
      if (!HasContainer(node, key[offset], container) || !container->HasChild()) {
        stack.emplace_back(nullptr, offset);  // set a dummy pointer with offset
        break;
      }
      node = container->GetChild();
      ++offset;
      stack.emplace_back(node, offset);
    }

    return stack;
  }

  void
  InsertNewNodes(  //
      std::vector<std::pair<Node *, size_t>> &stack,
      const uint8_t *key,
      const size_t key_len,
      const Payload payload)
  {
    auto [node, offset] = stack.back();
    if (node == nullptr) {  // the current node has the same prefix
      // create new nodes and insert it to the current node
      const auto partial_key = key[offset++];
      auto *new_node = Node4::CreateNodes(key, key_len, offset, payload);
      stack.pop_back();           // remove a dummy element
      node = stack.back().first;  // get the current node
      InsertRecord(node, partial_key, new_node);
    } else {  // the current node does not have the same prefix
      // create a new inner node with a partial-prefix key
      const auto match_len = node->GetMatchLengthWithPrefix(key, key_len, offset);
      auto *new_inner = new Node4{key, offset, match_len};

      // insert new inner/leaf nodes
      offset += match_len;
      const auto partial_key = key[offset++];
      auto *new_node = Node4::CreateNodes(key, key_len, offset, payload);
      new_inner->InsertRecord(partial_key, new_node);

      // insert the original inner node
      new_inner->InsertRecord(node->GetPrefixAt(match_len), node);
      node->ReducePrefix(match_len + 1);
    }
  }

  /*####################################################################################
   * Internal member variables
   *##################################################################################*/

  Node *root_{reinterpret_cast<Node *>(new Node4{})};
};

}  // namespace dbgroup::index::art

#endif  // ART_ART_HPP
