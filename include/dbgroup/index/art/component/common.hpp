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

// our libraries
#include <dbgroup/index/utility.hpp>

// local sources
#include "dbgroup/index/art/utility.hpp"

namespace dbgroup::index::art::component
{
/*############################################################################*
 * Internal types
 *############################################################################*/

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
 * Internal constants
 *############################################################################*/

/// @brief The number of bits for representing node levels.
constexpr size_t kLevelBitNum = 12;

/// @brief The maximum length of compressed prefixes embedded in node headers.
constexpr size_t kMaxPrefixLen = 7;

/// @brief The number of payload flags in each byte of bitmaps.
constexpr size_t kFlagNumPerByte = 8;

/*############################################################################*
 * Internal utility classes
 *############################################################################*/

/**
 * @brief A struct for representing embedded prefixes.
 *
 */
struct CompressedKey {
  /// @brief The length of this prefix.
  uint8_t length{0};

  /// @brief An actual prefix data.
  uint8_t key[kMaxPrefixLen]{};
};

/*############################################################################*
 * Internal utility functions
 *############################################################################*/

/**
 * @tparam T A target key class.
 * @return The maximum size for storing a given key class.
 */
template <class T>
constexpr auto
MaxKeySize() noexcept  //
    -> size_t
{
  return IsVarLenData<T>() ? kMaxVarKeySize : sizeof(T);
}

/**
 * @tparam T A target payload class.
 * @return The maximum size for storing a given payload class.
 */
template <class T>
constexpr auto
MaxPaySize() noexcept  //
    -> size_t
{
  return IsVarLenData<T>() ? kMaxVarPaySize : sizeof(T);
}

/**
 * @param rec_num The number of records in a node.
 * @return The number of bytes for a bitmap of payload flags.
 */
constexpr auto
GetFlagBytes(              //
    const size_t rec_num)  //
    -> size_t
{
  return (rec_num + kFlagNumPerByte - 1) / kFlagNumPerByte;
}

/**
 * @param flags A bitmap of payload flags.
 * @param pos The position of a word.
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

}  // namespace dbgroup::index::art::component

#endif  // ART_DBGROUP_INDEX_ART_COMPONENT_COMMON_HPP_
