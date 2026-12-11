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

#ifndef THIRD_PARTY_FLEETBENCH_SWISSMAP_SWISSMAP_BENCHMARK_H_
#define THIRD_PARTY_FLEETBENCH_SWISSMAP_SWISSMAP_BENCHMARK_H_

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/attributes.h"
#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/flat_hash_set.h"
#include "absl/container/node_hash_set.h"
#include "absl/log/check.h"
#include "absl/log/die_if_null.h"
#include "absl/random/random.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "benchmark/benchmark.h"
#include "fleetbench/common/common.h"

namespace fleetbench {

inline uint32_t RandomNonSpecial() {
  return absl::Uniform(GetRNG(), 0U, (1U << 31));
}

// The value isn't special and the second highest order bit is unset <=>
// the value never exists in the set.
inline uint32_t RandomExistent() { return RandomNonSpecial() | (1U << 30); }
inline uint32_t RandomNonexistent() { return RandomNonSpecial() & ~(1U << 30); }

enum class Density {
  kMin,  // minimum load factor
  kMax,  // maximum load factor
};

// Transposes the input 2D vector and concatenates the resulting elements. The
// input is not required to be a matrix - the elements of `input` can have
// different sizes, but `input.front()` is required to have the maximum size of
// all elements. The output will have size `input.size() * m.front().size()`. If
// not all elements of `input` have the same size, then any elements in the
// output corresponding to missing `T`s from the input are default constructed.
template <class T>
std::vector<T> Transpose(std::vector<std::vector<T>> input) {
  assert(!input.empty());
  std::vector<T> v(input.size() * input.front().size());
  for (size_t i = 0; i != input.size(); ++i) {
    assert(input[i].size() <= input[0].size());
    for (size_t j = 0; j != input[i].size(); ++j) {
      v[j * input.size() + i] = input[i][j];
    }
  }
  return v;
}

// Returns a set filled with random data with size at least min_size and either
// low or high load factor depending on the requested density. Calling this
// function multiple times with the same arguments can yield sets with different
// sizes and numbers of buckets. Their elements can also be different. The
// reason this function can result in sets with different sizes is that the
// capacities are not guaranteed to be the same for different sets of the same
// type (e.g. container can let allocator choose a good capacity based on
// current conditions), and this method makes the sizes depend on the
// capacities.
template <class Set>
Set GenerateSet(size_t min_size, Density density) {
  Set output;

  std::vector<uint32_t> unique_random_elements;
  unique_random_elements.reserve(min_size);

  // +2 is to ensure the final set size is at least min_size.
  auto target_set_size = (density == Density::kMax) ? min_size + 2 : min_size;

  // Fill up the set with random elements until it reaches the target size given
  // the density.
  while (output.size() < target_set_size) {
    uint32_t elem = RandomExistent();
    if (output.insert(elem).second) unique_random_elements.push_back(elem);
  }

  size_t bucket_count = output.bucket_count();
  // Add more random elements until bucket count increases. That means we are at
  // kMin density. For kMax density, reconstruct the set as it was just before
  // the bucket count increased.
  while (true) {
    uint32_t elem = RandomExistent();
    if (!output.insert(elem).second) continue;
    if (output.bucket_count() > bucket_count) {
      // bucket count change because of resizing. We use the before and after
      // states for the max and min density, respectively.
      if (density == Density::kMax) {
        // Reconstruct the set as it was just before the resize. Because
        // container capacity can vary slightly across instances (for example,
        // due to sampling metadata changing allocator-upgraded capacity),
        // retry reconstruction if it resizes early on the last few elements.
        const size_t resized_bucket_count = output.bucket_count();
        const size_t max_pre_resize_buckets =
            bucket_count + (resized_bucket_count - bucket_count) / 2;
        for (int attempt = 0; attempt < 8; ++attempt) {
          Set reconstructed;
          // Insert elements one by one without reserve for faithful
          // reconstruction.
          for (const uint32_t e : unique_random_elements) {
            reconstructed.insert(e);
          }
          if (reconstructed.bucket_count() <= max_pre_resize_buckets ||
              attempt == 7) {
            return reconstructed;
          }
        }
      }
      return output;
    }
    unique_random_elements.push_back(elem);
  }
}

// Generates several random sets with GenerateSet<Set>(min_size, density). The
// sum of the set sizes is at least min_total_size. Output is sorted by size in
// descending order.
template <class Set>
std::vector<Set> GenerateSets(size_t min_size, size_t min_total_size,
                              Density density) {
  Random::instance().Reset();
  size_t total_size = 0;
  std::vector<Set> generated_sets;
  generated_sets.reserve(min_total_size / min_size + 1);
  while (total_size < min_total_size) {
    Set set = GenerateSet<Set>(min_size, density);
    total_size += set.size();
    generated_sets.push_back(std::move(set));
  }
  // The motivation for sorting the output to be descending by size is for use
  // with `Transpose()`. When we want to do an operation on the i-th element of
  // each set, we can iterate over them in order and stop once we get to one
  // that has fewer than i elements - at which point, we know that the remaining
  // ones also have fewer than i elements.
  std::sort(generated_sets.begin(), generated_sets.end(),
            [](const Set& a, const Set& b) { return a.size() > b.size(); });
  return generated_sets;
}

namespace internal {

template <class Set>
inline constexpr bool kIsNodeHashSet = false;

template <class T, class HashT, class EqT, class AllocT>
inline constexpr bool
    kIsNodeHashSet<absl::node_hash_set<T, HashT, EqT, AllocT>> = true;

// Returns a unique address identifying `Set` without requiring RTTI.
template <class Set>
const void* TypeToken() {
  static constexpr char kToken = 0;
  return &kToken;
}

// Estimates heap storage (in bytes) for a single SwissTable set with the given
// `bucket_count` and `size`.
template <class Set>
size_t EstimateSetStorageBytes(size_t bucket_count, size_t size) {
  if constexpr (kIsNodeHashSet<Set>) {
    // Pointer slot + 1 control byte per bucket, plus per-node allocation
    // (minimum 1 word on 64-bit allocators).
    return bucket_count * (sizeof(void*) + 1) +
           size * std::max<size_t>(sizeof(typename Set::value_type),
                                   sizeof(void*));
  } else {
    // Inline value slot + 1 control byte per bucket.
    return bucket_count * (sizeof(typename Set::value_type) + 1);
  }
}

// Estimates the memory footprint (in bytes) of `sets`, including vector
// capacity, SwissTable bucket and control-byte storage, and per-node
// allocations for `absl::node_hash_set`.
template <class Set>
size_t EstimateSetsBytes(const std::vector<Set>& sets) {
  size_t bytes = sets.capacity() * sizeof(Set);
  for (const Set& set : sets) {
    bytes += EstimateSetStorageBytes<Set>(set.bucket_count(), set.size());
  }
  return bytes;
}

// Estimates the memory footprint (in bytes) of a set vector before generating
// it, used to pre-evict stale entries.
template <class Set>
size_t EstimateIncomingSetsBytes(size_t min_size, size_t min_total_size,
                                 Density density) {
  const size_t approx_elements = std::max(min_size, min_total_size);
  // Approximate bucket_count / size ratio: ~2.25 for kMin, ~1.15 for kMax.
  const size_t approx_buckets = density == Density::kMin
                                    ? (approx_elements * 9) / 4
                                    : (approx_elements * 23) / 20;
  return EstimateSetStorageBytes<Set>(approx_buckets, approx_elements);
}

// Estimates heap storage (in bytes) owned by a (possibly nested) vector.
template <class T>
size_t EstimateVectorBytes(const std::vector<T>& vec) {
  return vec.capacity() * sizeof(T);
}

template <class T>
size_t EstimateVectorBytes(const std::vector<std::vector<T>>& vec) {
  size_t bytes = vec.capacity() * sizeof(std::vector<T>);
  for (const std::vector<T>& inner : vec) {
    bytes += EstimateVectorBytes(inner);
  }
  return bytes;
}

}  // namespace internal

// Size-bounded LRU cache (by estimated bytes) shared across all SetsCache<Set>
// instantiations so that memory usage stays bounded when running all Swissmap
// benchmarks. Not thread-safe; intended for single-threaded benchmark setup.
class SharedSetsLruCache {
 public:
  // Default 4 GiB budget: holds multiple cold entries while keeping peak RSS
  // well within typical benchmark host memory limits (even when benchmarks make
  // a local copy of a cached vector).
  static constexpr size_t kDefaultMaxBytes = size_t{4} << 30;

  // Returns the process-wide shared LRU cache using `kDefaultMaxBytes`.
  static SharedSetsLruCache& GetInstance() {
    static absl::NoDestructor<SharedSetsLruCache> instance(kDefaultMaxBytes);
    return *instance;
  }

  // Creates a cache targeting at most `max_bytes` of estimated memory. A single
  // active entry larger than `max_bytes` is still retained until another entry
  // becomes active.
  explicit SharedSetsLruCache(size_t max_bytes) : max_bytes_(max_bytes) {}

  SharedSetsLruCache(const SharedSetsLruCache&) = delete;
  SharedSetsLruCache& operator=(const SharedSetsLruCache&) = delete;

  // Returns the sum of estimated bytes across resident entries. May exceed
  // `max_bytes` when a single active entry is larger than the budget.
  size_t current_bytes() const { return current_bytes_; }

  // Returns the number of currently cached entries.
  size_t entry_count() const { return lru_.size(); }

 private:
  template <class Set>
  friend class SetsCache;

  struct CacheKey {
    const void* set_type;
    size_t min_size;
    size_t min_total_size;
    Density density;

    friend bool operator==(const CacheKey& lhs, const CacheKey& rhs) {
      return lhs.set_type == rhs.set_type && lhs.min_size == rhs.min_size &&
             lhs.min_total_size == rhs.min_total_size &&
             lhs.density == rhs.density;
    }
  };

  struct EntryBase {
    explicit EntryBase(CacheKey entry_key) : key(entry_key) {}
    EntryBase(const EntryBase&) = delete;
    EntryBase& operator=(const EntryBase&) = delete;
    virtual ~EntryBase() = default;

    // Returns the address of the owned `std::vector<Set>`, used as an identity
    // key for derived-key lookups.
    virtual const void* sets_ptr() const = 0;

    CacheKey key;
    size_t estimated_bytes = 0;
    std::vector<std::vector<uint32_t>> keys;
    std::vector<uint32_t> non_existing_keys;
    std::vector<uint32_t> transposed_keys;
    std::vector<uint32_t> transposed_randomized_keys;
    std::vector<std::vector<uint32_t>> extended_keys;
    std::vector<size_t> num_sets_of_size;
  };

  template <class Set>
  struct Entry final : EntryBase {
    explicit Entry(CacheKey entry_key) : EntryBase(entry_key) {}

    const void* sets_ptr() const override { return &sets; }

    std::vector<Set> sets;
  };

  // Returns the cached vector for `(Set, min_size, min_total_size, density)`,
  // generating and caching it on a miss while enforcing `max_bytes_`.
  template <class Set>
  std::vector<Set>& GetOrCreate(size_t min_size, size_t min_total_size,
                                Density density) {
    const CacheKey key{internal::TypeToken<Set>(), min_size, min_total_size,
                       density};
    auto it = absl::c_find_if(lru_, [&](const std::unique_ptr<EntryBase>& e) {
      return e->key == key;
    });
    if (it != lru_.end()) {
      lru_.splice(lru_.begin(), lru_, it);
      return static_cast<Entry<Set>*>(it->get())->sets;
    }

    // Pre-evict before allocating the new entry to avoid a transient RSS spike.
    const size_t incoming_estimate = internal::EstimateIncomingSetsBytes<Set>(
        min_size, min_total_size, density);
    const size_t target_bytes =
        incoming_estimate < max_bytes_ ? max_bytes_ - incoming_estimate : 0;
    EvictUntil(target_bytes, /*keep_at_least=*/0);

    auto entry = std::make_unique<Entry<Set>>(key);
    Entry<Set>& entry_ref = *entry;
    entry_ref.sets = GenerateSets<Set>(min_size, min_total_size, density);
    entry_ref.estimated_bytes = internal::EstimateSetsBytes(entry_ref.sets);

    current_bytes_ += entry_ref.estimated_bytes;
    lru_.push_front(std::move(entry));

    // Never evict the just-inserted active entry.
    EvictUntil(max_bytes_, /*keep_at_least=*/1);
    return entry_ref.sets;
  }

  // Looks up the entry owning `sets_ptr`, promotes it to MRU, and lazily
  // populates `member` while pinning the active entry against eviction.
  // `sets_ptr` must point to a live vector returned by `GetOrCreate()` on this
  // cache instance.
  template <class Field, class PopulateFn>
  Field& GetOrPopulate(const void* sets_ptr, Field EntryBase::* member,
                       PopulateFn populate) {
    auto it = absl::c_find_if(lru_, [&](const std::unique_ptr<EntryBase>& e) {
      return e->sets_ptr() == sets_ptr;
    });
    CHECK(it != lru_.end())
        << "sets vector is not resident in SharedSetsLruCache";
    lru_.splice(lru_.begin(), lru_, it);
    EntryBase& entry = **it;
    Field& field = entry.*member;
    if (field.empty()) {
      populate(field);
      const size_t delta_bytes = internal::EstimateVectorBytes(field);
      entry.estimated_bytes += delta_bytes;
      current_bytes_ += delta_bytes;
      EvictUntil(max_bytes_, /*keep_at_least=*/1);
    }
    return field;
  }

  // Evicts least-recently-used entries until `current_bytes_ <= target_bytes`
  // or at most `keep_at_least` entries remain.
  void EvictUntil(size_t target_bytes, size_t keep_at_least) {
    while (current_bytes_ > target_bytes && lru_.size() > keep_at_least) {
      current_bytes_ -= lru_.back()->estimated_bytes;
      lru_.pop_back();
    }
  }

  // Ordered front = MRU, back = LRU. Resident entry count is tiny under the
  // byte budget, so a linear scan avoids maintaining secondary hash indexes.
  std::list<std::unique_ptr<EntryBase>> lru_;
  size_t current_bytes_ = 0;
  const size_t max_bytes_;
};

// Helper class to avoid performing the same initializations repeatedly.
// Backed by a `SharedSetsLruCache`, so references returned by all accessors
// remain valid only until the corresponding entry is evicted by the LRU.
// Derived-key accessors (`GetKeys`, `GetNonExistingKeys`, etc.) require `sets`
// to be a live reference currently resident in this cache.
template <class Set>
class SetsCache {
 public:
  static SetsCache<Set>& GetInstance() {
    static SetsCache<Set> instance(&SharedSetsLruCache::GetInstance());
    return instance;
  }

  // Does not take ownership of `shared_cache`, which must outlive this
  // `SetsCache`.
  explicit SetsCache(SharedSetsLruCache* absl_nonnull shared_cache
                         ABSL_ATTRIBUTE_LIFETIME_BOUND)
      : shared_cache_(*ABSL_DIE_IF_NULL(shared_cache)) {}

  SetsCache(const SetsCache&) = delete;
  SetsCache& operator=(const SetsCache&) = delete;

  // Caches calls to GenerateSets, i.e., for repeated calls with the same
  // parameters, the function will return a reference to the same vector of
  // generated sets (as long as the entry has not been evicted by the LRU).
  std::vector<Set>& GetGeneratedSets(size_t min_size, size_t min_total_size,
                                     Density density) {
    return shared_cache_.GetOrCreate<Set>(min_size, min_total_size, density);
  }

  // Returns a vector v such that v[i] is a vector containing the elements of
  // sets[i]. Note that 'sets' must not be modified between calls to this
  // function.
  std::vector<std::vector<uint32_t>>& GetKeys(std::vector<Set>& sets) {
    return shared_cache_.GetOrPopulate(
        &sets, &SharedSetsLruCache::EntryBase::keys,
        [&](std::vector<std::vector<uint32_t>>& keys) {
          keys.resize(sets.size());
          for (size_t i = 0; i != sets.size(); ++i) {
            keys[i] = ToVector(sets[i]);
          }
        });
  }

  // Returns a reference to a vector of keys that do not occur in 'sets'. Note
  // that 'sets' must not be modified between calls to this function.
  std::vector<uint32_t>& GetNonExistingKeys(std::vector<Set>& sets) {
    return shared_cache_.GetOrPopulate(
        &sets, &SharedSetsLruCache::EntryBase::non_existing_keys,
        [&](std::vector<uint32_t>& keys) {
          keys.resize(GetLargestSetSize(sets));
          for (uint32_t& key : keys) key = RandomNonexistent();
        });
  }

  // Returns a reference to a vector v obtained by calling Transpose() on
  // ToVectorRandomized(sets). Note that 'sets' must not be modified between
  // calls to this function.
  std::vector<uint32_t>& GetTransposedRandomizedKeys(std::vector<Set>& sets) {
    return shared_cache_.GetOrPopulate(
        &sets, &SharedSetsLruCache::EntryBase::transposed_randomized_keys,
        [&](std::vector<uint32_t>& keys) {
          // Transpose to ensure access is cold.
          keys = Transpose(ToVectorRandomized(sets));
        });
  }

  // Returns a reference to a vector obtained by transposing 'sets'. Note that
  // 'sets' must not be modified between calls to this function.
  std::vector<uint32_t>& GetTransposedKeys(std::vector<Set>& sets) {
    return shared_cache_.GetOrPopulate(
        &sets, &SharedSetsLruCache::EntryBase::transposed_keys,
        [&](std::vector<uint32_t>& keys) {
          std::vector<std::vector<uint32_t>> set_elements(sets.size());
          for (size_t i = 0; i != sets.size(); ++i) {
            set_elements[i] = ToVector(sets[i]);
          }
          keys = Transpose(std::move(set_elements));
        });
  }

  // Returns a reference to a vector v such that v[i] first contains the
  // elements of sets[i] (in random order), followed by a large number of
  // elements that do not occur in sets[i]. Note that 'sets' must not be
  // modified between calls to this function.
  std::vector<std::vector<uint32_t>>& GetExtendedKeys(std::vector<Set>& sets) {
    return shared_cache_.GetOrPopulate(
        &sets, &SharedSetsLruCache::EntryBase::extended_keys,
        [&](std::vector<std::vector<uint32_t>>& keys) {
          const size_t num_keys = 3 * GetLargestSetSize(sets);
          keys.resize(sets.size());
          for (size_t i = 0; i != sets.size(); ++i) {
            keys[i] = ToVector(sets[i]);
            std::shuffle(keys[i].begin(), keys[i].end(), GetRNG());
            absl::flat_hash_set<uint32_t> extra;
            keys[i].reserve(num_keys);
            while (keys[i].size() < num_keys) {
              uint32_t key = RandomExistent();
              // Generate a unique key that hasn't been inserted before.
              if (!sets[i].count(key) && extra.insert(key).second)
                keys[i].push_back(key);
            }
          }
        });
  }

  // Returns a vector v, such that v[i] contains the number of sets in the input
  // that have at least i elements. The input must be sorted by size in
  // descending order. Note that 'sets' must not be modified between calls to
  // this function.
  std::vector<size_t>& GetNumSetsOfSize(std::vector<Set>& sets) {
    return shared_cache_.GetOrPopulate(
        &sets, &SharedSetsLruCache::EntryBase::num_sets_of_size,
        [&](std::vector<size_t>& num_sets_of_size) {
          num_sets_of_size.resize(GetLargestSetSize(sets) + 1);
          for (size_t i = 0; i < num_sets_of_size.size(); ++i) {
            size_t j = 0;
            for (; j < sets.size() && i <= sets[j].size(); ++j) {
            }
            num_sets_of_size[i] = j;
          }
        });
  }

 private:
  SharedSetsLruCache& shared_cache_;
};

template <class Set>
std::vector<uint32_t> ToVector(const Set& set) {
  return std::vector<uint32_t>(set.begin(), set.end());
}

template <class Set>
std::vector<std::vector<uint32_t>> ToVectorRandomized(
    const std::vector<Set>& sets) {
  std::vector<std::vector<uint32_t>> output(sets.size());
  for (size_t i = 0; i != sets.size(); ++i) {
    std::vector<uint32_t> set_as_vector = ToVector(sets[i]);
    std::shuffle(set_as_vector.begin(), set_as_vector.end(), GetRNG());
    output[i] = std::move(set_as_vector);
  }
  return output;
}

// Returns the size of the largest set in the input. The input must be sorted by
// size in descending order.
template <class Set>
size_t GetLargestSetSize(const std::vector<Set>& sets) {
  return sets.front().size();
}

// Ballast provides additional padding of `kSize` to highlight hash set behavior
// during iteration when neighbor elements are pulled into cache line on access.
template <size_t kSize>
class Ballast {
  char ballast_[kSize];
};

// Ballast of zero ensures no padding in cache line between hash set elements.
template <>
class Ballast<0> {};

// Creates Value object with alignment requirement of 4 or 8, for value sizes
// 4 and 64 respectively. This is useful for benchmarking hashset behavior with
// and without additional padding when iterating, which results in neighbor
// elements getting pulled into the cache line. In other words, we benchmark for
// Value:
//
// struct {
//   uint32_t value_;
// }
// which has sizeof = 4, alignment = 4.
//
// AND
//
// struct {
//   uint32_t value_;
//   char data[60];
// }
// which has sizeof = 64, alignment = 8.
template <size_t kSize>
class alignas(kSize < 8 ? 4 : 8) Value : private Ballast<kSize - 4> {
 public:
  static_assert(kSize >= 4, "");
  Value(uint32_t value = 0) : value_(value) {}
  operator uint32_t() const { return value_; }

 private:
  uint32_t value_;
};

// Use a low cost hash function. The purpose of this benchmark is to focus on
// the implementations of the containers, not the quality or speed of their hash
// functions. `RandomExistent()` and `RandomNonexistent()` only randomize the
// low 30 bits of the keys (bits 30 and 31 are fixed), so shift those 30 random
// bits to the top of `size_t` instead of leaving the high bits constant.
struct Hash {
  size_t operator()(size_t x) const {
    return x ^ (x << (sizeof(size_t) * 8 - 30));
  }
};

struct Eq {
  bool operator()(uint32_t x, uint32_t y) const { return x == y; }
};

#define ADD_SWISSMAP_BENCHMARKS_TO_LIST(benchmarks, function, kValueSizeT) \
  benchmarks.push_back(REGISTER_BENCHMARK_TEMPLATE(                        \
      function, ::absl::flat_hash_set, kValueSizeT));                      \
  benchmarks.push_back(REGISTER_BENCHMARK_TEMPLATE(                        \
      function, ::absl::node_hash_set, kValueSizeT));

// Returns the stringified name of `SetT` used in registered benchmark names.
// The leading `::` matches `ADD_SWISSMAP_BENCHMARKS_TO_LIST` and existing
// benchmark filter regexes.
template <template <class...> class SetT>
constexpr absl::string_view GetSetTypeName() = delete;

template <>
constexpr absl::string_view GetSetTypeName<absl::flat_hash_set>() {
  return "::absl::flat_hash_set";
}

template <>
constexpr absl::string_view GetSetTypeName<absl::node_hash_set>() {
  return "::absl::node_hash_set";
}

// Formats a Swissmap benchmark name as `fn_name<SetT, kValueSizeT>`.
template <template <class...> class SetT, size_t kValueSizeT>
std::string FormatSwissmapBenchmarkName(absl::string_view fn_name) {
  return absl::StrCat(fn_name, "<", GetSetTypeName<SetT>(), ", ", kValueSizeT,
                      ">");
}

// Registers a single Swissmap benchmark named `fn_name<SetT, kValueSizeT>`
// parameterized by `(set_size, density)` and returns the registered benchmark.
template <template <class...> class SetT, size_t kValueSizeT>
benchmark::Benchmark* RegisterSwissmapBenchmark(absl::string_view fn_name,
                                                void (*fn)(benchmark::State&),
                                                int64_t set_size,
                                                Density density) {
  return benchmark::RegisterBenchmark(
             FormatSwissmapBenchmarkName<SetT, kValueSizeT>(fn_name), fn)
      ->ArgNames({"set_size", "density"})
      ->Args({set_size, static_cast<int64_t>(density)});
}

}  // namespace fleetbench

#endif  // THIRD_PARTY_FLEETBENCH_SWISSMAP_SWISSMAP_BENCHMARK_H_
