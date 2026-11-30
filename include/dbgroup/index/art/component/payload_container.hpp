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

#ifndef ART_DBGROUP_INDEX_ART_COMPONENT_PAYLOAD_CONTAINER_HPP_
#define ART_DBGROUP_INDEX_ART_COMPONENT_PAYLOAD_CONTAINER_HPP_

// C++ standard libraries
#include <cassert>
#include <cstdint>
#include <optional>

// local sources
#include "dbgroup/index/art/component/common.hpp"

namespace dbgroup::index::art::component
{

/// forward declaration for reinterpret_cast.
template <class Payload>
class NodeHeader;

/**
 * @brief A union for representing embedded node pointers and payloads.
 *
 * @tparam Payload a class of payloads to be embedded.
 */
template <class Payload>
union PayloadContainer {
  /*##########################################################################*
   * Type aliases
   *##########################################################################*/

  using Node = NodeHeader<Payload>;

  /*##########################################################################*
   * Public constructors
   *##########################################################################*/

  /**
   * @brief Create an empty container.
   *
   */
  constexpr PayloadContainer()
      : node_pointer_{nullptr}
  {
  }

  /**
   * @brief Create a container with a node pointer.
   *
   * @param node a node pointer to be embedded.
   */
  constexpr explicit PayloadContainer(  //
      void* node)
      : node_pointer_{node}
  {
  }

  /**
   * @brief Create a container with a payload.
   *
   * @param payload a payload to be embedded.
   */
  constexpr explicit PayloadContainer(  //
      const Payload payload)
      : payload_{payload}
  {
  }

  /*##########################################################################*
   * Public getters
   *##########################################################################*/

  /**
   * @retval true if this object does not have any values.
   * @retval false otherwise.
   */
  [[nodiscard]]
  constexpr auto
  IsEmpty() const  //
      -> bool
  {
    return node_pointer_.IsEmpty();
  }

  /**
   * @retval true if this object contains a node pointer.
   * @retval false otherwise.
   */
  [[nodiscard]]
  constexpr auto
  HasChild() const  //
      -> bool
  {
    return node_pointer_.HasChild();
  }

  /**
   * @retval true if this object contains a payload.
   * @retval false otherwise.
   */
  [[nodiscard]]
  constexpr auto
  HasPayload() const  //
      -> bool
  {
    return node_pointer_.HasPayload();
  }

  /**
   * @return the pointer of a certain node in this object.
   */
  [[nodiscard]]
  constexpr auto
  GetChild() const  //
      -> Node*
  {
    return node_pointer_.GetChild();
  }

  /**
   * @retval an embedded payload if this object contains it.
   * @retval std::nullopt otherwise.
   */
  [[nodiscard]]
  constexpr auto
  GetPayload() const  //
      -> std::optional<Payload>
  {
    if (node_pointer_.HasPayload()) return payload_;
    return std::nullopt;
  }

  /*##########################################################################*
   * Public setters
   *##########################################################################*/

  /**
   * @brief Set a given payload.
   *
   * @param payload a payload to be embedded.
   */
  constexpr void
  SetPayload(  //
      const Payload payload)
  {
    payload_ = payload;
  }

  /**
   * @brief Set a given payload if this object has no values.
   *
   * @param payload a payload to be embedded.
   * @retval kSuccess if the payload has been embedded.
   * @retval kKeyExist otherwise.
   */
  constexpr auto
  SetPayloadIfEmpty(          //
      const Payload payload)  //
      -> ReturnCode
  {
    if (node_pointer_.HasPayload()) return kKeyExist;
    payload_ = payload;
    return kSuccess;
  }

  /**
   * @brief Set a given payload if this object has any values.
   *
   * @param payload a payload to be embedded.
   * @retval kSuccess if the payload has been embedded.
   * @retval kKeyNotExist otherwise.
   */
  constexpr auto
  UpdatePayloadIfExist(       //
      const Payload payload)  //
      -> ReturnCode
  {
    if (!node_pointer_.HasPayload()) return kKeyNotExist;
    payload_ = payload;
    return kSuccess;
  }

 private:
  /*##########################################################################*
   * Internal classes
   *##########################################################################*/

  /**
   * @brief A class to represent pointers of nodes with flags.
   *
   */
  class NodePointer
  {
   public:
    /*########################################################################*
     * Public constructors and assignment operators
     *########################################################################*/

    /**
     * @brief Create a new node pointer object with a pointer flag.
     *
     * @param ptr a node pointer to be retained.
     */
    explicit constexpr NodePointer(  //
        const void* ptr)
        : pointer_{reinterpret_cast<uint64_t>(ptr)}
    {
    }

    constexpr NodePointer(const NodePointer&) = default;
    constexpr NodePointer(NodePointer&&) noexcept = default;

    constexpr auto operator=(const NodePointer&) -> NodePointer& = default;
    constexpr auto operator=(NodePointer&&) noexcept -> NodePointer& = default;

    /*########################################################################*
     * Public destructors
     *########################################################################*/

    ~NodePointer() = default;

    /*########################################################################*
     * Public getters
     *########################################################################*/

    /**
     * @retval true if this object does not have any values.
     * @retval false otherwise.
     */
    [[nodiscard]]
    constexpr auto
    IsEmpty() const  //
        -> bool
    {
      return is_node_pointer_ && pointer_ == 0;
    }

    /**
     * @retval true if this object contains a node pointer.
     * @retval false otherwise.
     */
    [[nodiscard]]
    constexpr auto
    HasChild() const  //
        -> bool
    {
      return is_node_pointer_ && pointer_ > 0;
    }

    /**
     * @retval true if this object contains a payload.
     * @retval false otherwise.
     */
    [[nodiscard]]
    constexpr auto
    HasPayload() const  //
        -> bool
    {
      return is_node_pointer_ == 0;
    }

    /**
     * @return the pointer of a certain node in this object.
     */
    [[nodiscard]]
    constexpr auto
    GetChild() const  //
        -> Node*
    {
      return reinterpret_cast<Node*>(pointer_);
    }

   private:
    /*########################################################################*
     * Internal member variables
     *########################################################################*/

    /// an actual node address if exist.
    uint64_t pointer_ : 63;

    /// a flag for indicating node pointers.
    uint64_t is_node_pointer_ : 1 {1};
  };

  /*##########################################################################*
   * Static assertions
   *##########################################################################*/

  /// payloads and node pointers must be represented by the same size (i.e., 8bytes).
  static_assert(sizeof(Payload) == sizeof(NodePointer));

  /*##########################################################################*
   * Internal union types
   *##########################################################################*/

  /// a node pointer with a flag for distinguishing a contained value.
  NodePointer node_pointer_;

  /// an embedded payload.
  Payload payload_;
};

}  // namespace dbgroup::index::art::component

#endif  // ART_DBGROUP_INDEX_ART_COMPONENT_PAYLOAD_CONTAINER_HPP_
