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

#include "art/art.hpp"

// organization libraries
#include "external/index-fixtures/index_fixture.hpp"

namespace dbgroup::index::test
{
/*######################################################################################
 * Dummy struct for preventing some tests
 *####################################################################################*/

struct ImplStat {
};

template <>
constexpr auto
HasScanOperation<ImplStat>()  //
    -> bool
{
  return false;
}

template <>
constexpr auto
HasWriteOperation<ImplStat>()  //
    -> bool
{
  return false;
}

template <>
constexpr auto
HasUpdateOperation<ImplStat>()  //
    -> bool
{
  return false;
}

template <>
constexpr auto
HasDeleteOperation<ImplStat>()  //
    -> bool
{
  return false;
}

template <>
constexpr auto
HasBulkloadOperation<ImplStat>()  //
    -> bool
{
  return false;
}

/*######################################################################################
 * Preparation for typed testing
 *####################################################################################*/

template <class K, class V, class C>
using Art = ::dbgroup::index::art::Art<K, V>;

using TestTargets = ::testing::Types<        //
    IndexInfo<Art, UInt8, UInt8, ImplStat>,  // fixed-length keys
    IndexInfo<Art, UInt4, UInt8, ImplStat>,  // small keys
    IndexInfo<Art, Int8, UInt8, ImplStat>,   // fixed-length keys (signed)
    IndexInfo<Art, Var, UInt8, ImplStat>     // variable-length keys
    >;
TYPED_TEST_SUITE(IndexFixture, TestTargets);

/*######################################################################################
 * Unit test definitions
 *####################################################################################*/

#include "external/index-fixtures/index_fixture_test_definitions.hpp"

}  // namespace dbgroup::index::test
