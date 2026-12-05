/*
 * Copyright 2026 Database Group, Nagoya University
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

#ifndef ART_DBGROUP_INDEX_ART_ITERATOR_HPP_
#define ART_DBGROUP_INDEX_ART_ITERATOR_HPP_

// C++ standard libraries
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

// our libraries
#include <dbgroup/constants.hpp>
#include <dbgroup/index/utility.hpp>
#include <dbgroup/lock/utility.hpp>
#include <dbgroup/thread/epoch_guard.hpp>

// local sources
#include "dbgroup/index/art/component/common.hpp"
#include "dbgroup/index/art/component/node.hpp"
#include "dbgroup/index/art/component/node_header.hpp"

namespace dbgroup::index::art
{
/**
 * @brief A class for iterating through scan results of ARTs.
 *
 * This class scans the snapshots of nodes, each of which is a consistent
 * copy of a node. Since published nodes never change their prefixes and
 * payload blocks are never overwritten, the snapshot of a child is consistent
 * with that of its parent even if the child has been removed from the tree.
 * However, this class searches the current position again if a child has been
 * removed (i.e., swapped or deleted) to read the latest nodes, reusing the
 * snapshots of upper nodes that have not been removed.
 *
 * @tparam Key A class of stored keys.
 * @tparam Payload A class of stored payloads.
 * @tparam Lock A class for locking each node.
 * @tparam kForward A flag for indicating forward or backward order.
 * @note Use `Art::Scan` or `Art::ScanBackward` to create this class instead
 * of calling its constructors directly.
 */
template <class Key,
          class Payload,
          ::dbgroup::lock::OptimisticallyLockable Lock,
          bool kForward = true>
class Iterator
{
  /*##########################################################################*
   * Type aliases
   *##########################################################################*/

  using ScanKey = std::optional<std::tuple<Key, size_t, bool>>;
  using GCGuard = ::dbgroup::thread::EpochGuard;
  using Node = component::NodeHeader<Payload, Lock>;
  using Record = typename Node::Record;
  using PayWOPtr = WOPtr<Payload>;
  using NodeIter = component::NodeIterator<Payload, Lock>;
  using NodeSnapshot = component::NodeSnapshot<Payload, Lock>;

 public:
  /*##########################################################################*
   * Public constructors and assignment operators
   *##########################################################################*/

  /**
   * @brief Construct an empty iterator.
   *
   */
  Iterator() = default;

  /**
   * @brief Construct a new iterator object.
   *
   * @param begin_key A pair of a begin key and its openness (true=closed).
   * @param end_key A pair of an end key and its openness (true=closed).
   * @param root The root pointer of a tree.
   * @param gc_grd A guard for protecting nodes and payloads from GC.
   */
  Iterator(  //
      const ScanKey& begin_key,
      const ScanKey& end_key,
      const std::atomic<Node*>* root,
      GCGuard&& gc_grd)
      : gc_grd_{std::move(gc_grd)}
      , root_{root}
  {
    if constexpr (kForward) {
      SetEndKey(end_key);
      if (begin_key) {
        // copy the search key to this instance
        const auto& [key, key_len, closed] = *begin_key;
        std::memcpy(key_, ConvertToBinaryData(key), key_len);
        SearchBeginPath(static_cast<int64_t>(key_len), closed);
      } else {
        MoveToLeftmost();
      }
      MoveToLiveRecord();  // the begin position may not have a live record

      // an open begin key may be found in the header of a child node
      if (begin_key && !std::get<2>(*begin_key) && !stack_.empty()) {
        const auto& [key, key_len, closed] = *begin_key;
        if (GetKeyLength() == key_len
            && std::memcmp(key_, ConvertToBinaryData(key), key_len) == 0) {
          Forward();  // skip the begin key without copying its payload
          MoveToLiveRecord();
        }
      }
      FetchPayload();
    } else {
      // backward scans end at the begin key
      SetEndKey(begin_key);
      if (end_key) {
        // copy the search key to this instance
        const auto& [key, key_len, closed] = *end_key;
        std::memcpy(key_, ConvertToBinaryData(key), key_len);
        SearchEndPath(static_cast<int64_t>(key_len), closed);
      } else {
        MoveToRightmost();
      }
      MoveToLiveRecord();  // the begin position may not have a live record
      FetchPayload();
    }
  }

  Iterator(Iterator&&) noexcept = default;
  auto operator=(Iterator&&) noexcept -> Iterator& = default;

  // forbid copying
  Iterator(const Iterator&) = delete;
  auto operator=(const Iterator&) -> Iterator& = delete;

  /*##########################################################################*
   * Public destructors
   *##########################################################################*/

  ~Iterator() = default;

  /*##########################################################################*
   * Public operators for iterators
   *##########################################################################*/

  /**
   * @retval true if this iterator indicates a live record.
   * @retval false otherwise.
   */
  [[nodiscard]]
  constexpr explicit
  operator bool() const noexcept
  {
    return !stack_.empty();
  }

  /**
   * @retval 1st: A key indicated by the iterator.
   * @retval 2nd: A payload indicated by the iterator.
   */
  [[nodiscard]]
  auto
  operator*() const noexcept  //
      -> std::pair<ReadOnly<Key>, ReadOnly<Payload>>
  {
    return {GetKey(), GetPayload()};
  }

  /**
   * @brief Forward the iterator to the next live record.
   *
   */
  void
  operator++()
  {
    if constexpr (kForward) {
      Forward();
    } else {
      Backward();
    }
    MoveToLiveRecord();
    FetchPayload();
  }

  /*##########################################################################*
   * Public APIs
   *##########################################################################*/

  /**
   * @return A key indicated by the iterator.
   * @note For variable-length keys, this function returns the pointer to an
   * internal buffer, which is invalidated by forwarding or destructing this
   * iterator.
   */
  [[nodiscard]]
  auto
  GetKey() const noexcept  //
      -> ReadOnly<Key>
  {
    if constexpr (kIsVarKey) {
      return reinterpret_cast<ReadOnly<Key>>(&(key_[0]));
    } else {
      return ConvertFromBinaryData<Key>(key_);
    }
  }

  /**
   * @return A payload indicated by the iterator.
   * @note For variable-length payloads, this function returns the pointer to
   * an internal buffer, which is invalidated by forwarding or destructing
   * this iterator.
   */
  [[nodiscard]]
  auto
  GetPayload() const noexcept  //
      -> ReadOnly<Payload>
  {
    if constexpr (kIsVarPay) {
      return reinterpret_cast<ReadOnly<Payload>>(&(payload_[0]));
    } else {
      Payload payload{};
      std::memcpy(&payload, &(payload_[0]), sizeof(Payload));
      return payload;
    }
  }

  /**
   * @return The length of a key indicated by the iterator.
   */
  [[nodiscard]]
  constexpr auto
  GetKeyLength() const noexcept  //
      -> size_t
  {
    return static_cast<size_t>(offset_ + 1);
  }

  /**
   * @return The length of a payload indicated by the iterator.
   */
  [[nodiscard]]
  constexpr auto
  GetPayloadLength() const noexcept  //
      -> size_t
  {
    return pay_len_;
  }

 private:
  /*##########################################################################*
   * Internal types
   *##########################################################################*/

  /**
   * @brief A node snapshot, an iterator over it, and its relation to the end
   * key.
   *
   */
  struct Level {
    /// @brief A snapshot of a node.
    NodeSnapshot snapshot;

    /// @brief An iterator over the snapshot.
    NodeIter iter;

    /// @brief A flag for indicating the node is on the path of the end key
    /// (i.e., the preceding partial keys match the end key).
    bool on_end_path;

    /// @brief The source node of the snapshot.
    Node* node;
  };

  using IterStack = std::vector<Level>;

  /*##########################################################################*
   * Internal constants
   *##########################################################################*/

  /// @brief A flag for indicating variable-length keys.
  static constexpr bool kIsVarKey = IsVarLenData<Key>();

  /// @brief A flag for indicating variable-length payloads.
  static constexpr bool kIsVarPay = IsVarLenData<Payload>();

  /// @brief The maximum size of keys.
  static constexpr size_t kMaxKeySize = component::MaxKeySize<Key>();

  /// @brief The maximum size of payloads.
  static constexpr size_t kMaxPaySize = component::MaxPaySize<Payload>();

  /// @brief A flag for beginning from the last record of a child node.
  static constexpr bool kDescend = true;

  /*##########################################################################*
   * Internal utilities for initialization
   *##########################################################################*/

  /**
   * @brief Copy a given end key into this iterator if it exists.
   *
   * @param end_key A pair of an end key and its openness (true=closed).
   */
  void
  SetEndKey(  //
      const ScanKey& end_key) noexcept
  {
    if (!end_key) return;

    const auto& [e_key, e_len, e_closed] = *end_key;
    std::memcpy(end_key_, ConvertToBinaryData(e_key), e_len);
    end_key_len_ = static_cast<int64_t>(e_len);
    end_is_closed_ = e_closed;
  }

  /**
   * @brief Begin scanning from the header of a root node.
   *
   */
  void
  MoveToLeftmost()
  {
    auto&& level = MakeRootLevel(end_key_len_ > 0);
    record_ = level.iter.GetNode()->GetRecord();
    stack_.emplace_back(std::move(level));
    offset_ = -1;
  }

  /**
   * @brief Begin backward scanning from the last record of a root node.
   *
   */
  void
  MoveToRightmost()
  {
    stack_.emplace_back(MakeRootLevel());
    MoveToLastRecord();
  }

  /**
   * @brief Search the begin position along the path of the begin key.
   *
   * If this iterator has levels (i.e., it restarts scanning), this function
   * resumes the search from the last level. If a traversed child node has
   * been removed from the tree, this function retries the search from the
   * deepest node that has not been removed (see `RewindLevels`).
   *
   * @param key_len The length of the begin key.
   * @param closed A flag for indicating the begin position is
   * closed-interval.
   * @note This function assumes that the begin key is copied in `key_`
   * before calling this function.
   */
  void
  SearchBeginPath(  //
      const int64_t key_len,
      const bool closed)
  {
    auto stack = std::move(stack_);
    stack_.clear();
    while (!TrySearchBeginPath(stack, key_len, closed)) {
      RewindLevels(stack);
    }
    TrimStackWithEndKey(std::move(stack));
  }

  /**
   * @brief Try to search the begin position along the path of the begin key.
   *
   * Note that this function does not overwrite the begin key in `key_` before
   * going down to a child node, so the search can be retried with it.
   *
   * @param[in,out] stack A stack of the snapshots of traversed nodes, whose
   * last level is the header position of a node to begin the search (the
   * search begins from the root if the stack is empty).
   * @param[in] key_len The length of the begin key.
   * @param[in] closed A flag for indicating the begin position is
   * closed-interval.
   * @retval true if the begin position is found.
   * @retval false if a child node has been removed (i.e., retry is required).
   */
  auto
  TrySearchBeginPath(  //
      IterStack& stack,
      const int64_t key_len,
      const bool closed)  //
      -> bool
  {
    auto level = PopOrMakeRootLevel(stack, offset_);
    while (true) {
      // check a compressed key in the snapshot of a current node
      auto* snapshot = level.iter.GetNode();
      const auto p_cmp = snapshot->PrefixCmp(key_, key_len);
      if (p_cmp < 0) {
        // the prefix is smaller than the begin key
        pool_.emplace_back(std::move(level.snapshot));
        record_ = Record{};  // ignore the current position in a parent node
        --offset_;
        break;
      }

      // the prefix is larger than or equal to the begin key
      snapshot->CopyPrefixTo(key_, offset_);
      if (p_cmp > 0 || offset_ >= key_len) {
        // the prefix exceeds the begin key
        level.iter = NodeIter{snapshot, size_t{0}};
        GetRecordFrom(stack.emplace_back(std::move(level)).iter);  // update key_ and record_
        break;
      }

      // the current node has the same prefix, so search a record region
      const auto part_key = key_[offset_];
      level.iter = NodeIter{snapshot, part_key, kClosed};
      const auto& iter = stack.emplace_back(std::move(level)).iter;
      const auto is_end = iter.IsEnd();
      GetRecordFrom(iter);  // update key_ and record_

      // check a current record
      if (is_end || key_[offset_] > part_key) break;  // exceed the search key
      if (offset_ + 1 == key_len) {
        // found the search key
        if (closed) break;
        if (!record_.HasChild()) {
          record_ = Record{};  // ignore the current position
        }
        // otherwise, go down to the child because its header may have the
        // search key (the constructor skips it for open intervals)
        break;
      }

      // go down to the next level
      if (!record_.HasChild()) {
        // there is no child node, so begin from the next record
        record_ = Record{};  // ignore the current position
        break;
      }
      auto&& child = CopyChild(record_.GetChild());
      if (!child) return false;
      level = std::move(*child);
      ++offset_;
    }

    return true;
  }

  /**
   * @brief Search the begin position of backward scans along the end key.
   *
   * If this iterator has levels (i.e., it restarts scanning), this function
   * resumes the search from the last level. If a traversed child node has
   * been removed from the tree, this function retries the search from the
   * deepest node that has not been removed (see `RewindLevels`).
   *
   * @param key_len The length of the end key.
   * @param closed A flag for indicating the end key is closed-interval.
   * @param descend A flag for beginning from the last record of the child
   * node of the end key (i.e., the subtree of the end key is included).
   * @note This function assumes that the end key is copied in `key_` before
   * calling this function.
   */
  void
  SearchEndPath(  //
      const int64_t key_len,
      const bool closed,
      const bool descend = false)
  {
    while (!TrySearchEndPath(key_len, closed, descend)) {
      RewindLevels(stack_);
    }
  }

  /**
   * @brief Try to search the begin position of backward scans along the end
   * key.
   *
   * The search begins from the header position of the last level in this
   * iterator (or the root if there are no levels). Note that this function
   * does not overwrite the end key in `key_` before going down to a child
   * node, so the search can be retried with it.
   *
   * @param key_len The length of the end key.
   * @param closed A flag for indicating the end key is closed-interval.
   * @param descend A flag for beginning from the last record of the child
   * node of the end key.
   * @retval true if the begin position is found.
   * @retval false if a child node has been removed (i.e., retry is required).
   */
  auto
  TrySearchEndPath(  //
      const int64_t key_len,
      const bool closed,
      const bool descend)  //
      -> bool
  {
    int64_t offset{};
    auto level = PopOrMakeRootLevel(stack_, offset);
    while (true) {
      // check a compressed key in the snapshot of a current node
      auto* snapshot = level.iter.GetNode();
      const auto p_cmp = snapshot->PrefixCmp(key_, key_len);
      const auto ends_in_prefix = snapshot->GetLevel() >= static_cast<size_t>(key_len);
      if (p_cmp < 0 || (p_cmp == 0 && descend && ends_in_prefix)) {
        // all the records in the subtree precede the end key (or belong to
        // the subtree of the end key to be descended)
        snapshot->CopyPrefixTo(key_, offset);
        stack_.emplace_back(std::move(level));
        MoveToLastRecord();
        return true;
      }
      if (p_cmp > 0 || ends_in_prefix) {
        // the records in the subtree exceed the end key (or the end key ends
        // in the prefix), so only the header precedes it
        stack_.emplace_back(std::move(level));
        LoadPosition();
        return true;
      }

      // the current node has the same prefix, so search a record region
      snapshot->CopyPrefixTo(key_, offset);
      const auto part_key = key_[offset];
      level.iter = NodeIter{snapshot, part_key, kClosed};
      auto& iter = stack_.emplace_back(std::move(level)).iter;
      if (iter.IsEnd() || (*iter).first != part_key) {
        // the end key does not exist in this node
        MoveToPrevRecord();
        return true;
      }

      LoadPosition();
      if (offset + 1 == key_len) {
        // found the end key
        if (record_.HasChild()) {
          if (!closed) {
            MoveToPrevRecord();  // the child node only has larger keys
            return true;
          }
          if (descend) return GoDownToLastRecord();

          // the header of the child node may have the end key
          auto&& child = CopyChild(record_.GetChild());
          if (!child) return false;
          stack_.emplace_back(std::move(*child));
          LoadPosition();
        } else if (!closed) {
          MoveToPrevRecord();
        }
        return true;
      }

      // go down to the next level if possible
      if (!record_.HasChild()) return true;  // the current key precedes the end key
      auto&& child = CopyChild(record_.GetChild());
      if (!child) return false;
      level = std::move(*child);
      ++offset;
    }
  }

  /**
   * @brief Move the levels of a given stack into this iterator, removing
   * upper levels that are not required for the scan range.
   *
   * @param stack A stack of the snapshots of traversed nodes.
   * @note This function assumes that this iterator has no levels.
   */
  void
  TrimStackWithEndKey(  //
      IterStack&& stack)
  {
    assert(stack_.empty());
    if (stack.empty() || !stack.front().on_end_path) {
      // all the traversed nodes are in the scan range
      stack_ = std::move(stack);
      return;
    }

    for (auto&& level : stack) {
      if (!stack_.empty()) {
        // parents' prefix is smaller than the end key, so copy all the
        // remaining nodes
        stack_.emplace_back(std::move(level));
        continue;
      }

      const auto* node = level.iter.GetNode();
      const auto p_cmp = node->PrefixCmp(end_key_, end_key_len_);
      const auto r_cmp = CompareWithEndKey(node->GetLevel());
      if (p_cmp > 0 || (p_cmp >= 0 && r_cmp > 0)) {
        // the prefix is larger than the end key
        break;
      }
      if (p_cmp < 0 || r_cmp < 0 || &level == &stack.back()) {
        // the prefix is smaller than the end key (or the current record matches
        // the closed end key in the bottom node), so the partial tree is to be
        // scanned
        level.on_end_path = p_cmp == 0;
        stack_.emplace_back(std::move(level));
        continue;
      }
      // the prefix is the same as the end key, so we can ignore a current node
      // in scanning
    }
  }

  /*##########################################################################*
   * Internal utilities for forward scans
   *##########################################################################*/

  /**
   * @brief Forward this iterator to the next position.
   *
   * Note that the next position may not have a live record.
   */
  void
  Forward()
  {
    if (record_.HasChild()) {
      // stop at the header position because it may include a payload
      if (!GoDown()) {
        Restart();  // the child node has been removed
      }
      return;
    }

    auto& iter = stack_.back().iter;
    if (iter.IsEmpty() && !EnterNode(iter.GetNode())) return;  // exceed the end key
    if (!MoveToNextRecord()) return;                           // scanning has finished

    // update a current record and check the end condition
    const auto& level = stack_.back();
    GetRecordFrom(level.iter);
    if (level.on_end_path && CompareWithEndKey(offset_) > 0) {
      stack_.clear();  // a current position exceeds the end key
    }
  }

  /**
   * @brief Go down to the child node of a current record.
   *
   * Note that this iterator stops at the header position of the child node.
   *
   * @retval true if the iterator goes down to the child node.
   * @retval false if the child node has been removed.
   */
  auto
  GoDown()  //
      -> bool
  {
    auto& parent = stack_.back();
    const auto on_end_path = parent.on_end_path && CompareWithEndKey(offset_) >= 0;
    auto&& level = CopyChild(record_.GetChild(), on_end_path);
    if (!level) return false;

    record_ = level->iter.GetNode()->GetRecord();
    if (on_end_path) {
      // the remaining records in the parent exceed the end key, so release it
      pool_.emplace_back(std::move(parent.snapshot));
      parent = std::move(*level);
    } else {
      // keep the parent node for backtracking
      stack_.emplace_back(std::move(*level));
    }
    return true;
  }

  /**
   * @brief Move from the header position into the records of a given node.
   *
   * If the node is on the path of the end key, this function compares its
   * prefix with the end key. The prefix is then copied into the current key.
   *
   * @param node The node at a current header position.
   * @retval true if the records of the node can be scanned.
   * @retval false if the node exceeds the end key (i.e., scanning has
   * finished).
   */
  auto
  EnterNode(       //
      Node* node)  //
      -> bool
  {
    if (auto& level = stack_.back(); level.on_end_path) {
      const auto cmp = node->PrefixCmp(end_key_, end_key_len_);
      if (cmp > 0) {  // a current position exceeds the end key
        stack_.clear();
        return false;
      }
      if (cmp < 0) {  // all the remaining records are in the scan range
        level.on_end_path = false;
      }
    }

    // copy a prefix to a current key
    node->CopyPrefixTo(key_, ++offset_);
    return true;
  }

  /**
   * @brief Move to the next record, backtracking to upper levels if needed.
   *
   * @retval true if there is the next record.
   * @retval false if scanning has finished.
   */
  auto
  MoveToNextRecord()  //
      -> bool
  {
    auto* iter = &(stack_.back().iter);
    ++(*iter);
    while (iter->IsEnd()) {
      // backtrack to the upper level
      pool_.emplace_back(std::move(stack_.back().snapshot));
      stack_.pop_back();
      if (stack_.empty()) return false;
      iter = &(stack_.back().iter);
      offset_ = iter->GetNode()->GetLevel();
      ++(*iter);
    }
    return true;
  }

  /**
   * @param offset The offset of a current partial key.
   * @retval A negative value if the iterator does not reach the end key.
   * @retval A positive value if the iterator has exceeded the end key.
   * @retval zero if the iterator partially/completely matches the end key.
   * @note This function assumes that the end key exists and the preceding
   * partial keys match it (i.e., a current level is on the path of the end
   * key).
   */
  [[nodiscard]]
  constexpr auto
  CompareWithEndKey(                       //
      const size_t offset) const noexcept  //
      -> int
  {
    if (offset >= static_cast<size_t>(end_key_len_)) return 1;  // longer than the end key

    const int cur_key = key_[offset];
    const int end_key = end_key_[offset];
    const auto cmp = cur_key - end_key;
    const size_t last_offset = end_key_len_ - 1;
    return (!end_is_closed_ && offset == last_offset && cmp == 0) ? 1 : cmp;
  }

  /*##########################################################################*
   * Internal utilities for backward scans
   *##########################################################################*/

  /**
   * @brief Backward this iterator to the previous position.
   *
   * Note that the previous position may not have a live record.
   */
  void
  Backward()
  {
    if (record_.HasChild()) {
      if (!GoDownToLastRecord()) {
        Restart(kDescend);  // the child node has been removed
      }
      return;
    }

    if (stack_.back().iter.IsEmpty()) {
      // the header has been visited, so backtrack to the upper level
      pool_.emplace_back(std::move(stack_.back().snapshot));
      stack_.pop_back();
      if (stack_.empty()) return;  // scanning has finished
    }
    MoveToPrevRecord();
  }

  /**
   * @brief Go down to the last record of the child node of a current record.
   *
   * Note that this iterator stops at the header position of the child node
   * if it has no records.
   *
   * @retval true if the iterator goes down to the child node.
   * @retval false if the child node has been removed.
   */
  auto
  GoDownToLastRecord()  //
      -> bool
  {
    auto&& level = CopyChild(record_.GetChild());
    if (!level) return false;

    auto offset = offset_ + 1;
    level->iter.GetNode()->CopyPrefixTo(key_, offset);
    stack_.emplace_back(std::move(*level));
    MoveToLastRecord();
    return true;
  }

  /**
   * @brief Move the iterator of the top level to its previous record (or its
   * header if there are no previous records).
   *
   */
  void
  MoveToPrevRecord()
  {
    --(stack_.back().iter);
    LoadPosition();
  }

  /**
   * @brief Stop backward scanning if a current key precedes the begin key.
   *
   */
  void
  StopIfBeyondEndKey() noexcept
  {
    if (stack_.empty() || end_key_len_ == 0) return;

    const auto len = static_cast<int64_t>(GetKeyLength());
    const auto cmp = std::memcmp(key_, end_key_, std::min(len, end_key_len_));
    const auto beyond = (cmp != 0)              ? cmp < 0
                        : (len != end_key_len_) ? len < end_key_len_
                                                : !end_is_closed_;
    if (beyond) {
      stack_.clear();
    }
  }

  /**
   * @brief Move the iterator of the top level to its last record (or its
   * header if there are no records).
   *
   */
  void
  MoveToLastRecord()
  {
    auto& level = stack_.back();
    level.iter = NodeIter{level.iter.GetNode(), size_t{k256}};
    MoveToPrevRecord();
  }

  /**
   * @brief Load the key and record at the position of the top level.
   *
   * Note that the header of a node corresponds to the partial key in its
   * parent node.
   */
  void
  LoadPosition() noexcept
  {
    const auto& iter = stack_.back().iter;
    const auto* node = iter.GetNode();
    if (iter.IsEmpty()) {
      offset_ = static_cast<int64_t>(node->GetLevel() - node->GetPrefixLength()) - 1;
      record_ = node->GetRecord();
    } else {
      offset_ = static_cast<int64_t>(node->GetLevel());
      GetRecordFrom(iter);
    }
  }

  /*##########################################################################*
   * Internal utilities
   *##########################################################################*/

  /**
   * @brief Copy a key/value pair from the record region of a corresponding
   * node.
   *
   * @param iter The internal iterator of a current position.
   */
  void
  GetRecordFrom(  //
      const NodeIter& iter) noexcept
  {
    if (iter.IsEnd()) {
      record_ = Record{};
      return;
    }
    std::tie(key_[offset_], record_) = *iter;
  }

  /**
   * @brief Move this iterator to the next live record if the current
   * position does not have a payload.
   *
   */
  void
  MoveToLiveRecord()
  {
    if constexpr (kForward) {
      while (!stack_.empty() && !record_.HasPayload()) {
        Forward();
      }
    } else {
      while (!stack_.empty() && !record_.HasPayload()) {
        Backward();
      }
      StopIfBeyondEndKey();
    }
  }

  /**
   * @brief Copy the payload of a current record into this iterator.
   *
   * Note that payload blocks are never modified after being published, so
   * the payloads in snapshots can be copied without verification.
   */
  void
  FetchPayload() noexcept
  {
    if (stack_.empty()) return;
    pay_len_ = record_.CopyPayload(&(payload_[0]));
  }

  /**
   * @brief Search the current position again.
   *
   * This function is called if a child node has been removed from the tree.
   * Since the records preceding the current position have already been
   * returned, the search begins from the current key (inclusive). The search
   * resumes from the deepest level whose node has not been removed (see
   * `RewindLevels`).
   *
   * @param descend A flag for beginning from the last record of the child
   * node of the current key in backward scans.
   */
  void
  Restart(  //
      const bool descend = false)
  {
    const auto key_len = static_cast<int64_t>(GetKeyLength());
    assert(key_len > 0);
    record_ = Record{};
    RewindLevels(stack_);
    if constexpr (kForward) {
      SearchBeginPath(key_len, kClosed);
    } else {
      SearchEndPath(key_len, kClosed, descend);
    }
  }

  /**
   * @brief Remove levels whose nodes have been removed from a given stack.
   *
   * Since published nodes never change their prefixes, a node that has not
   * been removed remains at the same position in the tree. Thus, this
   * function copies the node of the last level again, and removes the level
   * if the node has been removed (repeating it for the upper levels). Note
   * that the last level must be copied again because its snapshot may point
   * to a removed child, but the snapshots of the upper levels are reused.
   *
   * @param stack A stack of the snapshots of traversed nodes.
   * @note The last level of the returned stack indicates the header of a
   * new snapshot (the stack may become empty).
   */
  void
  RewindLevels(  //
      IterStack& stack)
  {
    while (!stack.empty()) {
      auto& level = stack.back();
      auto&& copy = CopyChild(level.node, level.on_end_path);
      pool_.emplace_back(std::move(level.snapshot));
      if (copy) {
        level = std::move(*copy);
        return;
      }
      stack.pop_back();
    }
  }

  /**
   * @brief Pop the last level of a given stack to resume a search from it,
   * or create the level of the root node if the stack is empty.
   *
   * @param[in,out] stack A stack of the snapshots of traversed nodes.
   * @param[out] offset The begin position of the prefix of the returned
   * level.
   * @return A level whose iterator indicates the header of the snapshot.
   */
  auto
  PopOrMakeRootLevel(  //
      IterStack& stack,
      int64_t& offset)  //
      -> Level
  {
    if (stack.empty()) {
      offset = 0;
      return MakeRootLevel(kForward && end_key_len_ > 0);
    }

    auto level = std::move(stack.back());
    stack.pop_back();
    const auto* node = level.iter.GetNode();
    offset = static_cast<int64_t>(node->GetLevel() - node->GetPrefixLength());
    return level;
  }

  /**
   * @brief Create a level with a consistent snapshot of a given node.
   *
   * Note that this function reuses the buffers of released levels.
   *
   * @param node A source node.
   * @param on_end_path A flag for indicating the node is on the path of the
   * end key.
   * @return A level whose iterator indicates the header of the snapshot.
   */
  auto
  CopyNode(  //
      Node* node,
      const bool on_end_path)  //
      -> Level
  {
    NodeSnapshot snapshot{};
    if (!pool_.empty()) {
      snapshot = std::move(pool_.back());
      pool_.pop_back();
    }

    auto grd = node->GetGuard();
    Node* copy{};
    do {
      copy = snapshot.Copy(node);
    } while (!grd.VerifyVersion());
    return Level{std::move(snapshot), NodeIter{copy}, on_end_path, node};
  }

  /**
   * @brief Create a level with the snapshot of the current root node.
   *
   * @param on_end_path A flag for indicating the node is on the path of the
   * end key.
   * @return A level whose iterator indicates the header of the snapshot.
   */
  auto
  MakeRootLevel(                       //
      const bool on_end_path = false)  //
      -> Level
  {
    while (true) {
      auto level = CopyNode(root_->load(kAcquire), on_end_path);
      if (!level.iter.GetNode()->IsRemoved()) return level;
      pool_.emplace_back(std::move(level.snapshot));  // the root has been swapped
    }
  }

  /**
   * @brief Create a level with the snapshot of a child node.
   *
   * Since published nodes never change their prefixes, the snapshot of a
   * removed child is still consistent with that of its parent. However, this
   * function rejects removed children to read the latest nodes.
   *
   * @param node A child node.
   * @param on_end_path A flag for indicating the node is on the path of the
   * end key.
   * @return A level whose iterator indicates the header of the snapshot if
   * the child has not been removed, or `std::nullopt` otherwise.
   */
  auto
  CopyChild(  //
      Node* node,
      const bool on_end_path = false)  //
      -> std::optional<Level>
  {
    auto level = CopyNode(node, on_end_path);
    if (!level.iter.GetNode()->IsRemoved()) return level;
    pool_.emplace_back(std::move(level.snapshot));
    return std::nullopt;
  }

  /*##########################################################################*
   * Internal member variables
   *##########################################################################*/

  /// @brief A guard for protecting nodes and payloads from GC.
  GCGuard gc_grd_{};

  /// @brief The root pointer of a tree.
  const std::atomic<Node*>* root_{};

  /// @brief The stack of node snapshots and their iterators for each level.
  IterStack stack_{};

  /// @brief Released snapshots for reusing their buffers.
  std::vector<NodeSnapshot> pool_{};

  /// @brief A copy of the record in a current position.
  Record record_{};

  /// @brief The offset value of a current position.
  int64_t offset_{};

  /// @brief The length of the end key if it exists (zero otherwise).
  int64_t end_key_len_{};

  /// @brief A flag for indicating the end position is closed-interval.
  bool end_is_closed_{};

  /// @brief The actual key data of a current position.
  uint8_t key_[kMaxKeySize];

  /// @brief The actual key data of the end key.
  uint8_t end_key_[kMaxKeySize];

  /// @brief The payload of a current record.
  alignas(PayWOPtr) std::byte payload_[kMaxPaySize];

  /// @brief The length of the payload of a current record.
  size_t pay_len_{};
};

}  // namespace dbgroup::index::art

#endif  // ART_DBGROUP_INDEX_ART_ITERATOR_HPP_
