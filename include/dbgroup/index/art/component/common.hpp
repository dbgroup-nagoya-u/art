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

#ifndef ART_DBGROUP_INDEX_ART_COMPONENT_COMMON_HPP_
#define ART_DBGROUP_INDEX_ART_COMPONENT_COMMON_HPP_

// C++ standard libraries
#include <cstddef>
#include <cstdint>
#include <stdexcept>

// our libraries
#include <dbgroup/constants.hpp>
#include <dbgroup/index/utility.hpp>

// local sources
#include "dbgroup/index/art/utility.hpp"

namespace dbgroup::index::art::component
{
/*############################################################################*
 * Internal types
 *############################################################################*/

/**
 * @brief The type of nodes.
 *
 */
enum NodeType : uint16_t {
  kNode4,
  kNode16,
  kNode48,
  kNode256,
};

/*############################################################################*
 * Internal constants
 *############################################################################*/

/// @brief The capacity of Node48 (the others use `k4`, `k16`, and `k256` in
/// dbgroup/constants.hpp).
constexpr size_t k48 = 48;

/// @brief The number of live records for shrinking Node16 into Node4.
/// @note The shrinking thresholds follow the reference implementation of the
/// original paper (i.e., 3, 12, and 37), which leaves margins below the
/// capacities of smaller nodes so that alternating insertions and deletions
/// around the capacities do not replace nodes repeatedly.
constexpr size_t kShrink16 = 3;

/// @brief The number of live records for shrinking Node48 into Node16.
constexpr size_t kShrink48 = 12;

/// @brief The number of live records for shrinking Node256 into Node48.
constexpr size_t kShrink256 = 37;

/// @brief The number of bits for representing node levels.
constexpr size_t kLevelBitNum = 14;

/// @brief The number of bits for representing the number of records in nodes.
constexpr size_t kRecCountBitNum = 9;

/// @brief The number of bits for representing the number of deleted records.
constexpr size_t kDelCountBitNum = 6;

/// @brief The maximum length of compressed prefixes embedded in node headers.
constexpr size_t kMaxPrefixLen = 7;

/*############################################################################*
 * Types for GC
 *############################################################################*/

/**
 * @brief A dummy class for releasing nodes.
 *
 * ARTs have four kinds of nodes with different sizes, so nodes are released
 * without reuse. This class only conveys the alignment of nodes to release
 * them correctly.
 */
struct alignas(kCacheLineSize) NodePage {
  /// @brief Use the void type to avoid calling a destructor.
  using T = void;

  /// @brief Do not reuse nodes after GC (release immediately).
  static constexpr bool kReusePages = false;

  /// @brief The size of reused pages to be filled with zeros (zero for no
  /// filling).
  static constexpr size_t kZeroFillSize = 0;
};

/**
 * @brief A dummy class for maintaining a fixed-length payload space.
 *
 * Variable-length payloads are released without reuse (i.e., they are passed
 * to `::dbgroup::memory::DefaultTarget`), and only fixed-length payloads that
 * cannot be inlined are reused via this class.
 *
 * @tparam Payload A target payload class.
 */
template <class Payload>
struct alignas(alignof(Payload)) Block {
  /// @brief Use the void type to avoid calling a destructor.
  using T = void;

  /// @brief Reuse blocks after GC.
  static constexpr bool kReusePages = true;

  /// @brief The size of reused pages to be filled with zeros (zero for no
  /// filling).
  static constexpr size_t kZeroFillSize = 0;

  /// @brief A dummy data buffer.
  std::byte buffer[sizeof(Payload)];
};

/*############################################################################*
 * Internal utility classes
 *############################################################################*/

/**
 * @brief A struct for representing embedded prefixes.
 *
 */
struct CompressedKey {
  /// @brief The length of this prefix.
  uint8_t length;

  /// @brief An actual prefix data.
  uint8_t key[kMaxPrefixLen];
};

/*############################################################################*
 * Internal utility functions
 *############################################################################*/

/**
 * @brief Throw `std::invalid_argument` with a given message.
 *
 * @param msg An error message.
 * @throws std::invalid_argument Always.
 * @note This function is not inlined so that callers keep only comparisons
 * and branches in their hot paths, which promotes inlining verifiers.
 */
[[noreturn]] [[gnu::cold]] [[gnu::noinline]] inline void
ThrowInvalidArgument(  //
    const char* msg)
{
  throw std::invalid_argument{msg};
}

/**
 * @tparam T A target key class.
 * @return The maximum size for storing a given key class.
 */
template <class T>
constexpr auto
MaxKeySize() noexcept  //
    -> size_t
{
  return IsVarLenData<T>() ? kMaxVarKeySize : sizeof(T);
}

/**
 * @tparam T A target payload class.
 * @return The maximum size for storing a given payload class.
 */
template <class T>
constexpr auto
MaxPaySize() noexcept  //
    -> size_t
{
  return IsVarLenData<T>() ? kMaxVarPaySize : sizeof(T);
}

/**
 * @param size A target size.
 * @param align An alignment.
 * @return The given size rounded up to a multiple of the alignment.
 */
constexpr auto
AlignUp(  //
    const size_t size,
    const size_t align) noexcept  //
    -> size_t
{
  return (size + align - 1) / align * align;
}

}  // namespace dbgroup::index::art::component

#endif  // ART_DBGROUP_INDEX_ART_COMPONENT_COMMON_HPP_
