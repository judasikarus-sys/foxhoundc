#include "bc7_residual.h"
#include "cache_analytics.h"

#if defined(__GNUC__) && defined(__x86_64__)
#include <immintrin.h>

__attribute__((target("avx2")))
static int32_t reconstruct_vectors(int32_t count, const int32_t *base,
    const int32_t *encoded, const int32_t *precision, int32_t *output)
{
    const auto zero = _mm256_setzero_si256();
    const auto one = _mm256_set1_epi32(1);
    const auto low_bits = _mm256_set1_epi32(65535);
    int32_t i = 0;
    for (; count - i >= 8; i += 8) {
        const auto symbol = _mm256_and_si256(
            _mm256_loadu_si256(reinterpret_cast<const __m256i *>(encoded + i)),
            _mm256_set1_epi32(255));
        const auto sign = _mm256_sub_epi32(zero, _mm256_and_si256(symbol, one));
        const auto residual = _mm256_xor_si256(_mm256_srli_epi32(symbol, 1), sign);
        const auto shift = _mm256_sub_epi32(_mm256_set1_epi32(16),
            _mm256_loadu_si256(reinterpret_cast<const __m256i *>(precision + i)));
        const auto endpoint = _mm256_and_si256(_mm256_sllv_epi32(low_bits, shift),
            _mm256_loadu_si256(reinterpret_cast<const __m256i *>(base + i)));
        const auto result = _mm256_add_epi32(endpoint, _mm256_sllv_epi32(residual, shift));
        _mm256_storeu_si256(reinterpret_cast<__m256i *>(output + i),
            _mm256_and_si256(result, low_bits));
    }
    return i;
}
#endif

extern "C" int32_t fox_bc7_residual_cpp(int32_t count, const int32_t *base,
    const int32_t *encoded, const int32_t *precision, int32_t *output)
{
    if (count < 0) {
        return 1;
    }
    for (int32_t i = 0; i < count; ++i) {
        if (precision[i] < 0 || precision[i] > 16) {
            return 1;
        }
    }
    int32_t i = 0;
#if defined(__GNUC__) && defined(__x86_64__)
    if (count >= 8 && __builtin_cpu_supports("avx2")) {
        i = reconstruct_vectors(count, base, encoded, precision, output);
    }
#endif
    for (; i < count; ++i) {
        const auto symbol = static_cast<uint32_t>(encoded[i]) & 255u;
        const auto residual = (symbol >> 1) ^ (0u - (symbol & 1u));
        const auto shift = 16 - precision[i];
        const auto mask = 65535u << shift;
        const auto endpoint = static_cast<uint32_t>(base[i]) & mask;
        output[i] = static_cast<int32_t>((endpoint + (residual << shift)) & 65535u);
    }
    return 0;
}

extern "C" int32_t fox_demand_ema_cpp(int32_t count, double alpha,
    const double *previous, const double *observed, double *output)
{
    if (count < 0 || !(alpha >= 0.0 && alpha <= 1.0)) {
        return 1;
    }
    const auto history_weight = 1.0 - alpha;
    for (int32_t i = 0; i < count; ++i) {
        output[i] = history_weight * previous[i] + alpha * observed[i];
    }
    return 0;
}
