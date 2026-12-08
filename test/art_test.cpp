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
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

// external libraries
#include <gtest/gtest.h>

// our libraries
#include <dbgroup/constants.hpp>
#include <dbgroup/index/utility.hpp>
#include <dbgroup/lock/optimistic_lock.hpp>
#include <dbgroup/memory/epoch_based_gc.hpp>
#include <dbgroup/thread/id_manager.hpp>

// local sources
#include "dbgroup/index/art/component/common.hpp"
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

namespace art
{
namespace test
{
/**
 * @brief A word-size payload class that is declared not to use the MSB.
 *
 */
struct InlinedPayload {
  /// @brief An actual value (must be less than 2^63).
  uint64_t val{};

  auto operator==(const InlinedPayload&) const -> bool = default;
};

}  // namespace test

/**
 * @brief Inline word-size payloads that do not use the MSB in this test.
 *
 * @retval true always.
 */
template <>
constexpr auto
IsInlinable<test::InlinedPayload>() noexcept  //
    -> bool
{
  return true;
}

}  // namespace art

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

/// @brief The number of entries for each thread in bulkloading (small enough
/// for testing multi-threaded bulkloading with a few entries).
constexpr size_t kEntriesPerThread = 16;

/// @brief The number of writer threads for testing concurrency control.
constexpr size_t kWriterNum = 4;

/// @brief The number of reader threads for testing concurrency control.
constexpr size_t kReaderNum = 4;

/// @brief The number of keys for testing concurrency control.
constexpr size_t kConcurrentKeyNum = 20000;

#if defined(__SANITIZE_THREAD__)  // GCC
#define DBGROUP_ART_TEST_TSAN
#elif defined(__has_feature)  // Clang
#if __has_feature(thread_sanitizer)
#define DBGROUP_ART_TEST_TSAN
#endif
#endif

/// @brief The number of rounds in stress tests (reduced under ThreadSanitizer
/// because it slows down the tests by two orders of magnitude).
#ifdef DBGROUP_ART_TEST_TSAN
constexpr size_t kStressRoundNum = 2000;
#else
constexpr size_t kStressRoundNum = 20000;
#endif

/// @brief A payload whose most significant bit is set.
constexpr uint64_t kMSBValue = 1UL << 63UL;

/// @brief A payload whose bits are all set.
constexpr uint64_t kAllOnesValue = ~0UL;

/*############################################################################*
 * Global type aliases
 *############################################################################*/

/// @brief A garbage collector for nodes.
using NodeGC = ::dbgroup::memory::EpochBasedGC<component::NodePage>;

/// @brief A garbage collector for nodes and `uint64_t` payloads in blocks.
using BlockGC = ::dbgroup::memory::EpochBasedGC<component::NodePage, component::Block<uint64_t>>;

/// @brief An ART with `uint64_t` payloads and `uint32_t` deltas.
using FixDeltaArt = Art<uint64_t, uint64_t, BlockGC, ::dbgroup::lock::OptimisticLock, uint32_t>;

/// @brief A wrapper of `FixDeltaArt` for fixed-length keys and payloads.
using FixDeltaIndex =
    ArtFixLen<uint64_t, uint64_t, BlockGC, ::dbgroup::lock::OptimisticLock, uint32_t>;

/// @brief An ART with variable-length payloads and `uint32_t` deltas.
using VarDeltaIndex = Art<char*, std::byte*, NodeGC, ::dbgroup::lock::OptimisticLock, uint32_t>;

/*############################################################################*
 * Global utilities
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
 * @brief Add a payload to a current payload.
 *
 * @param old_pay A current payload.
 * @param delta A payload to be added.
 * @param out_pay A buffer for a merged payload.
 * @return The length of the merged payload.
 */
auto
AddMerger(  //
    const uint64_t* old_pay,
    size_t /*old_len*/,
    const uint64_t* delta,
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
 * @tparam T A class of deltas.
 * @param old_pay A current payload.
 * @param old_len The length of the current payload.
 * @param delta A delta to be appended.
 * @param delta_len The length of the delta.
 * @param out_pay A buffer for a merged payload.
 * @return The length of the merged payload.
 */
template <class T>
auto
AppendDeltaMerger(  //
    const std::byte* old_pay,
    const size_t old_len,
    const T* delta,
    const size_t delta_len,
    std::byte* out_pay)  //
    -> size_t
{
  std::memcpy(out_pay, old_pay, old_len);
  std::memcpy(out_pay + old_len, delta, delta_len);
  return old_len + delta_len;
}

/*############################################################################*
 * Global classes
 *############################################################################*/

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

/**
 * @brief A global test environment for reserving enough thread IDs.
 *
 * Concurrency tests run more threads (i.e., readers, writers, and garbage
 * collectors) than the default number of thread IDs (i.e., the number of
 * cores) on machines with a few cores.
 */
class ThreadIDEnvironment : public testing::Environment
{
 public:
  /*##########################################################################*
   * Setup/Teardown
   *##########################################################################*/

  void
  SetUp() override
  {
    ::dbgroup::thread::IDManager::SetMaxThreadNum(::dbgroup::kMaxThreadCapacity);
  }
};

/// @brief Register the global test environment (gtest takes its ownership).
[[maybe_unused]] const auto* const thread_id_env =
    testing::AddGlobalTestEnvironment(new ThreadIDEnvironment{});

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
  using VarScanKey = ScanKey<char*>;
  using FixScanKey = ScanKey<uint64_t>;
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
      std::string& key,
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
   * @brief Insert a given key with a payload created from a given value.
   *
   * @param index A target index.
   * @param key A variable-length key.
   * @param val A seed value of a payload.
   * @return The existing payload if the key exists.
   */
  static auto
  Insert(  //
      VarIndex& index,
      std::string key,
      const uint64_t val)  //
      -> std::optional<Payload>
  {
    return index.Insert(key.data(), MakePayload(val), key.size());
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
   * @brief Upsert a given key with a payload created from a given value.
   *
   * @param index A target index.
   * @param key A variable-length key.
   * @param val A seed value of a payload.
   * @return The previous payload if the key exists.
   */
  static auto
  Upsert(  //
      VarIndex& index,
      std::string key,
      const uint64_t val)  //
      -> std::optional<Payload>
  {
    return index.Upsert(key.data(), MakePayload(val), key.size());
  }

  /**
   * @brief Update a given key with a payload created from a given value.
   *
   * @param index A target index.
   * @param key A variable-length key.
   * @param val A seed value of a payload.
   * @return The previous payload if the key exists.
   */
  static auto
  Update(  //
      VarIndex& index,
      std::string key,
      const uint64_t val)  //
      -> std::optional<Payload>
  {
    return index.Update(key.data(), MakePayload(val), key.size());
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

  /**
   * @brief Insert the same keys from multiple threads while other threads read
   * them, and verify the results.
   *
   * @tparam InsertFunc A class of functions for inserting the i-th key.
   * @tparam ReadFunc A class of functions for reading the i-th key.
   * @param key_num The number of keys.
   * @param insert A function for inserting the i-th key with its payload.
   * @param read A function for reading the i-th key.
   */
  template <class InsertFunc, class ReadFunc>
  static void
  VerifyConcurrentInsertsAndReads(  //
      const size_t key_num,
      const InsertFunc& insert,
      const ReadFunc& read)
  {
    std::atomic_size_t inserted{0};
    std::atomic_size_t mismatched{0};
    std::atomic_bool done{false};

    auto writer = [&](const size_t seed) {
      std::vector<size_t> ids(key_num);
      std::iota(ids.begin(), ids.end(), 0);
      std::shuffle(ids.begin(), ids.end(), std::mt19937_64{seed});
      for (const auto id : ids) {
        if (const auto& old = insert(id); !old) {
          inserted.fetch_add(1, std::memory_order_relaxed);
        } else if (*old != MakePayload(id)) {
          mismatched.fetch_add(1, std::memory_order_relaxed);
        }
      }
    };
    auto reader = [&](const size_t seed) {
      std::mt19937_64 rand{seed};
      std::uniform_int_distribution<size_t> dist{0, key_num - 1};
      while (!done.load(std::memory_order_acquire)) {
        const auto id = dist(rand);
        if (const auto& val = read(id); val && *val != MakePayload(id)) {
          mismatched.fetch_add(1, std::memory_order_relaxed);
        }
      }
    };

    std::vector<std::thread> readers{};
    for (size_t i = 0; i < kReaderNum; ++i) {
      readers.emplace_back(reader, i);
    }
    std::vector<std::thread> writers{};
    for (size_t i = 0; i < kWriterNum; ++i) {
      writers.emplace_back(writer, kReaderNum + i);
    }
    for (auto& t : writers) {
      t.join();
    }
    done.store(true, std::memory_order_release);
    for (auto& t : readers) {
      t.join();
    }

    EXPECT_EQ(inserted.load(), key_num);  // each key is inserted only once
    EXPECT_EQ(mismatched.load(), 0);
    for (size_t id = 0; id < key_num; ++id) {
      EXPECT_EQ(read(id), MakePayload(id));
    }
  }

  /**
   * @brief Insert and delete the same keys from multiple threads while other
   * threads read them, and verify the results.
   *
   * Each writer inserts all the keys, deletes all of them, and then inserts
   * them again in random order. Since each key is inserted and deleted by
   * multiple threads, the number of successful insertions minus that of
   * successful deletions must equal the number of remaining keys.
   *
   * @tparam InsertFunc A class of functions for inserting the i-th key.
   * @tparam DeleteFunc A class of functions for deleting the i-th key.
   * @tparam ReadFunc A class of functions for reading the i-th key.
   * @param key_num The number of keys.
   * @param insert A function for inserting the i-th key with its payload.
   * @param del A function for deleting the i-th key.
   * @param read A function for reading the i-th key.
   */
  template <class InsertFunc, class DeleteFunc, class ReadFunc>
  static void
  VerifyConcurrentInsertsAndDeletes(  //
      const size_t key_num,
      const InsertFunc& insert,
      const DeleteFunc& del,
      const ReadFunc& read)
  {
    std::atomic_size_t inserted{0};
    std::atomic_size_t deleted{0};
    std::atomic_size_t mismatched{0};
    std::atomic_bool done{false};

    auto writer = [&](const size_t seed) {
      std::mt19937_64 rand{seed};
      std::vector<size_t> ids(key_num);
      std::iota(ids.begin(), ids.end(), 0);
      for (const auto is_insert : {true, false, true}) {
        std::shuffle(ids.begin(), ids.end(), rand);
        for (const auto id : ids) {
          if (is_insert) {
            if (const auto& old = insert(id); !old) {
              inserted.fetch_add(1, std::memory_order_relaxed);
            } else if (*old != MakePayload(id)) {
              mismatched.fetch_add(1, std::memory_order_relaxed);
            }
          } else if (const auto& old = del(id); old) {
            deleted.fetch_add(1, std::memory_order_relaxed);
            if (*old != MakePayload(id)) {
              mismatched.fetch_add(1, std::memory_order_relaxed);
            }
          }
        }
      }
    };
    auto reader = [&](const size_t seed) {
      std::mt19937_64 rand{seed};
      std::uniform_int_distribution<size_t> dist{0, key_num - 1};
      while (!done.load(std::memory_order_acquire)) {
        const auto id = dist(rand);
        if (const auto& val = read(id); val && *val != MakePayload(id)) {
          mismatched.fetch_add(1, std::memory_order_relaxed);
        }
      }
    };

    std::vector<std::thread> readers{};
    for (size_t i = 0; i < kReaderNum; ++i) {
      readers.emplace_back(reader, i);
    }
    std::vector<std::thread> writers{};
    for (size_t i = 0; i < kWriterNum; ++i) {
      writers.emplace_back(writer, kReaderNum + i);
    }
    for (auto& t : writers) {
      t.join();
    }
    done.store(true, std::memory_order_release);
    for (auto& t : readers) {
      t.join();
    }

    size_t remaining = 0;
    for (size_t id = 0; id < key_num; ++id) {
      if (const auto& val = read(id); val) {
        ++remaining;
        EXPECT_EQ(*val, MakePayload(id));
      }
    }
    EXPECT_EQ(mismatched.load(), 0);
    EXPECT_EQ(inserted.load() - deleted.load(), remaining);
    EXPECT_GT(remaining, 0);  // the last insertions must leave some keys
  }

  /**
   * @brief Update keys from multiple threads while other threads read them,
   * and verify the results.
   *
   * The first half of keys (i.e., `id < key_num`) are inserted beforehand, and
   * writers update them with one of two payloads (i.e., `MakePayload(id)` or
   * `MakePayload(id + 2 * key_num)`). To modify the structure concurrently, the
   * writers also insert and delete the other half of keys. Readers read only
   * the first half, and so they must always find one of the two payloads.
   *
   * @tparam InsertFunc A class of functions for inserting the i-th key.
   * @tparam UpdateFunc A class of functions for updating the i-th key.
   * @tparam DeleteFunc A class of functions for deleting the i-th key.
   * @tparam ReadFunc A class of functions for reading the i-th key.
   * @param key_num The number of keys to be updated.
   * @param insert A function for inserting the i-th key with its payload.
   * @param update A function for updating the i-th key with a given value.
   * @param del A function for deleting the i-th key.
   * @param read A function for reading the i-th key.
   */
  template <class InsertFunc, class UpdateFunc, class DeleteFunc, class ReadFunc>
  static void
  VerifyConcurrentUpdates(  //
      const size_t key_num,
      const InsertFunc& insert,
      const UpdateFunc& update,
      const DeleteFunc& del,
      const ReadFunc& read)
  {
    for (size_t id = 0; id < key_num; ++id) {
      ASSERT_FALSE(insert(id));
    }

    std::atomic_size_t mismatched{0};
    std::atomic_bool done{false};
    auto is_valid = [&](const size_t id, const std::optional<Payload>& val) {
      return val && (*val == MakePayload(id) || *val == MakePayload(id + 2 * key_num));
    };

    auto writer = [&](const size_t seed) {
      std::mt19937_64 rand{seed};
      std::vector<size_t> ids(key_num);
      std::iota(ids.begin(), ids.end(), 0);
      for (size_t round = 0; round < 3; ++round) {
        std::shuffle(ids.begin(), ids.end(), rand);
        for (const auto id : ids) {
          const auto val = ((seed + round) % 2 == 0) ? id : id + 2 * key_num;
          if (!is_valid(id, update(id, val))) {
            mismatched.fetch_add(1, std::memory_order_relaxed);
          }
          if (round % 2 == 0) {
            insert(id + key_num);
          } else {
            del(id + key_num);
          }
        }
      }
    };
    auto reader = [&](const size_t seed) {
      std::mt19937_64 rand{seed};
      std::uniform_int_distribution<size_t> dist{0, key_num - 1};
      while (!done.load(std::memory_order_acquire)) {
        const auto id = dist(rand);
        if (!is_valid(id, read(id))) {
          mismatched.fetch_add(1, std::memory_order_relaxed);
        }
      }
    };

    std::vector<std::thread> readers{};
    for (size_t i = 0; i < kReaderNum; ++i) {
      readers.emplace_back(reader, i);
    }
    std::vector<std::thread> writers{};
    for (size_t i = 0; i < kWriterNum; ++i) {
      writers.emplace_back(writer, kReaderNum + i);
    }
    for (auto& t : writers) {
      t.join();
    }
    done.store(true, std::memory_order_release);
    for (auto& t : readers) {
      t.join();
    }

    EXPECT_EQ(mismatched.load(), 0);
    for (size_t id = 0; id < key_num; ++id) {
      EXPECT_TRUE(is_valid(id, read(id)));
    }
  }

  /**
   * @brief Upsert and delete the same keys from multiple threads while other
   * threads read them, and verify the results.
   *
   * Each writer upserts all the keys with one of two payloads (i.e.,
   * `MakePayload(id)` or `MakePayload(id + key_num)`), deletes all of them, and
   * then upserts them again in random order. Since each writer finishes with
   * upserts, all the keys must remain, and the number of upserts inserting new
   * records minus that of successful deletions must equal the number of keys.
   *
   * @tparam UpsertFunc A class of functions for upserting the i-th key.
   * @tparam DeleteFunc A class of functions for deleting the i-th key.
   * @tparam ReadFunc A class of functions for reading the i-th key.
   * @param key_num The number of keys.
   * @param upsert A function for upserting the i-th key with a given value.
   * @param del A function for deleting the i-th key.
   * @param read A function for reading the i-th key.
   */
  template <class UpsertFunc, class DeleteFunc, class ReadFunc>
  static void
  VerifyConcurrentUpserts(  //
      const size_t key_num,
      const UpsertFunc& upsert,
      const DeleteFunc& del,
      const ReadFunc& read)
  {
    std::atomic_size_t inserted{0};
    std::atomic_size_t deleted{0};
    std::atomic_size_t mismatched{0};
    std::atomic_bool done{false};
    auto is_valid = [&](const size_t id, const std::optional<Payload>& val) {
      return val && (*val == MakePayload(id) || *val == MakePayload(id + key_num));
    };

    auto writer = [&](const size_t seed) {
      std::mt19937_64 rand{seed};
      std::vector<size_t> ids(key_num);
      std::iota(ids.begin(), ids.end(), 0);
      for (const auto is_upsert : {true, false, true}) {
        std::shuffle(ids.begin(), ids.end(), rand);
        for (const auto id : ids) {
          if (is_upsert) {
            const auto val = (seed % 2 == 0) ? id : id + key_num;
            if (const auto& old = upsert(id, val); !old) {
              inserted.fetch_add(1, std::memory_order_relaxed);
            } else if (!is_valid(id, old)) {
              mismatched.fetch_add(1, std::memory_order_relaxed);
            }
          } else if (const auto& old = del(id); old) {
            deleted.fetch_add(1, std::memory_order_relaxed);
            if (!is_valid(id, old)) {
              mismatched.fetch_add(1, std::memory_order_relaxed);
            }
          }
        }
      }
    };
    auto reader = [&](const size_t seed) {
      std::mt19937_64 rand{seed};
      std::uniform_int_distribution<size_t> dist{0, key_num - 1};
      while (!done.load(std::memory_order_acquire)) {
        const auto id = dist(rand);
        if (const auto& val = read(id); val && !is_valid(id, val)) {
          mismatched.fetch_add(1, std::memory_order_relaxed);
        }
      }
    };

    std::vector<std::thread> readers{};
    for (size_t i = 0; i < kReaderNum; ++i) {
      readers.emplace_back(reader, i);
    }
    std::vector<std::thread> writers{};
    for (size_t i = 0; i < kWriterNum; ++i) {
      writers.emplace_back(writer, kReaderNum + i);
    }
    for (auto& t : writers) {
      t.join();
    }
    done.store(true, std::memory_order_release);
    for (auto& t : readers) {
      t.join();
    }

    EXPECT_EQ(mismatched.load(), 0);
    EXPECT_EQ(inserted.load() - deleted.load(), key_num);
    for (size_t id = 0; id < key_num; ++id) {
      EXPECT_TRUE(is_valid(id, read(id)));
    }
  }

  /**
   * @brief Scan keys from multiple threads while other threads modify them,
   * and verify the results.
   *
   * The first half of keys (i.e., `id < key_num`) are inserted beforehand and
   * never deleted, and writers update them with one of two payloads (i.e.,
   * `MakePayload(id)` or `MakePayload(id + 2 * key_num)`). The writers also
   * insert and delete the other half of keys (with `MakePayload(id)`) to
   * modify the structure. Since nodes are scanned with their snapshots, each
   * scan must return all the keys in the first half within its range in
   * order, and all the returned payloads must be valid.
   *
   * @tparam InsertFunc A class of functions for inserting the i-th key.
   * @tparam UpdateFunc A class of functions for updating the i-th key.
   * @tparam DeleteFunc A class of functions for deleting the i-th key.
   * @tparam ScanFunc A class of functions for scanning keys.
   * @param key_num The number of keys that are never deleted.
   * @param ranks The rank of each key in the key order.
   * @param insert A function for inserting the i-th key with its payload.
   * @param update A function for updating the i-th key with a given value.
   * @param del A function for deleting the i-th key.
   * @param scan A function for scanning keys between the i-th and j-th keys
   * (inclusive and unbounded if not given) in a given order, which returns
   * the IDs of keys with their payloads.
   */
  template <class InsertFunc, class UpdateFunc, class DeleteFunc, class ScanFunc>
  static void
  VerifyConcurrentScans(  //
      const size_t key_num,
      const std::vector<size_t>& ranks,
      const InsertFunc& insert,
      const UpdateFunc& update,
      const DeleteFunc& del,
      const ScanFunc& scan)
  {
    for (size_t id = 0; id < key_num; ++id) {
      ASSERT_FALSE(insert(id));
    }

    std::atomic_size_t scanned{0};
    std::atomic_size_t mismatched{0};
    std::atomic_bool done{false};
    auto is_valid = [&](const size_t id, const Payload& val) {
      return val == MakePayload(id) || (id < key_num && val == MakePayload(id + 2 * key_num));
    };

    auto writer = [&](const size_t seed) {
      std::mt19937_64 rand{seed};
      std::vector<size_t> ids(key_num);
      std::iota(ids.begin(), ids.end(), 0);
      for (size_t round = 0; round < 3; ++round) {
        std::shuffle(ids.begin(), ids.end(), rand);
        for (const auto id : ids) {
          update(id, ((seed + round) % 2 == 0) ? id : id + 2 * key_num);
          if (round % 2 == 0) {
            insert(id + key_num);
          } else {
            del(id + key_num);
          }
        }
      }
    };
    auto scanner = [&](const size_t seed) {
      std::mt19937_64 rand{seed};
      std::uniform_int_distribution<size_t> dist{0, key_num - 1};
      for (size_t i = 0; i == 0 || !done.load(std::memory_order_acquire); ++i) {
        // alternate full scans and range scans in both directions
        const auto forward = i % 2 == 0;
        std::optional<size_t> begin{};
        std::optional<size_t> end{};
        size_t lo_rank = 0;
        size_t hi_rank = ranks.size();
        if (i % 4 >= 2) {
          auto lo = dist(rand);
          auto hi = dist(rand);
          if (ranks[lo] > ranks[hi]) {
            std::swap(lo, hi);
          }
          begin = lo;
          end = hi;
          lo_rank = ranks[lo];
          hi_rank = ranks[hi];
        }

        size_t expected = 0;
        for (size_t id = 0; id < key_num; ++id) {
          expected += (ranks[id] >= lo_rank && ranks[id] <= hi_rank) ? 1 : 0;
        }
        size_t found = 0;
        std::optional<size_t> prev{};
        for (const auto& [id, val] : scan(forward, begin, end)) {
          const auto in_order = !prev
                                || (forward ? ranks[*prev] < ranks[id]  //
                                            : ranks[*prev] > ranks[id]);
          const auto in_range = ranks[id] >= lo_rank && ranks[id] <= hi_rank;
          if (!in_order || !in_range || !is_valid(id, val)) {
            mismatched.fetch_add(1, std::memory_order_relaxed);
          }
          found += (id < key_num) ? 1 : 0;
          prev = id;
        }
        if (found != expected) {
          mismatched.fetch_add(1, std::memory_order_relaxed);
        }
        scanned.fetch_add(1, std::memory_order_relaxed);
      }
    };

    std::vector<std::thread> scanners{};
    for (size_t i = 0; i < kReaderNum; ++i) {
      scanners.emplace_back(scanner, i);
    }
    std::vector<std::thread> writers{};
    for (size_t i = 0; i < kWriterNum; ++i) {
      writers.emplace_back(writer, kReaderNum + i);
    }
    for (auto& t : writers) {
      t.join();
    }
    done.store(true, std::memory_order_release);
    for (auto& t : scanners) {
      t.join();
    }

    EXPECT_EQ(mismatched.load(), 0);
    EXPECT_GT(scanned.load(), 0);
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

TYPED_TEST(ArtFixture, PrefixKeysCanBeInsertedInAnyOrder)
{
  for (const auto short_first : {true, false}) {
    typename TestFixture::VarIndex index{};
    auto short_key = TestFixture::MakeKey(10);
    auto long_key = TestFixture::MakeKey(11);

    if (short_first) {
      EXPECT_FALSE(TestFixture::Insert(index, short_key, 1));
      EXPECT_FALSE(TestFixture::Insert(index, long_key, 2));
    } else {
      EXPECT_FALSE(TestFixture::Insert(index, long_key, 2));
      EXPECT_FALSE(TestFixture::Insert(index, short_key, 1));
    }

    EXPECT_EQ(TestFixture::Read(index, short_key), TestFixture::MakePayload(1));
    EXPECT_EQ(TestFixture::Read(index, long_key), TestFixture::MakePayload(2));
  }
}

TYPED_TEST(ArtFixture, InsertHandlesPrefixKeys)
{
  typename TestFixture::VarIndex index{};
  auto short_key = TestFixture::MakeKey(10);
  auto long_key = TestFixture::MakeKey(20);
  EXPECT_FALSE(TestFixture::Insert(index, long_key, 0));

  // a shorter key is embedded in the header of a node
  EXPECT_FALSE(TestFixture::Read(index, short_key));
  EXPECT_FALSE(TestFixture::Insert(index, short_key, 1));
  EXPECT_EQ(TestFixture::Insert(index, short_key, 2), TestFixture::MakePayload(1));

  // the existing records are not modified
  EXPECT_EQ(TestFixture::Read(index, short_key), TestFixture::MakePayload(1));
  EXPECT_EQ(TestFixture::Read(index, long_key), TestFixture::MakePayload(0));
  EXPECT_EQ(TestFixture::Insert(index, long_key, 3), TestFixture::MakePayload(0));
}

TYPED_TEST(ArtFixture, DeleteLongerKeyKeepsShorterKey)
{
  typename TestFixture::VarIndex index{};
  auto short_key = TestFixture::MakeKey(16);
  auto long_key = TestFixture::MakeKey(17);
  EXPECT_FALSE(TestFixture::Insert(index, short_key, 1));
  EXPECT_FALSE(TestFixture::Insert(index, long_key, 2));

  EXPECT_EQ(TestFixture::Delete(index, long_key), TestFixture::MakePayload(2));
  EXPECT_FALSE(TestFixture::Delete(index, long_key));
  EXPECT_EQ(TestFixture::Read(index, short_key), TestFixture::MakePayload(1));
  EXPECT_FALSE(TestFixture::Read(index, long_key));

  // the longer key can be inserted again
  EXPECT_FALSE(TestFixture::Insert(index, long_key, 3));
  EXPECT_EQ(TestFixture::Read(index, short_key), TestFixture::MakePayload(1));
  EXPECT_EQ(TestFixture::Read(index, long_key), TestFixture::MakePayload(3));
}

TYPED_TEST(ArtFixture, DeleteShorterKeyKeepsLongerKey)
{
  typename TestFixture::VarIndex index{};
  auto short_key = TestFixture::MakeKey(16);
  auto long_key = TestFixture::MakeKey(17);
  EXPECT_FALSE(TestFixture::Insert(index, short_key, 1));
  EXPECT_FALSE(TestFixture::Insert(index, long_key, 2));

  EXPECT_EQ(TestFixture::Delete(index, short_key), TestFixture::MakePayload(1));
  EXPECT_FALSE(TestFixture::Delete(index, short_key));
  EXPECT_FALSE(TestFixture::Read(index, short_key));
  EXPECT_EQ(TestFixture::Read(index, long_key), TestFixture::MakePayload(2));

  // the shorter key can be inserted again
  EXPECT_FALSE(TestFixture::Insert(index, short_key, 3));
  EXPECT_EQ(TestFixture::Read(index, short_key), TestFixture::MakePayload(3));
  EXPECT_EQ(TestFixture::Read(index, long_key), TestFixture::MakePayload(2));
}

TYPED_TEST(ArtFixture, DeletingPrefixKeysRemovesEmptyNodesAndKeepsOthers)
{
  typename TestFixture::VarIndex index{};
  typename TestFixture::VarIndex expected{};
  auto short_key = TestFixture::MakeKey(16);
  auto long_key = TestFixture::MakeKey(17);
  auto other_key = TestFixture::MakeKey(2, 'z');
  EXPECT_FALSE(TestFixture::Insert(index, other_key, 0));
  EXPECT_FALSE(TestFixture::Insert(expected, other_key, 0));

  for (const auto long_first : {true, false}) {
    EXPECT_FALSE(TestFixture::Insert(index, short_key, 1));
    EXPECT_FALSE(TestFixture::Insert(index, long_key, 2));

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
    EXPECT_EQ(TestFixture::Read(index, other_key), TestFixture::MakePayload(0));
    const auto& records = TestFixture::ScanAll(index);
    ASSERT_EQ(records.size(), 1);
    EXPECT_EQ(records.front().first, other_key);

    // the empty nodes have been removed (the root keeps a deleted record)
    EXPECT_EQ(index.MemoryUsage().second, expected.MemoryUsage().second);
  }
}

TYPED_TEST(ArtFixture, InsertAfterDeletingAllPrefixKeysSucceeds)
{
  constexpr size_t kMaxLen = 20;
  typename TestFixture::VarIndex index{};
  const auto empty_usage = index.MemoryUsage();
  for (size_t len = 1; len <= kMaxLen; ++len) {
    EXPECT_FALSE(TestFixture::Insert(index, TestFixture::MakeKey(len), len));
  }

  // delete the keys with even lengths first, and then odd ones
  for (const size_t first : {2, 1}) {
    for (size_t len = first; len <= kMaxLen; len += 2) {
      EXPECT_EQ(TestFixture::Delete(index, TestFixture::MakeKey(len)),
                TestFixture::MakePayload(len));
    }
  }
  for (size_t len = 1; len <= kMaxLen; ++len) {
    EXPECT_FALSE(TestFixture::Read(index, TestFixture::MakeKey(len)));
  }
  EXPECT_TRUE(TestFixture::ScanAll(index).empty());
  EXPECT_TRUE(TestFixture::ScanAllBackward(index).empty());
  EXPECT_EQ(index.MemoryUsage().second, empty_usage.second);  // only the root remains

  auto key = TestFixture::MakeKey(kMaxLen);
  EXPECT_FALSE(TestFixture::Insert(index, key, 0));
  EXPECT_EQ(TestFixture::Read(index, key), TestFixture::MakePayload(0));
}

TYPED_TEST(ArtFixture, InsertUpdateDeleteHandlePrefixKeys)
{
  typename TestFixture::VarIndex index{};
  auto short_key = TestFixture::MakeKey(10);
  auto long_key = TestFixture::MakeKey(20);
  EXPECT_FALSE(TestFixture::Insert(index, long_key, 0));

  // a shorter key is not inserted yet
  EXPECT_FALSE(TestFixture::Update(index, short_key, 2));
  EXPECT_FALSE(TestFixture::Insert(index, short_key, 1));

  // update and delete the shorter key in the header of a node
  EXPECT_EQ(TestFixture::Update(index, short_key, 2), TestFixture::MakePayload(1));
  EXPECT_EQ(TestFixture::Read(index, short_key), TestFixture::MakePayload(2));
  EXPECT_EQ(TestFixture::Delete(index, short_key), TestFixture::MakePayload(2));
  EXPECT_FALSE(TestFixture::Update(index, short_key, 3));

  // the longer key is not modified
  EXPECT_EQ(TestFixture::Read(index, long_key), TestFixture::MakePayload(0));
  EXPECT_EQ(TestFixture::Update(index, long_key, 3), TestFixture::MakePayload(0));
  EXPECT_EQ(TestFixture::Read(index, long_key), TestFixture::MakePayload(3));
}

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

    // existing records (including one in a header) are overwritten
    TestFixture::Write(index, short_key, 3);
    TestFixture::Write(index, long_key, 4);
    EXPECT_EQ(TestFixture::Read(index, short_key), TestFixture::MakePayload(3));
    EXPECT_EQ(TestFixture::Read(index, long_key), TestFixture::MakePayload(4));
  }
}

TYPED_TEST(ArtFixture, UpsertReturnsWhetherKeysExist)
{
  typename TestFixture::VarIndex index{};
  auto short_key = TestFixture::MakeKey(10);
  auto long_key = TestFixture::MakeKey(20);

  // new records (including one in a header) are inserted
  EXPECT_FALSE(TestFixture::Upsert(index, long_key, 1));
  EXPECT_FALSE(TestFixture::Upsert(index, short_key, 2));

  // existing records are updated, and their previous payloads are returned
  EXPECT_EQ(TestFixture::Upsert(index, long_key, 3), TestFixture::MakePayload(1));
  EXPECT_EQ(TestFixture::Upsert(index, short_key, 4), TestFixture::MakePayload(2));
  EXPECT_EQ(TestFixture::Read(index, long_key), TestFixture::MakePayload(3));
  EXPECT_EQ(TestFixture::Read(index, short_key), TestFixture::MakePayload(4));

  // deleted records are reused
  EXPECT_TRUE(TestFixture::Delete(index, long_key));
  EXPECT_TRUE(TestFixture::Delete(index, short_key));
  EXPECT_FALSE(TestFixture::Upsert(index, long_key, 5));
  EXPECT_FALSE(TestFixture::Upsert(index, short_key, 6));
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

TYPED_TEST(ArtFixture, DuplicateKeysAreRejectedInEachNodeType)
{
  for (const auto cap : kNodeCapacities) {
    typename TestFixture::FixIndex index{};
    for (uint64_t key = 0; key < cap; ++key) {
      EXPECT_FALSE(index.Insert(key, TestFixture::MakePayload(key))) << "cap: " << cap;
    }

    for (uint64_t key = 0; key < cap; ++key) {
      EXPECT_EQ(index.Insert(key, TestFixture::MakePayload(key + 1)), TestFixture::MakePayload(key))
          << "cap: " << cap;
      EXPECT_EQ(index.Read(key), TestFixture::MakePayload(key)) << "cap: " << cap;
    }
    EXPECT_FALSE(index.Read(cap)) << "cap: " << cap;
  }
}

TYPED_TEST(ArtFixture, InsertedKeysCanBeReadAfterExpandingNodes)
{
  typename TestFixture::FixIndex index{};
  for (uint64_t key = 0; key < kRecNum; ++key) {
    EXPECT_FALSE(index.Insert(key, TestFixture::MakePayload(key)));
  }
  for (uint64_t key = 0; key < kRecNum; ++key) {
    EXPECT_EQ(index.Read(key), TestFixture::MakePayload(key));
  }
  EXPECT_FALSE(index.Read(kRecNum));
}

TYPED_TEST(ArtFixture, DeletedKeysCanBeInsertedAgainInEachNodeType)
{
  for (const auto cap : kNodeCapacities) {
    typename TestFixture::FixIndex index{};
    for (uint64_t key = 0; key < cap; ++key) {
      EXPECT_FALSE(index.Insert(key, TestFixture::MakePayload(key))) << "cap: " << cap;
    }

    for (uint64_t key = 0; key < cap; ++key) {
      EXPECT_EQ(index.Delete(key), TestFixture::MakePayload(key)) << "cap: " << cap;
      EXPECT_FALSE(index.Delete(key)) << "cap: " << cap;
      EXPECT_FALSE(index.Read(key)) << "cap: " << cap;
      EXPECT_FALSE(index.Insert(key, TestFixture::MakePayload(key + 1))) << "cap: " << cap;
    }

    for (uint64_t key = 0; key < cap; ++key) {
      EXPECT_EQ(index.Read(key), TestFixture::MakePayload(key + 1)) << "cap: " << cap;
    }
  }
}

TYPED_TEST(ArtFixture, ExistingKeysCanBeUpdatedInEachNodeType)
{
  for (const auto cap : kNodeCapacities) {
    typename TestFixture::FixIndex index{};
    for (uint64_t key = 0; key < cap; ++key) {
      EXPECT_FALSE(index.Insert(key, TestFixture::MakePayload(key))) << "cap: " << cap;
    }

    for (uint64_t key = 0; key < cap; ++key) {
      EXPECT_EQ(index.Update(key, TestFixture::MakePayload(key + 1)), TestFixture::MakePayload(key))
          << "cap: " << cap;
    }
    EXPECT_FALSE(index.Update(cap, TestFixture::MakePayload(cap))) << "cap: " << cap;
    EXPECT_FALSE(index.Read(cap)) << "cap: " << cap;

    // deleted keys cannot be updated
    for (uint64_t key = 0; key < cap; ++key) {
      EXPECT_EQ(index.Read(key), TestFixture::MakePayload(key + 1)) << "cap: " << cap;
      EXPECT_TRUE(index.Delete(key)) << "cap: " << cap;
      EXPECT_FALSE(index.Update(key, TestFixture::MakePayload(key))) << "cap: " << cap;
    }
  }
}

TYPED_TEST(ArtFixture, ExistingKeysCanBeUpsertedInEachNodeType)
{
  for (const auto cap : kNodeCapacities) {
    typename TestFixture::FixIndex index{};
    for (uint64_t key = 0; key < cap; ++key) {
      index.Write(key, TestFixture::MakePayload(key));
    }

    for (uint64_t key = 0; key < cap; ++key) {
      EXPECT_EQ(index.Upsert(key, TestFixture::MakePayload(key + 1)), TestFixture::MakePayload(key))
          << "cap: " << cap;
      EXPECT_EQ(index.Read(key), TestFixture::MakePayload(key + 1)) << "cap: " << cap;
    }

    // a new key expands the node
    EXPECT_FALSE(index.Upsert(cap, TestFixture::MakePayload(cap))) << "cap: " << cap;
    for (uint64_t key = 0; key <= cap; ++key) {
      EXPECT_TRUE(index.Read(key)) << "cap: " << cap;
    }
  }
}

TYPED_TEST(ArtFixture, InsertAfterDeletingAllRecordsSucceeds)
{
  typename TestFixture::FixIndex index{};
  const auto empty_usage = index.MemoryUsage();
  for (uint64_t key = 0; key < kRecNum; ++key) {
    EXPECT_FALSE(index.Insert(key, TestFixture::MakePayload(key)));
  }

  // delete all the records to shrink nodes
  for (uint64_t key = 0; key < kRecNum; ++key) {
    EXPECT_EQ(index.Delete(key), TestFixture::MakePayload(key));
    EXPECT_FALSE(index.Read(key));
    if (key + 1 < kRecNum) {
      EXPECT_EQ(index.Read(kRecNum - 1), TestFixture::MakePayload(kRecNum - 1));
    }
  }
  EXPECT_EQ(index.MemoryUsage(), empty_usage);  // only the empty root remains
  EXPECT_TRUE(TestFixture::ScanAll(index).empty());

  // insert the records again
  for (uint64_t key = 0; key < kRecNum; ++key) {
    EXPECT_FALSE(index.Insert(key, TestFixture::MakePayload(key)));
  }
  for (uint64_t key = 0; key < kRecNum; ++key) {
    EXPECT_EQ(index.Read(key), TestFixture::MakePayload(key));
  }
}

TYPED_TEST(ArtFixture, DeletedKeysCanBeInsertedAgainInAnyOrderInEachNodeType)
{
  for (const auto cap : kNodeCapacities) {
    typename TestFixture::FixIndex index{};
    typename TestFixture::FixIndex expected{};
    for (uint64_t key = 0; key < cap; ++key) {
      EXPECT_FALSE(index.Insert(key, TestFixture::MakePayload(key))) << "cap: " << cap;
      EXPECT_FALSE(expected.Insert(key, TestFixture::MakePayload(key))) << "cap: " << cap;
    }

    // insert the deleted keys in reverse order, so the empty slots receive
    // other keys than their deleted ones
    for (uint64_t key = 0; key < cap; key += 2) {
      EXPECT_TRUE(index.Delete(key)) << "cap: " << cap;
    }
    for (uint64_t key = (cap - 1) & ~1UL;; key -= 2) {
      EXPECT_FALSE(index.Read(key)) << "cap: " << cap;
      EXPECT_FALSE(index.Insert(key, TestFixture::MakePayload(key))) << "cap: " << cap;
      if (key == 0) break;
    }

    // the node is not expanded, and the records are scanned in order
    EXPECT_EQ(index.MemoryUsage(), expected.MemoryUsage()) << "cap: " << cap;
    for (uint64_t key = 0; key < cap; ++key) {
      EXPECT_EQ(index.Read(key), TestFixture::MakePayload(key)) << "cap: " << cap;
    }
    EXPECT_EQ(TestFixture::ScanAll(index), TestFixture::ScanAll(expected)) << "cap: " << cap;
    EXPECT_EQ(TestFixture::ScanAllBackward(index), TestFixture::ScanAllBackward(expected))
        << "cap: " << cap;
  }
}

TYPED_TEST(ArtFixture, NodesWithoutUnusedSlotsAreCompactedForNewKeysInEachNodeType)
{
  // Node256 does not leave deleted records
  for (const size_t cap : {k4, k16, component::k48}) {
    typename TestFixture::FixIndex index{};
    typename TestFixture::FixIndex expected{};
    for (uint64_t key = 0; key < cap; ++key) {
      EXPECT_FALSE(index.Insert(key, TestFixture::MakePayload(key))) << "cap: " << cap;
      EXPECT_FALSE(expected.Insert(key + 1, TestFixture::MakePayload(key + 1))) << "cap: " << cap;
    }

    // the slot of a deleted record is not reused for another key, so a new key
    // compacts the node (i.e., copies its live records) instead of expanding it
    EXPECT_EQ(index.Delete(0), TestFixture::MakePayload(0)) << "cap: " << cap;
    EXPECT_FALSE(index.Insert(cap, TestFixture::MakePayload(cap))) << "cap: " << cap;
    EXPECT_EQ(index.MemoryUsage(), expected.MemoryUsage()) << "cap: " << cap;
    EXPECT_FALSE(index.Read(0)) << "cap: " << cap;
    for (uint64_t key = 1; key <= cap; ++key) {
      EXPECT_EQ(index.Read(key), TestFixture::MakePayload(key)) << "cap: " << cap;
    }
    const auto& records = TestFixture::ScanAll(index);
    ASSERT_EQ(records.size(), cap) << "cap: " << cap;
    for (uint64_t i = 0; i < cap; ++i) {
      EXPECT_EQ(records[i].first, i + 1) << "cap: " << cap;  // in order
      EXPECT_EQ(records[i].second, TestFixture::MakePayload(i + 1)) << "cap: " << cap;
    }

    // the deleted key can be inserted again by expanding the node
    EXPECT_FALSE(index.Insert(0, TestFixture::MakePayload(0))) << "cap: " << cap;
    for (uint64_t key = 0; key <= cap; ++key) {
      EXPECT_EQ(index.Read(key), TestFixture::MakePayload(key)) << "cap: " << cap;
    }
    EXPECT_EQ(TestFixture::ScanAll(index).size(), cap + 1) << "cap: " << cap;
  }
}

TYPED_TEST(ArtFixture, NodesShrinkOnlyAtThresholdsInEachNodeType)
{
  // each pair is the capacity of a smaller node and the shrinking threshold
  // of the larger one
  constexpr std::array<std::pair<size_t, size_t>, 3> kThresholds{
      std::pair{k4, component::kShrink16},
      std::pair{k16, component::kShrink48},
      std::pair{component::k48, component::kShrink256},
  };
  auto make_index = [](const size_t rec_num) {
    auto index = std::make_unique<typename TestFixture::FixIndex>();
    for (uint64_t key = 0; key < rec_num; ++key) {
      index->Write(key, TestFixture::MakePayload(key));
    }
    return index;
  };

  for (const auto& [cap, threshold] : kThresholds) {
    // expand a node to the larger one
    auto index = make_index(cap + 1);

    // the larger node remains until the number of records reaches a threshold
    for (auto rec_num = cap; rec_num > threshold; --rec_num) {
      const auto usage = index->MemoryUsage();
      EXPECT_TRUE(index->Delete(rec_num)) << "cap: " << cap;
      const auto& smaller = make_index(rec_num);
      EXPECT_GT(index->MemoryUsage().second, smaller->MemoryUsage().second) << "cap: " << cap;

      // alternating insertions and deletions do not replace the node
      EXPECT_FALSE(index->Insert(rec_num, TestFixture::MakePayload(rec_num))) << "cap: " << cap;
      EXPECT_EQ(index->MemoryUsage(), usage) << "cap: " << cap;
      EXPECT_TRUE(index->Delete(rec_num)) << "cap: " << cap;
    }

    // the node shrinks at the threshold
    EXPECT_TRUE(index->Delete(threshold)) << "cap: " << cap;
    EXPECT_EQ(index->MemoryUsage(), make_index(threshold)->MemoryUsage()) << "cap: " << cap;
    for (uint64_t key = 0; key < threshold; ++key) {
      EXPECT_EQ(index->Read(key), TestFixture::MakePayload(key)) << "cap: " << cap;
    }
    EXPECT_FALSE(index->Read(threshold)) << "cap: " << cap;
  }
}

TYPED_TEST(ArtFixture, DeletionsMergeNodeWithOnlyChild)
{
  // "a1xyb" and "a1xyc" are under the child of "1", so deleting the other key
  // leaves the node of "1"/"2" with only one child, which is merged into a
  // node with the prefix "1xy" as if only the two keys were inserted
  const std::vector<std::string> remaining{"a1xyb", "a1xyc"};
  typename TestFixture::VarIndex expected{};
  for (const auto& key : remaining) {
    EXPECT_FALSE(TestFixture::Insert(expected, key, 0));
  }

  // the other key is in a child node (i.e., removing an empty child) or in
  // the node itself (i.e., deleting a payload record)
  for (const auto& other : {std::string{"a2xyz"}, std::string{"a2"}}) {
    typename TestFixture::VarIndex index{};
    for (const auto& key : remaining) {
      EXPECT_FALSE(TestFixture::Insert(index, key, 0));
    }
    EXPECT_FALSE(TestFixture::Insert(index, other, 1));
    EXPECT_GT(index.MemoryUsage().second, expected.MemoryUsage().second) << other;

    EXPECT_EQ(TestFixture::Delete(index, other), TestFixture::MakePayload(1)) << other;
    EXPECT_EQ(index.MemoryUsage().second, expected.MemoryUsage().second) << other;
    for (const auto& key : remaining) {
      EXPECT_EQ(TestFixture::Read(index, key), TestFixture::MakePayload(0)) << other;
    }
    EXPECT_FALSE(TestFixture::Read(index, other)) << other;
    EXPECT_EQ(TestFixture::ScanAll(index).size(), remaining.size()) << other;

    // the merged node can be split again
    EXPECT_FALSE(TestFixture::Insert(index, other, 1)) << other;
    EXPECT_EQ(TestFixture::Read(index, other), TestFixture::MakePayload(1)) << other;
    EXPECT_EQ(TestFixture::ScanAll(index).size(), remaining.size() + 1) << other;
  }
}

TYPED_TEST(ArtFixture, DeletingHeaderPayloadMergesNodeWithOnlyChild)
{
  // the node of "x1"/"x2" has the payload of "m" in its header
  typename TestFixture::VarIndex index{};
  for (const auto& key : {"m", "mx1ab", "mx2ab"}) {
    EXPECT_FALSE(TestFixture::Insert(index, key, 0));
  }

  // the node with a header payload is not merged even if it has only one child
  typename TestFixture::VarIndex with_header{};
  for (const auto& key : {"m", "mx1ab"}) {
    EXPECT_FALSE(TestFixture::Insert(with_header, key, 0));
  }
  EXPECT_EQ(TestFixture::Delete(index, "mx2ab"), TestFixture::MakePayload(0));
  EXPECT_GT(index.MemoryUsage().second, with_header.MemoryUsage().second);

  // deleting the header payload merges the node with the child
  typename TestFixture::VarIndex expected{};
  EXPECT_FALSE(TestFixture::Insert(expected, "mx1ab", 0));
  EXPECT_EQ(TestFixture::Delete(index, "m"), TestFixture::MakePayload(0));
  EXPECT_EQ(index.MemoryUsage().second, expected.MemoryUsage().second);
  EXPECT_EQ(TestFixture::Read(index, "mx1ab"), TestFixture::MakePayload(0));
  EXPECT_FALSE(TestFixture::Read(index, "m"));
  EXPECT_EQ(TestFixture::ScanAll(index).size(), 1);
}

TYPED_TEST(ArtFixture, NodesAreNotMergedIfMergingBreaksTheirKeys)
{
  // each case has keys that leave a node with only one record after deleting
  // the last key, but the node cannot be merged
  const std::vector<std::vector<std::string>> cases{
      // the remaining record has a payload
      {"a1", "a2"},
      // the merged prefix is longer than the maximum length
      {"abbbbbb1cccccx", "abbbbbb1cccccy", "abbbbbb2cccccx"},
      // the child has a payload in its header (i.e., the key "a1")
      {"a1", "a1b1", "a1b2", "a2bc"},
  };
  for (const auto& keys : cases) {
    typename TestFixture::VarIndex index{};
    for (const auto& key : keys) {
      EXPECT_FALSE(TestFixture::Insert(index, key, 0));
    }
    EXPECT_EQ(TestFixture::Delete(index, keys.back()), TestFixture::MakePayload(0));

    std::map<std::string, uint64_t> expected{};
    for (size_t i = 0; i + 1 < keys.size(); ++i) {
      EXPECT_EQ(TestFixture::Read(index, keys[i]), TestFixture::MakePayload(0)) << keys[i];
      expected.emplace(keys[i], 0);
    }
    EXPECT_FALSE(TestFixture::Read(index, keys.back()));
    EXPECT_EQ(TestFixture::ScanAll(index), TestFixture::ToRecords(expected));

    // the deleted key can be inserted again
    EXPECT_FALSE(TestFixture::Insert(index, keys.back(), 0)) << keys.back();
    EXPECT_EQ(TestFixture::Read(index, keys.back()), TestFixture::MakePayload(0));
  }
}

/*############################################################################*
 * Test definitions: wrapper APIs
 *############################################################################*/

TYPED_TEST(ArtFixture, FixLenAPIsReturnExpectedPayloads)
{
  typename TestFixture::FixIndex index{};
  const auto& pay = [](const uint64_t val) { return TestFixture::MakePayload(val); };

  // write APIs return previous payloads only if they exist
  EXPECT_FALSE(index.Read(1));
  EXPECT_FALSE(index.Insert(1, pay(10)));
  EXPECT_EQ(index.Insert(1, pay(11)), pay(10));
  EXPECT_FALSE(index.Upsert(2, pay(20)));
  EXPECT_EQ(index.Upsert(2, pay(21)), pay(20));
  EXPECT_FALSE(index.Update(3, pay(30)));
  EXPECT_FALSE(index.Read(3));
  EXPECT_EQ(index.Update(1, pay(12)), pay(10));
  index.Write(3, pay(31));
  index.Write(4, pay(40));
  index.Write(4, pay(41));
  EXPECT_EQ(index.Read(1), pay(12));
  EXPECT_EQ(index.Read(2), pay(21));
  EXPECT_EQ(index.Read(3), pay(31));
  EXPECT_EQ(index.Read(4), pay(41));

  // scans return records in each order
  const typename TestFixture::FixRecords expected{{1, pay(12)}, {2, pay(21)}, {3, pay(31)}};
  const auto& end_key = TestFixture::ToScanKey(3, true);
  EXPECT_EQ(TestFixture::ScanAll(index, std::nullopt, end_key), expected);
  const typename TestFixture::FixRecords backward{{4, pay(41)}, {3, pay(31)}, {2, pay(21)}};
  const auto& begin_key = TestFixture::ToScanKey(2, true);
  EXPECT_EQ(TestFixture::ScanAllBackward(index, begin_key), backward);

  // deletion returns deleted payloads only if they exist
  EXPECT_EQ(index.Delete(1), pay(12));
  EXPECT_FALSE(index.Delete(1));
  EXPECT_FALSE(index.Read(1));

  // the wrapped index shares the records
  auto& raw_index = index.GetIndex();
  static_assert(std::is_same_v<decltype(raw_index), Art<uint64_t, TypeParam>&>);
  EXPECT_TRUE(raw_index.Read(2, sizeof(uint64_t), nullptr));
  EXPECT_FALSE(raw_index.Read(1, sizeof(uint64_t), nullptr));
}

TEST(ArtFixLenTest, WriteAPIsWithMergersReturnPreviousPayloads)
{
  ArtFixLen<uint64_t, uint64_t> index{};

  // mergers are used only if keys exist
  index.Write(1, 10UL, sizeof(uint64_t), &AddMerger);
  index.Write(1, 1UL, sizeof(uint64_t), &AddMerger);
  EXPECT_EQ(index.Read(1), 11UL);
  EXPECT_FALSE(index.Upsert(2, 20UL, sizeof(uint64_t), &AddMerger));
  EXPECT_EQ(index.Upsert(2, 2UL, sizeof(uint64_t), &AddMerger), 20UL);
  EXPECT_EQ(index.Read(2), 22UL);
  EXPECT_FALSE(index.Update(3, 3UL, sizeof(uint64_t), &AddMerger));
  EXPECT_EQ(index.Update(1, 3UL, sizeof(uint64_t), &AddMerger), 11UL);
  EXPECT_EQ(index.Read(1), 14UL);
}

/*############################################################################*
 * Test definitions: construction
 *############################################################################*/

TEST(ArtBuilderTest, BuiltIndexesStoreRecords)
{
  using Index = Art<uint64_t, uint64_t, BlockGC>;
  auto index = Index::Builder{}.SetGCInterval(1).SetGCThreadNum(2).Build();
  ASSERT_TRUE(index);
  for (uint64_t key = 0; key < kRecNum; ++key) {
    EXPECT_TRUE(index->Insert(key, sizeof(uint64_t), key, sizeof(uint64_t)));
  }
  for (uint64_t key = 0; key < kRecNum; ++key) {
    EXPECT_TRUE(index->Delete(key, sizeof(uint64_t)));
  }
  for (uint64_t key = 0; key < kRecNum; ++key) {
    EXPECT_FALSE(index->Read(key, sizeof(uint64_t), nullptr));
  }
}

TEST(ArtBuilderTest, BuiltFixLenIndexesStoreRecords)
{
  using Index = ArtFixLen<uint64_t, uint64_t, BlockGC>;
  auto index = Index::Builder{}.SetGCInterval(1).SetGCThreadNum(2).Build();
  static_assert(std::is_same_v<decltype(index), std::unique_ptr<Index>>);
  ASSERT_TRUE(index);
  for (uint64_t key = 0; key < kRecNum; ++key) {
    EXPECT_FALSE(index->Insert(key, key));
  }
  for (uint64_t key = 0; key < kRecNum; ++key) {
    EXPECT_EQ(index->Read(key), key);
  }
}

TEST(ArtBuilderTest, BuiltIndexesShareGivenGC)
{
  using Index = Art<uint64_t, uint64_t, BlockGC>;
  auto gc = std::make_shared<BlockGC>(1);
  std::unique_ptr<Index> index_a{};
  std::unique_ptr<Index> index_b{};
  {
    auto builder = Index::Builder{}.SetGCInterval(0).SetGC(gc);  // the interval is ignored
    index_a = builder.Build();
    index_b = builder.Build();
  }
  EXPECT_EQ(gc.use_count(), 3);
  for (uint64_t key = 0; key < kRecNum; ++key) {
    EXPECT_TRUE(index_a->Insert(key, sizeof(uint64_t), key, sizeof(uint64_t)));
    EXPECT_TRUE(index_b->Insert(key, sizeof(uint64_t), ~key >> 1UL, sizeof(uint64_t)));
  }

  // the GC outlives an index sharing it
  index_a.reset();
  EXPECT_EQ(gc.use_count(), 2);
  for (uint64_t key = 0; key < kRecNum; ++key) {
    EXPECT_TRUE(index_b->Delete(key, sizeof(uint64_t)));
  }
}

/*############################################################################*
 * Test definitions: memory usage
 *############################################################################*/

TYPED_TEST(ArtFixture, EmptyIndexUsesOnlyRootNode)
{
  typename TestFixture::FixIndex index{};
  const auto [used, allocated] = index.MemoryUsage();
  EXPECT_EQ(allocated, sizeof(component::Node4<TypeParam, ::dbgroup::lock::OptimisticLock>));
  EXPECT_GT(used, 0);
  EXPECT_LE(used, allocated);
}

TYPED_TEST(ArtFixture, MemoryUsageReflectsInsertedRecords)
{
  typename TestFixture::FixIndex index{};
  for (uint64_t key = 0; key < kRecNum; ++key) {
    index.Insert(key, TestFixture::MakePayload(key));
  }

  // the total usage is the sum of the usage of each depth
  Art<uint64_t, TypeParam> raw_index{};
  for (uint64_t key = 0; key < kRecNum; ++key) {
    const auto& payload = TestFixture::MakePayload(key);
    raw_index.Insert(key, sizeof(uint64_t), payload, sizeof(TypeParam));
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
  EXPECT_EQ(index.MemoryUsage(), raw_index.MemoryUsage());
}

TEST(ArtMemoryUsageTest, VariableLengthPayloadBlocksAreCounted)
{
  constexpr size_t kPayLen = 100;
  Art<uint64_t, std::byte*> index{};
  const auto [empty_used, empty_alloc] = index.MemoryUsage();
  std::vector<std::byte> payload(kPayLen);
  index.Insert(0UL, sizeof(uint64_t), payload.data(), payload.size());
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
    auto key_c = TestFixture::MakeKey(common_len, 'p') + "c-tail";
    TestFixture::Insert(index, key_b, 2);
    TestFixture::Insert(index, key_a, 1);

    EXPECT_EQ(TestFixture::Read(index, key_a), TestFixture::MakePayload(1))
        << "common length: " << common_len;
    EXPECT_EQ(TestFixture::Read(index, key_b), TestFixture::MakePayload(2))
        << "common length: " << common_len;
    EXPECT_FALSE(TestFixture::Read(index, key_c)) << "common length: " << common_len;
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
    EXPECT_FALSE(TestFixture::Insert(index, key, val));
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
  EXPECT_FALSE(TestFixture::Read(index, base + "m"));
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
    const std::vector<uint64_t> bound_keys{
        0, 1, keys[1], kMaxPartialKey - 1, kMaxPartialKey, next_key, next_key + 1};
    for (const auto key : bound_keys) {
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

TYPED_TEST(ArtFixture, BackwardScansWithBoundsInCompressedPrefixesReverseForwardScans)
{
  // the records following "ab" are in a node with a compressed prefix "bbb"
  typename TestFixture::VarIndex index{};
  const std::vector<std::string> keys{"a", "ab", "abbbb1", "abbbb2", "ac"};
  for (size_t i = 0; i < keys.size(); ++i) {
    TestFixture::Write(index, keys[i], i);
  }

  // check boundary keys that diverge from the path at each position
  const std::string path = "abbbb1";
  std::vector<std::string> bounds{};
  for (size_t len = 1; len <= path.size(); ++len) {
    for (const auto c : {'a', 'b', 'c'}) {
      auto& key = bounds.emplace_back(path.substr(0, len));
      key.back() = c;
    }
  }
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

TYPED_TEST(ArtFixture, BulkloadedFixedKeysBehaveAsInsertedOnes)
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
      entries.reserve(keys.size());
      for (const auto key : keys) {
        entries.emplace_back(key, TestFixture::MakePayload(key));
      }
      typename TestFixture::FixIndex index{};
      index.Bulkload(entries, thread_num, 1.0, 1.0, kEntriesPerThread);

      for (const auto key : keys) {
        ASSERT_EQ(index.Read(key), TestFixture::MakePayload(key));
      }
      typename TestFixture::FixRecords expected{};
      for (const auto key : keys) {
        expected.emplace_back(key, TestFixture::MakePayload(key));
      }
      ASSERT_EQ(TestFixture::ScanAll(index), expected);
      std::reverse(expected.begin(), expected.end());
      ASSERT_EQ(TestFixture::ScanAllBackward(index), expected);

      // the bulkloaded tree can be modified as usual
      for (const auto key : keys) {
        ASSERT_EQ(index.Insert(key, TestFixture::MakePayload(key + 1)),
                  TestFixture::MakePayload(key));
      }
      const auto new_key = keys.back() + 1;  // larger than all the keys
      ASSERT_FALSE(index.Insert(new_key, TestFixture::MakePayload(new_key)));
      ASSERT_EQ(index.Read(new_key), TestFixture::MakePayload(new_key));
    }
  }
}

TYPED_TEST(ArtFixture, BulkloadedPrefixKeysBehaveAsInsertedOnes)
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
    index.Bulkload(entries, thread_num, 1.0, 1.0, kEntriesPerThread);

    for (const auto& [key, val] : expected) {
      ASSERT_EQ(TestFixture::Read(index, key), TestFixture::MakePayload(val));
    }
    ASSERT_EQ(TestFixture::ScanAll(index), TestFixture::ToRecords(expected));

    // insert a key that splits compressed prefixes
    auto split_key = base.substr(0, 3) + "x";
    EXPECT_FALSE(TestFixture::Insert(index, split_key, 0));
    EXPECT_EQ(TestFixture::Read(index, split_key), TestFixture::MakePayload(0));
    for (const auto& [key, val] : expected) {
      ASSERT_EQ(TestFixture::Insert(index, key, 0), TestFixture::MakePayload(val));
    }
  }
}

TYPED_TEST(ArtFixture, InvalidBulkloadThrowsExceptions)
{
  using Entry = std::tuple<uint64_t, TypeParam>;
  const auto& payload = TestFixture::MakePayload(0);
  typename TestFixture::FixIndex index{};
  const auto empty_usage = index.MemoryUsage();

  // the entries must be sorted without duplicates
  const std::vector<Entry> unsorted = {{2, payload}, {1, payload}};
  EXPECT_THROW(index.Bulkload(unsorted), std::invalid_argument);
  const std::vector<Entry> duplicated = {{1, payload}, {1, payload}};
  EXPECT_THROW(index.Bulkload(duplicated), std::invalid_argument);
  EXPECT_EQ(index.MemoryUsage(), empty_usage);
  EXPECT_TRUE(TestFixture::ScanAll(index).empty());

  // the index must be empty
  const std::vector<Entry> entries = {{1, payload}, {2, payload}};
  index.Bulkload(entries);
  EXPECT_EQ(index.Read(1), payload);
  EXPECT_EQ(index.Read(2), payload);
  EXPECT_EQ(TestFixture::ScanAll(index).size(), entries.size());
  EXPECT_THROW(index.Bulkload(entries), std::logic_error);

  // empty entries do not modify the index even if it is not empty
  EXPECT_NO_THROW(index.Bulkload(std::vector<Entry>{}));
  EXPECT_EQ(TestFixture::ScanAll(index).size(), entries.size());

  // the number of entries for each thread must be positive
  typename TestFixture::FixIndex another{};
  EXPECT_THROW(another.Bulkload(entries, 1, 1.0, 1.0, 0), std::invalid_argument);
  EXPECT_TRUE(TestFixture::ScanAll(another).empty());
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
    index.Bulkload(entries, thread_num, 1.0, 1.0, kEntriesPerThread);
    for (size_t i = 0; i < kKeyNum; ++i) {
      ASSERT_EQ(index.Read(keys[i].data(), kKeyLen), i);
    }
  }
}

TEST(ArtBulkloadTest, SkewedKeysCanBeBulkloadedWithMultipleThreads)
{
  // most keys share the first byte, and the others are scattered at the root
  using Entry = std::tuple<uint64_t, uint64_t>;
  std::vector<Entry> entries{};
  for (uint64_t key = 0; key < kRecNum; ++key) {
    entries.emplace_back(key, key);
  }
  for (uint64_t i = 1; i <= 0xFFUL; ++i) {
    const auto key = i << 56UL;
    entries.emplace_back(key, key);
  }

  for (const auto thread_num : {2UL, 3UL, 4UL}) {
    ArtFixLen<uint64_t, uint64_t> index{};
    index.Bulkload(entries, thread_num, 1.0, 1.0, kEntriesPerThread);
    for (const auto& [key, val] : entries) {
      ASSERT_EQ(index.Read(key), val);
    }
    size_t cnt = 0;
    for (auto iter = index.Scan(); iter; ++iter, ++cnt) {
      ASSERT_EQ(iter.GetKey(), std::get<0>(entries[cnt]));
    }
    ASSERT_EQ(cnt, entries.size());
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
 * Test definitions: concurrency control
 *############################################################################*/

TYPED_TEST(ArtFixture, ConcurrentInsertsOfRandomKeysAreConsistent)
{
  // random keys cause node expansion and prefix splitting
  typename TestFixture::FixIndex index{};
  std::vector<uint64_t> keys(kConcurrentKeyNum);
  std::generate(keys.begin(), keys.end(), std::mt19937_64{0});

  TestFixture::VerifyConcurrentInsertsAndReads(
      kConcurrentKeyNum,
      [&](const size_t id) {
        return index.Insert(keys[id], TestFixture::MakePayload(id), sizeof(uint64_t));
      },
      [&](const size_t id) { return index.Read(keys[id], sizeof(uint64_t)); });
}

TYPED_TEST(ArtFixture, ConcurrentInsertsOfPrefixKeysAreConsistent)
{
  // decimal keys are prefixes of each other (e.g., "1", "12", and "123")
  typename TestFixture::VarIndex index{};
  std::vector<std::string> keys{};
  keys.reserve(kConcurrentKeyNum);
  for (size_t id = 0; id < kConcurrentKeyNum; ++id) {
    keys.emplace_back(std::to_string(id));
  }

  TestFixture::VerifyConcurrentInsertsAndReads(
      kConcurrentKeyNum, [&](const size_t id) { return TestFixture::Insert(index, keys[id], id); },
      [&](const size_t id) { return TestFixture::Read(index, keys[id]); });
}

TYPED_TEST(ArtFixture, ConcurrentInsertsAndDeletesOfRandomKeysAreConsistent)
{
  // random keys cause node expansion, shrinking, and removal
  typename TestFixture::FixIndex index{};
  std::vector<uint64_t> keys(kConcurrentKeyNum);
  std::generate(keys.begin(), keys.end(), std::mt19937_64{0});

  TestFixture::VerifyConcurrentInsertsAndDeletes(
      kConcurrentKeyNum,
      [&](const size_t id) {
        return index.Insert(keys[id], TestFixture::MakePayload(id), sizeof(uint64_t));
      },
      [&](const size_t id) { return index.Delete(keys[id], sizeof(uint64_t)); },
      [&](const size_t id) { return index.Read(keys[id], sizeof(uint64_t)); });
}

TYPED_TEST(ArtFixture, ConcurrentInsertsAndDeletesOfPrefixKeysAreConsistent)
{
  // decimal keys delete payloads in headers and remove empty nodes
  typename TestFixture::VarIndex index{};
  std::vector<std::string> keys{};
  keys.reserve(kConcurrentKeyNum);
  for (size_t id = 0; id < kConcurrentKeyNum; ++id) {
    keys.emplace_back(std::to_string(id));
  }

  TestFixture::VerifyConcurrentInsertsAndDeletes(
      kConcurrentKeyNum, [&](const size_t id) { return TestFixture::Insert(index, keys[id], id); },
      [&](const size_t id) { return TestFixture::Delete(index, keys[id]); },
      [&](const size_t id) { return TestFixture::Read(index, keys[id]); });
}

TYPED_TEST(ArtFixture, ConcurrentUpdatesOfRandomKeysAreConsistent)
{
  // random keys update records while other keys modify the structure
  typename TestFixture::FixIndex index{};
  std::vector<uint64_t> keys(2 * kConcurrentKeyNum);
  std::generate(keys.begin(), keys.end(), std::mt19937_64{0});

  TestFixture::VerifyConcurrentUpdates(
      kConcurrentKeyNum,
      [&](const size_t id) {
        return index.Insert(keys[id], TestFixture::MakePayload(id), sizeof(uint64_t));
      },
      [&](const size_t id, const uint64_t val) {
        return index.Update(keys[id], TestFixture::MakePayload(val), sizeof(uint64_t));
      },
      [&](const size_t id) { return index.Delete(keys[id], sizeof(uint64_t)); },
      [&](const size_t id) { return index.Read(keys[id], sizeof(uint64_t)); });
}

TYPED_TEST(ArtFixture, ConcurrentUpdatesOfPrefixKeysAreConsistent)
{
  // decimal keys update payloads in headers while longer keys are modified
  typename TestFixture::VarIndex index{};
  std::vector<std::string> keys{};
  keys.reserve(2 * kConcurrentKeyNum);
  for (size_t id = 0; id < 2 * kConcurrentKeyNum; ++id) {
    keys.emplace_back(std::to_string(id));
  }

  TestFixture::VerifyConcurrentUpdates(
      kConcurrentKeyNum, [&](const size_t id) { return TestFixture::Insert(index, keys[id], id); },
      [&](const size_t id, const uint64_t val) {
        return TestFixture::Update(index, keys[id], val);
      },
      [&](const size_t id) { return TestFixture::Delete(index, keys[id]); },
      [&](const size_t id) { return TestFixture::Read(index, keys[id]); });
}

TYPED_TEST(ArtFixture, ConcurrentUpsertsOfRandomKeysAreConsistent)
{
  // random keys race on inserting, overwriting, and deleting the same records
  typename TestFixture::FixIndex index{};
  std::vector<uint64_t> keys(kConcurrentKeyNum);
  std::generate(keys.begin(), keys.end(), std::mt19937_64{0});

  TestFixture::VerifyConcurrentUpserts(
      kConcurrentKeyNum,
      [&](const size_t id, const uint64_t val) {
        return index.Upsert(keys[id], TestFixture::MakePayload(val), sizeof(uint64_t));
      },
      [&](const size_t id) { return index.Delete(keys[id], sizeof(uint64_t)); },
      [&](const size_t id) { return index.Read(keys[id], sizeof(uint64_t)); });
}

TYPED_TEST(ArtFixture, ConcurrentUpsertsOfPrefixKeysAreConsistent)
{
  // decimal keys upsert payloads in headers while nodes are inserted and removed
  typename TestFixture::VarIndex index{};
  std::vector<std::string> keys{};
  keys.reserve(kConcurrentKeyNum);
  for (size_t id = 0; id < kConcurrentKeyNum; ++id) {
    keys.emplace_back(std::to_string(id));
  }

  TestFixture::VerifyConcurrentUpserts(
      kConcurrentKeyNum,
      [&](const size_t id, const uint64_t val) {
        return TestFixture::Upsert(index, keys[id], val);
      },
      [&](const size_t id) { return TestFixture::Delete(index, keys[id]); },
      [&](const size_t id) { return TestFixture::Read(index, keys[id]); });
}

TYPED_TEST(ArtFixture, ConcurrentScansOfRandomKeysAreConsistent)
{
  // random keys cause node expansion, shrinking, and removal during scans
  typename TestFixture::FixIndex index{};
  std::vector<uint64_t> keys(2 * kConcurrentKeyNum);
  std::generate(keys.begin(), keys.end(), std::mt19937_64{0});
  std::map<uint64_t, size_t> ids{};
  for (size_t id = 0; id < keys.size(); ++id) {
    ids.emplace(keys[id], id);
  }
  std::vector<size_t> ranks(keys.size());
  size_t rank = 0;
  for (const auto& [key, id] : ids) {
    ranks[id] = rank++;
  }

  TestFixture::VerifyConcurrentScans(
      kConcurrentKeyNum, ranks,
      [&](const size_t id) {
        return index.Insert(keys[id], TestFixture::MakePayload(id), sizeof(uint64_t));
      },
      [&](const size_t id, const uint64_t val) {
        return index.Update(keys[id], TestFixture::MakePayload(val), sizeof(uint64_t));
      },
      [&](const size_t id) { return index.Delete(keys[id], sizeof(uint64_t)); },
      [&](const bool forward, const std::optional<size_t> begin, const std::optional<size_t> end) {
        typename TestFixture::FixScanKey begin_key{};
        typename TestFixture::FixScanKey end_key{};
        if (begin) {
          begin_key = TestFixture::ToScanKey(keys[*begin], kClosed);
          end_key = TestFixture::ToScanKey(keys[*end], kClosed);
        }
        const auto& records = forward ? TestFixture::ScanAll(index, begin_key, end_key)
                                      : TestFixture::ScanAllBackward(index, begin_key, end_key);
        std::vector<std::pair<size_t, TypeParam>> results{};
        for (const auto& [key, val] : records) {
          results.emplace_back(ids.at(key), val);
        }
        return results;
      });
}

TYPED_TEST(ArtFixture, ConcurrentScansOfPrefixKeysAreConsistent)
{
  // decimal keys modify payloads in headers and remove nodes during scans
  typename TestFixture::VarIndex index{};
  std::vector<std::string> keys{};
  keys.reserve(2 * kConcurrentKeyNum);
  std::map<std::string, size_t> ids{};
  for (size_t id = 0; id < 2 * kConcurrentKeyNum; ++id) {
    ids.emplace(keys.emplace_back(std::to_string(id)), id);
  }
  std::vector<size_t> ranks(keys.size());
  size_t rank = 0;
  for (const auto& [key, id] : ids) {
    ranks[id] = rank++;
  }

  TestFixture::VerifyConcurrentScans(
      kConcurrentKeyNum, ranks,
      [&](const size_t id) { return TestFixture::Insert(index, keys[id], id); },
      [&](const size_t id, const uint64_t val) {
        return TestFixture::Update(index, keys[id], val);
      },
      [&](const size_t id) { return TestFixture::Delete(index, keys[id]); },
      [&](const bool forward, const std::optional<size_t> begin, const std::optional<size_t> end) {
        typename TestFixture::VarScanKey begin_key{};
        typename TestFixture::VarScanKey end_key{};
        auto begin_str = begin ? keys[*begin] : std::string{};
        auto end_str = end ? keys[*end] : std::string{};
        if (begin) {
          begin_key = TestFixture::ToScanKey(begin_str, kClosed);
          end_key = TestFixture::ToScanKey(end_str, kClosed);
        }
        const auto& records = forward ? TestFixture::ScanAll(index, begin_key, end_key)
                                      : TestFixture::ScanAllBackward(index, begin_key, end_key);
        std::vector<std::pair<size_t, TypeParam>> results{};
        for (const auto& [key, val] : records) {
          results.emplace_back(ids.at(key), val);
        }
        return results;
      });
}

TYPED_TEST(ArtFixture, ConcurrentScansDuringNodeReplacementsOnAllLevelsAreConsistent)
{
  // writers repeatedly expand and shrink the nodes on every level (including
  // the root), so scans often find all the nodes of their snapshots removed
  // (each writer modifies the subtree of its own child of the root)
  constexpr uint64_t kFanOut = component::kShrink16;
  constexpr uint64_t kNodeWriterNum = kFanOut;
  typename TestFixture::FixIndex index{};
  auto make_key = [](const uint64_t b0, const uint64_t b1, const uint64_t b2, const uint64_t b7) {
    return (b0 << 56UL) | (b1 << 48UL) | (b2 << 40UL) | b7;
  };

  // prepare full Node4s on four levels
  std::vector<uint64_t> base_keys{};
  for (uint64_t b0 = 0; b0 < kFanOut; ++b0) {
    for (uint64_t b1 = 0; b1 < kFanOut; ++b1) {
      for (uint64_t b2 = 0; b2 < kFanOut; ++b2) {
        for (uint64_t b7 = 0; b7 < kFanOut; ++b7) {
          const auto key = base_keys.emplace_back(make_key(b0, b1, b2, b7));
          ASSERT_FALSE(index.Insert(key, TestFixture::MakePayload(key), sizeof(uint64_t)));
        }
      }
    }
  }

  std::atomic_size_t scanned{0};
  std::atomic_size_t mismatched{0};
  std::atomic_bool done{false};
  auto writer = [&](const uint64_t w) {
    std::mt19937_64 rand{w};
    std::uniform_int_distribution<uint64_t> dist{0, kFanOut - 1};
    auto toggle = [&](const uint64_t key1, const uint64_t key2) {
      index.Insert(key1, TestFixture::MakePayload(key1), sizeof(uint64_t));
      index.Insert(key2, TestFixture::MakePayload(key2), sizeof(uint64_t));
      index.Delete(key2, sizeof(uint64_t));
      index.Delete(key1, sizeof(uint64_t));
    };
    for (size_t i = 0; i < kStressRoundNum; ++i) {
      // two more children expand a Node4 into a Node16 and their deletion
      // shrinks the node again, so each round replaces the nodes on a random
      // path
      const auto b1 = dist(rand);
      const auto b2 = dist(rand);
      const std::array<uint64_t, 6> keys{
          make_key(w, kFanOut, 0, 0),   make_key(w, kFanOut + 1, 0, 0),
          make_key(w, b1, kFanOut, 0),  make_key(w, b1, kFanOut + 1, 0),
          make_key(w, b1, b2, kFanOut), make_key(w, b1, b2, kFanOut + 1),
      };
      for (const auto key : keys) {
        index.Insert(key, TestFixture::MakePayload(key), sizeof(uint64_t));
      }
      toggle(make_key(kFanOut, w, 0, 0), make_key(kFanOut + 1, w, 0, 0));  // the root
      for (auto it = keys.rbegin(); it != keys.rend(); ++it) {
        index.Delete(*it, sizeof(uint64_t));
      }
    }
  };
  auto scanner = [&](const size_t seed) {
    std::mt19937_64 rand{seed};
    std::uniform_int_distribution<size_t> dist{0, base_keys.size() - 1};
    for (size_t i = 0; i == 0 || !done.load(std::memory_order_acquire); ++i) {
      // alternate full scans and range scans in both directions
      const auto forward = i % 2 == 0;
      const auto ranged = i % 4 >= 2;
      typename TestFixture::FixScanKey begin_key{};
      typename TestFixture::FixScanKey end_key{};
      size_t lo = 0;
      size_t hi = base_keys.size() - 1;
      if (ranged) {
        lo = dist(rand);
        hi = dist(rand);
        if (lo > hi) {
          std::swap(lo, hi);
        }
        begin_key = TestFixture::ToScanKey(base_keys[lo], kClosed);
        end_key = TestFixture::ToScanKey(base_keys[hi], kClosed);
      }

      const auto& records = forward ? TestFixture::ScanAll(index, begin_key, end_key)
                                    : TestFixture::ScanAllBackward(index, begin_key, end_key);
      size_t found = 0;
      std::optional<uint64_t> prev{};
      for (const auto& [key, val] : records) {
        const auto in_order = !prev || (forward ? *prev < key : *prev > key);
        const auto in_range = !ranged || (key >= base_keys[lo] && key <= base_keys[hi]);
        if (!in_order || !in_range || !(val == TestFixture::MakePayload(key))) {
          mismatched.fetch_add(1, std::memory_order_relaxed);
        }
        found += std::binary_search(base_keys.begin(), base_keys.end(), key) ? 1 : 0;
        prev = key;
      }
      if (found != hi - lo + 1) {
        mismatched.fetch_add(1, std::memory_order_relaxed);
      }
      scanned.fetch_add(1, std::memory_order_relaxed);
    }
  };

  std::vector<std::thread> scanners{};
  for (size_t i = 0; i < kReaderNum; ++i) {
    scanners.emplace_back(scanner, i);
  }
  std::vector<std::thread> writers{};
  for (uint64_t w = 0; w < kNodeWriterNum; ++w) {
    writers.emplace_back(writer, w);
  }
  for (auto& t : writers) {
    t.join();
  }
  done.store(true, std::memory_order_release);
  for (auto& t : scanners) {
    t.join();
  }

  EXPECT_EQ(mismatched.load(), 0);
  EXPECT_GT(scanned.load(), 0);
}

TYPED_TEST(ArtFixture, ConcurrentReadsDuringNodeMergesAreConsistent)
{
  // each writer splits the prefix of its node at a random position by
  // inserting a key and merges the node again by deleting the key
  constexpr uint64_t kBaseNum = 3;
  constexpr uint64_t kPrefix = 0x0001'0101'0101'0100UL;  // bytes 1-6 are 0x01
  typename TestFixture::FixIndex index{};
  auto make_key = [](const uint64_t w, const uint64_t b7) { return (w << 56UL) | kPrefix | b7; };

  std::vector<uint64_t> base_keys{};
  for (uint64_t w = 0; w < kWriterNum; ++w) {
    for (uint64_t b7 = 0; b7 < kBaseNum; ++b7) {
      const auto key = base_keys.emplace_back(make_key(w, b7));
      ASSERT_FALSE(index.Insert(key, TestFixture::MakePayload(key), sizeof(uint64_t)));
    }
  }

  std::atomic_size_t verified{0};
  std::atomic_size_t mismatched{0};
  std::atomic_bool done{false};
  auto writer = [&](const uint64_t w) {
    std::mt19937_64 rand{w};
    std::uniform_int_distribution<uint64_t> dist{1, 6};
    for (size_t i = 0; i < kStressRoundNum; ++i) {
      // a key that differs at a random byte of the prefix
      const auto shift = 8UL * (7UL - dist(rand));
      const auto key = make_key(w, 0) ^ (0x03UL << shift);
      index.Insert(key, TestFixture::MakePayload(key), sizeof(uint64_t));
      index.Delete(key, sizeof(uint64_t));
    }
  };
  auto reader = [&](const size_t seed) {
    std::mt19937_64 rand{seed};
    std::uniform_int_distribution<size_t> dist{0, base_keys.size() - 1};
    for (size_t i = 0; i == 0 || !done.load(std::memory_order_acquire); ++i) {
      // alternate point reads and full scans
      if (i % 2 == 0) {
        const auto key = base_keys[dist(rand)];
        if (!(index.Read(key) == TestFixture::MakePayload(key))) {
          mismatched.fetch_add(1, std::memory_order_relaxed);
        }
      } else {
        size_t found = 0;
        std::optional<uint64_t> prev{};
        for (const auto& [key, val] : TestFixture::ScanAll(index)) {
          if ((prev && *prev >= key) || !(val == TestFixture::MakePayload(key))) {
            mismatched.fetch_add(1, std::memory_order_relaxed);
          }
          found += std::binary_search(base_keys.begin(), base_keys.end(), key) ? 1 : 0;
          prev = key;
        }
        if (found != base_keys.size()) {
          mismatched.fetch_add(1, std::memory_order_relaxed);
        }
      }
      verified.fetch_add(1, std::memory_order_relaxed);
    }
  };

  std::vector<std::thread> readers{};
  for (size_t i = 0; i < kReaderNum; ++i) {
    readers.emplace_back(reader, i);
  }
  std::vector<std::thread> writers{};
  for (uint64_t w = 0; w < kWriterNum; ++w) {
    writers.emplace_back(writer, w);
  }
  for (auto& t : writers) {
    t.join();
  }
  done.store(true, std::memory_order_release);
  for (auto& t : readers) {
    t.join();
  }

  EXPECT_EQ(mismatched.load(), 0);
  EXPECT_GT(verified.load(), 0);

  // all the nodes have been merged again
  typename TestFixture::FixIndex expected{};
  for (const auto key : base_keys) {
    ASSERT_FALSE(expected.Insert(key, TestFixture::MakePayload(key), sizeof(uint64_t)));
  }
  EXPECT_EQ(index.MemoryUsage().second, expected.MemoryUsage().second);
}

TEST(ArtConcurrencyTest, ConcurrentWritesWithMergersAreAtomic)
{
  // the first write of each key inserts a record, and the others merge payloads
  constexpr size_t kKeyNum = 16;
  constexpr uint64_t kWriteNum = 10000;
  ArtFixLen<uint64_t, uint64_t> index{};

  std::vector<std::thread> writers{};
  for (size_t i = 0; i < kWriterNum; ++i) {
    writers.emplace_back([&]() {
      for (uint64_t j = 0; j < kWriteNum; ++j) {
        index.Write(j % kKeyNum, 1UL, sizeof(uint64_t), &AddMerger);
      }
    });
  }
  for (auto& t : writers) {
    t.join();
  }

  uint64_t sum = 0;
  for (uint64_t key = 0; key < kKeyNum; ++key) {
    sum += index.Read(key).value_or(0);
  }
  EXPECT_EQ(sum, kWriterNum * kWriteNum);
}

TEST(ArtConcurrencyTest, ConcurrentDeltaUpdatesAreAtomic)
{
  // each update reads and modifies a payload in a block under the lock
  constexpr size_t kKeyNum = 16;
  constexpr uint64_t kUpdateNum = 10000;
  FixDeltaIndex index{};
  for (uint64_t key = 0; key < kKeyNum; ++key) {
    ASSERT_FALSE(index.Insert(key, 0UL));
  }

  std::vector<std::thread> writers{};
  for (size_t i = 0; i < kWriterNum; ++i) {
    writers.emplace_back([&]() {
      for (uint64_t j = 0; j < kUpdateNum; ++j) {
        EXPECT_TRUE(
            index.template Update<uint32_t>(j % kKeyNum, 1U, sizeof(uint64_t), &AddDeltaMerger));
      }
    });
  }
  for (auto& t : writers) {
    t.join();
  }

  uint64_t sum = 0;
  for (uint64_t key = 0; key < kKeyNum; ++key) {
    sum += index.Read(key).value_or(0);
  }
  EXPECT_EQ(sum, kWriterNum * kUpdateNum);
}

/*############################################################################*
 * Test definitions: key lengths
 *############################################################################*/

TYPED_TEST(ArtFixture, AllSingleByteKeysCanBeInserted)
{
  typename TestFixture::VarIndex index{};
  for (int64_t b = kMaxPartialKey; b >= 0; --b) {
    EXPECT_FALSE(TestFixture::Insert(index, std::string(1, static_cast<char>(b)), b));
  }
  for (int64_t b = 0; b <= static_cast<int64_t>(kMaxPartialKey); ++b) {
    EXPECT_EQ(TestFixture::Read(index, std::string(1, static_cast<char>(b))),
              TestFixture::MakePayload(b));
  }

  // single-byte keys are sorted as unsigned bytes
  std::map<std::string, uint64_t> expected{};
  for (int64_t b = 0; b <= static_cast<int64_t>(kMaxPartialKey); ++b) {
    expected.emplace(std::string(1, static_cast<char>(b)), b);
  }
  EXPECT_EQ(TestFixture::ScanAll(index), TestFixture::ToRecords(expected));
}

TYPED_TEST(ArtFixture, MaxLengthKeysCanBeInserted)
{
  typename TestFixture::VarIndex index{};
  std::map<std::string, uint64_t> expected{};
  const auto& base = TestFixture::MakeKey(kMaxVarKeySize, 'x');
  for (auto key : {base, base.substr(0, kMaxVarKeySize - 1),  //
                   base.substr(0, kMaxVarKeySize - 1) + 'y', 'w' + base.substr(1)}) {
    const auto val = expected.size();
    EXPECT_FALSE(TestFixture::Insert(index, key, val));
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

  EXPECT_THROW(std::ignore = index.Insert(key.data(), payload, 0), std::invalid_argument);
  EXPECT_THROW(std::ignore = index.Insert(key.data(), payload, key.size()), std::invalid_argument);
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
    EXPECT_FALSE(index.Insert(key, payloads[key]));
  }

  for (uint64_t key = 0; key < payloads.size(); ++key) {
    EXPECT_EQ(index.Read(key), payloads[key]);
    EXPECT_EQ(index.Insert(key, 1UL), payloads[key]);
  }
  EXPECT_FALSE(index.Read(payloads.size()));

  // rotate the payloads by updates
  const auto rotated = [&](const uint64_t key) { return payloads[(key + 1) % payloads.size()]; };
  for (uint64_t key = 0; key < payloads.size(); ++key) {
    EXPECT_EQ(index.Update(key, rotated(key)), payloads[key]);
  }

  for (uint64_t key = 0; key < payloads.size(); ++key) {
    EXPECT_EQ(index.Read(key), rotated(key));
    EXPECT_EQ(index.Delete(key), rotated(key));
    EXPECT_FALSE(index.Read(key));
  }
}

TEST(ArtPayloadTest, WordSizePayloadsAreInlinedIfDeclared)
{
  // word-size payloads are not inlined by default
  static_assert(!IsInlinable<uint64_t>());
  static_assert(IsInlinable<uint32_t>());
  static_assert(IsInlinable<InlinedPayload>());

  ArtFixLen<uint64_t, InlinedPayload> index{};
  ArtFixLen<uint64_t, uint32_t> small_index{};
  const std::vector<uint64_t> payloads = {0, 1, kMSBValue - 1};
  for (uint64_t key = 0; key < payloads.size(); ++key) {
    EXPECT_FALSE(index.Insert(key, InlinedPayload{payloads[key]}));
    EXPECT_FALSE(small_index.Insert(key, 0U));
  }
  for (uint64_t key = 0; key < payloads.size(); ++key) {
    EXPECT_EQ(index.Read(key), InlinedPayload{payloads[key]});
    EXPECT_EQ(index.Insert(key, InlinedPayload{}), InlinedPayload{payloads[key]});
  }
  EXPECT_FALSE(index.Read(payloads.size()));

  // inlined payloads do not allocate blocks
  EXPECT_EQ(index.MemoryUsage(), small_index.MemoryUsage());
}

TEST(ArtPayloadTest, NegativeSignedPayloadsAreReadCorrectly)
{
  ArtFixLen<uint64_t, int64_t> index{};
  const std::vector<int64_t> payloads = {-1, std::numeric_limits<int64_t>::min()};
  for (uint64_t key = 0; key < payloads.size(); ++key) {
    EXPECT_FALSE(index.Insert(key, payloads[key]));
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
   * @brief Insert a given payload.
   *
   * @param key A target key.
   * @param payload A target payload.
   * @retval true if a new record is inserted.
   * @retval false if the key exists.
   */
  auto
  Insert(  //
      std::string key,
      std::vector<std::byte> payload)  //
      -> bool
  {
    return index_.Insert(key.data(), key.size(), payload.data(), payload.size());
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

  /*##########################################################################*
   * Internal member variables
   *##########################################################################*/

  /// @brief A target index.
  Index index_{};
};

TEST_F(VarPayloadFixture, PayloadsWithBoundaryLengthsCanBeInserted)
{
  const std::vector<size_t> lengths = {0, 1, 8, 9, kMaxVarPaySize};
  for (size_t i = 0; i < lengths.size(); ++i) {
    EXPECT_TRUE(Insert(std::to_string(i), MakePayload(lengths[i], i)));
  }
  for (size_t i = 0; i < lengths.size(); ++i) {
    EXPECT_EQ(Read(std::to_string(i)), MakePayload(lengths[i], i)) << "length: " << lengths[i];
  }
}

TEST_F(VarPayloadFixture, PayloadsInHeadersReturnCorrectLengths)
{
  constexpr size_t kMaxLen = 20;
  for (size_t len = kMaxLen; len > 0; --len) {
    EXPECT_TRUE(Insert(std::string(len, 'a'), MakePayload(len, len)));
  }
  for (size_t len = 1; len <= kMaxLen; ++len) {
    EXPECT_EQ(Read(std::string(len, 'a')), MakePayload(len, len)) << "length: " << len;
  }

  // an existing payload is returned without being modified
  std::string key(1, 'a');
  PayloadBuf old{};
  auto payload = MakePayload(kMaxLen, 0);
  EXPECT_FALSE(index_.Insert(key.data(), key.size(), payload.data(), payload.size(), &old));
  ASSERT_EQ(old.len, 1);
  EXPECT_EQ(Read(key), MakePayload(1, 1));
}

TEST_F(VarPayloadFixture, ScansReturnPayloadsInHeadersWithCorrectLengths)
{
  constexpr size_t kMaxLen = 20;
  for (size_t len = kMaxLen; len > 0; --len) {
    EXPECT_TRUE(Insert(std::string(len, 'a'), MakePayload(len, len)));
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
  std::string key = "key";
  EXPECT_TRUE(Insert(key, MakePayload(kOldLen, 0)));

  auto&& iter = index_.Scan();
  ASSERT_TRUE(iter);

  // the payload block is reallocated, but the iterator retains its copy (note
  // that a thread holding an iterator cannot call the other APIs)
  auto payload = MakePayload(kNewLen, 1);
  std::thread{[&]() {
    index_.Write(key.data(), key.size(), payload.data(), payload.size());
  }}.join();
  const auto& expected = MakePayload(kOldLen, 0);
  ASSERT_EQ(iter.GetPayloadLength(), kOldLen);
  EXPECT_EQ(std::memcmp(iter.GetPayload(), expected.data(), kOldLen), 0);
}

TEST_F(VarPayloadFixture, DeleteReturnsPayloadsWithCorrectLengths)
{
  const std::vector<size_t> lengths = {0, 1, 8, 9, kMaxVarPaySize};
  for (size_t i = 0; i < lengths.size(); ++i) {
    EXPECT_TRUE(Insert(std::to_string(i), MakePayload(lengths[i], i)));
  }
  for (size_t i = 0; i < lengths.size(); ++i) {
    auto key = std::to_string(i);
    PayloadBuf old{};
    EXPECT_TRUE(index_.Delete(key.data(), key.size(), &old));
    EXPECT_EQ(std::vector<std::byte>(&(old.data[0]), &(old.data[0]) + old.len),
              MakePayload(lengths[i], i))
        << "length: " << lengths[i];
    EXPECT_FALSE(index_.Delete(key.data(), key.size()));
    EXPECT_FALSE(Read(key));
  }
}

TEST_F(VarPayloadFixture, UpdatesChangingPayloadLengthsSucceed)
{
  const std::string key = "key";
  EXPECT_TRUE(Insert(key, MakePayload(0, 0)));
  size_t prev_len = 0;
  for (const size_t len : std::vector<size_t>{1, kMaxVarPaySize, 0, 16, 3}) {
    auto key_copy = key;
    auto payload = MakePayload(len, len);
    PayloadBuf old{};
    EXPECT_TRUE(index_.Update(key_copy.data(), key.size(), payload.data(), payload.size(), &old));
    EXPECT_EQ(old.len, prev_len) << "length: " << len;
    EXPECT_EQ(Read(key), payload) << "length: " << len;
    prev_len = len;
  }
}

TEST_F(VarPayloadFixture, MergersCanChangePayloadLengths)
{
  std::string key = "key";
  auto base = MakePayload(3, 0);
  auto delta = MakePayload(5, 3);
  EXPECT_TRUE(Insert(key, base));

  PayloadBuf old{};
  EXPECT_TRUE(index_.Update(key.data(), key.size(), delta.data(), delta.size(), &old,
                            &AppendDeltaMerger<std::byte>));
  EXPECT_EQ(std::vector<std::byte>(&(old.data[0]), &(old.data[0]) + old.len), base);
  EXPECT_EQ(Read(key), MakePayload(8, 0));
}

TEST_F(VarPayloadFixture, UpsertWithMergersReturnsPreviousPayloads)
{
  std::string key = "key";
  auto base = MakePayload(3, 0);
  auto delta = MakePayload(5, 3);
  PayloadBuf old{};

  // the merger is not used for inserting a new record
  EXPECT_FALSE(index_.Upsert(key.data(), key.size(), base.data(), base.size(), &old,
                             &AppendDeltaMerger<std::byte>));
  EXPECT_EQ(Read(key), base);

  EXPECT_TRUE(index_.Upsert(key.data(), key.size(), delta.data(), delta.size(), &old,
                            &AppendDeltaMerger<std::byte>));
  EXPECT_EQ(std::vector<std::byte>(&(old.data[0]), &(old.data[0]) + old.len), base);
  EXPECT_EQ(Read(key), MakePayload(8, 0));
}

TEST_F(VarPayloadFixture, WritesChangingPayloadLengthsSucceed)
{
  std::string key = "key";
  for (const size_t len : std::vector<size_t>{0, 1, kMaxVarPaySize, 0, 16, 3}) {
    auto payload = MakePayload(len, len);
    index_.Write(key.data(), key.size(), payload.data(), payload.size());
    EXPECT_EQ(Read(key), payload) << "length: " << len;
  }
}

TEST_F(VarPayloadFixture, InvalidPayloadLengthsThrowExceptions)
{
  std::string key = "key";
  auto payload = MakePayload(kMaxVarPaySize + 1, 0);
  EXPECT_THROW(std::ignore = index_.Insert(key.data(), key.size(), payload.data(), payload.size()),
               std::invalid_argument);
  EXPECT_THROW(std::ignore = index_.Upsert(key.data(), key.size(), payload.data(), payload.size()),
               std::invalid_argument);
  EXPECT_THROW(index_.Write(key.data(), key.size(), payload.data(), payload.size()),
               std::invalid_argument);

  // fixed-length payloads must have just sizeof(Payload) bytes
  Art<uint64_t, uint64_t> fix_index{};
  const uint64_t fix_payload = 0;
  EXPECT_THROW(std::ignore = fix_index.Insert(0UL, sizeof(uint64_t), fix_payload, sizeof(uint32_t)),
               std::invalid_argument);
}

/*############################################################################*
 * Test definitions: delta updates
 *############################################################################*/

TEST(ArtDeltaTest, DeltasAreMergedIntoFixedLengthPayloads)
{
  constexpr uint64_t kKey = 1;
  constexpr uint64_t kInitVal = 10;
  constexpr uint32_t kDelta = 5;
  FixDeltaIndex index{};
  EXPECT_FALSE(index.Insert(kKey, kInitVal));

  EXPECT_EQ(index.template Update<uint32_t>(kKey, kDelta, sizeof(uint64_t), &AddDeltaMerger),
            kInitVal);
  EXPECT_EQ(index.Read(kKey), kInitVal + kDelta);

  // a delta cannot create a new record
  EXPECT_FALSE(
      index.template Update<uint32_t>(kKey + 1, kDelta, sizeof(uint64_t), &AddDeltaMerger));
  EXPECT_FALSE(index.Read(kKey + 1));
}

TEST(ArtDeltaTest, DeltasMustHaveTheLengthOfDeltaType)
{
  FixDeltaArt index{};
  constexpr uint64_t kKey = 1;
  constexpr uint64_t kInitVal = 10;
  constexpr uint32_t kDelta = 5;
  EXPECT_TRUE(index.Insert(kKey, sizeof(uint64_t), kInitVal, sizeof(uint64_t)));
  EXPECT_THROW(std::ignore = index.template Update<uint32_t>(
                   kKey, sizeof(uint64_t), kDelta, sizeof(uint64_t), nullptr, &AddDeltaMerger),
               std::invalid_argument);
}

TEST(ArtDeltaTest, DeltasAreMergedIntoVariableLengthPayloads)
{
  VarDeltaIndex index{};
  std::string key = "key";
  const std::vector<std::byte> base = {std::byte{1}, std::byte{2}};
  constexpr uint32_t kDelta = 0x03040506;
  EXPECT_TRUE(
      index.Insert(key.data(), key.size(), const_cast<std::byte*>(base.data()), base.size()));
  EXPECT_TRUE(index.template Update<uint32_t>(key.data(), key.size(), kDelta, sizeof(uint32_t),
                                              nullptr, &AppendDeltaMerger<uint32_t>));

  typename VarDeltaIndex::PayloadBuf buf{};
  ASSERT_TRUE(index.Read(key.data(), key.size(), &buf));
  ASSERT_EQ(buf.len, base.size() + sizeof(uint32_t));
  EXPECT_EQ(std::memcmp(&(buf.data[0]), base.data(), base.size()), 0);
  EXPECT_EQ(std::memcmp(&(buf.data[base.size()]), &kDelta, sizeof(uint32_t)), 0);
}

}  // namespace art::test
}  // namespace dbgroup::index
