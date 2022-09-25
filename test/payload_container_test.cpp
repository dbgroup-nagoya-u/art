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

#include "art/component/payload_container.hpp"

// external libraries
#include "gtest/gtest.h"

namespace dbgroup::index::art::component::test
{
/*######################################################################################
 * Fixture definitions
 *####################################################################################*/

class PayloadContainerFixture : public testing::Test
{
 protected:
  /*####################################################################################
   * Type aliases
   *##################################################################################*/

  using Payload = uint64_t;
  using Container = PayloadContainer<Payload>;

  /*####################################################################################
   * Setup/Teardown
   *##################################################################################*/

  void
  SetUp() override
  {
  }

  void
  TearDown() override
  {
  }
};

/*######################################################################################
 * Test definitions
 *####################################################################################*/

TEST_F(PayloadContainerFixture, EmptyContainerHasNoValue)
{
  const Container empty_container{};

  EXPECT_TRUE(empty_container.IsEmpty());
  EXPECT_FALSE(empty_container.HasChild());
  EXPECT_FALSE(empty_container.HasPayload());
  EXPECT_FALSE(empty_container.GetPayload());
}

TEST_F(PayloadContainerFixture, ContainerWithNodePointerHasChild)
{
  auto *dummy_ptr = reinterpret_cast<void *>(this);
  const Container child_container{dummy_ptr};

  EXPECT_FALSE(child_container.IsEmpty());
  EXPECT_TRUE(child_container.HasChild());
  EXPECT_EQ(child_container.GetChild(), dummy_ptr);
  EXPECT_FALSE(child_container.HasPayload());
  EXPECT_FALSE(child_container.GetPayload());
}

TEST_F(PayloadContainerFixture, ContainerWithPayloadHasPayload)
{
  const Payload actual_payload{123};
  const Container payload_container{actual_payload};

  EXPECT_FALSE(payload_container.IsEmpty());
  EXPECT_FALSE(payload_container.HasChild());
  EXPECT_TRUE(payload_container.HasPayload());
  const auto &out_payload = payload_container.GetPayload();
  EXPECT_TRUE(out_payload);
  EXPECT_EQ(out_payload.value(), actual_payload);
}

TEST_F(PayloadContainerFixture, PayloadSettersUpdatePayloadValue)
{
  const Payload old_payload{123};
  const Payload new_payload{234};
  Container payload_container{};

  EXPECT_EQ(payload_container.SetPayloadIfEmpty(old_payload), kSuccess);
  auto &&out_payload = payload_container.GetPayload();  // NOLINT
  EXPECT_TRUE(out_payload);
  EXPECT_EQ(out_payload.value(), old_payload);

  EXPECT_EQ(payload_container.SetPayloadIfEmpty(new_payload), kKeyExist);
  out_payload = payload_container.GetPayload();  // NOLINT
  EXPECT_TRUE(out_payload);
  EXPECT_EQ(out_payload.value(), old_payload);

  payload_container.SetPayload(new_payload);
  out_payload = payload_container.GetPayload();  // NOLINT
  EXPECT_TRUE(out_payload);
  EXPECT_EQ(out_payload.value(), new_payload);
}

}  // namespace dbgroup::index::art::component::test
