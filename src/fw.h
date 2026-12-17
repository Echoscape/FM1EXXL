/* One running FM-1 firmware (an engine file .fm1x, see engine_api.h), driven the way EFM Rack's host loop drives a
 * native host build (EFM Rack src/rfm_wobble.hpp, GPL-3.0-or-later, slimtome-svg/efm-rack): a millisecond tick, a
 * display frame every 15 ms, then 128 frames of audio per block at 44.1 kHz. */
#pragma once
#include <dlfcn.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include "engine_api.h"
#include "rfm1_wasm.h"

#define FW_LCD_PX (240 * 240)

struct Fw {
    void *dl = nullptr;
    const fm1x_api *api = nullptr;
    void *in = nullptr;
    int L[34] = {0};
    int panel = 0, pcm = 0, flash_size = 0, ms = 0;
    int64_t gen = 0;
    uint32_t has_bits = 0;   /* which optional exports this firmware has (bit FN_xxx) */
    bool wasm = false;       /* an .rfm1 run under wasm3 (rfm1_wasm.c) rather than a native .fm1x */
    bool has(int fn) const { return (has_bits >> fn) & 1; }
    char slug[96] = {0}, name[64] = {0}, path[600] = {0}, err[160] = {0};

    ~Fw() {
        if (api && in) api->destroy(in);
        if (dl) dlclose(dl);
    }
    uint8_t *mem() { uint32_t n; return api->memory(in, &n); }
    uint32_t mem_size() { uint32_t n = 0; api->memory(in, &n); return n; }
    int call(int f, int a = 0, int b = 0, int c = 0, int d = 0) { return api->call(in, f, a, b, c, d); }
    bool dead() const { return !in || api->dead(in); }
    int geti(int off) { int r = 0; if (off >= 0 && (uint32_t)off + 4 <= mem_size()) memcpy(&r, mem() + off, 4); return r; }
    void seti(int off, int v) { if (off >= 0 && (uint32_t)off + 4 <= mem_size()) memcpy(mem() + off, &v, 4); }

    /* open the engine file. A drive mounted without exec rights (noexec: the default for USB, SD and SSD drives on newer MPC
     * OS and the Gen2 MPCs) refuses dlopen: then a copy is opened from a place that runs code, tried in order: the plugin's
     * own folder (cache_dir, where its .so runs from), /tmp, an anonymous in-memory file. A file built for the other kind of
     * MPC (32-bit armv7 / 64-bit aarch64) is named as such. Each failure is written to <cache_dir>/../load.log. */
    bool open(const char *file, const char *cache_dir = nullptr) {
        snprintf(path, sizeof path, "%s", file);
        const size_t fl = strlen(file);
        if (fl > 5 && !strcasecmp(file + fl - 5, ".rfm1")) return open_rfm1(file, cache_dir);
        {   /* the right pack for this MPC? (ELF class: 1 = 32-bit, 2 = 64-bit) */
            unsigned char h[5] = {0};
            int fd = ::open(file, O_RDONLY);
            if (fd >= 0) { if (read(fd, h, 5) != 5) h[0] = 0; ::close(fd); }
            if (h[0] == 0x7f && h[1] == 'E' && h[4] != (sizeof(void *) == 8 ? 2 : 1)) {
                snprintf(err, sizeof err, sizeof(void *) == 8 ? "32-bit engine: take the aarch64 pack" : "64-bit engine: take the armv7 pack");
                log_fail(cache_dir, file, err);
                return false;
            }
        }
        dl = dlopen(file, RTLD_NOW | RTLD_LOCAL);
        char why[200];
        snprintf(why, sizeof why, "%s", dl ? "" : (dlerror() ? dlerror() : "dlopen failed"));
        if (!dl) log_fail(cache_dir, file, why);
        if (!dl && cache_dir && cache_dir[0]) {
            ::mkdir(cache_dir, 0755);
            char tmp[800];
            snprintf(tmp, sizeof tmp, "%s/fm1exxl-%d-%p.fm1x", cache_dir, (int)getpid(), (void *)this);
            if (copy_file(file, tmp)) {
                dl = dlopen(tmp, RTLD_NOW | RTLD_LOCAL);
                if (!dl) { const char *e = dlerror(); log_fail(cache_dir, tmp, e ? e : "dlopen failed"); }
            }
            unlink(tmp);   /* the mapping stays while it is loaded */
        }
        if (!dl) {
            char tmp[700];
            snprintf(tmp, sizeof tmp, "/tmp/fm1exxl-%d-%p.fm1x", (int)getpid(), (void *)this);
            if (copy_file(file, tmp)) {
                dl = dlopen(tmp, RTLD_NOW | RTLD_LOCAL);
                if (!dl) { const char *e = dlerror(); log_fail(cache_dir, tmp, e ? e : "dlopen failed"); }
            }
            unlink(tmp);
        }
#ifdef __NR_memfd_create
        if (!dl) {   /* an anonymous file in memory: not on any mount */
            int mfd = (int)syscall(__NR_memfd_create, "fm1x", 0u);
            if (mfd >= 0) {
                char p2[64];
                snprintf(p2, sizeof p2, "/proc/self/fd/%d", mfd);
                if (copy_file(file, p2)) {
                    dl = dlopen(p2, RTLD_NOW | RTLD_LOCAL);
                    if (!dl) { const char *e = dlerror(); log_fail(cache_dir, "memfd", e ? e : "dlopen failed"); }
                }
                ::close(mfd);
            }
        }
#endif
        if (!dl) { snprintf(err, sizeof err, "can't open the engine file (see fm1exxl/load.log)"); return false; }
        fm1x_entry_fn entry = (fm1x_entry_fn)dlsym(dl, "fm1x_engine");
        api = entry ? entry() : nullptr;
        if (!api || api->abi != FM1X_ABI) { snprintf(err, sizeof err, "not an FM1EXXL engine file"); api = nullptr; return false; }
        snprintf(name, sizeof name, "%s", api->name);
        const char *b = strrchr(file, '/');
        snprintf(slug, sizeof slug, "%s", b ? b + 1 : file);
        char *dot = strrchr(slug, '.');
        if (dot) *dot = 0;
        in = api->create();
        if (!in) { snprintf(err, sizeof err, "the firmware would not start"); return false; }
        for (int f = 0; f < FN_COUNT; f++) if (api->has(f)) has_bits |= 1u << f;
        return true;
    }

    /* an .rfm1 file (a firmware's WebAssembly host build, as RemoteFM1FW releases them): read whole, run under wasm3 */
    bool open_rfm1(const char *file, const char *cache_dir) {
        FILE *f = fopen(file, "rb");
        uint8_t *b = nullptr;
        long n = -1;
        if (f && !fseek(f, 0, SEEK_END)) n = ftell(f);
        if (f && n > 8 && n < 64L * 1024 * 1024 && !fseek(f, 0, SEEK_SET) && (b = (uint8_t *)malloc((size_t)n)) &&
            fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = nullptr; }
        if (f) fclose(f);
        if (!b) { snprintf(err, sizeof err, "can't read the .rfm1 file"); log_fail(cache_dir, file, err); return false; }
        api = rfm1_wasm_api();
        in = rfm1_wasm_create(b, (uint32_t)n, &has_bits, err, (int)sizeof err);
        free(b);
        if (!in) { log_fail(cache_dir, file, err); return false; }
        wasm = true;
        const char *base = strrchr(file, '/');
        snprintf(slug, sizeof slug, "%s", base ? base + 1 : file);
        char *dot = strrchr(slug, '.');
        if (dot) *dot = 0;
        snprintf(name, sizeof name, "%.63s", slug);   /* the firmware's own name and version replace it as it boots */
        return true;
    }
    void cstr(int off, char *out, int n) {
        uint32_t size = mem_size();
        int k = 0;
        while (off > 0 && k < n - 1 && (uint32_t)(off + k) < size && mem()[off + k] >= 32 && mem()[off + k] < 127) { out[k] = (char)mem()[off + k]; k++; }
        out[k] = 0;
    }

    static void log_fail(const char *cache_dir, const char *file, const char *why) {
        if (!cache_dir || !cache_dir[0]) return;
        char p[800];
        snprintf(p, sizeof p, "%s/../load.log", cache_dir);
        FILE *f = fopen(p, "a");
        if (!f) return;
        fprintf(f, "%s: %s\n", file, why);
        fclose(f);
    }

    static bool copy_file(const char *a, const char *b) {
        int fi = ::open(a, O_RDONLY), fo = ::open(b, O_WRONLY | O_CREAT | O_TRUNC, 0700);
        bool ok = fi >= 0 && fo >= 0;
        char buf[65536];
        ssize_t n;
        while (ok && (n = read(fi, buf, sizeof buf)) > 0) ok = write(fo, buf, (size_t)n) == n;
        if (fi >= 0) ::close(fi);
        if (fo >= 0) ::close(fo);
        return ok;
    }

    /* the start-up of EFM Rack's RfmPlayer::boot, without its per-firmware preset nudges. flash: the firmware's own saved
     * memory (its sounds, patterns) from a project, a setup or a machine file, or null for a fresh start. */
    bool boot(const uint8_t *flash, uint32_t flash_n) {
        call(FN_INITIALIZE);
        if (dead() || call(FN_VERSION) != 1) { snprintf(err, sizeof err, "unsupported firmware interface"); return false; }
        for (int i = 0; i < 34; i++) L[i] = call(FN_LAYOUT, i);
        int desc = call(FN_GET, 6);
        if (!desc) { snprintf(err, sizeof err, "unsupported firmware"); return false; }
        panel = geti(desc + L[30]);
        if (wasm) {   /* an .rfm1 names itself: "FELUCCA 1.8.4" */
            char nm[40], ver[20];
            cstr(geti(desc + L[20]), nm, sizeof nm);
            cstr(geti(desc + L[21]), ver, sizeof ver);
            if (nm[0]) snprintf(name, sizeof name, "%s%s%s", nm, ver[0] ? " " : "", ver);
        }
        static const char staged[] = "fm1core:staged";
        int addr = call(FN_ALLOC, (int)sizeof staged);
        if (!addr) { snprintf(err, sizeof err, "no memory"); return false; }
        memcpy(mem() + addr, staged, sizeof staged);
        flash_size = geti(desc + L[26]);
        bool staged_ok = false;
        if (flash && flash_size > 0 && flash_n == (uint32_t)flash_size) {
            int f = call(FN_ALLOC, flash_size);
            if (f) {
                memcpy(mem() + f, flash, flash_n);
                staged_ok = call(FN_FLASH_STAGE, f, flash_size) != 0;
                call(FN_FREE, f);
            }
        }
        if (!staged_ok) call(FN_FLASH_STAGE, 0, 0);
        call(FN_OPTIONS, addr, 0, 0, 1);
        call(FN_BOOT_OPTIONS, -1, 0, -1);
        mem()[panel + L[16]] = 2;
        call(FN_INIT, 0);
        seti(panel + L[6], 768);
        pcm = call(FN_ALLOC, 512);
        if (!pcm || dead()) { snprintf(err, sizeof err, "the firmware stopped while starting"); return false; }
        for (int i = 0; i < 350 && !dead(); i++) block();   /* about one second of start-up, discarded */
        if (dead()) { snprintf(err, sizeof err, "the firmware stopped while starting"); return false; }
        return true;
    }

    void block() {
        gen += 128;
        const int until = (int)(gen * 1000 / 44100);
        while (ms <= until) {
            const int m = ms++;
            call(FN_TICK, m);
            call(m % 15 ? FN_IDLE : FN_FRAME);
        }
        call(FN_AUDIO, pcm, 128);
    }
    const int16_t *audio() { return (const int16_t *)(mem() + pcm); }

    void midi_packet(uint32_t p) { call(FN_MIDI_IN, (int)p); }
    void turn(int role, int delta) {
        if (!delta) return;
        uint8_t *b = mem();
        const int id = b[panel + L[14] + role];
        const int dir = (int8_t)b[panel + L[15] + role];
        const int a = panel + L[5] + 4 * id;
        seti(a, geti(a) + delta * dir);
    }
    void button(int id, bool down) {
        if (id < 0 || id >= 14) return;
        const int off = panel + L[2];
        const int mask = 1 << id;
        seti(off, down ? (geti(off) | mask) : (geti(off) & ~mask));
    }
    /* the FM-1 keyboard: 27 keys F3..G5, bit k = k semitones above F3; a velocity byte per key */
    void key(int k, bool down) {
        if (k < 0 || k >= 27 || !panel) return;
        const int off = panel + L[3];
        const uint32_t mask = 1u << k;
        if (down) mem()[panel + L[7] + k] = 100;
        seti(off, (int)(down ? ((uint32_t)geti(off) | mask) : ((uint32_t)geti(off) & ~mask)));
    }
    /* the screen: 240 x 240 RGB565, stored big-endian by the firmware */
    void lcd(uint16_t *out) {
        const uint8_t *p = mem() + panel + L[11];
        for (int i = 0; i < FW_LCD_PX; i++) out[i] = (uint16_t)(p[i * 2] << 8 | p[i * 2 + 1]);
    }
    int labels_epoch() { return has(FN_LABELS_EPOCH) ? call(FN_LABELS_EPOCH) : 0; }
    void label(int role, char *out, int n) {
        out[0] = 0;
        if (!has(FN_LABEL)) return;
        int p = call(FN_LABEL, role);
        uint32_t size = mem_size();
        if (p <= 0 || (uint32_t)p >= size) return;
        const uint8_t *s = mem() + p;
        int k = 0;
        while (k < n - 1 && (uint32_t)(p + k) < size && s[k] >= 32 && s[k] < 127) { out[k] = (char)s[k]; k++; }
        out[k] = 0;
    }
    /* the firmware's own memory (sounds, patterns) as it would be written to its flash, for saving */
    bool flash_copy(uint8_t **out, uint32_t *n) {
        *out = nullptr; *n = 0;
        if (dead() || flash_size <= 0) return false;
        if (has(FN_RACK_SYNC)) call(FN_RACK_SYNC); else if (has(FN_FLASH_SYNC)) call(FN_FLASH_SYNC);
        uint32_t a = (uint32_t)call(FN_FLASH), size = mem_size();
        if (!a || a > size || (uint32_t)flash_size > size - a) return false;
        uint8_t *b = (uint8_t *)malloc((size_t)flash_size);
        if (!b) return false;
        memcpy(b, mem() + a, (size_t)flash_size);
        *out = b; *n = (uint32_t)flash_size;
        return true;
    }
};
