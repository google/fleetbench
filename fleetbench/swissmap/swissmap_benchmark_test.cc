// Copyright 2022 The Fleetbench Authors
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     https://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
// This file defines the skeleton of generated benchmark files. It contains
// the includes, gunit benchmark code, and main entrypoint.

#include "fleetbench/swissmap/swissmap_benchmark.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "absl/algorithm/container.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_set.h"
#include "absl/container/node_hash_set.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "benchmark/benchmark.h"
#include "fleetbench/dynamic_registrar.h"

namespace fleetbench {
namespace {

using ::testing::Contains;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::PrintToString;
using ::testing::SizeIs;

// `benchmark::FLAGS_benchmark_list_tests` is internal to the benchmark library,
// so toggle it through `benchmark::Initialize` with a synthetic argv.
void SetBenchmarkListTestsFlag(absl::string_view value) {
  // `benchmark::Initialize` retains `argv[0]` in a global pointer
  // (`BenchmarkReporter::Context::executable_name`), so it must outlive this
  // call.
  static char program_name[] = "swissmap_benchmark_test";
  std::string flag = absl::StrCat("--benchmark_list_tests=", value);
  char* argv[] = {program_name, flag.data()};
  int argc = 2;
  benchmark::Initialize(&argc, argv);
}

std::vector<std::string> ListRegisteredBenchmarks() {
  SetBenchmarkListTestsFlag("true");
  const absl::Cleanup restore_list_tests = [] {
    SetBenchmarkListTestsFlag("false");
  };

  benchmark::ConsoleReporter reporter;
  std::ostringstream output;
  reporter.SetOutputStream(&output);
  benchmark::RunSpecifiedBenchmarks(&reporter, "all");
  return absl::StrSplit(output.str(), '\n', absl::SkipEmpty());
}

// Matches if `arg` contains `expected` as a contiguous subrange.
MATCHER_P(ContainsSubrange, expected,
          absl::StrCat(negation ? "does not contain" : "contains",
                       " contiguous subrange ", PrintToString(expected))) {
  if (absl::c_contains_subrange(arg, expected)) {
    return true;
  }
  if (!expected.empty()) {
    auto it = absl::c_find(arg, expected.front());
    if (it == arg.end()) {
      *result_listener << "first expected element "
                       << PrintToString(expected.front()) << " was not found";
    } else {
      const size_t remaining =
          static_cast<size_t>(std::distance(it, arg.end()));
      const absl::Span<const std::string> actual_window(
          &*it, std::min(expected.size(), remaining));
      *result_listener << "starting at " << PrintToString(expected.front())
                       << ", found " << PrintToString(actual_window);
    }
  }
  return false;
}

}  // namespace

TEST(SwissmapBenchmarkTest, HashEntropy) {
  constexpr size_t kExpectedVaryingBits =
      (~size_t{0} << (sizeof(size_t) * 8 - 30)) | ((size_t{1} << 30) - 1);
  for (uint32_t (*gen)() : {&RandomExistent, &RandomNonexistent}) {
    size_t seen_ones = 0;
    size_t seen_zeros = 0;
    for (int i = 0; i < 1000; ++i) {
      const size_t h = Hash{}(gen());
      seen_ones |= h;
      seen_zeros |= ~h;
    }
    EXPECT_EQ(seen_ones & seen_zeros, kExpectedVaryingBits);
  }
}

TEST(SwissmapBenchmarkTest, Density) {
  auto set1 = GenerateSet<absl::flat_hash_set<Value<4>, Hash, Eq>>(
      1 << 10, Density::kMin);
  auto set2 = GenerateSet<absl::flat_hash_set<Value<4>, Hash, Eq>>(
      1 << 10, Density::kMax);

  EXPECT_GT(set1.load_factor(), 0.0);
  EXPECT_LT(set1.load_factor(), set2.load_factor());
  EXPECT_GT(set2.load_factor(), 0.8);

  // Keys with bit 30 unset never occur in GenerateSet() outputs.
  // set1 has just resized and should have headroom before the next resize.
  const size_t set1_buckets = set1.bucket_count();
  set1.insert(uint32_t{0});
  EXPECT_EQ(set1.bucket_count(), set1_buckets);

  // set2 is at maximum density; inserting a few more elements should trigger a
  // resize and reduce its load factor.
  const size_t set2_buckets = set2.bucket_count();
  const float set2_load_factor = set2.load_factor();
  for (uint32_t i = 0; i < 8 && set2.bucket_count() == set2_buckets; ++i) {
    set2.insert(i);
  }
  EXPECT_GT(set2.bucket_count(), set2_buckets);
  EXPECT_LT(set2.load_factor(), set2_load_factor);
}

TEST(SwissmapBenchmarkTest, GenerateSets) {
  auto sets = GenerateSets<absl::flat_hash_set<Value<4>, Hash, Eq>>(
      1, 3, Density::kMin);
  EXPECT_EQ(sets.size(), 2);

  int num_elements = 0;
  for (auto s : sets) {
    EXPECT_GE(s.size(), 1);
    EXPECT_EQ(s.size(), ToVector(s).size());
    num_elements += s.size();
  }

  auto v = ToVectorRandomized(sets);
  EXPECT_EQ(v.size(), sets.size());
  EXPECT_EQ(Transpose(v).size(), num_elements);
}

TEST(SwissmapBenchmarkTest, RegistrationCountNamingAndGrouping) {
  DynamicRegistrar::Get()->Run();
  std::vector<std::string> names = ListRegisteredBenchmarks();

  // Exact total registered across cold and hot Swissmap benchmark suites.
  EXPECT_THAT(names, SizeIs(1845));

  // Verify benchmarks sharing a `SetsCache` entry are grouped back-to-back,
  // preserving leading `::` in set names and explicit iteration counts.

  // Cold benchmarks sharing the `kMinTotalBytes = 256 MiB` SetsCache bucket.
  EXPECT_THAT(names,
              ContainsSubrange(std::vector<std::string>{
                  "BM_SWISSMAP_FindMiss_Cold<::absl::flat_hash_set, 64>"
                  "/set_size:64/density:0",
                  "BM_SWISSMAP_InsertMiss_Cold<::absl::flat_hash_set, 64>"
                  "/set_size:64/density:0",
                  "BM_SWISSMAP_InsertMiss<::absl::flat_hash_set, 64>"
                  "/set_size:64/density:0/iterations:2000000",
                  "BM_SWISSMAP_FindHit_Cold<::absl::flat_hash_set, 64>"
                  "/set_size:64/density:0",
                  "BM_SWISSMAP_InsertHit_Cold<::absl::flat_hash_set, 64>"
                  "/set_size:64/density:0",
              }));

  // Cold benchmarks sharing the `kMinTotalBytes = 128 MiB` SetsCache bucket and
  // `kMin` density.
  EXPECT_THAT(
      names,
      ContainsSubrange(std::vector<std::string>{
          "BM_SWISSMAP_Iterate_Cold<::absl::flat_hash_set, 64>"
          "/set_size:64/density:0",
          "BM_SWISSMAP_EraseInsert_Cold<::absl::flat_hash_set, 64>/set_size:64",
          "BM_SWISSMAP_InsertManyOrdered_Cold<::absl::flat_hash_set, 64>"
          "/set_size:64/density:0",
          "BM_SWISSMAP_InsertManyUnordered_Cold<::absl::flat_hash_set, 64>"
          "/set_size:64/density:0",
      }));

  // Cold benchmarks sharing the `kMinTotalBytes = 128 MiB` SetsCache bucket and
  // `kMax` density.
  EXPECT_THAT(
      names,
      ContainsSubrange(std::vector<std::string>{
          "BM_SWISSMAP_Iterate_Cold<::absl::flat_hash_set, 64>"
          "/set_size:64/density:1",
          "BM_SWISSMAP_InsertManyOrdered_Cold<::absl::flat_hash_set, 64>"
          "/set_size:64/density:1",
          "BM_SWISSMAP_InsertManyUnordered_Cold<::absl::flat_hash_set, 64>"
          "/set_size:64/density:1",
      }));

  // Hot benchmarks sharing the `kMinTotalKeyCount = 64K` SetsCache bucket.
  EXPECT_THAT(names, ContainsSubrange(std::vector<std::string>{
                         "BM_SWISSMAP_FindMiss_Hot<::absl::flat_hash_set, 64>"
                         "/set_size:64/density:0",
                         "BM_SWISSMAP_InsertMiss_Hot<::absl::flat_hash_set, 64>"
                         "/set_size:64/density:0",
                         "BM_SWISSMAP_FindHit_Hot<::absl::flat_hash_set, 64>"
                         "/set_size:64/density:0",
                         "BM_SWISSMAP_InsertHit_Hot<::absl::flat_hash_set, 64>"
                         "/set_size:64/density:0/iterations:100000000",
                     }));

  // Hot benchmarks sharing the `kMinTotalKeyCount = 256K` SetsCache bucket.
  EXPECT_THAT(names,
              ContainsSubrange(std::vector<std::string>{
                  "BM_SWISSMAP_Iterate_Hot<::absl::flat_hash_set, 64>"
                  "/set_size:64/density:0",
                  "BM_SWISSMAP_InsertManyOrdered_Hot<::absl::flat_hash_set, 64>"
                  "/set_size:64/density:0",
              }));

  // Non-default set/size/density entries should not get explicit iterations.
  EXPECT_THAT(names, Contains("BM_SWISSMAP_InsertMiss<::absl::node_hash_set, "
                              "64>/set_size:64/density:0"));
  EXPECT_THAT(names, Contains("BM_SWISSMAP_InsertHit_Hot<::absl::flat_hash_set,"
                              " 4>/set_size:64/density:0"));
}

TEST(SwissmapBenchmarkTest, EstimateSetsBytesReflectsNodeOverhead) {
  using FlatSet4 = absl::flat_hash_set<Value<4>, Hash, Eq>;
  using NodeSet4 = absl::node_hash_set<Value<4>, Hash, Eq>;

  std::vector<FlatSet4> flat_sets =
      GenerateSets<FlatSet4>(16, 1024, Density::kMin);
  std::vector<NodeSet4> node_sets =
      GenerateSets<NodeSet4>(16, 1024, Density::kMin);

  EXPECT_GT(internal::EstimateSetsBytes(node_sets),
            internal::EstimateSetsBytes(flat_sets));
}

TEST(SwissmapBenchmarkTest, SharedLruCacheHitAndLruEvictionOrder) {
  using FlatSet4 = absl::flat_hash_set<Value<4>, Hash, Eq>;

  // First measure the size of one entry so we can pick a budget that fits 2
  // entries but not 3.
  const size_t single_entry_bytes = internal::EstimateSetsBytes(
      GenerateSets<FlatSet4>(16, 256, Density::kMin));
  ASSERT_GT(single_entry_bytes, 0);

  // Budget fits ~2 entries, not 3.
  const size_t max_bytes = single_entry_bytes * 5 / 2;
  SharedSetsLruCache lru(max_bytes);
  SetsCache<FlatSet4> sets_cache(&lru);

  std::vector<FlatSet4>& sets_a =
      sets_cache.GetGeneratedSets(16, 256, Density::kMin);
  std::vector<FlatSet4>& sets_b =
      sets_cache.GetGeneratedSets(32, 256, Density::kMin);
  // Populate derived keys on B so we can deterministically tell when B is
  // evicted (a fresh entry for B starts without derived keys).
  std::vector<uint32_t>& non_existing_b = sets_cache.GetNonExistingKeys(sets_b);
  EXPECT_THAT(non_existing_b, Not(IsEmpty()));
  const size_t bytes_with_b_keys = lru.current_bytes();
  EXPECT_GT(bytes_with_b_keys, internal::EstimateSetsBytes(sets_a) +
                                   internal::EstimateSetsBytes(sets_b));
  EXPECT_EQ(lru.entry_count(), 2);

  // Repeated derived-key lookup hits the cache without double-counting bytes.
  EXPECT_EQ(&sets_cache.GetNonExistingKeys(sets_b), &non_existing_b);
  EXPECT_EQ(lru.current_bytes(), bytes_with_b_keys);

  // Access A again -> A becomes MRU, B becomes LRU.
  EXPECT_EQ(&sets_cache.GetGeneratedSets(16, 256, Density::kMin), &sets_a);
  EXPECT_EQ(lru.entry_count(), 2);

  // Insert C -> B should be evicted, while A and C remain cached.
  std::vector<FlatSet4>& sets_c =
      sets_cache.GetGeneratedSets(64, 256, Density::kMin);
  EXPECT_EQ(lru.entry_count(), 2);
  EXPECT_LE(lru.current_bytes(), max_bytes);
  EXPECT_EQ(lru.current_bytes(), internal::EstimateSetsBytes(sets_a) +
                                     internal::EstimateSetsBytes(sets_c));
  EXPECT_EQ(&sets_cache.GetGeneratedSets(16, 256, Density::kMin), &sets_a);
  EXPECT_EQ(&sets_cache.GetGeneratedSets(64, 256, Density::kMin), &sets_c);

  // B was evicted, so re-requesting B creates a fresh entry without B's old
  // derived keys (evicting A).
  std::vector<FlatSet4>& sets_b2 =
      sets_cache.GetGeneratedSets(32, 256, Density::kMin);
  EXPECT_EQ(lru.entry_count(), 2);
  EXPECT_EQ(lru.current_bytes(), internal::EstimateSetsBytes(sets_c) +
                                     internal::EstimateSetsBytes(sets_b2));
}

TEST(SwissmapBenchmarkTest, SharedLruCacheEvictsAcrossSetTypes) {
  using FlatSet4 = absl::flat_hash_set<Value<4>, Hash, Eq>;
  using NodeSet64 = absl::node_hash_set<Value<64>, Hash, Eq>;

  // Tiny budget so only the most recently accessed entry stays resident across
  // distinct SetsCache<Set> instantiations.
  SharedSetsLruCache lru(/*max_bytes=*/1);
  SetsCache<FlatSet4> flat_cache(&lru);
  SetsCache<NodeSet64> node_cache(&lru);

  std::vector<FlatSet4>& flat_sets =
      flat_cache.GetGeneratedSets(16, 256, Density::kMin);
  EXPECT_EQ(lru.entry_count(), 1);
  const size_t flat_bytes = lru.current_bytes();
  EXPECT_GT(flat_bytes, 0);

  // Populating derived keys on the active oversized entry keeps it pinned and
  // accounts for the extra bytes.
  std::vector<std::vector<uint32_t>>& ext_keys =
      flat_cache.GetExtendedKeys(flat_sets);
  EXPECT_THAT(ext_keys, Not(IsEmpty()));
  EXPECT_EQ(lru.entry_count(), 1);
  EXPECT_GT(lru.current_bytes(), flat_bytes);

  // Accessing a different Set type evicts the FlatSet4 entry (including its
  // derived keys) and keeps only the NodeSet64 entry.
  std::vector<NodeSet64>& node_sets =
      node_cache.GetGeneratedSets(16, 256, Density::kMin);
  EXPECT_EQ(lru.entry_count(), 1);
  EXPECT_EQ(lru.current_bytes(), internal::EstimateSetsBytes(node_sets));
}
}  // namespace fleetbench
