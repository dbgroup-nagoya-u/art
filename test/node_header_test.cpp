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

// external libraries
#include <gtest/gtest.h>

// our libraries
#include <dbgroup/index/utility.hpp>

// local sources
#include "dbgroup/index/art/component/common.hpp"
#include "dbgroup/index/art/component/payload_container.hpp"

namespace dbgroup::index::art::component::test
{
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
  using Container = PayloadContainer<Payload>;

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

}  // namespace dbgroup::index::art::component::test
