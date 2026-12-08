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
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <memory>
#include <new>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// external libraries
#include <gtest/gtest.h>

// our libraries
#include <dbgroup/constants.hpp>
#include <dbgroup/memory/epoch_based_gc.hpp>
#include <dbgroup/thread/id_manager.hpp>

// local sources
#include "dbgroup/index/art/art.hpp"
#include "dbgroup/index/art/component/common.hpp"

/*############################################################################*
 * Allocation functions with failure injection
 *############################################################################*/

namespace
{
/// @brief The number of allocations since enabling failure injection.
std::atomic_size_t alloc_count{0};

/// @brief The allocation that throws std::bad_alloc (zero for disabling).
std::atomic_size_t fail_at{0};

/**
 * @brief Count an allocation and throw std::bad_alloc if required.
 *
 */
void
CountAllocation()
{
  const auto target = fail_at.load();
  if (target > 0 && alloc_count.fetch_add(1) + 1 == target) {
    throw std::bad_alloc{};
  }
}

/**
 * @param size The size of a memory block.
 * @param align The alignment of the block.
 * @return An allocated memory block.
 */
auto
Allocate(  //
    const size_t size,
    const size_t align)  //
    -> void*
{
  CountAllocation();
  const auto aligned_size = (size + align - 1) / align * align;
  auto* ptr = std::aligned_alloc(align, aligned_size > 0 ? aligned_size : align);
  if (!ptr) throw std::bad_alloc{};
  return ptr;
}

}  // namespace

auto
operator new(           //
    const size_t size)  //
    -> void*
{
  return Allocate(size, alignof(std::max_align_t));
}

auto
operator new(  //
    const size_t size,
    const std::align_val_t align)  //
    -> void*
{
  return Allocate(size, static_cast<size_t>(align));
}

void
operator delete(  //
    void* ptr) noexcept
{
  std::free(ptr);
}

void
operator delete(  //
    void* ptr,
    size_t /*size*/) noexcept
{
  std::free(ptr);
}

void
operator delete(  //
    void* ptr,
    std::align_val_t /*align*/) noexcept
{
  std::free(ptr);
}

void
operator delete(  //
    void* ptr,
    size_t /*size*/,
    std::align_val_t /*align*/) noexcept
{
  std::free(ptr);
}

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
 * Global constants
 *############################################################################*/

/// @brief The number of entries for each thread in bulkloading (small enough
/// for testing multi-threaded bulkloading with a few entries).
constexpr size_t kEntriesPerThread = 16;

/*############################################################################*
 * Test definitions
 *############################################################################*/

TEST(BulkloadFailureTest, FailedBulkloadKeepsIndexEmptyAndReleasesMemory)
{
  // keys with long prefixes, keys that are prefixes of other keys, and keys
  // under a node with many children (i.e., Node256)
  std::map<std::string, size_t> keys{};
  const std::string base(20, 'm');
  for (size_t i = 0; i < base.size(); ++i) {
    keys.emplace(base.substr(0, i + 1), keys.size());
    auto key = base;
    key[i] = 'n';
    keys.emplace(std::move(key), keys.size());
  }
  for (size_t i = 0; i < 256; ++i) {
    keys.emplace(std::string{'z', static_cast<char>(i), 'x'}, keys.size());
  }

  // use long payloads that are allocated separately
  using Payload = std::array<uint64_t, 2>;
  using Entry = std::tuple<char*, Payload, size_t>;
  std::vector<std::string> key_bufs{};
  std::vector<Entry> entries{};
  key_bufs.reserve(keys.size());
  entries.reserve(keys.size());
  for (const auto& [key, val] : keys) {
    auto&& buf = key_bufs.emplace_back(key);
    entries.emplace_back(buf.data(), Payload{val, val}, buf.size());
  }

  // a failed allocation while assigning a thread ID to a worker leaks the ID
  // (i.e., `IDManager` reserves it before allocating its heart beat), so
  // reserve enough thread IDs regardless of the number of cores
  ::dbgroup::thread::IDManager::SetMaxThreadNum(::dbgroup::kMaxThreadCapacity);

  // share a garbage collector so that its threads are not created for each
  // index (i.e., they do not allocate memory during failure injection)
  using GC = ::dbgroup::memory::EpochBasedGC<component::NodePage, component::Block<Payload>>;
  auto gc = std::make_shared<GC>();

  auto verify = [&](ArtFixLen<char*, Payload>& index) {
    for (const auto& [key, payload, key_len] : entries) {
      ASSERT_EQ(index.Read(key, key_len), payload);
    }
  };

  for (const size_t thread_num : {1UL, 4UL}) {
    for (size_t target = 1;; ++target) {
      ArtFixLen<char*, Payload> index{gc};
      const auto empty_usage = index.MemoryUsage();

      // inject a failure into the target allocation
      alloc_count = 0;
      fail_at = target;
      auto failed = false;
      try {
        index.Bulkload(entries, thread_num, 1.0, 1.0, kEntriesPerThread);
      } catch (const std::bad_alloc&) {
        failed = true;
      }
      fail_at = 0;

      if (!failed) {
        // all the allocations have succeeded
        verify(index);
        break;
      }

      // the index remains empty and usable
      ASSERT_EQ(index.MemoryUsage(), empty_usage) << "failed at: " << target;
      index.Bulkload(entries, thread_num, 1.0, 1.0, kEntriesPerThread);
      verify(index);
    }
  }
}

}  // namespace art::test
}  // namespace dbgroup::index
