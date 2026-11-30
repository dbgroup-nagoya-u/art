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

#ifndef ART_DBGROUP_INDEX_ART_ART_HPP_
#define ART_DBGROUP_INDEX_ART_ART_HPP_

// C++ standard libraries
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

// our libraries
#include <dbgroup/index/fix_len_wrapper.hpp>
#include <dbgroup/index/utility.hpp>

// local sources
#include "dbgroup/index/art/component/common.hpp"
#include "dbgroup/index/art/component/node_16.hpp"
#include "dbgroup/index/art/component/node_256.hpp"
#include "dbgroup/index/art/component/node_4.hpp"
#include "dbgroup/index/art/component/node_48.hpp"
#include "dbgroup/index/art/component/node_header.hpp"
#include "dbgroup/index/art/component/payload_container.hpp"
#include "dbgroup/index/art/utility.hpp"

namespace dbgroup::index::art
{
/**
 * @brief A class for representing adaptive radix trees (ARTs).
 *
 * This class provides the standard APIs, which output payloads via
 * `PayloadBuf`. See `ArtFixLen` for APIs returning `std::optional`.
 *
 * @tparam Key A class of stored keys.
 * @tparam Payload A class of stored payloads.
 * @note Pointer keys are treated as variable-length binary keys, and payloads
 * must have fixed lengths of eight bytes.
 * @note The APIs of this class are not thread-safe.
 */
template <class Key, class Payload>
class Art
{
  /*##########################################################################*
   * Internal types
   *##########################################################################*/

  using ScanKey = std::optional<std::tuple<Key, size_t, bool>>;
  using NodeType = component::NodeType;
  using Container = component::PayloadContainer<Payload>;
  using Node_t = component::NodeHeader<Payload>;
  using Node4_t = component::Node4<Payload>;
  using Node16_t = component::Node16<Payload>;
  using Node48_t = component::Node48<Payload>;
  using Node256_t = component::Node256<Payload>;
  using Node_v = std::variant<Node4_t*, Node16_t*, Node48_t*, Node256_t*>;
  using Iter_v = std::variant<typename Node4_t::Iterator,
                              typename Node16_t::Iterator,
                              typename Node48_t::Iterator,
                              typename Node256_t::Iterator>;
  using Stack_t = std::vector<std::pair<Node_t*, size_t>>;

  /*##########################################################################*
   * Internal constants
   *##########################################################################*/

  /// @brief A flag for indicating variable-length keys.
  static constexpr bool kIsVarKey = std::is_pointer_v<Key>;

  /// @brief The maximum size of keys.
  static constexpr size_t kMaxKeySize = kIsVarKey ? kMaxVarKeySize : sizeof(Key);

 public:
  /*##########################################################################*
   * Public type declarations
   *##########################################################################*/

  /// @brief A class of keys.
  using KeyType = Key;

  /// @brief A class of payloads.
  using PayloadType = Payload;

  /// @brief A buffer for receiving payloads from this index.
  using PayloadBuf = ::dbgroup::index::PayloadBuf<Payload, sizeof(Payload)>;

  /**
   * @brief A class for iterating through scan results.
   *
   */
  class Iterator
  {
    /*########################################################################*
     * Type aliases
     *########################################################################*/

    using IterStack_t = std::vector<std::pair<Node_t*, Iter_v>>;

   public:
    /*########################################################################*
     * Public constructors and assignment operators
     *########################################################################*/

    /**
     * @brief Construct an empty iterator.
     *
     */
    constexpr Iterator() = default;

    /**
     * @brief Construct a new iterator object.
     *
     * @param begin_key a pair of a begin key and its openness (true=closed).
     * @param end_key a pair of an end key and its openness (true=closed).
     * @param root the root node of a tree.
     */
    Iterator(  //
        const ScanKey& begin_key,
        const ScanKey& end_key,
        Node_t* root)
    {
      // check the end key for scanning
      if (end_key) {
        const auto& [e_key, e_len, e_closed] = *end_key;
        std::memcpy(end_key_, ConvertToBinaryData(e_key), e_len);
        end_key_len_ = static_cast<int64_t>(e_len);
        end_is_closed_ = e_closed;
        has_end_key_ = true;
      }

      if (begin_key) {
        // copy the search key to this instance
        const auto& [key, key_len, closed] = *begin_key;
        std::memcpy(key_, ConvertToBinaryData(key), key_len);
        SearchTargetNode(root, static_cast<int64_t>(key_len), closed);
      } else {
        // if the begin key is null, the iterator begins from a root node
        stack_.emplace_back(root, GetEmptyIterator(root));
        container_ = root->GetContainer();
        offset_ = -1;
      }

      // the begin position may not have a live record
      if (!stack_.empty() && !container_.HasPayload()) {  // NOLINT
        ++(*this);
      }
    }

    Iterator(Iterator&&) noexcept = default;
    // NOLINTNEXTLINE(*-magic-numbers): false positive for copying key buffers
    auto operator=(Iterator&&) noexcept -> Iterator& = default;

    // forbid copying
    Iterator(const Iterator&) = delete;
    auto operator=(const Iterator&) -> Iterator& = delete;

    /*########################################################################*
     * Public destructors
     *########################################################################*/

    ~Iterator() = default;

    /*########################################################################*
     * Public operators for iterators
     *########################################################################*/

    /**
     * @retval true if this iterator indicates a live record.
     * @retval false otherwise.
     */
    [[nodiscard]]
    explicit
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
    operator*() const  //
        -> std::pair<Key, Payload>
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
      do {
        Forward();
      } while (!stack_.empty() && !container_.HasPayload());  // NOLINT
    }

    /*########################################################################*
     * Public APIs
     *########################################################################*/

    /**
     * @return A key indicated by the iterator.
     * @note For variable-length keys, this function returns the pointer to an
     * internal buffer, which is invalidated by forwarding or destructing this
     * iterator.
     */
    [[nodiscard]]
    auto
    GetKey() const  //
        -> Key
    {
      return ConvertFromBinaryData<Key>(key_);
    }

    /**
     * @return A payload indicated by the iterator.
     */
    [[nodiscard]]
    auto
    GetPayload() const  //
        -> Payload
    {
      Payload payload{};
      std::memcpy(&payload, &container_, sizeof(Payload));
      return payload;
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
      return sizeof(Payload);
    }

   private:
    /*########################################################################*
     * Internal utilities for forwarding
     *########################################################################*/

    /**
     * @brief Forward this iterator to the next position.
     *
     * Note that the next position may not have a live record.
     */
    void
    Forward()
    {
      auto&& [node, iter] = stack_.back();
      if (container_.HasChild()) {  // NOLINT
        // go down to the next level
        auto* child = container_.GetChild();  // NOLINT
        container_ = child->GetContainer();
        if (CompareWithEndKey(offset_) < 0) {
          // keep parent nodes for backtracking
          stack_.emplace_back(child, GetEmptyIterator(child));
        } else {
          // this path is on the rightmost of a scan range, so just go down
          stack_.front() = std::make_pair(child, GetEmptyIterator(child));
        }
        // stop at the header position because it may include a payload
        return;
      }

      if (IterIsOnHeader(iter)) {
        // if a current position is the header of the rightmost nodes, check a prefix
        if (has_end_key_ && stack_.size() == 1) {
          const auto cmp = node->PrefixCmp(end_key_, end_key_len_);
          if (cmp > 0) {  // a current position exceeds the end key
            stack_.clear();
            return;
          }
          if (cmp < 0) {  // all the remaining child nodes are in the scan range
            has_end_key_ = false;
          }
        }

        // copy a prefix to a current key
        node->CopyPrefixTo(key_, ++offset_);
      }

      // forward the iterator
      ForwardIter(iter);
      while (IterIsEnd(iter)) {
        // backtrack to the upper level
        stack_.pop_back();
        if (stack_.empty()) return;  // scanning has finished
        std::tie(node, iter) = stack_.back();
        offset_ = node->GetLevel();
        ForwardIter(iter);
      }

      // update a current record and check the end condition
      GetRecordFrom(iter);
      stack_.back().second = std::move(iter);
      if (CompareWithEndKey(offset_) > 0) {
        stack_.clear();  // a current position exceeds the end key
      }
    }

    /*########################################################################*
     * Internal wrappers for iterators
     *########################################################################*/

    /**
     * @brief Create an iterator based on a search key.
     *
     * Note that if a target node does not have a search key, the position of an
     * iterator moves to the next record.
     *
     * @param node a node to be iterated.
     * @param partial_key a search key.
     * @param closed a flag for indicating closed-interval.
     * @return an iterator that indicates the position of a search key.
     */
    static auto
    GetIterator(  //
        Node_t* node,
        const uint8_t partial_key,
        const bool closed)  //
        -> Iter_v
    {
      return std::visit([&](auto* n) { return Iter_v{n->GetIterator(partial_key, closed)}; },
                        ConvertToNodeVariant(node));
    }

    /**
     * @param node a node to be iterated.
     * @return an iterator that indicates the begin position of a record region.
     */
    static auto
    GetBeginIterator(  //
        Node_t* node)  //
        -> Iter_v
    {
      return std::visit([](auto* n) { return Iter_v{n->begin()}; }, ConvertToNodeVariant(node));
    }

    /**
     * @param node a node to be iterated.
     * @return an iterator that indicates a header of the node.
     */
    static auto
    GetEmptyIterator(  //
        Node_t* node)  //
        -> Iter_v
    {
      return std::visit([](auto* n) { return Iter_v{n->GetEmptyIterator()}; },
                        ConvertToNodeVariant(node));
    }

    /**
     * @brief Forward a given iterator to the next position.
     *
     * @param iter the internal iterator of a current position.
     */
    static void
    ForwardIter(  //
        Iter_v& iter)
    {
      std::visit([](auto&& it) { ++it; }, iter);
    }

    /**
     * @param iter the internal iterator of a current position.
     * @retval true if the internal iterator reaches its end position.
     * @retval false otherwise.
     */
    static auto
    IterIsEnd(               //
        const Iter_v& iter)  //
        -> bool
    {
      return std::visit([](const auto& it) { return it.IsEnd(); }, iter);
    }

    /**
     * @param iter the internal iterator of a current position.
     * @retval true if the iterator indicates a header.
     * @retval false otherwise.
     */
    static auto
    IterIsOnHeader(          //
        const Iter_v& iter)  //
        -> bool
    {
      return std::visit([](const auto& it) { return it.IsEmpty(); }, iter);
    }

    /**
     * @brief Copy a key/value pair from the record region of a corresponding node.
     *
     * @param iter the internal iterator of a current position.
     */
    void
    GetRecordFrom(  //
        const Iter_v& iter)
    {
      if (IterIsEnd(iter)) {
        container_ = Container{};
        return;
      }
      std::visit([&](const auto& it) { std::tie(key_[offset_], container_) = *it; }, iter);
    }

    /*########################################################################*
     * Internal utilities
     *########################################################################*/

    /**
     * @retval a negative value if the iterator does not reach the end key.
     * @retval a positive value if the iterator has exceeded the end key.
     * @retval zero if the iterator partially/completely matches the end key.
     */
    [[nodiscard]]
    auto
    CompareWithEndKey(              //
        const size_t offset) const  //
        -> int
    {
      if (!has_end_key_ || stack_.size() > 1) return -1;

      const int cur_key = key_[offset];
      const int end_key = end_key_[offset];
      const auto cmp = cur_key - end_key;
      const size_t bottom_offset = end_key_len_ - 1;
      return (!end_is_closed_ && offset == bottom_offset && cmp == 0) ? 1 : cmp;
    }

    /**
     * @brief Search and stack nodes/iterators for scanning.
     *
     * Note that this function assumes that a search key is copied in `key_` before
     * calling this function.
     *
     * @param node a root node for searching.
     * @param key_len the length of a search key.
     * @param closed a flag for indicating the begin position is closed-interval.
     */
    void
    SearchTargetNode(  //
        Node_t* node,
        const int64_t key_len,
        const bool closed)
    {
      // check the leftmost path to find the begin position
      IterStack_t stack{};
      while (true) {
        // check a compressed key
        const auto p_cmp = node->PrefixCmp(key_, key_len);
        if (p_cmp < 0) {
          // the prefix is smaller than the begin key
          container_ = Container{};  // ignore the current position in a parent node
          --offset_;
          break;
        }

        // the prefix is larger than or equal to the begin key
        node->CopyPrefixTo(key_, offset_);
        if (p_cmp > 0 || offset_ >= key_len) {
          // the prefix exceeds the begin key
          auto&& iter = GetBeginIterator(node);
          GetRecordFrom(iter);                        // update key_ and container_
          stack.emplace_back(node, std::move(iter));  // NOLINT
          break;
        }

        // the current node has the same prefix, so search a record region
        const auto partial_key = key_[offset_];
        auto&& iter = GetIterator(node, partial_key, kClosed);
        const auto is_end = IterIsEnd(iter);
        GetRecordFrom(iter);  // update key_ and container_
        stack.emplace_back(node, std::move(iter));

        // check a current record
        if (is_end || key_[offset_] > partial_key) break;  // exceed the search key
        if (offset_ + 1 == key_len) {
          // found the search key
          if (closed) break;
          container_ = Container{};  // ignore the current position
          break;
        }

        // go down to the next level
        if (!container_.HasChild()) {  // NOLINT
          // there is no child node, so begin from the next record
          container_ = Container{};  // ignore the current position
          break;
        }
        node = container_.GetChild();  // NOLINT
        ++offset_;
      }

      // compare the current path with the end key and remove useless nodes
      if (has_end_key_) {
        size_t offset = 0;
        for (auto&& [node, iter] : stack) {
          if (!stack_.empty()) {
            // parents' prefix is smaller than the end key, so copy all the remaining nodes
            stack_.emplace_back(node, std::move(iter));
            continue;
          }

          offset += node->GetPrefixLength();
          const auto p_cmp = node->PrefixCmp(end_key_, end_key_len_);
          const auto r_cmp = CompareWithEndKey(offset++);
          if (p_cmp > 0 || (p_cmp >= 0 && r_cmp > 0)) {
            // the prefix is larger than the end key
            break;
          }
          if (p_cmp < 0 || r_cmp < 0 || &iter == &stack.back().second) {
            // the prefix is smaller than the end key (or the current record matches the
            // closed end key in the bottom node), so the partial tree is to be scanned
            has_end_key_ = p_cmp == 0;
            stack_.emplace_back(node, std::move(iter));
            continue;
          }
          // the prefix is the same with the end key, so we can ignore a current node in scanning
        }
      } else {
        // all the traversed nodes are in the scan range
        stack_ = std::move(stack);
      }
    }

    /*########################################################################*
     * Internal member variables
     *########################################################################*/

    /// the stack of iterators for each level.
    IterStack_t stack_{};

    /// the container of a current position.
    Container container_{};

    /// the offset value of a current position.
    int64_t offset_{0};

    /// the length of the end key if exist.
    int64_t end_key_len_{0};

    /// a flag for indicating this scanning has the end key.
    bool has_end_key_{false};

    /// a flag for indicating the end position is closed-interval.
    bool end_is_closed_{false};

    /// the actual key data of a current position.
    uint8_t key_[kMaxKeySize]{};

    /// the actual key data of the end key.
    uint8_t end_key_[kMaxKeySize]{};
  };

  /*##########################################################################*
   * Public constructors and assignment operators
   *##########################################################################*/

  /**
   * @brief Construct a new adaptive radix tree.
   *
   */
  Art() = default;

  Art(const Art&) = delete;
  Art(Art&&) = delete;

  auto operator=(const Art&) -> Art& = delete;
  auto operator=(Art&&) -> Art& = delete;

  /*##########################################################################*
   * Public destructors
   *##########################################################################*/

  /**
   * @brief Destroy the object.
   *
   */
  ~Art() { DeleteChildren(root_); }

  /*##########################################################################*
   * Public read APIs
   *##########################################################################*/

  /**
   * @brief Read the payload corresponding to a given key if it exists.
   *
   * @param[in] key A search key.
   * @param[in] key_len The length of a target key.
   * @param[out] out A buffer for storing a read payload (ignored if nullptr).
   * @retval true if the key exists.
   * @retval false otherwise.
   * @throws std::invalid_argument if the key length is invalid.
   * @note If this function returns false, the contents of `out` are
   * unspecified.
   */
  auto
  Read(  //
      const Key& key,
      const size_t key_len,
      PayloadBuf* const out)  //
      -> bool
  {
    VerifyKeyLength(key_len);
    const auto* binary_key = ConvertToBinaryData(key);
    auto&& stack = SearchTargetNode(binary_key, key_len);
    auto [node, offset] = stack.back();
    if (offset < key_len - 1) return false;  // prefix matching failed

    if (offset < key_len) {
      // search a payload in a current node
      auto* container = SearchContainer(node, binary_key[offset]);
      if (!container) return false;
      if (!container->HasChild()) return CopyPayload(container->GetPayload(), out);
      node = container->GetChild();  // check child's header
    }

    // a node may have a payload in its header
    return CopyPayload(node->GetPayload(), out);
  }

  /**
   * @brief Perform a range scan in forward order with given keys.
   *
   * @param begin_key A pair of a begin key and its openness (true=closed).
   * @param end_key A pair of an end key and its openness (true=closed).
   * @return An iterator for accessing the records in forward order.
   * @throws std::invalid_argument if the length of a given key is invalid.
   */
  [[nodiscard]]
  auto
  Scan(  //
      const ScanKey& begin_key = std::nullopt,
      const ScanKey& end_key = std::nullopt)  //
      -> Iterator
  {
    VerifyScanKeys(begin_key, end_key);
    return Iterator{begin_key, end_key, root_};
  }

  /*##########################################################################*
   * Public write APIs
   *##########################################################################*/

  /**
   * @brief Write (i.e., put) a given key/payload pair.
   *
   * @param key A target key.
   * @param key_len The length of a target key.
   * @param payload A target payload.
   * @param pay_len The length of a target payload.
   * @param merger A function for merging payloads.
   * @throws std::invalid_argument if the key or payload length is invalid.
   */
  void
  Write(  //
      const Key& key,
      const size_t key_len,
      const Payload& payload,
      const size_t pay_len,
      Merger<Payload, Payload> merger = nullptr)
  {
    VerifyKeyLength(key_len);
    VerifyPayloadLength(pay_len);
    const auto* binary_key = ConvertToBinaryData(key);
    auto&& stack = SearchTargetNode(binary_key, key_len);
    auto [node, offset] = stack.back();
    if (offset < key_len - 1 || offset < node->GetLevel()) {
      // prefix matching failed
      InsertNewNodes(stack, binary_key, key_len, payload);
      return;
    }

    if (offset < key_len) {
      // a node may have a payload in its record region
      const auto partial_key = binary_key[offset];
      auto* container = SearchContainer(node, partial_key);
      if (!container) {
        // there is no the same key, so insert a new record
        if (!node->HasCapacity()) {
          // the node is full, so swap to a new node with more capacity
          node = ExpandNode(stack, binary_key);
        }
        InsertRecord(node, partial_key, payload);
        return;
      }

      // there is a duplicate key, so check it is a child node
      if (!container->HasChild()) {
        if (const auto& cur = container->GetPayload(); cur) {
          container->SetPayload(MergePayload(*cur, payload, merger));
        } else {
          // a record has been deleted, so reuse it
          node->AddDeletedCount(-1);
          container->SetPayload(payload);
        }
        return;
      }
      node = container->GetChild();  // check child's header
    }

    // a node may have a payload in its header
    if (const auto& cur = node->GetPayload(); cur) {
      node->SetPayload(MergePayload(*cur, payload, merger));
    } else {
      node->SetPayload(payload);
    }
  }

  /**
   * @brief Insert a given key/payload pair.
   *
   * @param[in] key A target key.
   * @param[in] key_len The length of a target key.
   * @param[in] payload A target payload.
   * @param[in] pay_len The length of a target payload.
   * @param[out] old A buffer for storing an existing payload (ignored if nullptr).
   * @retval true if a new record is inserted.
   * @retval false if the key exists.
   * @throws std::invalid_argument if the key or payload length is invalid.
   */
  auto
  Insert(  //
      const Key& key,
      const size_t key_len,
      const Payload& payload,
      const size_t pay_len,
      PayloadBuf* const old = nullptr)  //
      -> bool
  {
    VerifyKeyLength(key_len);
    VerifyPayloadLength(pay_len);
    const auto* binary_key = ConvertToBinaryData(key);
    auto&& stack = SearchTargetNode(binary_key, key_len);
    auto [node, offset] = stack.back();
    if (offset < key_len - 1 || offset < node->GetLevel()) {
      // prefix matching failed
      InsertNewNodes(stack, binary_key, key_len, payload);
      return true;
    }

    if (offset < key_len) {
      // a node may have a payload in its record region
      const auto partial_key = binary_key[offset];
      auto* container = SearchContainer(node, partial_key);
      if (!container) {
        // there is no the same key, so insert a new record
        if (!node->HasCapacity()) {
          // the node is full, so swap to a new node with more capacity
          node = ExpandNode(stack, binary_key);
        }
        InsertRecord(node, partial_key, payload);
        return true;
      }

      // there is a duplicate key, so check uniqueness
      if (CopyPayload(container->GetPayload(), old)) return false;
      if (!container->HasChild()) {
        // a record has been deleted, so reuse it
        node->AddDeletedCount(-1);
        container->SetPayload(payload);
        return true;
      }
      node = container->GetChild();  // check child's header
    }

    // a node may have a payload in its header
    if (CopyPayload(node->GetPayload(), old)) return false;
    node->SetPayload(payload);
    return true;
  }

  /**
   * @brief Update a record using a given key/payload pair.
   *
   * @tparam T A class of a given payload (only `Payload` is supported).
   * @param[in] key A target key.
   * @param[in] key_len The length of a target key.
   * @param[in] payload A target payload.
   * @param[in] pay_len The length of a target payload.
   * @param[out] old A buffer for storing a previous payload (ignored if nullptr).
   * @param[in] merger A function for merging payloads.
   * @retval true if the key exists (i.e., succeeded).
   * @retval false otherwise.
   * @throws std::invalid_argument if the key or payload length is invalid.
   */
  template <class T = Payload>
  auto
  Update(  //
      const Key& key,
      const size_t key_len,
      const std::type_identity_t<T>& payload,
      const size_t pay_len,
      PayloadBuf* const old = nullptr,
      Merger<Payload, T> merger = nullptr)  //
      -> bool
  {
    static_assert(std::is_same_v<T, Payload>, "The update API requires the Payload type.");
    VerifyKeyLength(key_len);
    VerifyPayloadLength(pay_len);
    const auto* binary_key = ConvertToBinaryData(key);
    auto&& stack = SearchTargetNode(binary_key, key_len);
    auto [node, offset] = stack.back();
    if (offset < key_len - 1) return false;  // prefix matching failed

    if (offset < key_len) {
      // a node may have a payload in its record region
      const auto partial_key = binary_key[offset];
      auto* container = SearchContainer(node, partial_key);
      if (!container) return false;  // there is no the same key

      // there is a duplicate key, so check it is a child node
      if (!container->HasChild()) {
        const auto& cur = container->GetPayload();
        if (!cur) return false;
        CopyPayload(cur, old);
        container->SetPayload(MergePayload(*cur, payload, merger));
        return true;
      }
      node = container->GetChild();  // check child's header
    }

    // a node may have a payload in its header
    const auto& cur = node->GetPayload();
    if (!cur) return false;
    CopyPayload(cur, old);
    node->SetPayload(MergePayload(*cur, payload, merger));
    return true;
  }

  /**
   * @brief Delete a record using a given key.
   *
   * @param[in] key A target key.
   * @param[in] key_len The length of a target key.
   * @param[out] old A buffer for storing a deleted payload (ignored if nullptr).
   * @retval true if the key exists (i.e., succeeded).
   * @retval false otherwise.
   * @throws std::invalid_argument if the key length is invalid.
   */
  auto
  Delete(  //
      const Key& key,
      const size_t key_len,
      PayloadBuf* const old = nullptr)  //
      -> bool
  {
    VerifyKeyLength(key_len);
    const auto* binary_key = ConvertToBinaryData(key);
    auto&& stack = SearchTargetNode(binary_key, key_len);
    auto [node, offset] = stack.back();
    if (offset < key_len - 1) return false;  // prefix matching failed

    if (offset < key_len) {
      // a node may have a payload in its record region
      const auto partial_key = binary_key[offset];
      auto* container = SearchContainer(node, partial_key);
      if (!container) return false;  // there is no the same key

      // there is a duplicate key, so check existence
      if (CopyPayload(container->GetPayload(), old)) {
        // a payload has been embedded
        *container = Container{};
        node->AddDeletedCount(1);
        if (node->CanShrink()) {
          ShrinkNode(stack, binary_key);
        }
        return true;
      }
      if (!container->HasChild()) return false;  // a payload has been deleted
      node = container->GetChild();              // check child's header
    }

    // a node may have a payload in its header
    if (!CopyPayload(node->GetPayload(), old)) return false;
    node->DeletePayloadIfExist();
    return true;
  }

 private:
  /*##########################################################################*
   * Internal utilities for public APIs
   *##########################################################################*/

  /**
   * @brief Check whether a given key length is valid.
   *
   * Variable-length keys must have from one to `kMaxVarKeySize` bytes, and
   * fixed-length keys must have just `sizeof(Key)` bytes.
   *
   * @param key_len The length of a target key.
   * @throws std::invalid_argument if the key length is invalid.
   */
  static void
  VerifyKeyLength(  //
      const size_t key_len)
  {
    if constexpr (kIsVarKey) {
      if (key_len == 0 || key_len > kMaxVarKeySize) [[unlikely]] {
        throw std::invalid_argument{"The key length must be in [1, kMaxVarKeySize]."};
      }
    } else {
      if (key_len != sizeof(Key)) [[unlikely]] {
        throw std::invalid_argument{"The key length must be equal to sizeof(Key)."};
      }
    }
  }

  /**
   * @brief Check whether a given payload length is valid.
   *
   * @param pay_len The length of a target payload.
   * @throws std::invalid_argument if the payload length is not `sizeof(Payload)`.
   */
  static void
  VerifyPayloadLength(  //
      const size_t pay_len)
  {
    if (pay_len != sizeof(Payload)) [[unlikely]] {
      throw std::invalid_argument{"The payload length must be equal to sizeof(Payload)."};
    }
  }

  /**
   * @brief Check whether given scan keys have valid lengths.
   *
   * @param begin_key A begin key of a range scan (if exist).
   * @param end_key An end key of a range scan (if exist).
   * @throws std::invalid_argument if the length of a given key is invalid.
   */
  static void
  VerifyScanKeys(  //
      const ScanKey& begin_key,
      const ScanKey& end_key)
  {
    if (begin_key) {
      VerifyKeyLength(std::get<1>(*begin_key));
    }
    if (end_key) {
      VerifyKeyLength(std::get<1>(*end_key));
    }
  }

  /**
   * @brief Copy a given payload into a buffer if it exists.
   *
   * @param[in] payload A target payload if exist.
   * @param[out] out A buffer for storing the payload (ignored if nullptr).
   * @retval true if the payload exists.
   * @retval false otherwise.
   */
  static auto
  CopyPayload(  //
      const std::optional<Payload>& payload,
      PayloadBuf* const out)  //
      -> bool
  {
    if (!payload) return false;
    if (out) {
      std::memcpy(out->data, &(*payload), sizeof(Payload));
      out->len = sizeof(Payload);
    }
    return true;
  }

  /**
   * @param cur The current payload.
   * @param payload A given payload.
   * @param merger A function for merging payloads.
   * @return A merged payload if `merger` is given, `payload` otherwise.
   */
  static auto
  MergePayload(  //
      const Payload& cur,
      const Payload& payload,
      Merger<Payload, Payload> merger)  //
      -> Payload
  {
    if (!merger) return payload;

    Payload merged{};
    merger(&cur, sizeof(Payload), &payload, sizeof(Payload), &merged);
    return merged;
  }

  /*##########################################################################*
   * Internal wrapper functions for each node type
   *##########################################################################*/

  static auto
  ConvertToNodeVariant(  //
      Node_t* node)      //
      -> Node_v
  {
    switch (node->GetNodeType()) {
      case NodeType::kNode4:
        return Node_v{reinterpret_cast<Node4_t*>(node)};
      case NodeType::kNode16:
        return Node_v{reinterpret_cast<Node16_t*>(node)};
      case NodeType::kNode48:
        return Node_v{reinterpret_cast<Node48_t*>(node)};
      case NodeType::kNode256:
        return Node_v{reinterpret_cast<Node256_t*>(node)};
      default:
        assert(false);  // do nothing (codes do not reach here)
        return Node_v{};
    }
  }

  /**
   * @brief Search a payload container by using a given key.
   *
   * @param node a node to be searched.
   * @param partial_key a search key.
   * @retval a container address if this node includes the given key.
   * @retval nullptr otherwise.
   */
  static auto
  SearchContainer(  //
      Node_t* node,
      const uint8_t partial_key)  //
      -> Container*
  {
    return std::visit([&](auto* n) { return n->SearchContainer(partial_key); },
                      ConvertToNodeVariant(node));
  }

  /**
   * @brief Insert a given key and payload pair to a given node.
   *
   * Note that this function does not check key's uniqueness.
   *
   * @tparam T a target class (NodeHeader * or Payload).
   * @param node a target node.
   * @param key a partial key to be inserted.
   * @param payload a payload to be inserted.
   */
  template <class T>
  static void
  InsertRecord(  //
      Node_t* node,
      const uint8_t key,
      const T payload)
  {
    std::visit([&](auto* n) { n->InsertRecord(key, payload); }, ConvertToNodeVariant(node));
  }

  /**
   * @brief Update a child node with a given key.
   *
   * @param node a target node.
   * @param key a partial key to be updated.
   * @param child a new child node.
   */
  static void
  UpdateChild(  //
      Node_t* node,
      const uint8_t key,
      Node_t* child)
  {
    std::visit([&](auto* n) { n->UpdateChild(key, child); }, ConvertToNodeVariant(node));
  }

  /**
   * @brief Delete child nodes recursively.
   *
   * @param node a root node to be deleted.
   */
  static void
  DeleteChildren(  //
      Node_t* node)
  {
    try {
      std::visit(
          [](auto* n) {
            for (auto&& iter = n->begin(); iter != n->end(); ++iter) {
              auto [key, container] = *iter;
              if (container.HasChild()) {              // NOLINT
                DeleteChildren(container.GetChild());  // NOLINT
              }
            }
          },
          ConvertToNodeVariant(node));
    } catch (std::bad_variant_access& e) {  // NOLINT(bugprone-empty-catch)
      // ignore bad accesses (variants of node pointers never become valueless)
    }

    delete node;
  }

  /**
   * @brief Expand a given node to the upper capacity.
   *
   * @param stack a stack of traversed nodes.
   * @param key a binary key.
   * @return an expanded node.
   */
  auto
  ExpandNode(  //
      Stack_t& stack,
      const uint8_t* key)  //
      -> Node_t*
  {
    // create an expanded node
    auto* node = stack.back().first;
    auto* new_node = std::visit([](auto* n) { return n->Expand(); }, ConvertToNodeVariant(node));

    // apply the changes to the tree
    stack.pop_back();
    if (stack.empty()) {
      // the root node has been expanded
      root_ = new_node;
    } else {
      // update the parent node
      auto [parent, parent_offset] = stack.back();
      UpdateChild(parent, key[parent_offset + parent->GetPrefixLength()], new_node);
    }

    delete node;
    return new_node;
  }

  /**
   * @brief Shrink a given node to the lower capacity.
   *
   * @param stack a stack of traversed nodes.
   * @param key a binary key.
   */
  void
  ShrinkNode(  //
      Stack_t& stack,
      const uint8_t* key)
  {
    // create a shrinked node
    auto* node = stack.back().first;
    auto* new_node = std::visit([](auto* n) { return n->Shrink(); }, ConvertToNodeVariant(node));

    // apply the changes to the tree
    stack.pop_back();
    if (stack.empty()) {
      if (!new_node) return;  // keep a root node even if it is empty

      // the root node has been shrinked
      root_ = new_node;
    } else {
      // update the parent node
      auto [parent, parent_offset] = stack.back();
      const auto parent_key = key[parent_offset + parent->GetPrefixLength()];

      // swap the old child for the new one
      UpdateChild(parent, parent_key, new_node);
      if (!new_node) {
        // the child node is empty, so it has been removed from the tree
        parent->AddDeletedCount(1);
        if (parent->CanShrink()) {
          ShrinkNode(stack, key);  // shrink the parent node recursively
        }
      }
    }

    delete node;
  }

  /*##########################################################################*
   * Internal utilities
   *##########################################################################*/

  /**
   * @brief Create and insert new nodes for a given key/payload pair.
   *
   * @param stack a stack of traversed nodes.
   * @param key a binary key.
   * @param key_len the length of a key.
   * @param payload a payload to be inserted.
   */
  void
  InsertNewNodes(  //
      Stack_t& stack,
      const uint8_t* key,
      const size_t key_len,
      const Payload payload)
  {
    auto [node, offset] = stack.back();
    if (!node) {
      // the current node has the same prefix
      // create new nodes and insert it to the current node
      const auto partial_key = key[offset++];
      auto* new_node = Node4_t::CreateNodes(key, key_len, offset, payload);
      stack.pop_back();           // remove a dummy element
      node = stack.back().first;  // get the current node
      if (!node->HasCapacity()) {
        // the node is full, so swap to a new node with more capacity
        node = ExpandNode(stack, key);
        InsertRecord(node, partial_key, new_node);
        return;
      }

      // the node has free space, so check a deleted record before insertion
      auto* container = SearchContainer(node, partial_key);
      if (!container) {
        // there is no the same key, so insert a new record
        InsertRecord(node, partial_key, new_node);
        return;
      }

      // there is a deleted record, so reuse it
      node->AddDeletedCount(-1);
      *container = Container{new_node};
      return;
    }

    // the current node does not have the same prefix
    // create a new inner node with a partial-prefix key
    const auto match_len = node->GetMatchLengthWithPrefix(key, key_len, offset);
    auto* new_inner = new Node4_t{key, offset, match_len};

    // insert new inner/leaf nodes
    offset += match_len;
    const auto partial_key = key[offset++];
    if (offset < key_len) {
      auto* new_node = Node4_t::CreateNodes(key, key_len, offset, payload);
      new_inner->InsertRecord(partial_key, new_node);
    } else {
      new_inner->InsertRecord(partial_key, payload);
    }

    // insert the original inner node
    new_inner->InsertRecord(node->GetPrefixAt(match_len), node);
    node->ReducePrefix(match_len + 1);

    // update a child pointer in the parent node
    stack.pop_back();
    auto [parent, parent_offset] = stack.back();
    const auto parent_key = key[parent_offset + parent->GetPrefixLength()];
    UpdateChild(parent, parent_key, reinterpret_cast<Node_t*>(new_inner));
  }

  /**
   * @brief Search a leaf node by using a given key.
   *
   * Note that if there is no completely matched path with the given key, a returned
   * stack will contain only nodes with the same prefix as the given key.
   *
   * @param key a binary key.
   * @param key_len the length of a key.
   * @return a stack of traversed nodes with its offset.
   */
  auto
  SearchTargetNode(  //
      const uint8_t* key,
      const int64_t key_len) const  //
      -> Stack_t
  {
    Stack_t stack{};
    stack.reserve(sizeof(Key));
    auto* node = root_;
    int64_t offset = 0;
    stack.emplace_back(node, offset);

    while (node->HasSamePrifixWith(key, key_len, offset)) {
      if (offset + 1 >= key_len) {
        // reach the leaf node for a give key
        stack.back().second = offset;
        break;
      }

      // go down to the next level
      const auto* container = SearchContainer(node, key[offset]);
      if (!container || !container->HasChild()) {
        stack.emplace_back(nullptr, offset);  // set a dummy pointer with offset
        break;
      }
      node = container->GetChild();
      ++offset;
      stack.emplace_back(node, offset);
    }

    return stack;
  }

  /*##########################################################################*
   * Static assertions
   *##########################################################################*/

  static_assert(  //
      IsTriviallyCopyable<Key>(),
      "A key type must be trivially copyable (i.e., copyable with std::memcpy).");

  static_assert(  //
      !IsVarLenData<Payload>() && std::is_trivially_copyable_v<Payload>,
      "A payload type must have a fixed length and be trivially copyable.");

  static_assert(  //
      kMaxKeySize < (1UL << component::kLevelBitNum),
      "The maximum key length must be less than the capacity of node levels.");

  /*##########################################################################*
   * Internal member variables
   *##########################################################################*/

  /// @brief The root node of this tree.
  Node_t* root_{reinterpret_cast<Node_t*>(new Node4_t{})};
};

/**
 * @brief ARTs with APIs returning `std::optional`.
 *
 * @tparam Key A class of stored keys.
 * @tparam Payload A class of stored payloads.
 * @note This class is defined by inheritance instead of an alias template so
 * that it can receive pack expansions as its template arguments.
 */
template <class Key, class Payload>
class ArtFixLen : public FixLenWrapper<Art<Key, Payload>>
{
  /*##########################################################################*
   * Type aliases
   *##########################################################################*/

  using Wrapper = FixLenWrapper<Art<Key, Payload>>;

 public:
  /*##########################################################################*
   * Public constructors and assignment operators
   *##########################################################################*/

  using Wrapper::Wrapper;
};

}  // namespace dbgroup::index::art

#endif  // ART_DBGROUP_INDEX_ART_ART_HPP_
