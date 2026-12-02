// SPDX-License-Identifier: AGPL-3.0-only
#include "preload.h"
#include <windows.h>
#include <psapi.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

using Clock = std::chrono::steady_clock;
using Key = std::array<uint8_t, 32>;
using Cache = std::unique_ptr<fox_texture_ram, decltype(&fox_texture_ram_destroy_v1)>;
constexpr uint64_t limit = 16ull << 30;
constexpr uint32_t sizes[] = {16384, 65536, 262144, 1048576, 2097152};

static void check(bool condition)
{
    if (!condition) {
        std::fputs("RAM cache correctness check failed\n", stderr);
        std::abort();
    }
}

static Key identity(uint32_t n)
{
    Key key{};
    const uint32_t hash = n * 2654435761u;
    std::memcpy(key.data(), &hash, sizeof(hash));
    std::memcpy(key.data() + 28, &n, sizeof(n));
    return key;
}

static Cache create(bool fortran)
{
    Cache cache(fox_texture_ram_create_v1(), fox_texture_ram_destroy_v1);
    check(cache && fox_texture_ram_backend_v1(cache.get()) == static_cast<uint32_t>(fortran));
    return cache;
}

static void correctness(bool fortran)
{
    auto cache = create(fortran);
    const Key a = identity(1);
    Key b = a;
    b.back() ^= 1;
    const Key c = identity(3);
    std::array<uint8_t, 64> payload{}, out{}, other{};
    for (size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<uint8_t>(i);
    constexpr uint64_t budget = 2 * (payload.size() + 256);
    check(!fox_texture_ram_read_v1(cache.get(), a.data(), out.data(), out.size(), budget));
    check(!fox_texture_ram_write_v1(cache.get(), a.data(), payload.data(), payload.size(), 1));
    check(fox_texture_ram_write_v1(cache.get(), a.data(), payload.data(), payload.size(), budget));
    check(fox_texture_ram_write_v1(cache.get(), b.data(), payload.data(), payload.size(), budget));
    fox_texture_ram_read_request batch[] = {
        {a.data(), out.data(), out.size()}, {nullptr, other.data(), other.size()},
        {b.data(), other.data(), other.size() - 1},
    };
    uint8_t statuses[3] = {};
    check(fox_texture_ram_read_batch_v1(cache.get(), batch, 3, budget, statuses) == 1);
    check(statuses[0] && !statuses[1] && !statuses[2] && out == payload);
    check(fox_texture_ram_write_v1(cache.get(), c.data(), payload.data(), payload.size(), budget));
    check(!fox_texture_ram_read_v1(cache.get(), b.data(), out.data(), out.size(), budget));
    check(fox_texture_ram_read_v1(cache.get(), a.data(), out.data(), out.size(), budget) && out == payload);
    check(!fox_texture_ram_read_v1(cache.get(), a.data(), out.data(), out.size(), 0));
    uint64_t stats[6]{};
    fox_texture_ram_stats_v1(cache.get(), stats);
    check(stats[0] == 0 && stats[1] == 0 && stats[2] == 2 && stats[4] == 3 && stats[5] == 1);

    std::vector<std::thread> writers;
    for (unsigned i = 0; i < 8; ++i) {
        writers.emplace_back([&] {
            check(fox_texture_ram_write_v1(cache.get(), a.data(), payload.data(), payload.size(), budget));
            std::array<uint8_t, 64> copy{};
            check(fox_texture_ram_read_v1(cache.get(), a.data(), copy.data(), copy.size(), budget) && copy == payload);
        });
    }
    for (auto &writer : writers) writer.join();
    fox_texture_ram_stats_v1(cache.get(), stats);
    check(stats[0] == budget / 2 && stats[1] == 1);

    if (fortran) {
        check(_putenv_s("VICTORY_RAM_POLICY", "ADAPTIVE") == 0);
        auto adaptive = create(true);
        check(_putenv_s("VICTORY_RAM_POLICY", "") == 0);
        check(fox_texture_ram_write_v1(adaptive.get(), a.data(), payload.data(), payload.size(), budget));
        check(fox_texture_ram_read_v1(adaptive.get(), a.data(), out.data(), out.size(), budget));
        check(fox_texture_ram_write_v1(adaptive.get(), b.data(), payload.data(), payload.size(), budget));
        check(fox_texture_ram_write_v1(adaptive.get(), c.data(), payload.data(), payload.size(), budget));
        check(!fox_texture_ram_read_v1(adaptive.get(), b.data(), out.data(), out.size(), budget));
        check(fox_texture_ram_read_v1(adaptive.get(), a.data(), out.data(), out.size(), budget) && out == payload);
    }
}

static uint64_t private_bytes()
{
    PROCESS_MEMORY_COUNTERS_EX info{};
    check(GetProcessMemoryInfo(GetCurrentProcess(),
        reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&info), sizeof(info)));
    return info.PrivateUsage;
}

int main(int argc, char **argv)
{
    if (argc != 6) return 2;
    const bool fortran = std::strcmp(argv[1], "reference") != 0;
    check(_putenv_s("VICTORY_RAM_BACKEND", fortran ? "FORTRAN" : "REFERENCE") == 0);
    check(_putenv_s("VICTORY_RAM_POLICY", "") == 0);
    correctness(fortran);
    const int size_index = std::atoi(argv[2]);
    const unsigned threads = static_cast<unsigned>(std::atoi(argv[3]));
    const unsigned repeat = static_cast<unsigned>(std::atoi(argv[4]));
    const unsigned hit_percent = static_cast<unsigned>(std::atoi(argv[5]));
    if (size_index < 0 || size_index >= 5 || !threads || threads > 8 ||
        (hit_percent != 50 && hit_percent != 75)) return 2;
    const auto size = sizes[size_index];
    constexpr unsigned entries = 32, operations = 256;
    std::vector<uint8_t> input(size);
    for (uint32_t i = 0; i < size; ++i) input[i] = static_cast<uint8_t>(i * 37 + i / 127);
    const auto before = private_bytes();
    auto cache = create(fortran);
    std::vector<uint8_t> output(size);
    const auto absent_start = Clock::now();
    for (unsigned i = 0; i < operations; ++i) {
        const auto key = identity(i);
        check(!fox_texture_ram_read_v1(cache.get(), key.data(), output.data(), size, limit));
    }
    const auto absent_ns = std::chrono::duration<double, std::nano>(Clock::now() - absent_start).count() / operations;
    const auto cold = Clock::now();
    for (unsigned i = 0; i < entries; ++i) {
        const auto key = identity(i);
        check(fox_texture_ram_write_v1(cache.get(), key.data(), input.data(), size, limit));
    }
    const auto cold_ns = std::chrono::duration<double, std::nano>(Clock::now() - cold).count() / entries;
    const auto resident = static_cast<int64_t>(private_bytes()) - static_cast<int64_t>(before) - size;
    std::atomic<unsigned> ready{};
    std::atomic<bool> go{};
    std::vector<std::thread> workers;
    for (unsigned tid = 0; tid < threads; ++tid) {
        workers.emplace_back([&, tid] {
            std::vector<uint8_t> output(size);
            ++ready;
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            for (unsigned i = 0; i < operations; ++i) {
                const bool expected = i % 4 < hit_percent / 25;
                const auto key = identity((i * 7 + tid * 13) % entries + (expected ? 0 : entries));
                const bool hit = fox_texture_ram_read_v1(cache.get(), key.data(), output.data(), size, limit);
                check(hit == expected);
                if (hit) check(output[i % size] == input[i % size]);
            }
            const auto key = identity(tid);
            check(fox_texture_ram_read_v1(cache.get(), key.data(), output.data(), size, limit) && output == input);
        });
    }
    while (ready != threads) std::this_thread::yield();
    const auto mixed = Clock::now();
    go.store(true, std::memory_order_release);
    for (auto &worker : workers) worker.join();
    const auto mixed_ns = std::chrono::duration<double, std::nano>(Clock::now() - mixed).count();
    const auto churn = Clock::now();
    const uint64_t churn_budget = entries * (size + 256ull);
    for (unsigned i = 0; i < operations; ++i) {
        const auto key = identity(entries + i);
        check(fox_texture_ram_write_v1(cache.get(), key.data(), input.data(), size, churn_budget));
    }
    const auto churn_ns = std::chrono::duration<double, std::nano>(Clock::now() - churn).count() / operations;
    uint64_t stats[6]{};
    fox_texture_ram_stats_v1(cache.get(), stats);
    check(stats[4] == operations && stats[1] == entries);
    const auto expected_hits = operations * hit_percent / 100;
    check(stats[3] == operations + threads * (operations - expected_hits) &&
        stats[2] == threads * (1 + expected_hits));
    const auto key = identity(entries + operations - 1);
    const auto warm = Clock::now();
    for (unsigned i = 0; i < operations; ++i)
        check(fox_texture_ram_read_v1(cache.get(), key.data(), output.data(), size, limit));
    const auto warm_ns = std::chrono::duration<double, std::nano>(Clock::now() - warm).count() / operations;
    check(output == input);
    std::printf("%s,%u,%u,%u,%u,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%lld,%llu,%llu\n",
        argv[1], size, threads, hit_percent, repeat, absent_ns, cold_ns, warm_ns,
        mixed_ns / (threads * operations), threads * operations * 1e9 / mixed_ns, churn_ns,
        static_cast<long long>(resident),
        static_cast<unsigned long long>(stats[0]), static_cast<unsigned long long>(stats[4]));
}
