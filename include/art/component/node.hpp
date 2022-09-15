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

#ifndef ART_COMPONENT_NODE_HPP
#define ART_COMPONENT_NODE_HPP

#include "common.hpp"

namespace dbgroup::index::art::component
{

class Node
{
 public:
  /*####################################################################################
   * Type aliases
   *##################################################################################*/

  using Container = PayloadContainer<Payload>;

  /*####################################################################################
   * Public constructors and assignment operators
   *##################################################################################*/

  Node() {}

  /*####################################################################################
   * Public destructors
   *##################################################################################*/

  ~Node() = default;

  /*####################################################################################
   * Public utilities
   *##################################################################################*/

  constexpr auto
  HasCapacity() const  //
      -> bool
  {
    return record_count_ <= node_type_;
  }

  auto
  CompressedKeyHasSamePrifixWith(  //
      const uint8_t *key,
      const size_t key_len,
      size_t &offset) const  //
      -> bool
  {
    if (key_len - offset >= prefix_.length
        && memcmp(&(key[offset]), prefix_.key, prefix_.length) == 0) {
      // the prefix of a given key matches a commpressed key
      offset += prefix_.length;
      return true;
    }
    return false;
  }

  constexpr auto
  GetNodeType() const  //
      -> NodeType
  {
    return node_type_;
  }

  constexpr auto
  GetPrefixLength() const  //
      -> size_t
  {
    return prefix_.length;
  }

  constexpr auto
  GetPrefixAt(const size_t pos) const  //
      -> uint8_t
  {
    return prefix_.key[pos];
  }

  constexpr auto
  GetPayload() const  //
      -> std::optional<Payload>
  {
    return payload_.GetPayload();
  }

  constexpr auto
  GetMatchLengthWithPrefix(  //
      const uint8_t *key,
      const size_t key_len,
      size_t offset) const  //
      -> size_t
  {
    const auto suf_key_len = key_len - offset;
    const auto check_len = (suf_key_len < prefix_.length) ? suf_key_len : prefix_.length;

    size_t match_len = 0;
    while (match_len < check_len && key[offset] == prefix_.key[match_len]) {
      ++match_len;
      ++offset;
    }

    return match_len;
  }

  void
  ReducePrefix(const size_t reduce_len)
  {
    prefix_.length -= reduce_len;
    memmove(&(prefix_.key[0]), &(prefix_.key[reduce_len]), prefix_.length);
  }

  constexpr void
  SetPayload(const Payload payload)
  {
    payload_.SetPayload(payload);
  }

  constexpr auto
  SetPayloadIfEmpty(const Payload payload)  //
      -> ReturnCode
  {
    return payload_.SetPayloadIfEmpty(payload);
  }

 private:
  /*####################################################################################
   * Internal member variables
   *##################################################################################*/

  /// the type of this node.
  NodeType node_type_{};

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
};

}  // namespace dbgroup::index::art::component

#endif  // ART_COMPONENT_NODE_HPP
