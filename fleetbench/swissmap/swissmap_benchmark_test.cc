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
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/types/span.h"
#include "benchmark/benchmark.h"
#include "fleetbench/dynamic_registrar.h"

namespace fleetbench {
namespace {

using ::testing::Contains;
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
  EXPECT_LT(set1.load_factor(), 0.5);

  auto set2 = GenerateSet<absl::flat_hash_set<Value<4>, Hash, Eq>>(
      1 << 10, Density::kMax);
  EXPECT_GT(set2.load_factor(), 0.8);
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
}  // namespace fleetbench
