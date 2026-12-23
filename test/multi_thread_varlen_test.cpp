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

// the corresponding header
#include "dbgroup/index/art/art.hpp"

// C++ standard libraries
#include <cstdint>

// external libraries
#include <gtest/gtest.h>

// our libraries
#include <dbgroup/index_fixtures/index_fixture_multi_thread.hpp>
#include <dbgroup/index_fixtures/utility.hpp>

namespace dbgroup::index::art
{
/*############################################################################*
 * Specialization for inlining payloads
 *############################################################################*/

/**
 * @brief Inline `UInt8` payloads since the fixtures never set their MSB.
 *
 * @retval true always.
 */
template <>
constexpr auto
IsInlinable<uint64_t>() noexcept  //
    -> bool
{
  return true;
}

}  // namespace dbgroup::index::art

namespace dbgroup::index::test
{
/*############################################################################*
 * Instantiation of type-parameterized tests
 *############################################################################*/

template <class K, class V, class C, class... Others>
using Index = ::dbgroup::index::art::Art<K, V>;

using TestTargets = ::testing::Types<  //
    IndexInfo<Index, Var, UInt8>,      // varlen keys
    IndexInfo<Index, UInt8, VarPay>,   // varlen payloads
    IndexInfo<Index, Var, VarPay>      // varlen keys/payloads
    >;
INSTANTIATE_TYPED_TEST_SUITE_P(ArtVarlen, IndexMultiThreadFixture, TestTargets);

}  // namespace dbgroup::index::test
