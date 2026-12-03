#pragma once

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#define GAMATE_PSRAM_BASE ((uintptr_t)0x11000000u)
#define GAMATE_PSRAM_MAX_SIZE (16u * 1024u * 1024u)
#define GAMATE_PSRAM_DEFAULT_MHZ 133u

#ifdef __cplusplus
extern "C" {
#endif

bool gamate_psram_init(void);
bool gamate_psram_available(void);
size_t gamate_psram_size(void);
void gamate_psram_reclock(void);
void gamate_psram_set_max_mhz(uint32_t mhz);
uint32_t gamate_psram_clock_hz(void);
void gamate_psram_prepare_reset(void);

#ifdef __cplusplus
}
#endif
