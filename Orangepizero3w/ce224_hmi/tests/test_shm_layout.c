/*
 * test_shm_layout.c — In kích thước và offset của ce224_shm_t trên ARM64
 *                     để kiểm chứng khớp nhị phân 100% với Database_manager.py
 */
#include "ce224_ipc.h"
#include <stdio.h>
#include <stddef.h>

int main(void)
{
    printf("sizeof=%zu\n",            sizeof(ce224_shm_t));
    printf("seq=%zu\n",               offsetof(ce224_shm_t, seq));
    printf("magic=%zu\n",             offsetof(ce224_shm_t, magic));
    printf("temperature=%zu\n",       offsetof(ce224_shm_t, temperature));
    printf("face_state=%zu\n",        offsetof(ce224_shm_t, face_state));
    printf("sensor_epoch_ms=%zu\n",   offsetof(ce224_shm_t, sensor_epoch_ms));
    printf("timestamp_str=%zu\n",     offsetof(ce224_shm_t, timestamp_str));
    printf("chart_seq=%zu\n",         offsetof(ce224_shm_t, chart_seq));
    printf("chart_min=%zu\n",         offsetof(ce224_shm_t, chart_min));
    printf("chart_date=%zu\n",        offsetof(ce224_shm_t, chart_date));
    printf("chart_values=%zu\n",      offsetof(ce224_shm_t, chart_values));
    printf("chart_x_ticks=%zu\n",     offsetof(ce224_shm_t, chart_x_ticks));
    return (sizeof(ce224_shm_t) == 664U) ? 0 : 1;
}
