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

#ifndef ART_DBGROUP_INDEX_ART_COMPONENT_COMMON_HPP_
#define ART_DBGROUP_INDEX_ART_COMPONENT_COMMON_HPP_

// C++ standard libraries
#include <cstddef>
#include <cstdint>

namespace dbgroup::index::art::component
{
/*############################################################################*
 * Global enum and constants
 *############################################################################*/

/**
 * @brief Return codes for internal operations.
 *
 */
enum ReturnCode {
  kSuccess = 0,
  kKeyNotExist = -2,
  kKeyExist,
};

/// @brief The number of bits for representing node levels.
constexpr size_t kLevelBitNum = 12;

/// @brief The maximum length of compressed prefixes embedded in node headers.
constexpr size_t kMaxPrefixLen = 7;

/**
 * @brief The type of nodes.
 *
 */
enum NodeType : uint32_t {
  kNode4,
  kNode16,
  kNode48,
  kNode256,
};

/**
 * @brief The maximum capacities of each node type.
 *
 */
enum BorderConstants : size_t {
  k4 = 4,
  k16 = 16,
  k48 = 48,
  k256 = 256,
};

/*############################################################################*
 * Global constants and utilities for payload flags
 *############################################################################*/

/// @brief The number of payload flags in each byte of bitmaps.
constexpr size_t kFlagNumPerByte = 8;

/**
 * @param rec_num the number of records in a node.
 * @return the number of bytes for a bitmap of payload flags.
 */
constexpr auto
GetFlagBytes(              //
    const size_t rec_num)  //
    -> size_t
{
  return (rec_num + kFlagNumPerByte - 1) / kFlagNumPerByte;
}

/**
 * @param flags a bitmap of payload flags.
 * @param pos the position of a word.
 * @retval true if the word is a payload.
 * @retval false otherwise.
 */
constexpr auto
HasPayloadAt(  //
    const uint8_t* flags,
    const size_t pos)  //
    -> bool
{
  const auto flag_byte = static_cast<uint32_t>(flags[pos / kFlagNumPerByte]);
  return ((flag_byte >> (pos % kFlagNumPerByte)) & 1U) != 0;
}

/*############################################################################*
 * Global classes
 *############################################################################*/

/**
 * @brief A struct for representing embedded prefixes.
 *
 */
struct CompressedKey {
  /// the length of this prefix.
  uint8_t length{0};

  /// an actual prefix data.
  uint8_t key[kMaxPrefixLen]{};
};

}  // namespace dbgroup::index::art::component

#endif  // ART_DBGROUP_INDEX_ART_COMPONENT_COMMON_HPP_
