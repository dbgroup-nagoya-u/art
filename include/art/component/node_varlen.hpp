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

#ifndef ART_COMPONENT_NODE_VARLEN_HPP
#define ART_COMPONENT_NODE_VARLEN_HPP

#include "common.hpp"

namespace dbgroup::index::art::component
{

class Node
{
 public:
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

  auto
  SearchPayload(  //
      const uint8_t *key,
      const size_t key_len,
      size_t &offset,
      PayloadContainer<uint64_t> &payload)  //
      -> ReturnCode
  {
    // check a compressed key and move offset
    if (key_len - offset <= compressed_key_len_
        || memcmp(&(key[offset]), compressed_key_, compressed_key_len_) != 0) {
      // the prefix of a given key does not match a commpressed key
      return kKeyNotExist;
    }
    offset += compressed_key_len_;

    // perform sequential search
    const auto partial_key = key[offset];
    for (size_t i = 0; i < record_count_; ++i) {
      if (keys_[i] == partial_key) {
        payload = payloads_[i];
        return kKeyExist;
      }
    }
    return kKeyNotExist;
  }

 private:
  /*####################################################################################
   * Internal member variables
   *##################################################################################*/

  NodeType node_type_ : 2;

  uint8_t compressed_key_len_ : 4;

  std::byte compressed_key_[8]{};

  uint8_t record_count_{0};

  uint8_t keys_[4]{};

  PayloadContainer<uint64_t> payloads_[4]{};
};

static_assert(sizeof(Node) == 48);

}  // namespace dbgroup::index::art::component

#endif  // ART_COMPONENT_NODE_VARLEN_HPP
