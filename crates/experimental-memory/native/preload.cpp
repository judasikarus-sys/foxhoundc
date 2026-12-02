#include "preload.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <cstdlib>
#include <list>
#include <memory>
#include <mutex>
#include <cstdlib>
#include <unordered_map>
#include <vector>
#if defined(__GNUC__) && defined(__x86_64__) && !defined(FOX_DETILE_DISABLE_AVX2)
#include <immintrin.h>
#define FOX_DETILE_AVX2 1
#endif

extern "C" uint64_t fox_preload_limit(uint32_t depth, uint32_t host_pressure,
    uint32_t gpu_room, uint32_t urgent)
{
    constexpr uint64_t mib = 1ull << 20;
    if (host_pressure || !gpu_room) {
        return urgent ? 16 * mib : 0;
    }
    if (depth >= 64) {
        return urgent ? 48 * mib : 24 * mib;
    }
    return (urgent ? 96 : 80) * mib;
}

extern "C" uint32_t fox_preload_workers(uint32_t processors, uint32_t requested)
{
    const auto capacity = processors > 2 ? processors - 2 : 1u;
    return std::min(requested ? requested : 8u, capacity);
}

extern "C" uint64_t fox_preload_charge(uint64_t source, uint64_t staging)
{
    return std::max<uint64_t>(256u << 10,
        source > UINT64_MAX - staging ? UINT64_MAX : source + staging);
}

namespace {
constexpr uint64_t detile_budget = 64ull << 20;
std::atomic<uint64_t> detile_bytes{};
}

struct fox_detile_plan {
    struct Run {
        uint64_t source;
        uint64_t bytes;
    };
    std::vector<uint64_t> rows;
    std::vector<Run> runs;
    std::vector<uint32_t> columns;
    Run tail{};
    bool contiguous;
    uint64_t pitch;
    uint64_t source_need;
    uint64_t destination_need;
    uint64_t chunk;
    uint64_t charge = 0;

    ~fox_detile_plan() { detile_bytes.fetch_sub(charge, std::memory_order_relaxed); }
};

extern "C" fox_detile_plan *fox_detile_create_v1(const uint64_t *rows,
    uint32_t row_count, const uint64_t *runs, uint32_t run_count, uint64_t pitch)
{
    if (!rows || !runs || row_count == 0 || run_count == 0 ||
        row_count > 16384 || run_count > 16384 || pitch > SIZE_MAX) {
        return nullptr;
    }
    try {
        uint64_t row_bytes = 0;
        uint64_t source_end = 0;
        auto chunk = runs[1];
        for (uint32_t i = 0; i < run_count; ++i) {
            const auto source = runs[2 * i];
            const auto len = runs[2 * i + 1];
            if (len == 0 || len > pitch - row_bytes || source > SIZE_MAX - len) {
                return nullptr;
            }
            if (i + 1 < run_count && len != chunk) {
                chunk = 0;
            }
            row_bytes += len;
            source_end = std::max(source_end, source + len);
        }
        const auto last_row = *std::max_element(rows, rows + row_count);
        if (last_row > SIZE_MAX - source_end ||
            (row_count - 1) > (SIZE_MAX - row_bytes) / pitch) {
            return nullptr;
        }
        const bool fixed = run_count > 1 && source_end <= UINT32_MAX &&
            (chunk == 4 || chunk == 8 || chunk == 16 || chunk == 32);
        const bool short_tail = fixed && runs[2 * run_count - 1] != chunk;
        const auto count = run_count - short_tail;
        auto plan = std::make_unique<fox_detile_plan>();
        const auto charge = sizeof(fox_detile_plan) + row_count * sizeof(uint64_t) +
            (fixed ? count * sizeof(uint32_t) : run_count * sizeof(fox_detile_plan::Run));
        auto used = detile_bytes.load(std::memory_order_relaxed);
        do {
            if (charge > detile_budget - used) {
                return nullptr;
            }
        } while (!detile_bytes.compare_exchange_weak(used, used + charge,
            std::memory_order_relaxed));
        plan->charge = charge;
        plan->chunk = fixed ? chunk : 0;
        if (fixed) {
            plan->columns.reserve(count);
            for (uint32_t i = 0; i < count; ++i) {
                plan->columns.push_back(static_cast<uint32_t>(runs[i * 2]));
            }
            if (short_tail) {
                plan->tail = {runs[count * 2], runs[count * 2 + 1]};
            }
        } else {
            plan->runs.reserve(run_count);
            for (uint32_t i = 0; i < run_count; ++i) {
                plan->runs.push_back({runs[i * 2], runs[i * 2 + 1]});
            }
        }
        plan->rows.assign(rows, rows + row_count);
        plan->pitch = pitch;
        plan->source_need = last_row + source_end;
        plan->destination_need = (row_count - 1) * pitch + row_bytes;
        plan->contiguous = run_count == 1 && pitch == row_bytes &&
            plan->source_need - rows[0] - runs[0] == plan->destination_need;
        if (plan->contiguous) {
            for (uint32_t y = 1; y < row_count; ++y) {
                if (rows[y] != rows[0] + y * pitch) {
                    plan->contiguous = false;
                    break;
                }
            }
        }
        return plan.release();
    } catch (...) {
        return nullptr;
    }
}

template <size_t Chunk, class Copy>
#ifdef FOX_DETILE_AVX2
__attribute__((always_inline))
#endif
static inline void detile_fixed(const fox_detile_plan &plan, const uint8_t *source,
    uint8_t *destination, Copy copy)
{
    const auto *columns = plan.columns.data();
    const size_t count = plan.columns.size();
    size_t y = 0;
    // Share column loads across adjacent rows for wide, small-chunk copies.
    // Smaller rows and the 32-byte kernel benchmark better one row at a time.
    if constexpr (Chunk < 32) {
        if (count * Chunk >= 8192) {
            for (; y + 1 < plan.rows.size(); y += 2) {
                const auto *row0 = source + plan.rows[y];
                const auto *row1 = source + plan.rows[y + 1];
                auto *out0 = destination + y * plan.pitch;
                auto *out1 = out0 + plan.pitch;
                auto both = [&](size_t i) {
                    const auto column = columns[i];
                    copy(out0 + i * Chunk, row0 + column);
                    copy(out1 + i * Chunk, row1 + column);
                };
                size_t i = 0;
                for (; i + 4 <= count; i += 4) {
                    both(i + 0);
                    both(i + 1);
                    both(i + 2);
                    both(i + 3);
                }
                for (; i < count; ++i) {
                    both(i);
                }
                if (plan.tail.bytes) {
                    std::memcpy(out0 + i * Chunk, row0 + plan.tail.source, plan.tail.bytes);
                    std::memcpy(out1 + i * Chunk, row1 + plan.tail.source, plan.tail.bytes);
                }
            }
        }
    }
    for (; y < plan.rows.size(); ++y) {
        const auto *row = source + plan.rows[y];
        auto *out = destination + y * plan.pitch;
        size_t i = 0;
        for (; i + 4 <= count; i += 4) {
            copy(out + (i + 0) * Chunk, row + columns[i + 0]);
            copy(out + (i + 1) * Chunk, row + columns[i + 1]);
            copy(out + (i + 2) * Chunk, row + columns[i + 2]);
            copy(out + (i + 3) * Chunk, row + columns[i + 3]);
        }
        for (; i < count; ++i) {
            copy(out + i * Chunk, row + columns[i]);
        }
        if (plan.tail.bytes) {
            std::memcpy(out + i * Chunk, row + plan.tail.source, plan.tail.bytes);
        }
    }
}

template <size_t Chunk>
static void detile_portable(const fox_detile_plan &plan, const uint8_t *source, uint8_t *destination)
{
    detile_fixed<Chunk>(plan, source, destination,
        [](uint8_t *out, const uint8_t *in) { std::memcpy(out, in, Chunk); });
}

#ifdef FOX_DETILE_AVX2
__attribute__((target("avx2")))
static void detile_avx2(const fox_detile_plan &plan, const uint8_t *source, uint8_t *destination)
{
    detile_fixed<32>(plan, source, destination,
        [](uint8_t *out, const uint8_t *in) __attribute__((target("avx2"))) {
            _mm256_storeu_si256(reinterpret_cast<__m256i *>(out),
                _mm256_loadu_si256(reinterpret_cast<const __m256i *>(in)));
        });
}
#endif

static void detile_variable(const fox_detile_plan &plan, const uint8_t *source, uint8_t *destination)
{
    if (plan.contiguous) {
        std::memcpy(destination, source + plan.rows[0] + plan.runs[0].source, plan.destination_need);
        return;
    }
    for (size_t y = 0; y < plan.rows.size(); ++y) {
        const auto *row = source + plan.rows[y];
        auto *out = destination + y * plan.pitch;
        for (const auto &run : plan.runs) {
            std::memcpy(out, row + run.source, run.bytes);
            out += run.bytes;
        }
    }
}

extern "C" int32_t fox_detile_execute_v1(const fox_detile_plan *plan,
    const uint8_t *source, uint64_t source_len, uint8_t *destination, uint64_t destination_len)
{
    if (!plan || !source || !destination ||
        source_len < plan->source_need || destination_len < plan->destination_need) {
        return 1;
    }
    switch (plan->chunk) {
        case 4: detile_portable<4>(*plan, source, destination); break;
        case 8: detile_portable<8>(*plan, source, destination); break;
        case 16: detile_portable<16>(*plan, source, destination); break;
        case 32:
#ifdef FOX_DETILE_AVX2
            if (__builtin_cpu_supports("avx2")) {
                detile_avx2(*plan, source, destination);
                break;
            }
#endif
            detile_portable<32>(*plan, source, destination);
            break;
        default: detile_variable(*plan, source, destination); break;
    }
    return 0;
}

extern "C" void fox_detile_destroy_v1(fox_detile_plan *plan)
{
    delete plan;
}

namespace {
using TextureKey = std::array<uint8_t, 32>;
constexpr uint64_t texture_ram_max = 16ull << 30;
constexpr uint32_t texture_payload_max = 2u << 20;
constexpr uint64_t texture_entry_overhead = 256;

struct TextureKeyHash {
    size_t operator()(const TextureKey &key) const noexcept {
        size_t hash;
        std::memcpy(&hash, key.data(), sizeof(hash));
        return hash;
    }
};
}

#ifdef FOX_TEXTURE_FORTRAN
extern "C" {
void *fox_fram_create_v1(int32_t);
void fox_fram_destroy_v1(void *);
int32_t fox_fram_request_v1(void *, const uint8_t *, const void *, int32_t, int64_t, int32_t);
int32_t fox_fram_read_batch_v1(void *, const fox_texture_ram_read_request *, int32_t, int64_t, uint8_t *);
void fox_fram_stats_v1(void *, uint64_t *);
}
#endif

struct fox_texture_ram {
#ifdef FOX_TEXTURE_FORTRAN
    void *fortran = nullptr;
#endif
    struct Entry {
        TextureKey key;
        std::unique_ptr<uint8_t[]> data;
        uint32_t size;
    };
    std::mutex lock;
    std::list<Entry> recent;
    std::unordered_map<TextureKey, std::list<Entry>::iterator, TextureKeyHash> index;
    uint64_t bytes = 0, hits = 0, misses = 0, evicted = 0, refused = 0;

    void trim(uint64_t budget) {
        while (bytes > budget) {
            const auto &last = recent.back();
            bytes -= last.size + texture_entry_overhead;
            index.erase(last.key);
            recent.pop_back();
            ++evicted;
        }
        if (budget == 0 && recent.empty()) {
            decltype(index) empty;
            index.swap(empty);
        }
    }
};

extern "C" fox_texture_ram *fox_texture_ram_create_v1()
{
    try {
        auto cache = std::make_unique<fox_texture_ram>();

#ifdef FOX_TEXTURE_FORTRAN
        const char *backend = std::getenv("VICTORY_RAM_BACKEND");

        if (backend && std::strcmp(backend, "FORTRAN") == 0) {
            const char *policy = std::getenv("VICTORY_RAM_POLICY");

            cache->fortran = fox_fram_create_v1(
                policy && std::strcmp(policy, "ADAPTIVE") == 0
            );
        }
#endif
        std::fprintf(
            stderr,
            "[FOXHOUNDC] Active texture RAM backend: %s\n",
            fox_texture_ram_backend_v1(cache.get())
                ? "FORTRAN"
                : "REFERENCE"
        );

        return cache.release();

    } catch (...) {
        return nullptr;
    }
}
extern "C" void fox_texture_ram_destroy_v1(fox_texture_ram *cache)
{
#ifdef FOX_TEXTURE_FORTRAN
    if (cache && cache->fortran) fox_fram_destroy_v1(cache->fortran);
#endif
    delete cache;
}

extern "C" uint32_t fox_texture_ram_backend_v1(const fox_texture_ram *cache)
{
#ifdef FOX_TEXTURE_FORTRAN
    return cache && cache->fortran;
#else
    (void)cache;
    return 0;
#endif
}

static int32_t texture_ram_read_locked(fox_texture_ram *cache, const uint8_t *key,
    uint8_t *output, uint32_t size, uint64_t budget)
{
    if (!key || !output || !size || size > texture_payload_max) return 0;
#ifdef FOX_TEXTURE_FORTRAN
    if (cache->fortran) return fox_fram_request_v1(cache->fortran, key, output, size,
        std::min(budget, texture_ram_max), 0);
#endif
    cache->trim(std::min(budget, texture_ram_max));
    TextureKey identity;
    std::memcpy(identity.data(), key, identity.size());
    const auto found = cache->index.find(identity);
    if (found == cache->index.end() || found->second->size != size) {
        ++cache->misses;
        return 0;
    }
    cache->recent.splice(cache->recent.begin(), cache->recent, found->second);
    std::memcpy(output, found->second->data.get(), size);
    ++cache->hits;
    return 1;
}

extern "C" int32_t fox_texture_ram_read_v1(fox_texture_ram *cache, const uint8_t *key,
    uint8_t *output, uint32_t size, uint64_t budget)
{
    if (!cache) return 0;
    try {
        const std::lock_guard guard(cache->lock);
        return texture_ram_read_locked(cache, key, output, size, budget);
    } catch (...) { return 0; }
}

extern "C" uint32_t fox_texture_ram_read_batch_v1(fox_texture_ram *cache,
    const fox_texture_ram_read_request *requests, uint32_t count, uint64_t budget, uint8_t *statuses)
{
    if (!cache || !requests || !statuses || count > 256) return 0;
    std::fill_n(statuses, count, uint8_t{0});
    uint32_t hits = 0;
    try {
        const std::lock_guard guard(cache->lock);
#ifdef FOX_TEXTURE_FORTRAN
        if (cache->fortran) return fox_fram_read_batch_v1(cache->fortran, requests, count,
            std::min(budget, texture_ram_max), statuses);
#endif
        for (uint32_t i = 0; i < count; ++i) {
            const auto &request = requests[i];
            statuses[i] = texture_ram_read_locked(cache, request.key, request.output,
                request.size, budget);
            hits += statuses[i];
        }
    } catch (...) {}
    return hits;
}

extern "C" int32_t fox_texture_ram_write_v1(fox_texture_ram *cache, const uint8_t *key,
    const uint8_t *input, uint32_t size, uint64_t budget)
{
    if (!cache || !key || !input || !size || size > texture_payload_max) return 0;
    try {
        const std::lock_guard guard(cache->lock);
        budget = std::min(budget, texture_ram_max);
#ifdef FOX_TEXTURE_FORTRAN
        if (cache->fortran) return fox_fram_request_v1(cache->fortran, key, input, size, budget, 1);
#endif
        cache->trim(budget);
        TextureKey identity;
        std::memcpy(identity.data(), key, identity.size());
        const auto existing = cache->index.find(identity);
        if (existing != cache->index.end()) return existing->second->size == size;
        const auto charge = texture_entry_overhead + size;
        if (charge > budget) {
            ++cache->refused;
            return 0;
        }
        cache->trim(budget - charge);
        auto data = std::make_unique_for_overwrite<uint8_t[]>(size);
        std::memcpy(data.get(), input, size);
        cache->recent.push_front({identity, std::move(data), size});
        try {
            cache->index.emplace(identity, cache->recent.begin());
        } catch (...) {
            cache->recent.pop_front();
            throw;
        }
        cache->bytes += charge;
        return 1;
    } catch (...) { return 0; }
}

extern "C" void fox_texture_ram_stats_v1(fox_texture_ram *cache, uint64_t *out)
{
    if (!cache || !out) return;
    try {
        const std::lock_guard guard(cache->lock);
#ifdef FOX_TEXTURE_FORTRAN
        if (cache->fortran) {
            fox_fram_stats_v1(cache->fortran, out);
            return;
        }
#endif
        const uint64_t values[] = {cache->bytes, cache->index.size(), cache->hits,
            cache->misses, cache->evicted, cache->refused};
        std::memcpy(out, values, sizeof(values));
    } catch (...) {}
}
