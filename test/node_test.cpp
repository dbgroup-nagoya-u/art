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

// C++ standard libraries
#include <cstddef>
#include <cstdint>
#include <memory>
#include <tuple>
#include <type_traits>

// external libraries
#include <gtest/gtest.h>

// our libraries
#include <dbgroup/index/utility.hpp>

// local sources
#include "dbgroup/index/art/component/common.hpp"
#include "dbgroup/index/art/component/node.hpp"
#include "dbgroup/index/art/component/node_16.hpp"
#include "dbgroup/index/art/component/node_256.hpp"
#include "dbgroup/index/art/component/node_4.hpp"
#include "dbgroup/index/art/component/node_48.hpp"
#include "dbgroup/index/art/component/node_header.hpp"

namespace dbgroup::index::art::component::test
{
/*############################################################################*
 * Fixture definitions
 *############################################################################*/

class NodeFixture : public testing::Test
{
 protected:
  /*##########################################################################*
   * Type aliases
   *##########################################################################*/

  using Payload = uint64_t;
  using Node_t = NodeHeader<Payload>;
  using Node4_t = Node4<Payload>;
  using Node16_t = Node16<Payload>;
  using Node48_t = Node48<Payload>;
  using Node256_t = Node256<Payload>;
  using NodePtr_t = std::unique_ptr<Node_t, decltype(&Node_t::Delete)>;

  /*##########################################################################*
   * Setup/Teardown
   *##########################################################################*/

  void
  SetUp() override
  {
    auto* node_4 = new Node4_t{};
    node_ = NodePtr_t{node_4, &Node_t::Delete};
  }

  void
  TearDown() override
  {
    node_.reset(nullptr);
  }

  /*##########################################################################*
   * Utility functions
   *##########################################################################*/

  template <class BaseNode>
  auto
  GetNumberOfRecordInfo()  //
      -> std::tuple<NodeType, size_t, size_t>
  {
    NodeType type{};
    size_t base_rec_num{};
    size_t filled_rec_num{};

    if (std::is_same_v<BaseNode, Node4_t>) {
      type = kNode16;
      base_rec_num = 0;
      filled_rec_num = k4;
    } else if (std::is_same_v<BaseNode, Node16_t>) {
      type = kNode48;
      base_rec_num = k4;
      filled_rec_num = k16;
    } else if (std::is_same_v<BaseNode, Node48_t>) {
      type = kNode256;
      base_rec_num = k16;
      filled_rec_num = k48;
    } else {
      base_rec_num = k48;
      filled_rec_num = k256;
    }

    return {type, base_rec_num, filled_rec_num};
  }

  /*##########################################################################*
   * Verification functions
   *##########################################################################*/

  void
  VerifyConstructor()
  {
    EXPECT_TRUE(node_->HasCapacity());
    EXPECT_EQ(node_->GetNodeType(), kNode4);
    EXPECT_EQ(node_->GetRecordCount(), 0);
    EXPECT_EQ(node_->GetPrefixLength(), 0);
    EXPECT_FALSE(node_->GetPayload());
    auto* node_4 = static_cast<Node4_t*>(node_.get());
    for ([[maybe_unused]] auto&& i : *node_4) {
      ASSERT_TRUE(true);  // the node must be empty
    }
  }

  template <class BaseNode, class ExpandedNode>
  void
  VerifyExpandNode()
  {
    const auto [type, base_num, filled_num] = GetNumberOfRecordInfo<BaseNode>();
    auto* node = node_.get();
    auto* base_node = static_cast<BaseNode*>(node);

    // fill the node
    for (size_t i = 0; i < base_num; ++i) {
      base_node->UpdateChild(i, node);
    }
    for (size_t i = base_num; i < filled_num; ++i) {
      EXPECT_TRUE(node_->HasCapacity());
      EXPECT_EQ(node_->GetRecordCount(), i);
      base_node->InsertRecord(i, i);
    }

    // check the filled header
    EXPECT_FALSE(node_->HasCapacity());
    EXPECT_EQ(node_->GetRecordCount(), filled_num);

    // read the filled records
    for (size_t i = 0; i < filled_num; ++i) {
      auto* container = base_node->SearchContainer(i);
      ASSERT_NE(container, nullptr);
      if (i < base_num) {
        // check updated child pointers
        EXPECT_TRUE(container->HasChild());
        EXPECT_EQ(container->GetChild(), node);
      } else {
        // check inserted payloads
        EXPECT_TRUE(container->HasPayload());
        const auto& payload = container->GetPayload();
        EXPECT_EQ(payload, i);
      }
    }

    if constexpr (!std::is_same_v<BaseNode, Node256_t>) {
      // create an expanded node
      auto* expanded_node = new ExpandedNode{base_node};
      node_.reset(expanded_node);
      EXPECT_TRUE(node_->HasCapacity());
      EXPECT_EQ(node_->GetNodeType(), type);
      EXPECT_EQ(node_->GetRecordCount(), filled_num);
      EXPECT_EQ(node_->GetPrefixLength(), 0);
      EXPECT_FALSE(node_->GetPayload());
      auto count = 0UL;
      for (auto [key, container] : *expanded_node) {
        EXPECT_EQ(key, count);
        if (count < base_num) {
          EXPECT_TRUE(container.HasChild());      // NOLINT
          EXPECT_EQ(container.GetChild(), node);  // NOLINT
        } else {
          EXPECT_TRUE(container.HasPayload());           // NOLINT
          const auto& payload = container.GetPayload();  // NOLINT
          EXPECT_EQ(payload, count);
        }
        ++count;
      }
    }
  }

  static void
  VerifyCreateNodesWithCompressedKey()
  {
    const char str_key[] = "0123456789abcde";
    const auto* key = ConvertToBinaryData(str_key);
    const auto key_len = sizeof(str_key);
    const Payload payload = 123;

    // create two nodes with prefix keys
    auto* node = Node4_t::CreateNodes(key, key_len, 0, payload);

    // check the first node's header
    EXPECT_EQ(node->GetNodeType(), kNode4);
    EXPECT_EQ(node->GetRecordCount(), 1);
    EXPECT_EQ(node->GetPrefixLength(), 7);
    EXPECT_FALSE(node->GetPayload());

    // get the child (second) node
    auto* node_4 = static_cast<Node4_t*>(node);
    auto* container = node_4->SearchContainer(str_key[7]);
    EXPECT_TRUE(container->HasChild());

    // check the second node's header
    auto* child = container->GetChild();
    EXPECT_EQ(child->GetNodeType(), kNode4);
    EXPECT_EQ(child->GetRecordCount(), 1);
    EXPECT_EQ(child->GetPrefixLength(), 7);
    EXPECT_FALSE(child->GetPayload());

    // check the embedded payload
    node_4 = static_cast<Node4_t*>(child);
    container = node_4->SearchContainer(str_key[15]);
    EXPECT_TRUE(container->HasPayload());
    const auto& out_payload = container->GetPayload();
    EXPECT_EQ(out_payload, payload);

    Node_t::Delete(node);
    Node_t::Delete(child);
  }

  /*##########################################################################*
   * Internal member variables
   *##########################################################################*/

  NodePtr_t node_{nullptr, &Node_t::Delete};
};

/*############################################################################*
 * Test definitions
 *############################################################################*/

TEST_F(NodeFixture, ConstructNode4AndCheckItsHeader)
{  //
  VerifyConstructor();
}

TEST_F(NodeFixture, ConstructNode16FromNode4WithBasicReadWriteOperations)
{
  VerifyExpandNode<Node4_t, Node16_t>();
}

TEST_F(NodeFixture, ConstructNode48FromNode16WithBasicReadWriteOperations)
{
  VerifyExpandNode<Node4_t, Node16_t>();
  VerifyExpandNode<Node16_t, Node48_t>();
}

TEST_F(NodeFixture, ConstructNode256FromNode48WithBasicReadWriteOperations)
{
  VerifyExpandNode<Node4_t, Node16_t>();
  VerifyExpandNode<Node16_t, Node48_t>();
  VerifyExpandNode<Node48_t, Node256_t>();
}

TEST_F(NodeFixture, FillNode256WithBasicReadWriteOperations)
{
  VerifyExpandNode<Node4_t, Node16_t>();
  VerifyExpandNode<Node16_t, Node48_t>();
  VerifyExpandNode<Node48_t, Node256_t>();
  VerifyExpandNode<Node256_t, Node_t>();
}

TEST_F(NodeFixture, CreateNode4WithCompressedKey)
{  //
  VerifyCreateNodesWithCompressedKey();
}

}  // namespace dbgroup::index::art::component::test
