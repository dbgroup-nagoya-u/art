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

#ifndef ART_UTILITY_HPP
#define ART_UTILITY_HPP

#include <byteswap.h>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace dbgroup::index::art
{
// temp
using Key = uint64_t;
using Payload = uint64_t;

/*######################################################################################
 * Global enum and constants
 *####################################################################################*/

/**
 * @brief Return codes for indexes.
 *
 */
enum ReturnCode {
  kSuccess = 0,
  kKeyNotExist = -2,
  kKeyExist,
};

/// The maximum size of variable-length data.
constexpr size_t kMaxVarLenDataSize = ART_MAX_VARLEN_DATA_SIZE;

/*######################################################################################
 * Global utilities
 *####################################################################################*/

template <class Key>
inline auto
ConvertToBinaryKey(const Key &key)  //
    -> const uint8_t *
{
  if constexpr (std::is_array_v<Key> || std::is_pointer_v<Key>) {
    return reinterpret_cast<const uint8_t *>(key);
  } else {
    return reinterpret_cast<const uint8_t *>(&key);
  }
}

template <>
inline auto
ConvertToBinaryKey<uint64_t>(const Key &key)  //
    -> const uint8_t *
{
  thread_local uint64_t swapped{};
  swapped = bswap_64(key);
  return reinterpret_cast<const uint8_t *>(&swapped);
}

}  // namespace dbgroup::index::art

#endif  // ART_UTILITY_HPP
