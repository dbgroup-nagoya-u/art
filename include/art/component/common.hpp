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

#ifndef ART_COMPONENT_COMMON_HPP
#define ART_COMPONENT_COMMON_HPP

#include <byteswap.h>

// local sources
#include "art/utility.hpp"

namespace dbgroup::index::art::component
{
/*######################################################################################
 * Global enum and constants
 *####################################################################################*/

/**
 * @brief The type of nodes (the number of maximum records in each node).
 *
 */
enum NodeType : uint8_t {
  k4 = 3,
  k16 = 15,
  k48 = 47,
  k256 = 255,
};

/*######################################################################################
 * Global classes
 *####################################################################################*/

struct CompressedKey {
  uint8_t length{0};

  uint8_t key[7]{};
};

/*######################################################################################
 * Global utilities
 *####################################################################################*/

template <class Key>
auto
ConvertToBinaryKey(const Key &key)  //
    -> uint8_t *
{
  return &key;
}

template <>
auto
ConvertToBinaryKey<uint64_t>(const Key &key)  //
    -> uint8_t *
{
  thread_local uint64_t swapped{};
  swapped = bswap_64(key);
  return reinterpret_cast<uint8_t *>(&swapped);
}

}  // namespace dbgroup::index::art::component

#endif  // ART_COMPONENT_COMMON_HPP
