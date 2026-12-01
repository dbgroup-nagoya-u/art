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

// the corresponding header
#include "dbgroup/index/art/art.hpp"

// C++ standard libraries
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

// external libraries
#include <gtest/gtest.h>

// local sources
#include "dbgroup/index/art/component/node_4.hpp"
#include "dbgroup/index/art/utility.hpp"

namespace dbgroup::index
{
/**
 * @brief Treat C strings as variable-length keys in this test.
 *
 * @retval true always.
 */
template <>
constexpr auto
IsVarLenData<char*>() noexcept  //
    -> bool
{
  return true;
}

namespace art::test
{
/*############################################################################*
 * Global constants and classes
 *############################################################################*/

/// @brief The capacities of each node type.
constexpr size_t kNodeCapacities[] = {4, 16, 48, 256};

/// @brief The maximum value of partial keys.
constexpr uint64_t kMaxPartialKey = 0xFF;

/// @brief The number of records for deleting all the records.
constexpr size_t kRecNum = 1000;

/// @brief A payload whose most significant bit is set.
constexpr uint64_t kMSBValue = 1UL << 63UL;

/// @brief A payload whose bits are all set.
constexpr uint64_t kAllOnesValue = ~0UL;

/**
 * @brief A payload class that cannot be inlined.
 *
 */
struct LongPayload {
  /// @brief The first word.
  uint64_t upper{};

  /// @brief The second word.
  uint64_t lower{};

  auto operator==(const LongPayload&) const -> bool = default;
};

/*############################################################################*
 * Fixture definitions
 *############################################################################*/

template <class Payload>
class ArtFixture : public testing::Test
{
 protected:
  /*##########################################################################*
   * Type aliases
   *##########################################################################*/

  using VarIndex = ArtFixLen<char*, Payload>;
  using FixIndex = ArtFixLen<uint64_t, Payload>;
  using VarScanKey = std::optional<std::tuple<char*, size_t, bool>>;
  using FixScanKey = std::optional<std::tuple<uint64_t, size_t, bool>>;
  using VarRecords = std::vector<std::pair<std::string, Payload>>;
  using FixRecords = std::vector<std::pair<uint64_t, Payload>>;

  /*##########################################################################*
   * Setup/Teardown
   *##########################################################################*/

  void
  SetUp() override
  {
  }

  void
  TearDown() override
  {
  }

  /*##########################################################################*
   * Utility functions
   *##########################################################################*/

  /**
   * @param val A seed value.
   * @return A payload created from a given value.
   */
  static auto
  MakePayload(             //
      const uint64_t val)  //
      -> Payload
  {
    if constexpr (std::is_same_v<Payload, LongPayload>) {
      return LongPayload{val, ~val};
    } else {
      return val;
    }
  }

  /**
   * @param len The length of a key.
   * @param c A character to be repeated.
   * @return A key that consists of a given character.
   */
  static auto
  MakeKey(  //
      const size_t len,
      const char c = 'a')  //
      -> std::string
  {
    std::string key(len, c);
    return key;
  }

  /**
   * @param key A variable-length key.
   * @param closed A flag for indicating a closed interval.
   * @return A scan key.
   */
  static auto
  ToScanKey(  //
      std::string key,
      const bool closed)  //
      -> VarScanKey
  {
    return std::make_tuple(key.data(), key.size(), closed);
  }

  /**
   * @param key A fixed-length key.
   * @param closed A flag for indicating a closed interval.
   * @return A scan key.
   */
  static auto
  ToScanKey(  //
      const uint64_t key,
      const bool closed)  //
      -> FixScanKey
  {
    return std::make_tuple(key, sizeof(uint64_t), closed);
  }

  /**
   * @brief Write a given key with a payload created from a given value.
   *
   * @param index A target index.
   * @param key A variable-length key.
   * @param val A seed value of a payload.
   */
  static void
  Write(  //
      VarIndex& index,
      std::string key,
      const uint64_t val)
  {
    index.Write(key.data(), MakePayload(val), key.size());
  }

  /**
   * @param index A target index.
   * @param key A variable-length key.
   * @return The payload of a given key if it exists.
   */
  static auto
  Read(  //
      VarIndex& index,
      std::string key)  //
      -> std::optional<Payload>
  {
    return index.Read(key.data(), key.size());
  }

  /**
   * @param index A target index.
   * @param key A variable-length key.
   * @return The deleted payload if it exists.
   */
  static auto
  Delete(  //
      VarIndex& index,
      std::string key)  //
      -> std::optional<Payload>
  {
    return index.Delete(key.data(), key.size());
  }

  /**
   * @param index A target index.
   * @param begin_key A begin key if it exists.
   * @param end_key An end key if it exists.
   * @return All the records in a given range.
   */
  static auto
  ScanAll(  //
      VarIndex& index,
      const VarScanKey& begin_key = std::nullopt,
      const VarScanKey& end_key = std::nullopt)  //
      -> VarRecords
  {
    VarRecords records{};
    for (auto&& iter = index.Scan(begin_key, end_key); iter; ++iter) {
      records.emplace_back(std::string(iter.GetKey(), iter.GetKeyLength()), iter.GetPayload());
    }
    return records;
  }

  /**
   * @param index A target index.
   * @param begin_key A begin key if it exists.
   * @param end_key An end key if it exists.
   * @return All the records in a given range.
   */
  static auto
  ScanAll(  //
      FixIndex& index,
      const FixScanKey& begin_key = std::nullopt,
      const FixScanKey& end_key = std::nullopt)  //
      -> FixRecords
  {
    FixRecords records{};
    for (auto&& iter = index.Scan(begin_key, end_key); iter; ++iter) {
      records.emplace_back(iter.GetKey(), iter.GetPayload());
    }
    return records;
  }

  /**
   * @param index A target index.
   * @param begin_key A begin key if it exists.
   * @param end_key An end key if it exists.
   * @return All the records in a given range in backward order.
   */
  static auto
  ScanAllBackward(  //
      VarIndex& index,
      const VarScanKey& begin_key = std::nullopt,
      const VarScanKey& end_key = std::nullopt)  //
      -> VarRecords
  {
    VarRecords records{};
    for (auto&& iter = index.ScanBackward(begin_key, end_key); iter; ++iter) {
      records.emplace_back(std::string(iter.GetKey(), iter.GetKeyLength()), iter.GetPayload());
    }
    return records;
  }

  /**
   * @param index A target index.
   * @param begin_key A begin key if it exists.
   * @param end_key An end key if it exists.
   * @return All the records in a given range in backward order.
   */
  static auto
  ScanAllBackward(  //
      FixIndex& index,
      const FixScanKey& begin_key = std::nullopt,
      const FixScanKey& end_key = std::nullopt)  //
      -> FixRecords
  {
    FixRecords records{};
    for (auto&& iter = index.ScanBackward(begin_key, end_key); iter; ++iter) {
      records.emplace_back(iter.GetKey(), iter.GetPayload());
    }
    return records;
  }

  /**
   * @brief Check a backward scan returns the reversed result of a forward scan.
   *
   * @tparam Index A class of indexes.
   * @tparam ScanKey A class of scan keys.
   * @param index A target index.
   * @param begin_key A begin key if it exists.
   * @param end_key An end key if it exists.
   */
  template <class Index, class ScanKey>
  static void
  VerifyBackwardScan(  //
      Index& index,
      const ScanKey& begin_key,
      const ScanKey& end_key)
  {
    auto&& expected = ScanAll(index, begin_key, end_key);
    std::reverse(expected.begin(), expected.end());
    ASSERT_EQ(ScanAllBackward(index, begin_key, end_key), expected);
  }

  /**
   * @param expected Expected key/value pairs.
   * @return Expected records with payloads.
   */
  static auto
  ToRecords(                                            //
      const std::map<std::string, uint64_t>& expected)  //
      -> VarRecords
  {
    VarRecords records{};
    for (const auto& [key, val] : expected) {
      records.emplace_back(key, MakePayload(val));
    }
    return records;
  }

  /**
   * @param cap The capacity of a node.
   * @return Partial keys that fill a node with a given capacity and include
   * both 0x00 and 0xFF.
   */
  static auto
  MakePartialKeys(       //
      const size_t cap)  //
      -> std::vector<uint64_t>
  {
    std::vector<uint64_t> keys{};
    for (size_t i = 0; i < cap; ++i) {
      keys.emplace_back(i * kMaxPartialKey / (cap - 1));
    }
    return keys;
  }
};

/*############################################################################*
 * Preparation for typed testing
 *############################################################################*/

using Payloads = ::testing::Types<uint64_t, LongPayload>;
TYPED_TEST_SUITE(ArtFixture, Payloads);

/*############################################################################*
 * Test definitions: keys that are prefixes of other keys
 *############################################################################*/

TYPED_TEST(ArtFixture, PrefixKeysCanBeWrittenInAnyOrder)
{
  for (const auto short_first : {true, false}) {
    typename TestFixture::VarIndex index{};
    auto short_key = TestFixture::MakeKey(10);
    auto long_key = TestFixture::MakeKey(11);

    if (short_first) {
      TestFixture::Write(index, short_key, 1);
      TestFixture::Write(index, long_key, 2);
    } else {
      TestFixture::Write(index, long_key, 2);
      TestFixture::Write(index, short_key, 1);
    }

    EXPECT_EQ(TestFixture::Read(index, short_key), TestFixture::MakePayload(1));
    EXPECT_EQ(TestFixture::Read(index, long_key), TestFixture::MakePayload(2));
  }
}

TYPED_TEST(ArtFixture, DeleteLongerKeyKeepsShorterKey)
{
  typename TestFixture::VarIndex index{};
  auto short_key = TestFixture::MakeKey(16);
  auto long_key = TestFixture::MakeKey(17);
  TestFixture::Write(index, short_key, 1);
  TestFixture::Write(index, long_key, 2);

  EXPECT_EQ(TestFixture::Delete(index, long_key), TestFixture::MakePayload(2));
  EXPECT_EQ(TestFixture::Read(index, short_key), TestFixture::MakePayload(1));
  EXPECT_FALSE(TestFixture::Read(index, long_key));

  // the longer key can be written again
  TestFixture::Write(index, long_key, 3);
  EXPECT_EQ(TestFixture::Read(index, short_key), TestFixture::MakePayload(1));
  EXPECT_EQ(TestFixture::Read(index, long_key), TestFixture::MakePayload(3));
}

TYPED_TEST(ArtFixture, DeleteShorterKeyKeepsLongerKey)
{
  typename TestFixture::VarIndex index{};
  auto short_key = TestFixture::MakeKey(16);
  auto long_key = TestFixture::MakeKey(17);
  TestFixture::Write(index, short_key, 1);
  TestFixture::Write(index, long_key, 2);

  EXPECT_EQ(TestFixture::Delete(index, short_key), TestFixture::MakePayload(1));
  EXPECT_FALSE(TestFixture::Read(index, short_key));
  EXPECT_EQ(TestFixture::Read(index, long_key), TestFixture::MakePayload(2));
}

TYPED_TEST(ArtFixture, InsertUpdateDeleteHandlePrefixKeys)
{
  typename TestFixture::VarIndex index{};
  auto short_key = TestFixture::MakeKey(10);
  auto long_key = TestFixture::MakeKey(20);
  const auto& old_pay = TestFixture::MakePayload(1);
  const auto& new_pay = TestFixture::MakePayload(2);
  TestFixture::Write(index, long_key, 0);

  // a shorter key is not inserted yet
  EXPECT_FALSE(index.Update(short_key.data(), new_pay, short_key.size()));
  EXPECT_FALSE(index.Insert(short_key.data(), old_pay, short_key.size()));
  EXPECT_EQ(index.Insert(short_key.data(), new_pay, short_key.size()), old_pay);

  // update and delete the shorter key
  EXPECT_EQ(index.Update(short_key.data(), new_pay, short_key.size()), old_pay);
  EXPECT_EQ(TestFixture::Read(index, short_key), new_pay);
  EXPECT_EQ(TestFixture::Delete(index, short_key), new_pay);
  EXPECT_FALSE(TestFixture::Delete(index, short_key));
  EXPECT_EQ(TestFixture::Read(index, long_key), TestFixture::MakePayload(0));
}

TYPED_TEST(ArtFixture, UpsertReturnsWhetherKeysExist)
{
  typename TestFixture::VarIndex index{};
  auto short_key = TestFixture::MakeKey(10);
  auto long_key = TestFixture::MakeKey(20);
  auto upsert = [&](std::string& key, const uint64_t val) {
    return index.Upsert(key.data(), TestFixture::MakePayload(val), key.size());
  };

  // new records (including one in a header) are inserted
  EXPECT_FALSE(upsert(long_key, 1));
  EXPECT_FALSE(upsert(short_key, 2));

  // existing records are updated, and their previous payloads are returned
  EXPECT_EQ(upsert(long_key, 3), TestFixture::MakePayload(1));
  EXPECT_EQ(upsert(short_key, 4), TestFixture::MakePayload(2));
  EXPECT_EQ(TestFixture::Read(index, long_key), TestFixture::MakePayload(3));
  EXPECT_EQ(TestFixture::Read(index, short_key), TestFixture::MakePayload(4));

  // deleted records are reused
  EXPECT_TRUE(TestFixture::Delete(index, long_key));
  EXPECT_TRUE(TestFixture::Delete(index, short_key));
  EXPECT_FALSE(upsert(long_key, 5));
  EXPECT_FALSE(upsert(short_key, 6));
  EXPECT_EQ(TestFixture::Read(index, long_key), TestFixture::MakePayload(5));
  EXPECT_EQ(TestFixture::Read(index, short_key), TestFixture::MakePayload(6));
}

TYPED_TEST(ArtFixture, ScanReturnsPrefixKeysInOrder)
{
  constexpr size_t kMaxLen = 20;
  constexpr size_t kMidLen = 10;
  typename TestFixture::VarIndex index{};
  std::map<std::string, uint64_t> expected{};
  for (size_t len = kMaxLen; len > 0; --len) {
    auto key = TestFixture::MakeKey(len);
    TestFixture::Write(index, key, len);
    expected.emplace(key, len);
  }
  EXPECT_EQ(TestFixture::ScanAll(index), TestFixture::ToRecords(expected));

  // scan with boundary keys
  auto mid_key = TestFixture::MakeKey(kMidLen);
  auto&& records = TestFixture::ScanAll(index, TestFixture::ToScanKey(mid_key, true));
  ASSERT_EQ(records.size(), kMaxLen - kMidLen + 1);
  EXPECT_EQ(records.front().first, mid_key);

  records = TestFixture::ScanAll(index, TestFixture::ToScanKey(mid_key, false));
  ASSERT_EQ(records.size(), kMaxLen - kMidLen);
  EXPECT_EQ(records.front().first.size(), kMidLen + 1);

  records = TestFixture::ScanAll(index, std::nullopt, TestFixture::ToScanKey(mid_key, true));
  ASSERT_EQ(records.size(), kMidLen);
  EXPECT_EQ(records.back().first, mid_key);

  records = TestFixture::ScanAll(index, std::nullopt, TestFixture::ToScanKey(mid_key, false));
  ASSERT_EQ(records.size(), kMidLen - 1);
  EXPECT_EQ(records.back().first.size(), kMidLen - 1);
}

/*############################################################################*
 * Test definitions: node types
 *############################################################################*/

TYPED_TEST(ArtFixture, DeletedKeysCanBeWrittenAgainInEachNodeType)
{
  for (const auto cap : kNodeCapacities) {
    typename TestFixture::FixIndex index{};
    for (uint64_t key = 0; key < cap; ++key) {
      index.Write(key, TestFixture::MakePayload(key));
    }

    for (uint64_t key = 0; key < cap; ++key) {
      EXPECT_EQ(index.Delete(key), TestFixture::MakePayload(key)) << "cap: " << cap;
      EXPECT_FALSE(index.Read(key)) << "cap: " << cap;
      if (key % 2 == 0) {
        index.Write(key, TestFixture::MakePayload(key + 1));
      } else {
        EXPECT_FALSE(index.Insert(key, TestFixture::MakePayload(key + 1))) << "cap: " << cap;
      }
    }

    for (uint64_t key = 0; key < cap; ++key) {
      EXPECT_EQ(index.Read(key), TestFixture::MakePayload(key + 1)) << "cap: " << cap;
    }
  }
}

TYPED_TEST(ArtFixture, WriteAfterDeletingAllRecordsSucceeds)
{
  typename TestFixture::FixIndex index{};
  for (uint64_t key = 0; key < kRecNum; ++key) {
    index.Write(key, TestFixture::MakePayload(key));
  }

  // delete all the records to shrink nodes
  for (uint64_t key = 0; key < kRecNum; ++key) {
    EXPECT_EQ(index.Delete(key), TestFixture::MakePayload(key));
    EXPECT_FALSE(index.Read(key));
    if (key + 1 < kRecNum) {
      EXPECT_EQ(index.Read(kRecNum - 1), TestFixture::MakePayload(kRecNum - 1));
    }
  }
  EXPECT_TRUE(TestFixture::ScanAll(index).empty());

  // write the records again
  for (uint64_t key = 0; key < kRecNum; ++key) {
    index.Write(key, TestFixture::MakePayload(key));
  }
  for (uint64_t key = 0; key < kRecNum; ++key) {
    EXPECT_EQ(index.Read(key), TestFixture::MakePayload(key));
  }
}

TYPED_TEST(ArtFixture, DeletingPrefixKeysRemovesEmptyNodesAndKeepsOthers)
{
  typename TestFixture::VarIndex index{};
  auto short_key = TestFixture::MakeKey(16);
  auto long_key = TestFixture::MakeKey(17);
  auto other_key = TestFixture::MakeKey(2, 'z');
  TestFixture::Write(index, other_key, 0);

  for (const auto long_first : {true, false}) {
    TestFixture::Write(index, short_key, 1);
    TestFixture::Write(index, long_key, 2);

    // the node with the header payload becomes empty after the deletions
    if (long_first) {
      EXPECT_EQ(TestFixture::Delete(index, long_key), TestFixture::MakePayload(2));
      EXPECT_EQ(TestFixture::Delete(index, short_key), TestFixture::MakePayload(1));
    } else {
      EXPECT_EQ(TestFixture::Delete(index, short_key), TestFixture::MakePayload(1));
      EXPECT_EQ(TestFixture::Delete(index, long_key), TestFixture::MakePayload(2));
    }
    EXPECT_FALSE(TestFixture::Read(index, short_key));
    EXPECT_FALSE(TestFixture::Read(index, long_key));

    const auto& records = TestFixture::ScanAll(index);
    ASSERT_EQ(records.size(), 1);
    EXPECT_EQ(records.front().first, other_key);
  }
}

TYPED_TEST(ArtFixture, WriteAfterDeletingAllPrefixKeysSucceeds)
{
  constexpr size_t kMaxLen = 20;
  typename TestFixture::VarIndex index{};
  for (size_t len = 1; len <= kMaxLen; ++len) {
    auto key = TestFixture::MakeKey(len);
    TestFixture::Write(index, key, len);
  }

  // delete the keys with even lengths first, and then odd ones
  for (const size_t first : {2, 1}) {
    for (size_t len = first; len <= kMaxLen; len += 2) {
      auto key = TestFixture::MakeKey(len);
      EXPECT_EQ(TestFixture::Delete(index, key), TestFixture::MakePayload(len));
    }
  }
  EXPECT_TRUE(TestFixture::ScanAll(index).empty());

  auto key = TestFixture::MakeKey(kMaxLen);
  TestFixture::Write(index, key, 0);
  EXPECT_EQ(TestFixture::Read(index, key), TestFixture::MakePayload(0));
}

/*############################################################################*
 * Test definitions: memory usage
 *############################################################################*/

TYPED_TEST(ArtFixture, EmptyIndexUsesOnlyRootNode)
{
  typename TestFixture::FixIndex index{};
  const auto [used, allocated] = index.MemoryUsage();
  EXPECT_EQ(allocated, sizeof(component::Node4<TypeParam>));
  EXPECT_GT(used, 0);
  EXPECT_LE(used, allocated);
}

TYPED_TEST(ArtFixture, MemoryUsageReflectsWrittenAndDeletedRecords)
{
  typename TestFixture::FixIndex index{};
  const auto empty_usage = index.MemoryUsage();
  for (uint64_t key = 0; key < kRecNum; ++key) {
    index.Write(key, TestFixture::MakePayload(key));
  }

  // the total usage is the sum of the usage of each depth
  Art<uint64_t, TypeParam> raw_index{};
  for (uint64_t key = 0; key < kRecNum; ++key) {
    const auto& payload = TestFixture::MakePayload(key);
    raw_index.Write(key, sizeof(uint64_t), payload, sizeof(TypeParam));
  }
  const auto [used, allocated] = raw_index.MemoryUsage();
  const auto& detailed = raw_index.MemoryUsageDetailed();
  EXPECT_GT(detailed.size(), 1);
  size_t sum_used = 0;
  size_t sum_alloc = 0;
  for (const auto& [used_at, alloc_at] : detailed) {
    EXPECT_LE(used_at, alloc_at);
    sum_used += used_at;
    sum_alloc += alloc_at;
  }
  EXPECT_EQ(used, sum_used);
  EXPECT_EQ(allocated, sum_alloc);
  if constexpr (!IsInlinable<TypeParam>()) {
    EXPECT_GE(used, kRecNum * sizeof(TypeParam));  // payload blocks are counted
  }

  // the usage returns to the initial one after deleting all the records
  EXPECT_EQ(index.MemoryUsage(), raw_index.MemoryUsage());
  for (uint64_t key = 0; key < kRecNum; ++key) {
    index.Delete(key);
  }
  EXPECT_EQ(index.MemoryUsage(), empty_usage);
}

TEST(ArtMemoryUsageTest, VariableLengthPayloadBlocksAreCounted)
{
  constexpr size_t kPayLen = 100;
  Art<uint64_t, std::byte*> index{};
  const auto [empty_used, empty_alloc] = index.MemoryUsage();
  std::vector<std::byte> payload(kPayLen);
  index.Write(0UL, sizeof(uint64_t), payload.data(), payload.size());
  const auto [used, allocated] = index.MemoryUsage();
  EXPECT_GE(used - empty_used, kPayLen);
  EXPECT_GE(allocated - empty_alloc, kPayLen);
}

/*############################################################################*
 * Test definitions: compressed prefixes
 *############################################################################*/

TYPED_TEST(ArtFixture, KeysBranchingAroundMaxPrefixLengthAreDistinguished)
{
  for (const size_t common_len : {6, 7, 8, 14, 15, 16}) {
    typename TestFixture::VarIndex index{};
    auto key_a = TestFixture::MakeKey(common_len, 'p') + "a-tail";
    auto key_b = TestFixture::MakeKey(common_len, 'p') + "b-tail";
    TestFixture::Write(index, key_b, 2);
    TestFixture::Write(index, key_a, 1);

    EXPECT_EQ(TestFixture::Read(index, key_a), TestFixture::MakePayload(1));
    EXPECT_EQ(TestFixture::Read(index, key_b), TestFixture::MakePayload(2));
    const auto& records = TestFixture::ScanAll(index);
    ASSERT_EQ(records.size(), 2) << "common length: " << common_len;
    EXPECT_EQ(records.front().first, key_a);
    EXPECT_EQ(records.back().first, key_b);
  }
}

TYPED_TEST(ArtFixture, KeysSplittingCompressedPrefixesAreDistinguished)
{
  constexpr size_t kLen = 20;
  typename TestFixture::VarIndex index{};
  std::map<std::string, uint64_t> expected{};
  auto add = [&](std::string key) {
    const auto val = expected.size();
    TestFixture::Write(index, key, val);
    expected.emplace(std::move(key), val);
  };

  const auto& base = TestFixture::MakeKey(kLen, 'm');
  add(base);
  for (size_t i = 0; i < kLen; ++i) {
    // keys branching in the middle of compressed prefixes
    for (const auto c : {'l', 'n'}) {
      auto key = base;
      key[i] = c;
      add(std::move(key));
    }
    // keys that are prefixes of the base key
    if (i > 0) {
      add(base.substr(0, i));
    }
  }

  for (const auto& [key, val] : expected) {
    EXPECT_EQ(TestFixture::Read(index, key), TestFixture::MakePayload(val));
  }
  EXPECT_EQ(TestFixture::ScanAll(index), TestFixture::ToRecords(expected));
}

/*############################################################################*
 * Test definitions: partial keys of 0x00 and 0xFF
 *############################################################################*/

TYPED_TEST(ArtFixture, ScanWithBoundaryPartialKeysInEachNodeType)
{
  for (const auto cap : kNodeCapacities) {
    typename TestFixture::FixIndex index{};
    const auto& keys = TestFixture::MakePartialKeys(cap);
    const auto next_key = kMaxPartialKey + 1;  // a key in another node
    for (const auto key : keys) {
      index.Write(key, TestFixture::MakePayload(key));
    }
    index.Write(next_key, TestFixture::MakePayload(next_key));

    // open/closed begin keys with 0xFF
    auto&& records = TestFixture::ScanAll(index, TestFixture::ToScanKey(kMaxPartialKey, false));
    ASSERT_EQ(records.size(), 1) << "cap: " << cap;
    EXPECT_EQ(records.front().first, next_key);
    records = TestFixture::ScanAll(index, TestFixture::ToScanKey(kMaxPartialKey, true));
    ASSERT_EQ(records.size(), 2) << "cap: " << cap;
    EXPECT_EQ(records.front().first, kMaxPartialKey);

    // open/closed begin keys with 0x00
    records = TestFixture::ScanAll(index, TestFixture::ToScanKey(0, false));
    ASSERT_EQ(records.size(), cap) << "cap: " << cap;
    EXPECT_EQ(records.front().first, keys[1]);
    records = TestFixture::ScanAll(index, TestFixture::ToScanKey(0, true));
    ASSERT_EQ(records.size(), cap + 1) << "cap: " << cap;

    // open/closed end keys with 0x00 and 0xFF
    records = TestFixture::ScanAll(index, std::nullopt, TestFixture::ToScanKey(0, false));
    EXPECT_TRUE(records.empty()) << "cap: " << cap;
    records = TestFixture::ScanAll(index, std::nullopt, TestFixture::ToScanKey(0, true));
    ASSERT_EQ(records.size(), 1) << "cap: " << cap;
    records =
        TestFixture::ScanAll(index, std::nullopt, TestFixture::ToScanKey(kMaxPartialKey, false));
    ASSERT_EQ(records.size(), cap - 1) << "cap: " << cap;
    records = TestFixture::ScanAll(index, std::nullopt,  //
                                   TestFixture::ToScanKey(kMaxPartialKey, true));
    ASSERT_EQ(records.size(), cap) << "cap: " << cap;
  }
}

/*############################################################################*
 * Test definitions: backward scans
 *############################################################################*/

TYPED_TEST(ArtFixture, BackwardScansWithPrefixKeysReverseForwardScans)
{
  constexpr size_t kLen = 12;
  typename TestFixture::VarIndex index{};
  std::vector<std::string> keys{};
  const auto& base = TestFixture::MakeKey(kLen, 'm');
  keys.emplace_back(base);
  for (size_t i = 0; i < kLen; ++i) {
    for (const auto c : {'l', 'n'}) {
      auto key = base;
      key[i] = c;
      keys.emplace_back(std::move(key));
    }
    if (i > 0) {
      keys.emplace_back(base.substr(0, i));
    }
  }
  for (size_t i = 0; i < keys.size(); ++i) {
    TestFixture::Write(index, keys[i], i);
  }

  // check all the combinations of boundary keys
  auto bounds = keys;
  bounds.emplace_back("a");  // a key smaller than all the keys
  bounds.emplace_back("z");  // a key larger than all the keys
  std::vector<typename TestFixture::VarScanKey> scan_keys = {std::nullopt};
  for (auto& key : bounds) {
    scan_keys.emplace_back(TestFixture::ToScanKey(key, true));
    scan_keys.emplace_back(TestFixture::ToScanKey(key, false));
  }
  for (const auto& begin_key : scan_keys) {
    for (const auto& end_key : scan_keys) {
      TestFixture::VerifyBackwardScan(index, begin_key, end_key);
    }
  }
}

TYPED_TEST(ArtFixture, BackwardScansWithBoundaryPartialKeysReverseForwardScans)
{
  for (const auto cap : kNodeCapacities) {
    typename TestFixture::FixIndex index{};
    const auto& keys = TestFixture::MakePartialKeys(cap);
    const auto next_key = kMaxPartialKey + 1;  // a key in another node
    for (const auto key : keys) {
      index.Write(key, TestFixture::MakePayload(key));
    }
    index.Write(next_key, TestFixture::MakePayload(next_key));

    std::vector<typename TestFixture::FixScanKey> scan_keys = {std::nullopt};
    for (const uint64_t key :
         {0UL, 1UL, keys[1], kMaxPartialKey - 1, kMaxPartialKey, next_key, next_key + 1}) {
      scan_keys.emplace_back(TestFixture::ToScanKey(key, true));
      scan_keys.emplace_back(TestFixture::ToScanKey(key, false));
    }
    for (const auto& begin_key : scan_keys) {
      for (const auto& end_key : scan_keys) {
        TestFixture::VerifyBackwardScan(index, begin_key, end_key);
      }
    }
  }
}

TYPED_TEST(ArtFixture, BackwardScansSkipDeletedRecords)
{
  typename TestFixture::FixIndex index{};
  for (uint64_t key = 0; key < kRecNum; ++key) {
    index.Write(key, TestFixture::MakePayload(key));
  }
  for (uint64_t key = 0; key < kRecNum; key += 3) {
    index.Delete(key);
  }
  TestFixture::VerifyBackwardScan(index, typename TestFixture::FixScanKey{},
                                  typename TestFixture::FixScanKey{});

  // an empty index returns no records
  typename TestFixture::FixIndex empty_index{};
  EXPECT_TRUE(TestFixture::ScanAllBackward(empty_index).empty());
}

/*############################################################################*
 * Test definitions: bulkload
 *############################################################################*/

TYPED_TEST(ArtFixture, BulkloadedFixedKeysBehaveAsWrittenOnes)
{
  using Entry = std::tuple<uint64_t, TypeParam>;

  // sequential keys and sparse keys (including those with long common prefixes)
  std::vector<std::vector<uint64_t>> key_sets{{}, {}};
  for (uint64_t i = 0; i < kRecNum; ++i) {
    key_sets[0].emplace_back(i);
    key_sets[1].emplace_back(i * 0x0101010101UL);
  }
  for (const auto cap : kNodeCapacities) {
    key_sets.emplace_back(TestFixture::MakePartialKeys(cap));
  }

  for (const auto thread_num : {1UL, 4UL}) {
    for (const auto& keys : key_sets) {
      std::vector<Entry> entries{};
      typename TestFixture::FixIndex written{};
      for (const auto key : keys) {
        entries.emplace_back(key, TestFixture::MakePayload(key));
        written.Write(key, TestFixture::MakePayload(key));
      }
      typename TestFixture::FixIndex index{};
      index.Bulkload(entries, thread_num);

      for (const auto key : keys) {
        ASSERT_EQ(index.Read(key), TestFixture::MakePayload(key));
      }
      ASSERT_EQ(TestFixture::ScanAll(index), TestFixture::ScanAll(written));
      ASSERT_EQ(TestFixture::ScanAllBackward(index), TestFixture::ScanAllBackward(written));

      // the bulkloaded tree can be modified as usual
      typename TestFixture::FixIndex empty{};
      for (const auto key : keys) {
        ASSERT_EQ(index.Delete(key), TestFixture::MakePayload(key));
      }
      ASSERT_TRUE(TestFixture::ScanAll(index).empty());
      ASSERT_EQ(index.MemoryUsage(), empty.MemoryUsage());
    }
  }
}

TYPED_TEST(ArtFixture, BulkloadedPrefixKeysBehaveAsWrittenOnes)
{
  using Entry = std::tuple<char*, TypeParam, size_t>;

  // keys with long common prefixes and keys that are prefixes of other keys
  constexpr size_t kLen = 20;
  std::map<std::string, uint64_t> expected{};
  const auto& base = TestFixture::MakeKey(kLen, 'm');
  for (size_t i = 0; i < kLen; ++i) {
    for (const auto c : {'l', 'n'}) {
      auto key = base;
      key[i] = c;
      expected.emplace(std::move(key), expected.size());
    }
    expected.emplace(base.substr(0, i + 1), expected.size());
  }

  for (const auto thread_num : {1UL, 4UL}) {
    std::vector<std::string> keys{};
    std::vector<Entry> entries{};
    keys.reserve(expected.size());
    entries.reserve(expected.size());
    for (const auto& [key, val] : expected) {
      keys.emplace_back(key);
    }
    for (size_t i = 0; i < keys.size(); ++i) {
      entries.emplace_back(keys[i].data(), TestFixture::MakePayload(expected[keys[i]]),
                           keys[i].size());
    }
    typename TestFixture::VarIndex index{};
    index.Bulkload(entries, thread_num);

    for (const auto& [key, val] : expected) {
      ASSERT_EQ(TestFixture::Read(index, key), TestFixture::MakePayload(val));
    }
    ASSERT_EQ(TestFixture::ScanAll(index), TestFixture::ToRecords(expected));

    // insert keys that split compressed prefixes, and then delete all the keys
    auto split_key = base.substr(0, 3) + "x";
    TestFixture::Write(index, split_key, 0);
    EXPECT_EQ(TestFixture::Read(index, split_key), TestFixture::MakePayload(0));
    EXPECT_TRUE(TestFixture::Delete(index, split_key));
    for (const auto& [key, val] : expected) {
      ASSERT_EQ(TestFixture::Delete(index, key), TestFixture::MakePayload(val));
    }
    ASSERT_TRUE(TestFixture::ScanAll(index).empty());
  }
}

TYPED_TEST(ArtFixture, InvalidBulkloadThrowsExceptions)
{
  using Entry = std::tuple<uint64_t, TypeParam>;
  const auto& payload = TestFixture::MakePayload(0);
  typename TestFixture::FixIndex index{};

  // the entries must be sorted without duplicates
  const std::vector<Entry> unsorted = {{2, payload}, {1, payload}};
  EXPECT_THROW(index.Bulkload(unsorted), std::invalid_argument);
  const std::vector<Entry> duplicated = {{1, payload}, {1, payload}};
  EXPECT_THROW(index.Bulkload(duplicated), std::invalid_argument);
  EXPECT_TRUE(TestFixture::ScanAll(index).empty());

  // the index must be empty
  const std::vector<Entry> entries = {{1, payload}, {2, payload}};
  index.Bulkload(entries);
  EXPECT_EQ(TestFixture::ScanAll(index).size(), entries.size());
  EXPECT_THROW(index.Bulkload(entries), std::logic_error);
}

TEST(ArtBulkloadTest, KeysOverMultipleChunksCanBeBulkloaded)
{
  // keys over several megabytes (i.e., over multiple key chunks)
  constexpr size_t kKeyLen = kMaxVarKeySize;
  constexpr size_t kKeyNum = (4UL << 20UL) / kKeyLen;
  static_assert(kKeyLen >= 8);
  using Entry = std::tuple<char*, uint64_t, size_t>;
  std::vector<std::string> keys{};
  keys.reserve(kKeyNum);
  for (size_t i = 0; i < kKeyNum; ++i) {
    auto&& key = keys.emplace_back(kKeyLen, 'k');
    for (size_t j = 1, val = i; j < 8; ++j, val /= 10) {  // zero-padded seven digits
      key[kKeyLen - j] = static_cast<char>('0' + (val % 10));
    }
  }

  for (const auto thread_num : {1UL, 4UL}) {
    std::vector<Entry> entries{};
    entries.reserve(kKeyNum);
    for (size_t i = 0; i < kKeyNum; ++i) {
      entries.emplace_back(keys[i].data(), i, kKeyLen);
    }
    ArtFixLen<char*, uint64_t> index{};
    index.Bulkload(entries, thread_num);
    for (size_t i = 0; i < kKeyNum; ++i) {
      ASSERT_EQ(index.Read(keys[i].data(), kKeyLen), i);
    }
  }
}

TEST(ArtBulkloadTest, VariableLengthPayloadsCanBeBulkloaded)
{
  using Entry = std::tuple<uint64_t, std::byte*, size_t, size_t>;
  std::vector<std::vector<std::byte>> payloads{};
  std::vector<Entry> entries{};
  for (uint64_t key = 0; key < kRecNum; ++key) {
    auto& payload = payloads.emplace_back(key % kMaxVarPaySize, static_cast<std::byte>(key));
    entries.emplace_back(key, payload.data(), sizeof(uint64_t), payload.size());
  }
  Art<uint64_t, std::byte*> index{};
  index.Bulkload(entries);

  typename Art<uint64_t, std::byte*>::PayloadBuf buf{};
  for (uint64_t key = 0; key < kRecNum; ++key) {
    ASSERT_TRUE(index.Read(key, sizeof(uint64_t), &buf));
    ASSERT_EQ(buf.len, payloads[key].size());
    if (buf.len > 0) {  // empty vectors may not have valid addresses
      EXPECT_EQ(std::memcmp(&(buf.data[0]), payloads[key].data(), buf.len), 0);
    }
  }
}

/*############################################################################*
 * Test definitions: key lengths
 *############################################################################*/

TYPED_TEST(ArtFixture, SingleByteKeysAreSortedAsUnsignedBytes)
{
  typename TestFixture::VarIndex index{};
  std::map<std::string, uint64_t> expected{};
  for (int64_t b = kMaxPartialKey; b >= 0; --b) {
    auto key = std::string(1, static_cast<char>(b));
    TestFixture::Write(index, key, b);
    expected.emplace(key, b);
  }

  for (const auto& [key, val] : expected) {
    EXPECT_EQ(TestFixture::Read(index, key), TestFixture::MakePayload(val));
  }
  EXPECT_EQ(TestFixture::ScanAll(index), TestFixture::ToRecords(expected));
}

TYPED_TEST(ArtFixture, MaxLengthKeysCanBeWritten)
{
  typename TestFixture::VarIndex index{};
  std::map<std::string, uint64_t> expected{};
  const auto& base = TestFixture::MakeKey(kMaxVarKeySize, 'x');
  for (auto key : {base, base.substr(0, kMaxVarKeySize - 1),  //
                   base.substr(0, kMaxVarKeySize - 1) + 'y', 'w' + base.substr(1)}) {
    const auto val = expected.size();
    TestFixture::Write(index, key, val);
    expected.emplace(key, val);
  }

  for (const auto& [key, val] : expected) {
    EXPECT_EQ(TestFixture::Read(index, key), TestFixture::MakePayload(val));
  }
  EXPECT_EQ(TestFixture::ScanAll(index), TestFixture::ToRecords(expected));
}

TYPED_TEST(ArtFixture, InvalidKeyLengthsThrowExceptions)
{
  typename TestFixture::VarIndex index{};
  auto key = TestFixture::MakeKey(kMaxVarKeySize + 1);
  const auto& payload = TestFixture::MakePayload(0);

  EXPECT_THROW(index.Write(key.data(), payload, 0), std::invalid_argument);
  EXPECT_THROW(index.Write(key.data(), payload, key.size()), std::invalid_argument);
  EXPECT_THROW(std::ignore = index.Read(key.data(), 0), std::invalid_argument);
  EXPECT_THROW(std::ignore = index.Read(key.data(), key.size()), std::invalid_argument);
}

/*############################################################################*
 * Test definitions: payloads with the most significant bit
 *############################################################################*/

TEST(ArtPayloadTest, PayloadsWithMSBAreNotMistakenForChildren)
{
  ArtFixLen<uint64_t, uint64_t> index{};
  const std::vector<uint64_t> payloads = {kMSBValue, kAllOnesValue, 0};
  for (uint64_t key = 0; key < payloads.size(); ++key) {
    index.Write(key, payloads[key]);
  }

  for (uint64_t key = 0; key < payloads.size(); ++key) {
    EXPECT_EQ(index.Read(key), payloads[key]);
  }
  uint64_t count = 0;
  for (auto&& iter = index.Scan(); iter; ++iter, ++count) {
    EXPECT_EQ(iter.GetKey(), count);
    EXPECT_EQ(iter.GetPayload(), payloads[count]);
  }
  EXPECT_EQ(count, payloads.size());

  EXPECT_EQ(index.Update(2UL, kMSBValue), 0);
  EXPECT_EQ(index.Delete(2UL), kMSBValue);
  EXPECT_FALSE(index.Read(2UL));
}

TEST(ArtPayloadTest, NegativeSignedPayloadsAreReadCorrectly)
{
  ArtFixLen<uint64_t, int64_t> index{};
  const std::vector<int64_t> payloads = {-1, std::numeric_limits<int64_t>::min()};
  for (uint64_t key = 0; key < payloads.size(); ++key) {
    index.Write(key, payloads[key]);
  }
  for (uint64_t key = 0; key < payloads.size(); ++key) {
    EXPECT_EQ(index.Read(key), payloads[key]);
  }
}

/*############################################################################*
 * Test definitions: variable-length payloads
 *############################################################################*/

/**
 * @brief A fixture class for variable-length payloads.
 *
 */
class VarPayloadFixture : public testing::Test
{
 protected:
  /*##########################################################################*
   * Type aliases
   *##########################################################################*/

  using Index = Art<char*, std::byte*>;
  using PayloadBuf = typename Index::PayloadBuf;

  /*##########################################################################*
   * Setup/Teardown
   *##########################################################################*/

  void
  SetUp() override
  {
  }

  void
  TearDown() override
  {
  }

  /*##########################################################################*
   * Utility functions
   *##########################################################################*/

  /**
   * @param len The length of a payload.
   * @param seed A seed value for payload contents.
   * @return A payload with a given length.
   */
  static auto
  MakePayload(  //
      const size_t len,
      const size_t seed)  //
      -> std::vector<std::byte>
  {
    std::vector<std::byte> payload(len);
    for (size_t i = 0; i < len; ++i) {
      payload[i] = static_cast<std::byte>(seed + i);
    }
    return payload;
  }

  /**
   * @brief Write a given payload.
   *
   * @param key A target key.
   * @param payload A target payload.
   */
  void
  Write(  //
      std::string key,
      std::vector<std::byte> payload)
  {
    index_.Write(key.data(), key.size(), payload.data(), payload.size());
  }

  /**
   * @param key A target key.
   * @return The payload of a given key if it exists.
   */
  auto
  Read(                 //
      std::string key)  //
      -> std::optional<std::vector<std::byte>>
  {
    PayloadBuf buf{};
    if (!index_.Read(key.data(), key.size(), &buf)) return std::nullopt;
    return std::vector<std::byte>(&(buf.data[0]), &(buf.data[0]) + buf.len);
  }

  /**
   * @brief Concatenate a current payload and a delta.
   *
   * @param old_pay A current payload.
   * @param old_len The length of the current payload.
   * @param delta A delta to be appended.
   * @param delta_len The length of the delta.
   * @param out_pay A buffer for a merged payload.
   * @return The length of the merged payload.
   */
  static auto
  AppendMerger(  //
      const std::byte* old_pay,
      const size_t old_len,
      const std::byte* delta,
      const size_t delta_len,
      std::byte* out_pay)  //
      -> size_t
  {
    std::memcpy(out_pay, old_pay, old_len);
    std::memcpy(out_pay + old_len, delta, delta_len);
    return old_len + delta_len;
  }

  /*##########################################################################*
   * Internal member variables
   *##########################################################################*/

  /// @brief A target index.
  Index index_{};
};

TEST_F(VarPayloadFixture, PayloadsWithBoundaryLengthsCanBeWritten)
{
  const std::vector<size_t> lengths = {0, 1, 8, 9, kMaxVarPaySize};
  for (size_t i = 0; i < lengths.size(); ++i) {
    Write(std::to_string(i), MakePayload(lengths[i], i));
  }
  for (size_t i = 0; i < lengths.size(); ++i) {
    EXPECT_EQ(Read(std::to_string(i)), MakePayload(lengths[i], i)) << "length: " << lengths[i];
  }
}

TEST_F(VarPayloadFixture, UpdatesChangingPayloadLengthsSucceed)
{
  const std::string key = "key";
  for (const size_t len : std::vector<size_t>{1, kMaxVarPaySize, 0, 16, 3}) {
    Write(key, MakePayload(len, len));
    EXPECT_EQ(Read(key), MakePayload(len, len)) << "length: " << len;
  }

  auto key_copy = key;
  auto payload = MakePayload(4, 0);
  PayloadBuf old{};
  EXPECT_TRUE(index_.Update(key_copy.data(), key.size(), payload.data(), payload.size(), &old));
  EXPECT_EQ(old.len, 3);
  EXPECT_TRUE(index_.Delete(key_copy.data(), key.size(), &old));
  EXPECT_EQ(old.len, 4);
  EXPECT_FALSE(Read(key));
}

TEST_F(VarPayloadFixture, PayloadsInHeadersAndScansReturnCorrectLengths)
{
  constexpr size_t kMaxLen = 20;
  for (size_t len = kMaxLen; len > 0; --len) {
    Write(std::string(len, 'a'), MakePayload(len, len));
  }

  size_t len = 1;
  for (auto&& iter = index_.Scan(); iter; ++iter, ++len) {
    EXPECT_EQ(iter.GetKeyLength(), len);
    ASSERT_EQ(iter.GetPayloadLength(), len);
    const auto& expected = MakePayload(len, len);
    EXPECT_EQ(std::memcmp(iter.GetPayload(), expected.data(), len), 0);
  }
  EXPECT_EQ(len, kMaxLen + 1);
}

TEST_F(VarPayloadFixture, IteratorsRetainCopiedPayloads)
{
  constexpr size_t kOldLen = 4;
  constexpr size_t kNewLen = 16;
  const std::string key = "key";
  Write(key, MakePayload(kOldLen, 0));

  auto&& iter = index_.Scan();
  ASSERT_TRUE(iter);

  // the payload block is reallocated, but the iterator retains its copy
  Write(key, MakePayload(kNewLen, 1));
  const auto& expected = MakePayload(kOldLen, 0);
  ASSERT_EQ(iter.GetPayloadLength(), kOldLen);
  EXPECT_EQ(std::memcmp(iter.GetPayload(), expected.data(), kOldLen), 0);
}

TEST_F(VarPayloadFixture, MergersCanChangePayloadLengths)
{
  std::string key = "key";
  auto base = MakePayload(3, 0);
  auto delta = MakePayload(5, 3);
  index_.Write(key.data(), key.size(), base.data(), base.size());
  index_.Write(key.data(), key.size(), delta.data(), delta.size(), &AppendMerger);
  EXPECT_EQ(Read(key), MakePayload(8, 0));
}

TEST_F(VarPayloadFixture, UpsertWithMergersReturnsPreviousPayloads)
{
  std::string key = "key";
  auto base = MakePayload(3, 0);
  auto delta = MakePayload(5, 3);
  PayloadBuf old{};
  EXPECT_FALSE(
      index_.Upsert(key.data(), key.size(), base.data(), base.size(), &old, &AppendMerger));
  EXPECT_TRUE(
      index_.Upsert(key.data(), key.size(), delta.data(), delta.size(), &old, &AppendMerger));
  ASSERT_EQ(old.len, base.size());
  EXPECT_EQ(std::memcmp(&(old.data[0]), base.data(), base.size()), 0);
  EXPECT_EQ(Read(key), MakePayload(8, 0));
}

TEST_F(VarPayloadFixture, InvalidPayloadLengthsThrowExceptions)
{
  std::string key = "key";
  auto payload = MakePayload(kMaxVarPaySize + 1, 0);
  EXPECT_THROW(index_.Write(key.data(), key.size(), payload.data(), payload.size()),
               std::invalid_argument);
  EXPECT_THROW(std::ignore = index_.Insert(key.data(), key.size(), payload.data(), payload.size()),
               std::invalid_argument);

  // fixed-length payloads must have just sizeof(Payload) bytes
  Art<uint64_t, uint64_t> fix_index{};
  const uint64_t fix_payload = 0;
  EXPECT_THROW(fix_index.Write(0UL, sizeof(uint64_t), fix_payload, sizeof(uint32_t)),
               std::invalid_argument);
}

/*############################################################################*
 * Test definitions: delta updates
 *############################################################################*/

/**
 * @brief Add a delta to a current payload.
 *
 * @param old_pay A current payload.
 * @param delta A delta to be added.
 * @param out_pay A buffer for a merged payload.
 * @return The length of the merged payload.
 */
auto
AddDeltaMerger(  //
    const uint64_t* old_pay,
    size_t /*old_len*/,
    const uint32_t* delta,
    size_t /*delta_len*/,
    uint64_t* out_pay)  //
    -> size_t
{
  *out_pay = *old_pay + *delta;
  return sizeof(uint64_t);
}

/**
 * @brief Append a delta to a current variable-length payload.
 *
 * @param old_pay A current payload.
 * @param old_len The length of the current payload.
 * @param delta A delta to be appended.
 * @param delta_len The length of the delta.
 * @param out_pay A buffer for a merged payload.
 * @return The length of the merged payload.
 */
auto
AppendDeltaMerger(  //
    const std::byte* old_pay,
    const size_t old_len,
    const uint32_t* delta,
    const size_t delta_len,
    std::byte* out_pay)  //
    -> size_t
{
  std::memcpy(out_pay, old_pay, old_len);
  std::memcpy(out_pay + old_len, delta, delta_len);
  return old_len + delta_len;
}

TEST(ArtDeltaTest, DeltasAreMergedIntoFixedLengthPayloads)
{
  Art<uint64_t, uint64_t, uint32_t> index{};
  constexpr uint64_t kKey = 1;
  constexpr uint64_t kInitVal = 10;
  constexpr uint32_t kDelta = 5;
  index.Write(kKey, sizeof(uint64_t), kInitVal, sizeof(uint64_t));

  typename Art<uint64_t, uint64_t, uint32_t>::PayloadBuf buf{};
  EXPECT_TRUE(index.template Update<uint32_t>(kKey, sizeof(uint64_t), kDelta, sizeof(uint32_t),
                                              &buf, &AddDeltaMerger));
  EXPECT_EQ(buf.Get(), kInitVal);
  ASSERT_TRUE(index.Read(kKey, sizeof(uint64_t), &buf));
  EXPECT_EQ(buf.Get(), kInitVal + kDelta);

  // a delta cannot create a new record
  EXPECT_FALSE(index.template Update<uint32_t>(kKey + 1, sizeof(uint64_t), kDelta, sizeof(uint32_t),
                                               nullptr, &AddDeltaMerger));
  EXPECT_FALSE(index.Read(kKey + 1, sizeof(uint64_t), &buf));

  // a delta must have just sizeof(Delta) bytes
  EXPECT_THROW(std::ignore = index.template Update<uint32_t>(
                   kKey, sizeof(uint64_t), kDelta, sizeof(uint64_t), nullptr, &AddDeltaMerger),
               std::invalid_argument);
}

TEST(ArtDeltaTest, FixLenWrapperAcceptsDeltas)
{
  ArtFixLen<uint64_t, uint64_t, uint32_t> index{};
  constexpr uint64_t kKey = 1;
  index.Write(kKey, 10UL);
  EXPECT_EQ(index.template Update<uint32_t>(kKey, 5U, sizeof(uint64_t), &AddDeltaMerger), 10UL);
  EXPECT_EQ(index.Read(kKey), 15UL);
}

TEST(ArtDeltaTest, DeltasAreMergedIntoVariableLengthPayloads)
{
  Art<char*, std::byte*, uint32_t> index{};
  std::string key = "key";
  const std::vector<std::byte> base = {std::byte{1}, std::byte{2}};
  constexpr uint32_t kDelta = 0x03040506;
  index.Write(key.data(), key.size(), const_cast<std::byte*>(base.data()), base.size());
  EXPECT_TRUE(index.template Update<uint32_t>(key.data(), key.size(), kDelta, sizeof(uint32_t),
                                              nullptr, &AppendDeltaMerger));

  typename Art<char*, std::byte*, uint32_t>::PayloadBuf buf{};
  ASSERT_TRUE(index.Read(key.data(), key.size(), &buf));
  ASSERT_EQ(buf.len, base.size() + sizeof(uint32_t));
  EXPECT_EQ(std::memcmp(&(buf.data[0]), base.data(), base.size()), 0);
  EXPECT_EQ(std::memcmp(&(buf.data[base.size()]), &kDelta, sizeof(uint32_t)), 0);
}

}  // namespace art::test
}  // namespace dbgroup::index
