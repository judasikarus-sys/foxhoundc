#ifndef FOX_CACHE_ANALYTICS_H
#define FOX_CACHE_ANALYTICS_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Advisory moving demand estimate for independent resources. Each array
   contains count finite values. The output is disjoint from both inputs.
   Return 1 for a negative count or an alpha outside [0, 1]. */
int32_t fox_demand_ema_cpp(int32_t count, double alpha, const double *previous,
    const double *observed, double *output);
int32_t fox_demand_ema_fortran(int32_t count, double alpha, const double *previous,
    const double *observed, double *output);

#ifdef __cplusplus
}
#endif
#endif
