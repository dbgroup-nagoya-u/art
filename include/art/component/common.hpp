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
 * @brief The type of nodes (the number of maximum records in each node).
 *
 */
enum NodeType : uint8_t {
  kNode4 = 3,
  kNode16 = 15,
  kNode48 = 47,
  kNode256 = 255,
};

enum BorderConstants : size_t {
  k4 = 4,
  k16 = 16,
  k48 = 48,
  k256 = 256,
};

/*######################################################################################
 * Global classes
 *####################################################################################*/

struct CompressedKey {
  uint8_t length{0};

  uint8_t key[7]{};  // NOLINT
};

}  // namespace dbgroup::index::art::component

#endif  // ART_COMPONENT_COMMON_HPP
