/* FM1EXXL: .rfm1 files run directly under wasm3 (see rfm1_wasm.c) */
#pragma once
#include <stdint.h>
#include <stdio.h>
#include "engine_api.h"

#ifdef __cplusplus
extern "C" {
#endif
/* the engine table for .rfm1 instances: its create() returns NULL and its has() 0, so make them with rfm1_wasm_create(),
 * which also gives which exports the module has (bit FN_xxx), and use those bits instead of has() */
const fm1x_api *rfm1_wasm_api(void);
void *rfm1_wasm_create(const uint8_t *bytes, uint32_t n, uint32_t *has_bits, char *err, int errn);
#ifdef __cplusplus
}
#endif
