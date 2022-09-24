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

#ifndef ART_COMPONENT_PAYLOAD_CONTAINER_HPP
#define ART_COMPONENT_PAYLOAD_CONTAINER_HPP

#include <optional>

// local sources
#include "common.hpp"

namespace dbgroup::index::art::component
{

class Node;

template <class Payload>
union PayloadContainer {
  constexpr PayloadContainer() : node_pointer_{nullptr} {}

  constexpr explicit PayloadContainer(void *node) : node_pointer_{node} {}

  constexpr explicit PayloadContainer(const Payload payload) : payload_{payload} {}

  [[nodiscard]] constexpr auto
  IsEmpty() const  //
      -> bool
  {
    return node_pointer_.IsEmpty();
  }

  [[nodiscard]] constexpr auto
  HasChild() const  //
      -> bool
  {
    return node_pointer_.HasChild();
  }

  [[nodiscard]] constexpr auto
  HasPayload() const  //
      -> bool
  {
    return node_pointer_.HasPayload();
  }

  [[nodiscard]] constexpr auto
  GetChild() const  //
      -> Node *
  {
    return node_pointer_.GetChild();
  }

  [[nodiscard]] constexpr auto
  GetPayload() const  //
      -> std::optional<Payload>
  {
    if (node_pointer_.HasPayload()) return payload_;
    return std::nullopt;
  }

  constexpr void
  SetPayload(const Payload payload)
  {
    payload_ = payload;
  }

  constexpr auto
  SetPayloadIfEmpty(const Payload payload)  //
      -> ReturnCode
  {
    if (node_pointer_.HasPayload()) return kKeyExist;
    payload_ = payload;
    return kSuccess;
  }

 private:
  class NodePointer
  {
   public:
    explicit constexpr NodePointer(const void *ptr)
        : pointer_{reinterpret_cast<uint64_t>(ptr)}, is_node_pointer_{1}
    {
    }

    constexpr NodePointer(const NodePointer &) = default;
    constexpr NodePointer(NodePointer &&) noexcept = default;

    constexpr auto operator=(const NodePointer &) -> NodePointer & = default;
    constexpr auto operator=(NodePointer &&) noexcept -> NodePointer & = default;

    ~NodePointer() = default;

    [[nodiscard]] constexpr auto
    IsEmpty() const  //
        -> bool
    {
      return is_node_pointer_ && pointer_ == 0;
    }

    [[nodiscard]] constexpr auto
    HasChild() const  //
        -> bool
    {
      return is_node_pointer_ && pointer_ > 0;
    }

    [[nodiscard]] constexpr auto
    HasPayload() const  //
        -> bool
    {
      return is_node_pointer_ == 0;
    }

    [[nodiscard]] constexpr auto
    GetChild() const  //
        -> Node *
    {
      return reinterpret_cast<Node *>(pointer_);
    }

   private:
    uint64_t pointer_ : 63;

    uint64_t is_node_pointer_ : 1;
  };

  NodePointer node_pointer_;

  Payload payload_;

  static_assert(sizeof(Payload) == sizeof(NodePointer));
};

}  // namespace dbgroup::index::art::component

#endif  // ART_COMPONENT_PAYLOAD_CONTAINER_HPP
