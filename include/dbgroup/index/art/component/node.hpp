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
#include <cstring>
#include <new>
#include <type_traits>
#include <utility>

// our libraries
#include <dbgroup/constants.hpp>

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

template <class Payload, class Lock>
template <class Func>
auto
NodeHeader<Payload, Lock>::Visit(  //
    const Func& func)              //
    -> decltype(auto)
{
  switch (GetNodeType()) {
    case kNode4:
      return func(static_cast<Node4<Payload, Lock>*>(this));
    case kNode16:
      return func(static_cast<Node16<Payload, Lock>*>(this));
    case kNode48:
      return func(static_cast<Node48<Payload, Lock>*>(this));
    case kNode256:
    default:  // node types are represented by two bits
      return func(static_cast<Node256<Payload, Lock>*>(this));
  }
}

template <class Payload, class Lock>
auto
NodeHeader<Payload, Lock>::SearchRecord(  //
    const uint8_t part_key) noexcept      //
    -> RecordRef
{
  return Visit([&](auto* n) { return n->SearchRecord(part_key); });
}

template <class Payload, class Lock>
template <class T>
void
NodeHeader<Payload, Lock>::InsertRecord(  //
    const uint8_t key,
    const T& payload) noexcept
{
  Visit([&](auto* n) { n->InsertRecord(key, payload); });
}

template <class Payload, class Lock>
void
NodeHeader<Payload, Lock>::UpdateChild(  //
    const uint8_t key,
    NodeHeader* child) noexcept
{
  Visit([&](auto* n) { n->UpdateChild(key, child); });
}

template <class Payload, class Lock>
void
NodeHeader<Payload, Lock>::DeleteRecord(  //
    const uint8_t key) noexcept
{
  Visit([&](auto* n) { n->DeleteRecord(key); });
}

template <class Payload, class Lock>
auto
NodeHeader<Payload, Lock>::Expand()  //
    -> NodeHeader*
{
  return Visit([](auto* n) { return n->Expand(); });
}

template <class Payload, class Lock>
auto
NodeHeader<Payload, Lock>::Shrink()  //
    -> NodeHeader*
{
  return Visit([](auto* n) { return n->Shrink(); });
}

template <class Payload, class Lock>
auto
NodeHeader<Payload, Lock>::CopyWithShorterPrefix(  //
    const size_t reduce_len)                       //
    -> NodeHeader*
{
  auto* copy = Visit([](auto* n) -> NodeHeader* {
    using Actual = std::remove_pointer_t<decltype(n)>;
    return new Actual{n};
  });
  copy->ReducePrefix(reduce_len);
  return copy;
}

template <class Payload, class Lock>
void
NodeHeader<Payload, Lock>::Delete(  //
    NodeHeader* node) noexcept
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
 * @tparam Lock A class for locking each node.
 */
template <class Payload, class Lock>
class NodeIterator
{
  /*##########################################################################*
   * Type aliases
   *##########################################################################*/

  using Record = typename NodeHeader<Payload, Lock>::Record;
  using Node = NodeHeader<Payload, Lock>;
  using Iter4 = typename Node4<Payload, Lock>::Iterator;
  using Iter16 = typename Node16<Payload, Lock>::Iterator;
  using Iter48 = typename Node48<Payload, Lock>::Iterator;
  using Iter256 = typename Node256<Payload, Lock>::Iterator;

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
      Node* node) noexcept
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
      Node* node,
      const size_t pos) noexcept
      : node_{node}
  {
    node_->Visit([&](auto* n) { Construct(n, n, pos); });
  }

  /**
   * @brief Create a new iterator.
   *
   * @param node A node to be scanned.
   * @param part_key A search key for indicating a begin position.
   * @param closed A flag for indicating a closed-interval.
   */
  NodeIterator(  //
      Node* node,
      const uint8_t part_key,
      const bool closed) noexcept
      : node_{node}
  {
    node_->Visit([&](auto* n) { Construct(n, n, part_key, closed); });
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
   * @return A forward iterator.
   */
  auto
  operator++() noexcept  //
      -> NodeIterator&
  {
    node_->Visit([&](auto* n) { ++GetIter(n); });
    return *this;
  }

  /**
   * @return A backward iterator.
   * @note If there is no previous record, this iterator indicates a header.
   */
  auto
  operator--() noexcept  //
      -> NodeIterator&
  {
    node_->Visit([&](auto* n) { --GetIter(n); });
    return *this;
  }

  /**
   * @retval 1st: A partial key of a current position.
   * @retval 2nd: A copy of a corresponding record.
   */
  auto
  operator*() const noexcept  //
      -> std::pair<uint8_t, Record>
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
  GetNode() const noexcept  //
      -> Node*
  {
    return node_;
  }

  /**
   * @retval true if the iterator indicates a header.
   * @retval false otherwise.
   */
  [[nodiscard]]
  auto
  IsEmpty() const noexcept  //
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
  IsEnd() const noexcept  //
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
      std::max({sizeof(Iter4), sizeof(Iter16), sizeof(Iter48), sizeof(Iter256)});

  /// @brief The alignment of a buffer for retaining any type of iterators.
  static constexpr size_t kBufAlign =
      std::max({alignof(Iter4), alignof(Iter16), alignof(Iter48), alignof(Iter256)});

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
      Args&&... args) noexcept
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
  GetIter(                                         //
      [[maybe_unused]] const Node* node) noexcept  //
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
  GetIter(                                               //
      [[maybe_unused]] const Node* node) const noexcept  //
      -> const typename Node::Iterator&
  {
    return *std::launder(reinterpret_cast<const typename Node::Iterator*>(buf_));
  }

  /*##########################################################################*
   * Static assertions
   *##########################################################################*/

  // the internal buffer is overwritten without calling destructors
  static_assert(std::is_trivially_destructible_v<Iter4>);
  static_assert(std::is_trivially_destructible_v<Iter16>);
  static_assert(std::is_trivially_destructible_v<Iter48>);
  static_assert(std::is_trivially_destructible_v<Iter256>);

  /*##########################################################################*
   * Internal member variables
   *##########################################################################*/

  /// @brief A node to be scanned.
  Node* node_{};

  /// @brief A buffer for retaining the iterator of an actual node type.
  alignas(kBufAlign) std::byte buf_[kBufSize];
};

/*############################################################################*
 * Snapshots of nodes
 *############################################################################*/

/**
 * @brief A class for retaining a snapshot (i.e., a copy) of a node.
 *
 * This class owns an aligned buffer and reuses it as long as a copied node fits
 * into the buffer.
 *
 * @tparam Payload A payload class to be retained.
 * @tparam Lock A class for locking each node.
 */
template <class Payload, class Lock>
class NodeSnapshot
{
  /*##########################################################################*
   * Type aliases
   *##########################################################################*/

  using Node = NodeHeader<Payload, Lock>;

 public:
  /*##########################################################################*
   * Public constructors and assignment operators
   *##########################################################################*/

  /**
   * @brief Create an empty snapshot without any buffers.
   *
   */
  constexpr NodeSnapshot() = default;

  NodeSnapshot(  //
      NodeSnapshot&& obj) noexcept
      : buf_{std::exchange(obj.buf_, nullptr)}
      , cap_{std::exchange(obj.cap_, 0)}
  {
  }

  auto
  operator=(  //
      NodeSnapshot&& obj) noexcept -> NodeSnapshot&
  {
    if (this == &obj) return *this;

    Release();
    buf_ = std::exchange(obj.buf_, nullptr);
    cap_ = std::exchange(obj.cap_, 0);
    return *this;
  }

  // forbid copying
  NodeSnapshot(const NodeSnapshot&) = delete;
  auto operator=(const NodeSnapshot&) -> NodeSnapshot& = delete;

  /*##########################################################################*
   * Public destructors
   *##########################################################################*/

  ~NodeSnapshot() { Release(); }

  /*##########################################################################*
   * Public APIs
   *##########################################################################*/

  /**
   * @brief Copy a given node into this snapshot.
   *
   * @param node A source node.
   * @return The copied node in this snapshot.
   * @note The previously copied node is invalidated.
   */
  auto
  Copy(            //
      Node* node)  //
      -> Node*
  {
    return node->Visit([&](auto* n) -> Node* {
      using Actual = std::remove_pointer_t<decltype(n)>;
      Reserve(sizeof(Actual));
      std::memcpy(buf_, static_cast<const void*>(n), sizeof(Actual));
      return std::launder(reinterpret_cast<Actual*>(buf_));
    });
  }

 private:
  /*##########################################################################*
   * Internal constants
   *##########################################################################*/

  /// @brief The alignment of buffers (i.e., the cache line size).
  static constexpr std::align_val_t kBufAlign{kCacheLineSize};

  /*##########################################################################*
   * Internal utilities
   *##########################################################################*/

  /**
   * @brief Prepare a buffer with a given size.
   *
   * @param size The required size of a buffer.
   */
  void
  Reserve(  //
      const size_t size)
  {
    if (size <= cap_) return;

    Release();
    buf_ = static_cast<std::byte*>(::operator new(size, kBufAlign));
    cap_ = size;
  }

  /**
   * @brief Release the buffer if it exists.
   *
   */
  void
  Release() noexcept
  {
    if (!buf_) return;

    ::operator delete(buf_, kBufAlign);
    buf_ = nullptr;
    cap_ = 0;
  }

  /*##########################################################################*
   * Static assertions
   *##########################################################################*/

  // nodes are implicitly created in snapshots by std::memcpy
  static_assert(std::is_trivially_default_constructible_v<Node4<Payload, Lock>>
                && std::is_trivially_destructible_v<Node4<Payload, Lock>>);
  static_assert(std::is_trivially_default_constructible_v<Node16<Payload, Lock>>
                && std::is_trivially_destructible_v<Node16<Payload, Lock>>);
  static_assert(std::is_trivially_default_constructible_v<Node48<Payload, Lock>>
                && std::is_trivially_destructible_v<Node48<Payload, Lock>>);
  static_assert(std::is_trivially_default_constructible_v<Node256<Payload, Lock>>
                && std::is_trivially_destructible_v<Node256<Payload, Lock>>);

  /*##########################################################################*
   * Internal member variables
   *##########################################################################*/

  /// @brief A buffer for retaining a copied node.
  std::byte* buf_{};

  /// @brief The capacity of the buffer.
  size_t cap_{};
};

}  // namespace dbgroup::index::art::component

#endif  // ART_DBGROUP_INDEX_ART_COMPONENT_NODE_HPP_
