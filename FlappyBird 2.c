/*
 * FlappyBird.c - Flappy Bird as a bare-metal x86-64 UEFI application.
 *
 *   - Freestanding C17: no libc, no gnu-efi, no EDK2. Only the handful of UEFI
 *     structures it needs are declared below (offsets are verified with
 *     _Static_assert so a typo fails the build instead of crashing the firmware).
 *   - Rendering: software canvas (320x240) -> integer-scaled -> GOP Blt().
 *   - Timing:    60 Hz periodic UEFI timer event.
 *   - 10 levels: faster scroll, narrower gaps, moving pipes, new theme each level.
 *
 * Boot it:   copy FlappyBird.efi to  <FAT32 USB>/EFI/BOOT/BOOTX64.EFI
 *            or run it from the UEFI shell:  fs0:\> FlappyBird.efi
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ========================================================================== */
/*  Minimal UEFI ABI                                                          */
/* ========================================================================== */

#define EFIAPI __attribute__((ms_abi))

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t  i32;

typedef uint64_t efi_status;
typedef uint64_t uintn;
typedef void    *efi_handle;
typedef void    *efi_event;
typedef uint16_t char16;

#define EFI_SUCCESS   ((efi_status)0)
#define EFI_ERROR_BIT 0x8000000000000000ull

typedef struct { u64 signature; u32 revision, header_size, crc32, reserved; } efi_table_header;
typedef struct { u32 d1; u16 d2, d3; u8 d4[8]; } efi_guid;
typedef struct { u16 scan_code; char16 unicode_char; } efi_input_key;

typedef struct efi_text_input {
    efi_status (EFIAPI *reset)(struct efi_text_input *, bool);
    efi_status (EFIAPI *read_key)(struct efi_text_input *, efi_input_key *);
    efi_event wait_for_key;
} efi_text_input;

typedef struct efi_text_output {
    efi_status (EFIAPI *reset)(struct efi_text_output *, bool);
    efi_status (EFIAPI *output_string)(struct efi_text_output *, const char16 *);
    void *test_string, *query_mode, *set_mode, *set_attribute;
    efi_status (EFIAPI *clear_screen)(struct efi_text_output *);
    void *set_cursor_position;
    efi_status (EFIAPI *enable_cursor)(struct efi_text_output *, bool);
    void *mode;
} efi_text_output;

typedef struct {
    efi_table_header hdr;
    void *raise_tpl, *restore_tpl;
    void *allocate_pages, *free_pages, *get_memory_map;
    efi_status (EFIAPI *allocate_pool)(u32 type, uintn size, void **buffer);
    efi_status (EFIAPI *free_pool)(void *buffer);
    efi_status (EFIAPI *create_event)(u32 type, uintn tpl, void *notify, void *ctx, efi_event *ev);
    efi_status (EFIAPI *set_timer)(efi_event ev, u32 type, u64 trigger_100ns);
    efi_status (EFIAPI *wait_for_event)(uintn count, efi_event *events, uintn *index);
    void *signal_event;
    efi_status (EFIAPI *close_event)(efi_event ev);
    void *check_event;
    void *install_protocol_interface, *reinstall_protocol_interface,
         *uninstall_protocol_interface, *handle_protocol, *reserved,
         *register_protocol_notify, *locate_handle, *locate_device_path,
         *install_configuration_table;
    void *load_image, *start_image;
    void *exit_;
    void *unload_image, *exit_boot_services, *get_next_monotonic_count;
    efi_status (EFIAPI *stall)(uintn microseconds);
    efi_status (EFIAPI *set_watchdog_timer)(uintn timeout, u64 code, uintn data_size, char16 *data);
    void *connect_controller, *disconnect_controller, *open_protocol, *close_protocol,
         *open_protocol_information, *protocols_per_handle, *locate_handle_buffer;
    efi_status (EFIAPI *locate_protocol)(const efi_guid *protocol, void *registration, void **iface);
} efi_boot_services;

typedef struct {
    efi_table_header hdr;
    void *get_time, *set_time, *get_wakeup_time, *set_wakeup_time,
         *set_virtual_address_map, *convert_pointer;
    efi_status (EFIAPI *get_variable)(const char16 *name, const efi_guid *vendor, u32 *attrs,
                                      uintn *size, void *data);
    void *get_next_variable_name;
    efi_status (EFIAPI *set_variable)(const char16 *name, const efi_guid *vendor, u32 attrs,
                                      uintn size, void *data);
} efi_runtime_services;

typedef struct {
    efi_table_header hdr;
    char16 *firmware_vendor;
    u32 firmware_revision;
    efi_handle con_in_handle;
    efi_text_input *con_in;
    efi_handle con_out_handle;
    efi_text_output *con_out;
    efi_handle std_err_handle;
    efi_text_output *std_err;
    efi_runtime_services *runtime;
    efi_boot_services *boot;
    uintn table_entries;
    void *config_table;
} efi_system_table;

/* Graphics Output Protocol */
typedef struct { u8 b, g, r, reserved; } efi_pixel;
typedef struct {
    u32 version, hres, vres, pixel_format;
    u32 pixel_info[4];
    u32 pixels_per_scan_line;
} efi_gop_mode_info;
typedef struct {
    u32 max_mode, mode;
    efi_gop_mode_info *info;
    uintn info_size;
    u64 fb_base;
    uintn fb_size;
} efi_gop_mode;
typedef struct efi_gop {
    efi_status (EFIAPI *query_mode)(struct efi_gop *, u32, uintn *, efi_gop_mode_info **);
    efi_status (EFIAPI *set_mode)(struct efi_gop *, u32);
    efi_status (EFIAPI *blt)(struct efi_gop *, efi_pixel *, u32 op, uintn sx, uintn sy,
                             uintn dx, uintn dy, uintn w, uintn h, uintn delta);
    efi_gop_mode *mode;
} efi_gop;

enum { BLT_VIDEO_FILL = 0, BLT_BUFFER_TO_VIDEO = 2 };
#define EVT_TIMER 0x80000000u
enum { TIMER_PERIODIC = 1, POOL_LOADER_DATA = 2 };
enum { VAR_NV = 1, VAR_BS = 2, VAR_RT = 4 };

static const efi_guid GOP_GUID  = {0x9042a9de, 0x23dc, 0x4a38, {0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a}};
static const efi_guid SAVE_GUID = {0x5f1a7b2c, 0x3d4e, 0x4f60, {0x8a, 0x91, 0xb2, 0xc3, 0xd4, 0xe5, 0xf6, 0x07}};

_Static_assert(offsetof(efi_boot_services, allocate_pool)      == 64,  "boot services layout");
_Static_assert(offsetof(efi_boot_services, create_event)       == 80,  "boot services layout");
_Static_assert(offsetof(efi_boot_services, wait_for_event)     == 96,  "boot services layout");
_Static_assert(offsetof(efi_boot_services, close_event)        == 112, "boot services layout");
_Static_assert(offsetof(efi_boot_services, stall)              == 248, "boot services layout");
_Static_assert(offsetof(efi_boot_services, set_watchdog_timer) == 256, "boot services layout");
_Static_assert(offsetof(efi_boot_services, locate_protocol)    == 320, "boot services layout");
_Static_assert(offsetof(efi_runtime_services, get_variable)    == 72,  "runtime services layout");
_Static_assert(offsetof(efi_runtime_services, set_variable)    == 88,  "runtime services layout");
_Static_assert(offsetof(efi_system_table, con_in)              == 48,  "system table layout");
_Static_assert(offsetof(efi_system_table, runtime)             == 88,  "system table layout");
_Static_assert(offsetof(efi_system_table, boot)                == 96,  "system table layout");
_Static_assert(sizeof(efi_gop_mode_info) == 36, "GOP mode info layout");

/* ========================================================================== */
/*  Freestanding runtime helpers (the compiler may emit calls to these)       */
/* ========================================================================== */

void *memcpy(void *d, const void *s, size_t n) {
    void *r = d;
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
    return r;
}
void *memset(void *d, int v, size_t n) {
    void *r = d;
    __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(v) : "memory");
    return r;
}
void *memmove(void *d, const void *s, size_t n) {
    u8 *dp = d; const u8 *sp = s;
    if (dp == sp || n == 0) return d;
    if (dp < sp || dp >= sp + n) return memcpy(d, s, n);
    while (n--) dp[n] = sp[n];
    return d;
}

/* ========================================================================== */
/*  Game constants & data                                                     */
/* ========================================================================== */

enum {
    LW = 320, LH = 240,           /* logical canvas */
    GROUND_Y = 216,
    PIPE_W = 26, CAP_H = 10, CAP_X = 2,
    BIRD_X = 80,
    MAX_PIPES = 6,
    NUM_LEVELS = 10,
};

/* All physics in 1/256 pixel units, stepped at 60 Hz. */
enum { GRAVITY = 38, FLAP_V = -720, MAX_FALL = 1024 };
#define FX(px) ((px) * 256)

#ifndef TURBO_STEPS            /* test builds only: simulate N ticks per frame */
#define TURBO_STEPS 1
#endif

typedef struct {
    const char *name;
    i32 speed;          /* scroll speed, 1/256 px per tick */
    u8  gap;            /* vertical opening between pipes  */
    u8  spacing;        /* horizontal distance between pipes */
    u8  amp;            /* gap oscillation amplitude (0 = static pipes) */
    u8  period;         /* oscillation period in ticks */
    u8  pipes;          /* pipes to pass to clear the level */
} level_t;

static const level_t LEVELS[NUM_LEVELS] = {
    {"SUNNY DAY",     333, 76, 120,  0,   0,  5},
    {"BLUE SKIES",    358, 72, 118,  0,   0,  6},
    {"GOLDEN HOUR",   384, 70, 116,  0,   0,  7},
    {"SUNSET",        397, 68, 116,  8, 200,  8},
    {"TWILIGHT",      422, 66, 114, 12, 190,  9},
    {"MOONLIGHT",     448, 64, 114, 16, 180, 10},
    {"STARRY NIGHT",  474, 62, 112, 20, 170, 11},
    {"AURORA",        499, 60, 112, 24, 160, 12},
    {"STORM",         525, 58, 112, 26, 150, 13},
    {"INFERNO",       540, 58, 112, 28, 145, 15},
};

enum { FX_NONE, FX_AURORA, FX_RAIN, FX_EMBERS };
enum { CEL_NONE, CEL_SUN, CEL_MOON };

typedef struct {
    u32 sky_top, sky_bot, cloud, hill_far, hill_near;
    u32 pipe_hi, pipe, pipe_lo;
    u32 grass_a, grass_b, dirt_a, dirt_b;
    u8  stars, celestial, cel_y, fx;
} theme_t;

#define RGB(r, g, b) (((u32)(r) << 16) | ((u32)(g) << 8) | (u32)(b))

static const theme_t THEMES[NUM_LEVELS] = {
    /* 1 sunny day   */ {0x3FA9D8, 0xA6E4F2, 0xFFFFFF, 0x9ADBA0, 0x6CC76F, 0x9CE659, 0x73BF2E, 0x4E7E1F,
                         0x7CD230, 0x5FB01F, 0xDED895, 0xC8BF6F,  0, CEL_SUN,  44, FX_NONE},
    /* 2 blue skies  */ {0x1E78D0, 0x8FD0FF, 0xF4FAFF, 0x8CCDC0, 0x5BB5A5, 0x6FE3CF, 0x2FB5A3, 0x1A736A,
                         0x56C98B, 0x3FA672, 0xD9D2A0, 0xC2B97C,  0, CEL_SUN,  36, FX_NONE},
    /* 3 golden hour */ {0x4A86D6, 0xFFD58A, 0xFFF1D0, 0xD2BC72, 0xA3A558, 0xB9DE5E, 0x8DB33A, 0x5C7A1F,
                         0x9CC22E, 0x7DA11F, 0xDBC184, 0xC4A769,  0, CEL_SUN,  90, FX_NONE},
    /* 4 sunset      */ {0x5B3F8C, 0xFF8A4C, 0xFFC3A0, 0x8A4B80, 0x5C2F63, 0xF28A62, 0xD0553A, 0x8E3624,
                         0x7C9A3A, 0x62802A, 0xC79A6B, 0xAE8057,  0, CEL_SUN, 150, FX_NONE},
    /* 5 twilight    */ {0x1B1F4B, 0x8D4F9E, 0xB48CC8, 0x3F3270, 0x2C2459, 0x86BFF0, 0x5A9BD5, 0x34608F,
                         0x4B7F6B, 0x3A6857, 0x8A7A8E, 0x756678, 30, CEL_MOON, 46, FX_NONE},
    /* 6 moonlight   */ {0x0B1230, 0x2B4A7A, 0x6F86B5, 0x20375E, 0x172844, 0x6AD1A2, 0x3FA37A, 0x276B4E,
                         0x3D8F63, 0x2F7650, 0x7C8CA3, 0x66768E, 60, CEL_MOON, 40, FX_NONE},
    /* 7 starry      */ {0x050816, 0x1A2350, 0x34417A, 0x131B3D, 0x0D132C, 0xA58BF0, 0x7A5BD6, 0x4B3590,
                         0x4F4C9E, 0x3D3A85, 0x5A5C86, 0x484A70, 110, CEL_MOON, 52, FX_NONE},
    /* 8 aurora      */ {0x04142A, 0x0E4B4A, 0x1F5C66, 0x0F3A44, 0x0A2832, 0x7DF5E0, 0x2ED3B7, 0x168673,
                         0x2F9C86, 0x23806E, 0x4C7F86, 0x3C6970, 70, CEL_NONE, 0, FX_AURORA},
    /* 9 storm       */ {0x2B2F36, 0x5C6670, 0x3A3F47, 0x39424A, 0x2B3238, 0xA9B7C3, 0x7C8A96, 0x56626C,
                         0x5E7A62, 0x4B654F, 0x7A7F85, 0x666B71,  0, CEL_NONE, 0, FX_RAIN},
    /* 10 inferno    */ {0x1A0505, 0xD2381B, 0x5A1D14, 0x4A0F0A, 0x2D0806, 0xA29EC2, 0x6E6A8C, 0x403D5C,
                         0xFF7A10, 0xE04E08, 0x3B2A25, 0x2A1D1A,  0, CEL_NONE, 0, FX_EMBERS},
};

#define C_OUTLINE 0x3B2A33u

/* 5x7 bitmap font; row bits are MSB-left within the low 5 bits. */
static const char CHARSET[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-:!/.+?<>,";
static const u8 FONT[][7] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* space */
    {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, /* A B */
    {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, {0x1E,0x11,0x11,0x11,0x11,0x11,0x1E}, /* C D */
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, /* E F */
    {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, /* G H */
    {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}, /* I J */
    {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, /* K L */
    {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, {0x11,0x11,0x19,0x15,0x13,0x11,0x11}, /* M N */
    {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, /* O P */
    {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, /* Q R */
    {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, /* S T */
    {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, /* U V */
    {0x11,0x11,0x11,0x15,0x15,0x15,0x0A}, {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, /* W X */
    {0x11,0x11,0x11,0x0A,0x04,0x04,0x04}, {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, /* Y Z */
    {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, /* 0 1 */
    {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}, {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}, /* 2 3 */
    {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, /* 4 5 */
    {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, /* 6 7 */
    {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, /* 8 9 */
    {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}, {0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00}, /* - : */
    {0x04,0x04,0x04,0x04,0x04,0x00,0x04}, {0x01,0x01,0x02,0x04,0x08,0x10,0x10}, /* ! / */
    {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}, {0x00,0x04,0x04,0x1F,0x04,0x04,0x00}, /* . + */
    {0x0E,0x11,0x01,0x02,0x04,0x00,0x04}, {0x02,0x04,0x08,0x10,0x08,0x04,0x02}, /* ? < */
    {0x08,0x04,0x02,0x01,0x02,0x04,0x08}, {0x00,0x00,0x00,0x00,0x0C,0x04,0x08}, /* > , */
};
_Static_assert(sizeof(FONT) / sizeof(FONT[0]) == sizeof(CHARSET) - 1, "font/charset mismatch");

/* ========================================================================== */
/*  Game state                                                                */
/* ========================================================================== */

typedef enum { ST_TITLE, ST_READY, ST_PLAY, ST_DYING, ST_OVER, ST_CLEAR, ST_WIN } state_t;

typedef struct { i32 x; i32 base; u8 phase; bool live, scored; } pipe_t;

typedef struct {
    bool flap, up, down, left, right, esc, pause, demo, quit;
} input_t;

static struct {
    state_t state;
    u32  tick;          /* global animation clock (stops while paused) */
    u32  frames;        /* ticks spent in PLAY this level (drives pipe wobble) */
    u32  timer;         /* ticks in current state */
    int  level;         /* 0..9 */
    int  score, score_start, hi;
    bool hi_dirty, new_best, landed, demo, paused;
    i32  by, vy;        /* bird centre Y / velocity, 1/256 px */
    i32  scroll;        /* world scroll, 1/256 px */
    i32  next_x;        /* x of the next pipe to spawn, 1/256 px */
    int  last_cy;
    int  spawned, passed;
    pipe_t pipes[MAX_PIPES];
    u64  rng;
} G;

static u32 canvas[LW * LH];

static efi_system_table *g_st;
static efi_boot_services *g_bs;
static efi_gop *g_gop;
static u32 *g_back;
static int g_scale, g_bw, g_bh, g_ox, g_oy;

/* ========================================================================== */
/*  Small utilities                                                           */
/* ========================================================================== */

static u32 rnd(void) {
    u64 x = G.rng;
    x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
    G.rng = x;
    return (u32)((x * 0x2545F4914F6CDD1Dull) >> 32);
}

/* Parabolic sine: period 256 units, output -256..256. */
static int sin256(int a) {
    a &= 255;
    int s = 1;
    if (a >= 128) { a -= 128; s = -1; }
    return s * (a * (128 - a)) / 16;
}

static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static u32 lerp_c(u32 a, u32 b, int t) {  /* t: 0..256 */
    int ar = (a >> 16) & 255, ag = (a >> 8) & 255, ab = a & 255;
    int br = (b >> 16) & 255, bg = (b >> 8) & 255, bb = b & 255;
    return RGB(ar + (br - ar) * t / 256, ag + (bg - ag) * t / 256, ab + (bb - ab) * t / 256);
}

/* ========================================================================== */
/*  2-D drawing primitives (all clipped)                                      */
/* ========================================================================== */

static inline void put(int x, int y, u32 c) {
    if ((unsigned)x < LW && (unsigned)y < LH) canvas[y * LW + x] = c;
}

static void fill_rect(int x, int y, int w, int h, u32 c) {
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > LW ? LW : x + w, y1 = y + h > LH ? LH : y + h;
    for (int j = y0; j < y1; j++) {
        u32 *row = &canvas[j * LW];
        for (int i = x0; i < x1; i++) row[i] = c;
    }
}

static void fill_circle(int cx, int cy, int r, u32 c) {
    for (int dy = -r; dy <= r; dy++)
        for (int dx = -r; dx <= r; dx++)
            if (dx * dx + dy * dy <= r * r) put(cx + dx, cy + dy, c);
}

static void blend_px(int x, int y, u32 c, int a) {
    if ((unsigned)x < LW && (unsigned)y < LH) canvas[y * LW + x] = lerp_c(canvas[y * LW + x], c, a);
}

static void tint_screen(u32 c, int a) {
    for (int i = 0; i < LW * LH; i++) canvas[i] = lerp_c(canvas[i], c, a);
}

/* ----- text ----- */

static const u8 *glyph(char c) {
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    for (int i = 0; CHARSET[i]; i++) if (CHARSET[i] == c) return FONT[i];
    return FONT[0];
}

static int text_w(const char *t, int s) {
    int n = 0;
    while (t[n]) n++;
    return n ? n * 6 * s - s : 0;
}

static void draw_text(int x, int y, const char *t, int s, u32 col) {
    for (; *t; t++, x += 6 * s) {
        const u8 *g = glyph(*t);
        for (int r = 0; r < 7; r++)
            for (int c = 0; c < 5; c++)
                if (g[r] & (0x10 >> c)) fill_rect(x + c * s, y + r * s, s, s, col);
    }
}

static void draw_text_fx(int x, int y, const char *t, int s, u32 col, u32 edge) {
    static const i32 o[8][2] = {{-1,0},{1,0},{0,-1},{0,1},{-1,-1},{1,-1},{-1,1},{1,1}};
    for (int i = 0; i < 8; i++) draw_text(x + o[i][0], y + o[i][1], t, s, edge);
    draw_text(x, y, t, s, col);
}

static void text_center(int y, const char *t, int s, u32 col, u32 edge) {
    draw_text_fx((LW - text_w(t, s)) / 2, y, t, s, col, edge);
}

static char *put_str(char *p, const char *s) { while (*s) *p++ = *s++; return p; }
static char *put_uint(char *p, u32 v) {
    char t[10]; int n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) *p++ = t[--n];
    return p;
}

/* ========================================================================== */
/*  Level logic                                                               */
/* ========================================================================== */

static int gap_center_at(const pipe_t *p, const level_t *L, u32 frames) {
    if (!L->amp) return p->base;
    int a = (int)((frames * (65536u / L->period)) >> 8) + p->phase;
    return p->base + L->amp * sin256(a) / 256;
}

static inline int gap_center(const pipe_t *p, const level_t *L) {
    return gap_center_at(p, L, G.frames);
}

static void begin_level(int lvl) {
    G.level = lvl;
    G.score = G.score_start;
    G.state = ST_READY;
    G.timer = 0; G.frames = 0;
    G.by = FX(108); G.vy = 0;
    G.spawned = G.passed = 0;
    G.next_x = FX(LW + 80);
    G.last_cy = 108;
    G.landed = false;
    for (int i = 0; i < MAX_PIPES; i++) G.pipes[i].live = false;
}

static void spawn_pipe(const level_t *L) {
    pipe_t *p = NULL;
    for (int i = 0; i < MAX_PIPES; i++) if (!G.pipes[i].live) { p = &G.pipes[i]; break; }
    if (!p) return;
    int half = L->gap / 2;
    int lo = 16 + half + L->amp, hi = GROUND_Y - 16 - half - L->amp;
    int c = lo + (int)(rnd() % (u32)(hi - lo + 1));
    c = clampi(c, G.last_cy - 64, G.last_cy + 64);   /* keep consecutive gaps reachable */
    c = clampi(c, lo, hi);
    G.last_cy = c;
    *p = (pipe_t){.x = G.next_x, .base = c, .phase = (u8)rnd(), .live = true, .scored = false};
    G.spawned++;
    G.next_x += FX(L->spacing);
}

static inline bool overlap(int al, int at, int ar, int ab, int bl, int bt, int br, int bb) {
    return al < br && ar > bl && at < bb && ab > bt;
}

static bool hits_pipe(const pipe_t *p, const level_t *L, int bl, int bt, int br, int bb) {
    int px = p->x >> 8, cy = gap_center(p, L);
    int gt = cy - L->gap / 2, gb = cy + L->gap / 2;
    return overlap(bl, bt, br, bb, px, 0, px + PIPE_W, gt - CAP_H)
        || overlap(bl, bt, br, bb, px - CAP_X, gt - CAP_H, px + PIPE_W + CAP_X, gt)
        || overlap(bl, bt, br, bb, px - CAP_X, gb, px + PIPE_W + CAP_X, gb + CAP_H)
        || overlap(bl, bt, br, bb, px, gb + CAP_H, px + PIPE_W, GROUND_Y);
}

#ifndef DEMO_BIAS
#define DEMO_BIAS 12
#endif
#ifndef DEMO_LOOKAHEAD
#define DEMO_LOOKAHEAD 28
#endif

/* Autopilot used by DEMO mode: aim a little below the next gap's centre. */
static bool demo_wants_flap(const level_t *L) {
    const pipe_t *n = NULL;
    for (int i = 0; i < MAX_PIPES; i++) {
        const pipe_t *p = &G.pipes[i];
        if (!p->live || p->scored) continue;
        if ((p->x >> 8) + PIPE_W + CAP_X + 2 < BIRD_X - 5) continue;
        if (!n || p->x < n->x) n = p;
    }
    int target = 110;
    if (n) {                                        /* aim where the gap will be on arrival */
        int ahead = ((n->x >> 8) + PIPE_W / 2 - BIRD_X) * 256 / L->speed;
        target = gap_center_at(n, L, G.frames + (u32)clampi(ahead, 0, DEMO_LOOKAHEAD)) + DEMO_BIAS;
    }
    int err = (G.by >> 8) - target;                 /* > 0: bird is below the aim point */
    if (err > 14) return G.vy >= -384;              /* far below: flap quickly to climb */
    return err > 0 && G.vy >= 0;
}

static void save_hi(void);

static void go_title(void) {
    save_hi();
    G.state = ST_TITLE; G.timer = 0; G.demo = false; G.paused = false;
    G.by = FX(120); G.vy = 0;
    for (int i = 0; i < MAX_PIPES; i++) G.pipes[i].live = false;
}

static void die(void) {
    G.state = ST_DYING; G.timer = 0; G.landed = false;
    G.new_best = false;
    if (!G.demo && G.hi_dirty) { G.new_best = true; save_hi(); }
}

static void start_run(int lvl, bool demo) {
    G.demo = demo; G.score_start = 0; G.new_best = false;
    begin_level(lvl);
}

/* ========================================================================== */
/*  Simulation step (60 Hz)                                                   */
/* ========================================================================== */

static void step(const input_t *in) {
    if (in->pause && (G.state == ST_READY || G.state == ST_PLAY)) G.paused = !G.paused;
    if (G.paused) return;

    const level_t *L = &LEVELS[G.level];
    G.tick++; G.timer++;
    bool flap = in->flap || in->up;

    if (in->esc && G.state != ST_TITLE) { go_title(); return; }
    if (in->demo && G.state == ST_TITLE) { start_run(G.level, true); return; }

    switch (G.state) {
    case ST_TITLE:
        G.scroll += LEVELS[G.level].speed;
        G.by = FX(122) + sin256((int)G.tick * 5) * 4;
        if (in->left  || in->down) G.level = (G.level + NUM_LEVELS - 1) % NUM_LEVELS;
        if (in->right || in->up)   G.level = (G.level + 1) % NUM_LEVELS;
        if (in->flap) start_run(G.level, false);
        break;

    case ST_READY:
        G.scroll += L->speed;
        G.by = FX(108) + sin256((int)G.tick * 5) * 4;
        if (G.demo ? G.timer > 50 : flap) { G.state = ST_PLAY; G.timer = 0; G.vy = FLAP_V; }
        break;

    case ST_PLAY: {
        if (G.demo ? demo_wants_flap(L) : flap) G.vy = FLAP_V;
        G.vy = G.vy + GRAVITY > MAX_FALL ? MAX_FALL : G.vy + GRAVITY;
        G.by += G.vy;
        if (G.by < FX(4)) { G.by = FX(4); if (G.vy < 0) G.vy = 0; }   /* ceiling */

        G.frames++;
        G.scroll += L->speed;
        G.next_x -= L->speed;
        for (int i = 0; i < MAX_PIPES; i++) {
            pipe_t *p = &G.pipes[i];
            if (!p->live) continue;
            p->x -= L->speed;
            if ((p->x >> 8) + PIPE_W + CAP_X < 0) p->live = false;
        }
        if (G.spawned < L->pipes && G.next_x <= FX(LW + 4)) spawn_pipe(L);

        /* scoring */
        for (int i = 0; i < MAX_PIPES; i++) {
            pipe_t *p = &G.pipes[i];
            if (p->live && !p->scored && (p->x >> 8) + PIPE_W < BIRD_X - 5) {
                p->scored = true; G.passed++; G.score++;
                if (!G.demo && G.score > G.hi) { G.hi = G.score; G.hi_dirty = true; }
            }
        }

        /* collisions */
        int cy = G.by >> 8;
        int bl = BIRD_X - 5, br = BIRD_X + 5, bt = cy - 4, bb = cy + 4;
        bool hit = bb >= GROUND_Y;
        for (int i = 0; i < MAX_PIPES && !hit; i++)
            if (G.pipes[i].live && hits_pipe(&G.pipes[i], L, bl, bt, br, bb)) hit = true;
        if (hit) { die(); break; }

        if (G.passed >= L->pipes) {
            G.state = ST_CLEAR; G.timer = 0;
            G.score_start = G.score;
        }
        break;
    }

    case ST_DYING:
        G.vy = G.vy + GRAVITY > MAX_FALL ? MAX_FALL : G.vy + GRAVITY;
        G.by += G.vy;
        if ((G.by >> 8) + 5 >= GROUND_Y) { G.by = FX(GROUND_Y - 5); G.vy = 0; G.landed = true; }
        if ((G.landed && G.timer > 40) || G.timer > 150) { G.state = ST_OVER; G.timer = 0; }
        break;

    case ST_OVER:
        if (G.demo ? G.timer > 70 : (G.timer > 30 && in->flap)) {
            G.score = G.score_start;
            begin_level(G.level);
        }
        break;

    case ST_CLEAR:
    case ST_WIN: {
        int target = FX(G.state == ST_WIN ? 142 : 104) + sin256((int)G.tick * 5) * 3;
        G.by += (target - G.by) / 10;
        G.scroll += L->speed;
        for (int i = 0; i < MAX_PIPES; i++) {
            pipe_t *p = &G.pipes[i];
            if (!p->live) continue;
            p->x -= L->speed;
            if ((p->x >> 8) + PIPE_W + CAP_X < 0) p->live = false;
        }
        if (G.state == ST_CLEAR && G.timer > 150) {
            if (G.level + 1 < NUM_LEVELS) begin_level(G.level + 1);
            else { G.state = ST_WIN; G.timer = 0; save_hi(); }
        } else if (G.state == ST_WIN && ((G.demo && G.timer > 360) || (G.timer > 60 && in->flap))) {
            go_title();
        }
        break;
    }
    }
}

/* ========================================================================== */
/*  Rendering                                                                 */
/* ========================================================================== */

static int hill_h(int a, int base, int amp) {
    return base - amp * (3 * sin256(a) + sin256(2 * a + 80) + 1024) / 2048;
}

static void draw_background(const theme_t *T) {
    const int sp = G.scroll >> 8;
    const bool flash = T->fx == FX_RAIN && (G.tick % 360) < 4;

    for (int y = 0; y < GROUND_Y; y++) {
        u32 c = lerp_c(T->sky_top, T->sky_bot, y * 256 / GROUND_Y);
        if (flash) c = lerp_c(c, 0xFFFFFF, 170);
        fill_rect(0, y, LW, 1, c);
    }

    for (int i = 0; i < T->stars; i++) {
        int x = (i * 97 + 13) % LW, y = (i * 53 + 7) % 150;
        int tw = ((int)G.tick / 12 + i * 7) & 7;
        u32 c = tw < 2 ? 0x8890B8 : 0xF4F4FF;
        put(x, y, c);
        if (i % 5 == 0 && tw >= 2) { put(x + 1, y, c); put(x, y + 1, c); put(x + 1, y + 1, c); }
    }

    if (T->fx == FX_AURORA) {
        for (int x = 0; x < LW; x++) {
            int top = 34 + sin256(x * 2 + (int)G.tick) / 10;
            int h = 38 + sin256(x * 3 - (int)G.tick * 2) / 14;
            u32 col = lerp_c(0x30FF9A, 0x8A5BFF, (sin256(x + (int)G.tick / 2) + 256) / 2);
            for (int k = 0; k < h; k++) blend_px(x, top + k, col, k * 90 / h);
        }
    }

    if (T->celestial == CEL_SUN) {
        fill_circle(276, T->cel_y, 17, lerp_c(0xFFF3B0, T->sky_bot, 140));
        fill_circle(276, T->cel_y, 13, 0xFFD84D);
    } else if (T->celestial == CEL_MOON) {
        fill_circle(276, T->cel_y, 13, 0xEFEDDF);
        fill_circle(271, T->cel_y - 4, 2, 0xD0CEBE);
        fill_circle(280, T->cel_y + 2, 3, 0xD0CEBE);
        fill_circle(273, T->cel_y + 6, 2, 0xD0CEBE);
    }

    for (int i = 0; i < 6; i++) {          /* parallax clouds */
        int span = LW + 80;
        int cx = ((i * 83 + 200 - sp / (3 + i % 3)) % span + span) % span - 40;
        int cy = 24 + (i * 29) % 70, r = 7 + (i % 3) * 2;
        fill_circle(cx - r, cy + 3, r - 3, T->cloud);
        fill_circle(cx, cy, r, T->cloud);
        fill_circle(cx + r + 1, cy + 3, r - 3, T->cloud);
        fill_rect(cx - r, cy + 3, 2 * r + 2, r - 2, T->cloud);
    }

    for (int x = 0; x < LW; x++) {         /* two parallax hill layers */
        int h = hill_h(x + sp / 6, 168, 40);
        fill_rect(x, h, 1, GROUND_Y - h, T->hill_far);
    }
    for (int x = 0; x < LW; x++) {
        int h = hill_h((x + sp / 3) * 2 + 40, 192, 26);
        fill_rect(x, h, 1, GROUND_Y - h, T->hill_near);
    }
}

static void pipe_piece(int x, int y, int w, int h, const theme_t *T) {
    if (h <= 0) return;
    fill_rect(x, y, w, h, C_OUTLINE);
    fill_rect(x + 1, y + 1, w - 2, h - 2, T->pipe);
    fill_rect(x + 2, y + 1, 3, h - 2, T->pipe_hi);
    fill_rect(x + w - 5, y + 1, 4, h - 2, T->pipe_lo);
}

static void draw_pipes(const theme_t *T, const level_t *L) {
    for (int i = 0; i < MAX_PIPES; i++) {
        const pipe_t *p = &G.pipes[i];
        if (!p->live) continue;
        int px = p->x >> 8, cy = gap_center(p, L);
        int gt = cy - L->gap / 2, gb = cy + L->gap / 2;
        pipe_piece(px, -2, PIPE_W, gt - CAP_H + 2, T);
        pipe_piece(px - CAP_X, gt - CAP_H, PIPE_W + 2 * CAP_X, CAP_H, T);
        pipe_piece(px - CAP_X, gb, PIPE_W + 2 * CAP_X, CAP_H, T);
        pipe_piece(px, gb + CAP_H, PIPE_W, GROUND_Y - gb - CAP_H + 2, T);
    }
}

static void draw_ground(const theme_t *T) {
    const int sp = G.scroll >> 8;
    fill_rect(0, GROUND_Y, LW, LH - GROUND_Y, T->dirt_a);
    for (int y = GROUND_Y + 10; y < LH; y++)
        for (int x = 0; x < LW; x++)
            if ((((x + sp) >> 3) + (y >> 3)) & 1) canvas[y * LW + x] = T->dirt_b;
    for (int y = GROUND_Y + 2; y < GROUND_Y + 9; y++)
        for (int x = 0; x < LW; x++)
            canvas[y * LW + x] = (((x + y + sp) / 6) & 1) ? T->grass_a : T->grass_b;
    fill_rect(0, GROUND_Y, LW, 2, C_OUTLINE);
    fill_rect(0, GROUND_Y + 9, LW, 1, C_OUTLINE);
}

/* Hand-drawn 17x11 sprite. K outline, H/Y body, L belly, W eye white, B pupil, R/O beak. */
static const char *const BIRD_SPRITE[11] = {
    "....KKKKKKK......",
    "..KKHHHHHHHKK....",
    ".KHHHHHHHHWWWK...",
    "KYYYYYYYYYWWBK...",
    "KYYYYYYYYYWWBK...",
    "KYYYYYYYYYYYKKKKK",
    "KYYYYYYYYYYYKRRRK",
    "KLLLLLLLLLLLKOOOK",
    ".KLLLLLLLLLLLKKKK",
    "..KKLLLLLLLLKK...",
    "....KKKKKKKK.....",
};
static const char *const WING_SPRITE[4] = {
    ".KKKKK.",
    "KWWWWWK",
    "KWWWWK.",
    ".KKKK..",
};

static u32 sprite_color(char c) {
    switch (c) {
    case 'K': case 'B': return C_OUTLINE;
    case 'H': return 0xFFDB4D;
    case 'Y': return 0xF7C531;
    case 'L': return 0xFBE9A0;
    case 'W': return 0xFFFFFF;
    case 'R': return 0xF05A28;
    case 'O': return 0xF99B2A;
    default:  return 0;
    }
}

static void draw_sprite(const char *const *rows, int h, int x, int y) {
    for (int j = 0; j < h; j++)
        for (int i = 0; rows[j][i]; i++)
            if (rows[j][i] != '.') put(x + i, y + j, sprite_color(rows[j][i]));
}

static void draw_bird(int cx, int cy, bool dead) {
    static const int wing_dy[4] = {0, -2, 0, 2};
    int x = cx - 8, y = cy - 5;
    draw_sprite(BIRD_SPRITE, 11, x, y);
    draw_sprite(WING_SPRITE, 4, x + 1, y + 5 + (dead ? 2 : wing_dy[(G.tick / 4) & 3]));
    if (dead) {            /* X eyes */
        put(x + 10, y + 2, 0xFFFFFF); put(x + 11, y + 2, 0xFFFFFF); put(x + 12, y + 2, 0xFFFFFF);
        put(x + 10, y + 2, C_OUTLINE); put(x + 12, y + 2, C_OUTLINE); put(x + 11, y + 3, C_OUTLINE);
        put(x + 10, y + 4, C_OUTLINE); put(x + 12, y + 4, C_OUTLINE); put(x + 12, y + 3, 0xFFFFFF);
    }
}

static void draw_effects(const theme_t *T) {
    if (T->fx == FX_RAIN) {
        for (int i = 0; i < 70; i++) {
            int x = ((i * 37 + 11) % (LW + 40) - (int)G.tick * 2 % (LW + 40) + (LW + 40)) % (LW + 40);
            int y = ((i * 59) % GROUND_Y + (int)G.tick * (6 + i % 3)) % GROUND_Y;
            for (int k = 0; k < 6; k++) blend_px(x - k / 2, y + k, 0xC8D8F0, 150);
        }
    } else if (T->fx == FX_EMBERS) {
        for (int i = 0; i < 44; i++) {
            int y = GROUND_Y - (((int)G.tick * (1 + i % 3) / 2 + i * 29) % GROUND_Y);
            int x = (i * 53) % LW + sin256((int)G.tick * 2 + i * 31) / 40;
            u32 c = (i & 1) ? 0xFFB020 : 0xFF5A10;
            fill_rect(x, y, 2, 2, c);
        }
    }
}

static void draw_hud(void) {
    const level_t *L = &LEVELS[G.level];
    char b[48], *p;

    p = put_str(b, "LEVEL "); p = put_uint(p, (u32)G.level + 1); *p = 0;
    draw_text_fx(6, 6, b, 1, 0xFFFFFF, C_OUTLINE);
    fill_rect(5, 17, 62, 7, C_OUTLINE);
    fill_rect(6, 18, 60, 5, 0x6B6070);
    fill_rect(6, 18, 60 * G.passed / L->pipes, 5, 0xFFD84D);

    p = put_str(b, "BEST "); p = put_uint(p, (u32)G.hi); *p = 0;
    draw_text_fx(LW - 6 - text_w(b, 1), 6, b, 1, 0xFFE08A, C_OUTLINE);

    p = put_uint(b, (u32)G.score); *p = 0;
    text_center(10, b, 3, 0xFFFFFF, C_OUTLINE);
}

static void draw_panel(int x, int y, int w, int h) {
    fill_rect(x, y, w, h, C_OUTLINE);
    fill_rect(x + 2, y + 2, w - 4, h - 4, 0xFBFCC7);
    fill_rect(x + 3, y + 3, w - 6, h - 6, 0xDED895);
}

static void render(void) {
    const theme_t *T = &THEMES[G.level];
    const level_t *L = &LEVELS[G.level];
    char b[64], *p;
    const bool blink = (G.tick / 24) & 1;

    draw_background(T);
    draw_pipes(T, L);
    draw_ground(T);

    int bird_y = G.by >> 8;
    bool in_game = G.state != ST_TITLE;
    draw_bird(BIRD_X + (G.state == ST_TITLE || G.state == ST_WIN ? 80 : 0), bird_y, G.state == ST_DYING || G.state == ST_OVER);
    draw_effects(T);

    switch (G.state) {
    case ST_TITLE:
        text_center(16, "FLAPPY", 5, 0xFFD84D, C_OUTLINE);
        text_center(56, "BIRD", 5, 0xFFD84D, C_OUTLINE);
        p = put_str(b, "< LEVEL "); p = put_uint(p, (u32)G.level + 1); p = put_str(p, " >"); *p = 0;
        text_center(146, b, 2, 0xFFFFFF, C_OUTLINE);
        text_center(164, L->name, 1, 0xFFE08A, C_OUTLINE);
        if (blink) text_center(178, "SPACE TO PLAY", 2, 0xFFFFFF, C_OUTLINE);
        text_center(201, "A DEMO   P PAUSE   ESC EXIT", 1, 0xFFFFFF, C_OUTLINE);
        p = put_str(b, "BEST "); p = put_uint(p, (u32)G.hi); p = put_str(p, "   10 LEVELS"); *p = 0;
        text_center(224, b, 1, 0xFFFFFF, C_OUTLINE);
        break;

    case ST_READY:
        draw_hud();
        p = put_str(b, "LEVEL "); p = put_uint(p, (u32)G.level + 1); *p = 0;
        text_center(40, b, 3, 0xFFFFFF, C_OUTLINE);
        text_center(68, L->name, 2, 0xFFE08A, C_OUTLINE);
        p = put_str(b, "PASS "); p = put_uint(p, L->pipes); p = put_str(p, " PIPES"); *p = 0;
        text_center(88, b, 1, 0xFFFFFF, C_OUTLINE);
        if (!G.demo && blink) text_center(150, "SPACE TO FLAP", 2, 0xFFFFFF, C_OUTLINE);
        break;

    case ST_PLAY:
    case ST_DYING:
        draw_hud();
        break;

    case ST_OVER:
        draw_hud();
        draw_panel(50, 58, 220, 118);
        text_center(68, "GAME OVER", 3, 0xF4511E, C_OUTLINE);
        p = put_str(b, "SCORE "); p = put_uint(p, (u32)G.score); *p = 0;
        text_center(100, b, 2, 0x543847, 0xDED895);
        p = put_str(b, "BEST "); p = put_uint(p, (u32)G.hi); if (G.new_best) p = put_str(p, " NEW!"); *p = 0;
        text_center(120, b, 2, G.new_best ? 0xF4511E : 0x543847, 0xDED895);
        p = put_str(b, "LEVEL "); p = put_uint(p, (u32)G.level + 1); p = put_str(p, "  ");
        p = put_uint(p, (u32)G.passed); p = put_str(p, "/"); p = put_uint(p, L->pipes); *p = 0;
        text_center(142, b, 1, 0x543847, 0xDED895);
        if (blink || G.demo) text_center(158, G.demo ? "DEMO RETRY" : "SPACE RETRY   ESC MENU", 1, 0x543847, 0xDED895);
        break;

    case ST_CLEAR:
        draw_hud();
        p = put_str(b, "LEVEL "); p = put_uint(p, (u32)G.level + 1); p = put_str(p, " CLEAR!"); *p = 0;
        text_center(40, b, 3, 0xFFD84D, C_OUTLINE);
        if (G.level + 1 < NUM_LEVELS) {
            p = put_str(b, "NEXT "); p = put_str(p, LEVELS[G.level + 1].name); *p = 0;
            text_center(70, b, 2, 0xFFFFFF, C_OUTLINE);
        }
        break;

    case ST_WIN:
        for (int i = 0; i < 70; i++) {          /* confetti */
            static const u32 pal[6] = {0xFF4D4D, 0xFFD84D, 0x4DFF88, 0x4DB8FF, 0xC04DFF, 0xFF8A4D};
            int x = (i * 47 + sin256((int)G.tick * 3 + i * 17) / 12 + LW) % LW;
            int y = ((int)G.tick * (2 + i % 3) + i * 37) % LH;
            fill_rect(x, y, 2, 4, pal[i % 6]);
        }
        text_center(24, "YOU WIN!", 5, 0xFFD84D, C_OUTLINE);
        text_center(70, "ALL 10 LEVELS CLEARED", 2, 0xFFFFFF, C_OUTLINE);
        p = put_str(b, "SCORE "); p = put_uint(p, (u32)G.score); p = put_str(p, "   BEST "); p = put_uint(p, (u32)G.hi); *p = 0;
        text_center(94, b, 2, 0xFFE08A, C_OUTLINE);
        if (blink) text_center(176, "SPACE FOR MENU", 2, 0xFFFFFF, C_OUTLINE);
        break;
    }

    if (G.demo && blink && in_game) draw_text_fx(LW / 2 - 12, 40 + (G.state == ST_READY ? 60 : 0), "DEMO", 1, 0xFF8080, C_OUTLINE);
    if (G.state == ST_DYING && G.timer < 6) tint_screen(0xFFFFFF, (int)(6 - G.timer) * 40);
    if (G.paused) {
        tint_screen(0x000000, 120);
        text_center(104, "PAUSED", 4, 0xFFFFFF, C_OUTLINE);
    }
}

/* Integer-scale the canvas into the back buffer and push it to the screen. */
static void present(void) {
    const int s = g_scale;
    for (int y = 0; y < LH; y++) {
        u32 *row0 = g_back + (size_t)y * s * g_bw;
        u32 *o = row0;
        const u32 *src = &canvas[y * LW];
        for (int x = 0; x < LW; x++) {
            u32 c = src[x];
            for (int k = 0; k < s; k++) *o++ = c;
        }
        for (int k = 1; k < s; k++) memcpy(row0 + (size_t)k * g_bw, row0, (size_t)g_bw * 4);
    }
    g_gop->blt(g_gop, (efi_pixel *)g_back, BLT_BUFFER_TO_VIDEO, 0, 0, (uintn)g_ox, (uintn)g_oy,
               (uintn)g_bw, (uintn)g_bh, 0);
}

/* ========================================================================== */
/*  Persistence (best score in a UEFI variable; failures are ignored)         */
/* ========================================================================== */

static const char16 HI_VAR[] = u"FlappyBirdBest";

static void load_hi(void) {
    u32 v = 0; uintn size = sizeof v;
    if (g_st->runtime->get_variable(HI_VAR, &SAVE_GUID, NULL, &size, &v) == EFI_SUCCESS && v < 100000)
        G.hi = (int)v;
}

static void save_hi(void) {
    if (!G.hi_dirty) return;
    u32 v = (u32)G.hi;
    g_st->runtime->set_variable(HI_VAR, &SAVE_GUID, VAR_NV | VAR_BS | VAR_RT, sizeof v, &v);
    G.hi_dirty = false;
}

/* ========================================================================== */
/*  Input                                                                     */
/* ========================================================================== */

static input_t poll_input(void) {
    input_t in = {0};
    efi_input_key k;
    while (g_st->con_in->read_key(g_st->con_in, &k) == EFI_SUCCESS) {
        switch (k.scan_code) {
        case 0x01: in.up = true;    break;
        case 0x02: in.down = true;  break;
        case 0x03: in.right = true; break;
        case 0x04: in.left = true;  break;
        case 0x17: in.esc = true;   break;
        default: break;
        }
        switch (k.unicode_char) {
        case ' ': case '\r': case 'w': case 'W': in.flap = true; break;
        case 'p': case 'P': in.pause = true; break;
        case 'a': case 'A': in.demo = true;  break;
        default: break;
        }
    }
    return in;
}

/* ========================================================================== */
/*  Entry point                                                               */
/* ========================================================================== */

static void say(const char16 *msg) {
    g_st->con_out->output_string(g_st->con_out, msg);
}

efi_status EFIAPI efi_main(efi_handle image, efi_system_table *st) {
    (void)image;
    g_st = st; g_bs = st->boot;

    g_bs->set_watchdog_timer(0, 0, 0, NULL);        /* otherwise firmware reboots us after 5 min */
    st->con_out->enable_cursor(st->con_out, false);

    if (g_bs->locate_protocol(&GOP_GUID, NULL, (void **)&g_gop) != EFI_SUCCESS || !g_gop) {
        say(u"FlappyBird: no graphics output (GOP) available.\r\n");
        g_bs->stall(3000000);
        return EFI_ERROR_BIT | 3;
    }

    /* Pick the smallest mode that still fits 2x our 320x240 canvas. */
    u32 best = g_gop->mode->mode;
    u64 best_area = ~0ull;
    for (u32 i = 0; i < g_gop->mode->max_mode; i++) {
        efi_gop_mode_info *info; uintn sz;
        if (g_gop->query_mode(g_gop, i, &sz, &info) != EFI_SUCCESS) continue;
        u64 area = (u64)info->hres * info->vres;
        if (info->hres >= 640 && info->vres >= 480 && area < best_area) { best = i; best_area = area; }
        g_bs->free_pool(info);
    }
    if (best != g_gop->mode->mode) g_gop->set_mode(g_gop, best);

    int sw = (int)g_gop->mode->info->hres, sh = (int)g_gop->mode->info->vres;
    g_scale = sw / LW < sh / LH ? sw / LW : sh / LH;
    if (g_scale < 1) {
        say(u"FlappyBird: screen resolution too small.\r\n");
        g_bs->stall(3000000);
        return EFI_ERROR_BIT | 3;
    }
    g_bw = LW * g_scale; g_bh = LH * g_scale;
    g_ox = (sw - g_bw) / 2; g_oy = (sh - g_bh) / 2;

    if (g_bs->allocate_pool(POOL_LOADER_DATA, (uintn)g_bw * (uintn)g_bh * 4, (void **)&g_back) != EFI_SUCCESS)
        return EFI_ERROR_BIT | 9;

    efi_pixel black = {0, 0, 0, 0};
    g_gop->blt(g_gop, &black, BLT_VIDEO_FILL, 0, 0, 0, 0, (uintn)sw, (uintn)sh, 0);

    efi_event timer;
    if (g_bs->create_event(EVT_TIMER, 0, NULL, NULL, &timer) != EFI_SUCCESS) return EFI_ERROR_BIT | 9;
    g_bs->set_timer(timer, TIMER_PERIODIC, 166667);   /* 60 Hz */

    G.rng = (u64)__builtin_ia32_rdtsc() | 1;
    load_hi();
    go_title();

    for (;;) {
        uintn idx;
        g_bs->wait_for_event(1, &timer, &idx);

        input_t in = poll_input();
        if (in.esc && G.state == ST_TITLE) break;

        for (int i = 0; i < TURBO_STEPS; i++) { step(&in); in = (input_t){0}; }
        render();
        present();
    }

    save_hi();
    g_bs->set_timer(timer, 0, 0);
    g_bs->close_event(timer);
    g_bs->free_pool(g_back);
    st->con_out->clear_screen(st->con_out);
    st->con_out->enable_cursor(st->con_out, true);
    return EFI_SUCCESS;
}
