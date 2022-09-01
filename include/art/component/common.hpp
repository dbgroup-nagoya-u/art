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
  k4,
  k16,
  k48,
  k256,
};

/*######################################################################################
 * Global utility classes
 *####################################################################################*/

class NodePointer
{
 public:
 private:
  uint64_t is_node_pointer_ : 1;

  uint64_t pointer_ : 63;
};

template <class Payload>
union PayloadContainer {
  NodePointer node_pointer;

  Payload payload;

  static_assert(sizeof(Payload) == sizeof(NodePointer));
};

}  // namespace dbgroup::index::art::component

#endif  // ART_COMPONENT_COMMON_HPP
