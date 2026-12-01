#include "bc7_entropy.h"
#include "bc7_residual.h"
#include "bc7_stats.h"
#include "cache_analytics.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

enum { count = 17 * 256 };

static int32_t base[count], encoded[count], precision[count], output[count];
typedef int32_t (*kernel)(int32_t, const int32_t *, const int32_t *,
    const int32_t *, int32_t *);

static int check(kernel run, const char *name)
{
    const clock_t start = clock();
    for (int repetition = 0; repetition < 10000; ++repetition) {
        if (run(count, base, encoded, precision, output) != 0) return 1;
    }
    const clock_t elapsed = clock() - start;
    for (int i = 0; i < count; ++i) {
        const int32_t residual = (encoded[i] & 1) ?
            -(encoded[i] / 2) - 1 : encoded[i] / 2;
        const int32_t step = 1 << (16 - precision[i]);
        const int32_t expected = ((base[i] / step + residual) * step) & 65535;
        if (output[i] != expected) return 1;
    }
    const int32_t original = output[0];
    precision[count - 1] = 17;
    const int32_t status = run(count, base, encoded, precision, output);
    precision[count - 1] = 16;
    if (status != 1 || output[0] != original) return 1;
    printf("%s: %.3f ms per million endpoints\n", name,
        100000.0 * elapsed / (CLOCKS_PER_SEC * (double)count));
    return 0;
}

static int check_worker_stats(void)
{
    fox_bc7_worker_stats stats = {0};
    fox_bc7_observe(NULL, 7, 32, -1);
    fox_bc7_observe(&stats, 10, 64, 0);
    fox_bc7_observe(&stats, 25, 32, -1);
    if (stats.calls != 2 || stats.failures != 1 ||
        stats.input_bytes != 35 || stats.scratch_peak != 64) return 1;

    stats.calls = UINT64_MAX;
    stats.failures = UINT64_MAX;
    stats.input_bytes = UINT64_MAX - 1;
    fox_bc7_observe(&stats, 5, UINT64_C(1) << 63, -1);
    if (stats.calls != 0 || stats.failures != 0 ||
        stats.input_bytes != 3 || stats.scratch_peak != (UINT64_C(1) << 63)) return 1;

    fox_bc7_observe(&stats, 0, UINT64_MAX, 0);
    fox_bc7_observe(&stats, 0, UINT64_MAX >> 1, 0);
    return stats.scratch_peak != UINT64_MAX;
}

static int check_demand(void)
{
    static double previous[count], observed[count], cpp[count], fortran[count];
    for (int i = 0; i < count; ++i) {
        previous[i] = i * 0.25;
        observed[i] = (i % 29) * 0.5;
    }
    typedef int32_t (*demand_kernel)(int32_t, double, const double *, const double *, double *);
    const demand_kernel kernels[] = {fox_demand_ema_cpp, fox_demand_ema_fortran};
    double *outputs[] = {cpp, fortran};
    for (int backend = 0; backend < 2; ++backend) {
        const demand_kernel run = kernels[backend];
        double *const out = outputs[backend];
        if (run(-1, 0.5, previous, observed, out) != 1 ||
            run(count, 2.0, previous, observed, out) != 1 ||
            run(count, 0.0, previous, observed, out) != 0) return 1;
        for (int i = 0; i < count; ++i) if (out[i] != previous[i]) return 1;
        if (run(count, 1.0, previous, observed, out) != 0) return 1;
        for (int i = 0; i < count; ++i) if (out[i] != observed[i]) return 1;
        const clock_t start = clock();
        for (int repeat = 0; repeat < 10000; ++repeat) {
            if (run(count, 0.25, previous, observed, out) != 0) return 1;
        }
        const clock_t elapsed = clock() - start;
        for (int i = 0; i < count; ++i) {
            if (out[i] != previous[i] * 0.75 + observed[i] * 0.25) return 1;
        }
        printf("%s: %.3f ms per million demand estimates\n", backend == 0 ? "C++" : "Fortran",
            100000.0 * elapsed / (CLOCKS_PER_SEC * (double)count));
    }
    return 0;
}

int main(void)
{
    for (int i = 0; i < count; ++i) {
        base[i] = (i * 4583 + 32711) & 65535;
        encoded[i] = i % 256;
        precision[i] = i / 256;
    }
    if (check(fox_bc7_residual_cpp, "C++") ||
        check(fox_bc7_residual_fortran, "Fortran")) return EXIT_FAILURE;

    if (check_worker_stats() || check_demand()) return EXIT_FAILURE;

    uint16_t models[128 * 9] = {0};
    uint8_t record[32];
    for (int model = 0; model < 128; ++model) {
        const int group = model / 16;
        for (int bucket = 0; bucket < group + 2; ++bucket) {
            models[model * 9 + bucket] = (uint16_t)(1u << (15 - group));
        }
    }
    if (fox_bc7_entropy(NULL, 0, models, 128 * 9, record, sizeof record) != 2)
        return EXIT_FAILURE;
    models[0] = 0;
    if (fox_bc7_entropy(NULL, 0, models, 128 * 9, record, sizeof record) != 1)
        return EXIT_FAILURE;
    return EXIT_SUCCESS;
}
