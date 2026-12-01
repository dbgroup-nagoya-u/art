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
#include "dbgroup/index/art/component/node_header.hpp"

// C++ standard libraries
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>

// external libraries
#include <gtest/gtest.h>

// our libraries
#include <dbgroup/index/utility.hpp>

// local sources
#include "dbgroup/index/art/component/common.hpp"
#include "dbgroup/index/art/utility.hpp"

namespace dbgroup::index::art::component::test
{
/*############################################################################*
 * Global constants and classes
 *############################################################################*/

/// a payload whose most significant bit is set.
constexpr uint64_t kMSBValue = 1UL << 63UL;

/// a payload whose bits are all set.
constexpr uint64_t kAllOnesValue = ~0UL;

/// a payload with a small value.
constexpr uint64_t kSmallValue = 123;

/**
 * @brief A payload class that cannot be inlined.
 *
 */
struct LongPayload {
  /// the first word.
  uint64_t upper{};

  /// the second word.
  uint64_t lower{};

  auto operator==(const LongPayload&) const -> bool = default;
};

/*############################################################################*
 * Fixture definitions
 *############################################################################*/

class NodeHeaderFixture : public testing::Test
{
 protected:
  /*##########################################################################*
   * Type aliases
   *##########################################################################*/

  using Payload = uint64_t;

  /**
   * @brief A class for creating and releasing a node header in tests.
   *
   * Note that the destructor of `NodeHeader` is protected, so this class makes
   * it public implicitly.
   */
  class Header : public NodeHeader<Payload>
  {
   public:
    /*########################################################################*
     * Public constructors and assignment operators
     *########################################################################*/

    using NodeHeader<Payload>::NodeHeader;
  };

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
};

template <class Payload>
class RecordFixture : public testing::Test
{
 protected:
  /*##########################################################################*
   * Type aliases
   *##########################################################################*/

  using Node = NodeHeader<Payload>;
  using Container = typename Node::Container;
  using Record_t = typename Node::Record;
  using RecordRef_t = typename Node::RecordRef;

  /*##########################################################################*
   * Internal constants
   *##########################################################################*/

  /// the number of records for tests.
  static constexpr size_t kRecNum = 16;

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
   * @param val a seed value.
   * @return a payload created from a given value.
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
   * @param pos the position of a record.
   * @return a reference to the record.
   */
  auto
  GetRef(                //
      const size_t pos)  //
      -> RecordRef_t
  {
    return RecordRef_t{&(containers_[pos]), flags_, pos};
  }

  /**
   * @return a dummy node pointer (never dereferenced).
   */
  auto
  GetDummyChild()  //
      -> Node*
  {
    return reinterpret_cast<Node*>(&dummy_);
  }

  /*##########################################################################*
   * Internal member variables
   *##########################################################################*/

  /// containers for tests.
  Container containers_[kRecNum]{};

  /// payload flags for tests.
  uint8_t flags_[GetFlagBytes(kRecNum)]{};

  /// a dummy region for node pointers.
  uint64_t dummy_{};
};

/*############################################################################*
 * Preparation for typed testing
 *############################################################################*/

using Payloads = ::testing::Types<uint64_t, LongPayload>;
TYPED_TEST_SUITE(RecordFixture, Payloads);

/*############################################################################*
 * Test definitions
 *############################################################################*/

TEST_F(NodeHeaderFixture, PayloadSettersGettersPerformCorrectly)
{
  const Payload old_payload{123};
  const Payload new_payload{234};
  auto&& header = std::make_unique<Header>();

  EXPECT_FALSE(header->GetPayload());
  EXPECT_EQ(header->UpdatePayloadIfExist(old_payload), kKeyNotExist);

  EXPECT_EQ(header->SetPayloadIfEmpty(old_payload), kSuccess);
  auto&& payload = header->GetPayload();
  EXPECT_EQ(payload, old_payload);

  EXPECT_EQ(header->SetPayloadIfEmpty(new_payload), kKeyExist);
  payload = header->GetPayload();
  EXPECT_EQ(payload, old_payload);

  header->SetPayload(new_payload);
  payload = header->GetPayload();
  EXPECT_EQ(payload, new_payload);

  EXPECT_EQ(header->UpdatePayloadIfExist(old_payload), kSuccess);
  payload = header->GetPayload();
  EXPECT_EQ(payload, old_payload);
}

TEST_F(NodeHeaderFixture, Node4WithHeaderPayloadCannotShrink)
{
  const Payload payload{123};
  auto&& header = std::make_unique<Header>();
  EXPECT_TRUE(header->CanShrink());

  // a header payload must be kept even if there are no records
  header->SetPayload(payload);
  EXPECT_FALSE(header->CanShrink());

  EXPECT_EQ(header->DeletePayloadIfExist(), kSuccess);
  EXPECT_TRUE(header->CanShrink());
}

TEST_F(NodeHeaderFixture, PrefixModifiersPerformCorrectly)
{
  const char str_key[] = "0123456789abcde";
  const auto* key = ConvertToBinaryData(str_key);
  const auto base_len = 7;
  const auto reduce_len = 4;
  const auto modified_len = base_len - reduce_len;

  auto&& header = std::make_unique<Header>(key, 0, base_len);
  EXPECT_EQ(header->GetPrefixLength(), base_len);
  for (size_t i = 0; i < base_len; ++i) {
    EXPECT_EQ(header->GetPrefixAt(i), key[i]);
  }

  header->ReducePrefix(reduce_len);
  EXPECT_EQ(header->GetPrefixLength(), modified_len);
  for (size_t i = 0; i < modified_len; ++i) {
    EXPECT_EQ(header->GetPrefixAt(i), key[reduce_len + i]);
  }
}

TYPED_TEST(RecordFixture, InlinableFlagsAreDeterminedBySize)
{
  EXPECT_TRUE(IsInlinable<uint64_t>());
  EXPECT_TRUE(IsInlinable<uint32_t>());
  EXPECT_FALSE(IsInlinable<LongPayload>());
}

TYPED_TEST(RecordFixture, EmptyRecordHasNoValue)
{
  const typename TestFixture::Record_t empty_record{};
  EXPECT_TRUE(empty_record.IsEmpty());
  EXPECT_FALSE(empty_record.HasChild());
  EXPECT_FALSE(empty_record.HasPayload());
  EXPECT_FALSE(empty_record.GetPayload());

  const auto& ref = this->GetRef(0);
  EXPECT_TRUE(ref);
  EXPECT_TRUE(ref.Load().IsEmpty());
  EXPECT_FALSE(ref.HasChild());
  EXPECT_FALSE(ref.HasPayload());

  const typename TestFixture::RecordRef_t null_ref{};
  EXPECT_FALSE(null_ref);
}

TYPED_TEST(RecordFixture, RecordWithNodePointerHasChild)
{
  auto* child = this->GetDummyChild();
  auto&& ref = this->GetRef(0);
  ref.SetChild(child);

  const auto& record = ref.Load();
  EXPECT_FALSE(record.IsEmpty());
  EXPECT_TRUE(record.HasChild());
  EXPECT_EQ(record.GetChild(), child);
  EXPECT_FALSE(record.HasPayload());
  EXPECT_FALSE(record.GetPayload());
}

TYPED_TEST(RecordFixture, RecordWithPayloadHasPayloadEvenIfMSBIsSet)
{
  for (const auto val : {kSmallValue, kMSBValue, kAllOnesValue}) {
    const auto& payload = TestFixture::MakePayload(val);
    auto&& ref = this->GetRef(0);
    ref.SetPayload(payload);

    const auto& record = ref.Load();
    EXPECT_FALSE(record.IsEmpty());
    EXPECT_FALSE(record.HasChild());
    EXPECT_TRUE(record.HasPayload());
    EXPECT_EQ(record.GetPayload(), payload);

    ref.Clear();
    EXPECT_TRUE(ref.Load().IsEmpty());
  }
}

TYPED_TEST(RecordFixture, SetPayloadOverwritesExistingPayload)
{
  const auto& old_payload = TestFixture::MakePayload(kSmallValue);
  const auto& new_payload = TestFixture::MakePayload(kMSBValue);
  auto&& ref = this->GetRef(0);

  ref.SetPayload(old_payload);
  EXPECT_EQ(ref.GetPayload(), old_payload);
  ref.SetPayload(new_payload);
  EXPECT_EQ(ref.GetPayload(), new_payload);

  // replacing a payload with a child releases the payload
  ref.SetChild(this->GetDummyChild());
  EXPECT_TRUE(ref.HasChild());
  EXPECT_FALSE(ref.HasPayload());
}

TYPED_TEST(RecordFixture, FlagsAreIndependentForEachPosition)
{
  constexpr size_t kChildPos = 3;
  constexpr size_t kPayloadPos = 9;
  const auto& payload = TestFixture::MakePayload(kAllOnesValue);
  this->GetRef(kChildPos).SetChild(this->GetDummyChild());
  this->GetRef(kPayloadPos).SetPayload(payload);

  for (size_t i = 0; i < TestFixture::kRecNum; ++i) {
    const auto& record = this->GetRef(i).Load();
    EXPECT_EQ(HasPayloadAt(this->flags_, i), i == kPayloadPos);
    EXPECT_EQ(record.HasPayload(), i == kPayloadPos);
    EXPECT_EQ(record.HasChild(), i == kChildPos);
    EXPECT_EQ(record.IsEmpty(), i != kChildPos && i != kPayloadPos);
  }

  this->GetRef(kPayloadPos).Clear();
}

TYPED_TEST(RecordFixture, MoveTransfersRecords)
{
  const auto& payload = TestFixture::MakePayload(kMSBValue);
  this->GetRef(0).SetPayload(payload);
  this->GetRef(1).SetChild(this->GetDummyChild());

  // move the records to other positions (the originals are just discarded)
  this->GetRef(2).Store(this->GetRef(0).Load());
  this->GetRef(3).Store(this->GetRef(1).Load());
  EXPECT_EQ(this->GetRef(2).GetPayload(), payload);
  EXPECT_TRUE(this->GetRef(3).HasChild());
  EXPECT_EQ(this->GetRef(3).GetChild(), this->GetDummyChild());

  this->GetRef(2).Clear();
}

}  // namespace dbgroup::index::art::component::test
