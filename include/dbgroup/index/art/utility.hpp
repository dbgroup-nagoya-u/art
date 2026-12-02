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

#ifndef ART_DBGROUP_INDEX_ART_UTILITY_HPP_
#define ART_DBGROUP_INDEX_ART_UTILITY_HPP_

// C++ standard libraries
#include <cstddef>
#include <type_traits>

// our libraries
#include <dbgroup/constants.hpp>
#include <dbgroup/index/utility.hpp>

namespace dbgroup::index::art
{
/*############################################################################*
 * Tuning parameters for ARTs
 *############################################################################*/

/// @brief The maximum size of variable-length keys.
constexpr size_t kMaxVarKeySize = (ART_MAX_VARLEN_KEY_SIZE);

/// @brief The maximum size of variable-length payloads.
constexpr size_t kMaxVarPaySize = (ART_MAX_VARLEN_PAYLOAD_SIZE);

/// @brief The default time interval for garbage collection [ms].
constexpr size_t kDefaultGCTime = 100;

/// @brief The default number of worker threads for garbage collection.
constexpr size_t kDefaultGCThreadNum = 1;

/*############################################################################*
 * Types for GC
 *############################################################################*/

/**
 * @brief A dummy class for maintaining a fixed-length payload space.
 *
 * Nodes and variable-length payloads are released without reuse (i.e., they
 * are passed to `::dbgroup::memory::DefaultTarget`), and only fixed-length
 * payloads that cannot be inlined are reused via this class.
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
 * Global utilities
 *############################################################################*/

/**
 * @brief Check whether a given class can be inlined into a word.
 *
 * ARTs use the MSB of a word to distinguish payloads from child nodes, so
 * inlined payloads must not use the MSB. By default, this function accepts
 * pointers and classes shorter than a word. To inline other classes (e.g.,
 * `uint64_t`), specialize this function and ensure that no payload sets the
 * MSB (i.e., the most significant bit of the word loaded in little-endian).
 *
 * @tparam T A target class.
 * @retval true if a given class is inlinable into a word region.
 * @retval false otherwise.
 * @note Variable-length data are never inlined.
 */
template <class T>
constexpr auto
IsInlinable() noexcept  //
    -> bool
{
  return !IsVarLenData<T>()                                  //
         && (std::is_pointer_v<T> || sizeof(T) < kWordSize)  //
         && std::is_trivially_copyable_v<T>;
}

}  // namespace dbgroup::index::art

#endif  // ART_DBGROUP_INDEX_ART_UTILITY_HPP_
