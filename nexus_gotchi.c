/*
 * NEXUS_GOTCHI - a fake, purely cosmetic "pwnagotchi-style" companion for Flipper Zero.
 * Works on official / Momentum / Unleashed / RogueMaster firmware (standard furi + gui API).
 *
 * NOTHING here touches radios, WiFi or any network. The channels, APs, "handshakes"
 * and peers are all simulated counters and silly names, just for the vibe.
 *
 * Speed: no heap use after startup, no floats, integer-only sin table, 30 FPS loop.
 *
 * Content: 900 unlockable features and 512 mystery animations, generated procedurally.
 *   Features (900):   0-511   mystery animations (unlock by seeing them)
 *                     512-639 accessories (128, level unlocks)
 *                     640-767 achievements (128 = 8 counters x 16 tiers)
 *                     768-863 secrets (96: Konami, codex progress, uptime)
 *                     864-899 themes (36)
 *   Mystery animations (512): 5 rarities, rolled randomly while the gotchi is awake.
 *
 * Controls (home):  Up scan | Down AUTO/MANU | OK meet a friend | Left theme | Right menu | Back quit
 * Secret:           Up Up Down Down Left Right Left Right OK OK  (on home screen)
 */

#include <furi.h>
#include <gui/gui.h>
#include <input/input.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#define FRAME_MS 33
#define N_ANIM   512
#define N_FEAT   900
#define F_ACC    512
#define F_ACH    640
#define F_SEC    768
#define F_THM    864

typedef enum {
    SceneHome,
    SceneMenu,
    SceneCodex,
    SceneGear,
    SceneStats,
} Scene;

typedef struct {
    FuriMutex* mutex;
    Scene scene;
    uint8_t menu_sel;
    uint16_t list_sel;
    uint32_t rng;
    uint32_t tick;
    uint8_t joy, energy; /* mood and battery, 0..100 */
    uint8_t sleeping;
    uint8_t auto_mode;
    uint8_t ch; /* simulated channel 1..13 */
    uint8_t level;
    uint32_t xp, peers, scans, naps, fake_aps, fake_hs;
    uint8_t unlocked[(N_FEAT + 7) / 8];
    uint8_t seen[(N_ANIM + 7) / 8];
    int16_t anim;
    uint16_t anim_t, anim_len;
    uint16_t next_anim_in;
    uint8_t equipped; /* accessory index 0..127 */
    uint8_t theme; /* 0 = none, 1..36 */
    uint8_t konami;
    uint8_t heart_t, scan_t, cheer_t;
    char toast[28];
    uint8_t toast_t;
    bool running;
} App;

/* ---------- tables (all in flash) ---------- */

static const int8_t SIN[32] = {0,  3,  6,  9,  11,  13,  15,  16,  16,  16,  15,
                               13, 11, 9,  6,  3,   0,   -3,  -6,  -9,  -11, -13,
                               -15, -16, -16, -16, -15, -13, -11, -9,  -6,  -3};

static const char* const ADJ[16] = {"Glitchy", "Neon",   "Quantum", "Spooky", "Turbo",  "Cosmic",
                                    "Pixel",   "Sneaky", "Electric", "Ghost", "Cyber",  "Fuzzy",
                                    "Atomic",  "Midnight", "Lucky", "Plasma"};
static const char* const NOUN[32] = {
    "Orbit",  "Rain",   "Spiral", "Burst",  "Sweep",   "Hop",    "Wave",    "Static",
    "Comet",  "Bloom",  "Echo",   "Drift",  "Zap",     "Flux",   "Nova",    "Vortex",
    "Pulse",  "Mirage", "Sparks", "Ripple", "Dance",   "Storm",  "Whisper", "Portal",
    "Cascade", "Shimmer", "Rush", "Haze",   "Boom",    "Twirl",  "Beacon",  "Glow"};
static const char* const ACC_KIND[8] =
    {"Tuft", "Antenna", "Hat", "Bow", "Horns", "Halo", "Crown", "Phones"};
static const char* const ACC_PRE[16] = {"Basic",  "Shiny", "Rusty", "Gold",  "Mint",  "Ruby",
                                        "Onyx",   "Ice",   "Lava",  "Retro", "Pixel", "Neon",
                                        "Cosmic", "Royal", "Ghost", "Omega"};
static const char* const SSID[8] = {"FBI_Van_7",   "Pretty_Fly_WiFi", "LAN_Solo",
                                    "Skynet_Guest", "Not_A_Honeypot", "Router_McRouterface",
                                    "404_Net_Found", "Free_Cookies"};
static const char* const STATUS_IDLE[4] =
    {"Looking around...", "Let's be friends!", "Gotta sniff 'em all!", "Auto mode engaged"};
static const char* const MENU[7] = {"Scan", "Auto/Manu", "Sleep", "Codex", "Gear", "Stats", "Quit"};
static const char RARITY_CH[5] = {'C', 'U', 'R', 'E', 'L'};
static const uint16_t TIER_HI[5] = {256, 384, 480, 508, 512};
static const uint16_t TIER_LO[5] = {0, 256, 384, 480, 508};
static const int8_t BOB[8] = {0, 1, 1, 2, 2, 1, 1, 0};

/* ---------- tiny helpers ---------- */

static inline uint32_t rnd(App* a) {
    uint32_t x = a->rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    a->rng = x;
    return x;
}

static inline uint32_t hash3(uint32_t a, uint32_t b, uint32_t c) {
    uint32_t h = a * 2654435761u ^ b * 40503u ^ c * 2246822519u;
    h ^= h >> 15;
    h *= 2246822519u;
    h ^= h >> 13;
    return h;
}

static inline int clampi(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline bool bit_get(const uint8_t* b, uint16_t i) {
    return (b[i >> 3] >> (i & 7)) & 1;
}
static inline void bit_set(uint8_t* b, uint16_t i) {
    b[i >> 3] |= (uint8_t)(1u << (i & 7));
}
static uint32_t count_bits(const uint8_t* b, uint16_t n) {
    uint32_t c = 0;
    for(uint16_t i = 0; i < n; i++) c += bit_get(b, i);
    return c;
}

static uint8_t rarity_of(uint16_t id) {
    for(uint8_t r = 0; r < 5; r++)
        if(id < TIER_HI[r]) return r;
    return 4;
}

static void toast(App* a, const char* s) {
    snprintf(a->toast, sizeof(a->toast), "%s", s);
    a->toast_t = 60;
}

static void unlock(App* a, uint16_t id) {
    if(id >= N_FEAT || bit_get(a->unlocked, id)) return;
    bit_set(a->unlocked, id);
    char b[28];
    if(id < N_ANIM)
        snprintf(b, sizeof(b), "New anim #%u!", id);
    else
        snprintf(b, sizeof(b), "Unlocked #%u", id);
    toast(a, b);
}

static void check_unlocks(App* a) {
    uint32_t seen = count_bits(a->seen, N_ANIM);
    uint32_t mins = a->tick / 1800;
    uint32_t vals[8] = {a->peers, a->scans, a->fake_aps, a->naps, a->fake_hs, seen, a->level, mins};

    for(uint16_t i = 0; i < 128; i++)
        if(a->level >= 1 + i / 4) unlock(a, F_ACC + i);
    for(uint8_t c = 0; c < 8; c++)
        for(uint8_t t = 0; t < 16; t++)
            if(vals[c] >= (uint32_t)(2 + t * t * 3)) unlock(a, F_ACH + c * 16 + t);
    for(uint8_t i = 0; i < 32; i++) {
        if(seen >= (uint32_t)(16 * (i + 1))) unlock(a, F_SEC + 32 + i);
        if(mins >= (uint32_t)((i + 1) * 5)) unlock(a, F_SEC + 64 + i);
    }
    for(uint8_t i = 0; i < 36; i++)
        if(a->level >= 1 + i) unlock(a, F_THM + i);
}

/* ---------- animations ---------- */

static void start_anim(App* a, uint16_t id) {
    a->anim = id;
    a->anim_t = 0;
    uint8_t r = rarity_of(id);
    a->anim_len = 90 + r * 30;
    bit_set(a->seen, id);
    unlock(a, id);
}

static void pick_random_anim(App* a) {
    uint32_t r = rnd(a) % 1000;
    uint8_t tier = r < 600 ? 0 : r < 850 ? 1 : r < 960 ? 2 : r < 995 ? 3 : 4;
    uint16_t span = TIER_HI[tier] - TIER_LO[tier];
    start_anim(a, TIER_LO[tier] + (rnd(a) % span));
}

static void anim_draw(Canvas* c, uint16_t id, uint16_t t) {
    uint8_t type = id & 7;
    uint8_t n = 3 + ((id >> 3) & 7);
    uint8_t spd = 1 + ((id >> 6) & 7);
    uint8_t rar = rarity_of(id);

    switch(type) {
    case 0: /* orbit */
        for(uint8_t k = 0; k < n; k++) {
            uint8_t ang = (uint8_t)((t * spd / 2 + k * 32 / n) & 31);
            int x = 64 + SIN[(ang + 8) & 31] * 3;
            int y = 32 + SIN[ang] * 3 / 2;
            canvas_draw_disc(c, x, y, 1 + (k & 1));
        }
        break;
    case 1: /* rain */
        for(uint8_t k = 0; k < n * 2; k++) {
            int x = (k * 37 + id * 7) % 128;
            int y = (t * spd * 2 + k * 23) % 64;
            canvas_draw_line(c, x, y, x, clampi(y + 3, 0, 63));
        }
        break;
    case 2: /* spiral */
        for(uint8_t k = 0; k < n * 4; k++) {
            uint8_t ang = (uint8_t)((t * spd / 2 + k * 3) & 31);
            int x = 64 + SIN[(ang + 8) & 31] * k / 12;
            int y = 32 + SIN[ang] * k / 18;
            canvas_draw_dot(c, clampi(x, 0, 127), clampi(y, 0, 63));
        }
        break;
    case 3: /* burst */ {
        int r = (t * spd) % 48;
        uint8_t m = n + 4;
        for(uint8_t k = 0; k < m; k++) {
            uint8_t ang = (uint8_t)(k * 32 / m);
            int dx = SIN[(ang + 8) & 31], dy = SIN[ang];
            canvas_draw_line(
                c,
                clampi(64 + dx * (r / 2) / 8, 0, 127),
                clampi(32 + dy * (r / 2) / 8, 0, 63),
                clampi(64 + dx * r / 8, 0, 127),
                clampi(32 + dy * r / 8, 0, 63));
        }
    } break;
    case 4: /* scan sweep */ {
        int x = (t * spd * 2) % 128;
        canvas_draw_line(c, x, 0, x, 63);
        for(uint8_t k = 1; k < n; k++)
            canvas_draw_dot(c, clampi(x - k * 3, 0, 127), (hash3(id, k, t >> 2) % 64));
    } break;
    case 5: /* bouncers */
        for(uint8_t k = 0; k < n; k++) {
            int x = (k * 128 / n + t * spd) % 128;
            int y = 4 + abs((int)((t * spd + k * 13) % 56) - 28) * 2 % 56;
            canvas_draw_box(c, x, y, 3, 3);
        }
        break;
    case 6: /* wave */
        for(int x = 0; x < 128; x += 4) {
            int y = 32 + SIN[((x / 4) * (1 + n % 3) + t * spd / 2) & 31] * 2;
            canvas_draw_box(c, x, clampi(y, 0, 62), 2, 2);
        }
        break;
    default: /* glitch */
        for(uint8_t k = 0; k < n; k++) {
            uint32_t h = hash3(id, k, t / (9 - spd));
            canvas_draw_frame(c, h % 112, (h >> 8) % 52, 4 + ((h >> 16) % 20), 2 + ((h >> 20) % 8));
        }
        break;
    }

    if(rar >= 2 && ((t >> 2) & 1)) canvas_draw_frame(c, 0, 0, 128, 64);
    if(rar >= 4)
        for(uint8_t k = 0; k < 10; k++) {
            uint32_t h = hash3(id, k, t >> 3);
            canvas_draw_dot(c, h % 128, (h >> 8) % 64);
        }
}

/* ---------- drawing ---------- */

static void draw_accessory(Canvas* c, uint8_t acc, int top) {
    switch(acc & 7) {
    case 0:
        canvas_draw_line(c, 64, top, 62, top - 4);
        canvas_draw_line(c, 64, top, 66, top - 4);
        break;
    case 1:
        canvas_draw_line(c, 64, top, 64, top - 8);
        canvas_draw_disc(c, 64, top - 9, 2);
        break;
    case 2:
        canvas_draw_box(c, 52, top - 5, 24, 5);
        canvas_draw_box(c, 56, top - 11, 16, 6);
        break;
    case 3:
        canvas_draw_box(c, 57, top - 6, 5, 5);
        canvas_draw_box(c, 67, top - 6, 5, 5);
        canvas_draw_disc(c, 64, top - 3, 2);
        break;
    case 4:
        canvas_draw_line(c, 50, top, 46, top - 8);
        canvas_draw_line(c, 78, top, 82, top - 8);
        canvas_draw_line(c, 51, top, 47, top - 8);
        canvas_draw_line(c, 77, top, 81, top - 8);
        break;
    case 5:
        canvas_draw_rframe(c, 54, top - 10, 20, 5, 2);
        break;
    case 6:
        canvas_draw_line(c, 54, top, 54, top - 8);
        canvas_draw_line(c, 54, top - 8, 59, top - 3);
        canvas_draw_line(c, 59, top - 3, 64, top - 9);
        canvas_draw_line(c, 64, top - 9, 69, top - 3);
        canvas_draw_line(c, 69, top - 3, 74, top - 8);
        canvas_draw_line(c, 74, top - 8, 74, top);
        break;
    default:
        canvas_draw_box(c, 38, top + 6, 3, 10);
        canvas_draw_box(c, 87, top + 6, 3, 10);
        canvas_draw_line(c, 39, top + 6, 39, top - 1);
        canvas_draw_line(c, 39, top - 1, 88, top - 1);
        canvas_draw_line(c, 88, top - 1, 88, top + 6);
        break;
    }
}

static void draw_theme(Canvas* c, App* a) {
    uint8_t t = a->theme;
    if(!t) return;
    for(uint8_t k = 0; k < 12; k++) {
        uint32_t h = hash3(t, k, 0);
        if(((a->tick >> 2) + k) % 5) canvas_draw_dot(c, h % 128, (h >> 8) % 64);
    }
    switch(t & 3) {
    case 1:
        canvas_draw_frame(c, 0, 0, 128, 64);
        break;
    case 2:
        canvas_draw_rframe(c, 0, 0, 128, 64, 4);
        break;
    case 3:
        canvas_draw_line(c, 0, 0, 6, 0);
        canvas_draw_line(c, 0, 0, 0, 6);
        canvas_draw_line(c, 127, 63, 121, 63);
        canvas_draw_line(c, 127, 63, 127, 57);
        break;
    default:
        break;
    }
}

static void anim_name(uint16_t id, char* out, size_t n) {
    snprintf(out, n, "%s %s", ADJ[id & 15], NOUN[(id >> 4) & 31]);
}

/* Pwnagotchi-style ASCII faces */
static const char* pick_face(App* a) {
    if(a->sleeping) return "(-.-)";
    if(a->cheer_t) return "(^o^)";
    if(a->anim >= 0 && rarity_of(a->anim) >= 3) return "(@_@)";
    if(a->scan_t) return ((a->tick >> 2) & 1) ? "(O_o)" : "(o_O)";
    if(a->joy < 25) return "(;_;)";
    if(a->energy < 20) return "(x_x)";
    if(a->joy > 70) return "(^_^)";
    if(a->joy < 45) return "(-_-)";
    return "(o_o)";
}

static const char* pick_status(App* a) {
    if(a->sleeping) return "Zzz... recharging";
    if(a->cheer_t) return "New fake HS! (sim)";
    if(a->scan_t) return "Hopping channels...";
    if(a->joy < 25) return "Is anyone out there?";
    if(a->energy < 20) return "Battery low...";
    return STATUS_IDLE[(a->tick / 150) & 3];
}

static void draw_home(Canvas* c, App* a) {
    char b[40];
    canvas_set_font(c, FontSecondary);
    draw_theme(c, a);

    if(a->anim >= 0) anim_draw(c, a->anim, a->anim_t);

    int top = 20 + BOB[(a->tick >> 2) & 7];

    /* "screen" with the face */
    canvas_draw_rframe(c, 38, top, 52, 24, 6);
    draw_accessory(c, a->equipped, top);
    canvas_set_font(c, FontPrimary);
    canvas_draw_str_aligned(c, 64, top + 12, AlignCenter, AlignCenter, pick_face(a));
    canvas_set_font(c, FontSecondary);

    if(a->sleeping) canvas_draw_str(c, 92, top + 4 - (int)((a->tick >> 3) & 3), "z");
    if(a->heart_t) {
        int hy = top - 2 - (20 - a->heart_t) / 2;
        canvas_draw_str(c, 94, hy < 12 ? 12 : hy, "<3");
    }

    /* side bars: mood + battery */
    canvas_draw_frame(c, 3, 14, 5, 34);
    canvas_draw_box(c, 4, 47 - a->joy / 3, 3, a->joy / 3);
    canvas_draw_frame(c, 10, 14, 5, 34);
    canvas_draw_box(c, 11, 47 - a->energy / 3, 3, a->energy / 3);

    /* header: channel, APs, fake handshakes, mode */
    snprintf(
        b, sizeof(b), "CH%02u APS%lu PWND%lu %s", a->ch, (unsigned long)a->fake_aps,
        (unsigned long)a->fake_hs, a->auto_mode ? "AUTO" : "MANU");
    canvas_draw_str(c, 2, 8, b);

    /* footer: status, or the active mystery animation name */
    if(a->anim >= 0) {
        char nm[28];
        anim_name(a->anim, nm, sizeof(nm));
        snprintf(b, sizeof(b), "%c %s", RARITY_CH[rarity_of(a->anim)], nm);
        canvas_draw_str(c, 2, 62, b);
    } else {
        canvas_draw_str(c, 2, 62, pick_status(a));
    }
    /* simulated target SSID */
    if(a->scan_t || a->auto_mode) {
        snprintf(b, sizeof(b), "%s", SSID[(a->tick / 60) & 7]);
        canvas_draw_str(c, 2, 54, b);
    }

    if(a->toast_t) {
        canvas_draw_rframe(c, 20, 26, 88, 12, 2);
        canvas_set_color(c, ColorWhite);
        canvas_draw_box(c, 21, 27, 86, 10);
        canvas_set_color(c, ColorBlack);
        canvas_draw_str(c, 24, 35, a->toast);
    }
}

static void draw_menu(Canvas* c, App* a) {
    canvas_set_font(c, FontPrimary);
    canvas_draw_str(c, 2, 10, "Nexus Menu");
    canvas_set_font(c, FontSecondary);
    for(uint8_t i = 0; i < 7; i++) {
        int y = 20 + i * 7;
        if(i == a->menu_sel) canvas_draw_str(c, 4, y, ">");
        canvas_draw_str(c, 14, y, MENU[i]);
    }
}

static void draw_codex(Canvas* c, App* a) {
    char b[40], nm[28];
    uint32_t seen = count_bits(a->seen, N_ANIM);
    canvas_set_font(c, FontSecondary);
    snprintf(b, sizeof(b), "Codex %lu/512  OK=replay", (unsigned long)seen);
    canvas_draw_str(c, 2, 8, b);
    int start = clampi((int)a->list_sel - 2, 0, N_ANIM - 5);
    for(int i = 0; i < 5; i++) {
        uint16_t id = start + i;
        int y = 20 + i * 10;
        if(id == a->list_sel) canvas_draw_str(c, 1, y, ">");
        if(bit_get(a->seen, id)) {
            anim_name(id, nm, sizeof(nm));
            snprintf(b, sizeof(b), "#%u %c %s", id, RARITY_CH[rarity_of(id)], nm);
        } else {
            snprintf(b, sizeof(b), "#%u %c ???", id, RARITY_CH[rarity_of(id)]);
        }
        canvas_draw_str(c, 9, y, b);
    }
}

static void draw_gear(Canvas* c, App* a) {
    char b[40];
    canvas_set_font(c, FontSecondary);
    canvas_draw_str(c, 2, 8, "Gear  OK=equip");
    int start = clampi((int)a->list_sel - 2, 0, 128 - 5);
    for(int i = 0; i < 5; i++) {
        uint16_t id = start + i;
        int y = 20 + i * 10;
        bool have = bit_get(a->unlocked, F_ACC + id);
        if(id == a->list_sel) canvas_draw_str(c, 1, y, ">");
        if(have)
            snprintf(
                b, sizeof(b), "%s %s%s", ACC_PRE[(id >> 3) & 15], ACC_KIND[id & 7],
                a->equipped == id ? " *" : "");
        else
            snprintf(b, sizeof(b), "Locked (Lv%u)", 1 + id / 4);
        canvas_draw_str(c, 9, y, b);
    }
}

static void draw_stats(Canvas* c, App* a) {
    char b[40];
    uint32_t s = a->tick / 30;
    canvas_set_font(c, FontSecondary);
    snprintf(b, sizeof(b), "Lv%u XP%lu UP %02lu:%02lu", a->level, (unsigned long)a->xp,
             (unsigned long)(s / 60), (unsigned long)(s % 60));
    canvas_draw_str(c, 2, 10, b);
    snprintf(b, sizeof(b), "APS %lu  PWND %lu (sim)", (unsigned long)a->fake_aps,
             (unsigned long)a->fake_hs);
    canvas_draw_str(c, 2, 20, b);
    snprintf(b, sizeof(b), "Scans %lu  Peers %lu", (unsigned long)a->scans,
             (unsigned long)a->peers);
    canvas_draw_str(c, 2, 30, b);
    snprintf(b, sizeof(b), "Features %lu/900", (unsigned long)count_bits(a->unlocked, N_FEAT));
    canvas_draw_str(c, 2, 40, b);
    snprintf(b, sizeof(b), "Anims %lu/512", (unsigned long)count_bits(a->seen, N_ANIM));
    canvas_draw_str(c, 2, 50, b);
    snprintf(b, sizeof(b), "Mode: %s", a->auto_mode ? "AUTO" : "MANUAL");
    canvas_draw_str(c, 2, 60, b);
}

static void draw_cb(Canvas* c, void* ctx) {
    App* a = ctx;
    furi_mutex_acquire(a->mutex, FuriWaitForever);
    canvas_clear(c);
    canvas_set_color(c, ColorBlack);
    switch(a->scene) {
    case SceneHome:
        draw_home(c, a);
        break;
    case SceneMenu:
        draw_menu(c, a);
        break;
    case SceneCodex:
        draw_codex(c, a);
        break;
    case SceneGear:
        draw_gear(c, a);
        break;
    case SceneStats:
        draw_stats(c, a);
        break;
    }
    furi_mutex_release(a->mutex);
}

static void input_cb(InputEvent* e, void* ctx) {
    furi_message_queue_put((FuriMessageQueue*)ctx, e, 0);
}

/* ---------- game logic ---------- */

static void add_xp(App* a, uint32_t v) {
    a->xp += v;
    uint8_t lv = (uint8_t)(1 + clampi((int)(a->xp / 40), 0, 39));
    if(lv > a->level) {
        a->level = lv;
        char b[28];
        snprintf(b, sizeof(b), "LEVEL UP! Lv%u", lv);
        toast(a, b);
        check_unlocks(a);
    }
}

/* Simulated scan: finds fake APs, sometimes "captures" a fake handshake. */
static void do_scan(App* a) {
    a->scan_t = 25;
    a->scans++;
    a->fake_aps += 1 + (rnd(a) % 4);
    a->energy = (uint8_t)clampi(a->energy - 3, 0, 100);
    add_xp(a, 2);
    if(rnd(a) % 3 == 0) {
        a->fake_hs++;
        a->cheer_t = 30;
        a->joy = (uint8_t)clampi(a->joy + 12, 0, 100);
        add_xp(a, 8);
        toast(a, "Fake HS! (sim)");
    } else {
        a->joy = (uint8_t)clampi(a->joy + 2, 0, 100);
    }
    if(rnd(a) % 5 == 0) pick_random_anim(a);
    check_unlocks(a);
}

static void do_friend(App* a) {
    a->joy = (uint8_t)clampi(a->joy + 8, 0, 100);
    a->peers++;
    a->heart_t = 20;
    toast(a, "Met a friend!");
    add_xp(a, 3);
    check_unlocks(a);
}

static void do_sleep(App* a) {
    a->sleeping = 1;
    a->naps++;
    check_unlocks(a);
}

static void cycle_theme(App* a) {
    for(uint8_t i = 1; i <= 37; i++) {
        uint8_t t = (a->theme + i) % 37;
        if(t == 0 || bit_get(a->unlocked, F_THM + t - 1)) {
            a->theme = t;
            return;
        }
    }
}

static void konami_feed(App* a, InputKey k) {
    static const InputKey seq[10] = {
        InputKeyUp, InputKeyUp, InputKeyDown, InputKeyDown, InputKeyLeft,
        InputKeyRight, InputKeyLeft, InputKeyRight, InputKeyOk, InputKeyOk};
    if(k == seq[a->konami])
        a->konami++;
    else
        a->konami = (k == InputKeyUp) ? 1 : 0;
    if(a->konami == 10) {
        a->konami = 0;
        for(uint8_t i = 0; i < 32; i++) unlock(a, F_SEC + i);
        start_anim(a, 511);
        toast(a, "SECRET: KONAMI!");
    }
}

static void handle_input(App* a, InputEvent* e) {
    if(e->type != InputTypeShort && e->type != InputTypeRepeat) return;
    InputKey k = e->key;

    switch(a->scene) {
    case SceneHome:
        if(e->type != InputTypeShort) return;
        if(k == InputKeyBack) {
            a->running = false;
            return;
        }
        if(a->sleeping) a->sleeping = 0;
        konami_feed(a, k);
        if(k == InputKeyOk) do_friend(a);
        if(k == InputKeyUp) do_scan(a);
        if(k == InputKeyDown) {
            a->auto_mode = !a->auto_mode;
            toast(a, a->auto_mode ? "AUTO mode" : "MANUAL mode");
        }
        if(k == InputKeyLeft) cycle_theme(a);
        if(k == InputKeyRight) a->scene = SceneMenu;
        break;
    case SceneMenu:
        if(e->type != InputTypeShort) return;
        if(k == InputKeyBack) a->scene = SceneHome;
        if(k == InputKeyUp) a->menu_sel = a->menu_sel ? a->menu_sel - 1 : 6;
        if(k == InputKeyDown) a->menu_sel = (a->menu_sel + 1) % 7;
        if(k == InputKeyOk) {
            a->list_sel = 0;
            switch(a->menu_sel) {
            case 0:
                do_scan(a);
                a->scene = SceneHome;
                break;
            case 1:
                a->auto_mode = !a->auto_mode;
                toast(a, a->auto_mode ? "AUTO mode" : "MANUAL mode");
                a->scene = SceneHome;
                break;
            case 2:
                do_sleep(a);
                a->scene = SceneHome;
                break;
            case 3:
                a->scene = SceneCodex;
                break;
            case 4:
                a->list_sel = a->equipped;
                a->scene = SceneGear;
                break;
            case 5:
                a->scene = SceneStats;
                break;
            default:
                a->running = false;
                break;
            }
        }
        break;
    case SceneCodex:
        if(k == InputKeyBack) a->scene = SceneMenu;
        if(k == InputKeyUp && a->list_sel > 0) a->list_sel--;
        if(k == InputKeyDown && a->list_sel < N_ANIM - 1) a->list_sel++;
        if(k == InputKeyLeft) a->list_sel = a->list_sel > 10 ? a->list_sel - 10 : 0;
        if(k == InputKeyRight)
            a->list_sel = a->list_sel < N_ANIM - 11 ? a->list_sel + 10 : N_ANIM - 1;
        if(k == InputKeyOk && e->type == InputTypeShort && bit_get(a->seen, a->list_sel)) {
            start_anim(a, a->list_sel);
            a->scene = SceneHome;
        }
        break;
    case SceneGear:
        if(k == InputKeyBack) a->scene = SceneMenu;
        if(k == InputKeyUp && a->list_sel > 0) a->list_sel--;
        if(k == InputKeyDown && a->list_sel < 127) a->list_sel++;
        if(k == InputKeyOk && e->type == InputTypeShort &&
           bit_get(a->unlocked, F_ACC + a->list_sel))
            a->equipped = (uint8_t)a->list_sel;
        break;
    case SceneStats:
        if(k == InputKeyBack) a->scene = SceneMenu;
        break;
    }
}

static void step(App* a) {
    a->tick++;
    if(a->toast_t) a->toast_t--;
    if(a->heart_t) a->heart_t--;
    if(a->scan_t) a->scan_t--;
    if(a->cheer_t) a->cheer_t--;

    /* simulated channel hopping */
    if((a->auto_mode || a->scan_t) && !a->sleeping && a->tick % 6 == 0) a->ch = 1 + (a->ch % 13);

    /* mood slowly decays when nothing is found (boredom) */
    if(a->tick % 120 == 0 && a->joy > 0) a->joy--;

    if(a->sleeping) {
        if(a->tick % 10 == 0 && a->energy < 100) a->energy++;
        if(a->energy >= 100) a->sleeping = 0;
    } else {
        if(a->tick % 200 == 0 && a->energy > 0) a->energy--;
        if(a->energy < 8) do_sleep(a); /* battery dead -> auto nap */
        if(a->auto_mode && a->tick % 90 == 0) do_scan(a);
    }
    if(a->tick % 30 == 0) add_xp(a, 1);

    if(a->anim >= 0) {
        if(++a->anim_t >= a->anim_len) a->anim = -1;
    } else if(a->scene == SceneHome && !a->sleeping) {
        if(a->next_anim_in) {
            a->next_anim_in--;
        } else {
            pick_random_anim(a);
            a->next_anim_in = 120 + (rnd(a) % 280);
        }
    }
    if(a->tick % 300 == 0) check_unlocks(a);
}

/* ---------- entry point ---------- */

int32_t nexus_gotchi_app(void* p) {
    UNUSED(p);
    App* a = malloc(sizeof(App));
    memset(a, 0, sizeof(App));
    a->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    a->rng = furi_get_tick() | 1u;
    a->joy = 60;
    a->energy = 90;
    a->ch = 1;
    a->auto_mode = 1;
    a->level = 1;
    a->anim = -1;
    a->next_anim_in = 90;
    a->running = true;
    check_unlocks(a);
    a->toast_t = 0;

    FuriMessageQueue* q = furi_message_queue_alloc(8, sizeof(InputEvent));
    ViewPort* vp = view_port_alloc();
    view_port_draw_callback_set(vp, draw_cb, a);
    view_port_input_callback_set(vp, input_cb, q);
    Gui* gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(gui, vp, GuiLayerFullscreen);

    uint32_t last = furi_get_tick();
    while(a->running) {
        InputEvent ev;
        if(furi_message_queue_get(q, &ev, FRAME_MS) == FuriStatusOk) {
            furi_mutex_acquire(a->mutex, FuriWaitForever);
            handle_input(a, &ev);
            furi_mutex_release(a->mutex);
        }
        uint32_t now = furi_get_tick();
        uint8_t guard = 0;
        furi_mutex_acquire(a->mutex, FuriWaitForever);
        while(now - last >= FRAME_MS && guard++ < 4) {
            last += FRAME_MS;
            step(a);
        }
        if(now - last >= FRAME_MS) last = now;
        furi_mutex_release(a->mutex);
        view_port_update(vp);
    }

    gui_remove_view_port(gui, vp);
    furi_record_close(RECORD_GUI);
    view_port_free(vp);
    furi_message_queue_free(q);
    furi_mutex_free(a->mutex);
    free(a);
    return 0;
}
