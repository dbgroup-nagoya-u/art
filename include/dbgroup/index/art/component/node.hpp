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

#ifndef ART_DBGROUP_INDEX_ART_COMPONENT_NODE_HPP_
#define ART_DBGROUP_INDEX_ART_COMPONENT_NODE_HPP_

// C++ standard libraries
#include <cstdint>

// local sources
#include "dbgroup/index/art/component/common.hpp"
#include "dbgroup/index/art/component/node_16.hpp"
#include "dbgroup/index/art/component/node_256.hpp"
#include "dbgroup/index/art/component/node_4.hpp"
#include "dbgroup/index/art/component/node_48.hpp"
#include "dbgroup/index/art/component/node_header.hpp"

namespace dbgroup::index::art::component
{
/*############################################################################*
 * Utilities dispatched to each node type
 *############################################################################*/

template <class Payload>
template <class Func>
auto
NodeHeader<Payload>::Visit(  //
    const Func& func)        //
    -> decltype(auto)
{
  switch (GetNodeType()) {
    case kNode4:
      return func(static_cast<Node4<Payload>*>(this));
    case kNode16:
      return func(static_cast<Node16<Payload>*>(this));
    case kNode48:
      return func(static_cast<Node48<Payload>*>(this));
    case kNode256:
    default:  // node types are represented by two bits
      return func(static_cast<Node256<Payload>*>(this));
  }
}

template <class Payload>
auto
NodeHeader<Payload>::SearchContainer(  //
    const uint8_t partial_key)         //
    -> Container*
{
  return Visit([&](auto* n) { return n->SearchContainer(partial_key); });
}

template <class Payload>
template <class T>
void
NodeHeader<Payload>::InsertRecord(  //
    const uint8_t key,
    const T payload)
{
  Visit([&](auto* n) { n->InsertRecord(key, payload); });
}

template <class Payload>
void
NodeHeader<Payload>::UpdateChild(  //
    const uint8_t key,
    NodeHeader* child)
{
  Visit([&](auto* n) { n->UpdateChild(key, child); });
}

template <class Payload>
auto
NodeHeader<Payload>::Expand()  //
    -> NodeHeader*
{
  return Visit([](auto* n) { return n->Expand(); });
}

template <class Payload>
auto
NodeHeader<Payload>::Shrink()  //
    -> NodeHeader*
{
  return Visit([](auto* n) { return n->Shrink(); });
}

}  // namespace dbgroup::index::art::component

#endif  // ART_DBGROUP_INDEX_ART_COMPONENT_NODE_HPP_
