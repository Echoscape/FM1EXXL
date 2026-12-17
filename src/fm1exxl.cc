/* FM1EXXL (L'Cronx): four FM-1 firmwares at once on the Force, each running natively (an engine file .fm1x per firmware,
 * built from the firmware's open source), played from the Force's own MIDI by channel, controlled from the Q-Links,
 * with all four screens drawn over the SCREENS page. GPL-3.0-or-later.
 *
 * Threads: the wrapper calls everything below under one lock per instance (render, MIDI, set/get). Slow work (opening an
 * engine and starting its firmware, folders, files) runs on this plugin's worker thread; finished engines are handed over
 * through Machine::ready and swapped in by render(). The screens overlay (screens_ovl.c) runs on its own thread and reads
 * the screen pictures render() copies out at about 20 a second. */
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>
#include <set>
#include <atomic>
#include <string>
#include <vector>

extern "C" {
#include "engine.h"
#include "screens_ovl.h"
}
#include "param_ids.h"
#include "fw.h"
#include "store.h"
#include "factory.h"
#include "names.h"
#include "font5x7.h"

#define SR 44100
/* the FM-1's eight controls on the Q-Links, in the FM-1's order: KNOB 1-4 (under the screen), SELECT, MASTER, PRESET, ALGO.
 * Seven are firmware encoders (by role: 0 SELECT, 1 ALGORITHM, 2 PRESETS, 3-6 KNOB 1-4); MASTER is the machine's level. */
enum { Q_MASTER = 5 };
static const int SLOT_OF_QL[8] = {0, 1, 2, 3, 4, -1, 5, 6};   /* Q-Link -> the machine's encoder slot */
static const int ROLE_OF_SLOT[7] = {3, 4, 5, 6, 0, 2, 1};
static const char *const QL_FALLBACK[8] = {"KNOB 1", "KNOB 2", "KNOB 3", "KNOB 4", "SELECT", "MASTER", "PRESET", "ALGO"};
static const char *const MNAME = "ABCD";
/* every machine has its own block of parameters (params.json: A's, then B's ...); S = one block */
#define S (P_B_LVL - P_A_LVL)
static inline int mp(int m, int a_param) { return a_param + m * S; }
static const int QL_P[8] = {P_A_QL1, P_A_QL2, P_A_QL3, P_A_QL4, P_A_QL5, P_A_LVL, P_A_QL7, P_A_QL8};   /* A's Q-Link 1-8 */
enum { LD_ROWS = 7, LD_SEL_TOP = 499, LD_BAR_LO = 2, LD_BAR_HI = 497 };

static double now_s() { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

/* ------------------------------------------------------------------------------------------------ names */
static std::string engine_display(const std::string &slug) {
    for (int i = 0; i < N_ENGINE_NAMES; i++) if (slug == ENGINE_NAMES[i].slug) return ENGINE_NAMES[i].name;
    std::string s = slug;
    for (auto &c : s) c = c == '-' || c == '_' ? ' ' : (char)toupper((unsigned char)c);
    return s;
}
static void split_name(const std::string &n, std::string &base, std::string &ver) {
    size_t sp = n.rfind(' ');
    if (sp != std::string::npos && sp + 1 < n.size() && isdigit((unsigned char)n[sp + 1])) { base = n.substr(0, sp); ver = n.substr(sp + 1); }
    else { base = n; ver = ""; }
}
static std::string upper(const std::string &s) { std::string r = s; for (auto &c : r) c = (char)toupper((unsigned char)c); return r; }
static std::string clip(const std::string &s, size_t n) { return s.size() <= n ? s : s.substr(0, n - 2) + ".."; }
static bool ends_with(const std::string &s, const char *e) { size_t n = strlen(e); return s.size() >= n && !strcasecmp(s.c_str() + s.size() - n, e); }
static bool is_dir(const std::string &p) { struct stat st; return !stat(p.c_str(), &st) && S_ISDIR(st.st_mode); }
static bool is_file(const std::string &p) { struct stat st; return !stat(p.c_str(), &st) && S_ISREG(st.st_mode); }
static void mkdirs(const std::string &p) {
    for (size_t i = 1; i <= p.size(); i++)
        if (i == p.size() || p[i] == '/') mkdir(p.substr(0, i).c_str(), 0755);
}

/* ------------------------------------------------------------------------------------------------ a machine */
struct Machine {
    Fw *fw = nullptr;                         /* the running firmware (render's) */
    std::atomic<Fw *> ready{nullptr};         /* a firmware the worker finished starting */
    std::atomic<unsigned> ticket{0};          /* the latest load asked for: an older one arriving late is dropped */
    unsigned ready_ticket = 0;
    int ch = 1;
    float lvl = 0.8f;
    float ql[7] = {0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f};
    float acc[7] = {0};
    std::string slug, path, name;             /* what this machine runs (or should run) */
    char status[24] = "EMPTY";               /* EMPTY / LOADING / MISSING / STOPPED, or "" while running */
    float pan = 0.5f;
    float gl_at = -1.0f, gr_at = -1.0f;       /* the left/right gain the last block ended on (render's; -1: none yet) */
    bool mute = false, solo = false;
    int hold[14] = {0};                       /* firmware buttons: ms they stay down at least */
    bool up_asked[14] = {false};
    int khold[27] = {0};                      /* the keyboard (KEYS view), the same way */
    bool kup[27] = {false};
    bool zoom = false, keys = false;          /* its page: SCREEN on, KEYS on */
    bool ld = false;                          /* its page: LOAD / SAVE open */
    /* HOLD: 0 off, 1 waiting for the button or key to hold, 2 holding it (held_key: a key, else a button) */
    int hold_state = 0, held = -1;
    bool held_key = false;
    double hold_t = 0;
    char lab[7][24] = {{0}};
    int epoch = -1;
};

/* kind: 0 folder, 1 engine, 2 machine file, 3 setup, 4 factory setup, 5 up. Engines also carry what the COVERS view shows:
 * their cover picture ("" for none) and, from the pack's covers/<engine>.txt, version, author and licence. */
struct Entry { std::string name, path; int kind; std::string cover, title, ver, auth, lic; };

struct Job {
    enum { LOAD, LOAD_SETUP_FILE, LOAD_FACTORY, LOAD_MACHINE_FILE, SAVE, LIST, MKDIR, FREE } type;
    int m = 0, mask = 0, factory = -1;
    unsigned ticket = 0;
    std::string path, slug, proj;
    std::vector<uint8_t> flash;
    SetupData data;
    Fw *dead_fw = nullptr;
};

struct Plug;
static void *worker_main(void *);

struct Plug {
    std::string dir;                                  /* <plugin folder>/fm1exxl */
    Machine M[4];
    int sel = 0;
    float pv[P_COUNT];
    unsigned rev = 1;
    /* parameters the plugin changed itself, reported to the host (mpc_engine_changed) */
    uint8_t chg_flag[P_COUNT];
    std::vector<int> chg;
    /* worker */
    pthread_t worker;
    pthread_mutex_t job_mu;
    pthread_cond_t job_cv;
    std::vector<Job *> jobs;
    bool quit = false;
    /* settings the worker read from a file, applied by render (they are parameters) */
    pthread_mutex_t pend_mu;
    bool pend = false;
    SetupData pend_data;
    int pend_mask = 0;
    /* loader */
    pthread_mutex_t ld_mu;
    std::vector<Entry> ld_list;
    std::string ld_dir = "places:";                  /* "places:", "factory:", "factory:<folder>" or a real folder */
    std::string ld_place_root;                       /* the place the current folder belongs to (UP stops there) */
    int ld_cur = 0, ld_top = 0;
    float ld_sel_last = 0;
    volatile int ld_refresh = 0;        /* LIST <-> COVERS: the list, bar and info are re-sent a few times */
    std::string ld_msg;
    double ld_msg_until = 0;
    bool ld_dirty = false;
    /* COVERS view and favourites (0.1.6) */
    bool ld_covers = false;                           /* the loader shows covers (else the list) */
    bool fav_only = false;                            /* only the favourites */
    std::set<std::string> favs;                       /* favourite files' paths (under ld_mu) */
    unsigned ld_ver = 0;                              /* changes with every new listing (the covers jump, not slide) */
    double trig_t[P_COUNT];
    /* screens */
    overlay_t ovl;
    pthread_mutex_t lcd_mu;
    uint16_t lcd[4][FW_LCD_PX];
    uint16_t ph_img[FW_LCD_PX];             /* a placeholder screen being drawn (per instance) */
    unsigned lcd_seq[4] = {1, 1, 1, 1};
    char lcd_drawn[4][32];
    int blocks = 0;
    /* MIDI clock from the host's song position */
    bool was_playing = false;
    double next_pulse = -1;
    /* LOAD / SAVE open over SCREENS (each machine page has its own, Machine::ld) */
    bool ld_scr = false;
    /* MUTE / SOLO latches: one tap reaches the plugin as two quick writes (the tile's two button layers), so the
     * engine keeps the state: see latch() */
    double latch_on_t[P_COUNT], latch_off_t[P_COUNT];
    /* which machine got each held note (channel, note), so a note ends where it began after the selection changed */
    int8_t note_owner[16][128];
    int label_turn = 0;
    /* MIXER meters: output peaks per machine (L, R), held until the overlay reads them */
    float peak[8] = {0};
    /* project */
    char project_id[24] = {0};
    double t_create = 0;

    void report(int p) {
        if (p < 0 || p >= P_COUNT || chg_flag[p]) return;
        chg_flag[p] = 1;
        chg.push_back(p);
    }
    /* SCREENS' second Q-Link page (e_ql1..8) mirrors the selected machine's Q-Links: what changes there is reported
     * on the mirror too */
    int proxy_of(int p) const {
        if (p < P_A_LVL || p >= P_A_LVL + 4 * S) return -1;
        const int m = (p - P_A_LVL) / S, f = p - m * S;
        if (m != sel) return -1;
        for (int q = 0; q < 8; q++) {
            if (f == QL_P[q]) return P_E_QL1 + q;
            if (f == P_A_QN1 + q) return P_E_QN1 + q;
        }
        return -1;
    }
    void changed(int p) {
        report(p);
        const int e = proxy_of(p);
        if (e >= 0) report(e);
    }
    void bump() { rev++; }
    void msg(const std::string &s) { pthread_mutex_lock(&ld_mu); ld_msg = s; ld_msg_until = now_s() + 2.5; pthread_mutex_unlock(&ld_mu); bump(); }

    void post(Job *j) {
        pthread_mutex_lock(&job_mu);
        jobs.push_back(j);
        pthread_cond_signal(&job_cv);
        pthread_mutex_unlock(&job_mu);
    }

    /* ---------------------------------------------------------------------------------------- selection, views */
    void set_opt(int p, int v) { if ((int)pv[p] != v) { pv[p] = (float)v; changed(p); } }
    void select(int m) {
        sel = m & 3;
        set_opt(P_SEL, sel);
        for (int k = 0; k < 4; k++) set_opt(P_A_SEL + k * (P_B_SEL - P_A_SEL), k == sel);
        set_target(sel);
        for (int k = 0; k < 4; k++) changed(mp(k, P_A_PLAY));
        for (int q = 0; q < 8; q++) { report(P_E_QL1 + q); report(P_E_QN1 + q); }   /* the engine page follows this machine */
        bump();
    }
    void set_target(int t) {   /* 0..3 = A..D, 4 = ALL */
        const int keys[5] = {P_LD_T_A, P_LD_T_B, P_LD_T_C, P_LD_T_D, P_LD_T_ALL};
        for (int k = 0; k < 5; k++) set_opt(keys[k], k == t);
    }
    int target() const {
        const int keys[5] = {P_LD_T_A, P_LD_T_B, P_LD_T_C, P_LD_T_D, P_LD_T_ALL};
        for (int k = 0; k < 5; k++) if (pv[keys[k]] > 0.5f) return k;
        return sel;
    }
    bool setups_mode() const { return pv[P_LD_M_SET] > 0.5f; }
    void views() {
        set_opt(P_V1, ld_scr ? (ld_covers ? 2 : 1) : 0);
        for (int m = 0; m < 4; m++) set_opt(mp(m, P_A_V), M[m].ld ? (ld_covers ? 4 : 3) : M[m].keys ? 2 : 0);   /* the screen is always on Main */
        set_opt(P_VL, ld_covers ? 1 : 0);
        bump();
    }
    /* ---- COVERS and favourites */
    void save_loader_prefs() {
        pthread_mutex_lock(&ld_mu);
        std::vector<std::string> v(favs.begin(), favs.end());
        pthread_mutex_unlock(&ld_mu);
        FILE *f = fopen((dir + "/user/favourites.txt").c_str(), "w");
        if (f) { for (auto &p : v) fprintf(f, "%s\n", p.c_str()); fclose(f); }
        f = fopen((dir + "/user/loader_view.txt").c_str(), "w");
        if (f) { fprintf(f, "%s\n%s\n", ld_covers ? "covers" : "list", fav_only ? "favourites" : "all"); fclose(f); }
    }
    void load_loader_prefs() {
        FILE *f = fopen((dir + "/user/favourites.txt").c_str(), "r");
        char b[800];
        if (f) {
            while (fgets(b, sizeof b, f)) { b[strcspn(b, "\r\n")] = 0; if (b[0]) favs.insert(b); }
            fclose(f);
        }
        f = fopen((dir + "/user/loader_view.txt").c_str(), "r");
        if (f) {
            if (fgets(b, sizeof b, f)) ld_covers = !strncmp(b, "covers", 6);
            if (fgets(b, sizeof b, f)) fav_only = !strncmp(b, "favourites", 10);
            fclose(f);
        }
    }
    bool cur_is_fav() {
        pthread_mutex_lock(&ld_mu);
        bool r = ld_cur >= 0 && ld_cur < (int)ld_list.size() && favs.count(ld_list[(size_t)ld_cur].path) > 0;
        pthread_mutex_unlock(&ld_mu);
        return r;
    }
    bool is_fav(const std::string &p) { pthread_mutex_lock(&ld_mu); bool r = favs.count(p) > 0; pthread_mutex_unlock(&ld_mu); return r; }
    void info_changed() {
        const int k[] = {P_LD_I_TITLE, P_LD_I_VER, P_LD_I_AUTH, P_LD_I_LIC, P_LD_I_POS, P_LD_STAR};
        for (int p : k) changed(p);
    }
    void toggle_covers() { ld_covers = !ld_covers; save_loader_prefs(); views(); changed(P_CAP_LDV); ld_refresh = 6; }
    /* the LOADER tab: MPC gives it the first page's Q-Links, so while it is on screen Q-Link 1 (A LEVEL there) moves the
     * list one row a click instead (right = down) and its screen says LIST and where you are. A's level is untouched; it
     * shows again when the tab is left. The overlay tells when the tab is on screen (its own marker). */
    volatile int ld_tab = 0;
    /* the first page's Q-Links (A-D level, A-D pan): what MPC puts on the LOADER tab's Q-Links */
    static bool tab_ql(int p) {
        if (p < P_A_LVL || p >= P_A_LVL + 4 * S) return false;
        const int f = p - (p - P_A_LVL) / S * S;
        return f == P_A_LVL || f == P_A_PAN;
    }
    void tab_report() { for (int m = 0; m < 4; m++) { changed(mp(m, P_A_LVL)); changed(mp(m, P_A_PAN)); } }
    int ld_tab_seen = 0;
    float tq_last = 0.5f;
    double tq_t = 0;
    void tab_scroll(float v) {
        const double t = now_s();
        const bool near_mid = fabsf(v - 0.5f) <= 3.5f / 128.0f;
        const float d = v - (near_mid || t - tq_t > 1.5 ? 0.5f : tq_last);
        tq_last = v; tq_t = t;
        if (fabsf(d) > 1e-4f) {
            pthread_mutex_lock(&ld_mu);
            const int c = ld_cur;
            pthread_mutex_unlock(&ld_mu);
            cursor(c + (d > 0 ? 1 : -1), true);
        }
        tab_report();   /* back to the middle, so they can always go both ways */
    }
    void refresh_loader() {   /* the highlighted entry is the same in both views: MPC re-reads the rows, the bar and the info */
        for (int r = 0; r < LD_ROWS; r++) changed(P_LD_ROW_1 + r);
        changed(P_LD_SEL);
        info_changed();
        bump();
    }
    void toggle_fav_only() {
        fav_only = !fav_only;
        pv[P_LD_FAVF] = fav_only;
        changed(P_LD_FAVF);
        save_loader_prefs();
        pthread_mutex_lock(&ld_mu);
        ld_cur = 0; ld_top = 0;
        pthread_mutex_unlock(&ld_mu);
        list_now();
        bump();
    }
    void toggle_star() {   /* the highlighted engine or file in or out of the favourites */
        pthread_mutex_lock(&ld_mu);
        bool ok = ld_cur >= 0 && ld_cur < (int)ld_list.size() && ld_list[(size_t)ld_cur].kind != 0 && ld_list[(size_t)ld_cur].kind != 5;
        std::string p = ok ? ld_list[(size_t)ld_cur].path : std::string();
        if (ok) { if (favs.count(p)) favs.erase(p); else favs.insert(p); }
        pthread_mutex_unlock(&ld_mu);
        if (!ok) return;
        save_loader_prefs();
        for (int r = 0; r < LD_ROWS; r++) changed(P_LD_ROW_1 + r);
        info_changed();
        if (fav_only) list_now();   /* un-starred while only favourites show: it leaves the list */
        bump();
    }
    /* what the COVERS view shows beside the cover (field 0 name, 1 version, 2 author, 3 licence, 4 position) */
    void info_text(int f, char *buf, int n) {
        pthread_mutex_lock(&ld_mu);
        const int c = ld_cur, t = (int)ld_list.size();
        Entry e = c >= 0 && c < t ? ld_list[(size_t)c] : Entry{"", "", -1};
        pthread_mutex_unlock(&ld_mu);
        std::string s;
        if (f == 4) { snprintf(buf, n, "%s%d / %d", fav_only ? "FAVOURITES  " : "", t ? c + 1 : 0, t); return; }
        if (e.kind < 0) s = f == 0 ? (fav_only ? "NO FAVOURITES" : "EMPTY FOLDER") : " ";
        else if (e.kind == 5) s = f == 0 ? "..  BACK" : f == 1 ? "UP ONE FOLDER" : " ";
        else if (e.kind == 0) s = f == 0 ? clip(e.name, 13) : f == 1 ? "FOLDER" : " ";
        else if (e.kind == 1) {
            if (f == 0) s = clip(e.title.empty() ? e.name : e.title, 13);
            else if (f == 1) s = e.ver.empty() && e.title.empty() ? " " : e.ver;
            else if (f == 2) s = clip(e.auth, 20);
            else s = clip(e.lic, 20);
            if (s.empty()) s = " ";
        } else s = f == 0 ? clip(e.name, 13) : f == 1 ? (e.kind == 2 ? "MACHINE FILE" : e.kind == 3 ? "SETUP" : "FACTORY SETUP") : " ";
        snprintf(buf, n, "%s", s.c_str());
    }
    /* HOLD */
    void hold_report(int m) { pv[mp(m, P_A_HOLD)] = M[m].hold_state > 0; changed(mp(m, P_A_HOLD)); bump(); }
    void hold_release(int m) {
        Machine &mc = M[m];
        if (mc.hold_state == 2 && mc.held >= 0 && mc.fw && !mc.fw->dead()) {
            if (mc.held_key) mc.fw->key(mc.held, false); else mc.fw->button(mc.held, false);
        }
        mc.hold_state = 0; mc.held = -1;
        hold_report(m);
    }
    void hold_tap(int m) {
        Machine &mc = M[m];
        if (mc.hold_state == 0) { mc.hold_state = 1; hold_report(m); }
        else hold_release(m);
    }
    /* a button or key tap on machine m: true when HOLD took it (held down, or let go) */
    bool hold_take(int m, bool key, int idx) {
        Machine &mc = M[m];
        if (mc.hold_state == 1) {
            if (mc.fw && !mc.fw->dead()) { if (key) mc.fw->key(idx, true); else mc.fw->button(idx, true); }
            mc.hold_state = 2; mc.held = idx; mc.held_key = key;
            if (key) { mc.kup[idx] = false; mc.khold[idx] = 0; } else { mc.up_asked[idx] = false; mc.hold[idx] = 0; }
            hold_report(m);
            return true;
        }
        if (mc.hold_state == 2 && mc.held == idx && mc.held_key == key) { hold_release(m); return true; }
        return false;
    }
    void close_loader() {   /* after a load, and BACK: every page goes back to its own view */
        ld_scr = false;
        for (int m = 0; m < 4; m++) M[m].ld = false;
        views();
    }

    /* ---------------------------------------------------------------------------------------- machines */
    void load(int m, const std::string &path, const std::string &slug, std::vector<uint8_t> flash = {}, const std::string &proj = "") {
        Job *j = new Job();
        j->type = Job::LOAD;
        j->m = m;
        j->path = path;
        j->slug = slug;
        j->proj = proj;
        j->flash.swap(flash);
        j->ticket = ++M[m].ticket;
        M[m].slug = slug;
        M[m].path = path;
        M[m].name = engine_display(slug);
        snprintf(M[m].status, sizeof M[m].status, "LOADING");
        changed(mp(m, P_A_CAP));
        changed(mp(m, P_A_VER));
        post(j);
        bump();
    }
    void free_fw(Fw *f) { if (!f) return; Job *j = new Job(); j->type = Job::FREE; j->dead_fw = f; post(j); }

    void take_ready() {
        for (int m = 0; m < 4; m++) {
            Fw *f = M[m].ready.exchange(nullptr);
            if (!f) continue;
            if (!strcmp(f->err, "EMPTY")) {   /* a setup that leaves this machine empty */
                free_fw(M[m].fw);
                M[m].fw = nullptr;
                M[m].slug.clear(); M[m].path.clear(); M[m].name.clear();
                snprintf(M[m].status, sizeof M[m].status, "EMPTY");
                delete f;
            } else if (f->err[0]) {   /* a load that failed: f carries only the message */
                snprintf(M[m].status, sizeof M[m].status, "%s", strstr(f->err, "MISSING") ? "MISSING" : "NOT STARTED");
                msg(std::string(1, MNAME[m]) + ": " + f->err);
                delete f;
            } else {
                free_fw(M[m].fw);
                M[m].fw = f;
                M[m].status[0] = 0;
                M[m].epoch = -1;
                for (int q = 0; q < 7; q++) M[m].acc[q] = 0;
            }
            int base = m * (P_B_SEL - P_A_SEL);
            changed(P_A_CAP + base);
            changed(P_A_VER + base);
            for (int q = 0; q < 8; q++) { changed(mp(m, QL_P[q])); changed(mp(m, P_A_QN1) + q); }
            bump();
        }
    }

    void ql_set(int m, int q, float v) {
        Machine &mc = M[m];
        if (q == Q_MASTER) { mc.lvl = v; pv[mp(m, P_A_LVL)] = v; return; }
        const int k = SLOT_OF_QL[q];
        float d = (v - mc.ql[k]) * 127.0f + mc.acc[k];
        int steps = (int)d;
        mc.acc[k] = d - (float)steps;
        mc.ql[k] = v;
        pv[mp(m, QL_P[q])] = v;
        if (mc.fw && !mc.fw->dead()) mc.fw->turn(ROLE_OF_SLOT[k], steps);
    }
    void ql_name(int m, int q, char *buf, int n) {
        const int k = SLOT_OF_QL[q];
        const char *l = k >= 0 ? M[m].lab[k] : "";
        snprintf(buf, n, "%s", l[0] ? l : QL_FALLBACK[q]);
    }
    float ql_value(int m, int q) { return q == Q_MASTER ? M[m].lvl : M[m].ql[SLOT_OF_QL[q]]; }
    void refresh_labels() {   /* one machine per call, in turn */
        const int m = label_turn = (label_turn + 1) & 3;
        Machine &mc = M[m];
        if (!mc.fw || mc.fw->dead()) return;
        int e = mc.fw->labels_epoch();
        if (e == mc.epoch) return;
        mc.epoch = e;
        for (int q = 0; q < 7; q++) {
            char l[24];
            mc.fw->label(ROLE_OF_SLOT[q], l, sizeof l);
            std::string u = upper(l);
            snprintf(mc.lab[q], sizeof mc.lab[q], "%s", u.c_str());
        }
        for (int q = 0; q < 8; q++) { changed(mp(m, QL_P[q])); changed(mp(m, P_A_QN1) + q); }
        bump();
    }

    /* ---------------------------------------------------------------------------------------- MIDI */
    void midi_to(int m, const uint8_t *msg, int len) {
        Machine &mc = M[m];
        if (!mc.fw || mc.fw->dead() || len < 1) return;
        const uint8_t st = msg[0];
        if (st >= 0xf8) { mc.fw->midi_packet(0x0fu | (uint32_t)st << 8); return; }
        if (st < 0x80 || st >= 0xf0) return;
        const uint32_t kind = st >> 4;
        if (kind == 12 || kind == 13) { if (len >= 2) mc.fw->midi_packet(kind | (uint32_t)st << 8 | (uint32_t)(msg[1] & 0x7f) << 16); return; }
        if (len >= 3) mc.fw->midi_packet(kind | (uint32_t)st << 8 | (uint32_t)(msg[1] & 0x7f) << 16 | (uint32_t)(msg[2] & 0x7f) << 24);
    }
    void realtime(uint8_t b) { for (int m = 0; m < 4; m++) midi_to(m, &b, 1); }

    /* ---------------------------------------------------------------------------------------- screens */
    void placeholder(int m) {   /* an empty machine still shows something: its letter and what it is doing */
        const char *st = M[m].status;
        char key[32];
        snprintf(key, sizeof key, "%c%s", MNAME[m], st);
        if (!strcmp(key, lcd_drawn[m])) return;
        snprintf(lcd_drawn[m], sizeof lcd_drawn[m], "%s", key);
        uint16_t *img = ph_img;
        for (int i = 0; i < FW_LCD_PX; i++) img[i] = 0x0841;
        char letter[2] = {MNAME[m], 0};
        font_draw(img, 240, 240, letter, 120, 70, 14, 0xb41f);   /* the accent purple */
        font_draw(img, 240, 240, st[0] ? st : "EMPTY", 120, 190, 3, 0xef5c);
        pthread_mutex_lock(&lcd_mu);
        memcpy(lcd[m], img, sizeof ph_img);
        lcd_seq[m]++;
        pthread_mutex_unlock(&lcd_mu);
    }
    void copy_screens() {
        for (int m = 0; m < 4; m++) {
            Machine &mc = M[m];
            if (!mc.fw || mc.fw->dead() || mc.status[0]) { placeholder(m); continue; }
            lcd_drawn[m][0] = 0;
            if (pthread_mutex_trylock(&lcd_mu)) continue;
            mc.fw->lcd(lcd[m]);
            lcd_seq[m]++;
            pthread_mutex_unlock(&lcd_mu);
        }
    }

    /* ---------------------------------------------------------------------------------------- loader */
    void list_now() {
        Job *j = new Job();
        j->type = Job::LIST;
        pthread_mutex_lock(&ld_mu);
        j->path = ld_dir;
        pthread_mutex_unlock(&ld_mu);
        j->m = setups_mode();
        post(j);
    }
    void go(const std::string &d, const std::string &root) {
        pthread_mutex_lock(&ld_mu);
        ld_dir = d;
        if (!root.empty()) ld_place_root = root;
        ld_cur = 0; ld_top = 0;
        std::string pr = ld_place_root;
        pthread_mutex_unlock(&ld_mu);
        list_now();
        FILE *f = fopen((dir + "/user/last_folder.txt").c_str(), "w");   /* the loader opens here next time */
        if (f) { fprintf(f, "%s\n%s\n", d.c_str(), pr.c_str()); fclose(f); }
    }
    void up() {
        pthread_mutex_lock(&ld_mu);
        std::string d = ld_dir, root = ld_place_root;
        pthread_mutex_unlock(&ld_mu);
        if (d == "places:") return;
        if (d.compare(0, 8, "factory:") == 0) { go(d == "factory:" ? "places:" : "factory:", ""); return; }
        if (d == root || d == "/" || d.empty()) { go("places:", ""); return; }
        size_t s = d.rfind('/');
        go(s == 0 ? "/" : s == std::string::npos ? "places:" : d.substr(0, s), "");
    }
    int count() { pthread_mutex_lock(&ld_mu); int n = (int)ld_list.size(); pthread_mutex_unlock(&ld_mu); return n; }
    /* the bar's position for a row: the whole list spread over the whole bar (top row = top of the bar) */
    /* kept 2 short of each end, so a wheel click is never stopped by the end of the parameter's range: right at the top of the
     * list (bar at the top), turning right still raises the value by one and moves down a row */
    static float bar_of(int cur, int n) {
        const float lo = LD_BAR_LO, hi = LD_BAR_HI;
        return n > 1 ? hi - (hi - lo) * (float)cur / (float)(n - 1) : hi;
    }
    /* report: tell the host where the bar now is (wheel, Q-Link, a new list); not while a finger drags it, so the bar never
     * jumps back under the finger */
    void cursor(int c, bool report, float drag_v = -1.0f) {
        pthread_mutex_lock(&ld_mu);
        int n = (int)ld_list.size();
        const int was = ld_cur;
        ld_cur = n ? std::max(0, std::min(n - 1, c)) : 0;
        if (ld_cur < ld_top) ld_top = ld_cur;
        if (ld_cur >= ld_top + LD_ROWS) ld_top = ld_cur - LD_ROWS + 1;
        const float v = drag_v >= 0.0f ? drag_v : bar_of(ld_cur, n);
        pthread_mutex_unlock(&ld_mu);
        pv[P_LD_SEL] = v;
        ld_sel_last = v;
        if (report) changed(P_LD_SEL);
        if (ld_cur == was && drag_v >= 0.0f) return;   /* the finger moved within the same row: nothing to redraw */
        for (int r = 0; r < LD_ROWS; r++) changed(P_LD_ROW_1 + r);
        info_changed();
        if (ld_tab) tab_report();
        bump();
    }
    void open_entry(const Entry &e) {
        switch (e.kind) {
        case 5: up(); break;
        case 0: go(e.path, e.path.compare(0, 8, "factory:") ? (ld_dir_is_places() ? e.path : std::string()) : std::string()); break;
        default: load_entry(e); break;
        }
    }
    bool ld_dir_is_places() { pthread_mutex_lock(&ld_mu); bool r = ld_dir == "places:"; pthread_mutex_unlock(&ld_mu); return r; }
    void row_tap(int r) {
        pthread_mutex_lock(&ld_mu);
        int i = ld_top + r;
        bool ok = i >= 0 && i < (int)ld_list.size();
        Entry e = ok ? ld_list[(size_t)i] : Entry();
        bool again = ok && i == ld_cur;
        pthread_mutex_unlock(&ld_mu);
        if (!ok) return;
        if (e.kind == 0 || e.kind == 5) { open_entry(e); return; }
        if (again) load_entry(e);   /* a second tap on the highlighted file loads it */
        else cursor(i, true);
    }
    void load_selected() {
        pthread_mutex_lock(&ld_mu);
        bool ok = ld_cur >= 0 && ld_cur < (int)ld_list.size();
        Entry e = ok ? ld_list[(size_t)ld_cur] : Entry();
        pthread_mutex_unlock(&ld_mu);
        if (ok) open_entry(e);
    }
    void load_entry(const Entry &e) {
        int t = target();
        int mask = t == 4 ? 15 : 1 << t;
        if (e.kind == 1) {
            std::string slug = e.path.substr(e.path.rfind('/') + 1);
            slug = slug.substr(0, slug.size() - 5);
            for (int m = 0; m < 4; m++) if (mask & 1 << m) load(m, e.path, slug);
            msg("LOADING " + engine_display(slug) + (t == 4 ? " INTO ALL" : std::string(" INTO ") + MNAME[t]));
            close_loader();
        } else if (e.kind == 2 || e.kind == 3 || e.kind == 4) {
            Job *j = new Job();
            j->type = e.kind == 2 ? Job::LOAD_MACHINE_FILE : e.kind == 3 ? Job::LOAD_SETUP_FILE : Job::LOAD_FACTORY;
            j->path = e.path;
            j->mask = mask;
            j->factory = e.kind == 4 ? atoi(e.path.c_str() + e.path.rfind('#') + 1) : -1;
            for (int m = 0; m < 4; m++) if ((e.kind != 2 || (mask & 1 << m))) { M[m].ticket++; snprintf(M[m].status, sizeof M[m].status, "LOADING"); }
            post(j);
            msg("LOADING " + upper(e.name));
            close_loader();
        }
    }
    SetupData snapshot(int mask, bool with_flash) {
        SetupData s;
        s.sel = sel;
        for (int m = 0; m < 4; m++) {
            if (!(mask & 1 << m)) continue;
            MachineData &d = s.m[m];
            d.index = m;
            d.slug = M[m].slug;
            d.path = M[m].path;
            d.ch = M[m].ch;
            d.lvl = M[m].lvl;
            d.pan = M[m].pan; d.mute = M[m].mute; d.solo = M[m].solo;
            for (int q = 0; q < 7; q++) d.ql[q] = M[m].ql[q];
            if (with_flash && M[m].fw && !M[m].fw->dead() && !M[m].status[0]) {
                uint8_t *b; uint32_t n;
                if (M[m].fw->flash_copy(&b, &n)) { d.flash.assign(b, b + n); free(b); }
            }
            s.count++;
        }
        return s;
    }
    void save() {
        pthread_mutex_lock(&ld_mu);
        std::string d = ld_dir;
        pthread_mutex_unlock(&ld_mu);
        if (d.compare(0, 7, "places:") == 0 || d.compare(0, 8, "factory:") == 0) {   /* no real folder open: the plugin's own */
            d = dir + "/user/" + (setups_mode() ? "setups" : "machines");
            mkdirs(d);
            go(d, dir + "/user");
        }
        Job *j = new Job();
        j->type = Job::SAVE;
        j->path = d;
        int t = target();
        if (setups_mode()) { j->data = snapshot(15, true); j->data.kind = FILE_SETUP; j->m = -1; }
        else { j->mask = t == 4 ? 15 : 1 << t; j->data = snapshot(j->mask, true); j->data.kind = FILE_MACHINE; }
        post(j);
    }
    void new_folder() {
        pthread_mutex_lock(&ld_mu);
        std::string d = ld_dir;
        pthread_mutex_unlock(&ld_mu);
        if (d.compare(0, 7, "places:") == 0 || d.compare(0, 8, "factory:") == 0) { msg("OPEN A FOLDER FIRST"); return; }
        Job *j = new Job();
        j->type = Job::MKDIR;
        j->path = d;
        post(j);
    }
    void row_text(int r, char *buf, int n) {
        pthread_mutex_lock(&ld_mu);
        int i = ld_top + r;
        if (i >= 0 && i < (int)ld_list.size()) {
            const Entry &e = ld_list[(size_t)i];
            std::string t = e.kind == 5 ? "..  BACK" : e.kind == 0 ? clip(e.name, 26) + "  >" : (favs.count(e.path) ? "* " : "") + clip(e.name, 30);
            snprintf(buf, n, "%s", t.c_str());
        } else snprintf(buf, n, " ");
        pthread_mutex_unlock(&ld_mu);
    }
    void path_text(char *buf, int n) {
        pthread_mutex_lock(&ld_mu);
        if (now_s() < ld_msg_until) { snprintf(buf, n, "%s", clip(ld_msg, 24).c_str()); pthread_mutex_unlock(&ld_mu); return; }
        std::string d = ld_dir, t;
        if (d == "places:") t = "PLACES";
        else if (d == "factory:") t = "FACTORY SETUPS";
        else if (d.compare(0, 8, "factory:") == 0) t = "FACTORY  >  " + d.substr(8);
        else {   /* the last two folders (the box is narrower since COVERS / FAV sit beside it) */
            std::vector<std::string> parts;
            size_t s = 0;
            while (s < d.size()) { size_t e = d.find('/', s); if (e == std::string::npos) e = d.size(); if (e > s) parts.push_back(d.substr(s, e - s)); s = e + 1; }
            size_t from = parts.size() > 2 ? parts.size() - 2 : 0;
            for (size_t k = from; k < parts.size(); k++) t += (k > from ? "  >  " : "") + upper(parts[k]);
            if (t.empty()) t = "/";
        }
        if (t.size() > 24) t = ".." + t.substr(t.size() - 22);   /* the end of the path counts most */
        snprintf(buf, n, "%s", t.c_str());
        pthread_mutex_unlock(&ld_mu);
    }
};

/* ------------------------------------------------------------------------------------------------ the worker */
static std::vector<std::string> place_roots(const Plug *s) {
    std::vector<std::string> r;
    const char *bases[] = {"/media", "/mnt", "/run/media"};
    for (const char *b : bases) {
        DIR *d = opendir(b);
        if (!d) continue;
        struct dirent *e;
        std::vector<std::string> v;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.') continue;
            std::string p = std::string(b) + "/" + e->d_name;
            if (is_dir(p)) v.push_back(p);
        }
        closedir(d);
        std::sort(v.begin(), v.end());
        r.insert(r.end(), v.begin(), v.end());
    }
    if (is_dir("/sdcard")) r.push_back("/sdcard");
    /* the Gen2 MPCs' internal drives (no /sdcard there): /nvme on a Live III / XL, /storage on a One G2 / Key 37 G2 */
    if (is_dir("/nvme")) r.push_back("/nvme");
    if (is_dir("/storage")) r.push_back("/storage");
    (void)s;
    return r;
}

static bool find_slug(const std::string &d, const std::string &file, int depth, std::string &out) {
    if (depth < 0) return false;
    std::string f = d + "/" + file;
    if (is_file(f)) { out = f; return true; }
    DIR *dd = opendir(d.c_str());
    if (!dd) return false;
    struct dirent *e;
    std::vector<std::string> sub;
    while ((e = readdir(dd))) {
        if (e->d_name[0] == '.') continue;
        if (e->d_type == DT_DIR || (e->d_type == DT_UNKNOWN && is_dir(d + "/" + e->d_name))) sub.push_back(d + "/" + e->d_name);
    }
    closedir(dd);
    std::sort(sub.begin(), sub.end());
    for (auto &x : sub) if (find_slug(x, file, depth - 1, out)) return true;
    return false;
}

/* where an engine is, by its file name: the path it came from, the folders engines were loaded from before, the plugin's
 * own engines folder, and an FM1EXXL folder on any drive (a few levels deep). An engine file (.fm1x) is looked for first,
 * then the firmware's .rfm1 (run under wasm3, rfm1_wasm.c): the same firmware, the native one faster. */
static std::string resolve_ext(Plug *s, const std::string &slug, const char *ext);
static std::string resolve(Plug *s, const std::string &slug, const std::string &hint) {
    if (!hint.empty() && is_file(hint) && (ends_with(hint, (slug + ".fm1x").c_str()) || ends_with(hint, (slug + ".rfm1").c_str())))
        return hint;
    std::string out = resolve_ext(s, slug, ".fm1x");
    return out.empty() ? resolve_ext(s, slug, ".rfm1") : out;
}
static std::string resolve_ext(Plug *s, const std::string &slug, const char *ext) {
    std::string file = slug + ext, out;
    std::vector<std::string> roots;
    FILE *f = fopen((s->dir + "/user/engine_folders.txt").c_str(), "r");
    if (f) {
        char line[700];
        while (fgets(line, sizeof line, f)) { line[strcspn(line, "\r\n")] = 0; if (line[0]) roots.push_back(line); }
        fclose(f);
    }
    roots.push_back(s->dir + "/engines");
    for (auto &r : roots) if (is_file(r + "/" + file)) return r + "/" + file;
    for (auto &p : place_roots(s)) {
        if (find_slug(p + "/FM1EXXL", file, 4, out)) return out;
        DIR *d = opendir(p.c_str());
        if (!d) continue;
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.') continue;
            std::string q = p + "/" + e->d_name + "/FM1EXXL";
            if (is_dir(q) && find_slug(q, file, 4, out)) { closedir(d); return out; }
        }
        closedir(d);
    }
    if (find_slug(s->dir + "/engines", file, 4, out)) return out;
    return "";
}

static void remember_folder(Plug *s, const std::string &path) {
    std::string d = path.substr(0, path.rfind('/'));
    std::string fn = s->dir + "/user/engine_folders.txt";
    std::vector<std::string> v;
    FILE *f = fopen(fn.c_str(), "r");
    if (f) {
        char line[700];
        while (fgets(line, sizeof line, f)) { line[strcspn(line, "\r\n")] = 0; if (line[0] && d != line) v.push_back(line); }
        fclose(f);
    }
    v.insert(v.begin(), d);
    if (v.size() > 12) v.resize(12);
    f = fopen(fn.c_str(), "w");
    if (!f) return;
    for (auto &x : v) fprintf(f, "%s\n", x.c_str());
    fclose(f);
}

static void do_load(Plug *s, int m, const std::string &path0, const std::string &slug, const std::vector<uint8_t> &flash, unsigned ticket) {
    Fw *f = new Fw();
    std::string path = resolve(s, slug, path0);
    if (path.empty()) snprintf(f->err, sizeof f->err, "MISSING %s", engine_display(slug).c_str());
    else if (f->open(path.c_str(), (s->dir + "/cache").c_str()) && f->boot(flash.empty() ? nullptr : flash.data(), (uint32_t)flash.size())) { f->err[0] = 0; remember_folder(s, path); }
    else if (!f->err[0]) snprintf(f->err, sizeof f->err, "could not start");
    if (f->err[0]) { Fw *g = new Fw(); snprintf(g->err, sizeof g->err, "%s", f->err); delete f; f = g; }
    if (s->M[m].ticket.load() != ticket) { delete f; return; }   /* something newer was asked for meanwhile */
    Fw *old = s->M[m].ready.exchange(f);
    delete old;
}

static void apply_setup(Plug *s, const SetupData &d, int mask) {
    for (int m = 0; m < 4; m++) {
        if (!(mask & 1 << m) || d.m[m].index < 0) continue;
        if (d.m[m].slug.empty()) {   /* the setup leaves this machine empty */
            unsigned t = s->M[m].ticket.load();
            Fw *g = new Fw();
            snprintf(g->err, sizeof g->err, "EMPTY");
            if (s->M[m].ticket.load() == t) { Fw *old = s->M[m].ready.exchange(g); delete old; } else delete g;
            continue;
        }
        do_load(s, m, d.m[m].path, d.m[m].slug, d.m[m].flash, s->M[m].ticket.load());
    }
    pthread_mutex_lock(&s->pend_mu);
    s->pend_data = d;
    for (auto &x : s->pend_data.m) x.flash.clear();
    s->pend_mask = mask;
    s->pend = true;
    pthread_mutex_unlock(&s->pend_mu);
}

static int entry_order(const Entry &a, const Entry &b) {
    if ((a.kind == 5) != (b.kind == 5)) return a.kind == 5;
    if ((a.kind == 0) != (b.kind == 0)) return a.kind == 0;
    return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
}

/* "key=value" lines of an engine's covers/<name>.txt (name, version, author, licence) */
static void read_meta(const std::string &p, Entry &e) {
    FILE *f = fopen(p.c_str(), "r");
    if (!f) return;
    char b[400];
    while (fgets(b, sizeof b, f)) {
        b[strcspn(b, "\r\n")] = 0;
        char *q = strchr(b, '=');
        if (!q) continue;
        *q++ = 0;
        if (!strcmp(b, "name")) e.title = upper(q);
        else if (!strcmp(b, "version")) e.ver = q;
        else if (!strcmp(b, "author")) e.auth = q;
        else if (!strcmp(b, "licence")) e.lic = q;
    }
    fclose(f);
}
/* an engine's cover: <engine>.png or .jpg beside it (yours), else covers/<engine>.png in the pack (one folder up) */
static std::string g_plug_dir;   /* the plugin's own folder: its covers/ is the last place a cover or its notes are looked for */
/* a cover and its notes (name, version, author, licence) for engine <stem>: beside the engine, in covers/ inside the engines
 * folder, in covers/ next to the engines folder, then in the plugin's own covers/. The notes are looked for in the same
 * places, separately, so a folder with only the pictures still gets them. */
static void find_cover(const std::string &d, const std::string &stem, Entry &e) {
    const std::string dirs[] = {d + "/", d + "/covers/", d.substr(0, d.rfind('/')) + "/covers/",
                                g_plug_dir.empty() ? std::string() : g_plug_dir + "/covers/"};
    for (const std::string &x : dirs) {
        if (x.empty()) continue;
        if (e.cover.empty()) {
            if (is_file(x + stem + ".png")) e.cover = x + stem + ".png";
            else if (is_file(x + stem + ".jpg")) e.cover = x + stem + ".jpg";
        }
        if (e.ver.empty() && e.title.empty() && is_file(x + stem + ".txt")) read_meta(x + stem + ".txt", e);
    }
}

static void do_list(Plug *s, const std::string &d, bool setups) {
    std::vector<Entry> v;
    if (d == "places:") {
        v.push_back({"FACTORY SETUPS", "factory:", 0});
        v.push_back({"PLUGIN FOLDER", s->dir + "/user", 0});
        if (is_dir(s->dir + "/engines")) v.push_back({"PLUGIN ENGINES", s->dir + "/engines", 0});
        for (auto &p : place_roots(s)) v.push_back({upper(p.substr(p.rfind('/') + 1)), p, 0});
    } else if (d == "factory:") {
        v.push_back({"", "", 5});
        std::vector<std::string> seen;
        for (int i = 0; i < N_FACTORY; i++)
            if (std::find(seen.begin(), seen.end(), FACTORY[i].folder) == seen.end()) {
                seen.push_back(FACTORY[i].folder);
                v.push_back({FACTORY[i].folder, std::string("factory:") + FACTORY[i].folder, 0});
            }
    } else if (d.compare(0, 8, "factory:") == 0) {
        v.push_back({"", "", 5});
        for (int i = 0; i < N_FACTORY; i++)
            if (d.substr(8) == FACTORY[i].folder) v.push_back({FACTORY[i].name, "factory:#" + std::to_string(i), 4});
    } else {
        v.push_back({"", "", 5});
        DIR *dd = opendir(d.c_str());
        if (dd) {
            struct dirent *e;
            while ((e = readdir(dd)) && v.size() < 4000) {
                if (e->d_name[0] == '.') continue;
                std::string n = e->d_name, p = d + "/" + n;
                bool dir = e->d_type == DT_DIR || (e->d_type == DT_UNKNOWN && is_dir(p));
                if (dir) {
                    if (!strcasecmp(n.c_str(), "covers")) continue;   /* the cover pictures' folder is not a place to load from */
                    v.push_back({upper(n), p, 0});
                    continue;
                }
                if (!setups && (ends_with(n, ".fm1x") || ends_with(n, ".rfm1"))) {   /* .rfm1: run under wasm3 */
                    Entry en{engine_display(n.substr(0, n.size() - 5)) + (ends_with(n, ".rfm1") ? " (RFM1)" : ""), p, 1};
                    find_cover(d, n.substr(0, n.size() - 5), en);
                    v.push_back(en);
                }
                else if (!setups && ends_with(n, ".fm1m")) v.push_back({upper(n.substr(0, n.size() - 5)), p, 2});
                else if (setups && ends_with(n, ".fm1s")) v.push_back({upper(n.substr(0, n.size() - 5)), p, 3});
            }
            closedir(dd);
        }
    }
    std::stable_sort(v.begin(), v.end(), entry_order);
    pthread_mutex_lock(&s->ld_mu);
    if (s->fav_only) {   /* only the favourites, plus the folders and the way back up */
        std::vector<Entry> f;
        for (auto &e : v) if (e.kind == 5 || e.kind == 0 || s->favs.count(e.path)) f.push_back(e);   /* folders stay: you can still go anywhere */
        v.swap(f);
    }
    if (s->ld_dir == d) {
        s->ld_ver++;
        s->ld_list.swap(v);
        if (s->ld_cur >= (int)s->ld_list.size()) s->ld_cur = 0;
        s->ld_dirty = true;
    }
    pthread_mutex_unlock(&s->ld_mu);
}

static std::string next_name(const std::string &d, const std::string &stem, const char *ext) {
    for (int i = 1; i < 100000; i++) {
        char b[64];
        snprintf(b, sizeof b, "%s %03d%s", stem.c_str(), i, ext);
        if (!is_file(d + "/" + b) && !is_dir(d + "/" + b)) return b;
    }
    return stem + ext;
}

static void *worker_main(void *p) {
    Plug *s = (Plug *)p;
    nice(5);
    for (;;) {
        pthread_mutex_lock(&s->job_mu);
        while (s->jobs.empty() && !s->quit) pthread_cond_wait(&s->job_cv, &s->job_mu);
        if (s->quit && s->jobs.empty()) { pthread_mutex_unlock(&s->job_mu); break; }
        Job *j = s->jobs.front();
        s->jobs.erase(s->jobs.begin());
        pthread_mutex_unlock(&s->job_mu);
        switch (j->type) {
        case Job::LOAD: {
            if (!j->proj.empty() && j->flash.empty()) {   /* a project: its firmware memory is in the plugin's project file */
                SetupData mem;
                if (setup_read(j->proj.c_str(), mem) && mem.m[j->m].index == j->m && mem.m[j->m].slug == j->slug) j->flash.swap(mem.m[j->m].flash);
            }
            do_load(s, j->m, j->path, j->slug, j->flash, j->ticket);
            break;
        }
        case Job::FREE: delete j->dead_fw; break;
        case Job::LIST: do_list(s, j->path, j->m != 0); break;
        case Job::MKDIR: {
            std::string n = next_name(j->path, "FOLDER", "");
            if (mkdir((j->path + "/" + n).c_str(), 0755) == 0) { s->msg("NEW FOLDER: " + n); do_list(s, j->path, s->setups_mode()); }
            else s->msg("CAN'T MAKE A FOLDER HERE");
            break;
        }
        case Job::SAVE: {
            int saved = 0;
            std::string last;
            if (j->data.kind == FILE_PROJECT) {   /* quietly, under the project's id */
                setup_write((j->path + "/" + j->data.name + ".fm1p").c_str(), j->data);
                break;
            }
            if (j->data.kind == FILE_SETUP) {
                std::string n = next_name(j->path, "SETUP", ".fm1s");
                j->data.name = n.substr(0, n.size() - 5);
                if (setup_write((j->path + "/" + n).c_str(), j->data)) { saved++; last = j->data.name; }
            } else {
                for (int m = 0; m < 4; m++) {
                    if (!(j->mask & 1 << m)) continue;
                    SetupData one;
                    one.kind = FILE_MACHINE;
                    one.m[0] = j->data.m[m];
                    one.m[0].index = 0;
                    std::string base, ver;
                    split_name(j->data.m[m].slug.empty() ? std::string("EMPTY") : engine_display(j->data.m[m].slug), base, ver);
                    std::string n = next_name(j->path, base, ".fm1m");
                    one.name = n.substr(0, n.size() - 5);
                    if (setup_write((j->path + "/" + n).c_str(), one)) { saved++; last = one.name; }
                }
            }
            s->msg(saved ? "SAVED: " + last : "CAN'T SAVE HERE");
            do_list(s, j->path, j->data.kind == FILE_SETUP);
            break;
        }
        case Job::LOAD_SETUP_FILE: {
            SetupData d;
            if (setup_read(j->path.c_str(), d)) apply_setup(s, d, 15);
            else s->msg("CAN'T READ THAT FILE");
            break;
        }
        case Job::LOAD_MACHINE_FILE: {
            SetupData d;
            if (setup_read(j->path.c_str(), d) && d.m[0].index == 0) {
                SetupData all;
                for (int m = 0; m < 4; m++) { all.m[m] = d.m[0]; all.m[m].index = m; }
                all.sel = s->sel;
                all.kind = FILE_MACHINE;
                apply_setup(s, all, j->mask);
            } else s->msg("CAN'T READ THAT FILE");
            break;
        }
        case Job::LOAD_FACTORY: {
            if (j->factory < 0 || j->factory >= N_FACTORY) break;
            const FactorySetup &F = FACTORY[j->factory];
            SetupData d;
            d.name = F.name;
            d.sel = s->sel;
            for (int m = 0; m < 4; m++) { d.m[m].index = m; d.m[m].slug = F.slug[m]; d.m[m].ch = m + 1; d.m[m].lvl = F.lvl[m]; }
            apply_setup(s, d, 15);
            break;
        }
        }
        delete j;
        s->bump();
    }
    return nullptr;
}

/* ------------------------------------------------------------------------------------------------ overlay hooks */
static unsigned ovl_fetch(void *ctx, int m, uint16_t *dst) {
    Plug *s = (Plug *)ctx;
    pthread_mutex_lock(&s->lcd_mu);
    memcpy(dst, s->lcd[m & 3], sizeof s->lcd[0]);
    unsigned q = s->lcd_seq[m & 3];
    pthread_mutex_unlock(&s->lcd_mu);
    return q;
}
static int ovl_selected(void *ctx) { return ((Plug *)ctx)->sel; }
static int ovl_cursor(void *ctx, int *n, unsigned *ver) {
    Plug *s = (Plug *)ctx;
    pthread_mutex_lock(&s->ld_mu);
    int c = s->ld_cur;
    *n = (int)s->ld_list.size();
    *ver = s->ld_ver;
    pthread_mutex_unlock(&s->ld_mu);
    return c;
}
static void ovl_loader_tab(void *ctx, int on) {
    ((Plug *)ctx)->ld_tab = on;   /* reported from the audio thread (render), which owns the change list */
}
static int ovl_entry(void *ctx, int i, int *kind, char *cover, int cn, char *title, int tn) {
    Plug *s = (Plug *)ctx;
    pthread_mutex_lock(&s->ld_mu);
    int ok = i >= 0 && i < (int)s->ld_list.size();
    if (ok) {
        const Entry &e = s->ld_list[(size_t)i];
        *kind = e.kind;
        snprintf(cover, cn, "%s", e.cover.c_str());
        snprintf(title, tn, "%s", e.kind == 5 ? "UP" : (e.title.empty() ? e.name : e.title).c_str());
    }
    pthread_mutex_unlock(&s->ld_mu);
    return ok;
}
static void ovl_levels(void *ctx, float pk[8]) {   /* a harmless race with render: a meter may miss one block's peak */
    Plug *s = (Plug *)ctx;
    for (int i = 0; i < 8; i++) { pk[i] = s->peak[i]; s->peak[i] = 0; }
}

/* ------------------------------------------------------------------------------------------------ the engine interface */
static void *create(const char *data_dir) {
    Plug *s = new Plug();
    s->t_create = now_s();
    s->dir = data_dir && data_dir[0] ? data_dir : "/tmp/fm1exxl";
    if (g_plug_dir.empty()) g_plug_dir = s->dir;
    mkdirs(s->dir + "/user/projects");
    pthread_mutex_init(&s->job_mu, nullptr);
    pthread_cond_init(&s->job_cv, nullptr);
    pthread_mutex_init(&s->pend_mu, nullptr);
    pthread_mutex_init(&s->ld_mu, nullptr);
    pthread_mutex_init(&s->lcd_mu, nullptr);
    memset(s->chg_flag, 0, sizeof s->chg_flag);
    memset(s->lcd_drawn, 0, sizeof s->lcd_drawn);
    for (int i = 0; i < P_COUNT; i++) { s->pv[i] = 0; s->trig_t[i] = 0; }
    s->pv[P_LD_M_FW] = 1;
    s->pv[P_LD_SEL] = LD_BAR_HI; s->ld_sel_last = LD_BAR_HI;
    s->pv[P_A_SEL] = 1;
    s->pv[P_LD_T_A] = 1;
    memset(s->note_owner, -1, sizeof s->note_owner);
    for (int i = 0; i < P_COUNT; i++) s->latch_on_t[i] = s->latch_off_t[i] = 0;
    for (int m = 0; m < 4; m++) {
        s->M[m].ch = m + 1;
        for (int q = 0; q < 8; q++) s->pv[mp(m, QL_P[q])] = 0.5f;
        s->pv[mp(m, P_A_LVL)] = 0.8f;
        s->pv[mp(m, P_A_PAN)] = 0.5f;
    }
    unsigned long long r = (unsigned long long)time(nullptr) ^ ((unsigned long long)getpid() << 20) ^ (unsigned long long)(uintptr_t)s;
    snprintf(s->project_id, sizeof s->project_id, "%016llx", r * 0x9E3779B97F4A7C15ULL);
    pthread_create(&s->worker, nullptr, worker_main, s);
    /* where the loader opens: an engines folder if one is found, else PLACES */
    std::string start = "places:", root;
    for (auto &p : place_roots(s)) if (is_dir(p + "/FM1EXXL")) { start = is_dir(p + "/FM1EXXL/engines") ? p + "/FM1EXXL/engines" : p + "/FM1EXXL"; root = p; break; }
    if (start == "places:" && is_dir(s->dir + "/engines")) { start = s->dir + "/engines"; root = start; }
    {   /* the folder the loader was last in, when it is still there */
        FILE *f = fopen((s->dir + "/user/last_folder.txt").c_str(), "r");
        char a[700] = {0}, b[700] = {0};
        if (f) {
            if (fgets(a, sizeof a, f)) a[strcspn(a, "\r\n")] = 0;
            if (fgets(b, sizeof b, f)) b[strcspn(b, "\r\n")] = 0;
            fclose(f);
            std::string d = a;
            if (!d.empty() && (d.compare(0, 7, "places:") == 0 || d.compare(0, 8, "factory:") == 0 || is_dir(d))) { start = d; root = b; }
        }
    }
    s->load_loader_prefs();
    s->pv[P_LD_FAVF] = s->fav_only;
    s->go(start, root);
    for (int m = 0; m < 4; m++) s->placeholder(m);
    ovl_source_t src = {s, ovl_fetch, ovl_selected, ovl_levels, ovl_cursor, ovl_entry, ovl_loader_tab};
    screens_start(&s->ovl, s->dir.c_str(), src);
    return s;
}

static void destroy(void *inst) {
    Plug *s = (Plug *)inst;
    screens_stop(&s->ovl);
    pthread_mutex_lock(&s->job_mu);
    s->quit = true;
    pthread_cond_signal(&s->job_cv);
    pthread_mutex_unlock(&s->job_mu);
    pthread_join(s->worker, nullptr);
    for (auto *j : s->jobs) delete j;
    for (int m = 0; m < 4; m++) { delete s->M[m].fw; delete s->M[m].ready.exchange(nullptr); }
    delete s;
}

static void midi(void *inst, const uint8_t *msg, int len) {
    Plug *s = (Plug *)inst;
    if (len < 1) return;
    if (msg[0] >= 0xf8) { s->realtime(msg[0]); return; }
    if (msg[0] < 0x80 || msg[0] >= 0xf0) return;
    /* the plugin track's notes (the Force's pads) play the selected machine; a note ends on the machine it began on */
    const int st = msg[0] & 0xf0, ch = msg[0] & 15;
    if ((st == 0x80 || st == 0x90) && len >= 3) {
        const int note = msg[1] & 0x7f;
        const bool on = st == 0x90 && msg[2] > 0;
        if (on) { s->note_owner[ch][note] = (int8_t)s->sel; s->midi_to(s->sel, msg, len); return; }
        const int m = s->note_owner[ch][note] >= 0 ? s->note_owner[ch][note] : s->sel;
        s->note_owner[ch][note] = -1;
        s->midi_to(m, msg, len);
        return;
    }
    if (st == 0xb0 && len >= 3 && (msg[1] == 120 || msg[1] == 123)) {   /* all sound / notes off: every machine */
        for (int m = 0; m < 4; m++) s->midi_to(m, msg, len);
        memset(s->note_owner[ch], -1, sizeof s->note_owner[ch]);
        return;
    }
    s->midi_to(s->sel, msg, len);
}

static bool tap(Plug *s, int p, float v, double gap = 0.2) {   /* a trigger fires once per tap (a tap can arrive as several writes) */
    if (v < 0.5f) return false;
    double t = now_s();
    if (t - s->trig_t[p] < gap) return false;
    s->trig_t[p] = t;
    return true;
}

static void restore_state(Plug *s, const char *val);

/* MUTE / SOLO: a tap arrives as two quick writes (0 -> 1 -> 0, or 1 -> 0 -> 1 when it was on); automation arrives as single
 * writes. Turning on: a 1 while off. Turning off: a 0 while on, applied by render() 150 ms later unless a 1 follows at once
 * (then it was a tap: off now). The 0 that echoes a tap that just turned it on is ignored. The state is reported back so the
 * tile stays lit while on. */
static void latch(Plug *s, int p, float v, bool &state) {
    const double t = now_s();
    if (v >= 0.5f) {
        if (!state) { state = true; s->latch_on_t[p] = t; s->latch_off_t[p] = 0; }
        else if (s->latch_off_t[p] > 0 && t - s->latch_off_t[p] < 0.4) { state = false; s->latch_off_t[p] = 0; s->latch_on_t[p] = 0; }
    } else if (state) {
        if (t - s->latch_on_t[p] >= 0.4) s->latch_off_t[p] = t;   /* a real 0 (or the first half of a tap off) */
    }
    s->pv[p] = state;
    s->changed(p);
}
static void latch_expire(Plug *s) {
    const double t = now_s();
    for (int m = 0; m < 4; m++) {
        const int ps[2] = {mp(m, P_A_MUTE), mp(m, P_A_SOLO)};
        bool *st[2] = {&s->M[m].mute, &s->M[m].solo};
        for (int k = 0; k < 2; k++)
            if (s->latch_off_t[ps[k]] > 0 && t - s->latch_off_t[ps[k]] >= 0.15) {
                s->latch_off_t[ps[k]] = 0;
                *st[k] = false;
                s->pv[ps[k]] = 0;
                s->changed(ps[k]);
            }
    }
    /* the loader's FAV and FAVOURITE: a 0 on the lit button that no 1 followed turns it off */
    if (s->latch_off_t[P_LD_FAVF] > 0 && t - s->latch_off_t[P_LD_FAVF] >= 0.15) {
        s->latch_off_t[P_LD_FAVF] = 0;
        if (s->fav_only) s->toggle_fav_only();
    }
    if (s->latch_off_t[P_LD_STAR] > 0 && t - s->latch_off_t[P_LD_STAR] >= 0.15) {
        s->latch_off_t[P_LD_STAR] = 0;
        if (s->cur_is_fav()) s->toggle_star();
        s->changed(P_LD_STAR);
    }
}

static void set_param(void *inst, const char *key, const char *val) {
    Plug *s = (Plug *)inst;
    if (!strcmp(key, "state")) { restore_state(s, val); return; }
    int p = -1;
    for (int i = 0; i < P_COUNT; i++) if (!strcmp(PKEY[i], key)) { p = i; break; }
    if (p < 0) return;
    float v = (float)atof(val);
    if (p == P_SEL) { s->select((int)lroundf(v)); return; }
    if (s->ld_tab && Plug::tab_ql(p)) {   /* the LOADER tab: Q-Link 1 scrolls the list; the other Q-Links do nothing there */
        if (p == P_A_LVL) { __atomic_add_fetch(&s->ovl.ql_turns, 1u, __ATOMIC_RELAXED); s->tab_scroll(v); }
        else s->changed(p);   /* put it back: nothing from another page moves */
        return;
    }
    if (p >= P_E_QL1 && p <= P_E_QL8) {   /* SCREENS' engine page: the selected machine's Q-Link */
        if (now_s() - s->t_create < 2.0) return;   /* the host restoring the mirror's old value must not move the machine */
        const int m = s->sel, q = p - P_E_QL1;
        v = std::max(0.0f, std::min(1.0f, v));
        s->ql_set(m, q, v);
        s->pv[p] = v;
        s->report(mp(m, QL_P[q]));   /* the machine page's knob follows */
        s->bump();
        return;
    }
    if (p >= P_A_LVL && p < P_A_LVL + 4 * S) {   /* a machine's own parameters */
        const int m = (p - P_A_LVL) / S, f = p - m * S;
        Machine &mc = s->M[m];
        if (f == P_A_LVL) {
            mc.lvl = std::max(0.0f, std::min(1.0f, v)); s->pv[p] = mc.lvl;
            if (m == s->sel) s->report(P_E_QL1 + Q_MASTER);
            return;
        }
        if (f == P_A_PAN) { mc.pan = std::max(0.0f, std::min(1.0f, v)); s->pv[p] = mc.pan; return; }
        if (f == P_A_MUTE) { latch(s, p, v, mc.mute); return; }
        if (f == P_A_SOLO) { latch(s, p, v, mc.solo); return; }
        if (f == P_A_SEL) {
            if (v >= 0.5f || m == s->sel) s->select(v >= 0.5f ? m : s->sel);
            if (m == s->sel) { s->pv[p] = 1; s->changed(p); }
            return;
        }
        for (int q = 0; q < 8; q++)
            if (f == QL_P[q]) { s->ql_set(m, q, v); if (m == s->sel) s->report(P_E_QL1 + q); return; }
        if (f >= P_A_B0 && f <= P_A_B13) {   /* a tap: pressed, let go 100 ms later (or held by HOLD) */
            const int b = f - P_A_B0;
            if (v >= 0.5f) {
                if (!tap(s, p, v, 0.06)) return;   /* the second write of the same tap comes within a few ms */
                if (s->hold_take(m, false, b)) return;
                if (mc.fw && !mc.fw->dead()) mc.fw->button(b, true);
                mc.hold[b] = 100; mc.up_asked[b] = true;
            }
            return;
        }
        if (f >= P_A_K0 && f <= P_A_K26) {   /* the FM-1 keyboard (KEYS view) */
            const int k = f - P_A_K0;
            if (v >= 0.5f) {
                if (!tap(s, p, v, 0.06)) return;
                if (s->hold_take(m, true, k)) return;
                if (mc.fw && !mc.fw->dead()) mc.fw->key(k, true);
                mc.khold[k] = 120; mc.kup[k] = true;
            }
            return;
        }
        if (f == P_A_HOLD) {   /* a tap arrives as two quick writes: the first of a burst is the tap */
            const double t = now_s();
            if (t - mc.hold_t > 0.35) { mc.hold_t = t; s->hold_tap(m); }
            else s->hold_report(m);
            return;
        }
        /* the page buttons: each tap flips its view (the host sends 1 on the tap and 0 when the button lets go) */
        if (f == P_A_GO_LD) {
            if (tap(s, p, v)) { mc.ld = !mc.ld; if (mc.ld) { s->set_target(m); s->list_now(); } s->views(); }
            return;
        }
        if (f == P_A_GO_ZOOM) return;
        if (f == P_A_UNLOAD) {   /* the machine goes back to EMPTY: its firmware stops and is freed */
            if (tap(s, p, v)) {
                if (mc.hold_state) s->hold_release(m);
                Fw *g = new Fw();
                snprintf(g->err, sizeof g->err, "EMPTY");
                mc.ticket++;
                Fw *old = mc.ready.exchange(g);
                delete old;
                s->msg(std::string(1, MNAME[m]) + ": UNLOADED");
            }
            return;
        }   /* 0.1.3: no SCREEN tile, the machine's screen has its own place on its page */
        if (f == P_A_GO_KEYS) { if (tap(s, p, v)) { mc.keys = !mc.keys; mc.zoom = false; s->views(); } return; }
        if (f == P_A_V) { s->views(); return; }   /* the plugin decides the views */
        return;
    }
    if (p == P_GO_LD) { if (tap(s, p, v)) { s->ld_scr = !s->ld_scr; if (s->ld_scr) { s->set_target(s->sel); s->list_now(); } s->views(); } return; }
    if (p == P_V1) { s->views(); return; }   /* the plugin decides the views */
    if (p == P_LD_M_FW || p == P_LD_M_SET) {
        bool set = (p == P_LD_M_SET) == (v >= 0.5f);
        s->set_opt(P_LD_M_SET, set); s->set_opt(P_LD_M_FW, !set);
        s->changed(p);
        s->list_now();
        s->bump();
        return;
    }
    if (p >= P_LD_T_A && p <= P_LD_T_ALL) { s->set_target(v >= 0.5f ? p - P_LD_T_A : s->target()); s->changed(p); s->bump(); return; }
    if (p == P_LD_PLACES) { if (tap(s, p, v)) s->go("places:", ""); return; }
    if (p == P_LD_UP) { if (tap(s, p, v)) s->up(); return; }
    if (p == P_LD_LOAD) { if (tap(s, p, v)) s->load_selected(); return; }
    if (p == P_LD_SAVE) { if (tap(s, p, v)) s->save(); return; }
    if (p == P_LD_NEWDIR) { if (tap(s, p, v)) s->new_folder(); return; }
    if (p == P_LD_BACK) { if (tap(s, p, v)) s->close_loader(); return; }
    if (p == P_LD_COV) { if (tap(s, p, v)) s->toggle_covers(); return; }
    if (p == P_LD_FAVF) {   /* lit while on: a tap on the lit button arrives as 1 -> 0 -> 1 or a 0, like MUTE */
        bool st = s->fav_only;
        latch(s, p, v, st);
        if (st != s->fav_only) s->toggle_fav_only();
        return;
    }
    if (p == P_LD_STAR) {   /* lit on a favourite: un-starring it is a tap on the lit button, as above */
        bool st = s->cur_is_fav(), was = st;
        latch(s, p, v, st);
        if (st != was) s->toggle_star();
        return;
    }
    if (p == P_VL) { s->views(); return; }   /* the plugin decides the views */
    if (p >= P_LD_ROW_1 && p <= P_LD_ROW_7) { if (tap(s, p, v)) s->row_tap(p - P_LD_ROW_1); return; }
    if (p == P_LD_SEL) {
        /* the list's row: the data wheel and the Q-Link step it one row a click (an int list), the scroll bar jumps */
        const int n = s->count();
        if (n < 1) return;
        v = std::max(0.0f, std::min((float)LD_SEL_TOP, v));
        const float d = v - s->ld_sel_last;
        pthread_mutex_lock(&s->ld_mu);
        const int cur = s->ld_cur;
        pthread_mutex_unlock(&s->ld_mu);
        if (fabsf(d) <= 1.5f) {   /* a wheel or Q-Link click: one row. Turned right (clockwise) = down the list, left = up */
            if (d != 0.0f) s->cursor(cur + (d > 0.0f ? 1 : -1), true);
        } else {                  /* the bar: the row under the finger, the whole list over the whole bar */
            const float f = (LD_BAR_HI - std::max((float)LD_BAR_LO, std::min((float)LD_BAR_HI, v))) / (float)(LD_BAR_HI - LD_BAR_LO);
            const int c = n > 1 ? (int)lroundf(f * (float)(n - 1)) : 0;
            s->cursor(c, false, v);
        }
        return;
    }
}

static int get_param(void *inst, const char *key, char *buf, int n) {
    Plug *s = (Plug *)inst;
    if (!strcmp(key, "display_rev")) return snprintf(buf, n, "%u", s->rev);
    if (!strcmp(key, "state")) {
        SetupData d = s->snapshot(15, true);
        d.kind = FILE_PROJECT;
        d.name = s->project_id;
        std::string t = "FM1EXXL 1\nid " + std::string(s->project_id) + "\nzoom " + std::to_string((int)s->M[0].zoom | (int)s->M[1].zoom << 1 | (int)s->M[2].zoom << 2 | (int)s->M[3].zoom << 3) + "\n" +
                        setup_text(d);
        Job *j = new Job();   /* the firmwares' own memory goes to a file of the plugin's, named by this project's id */
        j->type = Job::SAVE;
        j->path = s->dir + "/user/projects";
        j->data = d;
        j->data.kind = FILE_PROJECT;
        j->mask = 0;
        s->post(j);
        return snprintf(buf, n, "%s", t.c_str());
    }
    size_t kl = strlen(key);
    char base[64];
    int suffix = 0;   /* 1 _display, 2 _name, 3 _on */
    if (kl > 8 && !strcmp(key + kl - 8, "_display")) { suffix = 1; kl -= 8; }
    else if (kl > 5 && !strcmp(key + kl - 5, "_name")) { suffix = 2; kl -= 5; }
    else if (kl > 3 && !strcmp(key + kl - 3, "_on")) { suffix = 3; kl -= 3; }
    if (kl >= sizeof base) return 0;
    memcpy(base, key, kl);
    base[kl] = 0;
    int p = -1;
    for (int i = 0; i < P_COUNT; i++) if (!strcmp(PKEY[i], base)) { p = i; break; }
    if (p < 0) return 0;
    if (suffix == 3) {
        if (p < P_LD_ROW_1 || p > P_LD_ROW_7) return 0;
        pthread_mutex_lock(&s->ld_mu);
        int on = s->ld_top + (p - P_LD_ROW_1) == s->ld_cur && s->ld_cur < (int)s->ld_list.size();
        pthread_mutex_unlock(&s->ld_mu);
        return snprintf(buf, n, "%d", on);
    }
    if (s->ld_tab && Plug::tab_ql(p)) {   /* the LOADER tab's Q-Links: LIST and where you are */
        if (p != P_A_LVL) { if (suffix == 2 || suffix == 1) return snprintf(buf, n, " "); if (suffix) return 0; return snprintf(buf, n, "0.5"); }
        if (suffix == 2) return snprintf(buf, n, "LIST");
        if (suffix == 1) {
            pthread_mutex_lock(&s->ld_mu);
            const int c = s->ld_cur, t = (int)s->ld_list.size();
            pthread_mutex_unlock(&s->ld_mu);
            return snprintf(buf, n, "%d / %d", t ? c + 1 : 0, t);
        }
        if (suffix) return 0;
        return snprintf(buf, n, "0.5");
    }
    if (suffix == 2 && Plug::tab_ql(p)) {   /* their own names everywhere else, as before */
        const int m = (p - P_A_LVL) / S;
        return snprintf(buf, n, "%c %s", "ABCD"[m], p - m * S == P_A_LVL ? "LEVEL" : "PAN");
    }
    if (p >= P_E_QN1 && p <= P_E_QN8) {   /* its name on the SCREENS strip (the Q-Link's own screen adds the letter) */
        char t[32];
        s->ql_name(s->sel, p - P_E_QN1, t, sizeof t);
        return snprintf(buf, n, "%s", clip(t, 8).c_str());   /* as on the machine page (the lit tile says which machine) */
    }
    if (p >= P_E_QL1 && p <= P_E_QL8) {   /* the selected machine's Q-Link, named with its letter */
        const int m = s->sel, q = p - P_E_QL1;
        if (suffix == 2) {
            char t[32];
            s->ql_name(m, q, t, sizeof t);
            return snprintf(buf, n, "%c %s", MNAME[m], clip(t, 8).c_str());
        }
        if (suffix == 1) return q == Q_MASTER ? snprintf(buf, n, "%d%%", (int)lroundf(s->M[m].lvl * 100))
                                              : snprintf(buf, n, "%d", (int)lroundf(s->ql_value(m, q) * 127));
        return snprintf(buf, n, "%g", s->ql_value(m, q));
    }
    if (p >= P_A_LVL && p < P_A_LVL + 4 * S) {
        const int m = (p - P_A_LVL) / S, f = p - m * S;
        Machine &mc = s->M[m];
        for (int q = 0; q < 8; q++)
            if (f == QL_P[q]) {
                if (suffix == 2) { s->ql_name(m, q, buf, n); return (int)strlen(buf); }
                if (suffix == 1) return q == Q_MASTER ? snprintf(buf, n, "%d%%", (int)lroundf(mc.lvl * 100))
                                                      : snprintf(buf, n, "%d", (int)lroundf(s->ql_value(m, q) * 127));
                return snprintf(buf, n, "%g", s->ql_value(m, q));
            }
        if (f >= P_A_QN1 && f <= P_A_QN8) {
            char t[32];
            s->ql_name(m, f - P_A_QN1, t, sizeof t);
            return snprintf(buf, n, "%s", clip(t, 8).c_str());
        }
        if (f == P_A_PAN) {
            if (suffix != 1) return snprintf(buf, n, "%g", mc.pan);
            int pc = (int)lroundf((mc.pan - 0.5f) * 200.0f);
            return pc == 0 ? snprintf(buf, n, "C") : snprintf(buf, n, "%c %d", pc < 0 ? 'L' : 'R', abs(pc));
        }
        if (f == P_A_MUTE) return snprintf(buf, n, "%d", (int)mc.mute);
        if (f == P_A_SOLO) return snprintf(buf, n, "%d", (int)mc.solo);
        if (f == P_A_SEL) return snprintf(buf, n, "%d", m == s->sel);
        if (f == P_A_PLAY) return snprintf(buf, n, "%s", m == s->sel ? "PADS PLAY IT" : "TAP TO PLAY");
        if (f == P_A_HOLDCAP) {
            if (mc.hold_state == 1) return snprintf(buf, n, "TAP ONE");
            if (mc.hold_state == 2 && mc.held >= 0) {
                static const char *const BN[14] = {"OCT -", "OCT +", "FX", "SEL", "ENV", "LFO", "EDIT", "GLO", "HOME", "SAVE", "ARP", "SEQ", "PLAY", "REC"};
                static const char *const KN[27] = {"KEY 1", "OP1", "KEY 2", "OP2", "KEY 3", "OP3", "KEY 4", "KEY 5", "OP4", "KEY 6", "OP5", "KEY 7",
                                                   "KEY 8", "OP6", "KEY 9", "PIT", "KEY 10", "GLO", "KEY 11", "KEY 12", "MONO", "KEY 13", "POLY",
                                                   "KEY 14", "KEY 15", "BAR", "KEY 16"};
                return snprintf(buf, n, "%s", mc.held_key ? KN[mc.held] : BN[mc.held]);
            }
            return snprintf(buf, n, "HOLD");
        }
        std::string b, v;
        split_name(mc.slug.empty() ? std::string("") : mc.name, b, v);
        if (f == P_A_CAP) return snprintf(buf, n, "%c  %s", MNAME[m], clip(b.empty() ? std::string("EMPTY") : b, 14).c_str());
        if (f == P_A_NAME) return snprintf(buf, n, "%s", clip(b.empty() ? std::string("EMPTY") : b, 9).c_str());
        if (f == P_A_VER) return snprintf(buf, n, "%s", mc.status[0] ? mc.status : v.empty() ? " " : v.c_str());
        if (suffix) return 0;
        if ((f >= P_A_B0 && f <= P_A_B13) || (f >= P_A_K0 && f <= P_A_K26) || f == P_A_GO_LD || f == P_A_GO_ZOOM || f == P_A_GO_KEYS || f == P_A_UNLOAD)
            return snprintf(buf, n, "0");
        return snprintf(buf, n, "%g", s->pv[p]);
    }
    if (p == P_LD_PATH) { s->path_text(buf, n); return (int)strlen(buf); }
    if (p == P_CAP_LDV) return snprintf(buf, n, "%s", s->ld_covers ? "LIST" : "COVERS");   /* what the button switches to */
    if (p >= P_LD_I_TITLE && p <= P_LD_I_POS) { s->info_text(p - P_LD_I_TITLE, buf, n); return (int)strlen(buf); }
    if (p == P_LD_STAR) {   /* lit when the highlighted file is a favourite */
        pthread_mutex_lock(&s->ld_mu);
        bool ok = s->ld_cur >= 0 && s->ld_cur < (int)s->ld_list.size();
        std::string path = ok ? s->ld_list[(size_t)s->ld_cur].path : std::string();
        pthread_mutex_unlock(&s->ld_mu);
        if (suffix) return 0;
        return snprintf(buf, n, "%d", ok && s->is_fav(path) ? 1 : 0);
    }
    if (p == P_LD_FAVF || p == P_LD_COV) { if (suffix) return 0; return snprintf(buf, n, "%d", p == P_LD_FAVF ? (int)s->fav_only : 0); }
    if (p >= P_LD_ROW_1 && p <= P_LD_ROW_7) { s->row_text(p - P_LD_ROW_1, buf, n); return (int)strlen(buf); }
    if (p == P_LD_SEL) {
        if (suffix == 1) {
            pthread_mutex_lock(&s->ld_mu);
            int c = s->ld_cur + 1, t = (int)s->ld_list.size();
            pthread_mutex_unlock(&s->ld_mu);
            return snprintf(buf, n, "%d / %d", t ? c : 0, t);
        }
        return snprintf(buf, n, "%g", s->pv[p]);
    }
    if (PCAP[p]) return snprintf(buf, n, "%s", PCAP[p]);
    if (suffix) return 0;
    if (p >= P_LD_PLACES && p <= P_LD_BACK) return snprintf(buf, n, "0");
    if (p == P_GO_LD) return snprintf(buf, n, "0");
    return snprintf(buf, n, "%g", s->pv[p]);
}

static void restore_state(Plug *s, const char *val) {
    if (strncmp(val, "FM1EXXL 1\n", 10)) return;
    char id[24] = {0};
    const char *q = strstr(val, "\nid ");
    if (q) sscanf(q + 4, "%23s", id);
    if (id[0]) snprintf(s->project_id, sizeof s->project_id, "%s", id);
    q = strstr(val, "\nzoom ");
    const int zm = q ? atoi(q + 6) : 0;
    for (int m = 0; m < 4; m++) { s->M[m].zoom = zm >> m & 1; s->M[m].keys = false; }
    s->ld_scr = false;
    for (int m = 0; m < 4; m++) s->M[m].ld = false;
    SetupData d;
    setup_parse_text(d, val);
    std::string proj = s->dir + "/user/projects/" + std::string(s->project_id) + ".fm1p";   /* read by the worker */
    const int stride = P_B_SEL - P_A_SEL;
    for (int m = 0; m < 4; m++) {
        if (d.m[m].index != m) continue;
        Machine &mc = s->M[m];
        mc.ch = d.m[m].ch; mc.lvl = d.m[m].lvl;
        mc.pan = d.m[m].pan; mc.mute = d.m[m].mute; mc.solo = d.m[m].solo;
        for (int k = 0; k < 7; k++) { mc.ql[k] = d.m[m].ql[k]; mc.acc[k] = 0; }
        s->pv[P_A_LVL + m * stride] = mc.lvl; s->changed(P_A_LVL + m * stride);
        for (int k = 0; k < 8; k++) if (k != Q_MASTER) { s->pv[mp(m, QL_P[k])] = mc.ql[SLOT_OF_QL[k]]; s->changed(mp(m, QL_P[k])); }
        s->pv[P_A_PAN + m * stride] = mc.pan; s->changed(P_A_PAN + m * stride);
        s->pv[P_A_MUTE + m * stride] = mc.mute; s->changed(P_A_MUTE + m * stride);
        s->pv[P_A_SOLO + m * stride] = mc.solo; s->changed(P_A_SOLO + m * stride);
        if (d.m[m].slug.empty()) continue;
        s->load(m, d.m[m].path, d.m[m].slug, {}, proj);
    }
    s->select(d.sel);
    s->views();
}

static void render(void *inst, int16_t *out, int frames) {
    Plug *s = (Plug *)inst;
    s->take_ready();
    /* settings read from a setup or machine file by the worker */
    if (!pthread_mutex_trylock(&s->pend_mu)) {
        if (s->pend) {
            const int stride = P_B_SEL - P_A_SEL;
            for (int m = 0; m < 4; m++) {
                if (!(s->pend_mask & 1 << m) || s->pend_data.m[m].index < 0) continue;
                Machine &mc = s->M[m];
                const MachineData &d = s->pend_data.m[m];
                if (s->pend_data.kind != FILE_MACHINE) mc.ch = d.ch;
                mc.lvl = d.lvl;
                if (s->pend_data.kind != FILE_MACHINE) { mc.pan = d.pan; mc.mute = d.mute; mc.solo = d.solo; }
                for (int k = 0; k < 7; k++) { mc.ql[k] = d.ql[k]; mc.acc[k] = 0; }
                mc.slug = d.slug; mc.name = engine_display(d.slug); mc.path = d.path;
                s->pv[P_A_LVL + m * stride] = mc.lvl; s->changed(P_A_LVL + m * stride);
                for (int k = 0; k < 8; k++) if (k != Q_MASTER) { s->pv[mp(m, QL_P[k])] = mc.ql[SLOT_OF_QL[k]]; s->changed(mp(m, QL_P[k])); }
                s->pv[P_A_PAN + m * stride] = mc.pan; s->changed(P_A_PAN + m * stride);
                s->pv[P_A_MUTE + m * stride] = mc.mute; s->changed(P_A_MUTE + m * stride);
                s->pv[P_A_SOLO + m * stride] = mc.solo; s->changed(P_A_SOLO + m * stride);
                s->changed(P_A_CAP + m * stride); s->changed(P_A_VER + m * stride);
            }
            s->select(s->sel);
            s->pend = false;
        }
        pthread_mutex_unlock(&s->pend_mu);
    }
    if (s->ld_dirty) {   /* a new list arrived */
        pthread_mutex_lock(&s->ld_mu);
        s->ld_dirty = false;
        int c = s->ld_cur;
        pthread_mutex_unlock(&s->ld_mu);
        s->cursor(c, true);
    }
    float L[128], R[128];
    memset(L, 0, sizeof L);
    memset(R, 0, sizeof R);
    latch_expire(s);
    bool any_solo = false;
    for (int m = 0; m < 4; m++) any_solo |= s->M[m].solo;
    for (int m = 0; m < 4; m++) {
        Machine &mc = s->M[m];
        if (!mc.fw || mc.fw->dead()) {
            if (mc.fw && mc.fw->dead() && strcmp(mc.status, "STOPPED")) {
                snprintf(mc.status, sizeof mc.status, "STOPPED");
                s->changed(P_A_VER + m * (P_B_SEL - P_A_SEL));
                s->bump();
            }
            continue;
        }
        for (int b = 0; b < 14; b++) {   /* firmware buttons stay down long enough for the firmware to see them */
            if (mc.hold[b] > 0) mc.hold[b] -= 3;
            if (mc.up_asked[b] && mc.hold[b] <= 0) { mc.fw->button(b, false); mc.up_asked[b] = false; }
        }
        for (int k = 0; k < 27; k++) {   /* and the keys */
            if (mc.khold[k] > 0) mc.khold[k] -= 3;
            if (mc.kup[k] && mc.khold[k] <= 0) { mc.fw->key(k, false); mc.kup[k] = false; }
        }
        mc.fw->block();   /* a muted machine keeps running (its sequencer, its screen); only its sound is left out */
        const int16_t *a = mc.fw->audio();
        const bool heard = !mc.mute && (!any_solo || mc.solo);
        const float g = heard ? mc.lvl / 32768.0f : 0.0f;
        const float gl = g * std::min(1.0f, 2.0f * (1.0f - mc.pan)), gr = g * std::min(1.0f, 2.0f * mc.pan);   /* balance */
        float pl = 0, pr = 0;
        /* level, pan, mute and solo glide across the block from where the last one ended: a Q-Link turned in steps
         * (one new value per block) gave a click on every step */
        if (mc.gl_at < 0) { mc.gl_at = gl; mc.gr_at = gr; }
        const float gl0 = mc.gl_at, gr0 = mc.gr_at, dl = (gl - gl0) / 128.0f, dr = (gr - gr0) / 128.0f;
        mc.gl_at = gl; mc.gr_at = gr;
        for (int i = 0; i < 128; i++) {
            const float l = a[2 * i] * (gl0 + dl * (i + 1)), r = a[2 * i + 1] * (gr0 + dr * (i + 1));
            L[i] += l; R[i] += r;
            pl = std::max(pl, fabsf(l)); pr = std::max(pr, fabsf(r));
        }
        s->peak[2 * m] = std::max(s->peak[2 * m], pl);
        s->peak[2 * m + 1] = std::max(s->peak[2 * m + 1], pr);
    }
    if (frames > 128) frames = 128;
    for (int i = 0; i < frames; i++) {
        float l = L[i], r = R[i];
        l = l > 1.0f ? 1.0f : l < -1.0f ? -1.0f : l;
        r = r > 1.0f ? 1.0f : r < -1.0f ? -1.0f : r;
        out[2 * i] = (int16_t)lrintf(l * 32767.0f);
        out[2 * i + 1] = (int16_t)lrintf(r * 32767.0f);
    }
    if (++s->blocks % 17 == 0) s->copy_screens();   /* ~20 pictures a second for the overlay */
    if (s->blocks % 34 == 0) s->refresh_labels();
    if (s->blocks % 86 == 0) s->bump();               /* the loader's message line times out */
    if (s->ld_tab != s->ld_tab_seen) { s->ld_tab_seen = s->ld_tab; s->tab_report(); s->bump(); }
    if (s->blocks % 17 == 0 && s->ld_refresh > 0) { s->ld_refresh = s->ld_refresh - 1; s->refresh_loader(); }
}

static void song_pos(void *inst, double ppq, double bpm, int playing, int frames) {
    Plug *s = (Plug *)inst;
    if (!playing || ppq < 0 || bpm <= 0) {
        if (s->was_playing) s->realtime(0xfc);
        s->was_playing = false;
        s->next_pulse = -1;
        return;
    }
    if (!s->was_playing) { s->realtime(0xfa); s->next_pulse = ceil(ppq * 24.0 - 1e-9); }
    s->was_playing = true;
    double end = ppq + frames * bpm / 60.0 / SR;
    if (s->next_pulse < 0 || s->next_pulse / 24.0 < ppq - 1.0 || s->next_pulse / 24.0 > end + 1.0) s->next_pulse = ceil(ppq * 24.0 - 1e-9);
    int sent = 0;
    while (s->next_pulse / 24.0 < end && sent < 8) { s->realtime(0xf8); s->next_pulse += 1; sent++; }
}

extern "C" int mpc_engine_changed(void *inst, char *key, int len) {
    Plug *s = (Plug *)inst;
    if (s->chg.empty()) return 0;
    int p = s->chg.front();
    s->chg.erase(s->chg.begin());
    s->chg_flag[p] = 0;
    snprintf(key, len, "%s", PKEY[p]);
    return 1;
}

extern "C" const mpc_engine_t *mpc_engine(void) {
    static const mpc_engine_t e = {create, destroy, midi, set_param, get_param, render, nullptr, song_pos};
    return &e;
}
