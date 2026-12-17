/* wasm3 (MIT, third_party/wasm3, unchanged) in one unit, for .rfm1 firmwares run directly (rfm1_wasm.c) */
#define _GNU_SOURCE   /* pthread_getattr_np in m3_host_posix.h */
#define M3_IMPLEMENT_ERROR_STRINGS
#include "../third_party/wasm3/wasm3.h"
#include "../third_party/wasm3/m3_bind.c"
#include "../third_party/wasm3/m3_code.c"
#include "../third_party/wasm3/m3_compile.c"
#include "../third_party/wasm3/m3_core.c"
#include "../third_party/wasm3/m3_deterministic.c"
#include "../third_party/wasm3/m3_env.c"
#include "../third_party/wasm3/m3_exec.c"
#include "../third_party/wasm3/m3_function.c"
#include "../third_party/wasm3/m3_info.c"
#include "../third_party/wasm3/m3_module.c"
#include "../third_party/wasm3/m3_parse.c"
#include "../third_party/wasm3/m3_snapshot.c"
#include "../third_party/wasm3/m3_validate.c"
#include "../third_party/wasm3/m3_xxh64.c"
