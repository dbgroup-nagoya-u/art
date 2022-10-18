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

// local sources
#include "art/utility.hpp"

namespace dbgroup::index::art::component
{
/*######################################################################################
 * Global enum and constants
 *####################################################################################*/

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

#ifdef ART_HAS_SSE2
/// a flag for indicating this machine can use SSE2 instructions.
constexpr bool kHasSSE2 = true;
#elif
/// a flag for indicating this machine can use SSE2 instructions.
constexpr bool kHasSSE2 = false;
#endif

/*######################################################################################
 * Global classes
 *####################################################################################*/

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

#endif  // ART_COMPONENT_COMMON_HPP
