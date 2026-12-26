/*
 * test_shm_layout.c — Kiểm chứng kích thước, offset, C11 atomic lock-free
 *                     và hàm CRC32 của ABI v2 (128 B SHM + 600 B Chart Blob).
 */
#include "ce224_ipc.h"
#include <stdio.h>
#include <stddef.h>
#include <string.h>

int main(void)
{
    static const uint8_t vec[] = "123456789";
    uint32_t             crc   = ce224_crc32(vec, sizeof(vec) - 1U);
    ce224_shm_t          sample_shm;
    int                  ok    = 1;

    printf("shm_sizeof=%zu\n",         sizeof(ce224_shm_t));
    printf("snap_sizeof=%zu\n",        sizeof(ce224_shm_snapshot_t));
    printf("chart_sizeof=%zu\n",       sizeof(ce224_chart_blob_t));
    printf("seq=%zu\n",                offsetof(ce224_shm_t, seq));
    printf("magic=%zu\n",              offsetof(ce224_shm_t, payload) + offsetof(ce224_shm_payload_t, magic));
    printf("temperature=%zu\n",        offsetof(ce224_shm_t, payload) + offsetof(ce224_shm_payload_t, temperature));
    printf("sensor_epoch_ms=%zu\n",    offsetof(ce224_shm_t, payload) + offsetof(ce224_shm_payload_t, sensor_epoch_ms));
    printf("sensor_mono_ms=%zu\n",     offsetof(ce224_shm_t, payload) + offsetof(ce224_shm_payload_t, sensor_mono_ms));
    printf("timestamp_str=%zu\n",      offsetof(ce224_shm_t, payload) + offsetof(ce224_shm_payload_t, timestamp_str));
    printf("status_text=%zu\n",        offsetof(ce224_shm_t, payload) + offsetof(ce224_shm_payload_t, status_text));
    printf("chart_values=%zu\n",       offsetof(ce224_chart_blob_t, chart_values));
    printf("chart_crc32=%zu\n",        offsetof(ce224_chart_blob_t, crc32));
    printf("atomic_lock_free=%d\n",    atomic_is_lock_free(&sample_shm.seq) ? 1 : 0);
    printf("crc32_check=0x%08X\n",     crc);

    if (sizeof(ce224_shm_t) != 128U)         { ok = 0; }
    if (sizeof(ce224_chart_blob_t) != 600U)  { ok = 0; }
    if (!atomic_is_lock_free(&sample_shm.seq)) { ok = 0; }
    if (crc != 0xCBF43926U)                  { ok = 0; }

    return ok ? 0 : 1;
}
