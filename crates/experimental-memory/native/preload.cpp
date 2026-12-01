#include "preload.h"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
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
