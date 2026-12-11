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

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/container/node_hash_set.h"
#include "benchmark/benchmark.h"
#include "fleetbench/common/common.h"
#include "fleetbench/dynamic_registrar.h"
#include "fleetbench/swissmap/swissmap_benchmark.h"

// All benchmarks in this file are for cold lookups.
namespace fleetbench {

using ::benchmark::DoNotOptimize;

constexpr benchmark::IterationCount kDefaultColdBenchmarkIterations = 2000000;

// Helper function used to implement two similar benchmarks that the given input
// key is NOT present in the set.
template <template <class...> class SetT, size_t kValueSizeT, bool kLookup,
          bool kIncludeHotAccesses>
static void FindMiss_Cold(benchmark::State& state) {
  using Set = SetT<Value<kValueSizeT>, Hash, Eq>;

  // The larger this value, the colder the benchmark and the longer it takes
  // to run.
  static constexpr size_t kMinTotalBytes = 256 << 20;

  auto& sc = SetsCache<Set>::GetInstance();
  std::vector<Set>& cached_sets =
      sc.GetGeneratedSets(state.range(0), kMinTotalBytes / kValueSizeT,
                          static_cast<Density>(state.range(1)));
  std::vector<uint32_t>& keys = sc.GetNonExistingKeys(cached_sets);

  // If kLookup is false, we need to create a copy of the cached sets vector
  // because the benchmark loop modifies it.
  std::conditional_t<kLookup, std::vector<Set>&, std::vector<Set>> sets =
      cached_sets;

  Set hot_set;

  int warmup = 5;
  int cold_access_counter = 0;
  while (true) {
    for (uint32_t key : keys) {
      if (--warmup < 0 && !state.KeepRunningBatch(sets.size())) return;
      for (Set& set : sets) {
        DoNotOptimize(set);
        DoNotOptimize(key);
        if (kLookup) {
          auto res = set.find(key);
          DoNotOptimize(res);
        } else {
          auto res = set.insert(key);
          DoNotOptimize(res);
        }

        if constexpr (kIncludeHotAccesses) {
          if ((cold_access_counter++) % 32 == 0) {
            for (uint32_t hot_key : keys) {
              if (kLookup) {
                auto res = hot_set.find(hot_key);
                DoNotOptimize(res);
              } else {
                auto res = hot_set.insert(hot_key);
                DoNotOptimize(res);
              }
            }
            if (!kLookup) {
              hot_set.clear();
            }
          }
        }
      }
      if (!kLookup) {
        // PauseTiming()/ResumeTiming() are relatively expensive, but it is OK
        // to use them here because `sets` is large, and thus the cost of the
        // two functions is small compared to the cost of the loop above.
        if (warmup < 0) state.PauseTiming();
        for (Set& set : sets) {
          set.erase(key);
        }
        if (warmup < 0) state.ResumeTiming();
      }
    }
  }
}

// Measures the time it takes to `find` an existent element.
//
// assert(set.find(key) == set.end());
template <template <class...> class SetT, size_t kValueSizeT>
static void BM_SWISSMAP_FindMiss_Cold(benchmark::State& state) {
  return FindMiss_Cold<SetT, kValueSizeT, /*kLookup=*/true,
                       /*kIncludeHotAccesses=*/false>(state);
}

// Measures the time it takes to `insert` an existent element.
//
//  assert(set.insert(key).second);
template <template <class...> class SetT, size_t kValueSizeT>
static void BM_SWISSMAP_InsertMiss_Cold(benchmark::State& state) {
  return FindMiss_Cold<SetT, kValueSizeT, /*kLookup=*/false,
                       /*kIncludeHotAccesses=*/false>(state);
}

// Measures the time it takes to `insert` an existent element.
// Performs both hot and cold accesses.
//
//  assert(set.insert(key).second);
template <template <class...> class SetT, size_t kValueSizeT>
static void BM_SWISSMAP_InsertMiss(benchmark::State& state) {
  return FindMiss_Cold<SetT, kValueSizeT, /*kLookup=*/false,
                       /*kIncludeHotAccesses=*/true>(state);
}

// Helper function used to implement two similar benchmarks defined below that
// the given input key is present in the set.
template <template <class...> class SetT, size_t kValueSizeT, class Lookup>
void LookupHit_Cold(benchmark::State& state, Lookup lookup) {
  using Set = SetT<Value<kValueSizeT>, Hash, Eq>;

  // The larger this value, the colder the benchmark and the longer it takes to
  // run.
  static constexpr size_t kMinTotalBytes = 256 << 20;

  auto& sc = SetsCache<Set>::GetInstance();
  auto& sets = sc.GetGeneratedSets(state.range(0), kMinTotalBytes / kValueSizeT,
                                   static_cast<Density>(state.range(1)));
  auto& keys = sc.GetTransposedRandomizedKeys(sets);
  auto& n_sets_of_size = sc.GetNumSetsOfSize(sets);

  // Warm up with at least 8M lookups so all set sizes perform consistent warmup
  // work: small set sizes (with millions of sets) do not spend tens of seconds
  // in warmup, and large set sizes (with few sets) still warm LLC/TLB state and
  // avoid cache reuse across repetitions.
  int64_t warmup_lookups = 8 << 20;
  while (true) {
    for (size_t i = 0; i != GetLargestSetSize(sets); ++i) {
      const size_t batch_size = n_sets_of_size[i + 1];
      if (warmup_lookups > 0) {
        warmup_lookups -= static_cast<int64_t>(batch_size);
      } else if (!state.KeepRunningBatch(batch_size)) {
        return;
      }
      for (size_t j = 0; j < batch_size; ++j) {
        lookup(&sets[j], keys[i * sets.size() + j]);
      }
    }
  }
}

// Measures the time it takes to `find` an existent element.
//
//   asssert(set.find(key) != set.end());
template <template <class...> class SetT, size_t kValueSizeT>
static void BM_SWISSMAP_FindHit_Cold(benchmark::State& state) {
  using Set = SetT<Value<kValueSizeT>, Hash, Eq>;
  return LookupHit_Cold<SetT, kValueSizeT>(state, [](Set* set, uint32_t key) {
    DoNotOptimize(set);
    DoNotOptimize(key);
    auto res = set->find(key);
    DoNotOptimize(res);
  });
}

// Measures the time it takes to `insert` an existent element.
//
//   assert(!set.insert(key).second);
template <template <class...> class SetT, size_t kValueSizeT>
static void BM_SWISSMAP_InsertHit_Cold(benchmark::State& state) {
  using Set = SetT<Value<kValueSizeT>, Hash, Eq>;
  return LookupHit_Cold<SetT, kValueSizeT>(state, [](Set* set, uint32_t key) {
    DoNotOptimize(set);
    DoNotOptimize(key);
    auto res = set->insert(key);
    DoNotOptimize(res);
  });
}

// Measures the time it takes to iterate over a set and read its every element.
// The reported time is per element. In other words, the pseudo code below
// counts as `set.size()` iterations.
//
//   for (const auto& elem : set) {
//     Read(elem);
//   }
template <template <class...> class SetT, size_t kValueSizeT>
static void BM_SWISSMAP_Iterate_Cold(benchmark::State& state) {
  using Set = SetT<Value<kValueSizeT>, Hash, Eq>;

  // The larger this value, the colder the benchmark and the longer it takes
  // to run.
  static constexpr size_t kMinTotalBytes = 128 << 20;
  static constexpr size_t kStride = 16;

  auto& sc = SetsCache<Set>::GetInstance();
  auto& sets = sc.GetGeneratedSets(state.range(0), kMinTotalBytes / kValueSizeT,
                                   static_cast<Density>(state.range(1)));

  // `sets.back()` has the minimum size.
  const size_t num_strides = sets.back().size() / kStride;
  assert(num_strides > 0);

  size_t total_num_sets = sets.size();
  std::vector<std::vector<typename Set::const_iterator>> set_iterators;
  set_iterators.reserve(total_num_sets);

  alignas(Value<kValueSizeT>) char data[kValueSizeT];

  while (true) {
    set_iterators.clear();
    // This construction ensures cold setup for each of the generated sets.
    for (const Set& set : sets) {
      auto it = set.begin();
      std::vector<typename Set::const_iterator> iters;
      iters.reserve(num_strides);
      for (size_t i = 0; i != num_strides; ++i) {
        iters.push_back(it);
        std::advance(it, kStride);
      }
      set_iterators.push_back(std::move(iters));
    }
    for (size_t i = 0; i != kStride; ++i) {
      for (size_t j = 0; j != num_strides; ++j) {
        if (!state.KeepRunningBatch(total_num_sets)) return;
        // Iterate over sets in the inner loop to reduce caching and ensure cold
        // environment.
        for (size_t k = 0; k != total_num_sets; ++k) {
          std::vector<typename Set::const_iterator>& curr_set_iterators =
              set_iterators[k];
          auto& iter = curr_set_iterators[j];
          memcpy(data, &*iter, kValueSizeT);
          DoNotOptimize(data);
          ++iter;
        }
      }
    }
  }
}

// Microbenchmarks below exercise behavior in pathological conditions.

// Measures the time it takes to `erase` an existent element and then `insert`
// a new element. The element is re-inserted immediately after erase to
// prevent sets from shrinking. Newly inserted element is different from
// existent, to ensure tombstones are created by implementations that use
// them.
//
// Depending on the set implementation, erased elements may create tombstones
// which affect performance on insertion and frequency of rehashing, which is
// what this microbenchmark is capturing.
//
// Only operates on low density hashset. It may in the future be extended to
// also run for high density.
//
//   assert(set.erase(key1));
//   assert(set.insert(key2).second);
template <template <class...> class SetT, size_t kValueSizeT>
static void BM_SWISSMAP_EraseInsert_Cold(benchmark::State& state) {
  using Set = SetT<Value<kValueSizeT>, Hash, Eq>;

  // The larger this value, the colder the benchmark and the longer it takes
  // to run.
  static constexpr size_t kMinTotalBytes = 128 << 20;

  auto& sc = SetsCache<Set>::GetInstance();
  auto& sets = sc.GetGeneratedSets(state.range(0), kMinTotalBytes / kValueSizeT,
                                   Density::kMin);
  auto& keys = sc.GetExtendedKeys(sets);
  const size_t largest_set_size = GetLargestSetSize(sets);

  while (true) {
    // We create a copy of 'sets' so that the condition that existent elements
    // are erased holds in every iteration of the outer loop.
    std::vector<Set> sets_copy = sets;
    for (size_t i = 0; i != largest_set_size; ++i) {
      // Iterate over sets in the inner loop to reduce caching and ensure cold
      // environment.
      if (!state.KeepRunningBatch(sets_copy.size())) return;
      for (size_t j = 0; j != sets_copy.size(); ++j) {
        Set& curr_set = sets_copy[j];
        // skip over out-of-bounds access for smaller sets
        if (i >= curr_set.size()) continue;
        auto erase_result = curr_set.erase(keys[j][i]);
        DoNotOptimize(erase_result);
        auto insert_result = curr_set.insert(keys[j][i + curr_set.size()]);
        DoNotOptimize(insert_result);
      }
    }
  }
}

// Measures the time it takes to `clear` a set and then `insert` the same
// elements in the order they were in the set. The reported time is per
// element. In other words, the pseudo code below counts as N iterations.
//
//   set.clear();
//   set.insert(key1);
//   ...
//   set.insert(keyN);
template <template <class...> class SetT, size_t kValueSizeT>
static void BM_SWISSMAP_InsertManyOrdered_Cold(benchmark::State& state) {
  using Set = SetT<Value<kValueSizeT>, Hash, Eq>;

  // The larger this value, the colder the benchmark and the longer it takes
  // to run.
  static constexpr size_t kMinTotalBytes = 128 << 20;

  auto& sc = SetsCache<Set>::GetInstance();
  auto& cached_sets =
      sc.GetGeneratedSets(state.range(0), kMinTotalBytes / kValueSizeT,
                          static_cast<Density>(state.range(1)));
  auto& keys = sc.GetTransposedKeys(cached_sets);
  auto& n_sets_of_size = sc.GetNumSetsOfSize(cached_sets);

  // create a copy because 'sets' is modified in the loop below
  auto sets = cached_sets;
  size_t largest_set_size = GetLargestSetSize(sets);

  while (true) {
    for (Set& set : sets) {
      set.erase(set.begin(), set.end());
    }
    for (size_t i = 0; i != largest_set_size; ++i) {
      if (!state.KeepRunningBatch(n_sets_of_size[i + 1])) return;
      for (size_t j = 0; j < n_sets_of_size[i + 1]; ++j) {
        auto insert_result = sets[j].insert(keys[i * sets.size() + j]);
        DoNotOptimize(insert_result);
      }
    }
  }
}

// Measures the time it takes to `clear` a set and then `insert` the same
// elements back in random order. The reported time is per element. In other
// words, the pseudo code below counts as N iterations.
//
//   set.clear();
//   set.insert(key1);
//   ...
//   set.insert(keyN);
template <template <class...> class SetT, size_t kValueSizeT>
static void BM_SWISSMAP_InsertManyUnordered_Cold(benchmark::State& state) {
  using Set = SetT<Value<kValueSizeT>, Hash, Eq>;

  // The larger this value, the colder the benchmark and the longer it takes
  // to run.
  static constexpr size_t kMinTotalBytes = 128 << 20;

  auto& sc = SetsCache<Set>::GetInstance();
  auto& cached_sets =
      sc.GetGeneratedSets(state.range(0), kMinTotalBytes / kValueSizeT,
                          static_cast<Density>(state.range(1)));
  auto& keys = sc.GetTransposedRandomizedKeys(cached_sets);
  auto& n_sets_of_size = sc.GetNumSetsOfSize(cached_sets);

  // create a copy because 'sets' is modified in the loop below
  auto sets = cached_sets;
  size_t largest_set_size = GetLargestSetSize(sets);

  while (true) {
    for (Set& set : sets) {
      set.erase(set.begin(), set.end());
    }
    for (size_t i = 0; i != largest_set_size; ++i) {
      if (!state.KeepRunningBatch(n_sets_of_size[i + 1])) return;
      for (size_t j = 0; j < n_sets_of_size[i + 1]; ++j) {
        auto insert_result = sets[j].insert(keys[i * sets.size() + j]);
        DoNotOptimize(insert_result);
      }
    }
  }
}

namespace {

// Registers all cold benchmarks for `(SetT, kValueSizeT)`, grouped by
// `(kMinTotalBytes bucket, set_size, density)`.
template <template <class...> class SetT, size_t kValueSizeT>
void RegisterColdBenchmarksForSet() {
  static constexpr std::array<int64_t, 7> kSetSizes = {
      16, 64, 512, 4096, 32768, 262144, 1048576};
  constexpr bool kIsDefaultInsertMissSet =
      std::is_same_v<SetT<Value<kValueSizeT>, Hash, Eq>,
                     absl::flat_hash_set<Value<64>, Hash, Eq>>;

  // Benchmarks using kMinTotalBytes = 256 MiB.
  for (int64_t set_size : kSetSizes) {
    for (Density density : {Density::kMin, Density::kMax}) {
      RegisterSwissmapBenchmark<SetT, kValueSizeT>(
          "BM_SWISSMAP_FindMiss_Cold",
          BM_SWISSMAP_FindMiss_Cold<SetT, kValueSizeT>, set_size, density);
      RegisterSwissmapBenchmark<SetT, kValueSizeT>(
          "BM_SWISSMAP_InsertMiss_Cold",
          BM_SWISSMAP_InsertMiss_Cold<SetT, kValueSizeT>, set_size, density);
      benchmark::Benchmark* insert_miss =
          RegisterSwissmapBenchmark<SetT, kValueSizeT>(
              "BM_SWISSMAP_InsertMiss",
              BM_SWISSMAP_InsertMiss<SetT, kValueSizeT>, set_size, density);
      if (UseExplicitIterationCounts() && kIsDefaultInsertMissSet &&
          set_size == 64 && density == Density::kMin) {
        insert_miss->Iterations(kDefaultColdBenchmarkIterations);
      }
      RegisterSwissmapBenchmark<SetT, kValueSizeT>(
          "BM_SWISSMAP_FindHit_Cold",
          BM_SWISSMAP_FindHit_Cold<SetT, kValueSizeT>, set_size, density);
      RegisterSwissmapBenchmark<SetT, kValueSizeT>(
          "BM_SWISSMAP_InsertHit_Cold",
          BM_SWISSMAP_InsertHit_Cold<SetT, kValueSizeT>, set_size, density);
    }
  }

  // Benchmarks using kMinTotalBytes = 128 MiB.
  for (int64_t set_size : kSetSizes) {
    for (Density density : {Density::kMin, Density::kMax}) {
      RegisterSwissmapBenchmark<SetT, kValueSizeT>(
          "BM_SWISSMAP_Iterate_Cold",
          BM_SWISSMAP_Iterate_Cold<SetT, kValueSizeT>, set_size, density);
      // `BM_SWISSMAP_EraseInsert_Cold` always uses `Density::kMin`, so register
      // it alongside the `kMin` 128 MiB benchmarks to share their cache entry.
      if (density == Density::kMin) {
        benchmark::RegisterBenchmark(
            FormatSwissmapBenchmarkName<SetT, kValueSizeT>(
                "BM_SWISSMAP_EraseInsert_Cold"),
            BM_SWISSMAP_EraseInsert_Cold<SetT, kValueSizeT>)
            ->ArgNames({"set_size"})
            ->Arg(set_size);
      }
      RegisterSwissmapBenchmark<SetT, kValueSizeT>(
          "BM_SWISSMAP_InsertManyOrdered_Cold",
          BM_SWISSMAP_InsertManyOrdered_Cold<SetT, kValueSizeT>, set_size,
          density);
      RegisterSwissmapBenchmark<SetT, kValueSizeT>(
          "BM_SWISSMAP_InsertManyUnordered_Cold",
          BM_SWISSMAP_InsertManyUnordered_Cold<SetT, kValueSizeT>, set_size,
          density);
    }
  }
}

}  // namespace

// Registers cold benchmarks grouped by `(SetT, kValueSizeT, kMinTotalBytes
// bucket, set_size, density)` so benchmarks sharing a `SetsCache` entry run
// back-to-back.
void RegisterColdBenchmarks() {
  RegisterColdBenchmarksForSet<absl::flat_hash_set, /*kValueSizeT=*/4>();
  RegisterColdBenchmarksForSet<absl::node_hash_set, /*kValueSizeT=*/4>();
  RegisterColdBenchmarksForSet<absl::flat_hash_set, /*kValueSizeT=*/64>();
  RegisterColdBenchmarksForSet<absl::node_hash_set, /*kValueSizeT=*/64>();
}

class ColdBenchmarkRegisterer {
 public:
  ColdBenchmarkRegisterer() {
    DynamicRegistrar::Get()->AddCallback(RegisterColdBenchmarks);
    DynamicRegistrar::Get()->AddDefaultFilter(
        "BM_SWISSMAP_InsertMiss<.*::absl::flat_hash_set.*64.*set_size:64.*"
        "density:0");
  }
};

ColdBenchmarkRegisterer cbr;

}  // namespace fleetbench
