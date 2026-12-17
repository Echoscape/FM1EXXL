/* FM1EXXL: a firmware's .rfm1 file (its host build in WebAssembly, fm1core ABI 6) run directly, under the wasm3 interpreter
 * (MIT, third_party/wasm3), behind the same engine table as a native .fm1x engine (engine_api.h). Nothing has to be compiled
 * first, so any .rfm1 from RemoteFM1FW's releases loads into a machine; the price is speed: wasm3 interprets, so a firmware
 * takes several times the CPU of its .fm1x. The WASI calls a host build makes are answered the way RemoteFM1's browser engine
 * answers them (fd_write is accepted and dropped, the others answer EBADF, the clock is 0, proc_exit stops the firmware), as
 * FM1 Remote's MPC plugin (Echoscape/SMK-37-Elite-Remote) does too. */
#include "rfm1_wasm.h"
#include <stdlib.h>
#include <string.h>
#include "../third_party/wasm3/wasm3.h"

static const char *const NAMES[FN_COUNT] = {
    "_initialize", "rfm1_version", "rfm1_get", "rfm1_alloc", "rfm1_free", "rfm1_layout", "rfm1_options",
    "rfm1_boot_options", "rfm1_init", "rfm1_tick", "rfm1_frame", "rfm1_idle", "rfm1_audio", "rfm1_midi_in",
    "rfm1_midi_out_take", "rfm1_halted", "rfm1_flash_stage", "rfm1_flash", "rfm1_flash_dirty", "rfm1_flash_sync",
    "rfm1_labels_epoch", "rfm1_label", "rfm1_rack_sync"};

typedef struct {
    IM3Environment env;
    IM3Runtime rt;
    IM3Module mod;
    IM3Function fn[FN_COUNT];
    uint32_t argc[FN_COUNT], retc[FN_COUNT];
    uint8_t *bytes;   /* wasm3 keeps pointers into the module's bytes: they live as long as the instance */
    int dead;
} R;

static m3ApiRawFunction(wasi_fd_write) {
    (void)runtime; (void)_ctx;
    m3ApiReturnType(int32_t);
    m3ApiGetArg(int32_t, fd);
    m3ApiGetArgMem(uint8_t *, iovs);
    m3ApiGetArg(int32_t, n);
    m3ApiGetArgMem(uint8_t *, nwritten);
    (void)fd;
    m3ApiCheckMem(iovs, (size_t)(n < 0 ? 0 : n) * 8);
    m3ApiCheckMem(nwritten, 4);
    uint32_t total = 0;
    for (int i = 0; i < n; i++) { uint32_t len; memcpy(&len, iovs + 8 * i + 4, 4); total += len; }
    memcpy(nwritten, &total, 4);
    m3ApiReturn(0);
}
static m3ApiRawFunction(wasi_badf) {
    (void)runtime; (void)_ctx; (void)_mem;
    m3ApiReturnType(int32_t);
    m3ApiReturn(8);
}
static m3ApiRawFunction(wasi_clock) {
    (void)runtime; (void)_ctx;
    m3ApiReturnType(int32_t);
    m3ApiGetArg(int32_t, id);
    m3ApiGetArg(int64_t, precision);
    m3ApiGetArgMem(uint8_t *, out);
    (void)id; (void)precision;
    m3ApiCheckMem(out, 8);
    memset(out, 0, 8);
    m3ApiReturn(0);
}
static m3ApiRawFunction(wasi_exit) {
    (void)runtime; (void)_ctx; (void)_mem;
    m3ApiGetArg(int32_t, code);
    (void)code;
    m3ApiTrap(m3Err_trapExit);
}

static void destroy_(void *inst) {
    R *r = (R *)inst;
    if (!r) return;
    if (r->rt) m3_FreeRuntime(r->rt);   /* frees the loaded module too */
    if (r->env) m3_FreeEnvironment(r->env);
    free(r->bytes);
    free(r);
}

void *rfm1_wasm_create(const uint8_t *bytes, uint32_t n, uint32_t *has_bits, char *err, int errn) {
    *has_bits = 0;
    R *r = (R *)calloc(1, sizeof *r);
    if (!r || !(r->bytes = (uint8_t *)malloc(n ? n : 1))) { snprintf(err, errn, "no memory"); free(r); return NULL; }
    memcpy(r->bytes, bytes, n);
    const char *why = NULL;
    M3Result res;
    if (!(r->env = m3_NewEnvironment()) || !(r->rt = m3_NewRuntime(r->env, 64 * 1024, r))) { why = "no memory"; goto fail; }
    if ((res = m3_ParseModule(r->env, &r->mod, r->bytes, n))) { why = "not a WebAssembly module"; goto fail; }
    if ((res = m3_LoadModule(r->rt, r->mod))) { m3_FreeModule(r->mod); r->mod = NULL; why = "the module would not load"; goto fail; }
    {
        static const struct { const char *name, *sig; M3RawCall fn; } W[] = {
            {"fd_write", "i(iiii)", wasi_fd_write}, {"fd_read", "i(iiii)", wasi_badf}, {"fd_close", "i(i)", wasi_badf},
            {"fd_seek", "i(iIii)", wasi_badf}, {"clock_time_get", "i(iIi)", wasi_clock}, {"proc_exit", "v(i)", wasi_exit}};
        for (size_t i = 0; i < sizeof W / sizeof W[0]; i++) {
            res = m3_LinkRawFunction(r->mod, "wasi_snapshot_preview1", W[i].name, W[i].sig, W[i].fn);
            if (res && res != m3Err_functionLookupFailed) { why = "a system call would not link"; goto fail; }
        }
    }
    for (int f = 0; f < FN_COUNT; f++) {
        if (m3_FindFunction(&r->fn[f], r->rt, NAMES[f])) { r->fn[f] = NULL; continue; }
        r->argc[f] = m3_GetArgCount(r->fn[f]);
        r->retc[f] = m3_GetRetCount(r->fn[f]);
        if (r->argc[f] > 4 || r->retc[f] > 1) { why = "an rfm1 export has an unexpected signature"; goto fail; }
        *has_bits |= 1u << f;
    }
    for (int f = FN_VERSION; f <= FN_FLASH_SYNC; f++)
        if (f != FN_MIDI_OUT_TAKE && !r->fn[f]) { why = "not an rfm1 firmware (an rfm1_ export is missing)"; goto fail; }
    return r;
fail:
    snprintf(err, errn, "%s", why ? why : "the module would not load");
    destroy_(r);
    *has_bits = 0;
    return NULL;
}

static void *create_(void) { return NULL; }   /* an .rfm1 instance needs its bytes: rfm1_wasm_create() */

static uint8_t *memory_(void *inst, uint32_t *size) {
    R *r = (R *)inst;
    size_t n = 0;
    uint8_t *p = r->mod ? m3_GetMemory(r->mod, &n, 0) : NULL;
    *size = p ? (uint32_t)n : 0;
    return p;
}

static int call_(void *inst, int f, int a, int b, int c, int d) {
    R *r = (R *)inst;
    if (r->dead || f < 0 || f >= FN_COUNT || !r->fn[f]) return 0;
    uint32_t v[4] = {(uint32_t)a, (uint32_t)b, (uint32_t)c, (uint32_t)d};
    const void *args[4] = {&v[0], &v[1], &v[2], &v[3]};
    if (m3_Call(r->fn[f], r->argc[f], args)) { r->dead = 1; return 0; }   /* a trap: the machine stays quiet */
    if (!r->retc[f]) return 0;
    uint32_t out = 0;
    const void *rets[1] = {&out};
    if (m3_GetResults(r->fn[f], 1, rets)) return 0;
    return (int)out;
}

static int has_(int fn) { (void)fn; return 0; }   /* per instance: Fw keeps rfm1_wasm_create()'s has_bits */
static int dead_(void *inst) { return !inst || ((R *)inst)->dead; }

static const fm1x_api API = {FM1X_ABI, "", create_, destroy_, memory_, call_, has_, dead_};
const fm1x_api *rfm1_wasm_api(void) { return &API; }
