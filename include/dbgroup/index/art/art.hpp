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
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <optional>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

// our libraries
#include <dbgroup/index/fix_len_wrapper.hpp>
#include <dbgroup/index/utility.hpp>

// local sources
#include "dbgroup/index/art/component/common.hpp"
#include "dbgroup/index/art/component/node.hpp"
#include "dbgroup/index/art/component/node_16.hpp"
#include "dbgroup/index/art/component/node_256.hpp"
#include "dbgroup/index/art/component/node_4.hpp"
#include "dbgroup/index/art/component/node_48.hpp"
#include "dbgroup/index/art/component/node_header.hpp"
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
 * @tparam Delta A class for representing delta updates.
 * @note By default, only `std::byte *` keys and payloads are treated as
 * variable-length data (specialize `::dbgroup::index::IsVarLenData` for other
 * types). Fixed-length payloads of at most eight bytes are embedded into nodes,
 * and the other payloads are allocated separately.
 * @note The APIs of this class are not thread-safe.
 */
template <class Key, class Payload, class Delta = Payload>
class Art
{
  /*##########################################################################*
   * Internal types
   *##########################################################################*/

  using ScanKey = std::optional<std::tuple<Key, size_t, bool>>;
  using NodeType = component::NodeType;
  using Node = component::NodeHeader<Payload>;
  using Record = typename Node::Record;
  using RecordRef = typename Node::RecordRef;
  using PayWOPtr = WOPtr<Payload>;
  using Node4 = component::Node4<Payload>;
  using Node16 = component::Node16<Payload>;
  using Node48 = component::Node48<Payload>;
  using Node256 = component::Node256<Payload>;
  using NodeIter = component::NodeIterator<Payload>;
  using NodeSnapshot = component::NodeSnapshot<Payload>;
  using Stack = std::vector<std::pair<Node*, size_t>>;

 public:
  /*##########################################################################*
   * Public type declarations
   *##########################################################################*/

  /// @brief A class of keys.
  using KeyType = Key;

  /// @brief A class of payloads.
  using PayloadType = Payload;

  /// @brief A buffer for receiving payloads from this index.
  using PayloadBuf = ::dbgroup::index::PayloadBuf<Payload, kMaxVarPaySize>;

  /**
   * @brief A class for iterating through scan results.
   *
   * @tparam kForward A flag for indicating forward or backward order.
   */
  template <bool kForward = true>
  class Iterator;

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
  ~Art() { DeleteTree(root_); }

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
    if (offset < key_len - 1 || offset < node->GetLevel()) return false;  // prefix matching failed

    if (offset < key_len) {
      // search a payload in a current node
      auto record = node->SearchRecord(binary_key[offset]);
      if (!record) return false;
      if (!record.HasChild()) return CopyPayload(record, out);
      node = record.GetChild();  // check child's header
    }

    // a node may have a payload in its header
    return CopyPayload(node->GetPayloadRef(), out);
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
      -> Iterator<true>
  {
    VerifyScanKeys(begin_key, end_key);
    return Iterator<true>{begin_key, end_key, root_};
  }

  /**
   * @brief Perform a range scan in backward order with given keys.
   *
   * @param begin_key A pair of a begin key and its openness (true=closed).
   * @param end_key A pair of an end key and its openness (true=closed).
   * @return An iterator for accessing the records in backward order.
   * @throws std::invalid_argument if the length of a given key is invalid.
   */
  [[nodiscard]]
  auto
  ScanBackward(  //
      const ScanKey& begin_key = std::nullopt,
      const ScanKey& end_key = std::nullopt)  //
      -> Iterator<false>
  {
    VerifyScanKeys(begin_key, end_key);
    return Iterator<false>{begin_key, end_key, root_};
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
   * @note This function is the alias of `Upsert`.
   */
  void
  Write(  //
      const Key& key,
      const size_t key_len,
      const Payload& payload,
      const size_t pay_len,
      Merger<Payload, Payload> merger = nullptr)
  {
    Upsert(key, key_len, payload, pay_len, nullptr, merger);
  }

  /**
   * @brief Upsert (update or insert) a given key/payload pair.
   *
   * @param[in] key A target key.
   * @param[in] key_len The length of a target key.
   * @param[in] payload A target payload.
   * @param[in] pay_len The length of a target payload.
   * @param[out] old A buffer for storing a previous payload (ignored if
   * nullptr).
   * @param[in] merger A function for merging payloads.
   * @retval true if an existing record is updated.
   * @retval false if a new record is inserted.
   * @throws std::invalid_argument if the key or payload length is invalid.
   */
  auto
  Upsert(  //
      const Key& key,
      const size_t key_len,
      const Payload& payload,
      const size_t pay_len,
      PayloadBuf* const old = nullptr,
      Merger<Payload, Payload> merger = nullptr)  //
      -> bool
  {
    VerifyKeyLength(key_len);
    VerifyPayloadLength(pay_len);
    const auto* binary_key = ConvertToBinaryData(key);
    const void* src = GetSrcAddr(payload);
    RecordRef record{};
    auto&& stack = SearchTargetNode(binary_key, key_len, &record);
    auto [node, offset] = stack.back();
    if (offset < key_len - 1 || offset < node->GetLevel()) {
      // prefix matching failed
      InsertNewNodes(stack, record, binary_key, key_len, Record::FromPayload(src, pay_len));
      return false;
    }

    if (offset < key_len) {
      // a node may have a payload in its record region
      const auto partial_key = binary_key[offset];
      record = node->SearchRecord(partial_key);
      if (!record) {
        // the key does not exist, so insert a new record
        if (!node->HasCapacity()) {
          // the node is full, so swap to a new node with more capacity
          node = ExpandNode(stack, binary_key);
        }
        node->InsertRecord(partial_key, Record::FromPayload(src, pay_len));
        return false;
      }

      // there is a duplicate key, so check it is a child node
      if (!record.HasChild()) {
        if (record.HasPayload()) {
          StorePayload(record, src, pay_len, old, merger);
          return true;
        }
        // a record has been deleted, so reuse it
        node->AddDeletedCount(-1);
        record.SetPayload(src, pay_len);
        return false;
      }
      node = record.GetChild();  // check child's header
    }

    // a node may have a payload in its header
    auto&& header = node->GetPayloadRef();
    if (header.HasPayload()) {
      StorePayload(header, src, pay_len, old, merger);
      return true;
    }
    header.SetPayload(src, pay_len);
    return false;
  }

  /**
   * @brief Insert a given key/payload pair.
   *
   * @param[in] key A target key.
   * @param[in] key_len The length of a target key.
   * @param[in] payload A target payload.
   * @param[in] pay_len The length of a target payload.
   * @param[out] old A buffer for storing an existing payload (ignored if
   * nullptr).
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
    const void* src = GetSrcAddr(payload);
    RecordRef record{};
    auto&& stack = SearchTargetNode(binary_key, key_len, &record);
    auto [node, offset] = stack.back();
    if (offset < key_len - 1 || offset < node->GetLevel()) {
      // prefix matching failed
      InsertNewNodes(stack, record, binary_key, key_len, Record::FromPayload(src, pay_len));
      return true;
    }

    if (offset < key_len) {
      // a node may have a payload in its record region
      const auto partial_key = binary_key[offset];
      record = node->SearchRecord(partial_key);
      if (!record) {
        // the key does not exist, so insert a new record
        if (!node->HasCapacity()) {
          // the node is full, so swap to a new node with more capacity
          node = ExpandNode(stack, binary_key);
        }
        node->InsertRecord(partial_key, Record::FromPayload(src, pay_len));
        return true;
      }

      // there is a duplicate key, so check uniqueness
      if (CopyPayload(record, old)) return false;
      if (!record.HasChild()) {
        // a record has been deleted, so reuse it
        node->AddDeletedCount(-1);
        record.SetPayload(src, pay_len);
        return true;
      }
      node = record.GetChild();  // check child's header
    }

    // a node may have a payload in its header
    auto&& header = node->GetPayloadRef();
    if (CopyPayload(header, old)) return false;
    header.SetPayload(src, pay_len);
    return true;
  }

  /**
   * @brief Update a record using a given key/payload pair.
   *
   * @tparam T A delta-payload class (`Payload` or `Delta`).
   * @param[in] key A target key.
   * @param[in] key_len The length of a target key.
   * @param[in] payload A target payload or delta.
   * @param[in] pay_len The length of a target payload or delta.
   * @param[out] old A buffer for storing a previous payload (ignored if
   * nullptr).
   * @param[in] merger A function for merging payloads.
   * @retval true if the key exists (i.e., succeeded).
   * @retval false otherwise.
   * @throws std::invalid_argument if the key or payload length is invalid.
   * @note A delta (i.e., `T` is not `Payload`) requires `merger`.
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
    static_assert(                                               //
        std::is_same_v<T, Payload> || std::is_same_v<T, Delta>,  //
        "The update API requires the pre-defined Payload or Delta types.");
    VerifyKeyLength(key_len);
    VerifyPayloadLength<T>(pay_len);
    const auto* binary_key = ConvertToBinaryData(key);
    auto&& stack = SearchTargetNode(binary_key, key_len);
    auto [node, offset] = stack.back();
    if (offset < key_len - 1 || offset < node->GetLevel()) return false;  // prefix matching failed

    if (offset < key_len) {
      // a node may have a payload in its record region
      const auto partial_key = binary_key[offset];
      auto record = node->SearchRecord(partial_key);
      if (!record) return false;  // the key does not exist

      // there is a duplicate key, so check it is a child node
      if (!record.HasChild()) {
        if (!record.HasPayload()) return false;
        StorePayload<T>(record, GetSrcAddr(payload), pay_len, old, merger);
        return true;
      }
      node = record.GetChild();  // check child's header
    }

    // a node may have a payload in its header
    auto&& header = node->GetPayloadRef();
    if (!header.HasPayload()) return false;
    StorePayload<T>(header, GetSrcAddr(payload), pay_len, old, merger);
    return true;
  }

  /**
   * @brief Delete a record using a given key.
   *
   * @param[in] key A target key.
   * @param[in] key_len The length of a target key.
   * @param[out] old A buffer for storing a deleted payload (ignored if
   * nullptr).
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
    if (offset < key_len - 1 || offset < node->GetLevel()) return false;  // prefix matching failed

    if (offset < key_len) {
      // a node may have a payload in its record region
      const auto partial_key = binary_key[offset];
      auto record = node->SearchRecord(partial_key);
      if (!record) return false;  // the key does not exist

      // there is a duplicate key, so check existence
      if (CopyPayload(record, old)) {
        // a payload has been embedded
        record.Clear();
        node->AddDeletedCount(1);
        if (node->CanShrink()) {
          ShrinkNode(stack, binary_key);
        }
        return true;
      }
      if (!record.HasChild()) return false;  // a payload has been deleted

      // a child node may have a payload in its header
      auto* child = record.GetChild();
      auto&& header = child->GetPayloadRef();
      if (!CopyPayload(header, old)) return false;
      header.Clear();
      if (child->CanShrink()) {
        // the child node may become empty, so remove/shrink it (note that
        // `ShrinkNode` requires the offsets of parent nodes before their prefixes)
        stack.back().second = offset - node->GetPrefixLength();
        stack.emplace_back(child, offset + 1);
        ShrinkNode(stack, binary_key);
      }
      return true;
    }

    // a node may have a payload in its header
    auto&& header = node->GetPayloadRef();
    if (!CopyPayload(header, old)) return false;
    header.Clear();
    return true;
  }

  /*##########################################################################*
   * Public utilities
   *##########################################################################*/

  /**
   * @brief Bulkload specified key/payload pairs.
   *
   * This function constructs a tree from sorted entries in a top-down manner,
   * so the entries must be unique and sorted in ascending order.
   *
   * @tparam Entry A container of a key/payload pair.
   * @param entries All entries for bulkload.
   * @param thread_num The number of threads used for bulkload.
   * @param leaf_fill Ignored (only for compatibility with other indexes).
   * @param inner_fill Ignored (only for compatibility with other indexes).
   * @throws std::invalid_argument if the entries have invalid key/payload
   * lengths or are not sorted without duplicates.
   * @throws std::logic_error if this index is not empty.
   * @note For variable-length payloads, each entry must be a tuple of a key, a
   * payload, the length of the key, and the length of the payload. If an
   * exception is thrown, this index remains empty and the nodes constructed so
   * far are released.
   */
  template <class Entry>
  void
  Bulkload(  //
      const std::vector<Entry>& entries,
      const size_t thread_num = 1,
      [[maybe_unused]] const double leaf_fill = 1.0,
      [[maybe_unused]] const double inner_fill = 1.0)
  {
    static_assert(  //
        !IsVarLenData<Payload>() || std::tuple_size_v<Entry> == 4,
        "Bulkload entries for variable-length payloads must include their lengths.");
    VerifyEmptiness();
    if (entries.empty()) return;

    // copy binary keys because ConvertToBinaryData may reuse its buffer
    auto&& keys = CopyBinaryKeys(entries);
    auto* root = BuildRecords(entries, keys, 0, entries.size(), 0, 0, thread_num);
    Node::Delete(root_);
    root_ = root;
  }

  /**
   * @retval 1st: The actual usage of this index.
   * @retval 2nd: The allocated memory amount for this index.
   */
  [[nodiscard]]
  auto
  MemoryUsage() const  //
      -> std::pair<size_t, size_t>
  {
    size_t total_used{};
    size_t total_alloc{};
    const auto& usage = MemoryUsageDetailed();
    for (const auto& [used, allocated] : usage) {
      total_used += used;
      total_alloc += allocated;
    }
    return {total_used, total_alloc};
  }

  /**
   * @return The memory usage of each depth (i.e., the root is at zero).
   * @retval 1st: The actual usage of nodes and payload blocks.
   * @retval 2nd: The allocated memory amount for nodes and payload blocks.
   * @note Payloads that are not inlined into nodes (i.e., long or
   * variable-length payloads) are counted at the depths of their nodes.
   */
  [[nodiscard]]
  auto
  MemoryUsageDetailed() const  //
      -> std::vector<std::pair<size_t, size_t>>
  {
    std::vector<std::pair<size_t, size_t>> usage{};
    TraverseAllNodes(root_, 0, [&](Node* node, const size_t depth) {
      if (usage.size() <= depth) {
        usage.resize(depth + 1);
      }
      auto& [used, allocated] = usage[depth];
      node->Visit([&](auto* n) {
        used += n->Usage();
        allocated += sizeof(*n);
        for (auto [key, record] : *n) {
          const auto block_size = record.GetBlockSize();  // zero for child nodes
          used += block_size;
          allocated += block_size;
        }
      });
      const auto block_size = node->GetRecord().GetBlockSize();
      used += block_size;
      allocated += block_size;
    });
    return usage;
  }

  /*##########################################################################*
   * Public type definitions
   *##########################################################################*/

  template <bool kForward>
  class Iterator
  {
    /*########################################################################*
     * Internal types
     *########################################################################*/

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
    };

    using IterStack = std::vector<Level>;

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
     * @param begin_key A pair of a begin key and its openness (true=closed).
     * @param end_key A pair of an end key and its openness (true=closed).
     * @param root The root node of a tree.
     */
    Iterator(  //
        const ScanKey& begin_key,
        const ScanKey& end_key,
        Node* root)
    {
      if constexpr (kForward) {
        SetEndKey(end_key);
        if (begin_key) {
          // copy the search key to this instance
          const auto& [key, key_len, closed] = *begin_key;
          std::memcpy(key_, ConvertToBinaryData(key), key_len);
          TrimStackWithEndKey(SearchBeginPath(root, static_cast<int64_t>(key_len), closed));
        } else {
          MoveToLeftmost(root);
        }

        // the begin position may not have a live record
        if (!stack_.empty() && !record_.HasPayload()) {
          ++(*this);
        }

        // an open begin key may be found in the header of a child node
        if (begin_key && !std::get<2>(*begin_key) && !stack_.empty()) {
          const auto& [key, key_len, closed] = *begin_key;
          if (GetKeyLength() == key_len
              && std::memcmp(key_, ConvertToBinaryData(key), key_len) == 0) {
            ++(*this);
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
          SearchEndPath(root, static_cast<int64_t>(key_len), closed);
        } else {
          MoveToRightmost(root);
        }

        // the begin position may not have a live record
        if (!stack_.empty() && !record_.HasPayload()) {
          ++(*this);
        } else {
          StopIfBeyondEndKey();
          FetchPayload();
        }
      }
    }

    Iterator(Iterator&&) noexcept = default;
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
        do {
          Forward();
        } while (!stack_.empty() && !record_.HasPayload());
      } else {
        do {
          Backward();
        } while (!stack_.empty() && !record_.HasPayload());
        StopIfBeyondEndKey();
      }
      FetchPayload();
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
    /*########################################################################*
     * Internal constants
     *########################################################################*/

    /// @brief The maximum size of keys.
    static constexpr size_t kMaxKeySize = component::MaxKeySize<Key>();

    /// @brief The maximum size of payloads.
    static constexpr size_t kMaxPaySize = component::MaxPaySize<Payload>();

    /*########################################################################*
     * Internal utilities for initialization
     *########################################################################*/

    /**
     * @brief Copy a given end key into this iterator if it exists.
     *
     * @param end_key A pair of an end key and its openness (true=closed).
     */
    void
    SetEndKey(  //
        const ScanKey& end_key)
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
     * @param root The root node of a tree.
     */
    void
    MoveToLeftmost(  //
        Node* root)
    {
      auto&& level = MakeLevel(root, end_key_len_ > 0);
      record_ = level.iter.GetNode()->GetRecord();
      stack_.emplace_back(std::move(level));
      offset_ = -1;
    }

    /**
     * @brief Begin backward scanning from the last record of a root node.
     *
     * @param root The root node of a tree.
     */
    void
    MoveToRightmost(  //
        Node* root)
    {
      stack_.emplace_back(MakeLevel(root));
      MoveToLastRecord();
    }

    /**
     * @brief Search the begin position along the path of the begin key.
     *
     * Note that this function assumes that the begin key is copied in `key_`
     * before calling this function.
     *
     * @param node A root node for searching.
     * @param key_len The length of the begin key.
     * @param closed A flag for indicating the begin position is
     * closed-interval.
     * @return A stack of the snapshots of traversed nodes.
     */
    auto
    SearchBeginPath(  //
        Node* node,
        const int64_t key_len,
        const bool closed)  //
        -> IterStack
    {
      IterStack stack{};
      while (true) {
        // check a compressed key in the snapshot of a current node
        auto&& level = MakeLevel(node);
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
        const auto partial_key = key_[offset_];
        level.iter = NodeIter{snapshot, partial_key, kClosed};
        const auto& iter = stack.emplace_back(std::move(level)).iter;
        const auto is_end = iter.IsEnd();
        GetRecordFrom(iter);  // update key_ and record_

        // check a current record
        if (is_end || key_[offset_] > partial_key) break;  // exceed the search key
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
        node = record_.GetChild();
        ++offset_;
      }

      return stack;
    }

    /**
     * @brief Search the begin position of backward scans along the end key.
     *
     * Note that this function assumes that the end key is copied in `key_`
     * before calling this function.
     *
     * @param node A root node for searching.
     * @param key_len The length of the end key.
     * @param closed A flag for indicating the end key is closed-interval.
     */
    void
    SearchEndPath(  //
        Node* node,
        const int64_t key_len,
        const bool closed)
    {
      int64_t offset = 0;
      while (true) {
        // check a compressed key in the snapshot of a current node
        auto&& level = MakeLevel(node);
        auto* snapshot = level.iter.GetNode();
        const auto p_cmp = snapshot->PrefixCmp(key_, key_len);
        if (p_cmp > 0) {
          // the subtree exceeds the end key, so begin from the previous record
          pool_.emplace_back(std::move(level.snapshot));
          MoveToPrevRecord();
          return;
        }
        if (p_cmp < 0) {
          // all the records in the subtree precede the end key
          stack_.emplace_back(std::move(level));
          MoveToLastRecord();
          return;
        }
        if (snapshot->GetLevel() >= static_cast<size_t>(key_len)) {
          // the end key ends in the prefix, so only the header precedes it
          stack_.emplace_back(std::move(level));
          LoadPosition();
          return;
        }

        // the current node has the same prefix, so search a record region
        snapshot->CopyPrefixTo(key_, offset);
        const auto partial_key = key_[offset];
        level.iter = NodeIter{snapshot, partial_key, kClosed};
        auto& iter = stack_.emplace_back(std::move(level)).iter;
        if (iter.IsEnd() || (*iter).first != partial_key) {
          // the end key does not exist in this node
          MoveToPrevRecord();
          return;
        }

        LoadPosition();
        if (offset + 1 == key_len) {
          // found the end key
          if (record_.HasChild()) {
            if (!closed) {
              MoveToPrevRecord();  // the child node only has larger keys
              return;
            }
            // the header of the child node may have the end key
            stack_.emplace_back(MakeLevel(record_.GetChild()));
            LoadPosition();
          } else if (!closed) {
            MoveToPrevRecord();
          }
          return;
        }

        // go down to the next level if possible
        if (!record_.HasChild()) return;  // the current key precedes the end key
        node = record_.GetChild();
        ++offset;
      }
    }

    /**
     * @brief Move the levels of a given stack into this iterator, removing
     * upper levels that are not required for the scan range.
     *
     * @param stack A stack of the snapshots of traversed nodes.
     */
    void
    TrimStackWithEndKey(  //
        IterStack&& stack)
    {
      if (end_key_len_ == 0) {
        // all the traversed nodes are in the scan range
        stack_ = std::move(stack);
        return;
      }

      size_t offset = 0;
      for (auto&& level : stack) {
        if (!stack_.empty()) {
          // parents' prefix is smaller than the end key, so copy all the remaining nodes
          stack_.emplace_back(std::move(level));
          continue;
        }

        const auto* node = level.iter.GetNode();
        offset += node->GetPrefixLength();
        const auto p_cmp = node->PrefixCmp(end_key_, end_key_len_);
        const auto r_cmp = CompareWithEndKey(offset++);
        if (p_cmp > 0 || (p_cmp >= 0 && r_cmp > 0)) {
          // the prefix is larger than the end key
          break;
        }
        if (p_cmp < 0 || r_cmp < 0 || &level == &stack.back()) {
          // the prefix is smaller than the end key (or the current record matches the
          // closed end key in the bottom node), so the partial tree is to be scanned
          level.on_end_path = p_cmp == 0;
          stack_.emplace_back(std::move(level));
          continue;
        }
        // the prefix is the same as the end key, so we can ignore a current node in scanning
      }
    }

    /*########################################################################*
     * Internal utilities for forward scans
     *########################################################################*/

    /**
     * @brief Forward this iterator to the next position.
     *
     * Note that the next position may not have a live record.
     */
    void
    Forward()
    {
      if (record_.HasChild()) {
        GoDown();  // stop at the header position because it may include a payload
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
     */
    void
    GoDown()
    {
      auto& parent = stack_.back();
      const auto on_end_path = parent.on_end_path && CompareWithEndKey(offset_) >= 0;
      auto&& level = MakeLevel(record_.GetChild(), on_end_path);
      record_ = level.iter.GetNode()->GetRecord();
      if (on_end_path) {
        // the remaining records in the parent exceed the end key, so release it
        pool_.emplace_back(std::move(parent.snapshot));
        parent = std::move(level);
      } else {
        // keep the parent node for backtracking
        stack_.emplace_back(std::move(level));
      }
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
    auto
    CompareWithEndKey(              //
        const size_t offset) const  //
        -> int
    {
      if (offset >= static_cast<size_t>(end_key_len_)) return 1;  // longer than the end key

      const int cur_key = key_[offset];
      const int end_key = end_key_[offset];
      const auto cmp = cur_key - end_key;
      const size_t bottom_offset = end_key_len_ - 1;
      return (!end_is_closed_ && offset == bottom_offset && cmp == 0) ? 1 : cmp;
    }

    /*########################################################################*
     * Internal utilities for backward scans
     *########################################################################*/

    /**
     * @brief Backward this iterator to the previous position.
     *
     * Note that the previous position may not have a live record.
     */
    void
    Backward()
    {
      if (record_.HasChild()) {
        GoDownToLastRecord();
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
     */
    void
    GoDownToLastRecord()
    {
      auto&& level = MakeLevel(record_.GetChild());
      auto offset = offset_ + 1;
      level.iter.GetNode()->CopyPrefixTo(key_, offset);
      stack_.emplace_back(std::move(level));
      MoveToLastRecord();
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
    StopIfBeyondEndKey()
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
    LoadPosition()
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

    /*########################################################################*
     * Internal utilities
     *########################################################################*/

    /**
     * @brief Copy a key/value pair from the record region of a corresponding
     * node.
     *
     * @param iter The internal iterator of a current position.
     */
    void
    GetRecordFrom(  //
        const NodeIter& iter)
    {
      if (iter.IsEnd()) {
        record_ = Record{};
        return;
      }
      std::tie(key_[offset_], record_) = *iter;
    }

    /**
     * @brief Copy the payload of a current record into this iterator.
     *
     */
    void
    FetchPayload()
    {
      if (stack_.empty()) return;
      pay_len_ = record_.CopyPayload(&(payload_[0]));
    }

    /**
     * @brief Create a level with the snapshot of a given node.
     *
     * Note that this function reuses the buffers of released levels.
     *
     * @param node A source node.
     * @param on_end_path A flag for indicating the node is on the path of the
     * end key.
     * @return A level whose iterator indicates the header of the snapshot.
     */
    auto
    MakeLevel(  //
        Node* node,
        const bool on_end_path = false)  //
        -> Level
    {
      NodeSnapshot snapshot{};
      if (!pool_.empty()) {
        snapshot = std::move(pool_.back());
        pool_.pop_back();
      }
      auto* copy = snapshot.Copy(node);
      return Level{std::move(snapshot), NodeIter{copy}, on_end_path};
    }

    /*########################################################################*
     * Internal member variables
     *########################################################################*/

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

 private:
  /*##########################################################################*
   * Internal constants
   *##########################################################################*/

  /// @brief A flag for indicating variable-length keys.
  static constexpr bool kIsVarKey = IsVarLenData<Key>();

  /// @brief The maximum size of keys.
  static constexpr size_t kMaxKeySize = component::MaxKeySize<Key>();

  /// @brief A flag for indicating variable-length payloads.
  static constexpr bool kIsVarPay = IsVarLenData<Payload>();

  /// @brief The maximum size of payloads.
  static constexpr size_t kMaxPaySize = component::MaxPaySize<Payload>();

  /*##########################################################################*
   * Internal classes
   *##########################################################################*/

  /**
   * @brief A class for retaining the binary representations of keys.
   *
   * This class stores keys in a list of chunks, so it does not reallocate
   * existing keys. Each chunk is released when all of its keys are consumed
   * (see `Release`), which bounds the total memory usage during bulkloading.
   */
  class BinaryKeys
  {
   public:
    /*########################################################################*
     * Public constructors and assignment operators
     *########################################################################*/

    /**
     * @brief Create an empty container.
     *
     * @param key_num The expected number of keys.
     */
    explicit BinaryKeys(  //
        const size_t key_num)
    {
      addrs_.reserve(key_num);
      lens_.reserve(key_num);
    }

    /*########################################################################*
     * Public APIs
     *########################################################################*/

    /**
     * @brief Copy a given binary key into this container.
     *
     * @param key A binary key.
     * @param key_len The length of the key.
     */
    void
    Append(  //
        const uint8_t* key,
        const size_t key_len)
    {
      if (chunks_.empty() || chunk_used_ + key_len > kChunkSize) {
        // a key must not span chunks, so prepare a new chunk
        auto& chunk = chunks_.emplace_back(std::make_unique<Chunk>());
        chunk->data = std::make_unique_for_overwrite<uint8_t[]>(kChunkSize);
        chunk->first_key = addrs_.size();
        chunk_used_ = 0;
      }

      auto& chunk = *chunks_.back();
      auto* addr = &(chunk.data[chunk_used_]);
      std::memcpy(addr, key, key_len);
      chunk_used_ += key_len;
      chunk.remaining.fetch_add(1, std::memory_order_relaxed);
      addrs_.emplace_back(addr);
      lens_.emplace_back(static_cast<uint16_t>(key_len));
    }

    /**
     * @brief Mark a given key as consumed.
     *
     * If all the keys in a chunk are consumed, the chunk is released.
     *
     * @param pos The position of a key.
     * @note This function is thread-safe, but a consumed key must not be
     * accessed anymore.
     */
    void
    Release(  //
        const size_t pos)
    {
      // find the last chunk whose first key precedes the given position
      auto&& iter = std::upper_bound(
          chunks_.begin(), chunks_.end(), pos,
          [](const size_t p, const std::unique_ptr<Chunk>& c) { return p < c->first_key; });
      auto& chunk = **std::prev(iter);
      if (chunk.remaining.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        chunk.data.reset();
      }
    }

    /**
     * @param pos The position of a key.
     * @return The binary key at the position.
     */
    [[nodiscard]]
    auto
    Get(                         //
        const size_t pos) const  //
        -> const uint8_t*
    {
      return addrs_[pos];
    }

    /**
     * @param pos The position of a key.
     * @return The length of the key at the position.
     */
    [[nodiscard]]
    auto
    GetLength(                   //
        const size_t pos) const  //
        -> size_t
    {
      return lens_[pos];
    }

    /**
     * @param lhs The position of a key.
     * @param rhs The position of another key.
     * @retval true if the left key is less than the right one.
     * @retval false otherwise.
     */
    [[nodiscard]]
    auto
    IsLess(  //
        const size_t lhs,
        const size_t rhs) const  //
        -> bool
    {
      const auto l_len = GetLength(lhs);
      const auto r_len = GetLength(rhs);
      const auto cmp = std::memcmp(Get(lhs), Get(rhs), std::min(l_len, r_len));
      return cmp < 0 || (cmp == 0 && l_len < r_len);
    }

   private:
    /*########################################################################*
     * Internal classes
     *########################################################################*/

    /**
     * @brief A chunk for retaining consecutive keys.
     *
     */
    struct Chunk {
      /// @brief A buffer for keys.
      std::unique_ptr<uint8_t[]> data;

      /// @brief The position of the first key in this chunk.
      size_t first_key;

      /// @brief The number of keys that are not consumed yet.
      std::atomic_size_t remaining;
    };

    /*########################################################################*
     * Internal constants
     *########################################################################*/

    /// @brief The size of each chunk (i.e., 1 MiB).
    /// @note Keys are much smaller than chunks (see the static assertion on
    /// `kMaxKeySize`), so each key fits into one chunk.
    static constexpr size_t kChunkSize = 1UL << 20UL;

    /*########################################################################*
     * Internal member variables
     *########################################################################*/

    /// @brief Chunks for retaining keys.
    std::vector<std::unique_ptr<Chunk>> chunks_{};

    /// @brief The used size of the last chunk.
    size_t chunk_used_{};

    /// @brief The addresses of keys.
    std::vector<const uint8_t*> addrs_{};

    /// @brief The lengths of keys.
    std::vector<uint16_t> lens_{};
  };

  /*##########################################################################*
   * Internal utility functions
   *##########################################################################*/

  /**
   * @brief Release all the nodes and payloads in a subtree.
   *
   * @param node The root node of a subtree.
   */
  static void
  DeleteTree(  //
      Node* node)
  {
    TraverseAllNodes(node, 0, [](Node* n, size_t /*depth*/) {
      n->Visit([](auto* actual) {
        for (auto [key, record] : *actual) {
          record.ReleasePayload();  // child nodes have already been released
        }
      });
      n->GetPayloadRef().Clear();
      Node::Delete(n);
    });
  }

  /**
   * @brief Visit all the nodes in a subtree in post-order.
   *
   * Since child nodes are visited before their parent, a given function can
   * release each node.
   *
   * @tparam Func A class of functions that receive a node and its depth.
   * @param node A root node of a subtree.
   * @param depth The depth of the root node.
   * @param func A function to be called for each node.
   */
  template <class Func>
  static void
  TraverseAllNodes(  //
      Node* node,
      const size_t depth,
      const Func& func)
  {
    node->Visit([&](auto* n) {
      for (auto [key, record] : *n) {
        if (record.HasChild()) {
          TraverseAllNodes(record.GetChild(), depth + 1, func);
        }
      }
    });
    func(node, depth);
  }

  /**
   * @brief Search a leaf node by using a given key.
   *
   * Note that if there is no completely matched path with the given key, a
   * returned stack will contain only nodes with the same prefix as the given
   * key.
   *
   * @param[in] key A binary key.
   * @param[in] key_len The length of a key.
   * @param[out] record A record that is not a child node at the end of the
   * returned stack (ignored if nullptr).
   * @return A stack of traversed nodes with its offset.
   * @note `record` is set only if the returned stack ends with a dummy element
   * (i.e., there is no child node for the given key in an intermediate level).
   */
  auto
  SearchTargetNode(  //
      const uint8_t* key,
      const int64_t key_len,
      RecordRef* const record = nullptr) const  //
      -> Stack
  {
    Stack stack{};
    stack.reserve(sizeof(Key));
    auto* node = root_;
    int64_t offset = 0;
    stack.emplace_back(node, offset);

    while (node->HasSamePrefixWith(key, key_len, offset)) {
      if (offset + 1 >= key_len) {
        // reach the leaf node for a given key
        stack.back().second = offset;
        break;
      }

      // go down to the next level
      const auto rec = node->SearchRecord(key[offset]);
      if (!rec || !rec.HasChild()) {
        stack.emplace_back(nullptr, offset);  // set a dummy pointer with offset
        if (record) {
          *record = rec;  // reuse the result in InsertNewNodes
        }
        break;
      }
      node = rec.GetChild();
      ++offset;
      stack.emplace_back(node, offset);
    }

    return stack;
  }

  /**
   * @brief Copy the payload in a given record into a buffer if it exists.
   *
   * @param[in] record A target record.
   * @param[out] out A buffer for storing the payload (ignored if nullptr).
   * @retval true if the payload exists.
   * @retval false otherwise.
   */
  static auto
  CopyPayload(  //
      const RecordRef& record,
      PayloadBuf* const out)  //
      -> bool
  {
    if (!record.HasPayload()) return false;
    if (out) {
      out->len = record.CopyPayload(&(out->data[0]));
    }
    return true;
  }

  /**
   * @brief Overwrite the payload in a record with a given payload.
   *
   * If `merger` is given, this function stores a merged payload instead. The
   * current payload is copied into `old` only once and reused for merging.
   *
   * @tparam T A delta-payload class (`Payload` or `Delta`).
   * @param[in] record A target record that contains a payload.
   * @param[in] payload The address of a given payload or delta.
   * @param[in] pay_len The length of the given payload or delta.
   * @param[out] old A buffer for storing the previous payload (ignored if
   * nullptr).
   * @param[in] merger A function for merging payloads.
   * @note A delta (i.e., `T` is not `Payload`) requires `merger`.
   */
  template <class T = Payload>
  static void
  StorePayload(  //
      RecordRef record,
      const void* payload,
      const size_t pay_len,
      PayloadBuf* const old,
      Merger<Payload, T> merger)
  {
    assert(record.HasPayload());
    if (!merger) {
      assert((std::is_same_v<T, Payload>));  // a delta requires a merger
      CopyPayload(record, old);
      record.SetPayload(payload, pay_len);
      return;
    }

    // copy the current payload to pass an aligned object to the merger
    alignas(PayWOPtr) std::byte buf[kMaxPaySize];
    alignas(PayWOPtr) std::byte merged[kMaxPaySize];
    auto* cur = old ? &(old->data[0]) : &(buf[0]);
    const auto cur_len = record.CopyPayload(cur);
    if (old) {
      old->len = cur_len;
    }
    const auto merged_len = merger(reinterpret_cast<const PayWOPtr*>(cur), cur_len,
                                   static_cast<const WOPtr<T>*>(payload), pay_len,
                                   reinterpret_cast<PayWOPtr*>(&(merged[0])));
    assert(merged_len <= kMaxPaySize);
    record.SetPayload(&(merged[0]), merged_len);
  }

  /*##########################################################################*
   * Internal structure modification operations
   *##########################################################################*/

  /**
   * @brief Expand a given node to the upper capacity.
   *
   * @param stack A stack of traversed nodes.
   * @param key A binary key.
   * @return An expanded node.
   */
  auto
  ExpandNode(  //
      Stack& stack,
      const uint8_t* key)  //
      -> Node*
  {
    // create an expanded node
    auto* node = stack.back().first;
    auto* new_node = node->Expand();

    // apply the changes to the tree
    stack.pop_back();
    if (stack.empty()) {
      // the root node has been expanded
      root_ = new_node;
    } else {
      // update the parent node
      auto [parent, parent_offset] = stack.back();
      parent->UpdateChild(key[parent_offset + parent->GetPrefixLength()], new_node);
    }

    Node::Delete(node);
    return new_node;
  }

  /**
   * @brief Shrink a given node to the lower capacity.
   *
   * @param stack A stack of traversed nodes.
   * @param key A binary key.
   */
  void
  ShrinkNode(  //
      Stack& stack,
      const uint8_t* key)
  {
    // create a shrunk node
    auto* node = stack.back().first;
    auto* new_node = node->Shrink();

    // apply the changes to the tree
    stack.pop_back();
    if (stack.empty()) {
      if (!new_node) return;  // keep a root node even if it is empty

      // the root node has been shrunk
      root_ = new_node;
    } else {
      // update the parent node
      auto [parent, parent_offset] = stack.back();
      const auto parent_key = key[parent_offset + parent->GetPrefixLength()];

      // swap the old child for the new one
      parent->UpdateChild(parent_key, new_node);
      if (!new_node) {
        // the child node is empty, so it has been removed from the tree
        parent->AddDeletedCount(1);
        if (parent->CanShrink()) {
          ShrinkNode(stack, key);  // shrink the parent node recursively
        }
      }
    }

    Node::Delete(node);
  }

  /**
   * @brief Create and insert new nodes for a given key/payload pair.
   *
   * @param stack A stack of traversed nodes.
   * @param record A record for the given key in the current node (only used
   * if the stack ends with a dummy element).
   * @param key A binary key.
   * @param key_len The length of a key.
   * @param payload A payload record to be inserted (moved into a new node).
   */
  void
  InsertNewNodes(  //
      Stack& stack,
      RecordRef record,
      const uint8_t* key,
      const size_t key_len,
      const Record& payload)
  {
    auto [node, offset] = stack.back();
    if (!node) {
      // the current node has the same prefix
      // create new nodes and insert them into the current node
      const auto partial_key = key[offset++];
      auto* new_node = Node4::CreateNodes(key, key_len, offset, payload);
      stack.pop_back();           // remove a dummy element
      node = stack.back().first;  // get the current node

      // check an existing record before insertion
      if (record) {
        if (record.HasPayload()) {
          // the existing key is a prefix of the new key, so move its payload
          // into the header of the new child
          new_node->GetPayloadRef().Move(record.Load());
          record.Move(Record{});
        } else {
          // there is a deleted record, so reuse it
          node->AddDeletedCount(-1);
        }
        record.SetChild(new_node);
        return;
      }

      // the key does not exist, so insert a new record
      if (!node->HasCapacity()) {
        // the node is full, so swap to a new node with more capacity
        node = ExpandNode(stack, key);
      }
      node->InsertRecord(partial_key, new_node);
      return;
    }

    // the current node does not have the same prefix
    // create a new inner node with a partial-prefix key, and move the header
    // payload because it corresponds to the parent's partial key
    const auto match_len = node->GetMatchLengthWithPrefix(key, key_len, offset);
    auto* new_inner = new Node4{key, offset, match_len};
    new_inner->MovePayloadFrom(node);

    // insert the original inner node
    const auto node_key = node->GetPrefixAt(match_len);
    node->ReducePrefix(match_len + 1);
    new_inner->InsertRecord(node_key, node);

    // insert new inner/leaf nodes
    offset += match_len;
    const auto partial_key = key[offset++];
    if (offset < key_len) {
      auto* new_node = Node4::CreateNodes(key, key_len, offset, payload);
      new_inner->InsertRecord(partial_key, new_node);
    } else if (partial_key == node_key) {
      // the key ends at the original node, so embed the payload in its header
      node->GetPayloadRef().Move(payload);
    } else {
      new_inner->InsertRecord(partial_key, payload);
    }

    // update a child pointer in the parent node
    stack.pop_back();
    auto [parent, parent_offset] = stack.back();
    const auto parent_key = key[parent_offset + parent->GetPrefixLength()];
    parent->UpdateChild(parent_key, new_inner);
  }

  /*##########################################################################*
   * Internal utilities for bulkload
   *##########################################################################*/

  /**
   * @brief Copy the binary representations of the keys in given entries.
   *
   * @tparam Entry A container of a key/payload pair.
   * @param entries All entries for bulkload.
   * @return The binary keys of the entries.
   * @throws std::invalid_argument if the entries have invalid key/payload
   * lengths or are not sorted without duplicates.
   */
  template <class Entry>
  static auto
  CopyBinaryKeys(                         //
      const std::vector<Entry>& entries)  //
      -> BinaryKeys
  {
    BinaryKeys keys{entries.size()};
    for (size_t i = 0; i < entries.size(); ++i) {
      const auto& [key, payload, key_len, pay_len] = ParseEntry(entries[i]);
      VerifyKeyLength(key_len);
      VerifyPayloadLength(pay_len);
      keys.Append(ConvertToBinaryData(key), key_len);
      if (i > 0 && !keys.IsLess(i - 1, i)) [[unlikely]] {
        throw std::invalid_argument{"Bulkload entries must be sorted without duplicates."};
      }
    }
    return keys;
  }

  /**
   * @brief Construct a subtree for given sorted entries.
   *
   * @tparam Entry A container of a key/payload pair.
   * @param entries All entries for bulkload.
   * @param keys The binary keys of the entries.
   * @param begin The begin position of target entries.
   * @param end The end position of target entries.
   * @param depth The length of the key bytes shared by the target entries.
   * @return The root node of the constructed subtree.
   */
  template <class Entry>
  static auto
  BuildNode(  //
      const std::vector<Entry>& entries,
      BinaryKeys& keys,
      size_t begin,
      const size_t end,
      const size_t depth)  //
      -> Node*
  {
    // a key that ends at the parent's partial key is embedded in the header
    const auto has_header = keys.GetLength(begin) == depth;
    const auto header_pos = begin;
    if (has_header) {
      ++begin;
    }

    // compute the prefix shared by the remaining keys (since the keys are
    // sorted, the first one is the shortest if it is a prefix of the others)
    const auto* first = keys.Get(begin);
    const auto* last = keys.Get(end - 1);
    const auto max_len = std::min(keys.GetLength(begin) - depth - 1,  // keep a partial key
                                  keys.GetLength(end - 1) - depth);
    size_t len = 0;
    while (len < max_len && first[depth + len] == last[depth + len]) {
      ++len;
    }

    Node* node{};
    if (len > component::kMaxPrefixLen) {
      // the prefix is too long, so create a chain of nodes (note that the keys
      // must be read before building a subtree because it consumes them)
      const auto pos = depth + component::kMaxPrefixLen;
      const auto partial_key = first[pos];
      auto* top = new Node4{first, depth, component::kMaxPrefixLen};
      Node* child{};
      try {
        child = BuildNode(entries, keys, begin, end, pos + 1);
      } catch (...) {
        Node::Delete(top);
        throw;
      }
      top->InsertRecord(partial_key, child);
      node = top;
    } else {
      node = BuildRecords(entries, keys, begin, end, depth, len);
    }

    if (has_header) {
      try {
        node->GetPayloadRef().Move(MakePayloadRecord(entries, keys, header_pos));
      } catch (...) {
        DeleteTree(node);
        throw;
      }
    }
    return node;
  }

  /**
   * @brief Construct a node and the subtrees of its records.
   *
   * @tparam Entry A container of a key/payload pair.
   * @param entries All entries for bulkload.
   * @param keys The binary keys of the entries.
   * @param begin The begin position of target entries.
   * @param end The end position of target entries.
   * @param depth The begin position of the prefix of a node.
   * @param prefix_len The length of the prefix.
   * @param thread_num The number of threads for constructing subtrees.
   * @return The constructed node.
   */
  template <class Entry>
  static auto
  BuildRecords(  //
      const std::vector<Entry>& entries,
      BinaryKeys& keys,
      const size_t begin,
      const size_t end,
      const size_t depth,
      const size_t prefix_len,
      const size_t thread_num = 1)  //
      -> Node*
  {
    // group the entries by their partial keys
    const auto pos = depth + prefix_len;
    std::vector<std::tuple<uint8_t, size_t, size_t>> groups{};
    for (size_t i = begin; i < end; ++i) {
      const auto partial_key = keys.Get(i)[pos];
      if (i == begin || partial_key != std::get<0>(groups.back())) {
        groups.emplace_back(partial_key, i, i + 1);
      } else {
        std::get<2>(groups.back()) = i + 1;
      }
    }

    // create a node before building subtrees because they consume keys
    std::vector<Node*> children(groups.size(), nullptr);
    std::vector<Record> records(groups.size());
    auto* node = CreateNode(groups.size(), keys.Get(begin), depth, prefix_len);

    // construct records (in parallel if required)
    try {
      BuildChildren(entries, keys, groups, pos, thread_num, children, records);
    } catch (...) {
      // release the subtrees and payloads constructed so far
      for (auto* child : children) {
        if (child) {
          DeleteTree(child);
        }
      }
      for (auto&& record : records) {
        record.ReleasePayload();
      }
      Node::Delete(node);
      throw;
    }

    // insert the records into the node
    for (size_t i = 0; i < groups.size(); ++i) {
      const auto partial_key = std::get<0>(groups[i]);
      if (children[i]) {
        node->InsertRecord(partial_key, children[i]);
      } else {
        node->InsertRecord(partial_key, records[i]);
      }
    }
    return node;
  }

  /**
   * @brief Construct the child nodes and payload records of a node.
   *
   * If `thread_num` is greater than one, this function constructs them with
   * multiple threads. If any thread throws an exception, this function
   * rethrows it after all the threads finish. Note that the records
   * constructed so far remain in the given vectors so that a caller can
   * release them.
   *
   * @tparam Entry A container of a key/payload pair.
   * @param entries All entries for bulkload.
   * @param keys The binary keys of the entries.
   * @param groups Entry groups (i.e., partial keys and their begin/end
   * positions).
   * @param pos The position of the partial keys in the binary keys.
   * @param thread_num The number of threads for constructing subtrees.
   * @param children The output vector of child nodes.
   * @param records The output vector of payload records.
   */
  template <class Entry>
  static void
  BuildChildren(  //
      const std::vector<Entry>& entries,
      BinaryKeys& keys,
      const std::vector<std::tuple<uint8_t, size_t, size_t>>& groups,
      const size_t pos,
      const size_t thread_num,
      std::vector<Node*>& children,
      std::vector<Record>& records)
  {
    auto build = [&](const size_t id, const size_t step) {
      for (size_t i = id; i < groups.size(); i += step) {
        const auto [partial_key, g_begin, g_end] = groups[i];
        if (g_end - g_begin == 1 && keys.GetLength(g_begin) == pos + 1) {
          records[i] = MakePayloadRecord(entries, keys, g_begin);
        } else {
          children[i] = BuildNode(entries, keys, g_begin, g_end, pos + 1);
        }
      }
    };
    if (thread_num <= 1 || groups.size() <= 1) {
      build(0, 1);
      return;
    }

    // construct subtrees with worker threads
    const auto worker_num = std::min(thread_num, groups.size());
    std::vector<std::exception_ptr> errors(worker_num);
    std::vector<std::thread> workers{};
    std::exception_ptr error{};
    try {
      workers.reserve(worker_num);
      for (size_t id = 0; id < worker_num; ++id) {
        workers.emplace_back([&, id] {
          try {
            build(id, worker_num);
          } catch (...) {
            errors[id] = std::current_exception();
          }
        });
      }
    } catch (...) {
      error = std::current_exception();  // failed to create a thread
    }

    for (auto&& worker : workers) {
      worker.join();
    }
    for (auto&& e : errors) {
      if (!error && e) {
        error = e;
      }
    }
    if (error) {
      std::rethrow_exception(error);
    }
  }

  /**
   * @brief Create an empty node that can retain a given number of records.
   *
   * @param rec_num The number of records to be inserted.
   * @param key A key that includes a prefix.
   * @param offset An offset to the prefix.
   * @param prefix_len The length of the prefix.
   * @return The created node.
   */
  static auto
  CreateNode(  //
      const size_t rec_num,
      const uint8_t* key,
      const size_t offset,
      const size_t prefix_len)  //
      -> Node*
  {
    if (rec_num <= component::k4) return new Node4{key, offset, prefix_len};
    if (rec_num <= component::k16) return new Node16{key, offset, prefix_len};
    if (rec_num <= component::k48) return new Node48{key, offset, prefix_len};
    return new Node256{key, offset, prefix_len};
  }

  /**
   * @brief Create a payload record from a given entry and consume its key.
   *
   * @tparam Entry A container of a key/payload pair.
   * @param entries All entries for bulkload.
   * @param keys The binary keys of the entries.
   * @param pos The position of a target entry.
   * @return A record that owns the payload of the entry.
   */
  template <class Entry>
  static auto
  MakePayloadRecord(  //
      const std::vector<Entry>& entries,
      BinaryKeys& keys,
      const size_t pos)  //
      -> Record
  {
    keys.Release(pos);
    const auto& [key, payload, key_len, pay_len] = ParseEntry(entries[pos]);
    return Record::FromPayload(GetSrcAddr(payload), pay_len);
  }

  /*##########################################################################*
   * Internal verifiers
   *##########################################################################*/

  /**
   * @brief Check whether this index is empty.
   *
   * @throws std::logic_error if this index has any records.
   */
  void
  VerifyEmptiness() const
  {
    if (root_->GetLiveRecordCount() > 0) [[unlikely]] {
      throw std::logic_error{"Bulkloading requires an empty index."};
    }
  }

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
   * Variable-length payloads must have at most `kMaxVarPaySize` bytes, and
   * fixed-length payloads must have just `sizeof(T)` bytes.
   *
   * @tparam T A payload class (`Payload` or `Delta`).
   * @param pay_len The length of a target payload.
   * @throws std::invalid_argument if the payload length is invalid.
   */
  template <class T = Payload>
  static void
  VerifyPayloadLength(  //
      const size_t pay_len)
  {
    if constexpr (IsVarLenData<T>()) {
      if (pay_len > kMaxVarPaySize) [[unlikely]] {
        throw std::invalid_argument{"The payload length must be in [0, kMaxVarPaySize]."};
      }
    } else {
      if (pay_len != sizeof(T)) [[unlikely]] {
        throw std::invalid_argument{"The payload length must be equal to sizeof(Payload)."};
      }
    }
  }

  /**
   * @brief Check whether given scan keys have valid lengths.
   *
   * @param begin_key A begin key of a range scan (if it exists).
   * @param end_key An end key of a range scan (if it exists).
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

  /*##########################################################################*
   * Static assertions
   *##########################################################################*/

  static_assert(  //
      IsTriviallyCopyable<Key>(),
      "A key type must be trivially copyable (i.e., copyable with std::memcpy).");

  static_assert(  //
      IsTriviallyCopyable<Payload>(),
      "A payload type must be trivially copyable (i.e., copyable with std::memcpy).");

  static_assert(  //
      IsTriviallyCopyable<Delta>(),
      "A delta type must be trivially copyable (i.e., copyable with std::memcpy).");

  static_assert(  //
      kMaxKeySize < (1UL << component::kLevelBitNum),
      "The maximum key length must be less than the capacity of node levels.");

  /*##########################################################################*
   * Internal member variables
   *##########################################################################*/

  /// @brief The root node of this tree.
  Node* root_{new Node4{}};
};

/**
 * @brief ARTs with APIs returning `std::optional`.
 *
 * @tparam Key A class of stored keys.
 * @tparam Payload A class of stored payloads.
 * @tparam Delta A class for representing delta updates.
 * @note This class is defined by inheritance instead of an alias template so
 * that it can receive pack expansions as its template arguments.
 */
template <class Key, class Payload, class Delta = Payload>
class ArtFixLen : public FixLenWrapper<Art<Key, Payload, Delta>>
{
  /*##########################################################################*
   * Type aliases
   *##########################################################################*/

  using Wrapper = FixLenWrapper<Art<Key, Payload, Delta>>;

 public:
  /*##########################################################################*
   * Public constructors and assignment operators
   *##########################################################################*/

  using Wrapper::Wrapper;
};

}  // namespace dbgroup::index::art

#endif  // ART_DBGROUP_INDEX_ART_ART_HPP_
