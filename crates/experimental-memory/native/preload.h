#ifndef FOX_PRELOAD_H
#define FOX_PRELOAD_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Admission budget in bytes. Depth counts preparation, ready, and copying
   jobs. Urgency is true for the top mip. The caller reserves atomically. */
uint64_t fox_preload_limit(uint32_t depth, uint32_t host_pressure,
    uint32_t gpu_room, uint32_t urgent);
uint32_t fox_preload_workers(uint32_t processors, uint32_t requested);
uint64_t fox_preload_charge(uint64_t source, uint64_t staging);

/* Version 1 detile plan. Create copies the row offsets and run pairs
   (source column, length). Execute borrows disjoint buffers for the call.
   A plan supports concurrent execution on disjoint buffers. Destroy only
   after execution has stopped. NULL on create failure, 0 on execute success. */
typedef struct fox_detile_plan fox_detile_plan;
fox_detile_plan *fox_detile_create_v1(const uint64_t *rows, uint32_t row_count,
    const uint64_t *runs, uint32_t run_count, uint64_t destination_pitch);
int32_t fox_detile_execute_v1(const fox_detile_plan *plan, const uint8_t *source,
    uint64_t source_len, uint8_t *destination, uint64_t destination_len);
void fox_detile_destroy_v1(fox_detile_plan *plan);

/* path is a NUL-terminated Windows UTF-16 path. key and checksum are
   32 bytes. The writer copies the borrowed buffers before returning. */
int32_t fox_preload_cache_read(const uint16_t *path, const uint8_t *key,
    uint8_t *checksum, uint8_t *output, uint32_t size);
int32_t fox_preload_cache_write(const uint16_t *path, const uint8_t *key,
    const uint8_t *checksum, const uint8_t *input, uint32_t size);

#ifdef __cplusplus
}
#endif
#endif
