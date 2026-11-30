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
#include <dbgroup/constants.hpp>
#include <dbgroup/index/utility.hpp>

// local sources
#include "dbgroup/index/art/utility.hpp"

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
  uint8_t key[7]{};  // NOLINT
};

}  // namespace dbgroup::index::art::component

#endif  // ART_DBGROUP_INDEX_ART_COMPONENT_COMMON_HPP_
