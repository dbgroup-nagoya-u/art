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
#include <tuple>
#include <vector>

// local sources
#include "component/node_16.hpp"
#include "component/node_256.hpp"
#include "component/node_4.hpp"
#include "component/node_48.hpp"

namespace dbgroup::index::art
{

/**
 * @brief A class for representing adaptive radix trees (ARTs).
 *
 * @tparam Key a key type.
 * @tparam Payload a value type.
 */
template <class Key, class Payload>
class Art
{
 public:
  /*####################################################################################
   * Type aliases
   *##################################################################################*/

  using ScanKey = std::optional<std::tuple<const Key &, size_t, bool>>;
  using NodeType = component::NodeType;
  using Container = component::PayloadContainer<Payload>;
  using Node_t = component::NodeHeader<Payload>;
  using Node4_t = component::Node4<Payload>;
  using Node16_t = component::Node16<Payload>;
  using Node48_t = component::Node48<Payload>;
  using Node256_t = component::Node256<Payload>;

  /*####################################################################################
   * Public constructors and assignment operators
   *##################################################################################*/

  /**
   * @brief Construct a new adaptive radix tree.
   *
   */
  Art() = default;

  Art(const Art &) = delete;
  Art(Art &&) = delete;

  auto operator=(const Art &) -> Art & = delete;
  auto operator=(Art &&) -> Art & = delete;

  /*####################################################################################
   * Public destructors
   *##################################################################################*/

  ~Art() { DeleteChildren(root_); }

  /*####################################################################################
   * Public utilities
   *##################################################################################*/

  /**
   * @brief The entity of a function for reading records.
   *
   * @param key a target key.
   * @param key_len the length of a target key.
   * @retval the payload of a given key wrapped with std::optional if it is in this tree.
   * @retval std::nullopt otherwise.
   */
  auto
  Read(  //
      const Key &key,
      const size_t key_len = sizeof(Key))  //
      -> std::optional<Payload>
  {
    const auto *binary_key = ConvertToBinaryKey(key);
    auto &&stack = SearchTargetNode(binary_key, key_len);
    auto [node, offset] = stack.back();
    if (offset < key_len - 1) return std::nullopt;  // prefix matching failed

    if (offset < key_len) {
      // search a payload in a current node
      auto *container = SearchContainer(node, binary_key[offset]);
      if (container == nullptr) return std::nullopt;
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
      const ScanKey &begin_key = std::nullopt,
      const ScanKey &end_key = std::nullopt)  //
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
    const auto *binary_key = ConvertToBinaryKey(key);
    auto &&stack = SearchTargetNode(binary_key, key_len);
    auto [node, offset] = stack.back();
    if (offset < key_len - 1) {
      // prefix mathing failed
      InsertNewNodes(stack, binary_key, key_len, payload);
      return kSuccess;
    }

    if (offset < key_len) {
      // a node may have a payload in its record region
      const auto partial_key = binary_key[offset];
      auto *container = SearchContainer(node, partial_key);
      if (container == nullptr) {
        // there is no the same key, so insert a new record
        if (!node->HasCapacity()) {
          // the node is full, so swap to a new node with more capacity
          node = ExpandNode(stack, binary_key);
        }
        InsertRecord(node, partial_key, payload);
        return kSuccess;
      }

      // there is a duplicate key, so check it is a child node
      if (!container->HasChild()) {
        if (container->HasPayload()) {
          // a record has been deleted, so reuse it
          node->AddDeletedCount(-1);
        }
        container->SetPayload(payload);
        return kSuccess;
      }
      node = container->GetChild();  // check child's header
    }

    // a node may have a payload in its header
    node->SetPayload(payload);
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
    const auto *binary_key = ConvertToBinaryKey(key);
    auto &&stack = SearchTargetNode(binary_key, key_len);
    auto [node, offset] = stack.back();
    if (offset < key_len - 1) {
      // prefix mathing failed
      InsertNewNodes(stack, binary_key, key_len, payload);
      return kSuccess;
    }

    if (offset < key_len) {
      // a node may have a payload in its record region
      const auto partial_key = binary_key[offset];
      auto *container = SearchContainer(node, partial_key);
      if (container == nullptr) {
        // there is no the same key, so insert a new record
        if (!node->HasCapacity()) {
          // the node is full, so swap to a new node with more capacity
          node = ExpandNode(stack, binary_key);
        }
        InsertRecord(node, partial_key, payload);
        return kSuccess;
      }

      // there is a duplicate key, so check uniqueness
      if (container->HasPayload()) return kKeyExist;  // a payload has been embedded
      if (!container->HasChild()) {
        // a record has been deleted, so reuse it
        node->AddDeletedCount(-1);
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
    const auto *binary_key = ConvertToBinaryKey(key);
    auto &&stack = SearchTargetNode(binary_key, key_len);
    auto [node, offset] = stack.back();
    if (offset < key_len - 1) return kKeyNotExist;  // prefix mathing failed

    if (offset < key_len) {
      // a node may have a payload in its record region
      const auto partial_key = binary_key[offset];
      auto *container = SearchContainer(node, partial_key);
      if (container == nullptr) return kKeyNotExist;  // there is no the same key

      // there is a duplicate key, so check it is a child node
      if (!container->HasChild()) return container->UpdatePayloadIfExist(payload);
      node = container->GetChild();  // check child's header
    }

    // a node may have a payload in its header
    return node->UpdatePayloadIfExist(payload);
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
    const auto *binary_key = ConvertToBinaryKey(key);
    auto &&stack = SearchTargetNode(binary_key, key_len);
    auto [node, offset] = stack.back();
    if (offset < key_len - 1) return kKeyNotExist;  // prefix mathing failed

    if (offset < key_len) {
      // a node may have a payload in its record region
      const auto partial_key = binary_key[offset];
      auto *container = SearchContainer(node, partial_key);
      if (container == nullptr) return kKeyNotExist;  // there is no the same key

      // there is a duplicate key, so check existence
      if (container->HasPayload()) {
        // a payload has been embedded
        *container = Container{};
        node->AddDeletedCount(1);
        if (node->CanShrink()) {
          ShrinkNode(stack, binary_key);
        }
        return kSuccess;
      }
      if (!container->HasChild()) return kKeyNotExist;  // a payload has been deleted
      node = container->GetChild();                     // check child's header
    }

    // a node may have a payload in its header
    return node->DeletePayloadIfExist();
  }

 private:
  /*####################################################################################
   * Internal wrapper functions for each node type
   *##################################################################################*/

  /**
   * @brief Search a payload container by using a given key.
   *
   * @param node a node to be searched.
   * @param partial_key a search key.
   * @retval a container address if this node includes the given key.
   * @retval nullptr otherwise.
   */
  static auto
  SearchContainer(  //
      Node_t *node,
      const uint8_t partial_key)  //
      -> Container *
  {
    switch (node->GetNodeType()) {
      case NodeType::kNode4: {
        auto *node_4 = reinterpret_cast<Node4_t *>(node);
        return node_4->SearchContainer(partial_key);
      }
      case NodeType::kNode16: {
        auto *node_16 = reinterpret_cast<Node16_t *>(node);
        return node_16->SearchContainer(partial_key);
      }
      case NodeType::kNode48: {
        auto *node_48 = reinterpret_cast<Node48_t *>(node);
        return node_48->SearchContainer(partial_key);
      }
      case NodeType::kNode256: {
        auto *node_256 = reinterpret_cast<Node256_t *>(node);
        return node_256->SearchContainer(partial_key);
      }
      default:
        assert(false);  // do nothing (codes do not reach here)
        return nullptr;
    }
  }

  /**
   * @brief Insert a given key and payload pair to a given node.
   *
   * Note that this function does not check key's uniqueness.
   *
   * @tparam T a target class (NodeHeader * or Payload).
   * @param node a target node.
   * @param key a partial key to be inserted.
   * @param payload a payload to be inserted.
   */
  template <class T>
  static void
  InsertRecord(  //
      Node_t *node,
      const uint8_t key,
      const T payload)
  {
    switch (node->GetNodeType()) {
      case NodeType::kNode4: {
        auto *node_4 = reinterpret_cast<Node4_t *>(node);
        node_4->InsertRecord(key, payload);
        break;
      }
      case NodeType::kNode16: {
        auto *node_16 = reinterpret_cast<Node16_t *>(node);
        node_16->InsertRecord(key, payload);
        break;
      }
      case NodeType::kNode48: {
        auto *node_48 = reinterpret_cast<Node48_t *>(node);
        node_48->InsertRecord(key, payload);
        break;
      }
      case NodeType::kNode256: {
        auto *node_256 = reinterpret_cast<Node256_t *>(node);
        node_256->InsertRecord(key, payload);
        break;
      }
      default:
        assert(false);  // do nothing (codes do not reach here)
    }
  }

  /**
   * @brief Update a child node with a given key.
   *
   * @param node a target node.
   * @param key a partial key to be updated.
   * @param child a new child node.
   */
  static void
  UpdateChild(  //
      Node_t *node,
      const uint8_t key,
      Node_t *child)
  {
    switch (node->GetNodeType()) {
      case NodeType::kNode4: {
        auto *node_4 = reinterpret_cast<Node4_t *>(node);
        node_4->UpdateChild(key, child);
        break;
      }
      case NodeType::kNode16: {
        auto *node_16 = reinterpret_cast<Node16_t *>(node);
        node_16->UpdateChild(key, child);
        break;
      }
      case NodeType::kNode48: {
        auto *node_48 = reinterpret_cast<Node48_t *>(node);
        node_48->UpdateChild(key, child);
        break;
      }
      case NodeType::kNode256: {
        auto *node_256 = reinterpret_cast<Node256_t *>(node);
        node_256->UpdateChild(key, child);
        break;
      }
      default:
        assert(false);  // do nothing (codes do not reach here)
    }
  }

  /**
   * @brief Delete child nodes recursively.
   *
   * @param node a root node to be deleted.
   */
  static void
  DeleteChildren(Node_t *node)
  {
    switch (node->GetNodeType()) {
      case NodeType::kNode4: {
        auto *node_4 = reinterpret_cast<Node4_t *>(node);
        for (auto [key, container] : *node_4) {
          if (container.HasChild()) {              // NOLINT
            DeleteChildren(container.GetChild());  // NOLINT
          }
        }
        break;
      }
      case NodeType::kNode16: {
        auto *node_16 = reinterpret_cast<Node16_t *>(node);
        for (auto [key, container] : *node_16) {
          if (container.HasChild()) {              // NOLINT
            DeleteChildren(container.GetChild());  // NOLINT
          }
        }
        break;
      }
      case NodeType::kNode48: {
        auto *node_48 = reinterpret_cast<Node48_t *>(node);
        for (auto [key, container] : *node_48) {
          if (container.HasChild()) {              // NOLINT
            DeleteChildren(container.GetChild());  // NOLINT
          }
        }
        break;
      }
      case NodeType::kNode256: {
        auto *node_256 = reinterpret_cast<Node256_t *>(node);
        for (auto [key, container] : *node_256) {
          if (container.HasChild()) {              // NOLINT
            DeleteChildren(container.GetChild());  // NOLINT
          }
        }
        break;
      }
      default:
        assert(false);  // do nothing (codes do not reach here)
    }

    delete node;
  }

  /**
   * @brief Expand a given node to the upper capacity.
   *
   * @param stack a stack of traversed nodes.
   * @param key a binary key.
   * @return an expanded node.
   */
  auto
  ExpandNode(  //
      std::vector<std::pair<Node_t *, size_t>> &stack,
      const uint8_t *key)  //
      -> Node_t *
  {
    // create an expanded node
    auto *node = stack.back().first;
    Node_t *new_node{};
    switch (node->GetNodeType()) {
      case NodeType::kNode4: {
        const auto *node_4 = reinterpret_cast<const Node4_t *>(node);
        auto *node_16 = new Node16_t{node_4};
        new_node = reinterpret_cast<Node_t *>(node_16);
        break;
      }
      case NodeType::kNode16: {
        const auto *node_16 = reinterpret_cast<const Node16_t *>(node);
        auto *node_48 = new Node48_t{node_16};
        new_node = reinterpret_cast<Node_t *>(node_48);
        break;
      }
      case NodeType::kNode48: {
        const auto *node_48 = reinterpret_cast<const Node48_t *>(node);
        auto *node_256 = new Node256_t{node_48};
        new_node = reinterpret_cast<Node_t *>(node_256);
        break;
      }
      case NodeType::kNode256:
      default:
        assert(false);  // do nothing (codes do not reach here)
    }

    // apply the changes to the tree
    stack.pop_back();
    if (stack.empty()) {
      // the root node has been expanded
      root_ = new_node;
    } else {
      // update the parent node
      auto [parent, parent_offset] = stack.back();
      UpdateChild(parent, key[parent_offset + parent->GetPrefixLength()], new_node);
    }

    delete node;
    return new_node;
  }

  /**
   * @brief Shrink a given node to the lower capacity.
   *
   * @param stack a stack of traversed nodes.
   * @param key a binary key.
   */
  void
  ShrinkNode(  //
      std::vector<std::pair<Node_t *, size_t>> &stack,
      const uint8_t *key)
  {
    // create a shrinked node
    auto *node = stack.back().first;
    Node_t *new_node{nullptr};
    switch (node->GetNodeType()) {
      case NodeType::kNode4: {
        break;  // do nothing
      }
      case NodeType::kNode16: {
        const auto *node_16 = reinterpret_cast<const Node16_t *>(node);
        auto *node_4 = new Node4_t{node_16};
        new_node = reinterpret_cast<Node_t *>(node_4);
        break;
      }
      case NodeType::kNode48: {
        const auto *node_48 = reinterpret_cast<const Node48_t *>(node);
        auto *node_16 = new Node16_t{node_48};
        new_node = reinterpret_cast<Node_t *>(node_16);
        break;
      }
      case NodeType::kNode256: {
        const auto *node_256 = reinterpret_cast<const Node256_t *>(node);
        auto *node_48 = new Node48_t{node_256};
        new_node = reinterpret_cast<Node_t *>(node_48);
        break;
      }
      default:
        assert(false);  // do nothing (codes do not reach here)
    }

    // apply the changes to the tree
    stack.pop_back();
    if (stack.empty()) {
      if (new_node == nullptr) return;  // keep a root node even if it is empty

      // the root node has been shrinked
      root_ = new_node;
    } else {
      // update the parent node
      auto [parent, parent_offset] = stack.back();
      const auto parent_key = key[parent_offset + parent->GetPrefixLength()];

      // swap the old child for the new one
      UpdateChild(parent, parent_key, new_node);
      if (new_node == nullptr) {
        // the child node is empty, so it has been removed from the tree
        parent->AddDeletedCount(1);
        if (parent->CanShrink()) {
          ShrinkNode(stack, key);  // shrink the parent node recursively
        }
      }
    }

    delete node;
  }

  /*####################################################################################
   * Internal utilities
   *##################################################################################*/

  /**
   * @brief Create and insert new nodes for a given key/payload pair.
   *
   * @param stack a stack of traversed nodes.
   * @param key a binary key.
   * @param key_len the length of a key.
   * @param payload a payload to be inserted.
   */
  void
  InsertNewNodes(  //
      std::vector<std::pair<Node_t *, size_t>> &stack,
      const uint8_t *key,
      const size_t key_len,
      const Payload payload)
  {
    auto [node, offset] = stack.back();
    if (node == nullptr) {
      // the current node has the same prefix
      // create new nodes and insert it to the current node
      const auto partial_key = key[offset++];
      auto *new_node = Node4_t::CreateNodes(key, key_len, offset, payload);
      stack.pop_back();           // remove a dummy element
      node = stack.back().first;  // get the current node
      if (!node->HasCapacity()) {
        // the node is full, so swap to a new node with more capacity
        node = ExpandNode(stack, key);
        InsertRecord(node, partial_key, new_node);
        return;
      }

      // the node has free space, so check a deleted record before insertion
      auto *container = SearchContainer(node, partial_key);
      if (container == nullptr) {
        // there is no the same key, so insert a new record
        InsertRecord(node, partial_key, new_node);
        return;
      }

      // there is a deleted record, so reuse it
      node->AddDeletedCount(-1);
      *container = Container{new_node};
      return;
    }

    // the current node does not have the same prefix
    // create a new inner node with a partial-prefix key
    const auto match_len = node->GetMatchLengthWithPrefix(key, key_len, offset);
    auto *new_inner = new Node4_t{key, offset, match_len};

    // insert new inner/leaf nodes
    offset += match_len;
    const auto partial_key = key[offset++];
    auto *new_node = Node4_t::CreateNodes(key, key_len, offset, payload);
    new_inner->InsertRecord(partial_key, new_node);

    // insert the original inner node
    new_inner->InsertRecord(node->GetPrefixAt(match_len), node);
    node->ReducePrefix(match_len + 1);

    // update a child pointer in the parent node
    stack.pop_back();
    auto [parent, parent_offset] = stack.back();
    const auto parent_key = key[parent_offset + parent->GetPrefixLength()];
    UpdateChild(parent, parent_key, reinterpret_cast<Node_t *>(new_inner));
  }

  /**
   * @brief Search a leaf node by using a given key.
   *
   * Note that if there is no completely matched path with the given key, a returned
   * stack will contain only nodes with the same prefix as the given key.
   *
   * @param key a binary key.
   * @param key_len the length of a key.
   * @return a stack of traversed nodes with its offset.
   */
  auto
  SearchTargetNode(  //
      const uint8_t *key,
      const size_t key_len) const  //
      -> std::vector<std::pair<Node_t *, size_t>>
  {
    std::vector<std::pair<Node_t *, size_t>> stack{};
    stack.reserve(sizeof(Key));
    auto *node = root_;
    size_t offset = 0;
    stack.emplace_back(node, offset);

    while (node->CompressedKeyHasSamePrifixWith(key, key_len, offset)) {
      if (offset + 1 >= key_len) {
        // reach the leaf node for a give key
        stack.back().second = offset;
        break;
      }

      // go down to the next level
      const auto *container = SearchContainer(node, key[offset]);
      if (container == nullptr || !container->HasChild()) {
        stack.emplace_back(nullptr, offset);  // set a dummy pointer with offset
        break;
      }
      node = container->GetChild();
      ++offset;
      stack.emplace_back(node, offset);
    }

    return stack;
  }

  /*####################################################################################
   * Internal member variables
   *##################################################################################*/

  /// a root node.
  Node_t *root_{reinterpret_cast<Node_t *>(new Node4_t{})};
};

}  // namespace dbgroup::index::art

#endif  // ART_ART_HPP
