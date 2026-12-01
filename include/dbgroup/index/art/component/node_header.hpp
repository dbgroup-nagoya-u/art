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
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

// local sources
#include "dbgroup/index/art/component/common.hpp"
#include "dbgroup/index/art/component/payload_container.hpp"

namespace dbgroup::index::art::component
{

/**
 * @brief A class for representing the common header of ART nodes.
 *
 * @tparam Payload a payload class to be retained.
 * @note All the node types (i.e., Node4/16/48/256) inherit this class, and
 * traversal code accesses each node through this class. The actual node type
 * is identified by `GetNodeType()`.
 */
template <class Payload>
class NodeHeader
{
 public:
  /*##########################################################################*
   * Type aliases
   *##########################################################################*/

  using Container = PayloadContainer<Payload>;

  /*##########################################################################*
   * Public constructors and assignment operators
   *##########################################################################*/

  /**
   * @brief Create an empty Node4 header.
   *
   */
  constexpr NodeHeader()
      : node_type_{kNode4}
      , is_removed_{0}
      , record_count_{0}
      , deleted_count_{0}
      , level_{0}
  {
  }

  /**
   * @brief Create an expanded node header.
   *
   * @param type the expanded node type.
   * @param orig_node a node pointer before expansion.
   */
  constexpr NodeHeader(  //
      const NodeType type,
      const NodeHeader* orig_node)
      : node_type_{type}
      , is_removed_{0}
      , record_count_{0}
      , deleted_count_{0}
      , level_{orig_node->level_}
      , prefix_{orig_node->prefix_}
      , payload_{orig_node->payload_}
  {
  }

  /**
   * @brief Create a Node4 header with a given prefix.
   *
   * @param key an original key.
   * @param offset an offset to a prefix.
   * @param match_len the length of a prefix.
   */
  NodeHeader(  //
      const uint8_t* key,
      const size_t offset,
      const size_t match_len)
      : node_type_{kNode4}
      , is_removed_{0}
      , record_count_{0}
      , deleted_count_{0}
      , level_{static_cast<uint32_t>(offset) + static_cast<uint32_t>(match_len)}
  {
    // set a key prefix
    prefix_.length = match_len;
    std::memcpy(prefix_.key, &(key[offset]), match_len);
  }

  NodeHeader(const NodeHeader&) = default;
  NodeHeader(NodeHeader&&) noexcept = default;

  auto operator=(const NodeHeader&) -> NodeHeader& = default;
  auto operator=(NodeHeader&&) noexcept -> NodeHeader& = default;

  /*##########################################################################*
   * Public getters
   *##########################################################################*/

  /**
   * @retval true if this node has free space for a new record.
   * @retval false otherwise.
   */
  [[nodiscard]]
  constexpr auto
  HasCapacity() const  //
      -> bool
  {
    switch (GetNodeType()) {
      case kNode4:
        return record_count_ < k4;
      case kNode16:
        return record_count_ < k16;
      case kNode48:
        return record_count_ < k48;
      case kNode256:
      default:
        return record_count_ < k256;
    }
  }

  /**
   * @retval true if this node can shrink to a smaller one.
   * @retval false otherwise.
   */
  [[nodiscard]]
  constexpr auto
  CanShrink() const  //
      -> bool
  {
    const size_t actual_rec_count = record_count_ - deleted_count_;
    switch (GetNodeType()) {
      case kNode4:
        return actual_rec_count == 0;
      case kNode16:
        return actual_rec_count <= k4;
      case kNode48:
        return actual_rec_count <= k16;
      case kNode256:
      default:
        return actual_rec_count <= k48;
    }
  }

  /**
   * @param key a key to be compared.
   * @param key_len the length of the given key.
   * @retval a negative value if the compressed key is smaller than the given key.
   * @retval a positive value if the compressed key is larger than the given key.
   * @retval zero otherwise.
   */
  [[nodiscard]]
  constexpr auto
  PrefixCmp(  //
      const uint8_t* key,
      const size_t key_len) const  //
      -> int
  {
    if (prefix_.length == 0) return 0;

    const auto offset = level_ - prefix_.length;
    const auto suffix_len = key_len - offset;
    const auto comp_len = (prefix_.length < suffix_len) ? prefix_.length : suffix_len;
    return std::memcmp(prefix_.key, &(key[offset]), comp_len);
  }

  /**
   * @return a node type (kNode4/16/48/256).
   */
  [[nodiscard]]
  constexpr auto
  GetNodeType() const  //
      -> NodeType
  {
    return static_cast<NodeType>(node_type_);
  }

  /**
   * @return the number of records in this node (includes deleted ones).
   */
  [[nodiscard]]
  constexpr auto
  GetRecordCount() const  //
      -> size_t
  {
    return record_count_;
  }

  /**
   * @return the number of records in this node (includes deleted ones).
   */
  [[nodiscard]]
  constexpr auto
  GetLevel() const  //
      -> size_t
  {
    return level_;
  }

  /**
   * @return the length of a prefix-key.
   */
  [[nodiscard]]
  constexpr auto
  GetPrefixLength() const  //
      -> size_t
  {
    return prefix_.length;
  }

  /**
   * @param pos the position to be extracted.
   * @return a partial prefix-key.
   */
  [[nodiscard]]
  constexpr auto
  GetPrefixAt(                 //
      const size_t pos) const  //
      -> uint8_t
  {
    return prefix_.key[pos];
  }

  /**
   * @return the embedded container in a header.
   */
  [[nodiscard]]
  constexpr auto
  GetContainer() const  //
      -> Container
  {
    return payload_;
  }

  /**
   * @retval an embedded payload if exist.
   * @retval std::nullopt otherwise.
   */
  [[nodiscard]]
  constexpr auto
  GetPayload() const  //
      -> std::optional<Payload>
  {
    return payload_.GetPayload();
  }

  /*##########################################################################*
   * Public setters
   *##########################################################################*/

  /**
   * @brief Increment the number of records in this node.
   *
   */
  constexpr void
  AddDeletedCount(  //
      const int64_t diff)
  {
    deleted_count_ += diff;
  }

  /**
   * @brief Reduce the prefix-key.
   *
   * @param reduce_len the length of reduction.
   */
  void
  ReducePrefix(  //
      const size_t reduce_len)
  {
    prefix_.length -= reduce_len;
    std::memmove(&(prefix_.key[0]), &(prefix_.key[reduce_len]), prefix_.length);
  }

  /**
   * @brief Set a given payload into this header.
   *
   * @param payload a payload to be embedded.
   */
  constexpr void
  SetPayload(  //
      const Payload payload)
  {
    payload_.SetPayload(payload);
  }

  /**
   * @brief Set a given payload if this header does not have any values.
   *
   * @param payload a payload to be embedded.
   * @retval kSuccess if the payload has been embedded.
   * @retval kKeyExist otherwise.
   */
  constexpr auto
  SetPayloadIfEmpty(          //
      const Payload payload)  //
      -> ReturnCode
  {
    return payload_.SetPayloadIfEmpty(payload);
  }

  /**
   * @brief Set a given payload if this header has any values.
   *
   * @param payload a payload to be embedded.
   * @retval kSuccess if the payload has been embedded.
   * @retval kKeyNotExist otherwise.
   */
  constexpr auto
  UpdatePayloadIfExist(       //
      const Payload payload)  //
      -> ReturnCode
  {
    return payload_.UpdatePayloadIfExist(payload);
  }

  /**
   * @retval kSuccess if the payload has been deleted.
   * @retval kKeyNotExist otherwise.
   */
  constexpr auto
  DeletePayloadIfExist()  //
      -> ReturnCode
  {
    if (payload_.IsEmpty()) return kKeyNotExist;  // NOLINT
    payload_ = Container{};
    return kSuccess;
  }

  /*##########################################################################*
   * Public utilities
   *##########################################################################*/

  /**
   * @brief Check a given key and the embedded key have the same prefix.
   *
   * Note that a given offset is incremented if the keys have the same prefix.
   *
   * @param key an original key.
   * @param key_len the length of the key.
   * @param offset an offset to the start position.
   * @retval true if the keys have the same prefix.
   * @retval false otherwise.
   */
  auto
  HasSamePrifixWith(  //
      const uint8_t* key,
      const size_t key_len,
      int64_t& offset) const  //
      -> bool
  {
    if (key_len - offset >= prefix_.length
        && std::memcmp(&(key[offset]), prefix_.key, prefix_.length) == 0) {
      // the prefix of a given key matches a commpressed key
      offset += prefix_.length;
      return true;
    }
    return false;
  }

  /**
   * @param key an original key.
   * @param key_len the length of the key.
   * @param offset an offset to the start position.
   * @return the matching length of a given key and the embedded key.
   */
  constexpr auto
  GetMatchLengthWithPrefix(  //
      const uint8_t* key,
      const size_t key_len,
      size_t offset) const  //
      -> size_t
  {
    const auto suf_key_len = key_len - offset - 1;
    const auto check_len = (suf_key_len < prefix_.length) ? suf_key_len : prefix_.length;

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
   * @param key a target key region.
   * @param offset an offset value for indicating the begin position.
   */
  void
  CopyPrefixTo(  //
      uint8_t* key,
      int64_t& offset)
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
   * @brief Call a given function with this node casted to its actual type.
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
   * @param partial_key a search key.
   * @retval a container address if this node includes the given key.
   * @retval nullptr otherwise.
   */
  auto SearchContainer(     //
      uint8_t partial_key)  //
      -> Container*;

  /**
   * @brief Insert a given key and payload pair to this node.
   *
   * Note that this function does not check key's uniqueness.
   *
   * @tparam T a target class (NodeHeader * or Payload).
   * @param key a partial key to be inserted.
   * @param payload a payload to be inserted.
   */
  template <class T>
  void InsertRecord(  //
      uint8_t key,
      T payload);

  /**
   * @brief Update a child node with a given key.
   *
   * @param key a partial key to be updated.
   * @param child a new child node.
   */
  void UpdateChild(  //
      uint8_t key,
      NodeHeader* child);

  /**
   * @brief Expand this node to a larger capacity.
   *
   * @return an expanded node.
   */
  auto Expand()  //
      -> NodeHeader*;

  /**
   * @brief Shrink this node to a smaller capacity.
   *
   * @retval a shrinked node.
   * @retval nullptr if this node is Node4.
   */
  auto Shrink()  //
      -> NodeHeader*;

  /**
   * @brief Release a given node as its actual type.
   *
   * @param node a node to be released.
   */
  static void Delete(  //
      NodeHeader* node);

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
  constexpr void
  AddRecordCount()
  {
    ++record_count_;
  }

 private:
  /*##########################################################################*
   * Internal member variables
   *##########################################################################*/

  /// the type of this node.
  uint32_t node_type_ : 2;

  /// a flag for indicating this node has been removed.
  uint32_t is_removed_ : 1;

  /// the number of records (includes deleted ones) in this node.
  uint32_t record_count_ : 9;

  /// the number of deleted records.
  uint32_t deleted_count_ : 8;

  /// the level of this node in an entire tree.
  uint32_t level_ : kLevelBitNum;

  uint64_t : 0;  // lock region.

  /// a compressed key.
  CompressedKey prefix_{};

  /// an embedded payload.
  Container payload_{};
};

}  // namespace dbgroup::index::art::component

#endif  // ART_DBGROUP_INDEX_ART_COMPONENT_NODE_HEADER_HPP_
