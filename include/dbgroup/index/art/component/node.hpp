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
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <new>
#include <type_traits>
#include <utility>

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
NodeHeader<Payload>::SearchRecord(  //
    const uint8_t partial_key)      //
    -> RecordRef
{
  return Visit([&](auto* n) { return n->SearchRecord(partial_key); });
}

template <class Payload>
template <class T>
void
NodeHeader<Payload>::InsertRecord(  //
    const uint8_t key,
    const T& payload)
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

template <class Payload>
void
NodeHeader<Payload>::Delete(  //
    NodeHeader* node)
{
  node->Visit([](auto* n) { delete n; });
}

/*############################################################################*
 * Iterators dispatched to each node type
 *############################################################################*/

/**
 * @brief A class for iterating the records in a node of any type.
 *
 * This class holds the iterator of the actual node type in its internal buffer,
 * and casts the buffer by the type tag of the node to dispatch operations.
 *
 * @tparam Payload A payload class to be retained.
 */
template <class Payload>
class NodeIterator
{
  /*##########################################################################*
   * Type aliases
   *##########################################################################*/

  using Record_t = typename NodeHeader<Payload>::Record;
  using Node_t = NodeHeader<Payload>;
  using Iter4_t = typename Node4<Payload>::Iterator;
  using Iter16_t = typename Node16<Payload>::Iterator;
  using Iter48_t = typename Node48<Payload>::Iterator;
  using Iter256_t = typename Node256<Payload>::Iterator;

 public:
  /*##########################################################################*
   * Public constructors and assignment operators
   *##########################################################################*/

  /**
   * @brief Create an empty (indicating a header position) iterator.
   *
   * @param node A node to be scanned.
   */
  explicit NodeIterator(  //
      Node_t* node)
      : node_{node}
  {
    node_->Visit([&](auto* n) { Construct(n, n); });
  }

  /**
   * @brief Create a new iterator.
   *
   * @param node A node to be scanned.
   * @param pos An initial position of this iterator.
   */
  NodeIterator(  //
      Node_t* node,
      const size_t pos)
      : node_{node}
  {
    node_->Visit([&](auto* n) { Construct(n, n, pos); });
  }

  /**
   * @brief Create a new iterator.
   *
   * @param node A node to be scanned.
   * @param partial_key A search key for indicating a begin position.
   * @param closed A flag for indicating a closed-interval.
   */
  NodeIterator(  //
      Node_t* node,
      const uint8_t partial_key,
      const bool closed)
      : node_{node}
  {
    node_->Visit([&](auto* n) { Construct(n, n, partial_key, closed); });
  }

  NodeIterator(  //
      NodeIterator&& obj) noexcept
      : node_{obj.node_}
  {
    node_->Visit([&](auto* n) { Construct(n, std::move(obj.GetIter(n))); });
  }

  auto
  operator=(  //
      NodeIterator&& obj) noexcept -> NodeIterator&
  {
    if (this == &obj) return *this;

    // the old iterator is trivially destructible, so just overwrite it
    node_ = obj.node_;
    node_->Visit([&](auto* n) { Construct(n, std::move(obj.GetIter(n))); });
    return *this;
  }

  // forbid copying
  NodeIterator(const NodeIterator&) = delete;
  auto operator=(const NodeIterator&) -> NodeIterator& = delete;

  /*##########################################################################*
   * Public destructors
   *##########################################################################*/

  ~NodeIterator() = default;

  /*##########################################################################*
   * Public operators
   *##########################################################################*/

  /**
   * @return A forwarded iterator.
   */
  auto
  operator++()  //
      -> NodeIterator&
  {
    node_->Visit([&](auto* n) { ++GetIter(n); });
    return *this;
  }

  /**
   * @retval 1st: A partial key of a current position.
   * @retval 2nd: A copy of a corresponding record.
   */
  auto
  operator*() const  //
      -> std::pair<uint8_t, Record_t>
  {
    return node_->Visit([&](auto* n) { return *GetIter(n); });
  }

  /*##########################################################################*
   * Public APIs
   *##########################################################################*/

  /**
   * @return A node to be scanned.
   */
  [[nodiscard]]
  constexpr auto
  GetNode() const  //
      -> Node_t*
  {
    return node_;
  }

  /**
   * @retval true if the iterator indicates a header.
   * @retval false otherwise.
   */
  [[nodiscard]]
  auto
  IsEmpty() const  //
      -> bool
  {
    return node_->Visit([&](auto* n) { return GetIter(n).IsEmpty(); });
  }

  /**
   * @retval true if the iterator reaches its end position.
   * @retval false otherwise.
   */
  [[nodiscard]]
  auto
  IsEnd() const  //
      -> bool
  {
    return node_->Visit([&](auto* n) { return GetIter(n).IsEnd(); });
  }

 private:
  /*##########################################################################*
   * Internal constants
   *##########################################################################*/

  /// @brief The size of a buffer for retaining any type of iterators.
  static constexpr size_t kBufSize =
      std::max({sizeof(Iter4_t), sizeof(Iter16_t), sizeof(Iter48_t), sizeof(Iter256_t)});

  /// @brief The alignment of a buffer for retaining any type of iterators.
  static constexpr size_t kBufAlign =
      std::max({alignof(Iter4_t), alignof(Iter16_t), alignof(Iter48_t), alignof(Iter256_t)});

  /*##########################################################################*
   * Internal utilities
   *##########################################################################*/

  /**
   * @brief Construct the iterator of a given node type in the internal buffer.
   *
   * @tparam Node A class of nodes to be scanned.
   * @tparam Args Classes of arguments for the iterator's constructor.
   * @param node A node for specifying its type.
   * @param args Arguments for the iterator's constructor.
   */
  template <class Node, class... Args>
  void
  Construct(  //
      [[maybe_unused]] const Node* node,
      Args&&... args)
  {
    ::new (static_cast<void*>(buf_)) typename Node::Iterator{std::forward<Args>(args)...};
  }

  /**
   * @tparam Node A class of nodes to be scanned.
   * @param node A node for specifying its type.
   * @return The iterator of a given node type in the internal buffer.
   */
  template <class Node>
  auto
  GetIter(                                //
      [[maybe_unused]] const Node* node)  //
      -> typename Node::Iterator&
  {
    return *std::launder(reinterpret_cast<typename Node::Iterator*>(buf_));
  }

  /**
   * @tparam Node A class of nodes to be scanned.
   * @param node A node for specifying its type.
   * @return The iterator of a given node type in the internal buffer.
   */
  template <class Node>
  auto
  GetIter(                                      //
      [[maybe_unused]] const Node* node) const  //
      -> const typename Node::Iterator&
  {
    return *std::launder(reinterpret_cast<const typename Node::Iterator*>(buf_));
  }

  /*##########################################################################*
   * Static assertions
   *##########################################################################*/

  // the internal buffer is overwritten without calling destructors
  static_assert(std::is_trivially_destructible_v<Iter4_t>);
  static_assert(std::is_trivially_destructible_v<Iter16_t>);
  static_assert(std::is_trivially_destructible_v<Iter48_t>);
  static_assert(std::is_trivially_destructible_v<Iter256_t>);

  /*##########################################################################*
   * Internal member variables
   *##########################################################################*/

  /// @brief A node to be scanned.
  Node_t* node_{};

  /// @brief A buffer for retaining the iterator of an actual node type.
  alignas(kBufAlign) std::byte buf_[kBufSize];
};

}  // namespace dbgroup::index::art::component

#endif  // ART_DBGROUP_INDEX_ART_COMPONENT_NODE_HPP_
