/*
 * sid_tui — Concise 80x24 ANSI/VT100 TUI for the 6-chip SRR SID resource.
 *
 * Uses lux_region_t[] and lux_route_input() natively in 80x24 character-cell
 * coordinates, renders via 24-bit SGR + Unicode fractional blocks + Braille,
 * reads SGR mouse + raw keyboard via termios, and talks srr_udp to sid_emu
 * (or Parallax P1) on 127.0.0.1:8888 simultaneously with the Web GUI.
 */

#define _POSIX_C_SOURCE 200809L
#include "lux/lux.h"
#include "../common/sid_client.h"

#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#define TUI_W 80
#define TUI_H 24

enum {
    TK_PANEL = 0,
    TK_CHIP,
    TK_ARP,
    TK_STAT,
    TK_KBD_V,
    TK_GET,
    TK_PANIC,
    TK_QUIT,
    TK_HBAR,
    TK_VBAR,
    TK_BTN,
    TK_SEMI,
    TK_CENT,
    TK_OCT_BTN,
    TK_KBD
};

enum {
    TID_TOP      = 1,
    TID_CHIP     = 2,
    TID_ARP      = 3,
    TID_STAT     = 4,
    TID_KBD_V1   = 5,
    TID_KBD_V2   = 6,
    TID_KBD_V3   = 7,
    TID_KBD_ALL  = 8,
    TID_GET      = 9,
    TID_PANIC    = 10,
    TID_QUIT     = 11,
    TID_FLT_V1   = 60,
    TID_FLT_V2   = 61,
    TID_FLT_V3   = 62,
    TID_FLT_LP   = 63,
    TID_FLT_BP   = 64,
    TID_FLT_HP   = 65,
    TID_FLT_FC   = 66,
    TID_FLT_RES  = 67,
    TID_FLT_VOL  = 68,
    TID_OCT_UP   = 70,
    TID_OCT_DN   = 71,
    TID_KBD      = 72
};

typedef struct {
    uint8_t r, g, b;
} rgb_t;

static const rgb_t PAL[16] = {
    {0x11,0x13,0x17}, {0xf4,0xf1,0xde}, {0xe0,0x7a,0x5f}, {0x81,0xb2,0x9a},
    {0xf2,0xcc,0x8f}, {0x3d,0x40,0x5b}, {0x5f,0xa8,0xd3}, {0xbc,0x47,0x49},
    {0x2b,0x2d,0x42}, {0x8d,0x99,0xae}, {0xed,0xf2,0xf4}, {0xff,0xb7,0x03},
    {0x06,0xd6,0xa0}, {0x11,0x8a,0xb2}, {0xef,0x47,0x6f}, {0x07,0x3b,0x4c}
};

typedef struct {
    char    ch[8];
    uint8_t fg;
    uint8_t bg;
} cell_t;

static cell_t cur_buf[TUI_H][TUI_W];
static cell_t prev_buf[TUI_H][TUI_W];

static uint8_t  sid_regs[25];
static uint8_t  prev_regs[25];
static uint8_t  last_pulsed_regs[25];
static uint8_t  remote_active[SRR_SID_MAX_CHIPS];
static uint8_t  active_chip = 0;
static uint8_t  kbd_voice_mask = 0x01;
static int8_t   kbd_octave = 0;
static int8_t   active_note = -1;
static int8_t   voice_semi[3] = {0, 0, 0};
static int8_t   voice_cent[3] = {0, 0, 0};
static uint8_t  arp_enabled = 0;
static uint8_t  arp_step = 0;
static uint8_t  sid_backend = 0;
static uint8_t  sid_chips = 0;
static uint8_t  sid_voices = 0;
static uint16_t grab_id = 0;
static uint16_t scope_phase = 0;
static srr_udp_endpoint_t *sid_ep = NULL;

static struct termios orig_termios;
static int term_active = 0;
static volatile sig_atomic_t g_running = 1;

static void on_sig(int s) {
    (void)s;
    g_running = 0;
}

static void term_restore(void) {
    if (term_active) {
        term_active = 0;
        fputs("\x1b[?1006l\x1b[?1002l\x1b[?1000l\x1b[?25h\x1b[0m\x1b[?1049l", stdout);
        fflush(stdout);
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &orig_termios);
    }
}

static int term_init(void) {
    if (!isatty(STDIN_FILENO)) return -1;
    if (tcgetattr(STDIN_FILENO, &orig_termios) != 0) return -1;
    struct termios raw = orig_termios;
    raw.c_iflag &= (tcflag_t)~(IXON | ICRNL | BRKINT | INPCK | ISTRIP);
    raw.c_lflag &= (tcflag_t)~(ECHO | ICANON | IEXTEN);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0) return -1;
    term_active = 1;
    atexit(term_restore);
    fputs("\x1b[?1049h\x1b[?25l\x1b[?1000;1002;1006h", stdout);
    fflush(stdout);
    memset(prev_buf, 0xFF, sizeof(prev_buf));
    return 0;
}

#define TUI_VOICE(v, bid, x0) \
    { (bid)+0,  0, (x0)+6,  2, 12, 1, LUX_REG_SENSITIVE, TK_HBAR, (uint8_t)((v)*7+1), 0x00, 0 }, \
    { (bid)+1,  0, (x0)+6,  3, 12, 1, LUX_REG_SENSITIVE, TK_HBAR, (uint8_t)((v)*7+3), 0x00, 0 }, \
    { (bid)+2,  0, (x0)+1,  4,  4, 1, LUX_REG_SENSITIVE, TK_BTN,  (uint8_t)((v)*7+4), 0x10, 0 }, \
    { (bid)+3,  0, (x0)+5,  4,  4, 1, LUX_REG_SENSITIVE, TK_BTN,  (uint8_t)((v)*7+4), 0x20, 0 }, \
    { (bid)+4,  0, (x0)+9,  4,  4, 1, LUX_REG_SENSITIVE, TK_BTN,  (uint8_t)((v)*7+4), 0x40, 0 }, \
    { (bid)+5,  0, (x0)+13, 4,  4, 1, LUX_REG_SENSITIVE, TK_BTN,  (uint8_t)((v)*7+4), 0x80, 0 }, \
    { (bid)+6,  0, (x0)+1,  5,  5, 1, LUX_REG_SENSITIVE, TK_BTN,  (uint8_t)((v)*7+4), 0x01, 0 }, \
    { (bid)+7,  0, (x0)+7,  5,  5, 1, LUX_REG_SENSITIVE, TK_BTN,  (uint8_t)((v)*7+4), 0x02, 0 }, \
    { (bid)+8,  0, (x0)+13, 5,  5, 1, LUX_REG_SENSITIVE, TK_BTN,  (uint8_t)((v)*7+4), 0x04, 0 }, \
    { (bid)+9,  0, (x0)+2,  7,  3, 5, LUX_REG_SENSITIVE, TK_VBAR, (uint8_t)((v)*7+5), 0xF0, 0 }, \
    { (bid)+10, 0, (x0)+6,  7,  3, 5, LUX_REG_SENSITIVE, TK_VBAR, (uint8_t)((v)*7+5), 0x0F, 0 }, \
    { (bid)+11, 0, (x0)+10, 7,  3, 5, LUX_REG_SENSITIVE, TK_VBAR, (uint8_t)((v)*7+6), 0xF0, 0 }, \
    { (bid)+12, 0, (x0)+14, 7,  3, 5, LUX_REG_SENSITIVE, TK_VBAR, (uint8_t)((v)*7+6), 0x0F, 0 }, \
    { (bid)+13, 0, (x0)+6, 13, 12, 1, LUX_REG_SENSITIVE, TK_SEMI, (v), 0x00, 32768 }, \
    { (bid)+14, 0, (x0)+6, 14, 12, 1, LUX_REG_SENSITIVE, TK_CENT, (v), 0x00, 32768 }

static lux_region_t regions[] = {
    { TID_TOP,     0,  0,  0, 80,  1, LUX_REG_OPAQUE,    TK_PANEL,   0, 0, 0 },
    { TID_CHIP,    0, 14,  0,  7,  1, LUX_REG_SENSITIVE, TK_CHIP,    0, 0, 0 },
    { TID_ARP,     0, 22,  0,  5,  1, LUX_REG_SENSITIVE, TK_ARP,     0, 0, 0 },
    { TID_STAT,    0, 28,  0,  8,  1, 0,                 TK_STAT,    0, 0, 0 },
    { TID_KBD_V1,  0, 37,  0,  4,  1, LUX_REG_SENSITIVE, TK_KBD_V,   0, 0x01, 1 },
    { TID_KBD_V2,  0, 42,  0,  4,  1, LUX_REG_SENSITIVE, TK_KBD_V,   0, 0x02, 0 },
    { TID_KBD_V3,  0, 47,  0,  4,  1, LUX_REG_SENSITIVE, TK_KBD_V,   0, 0x04, 0 },
    { TID_KBD_ALL, 0, 52,  0,  5,  1, LUX_REG_SENSITIVE, TK_KBD_V,   0, 0x07, 0 },
    { TID_GET,     0, 59,  0,  5,  1, LUX_REG_SENSITIVE, TK_GET,     0, 0, 0 },
    { TID_PANIC,   0, 65,  0,  7,  1, LUX_REG_SENSITIVE, TK_PANIC,   0, 0, 0 },
    { TID_QUIT,    0, 73,  0,  6,  1, LUX_REG_SENSITIVE, TK_QUIT,    0, 0, 0 },

    TUI_VOICE(0, 100,  0),
    TUI_VOICE(1, 200, 20),
    TUI_VOICE(2, 300, 40),

    { TID_FLT_V1,  0, 61,  2,  3,  1, LUX_REG_SENSITIVE, TK_BTN,  0x17, 0x01, 0 },
    { TID_FLT_V2,  0, 64,  2,  3,  1, LUX_REG_SENSITIVE, TK_BTN,  0x17, 0x02, 0 },
    { TID_FLT_V3,  0, 67,  2,  3,  1, LUX_REG_SENSITIVE, TK_BTN,  0x17, 0x04, 0 },
    { TID_FLT_LP,  0, 70,  2,  3,  1, LUX_REG_SENSITIVE, TK_BTN,  0x18, 0x10, 0 },
    { TID_FLT_BP,  0, 73,  2,  3,  1, LUX_REG_SENSITIVE, TK_BTN,  0x18, 0x20, 0 },
    { TID_FLT_HP,  0, 76,  2,  3,  1, LUX_REG_SENSITIVE, TK_BTN,  0x18, 0x40, 0 },
    { TID_FLT_FC,  0, 65,  4, 13,  1, LUX_REG_SENSITIVE, TK_HBAR, 0x16, 0x00, 0 },
    { TID_FLT_RES, 0, 65,  5, 13,  1, LUX_REG_SENSITIVE, TK_HBAR, 0x17, 0xF0, 0 },
    { TID_FLT_VOL, 0, 65,  6, 13,  1, LUX_REG_SENSITIVE, TK_HBAR, 0x18, 0x0F, 0 },

    { TID_OCT_UP,  0,  1, 17,  4,  2, LUX_REG_SENSITIVE, TK_OCT_BTN, 0, 0x01, 0 },
    { TID_OCT_DN,  0,  1, 21,  4,  2, LUX_REG_SENSITIVE, TK_OCT_BTN, 0, 0xFF, 0 },
    { TID_KBD,     0,  6, 17, 70,  6, LUX_REG_SENSITIVE, TK_KBD,     0, 0x00, 0 }
};

#define REGION_COUNT (sizeof(regions) / sizeof(regions[0]))

static lux_region_t *find_region(uint16_t id) {
    for (size_t i = 0; i < REGION_COUNT; i++) {
        if (regions[i].id == id) return &regions[i];
    }
    return NULL;
}

static void put_cell(int x, int y, const char *utf8, uint8_t fg, uint8_t bg) {
    if (x < 0 || x >= TUI_W || y < 0 || y >= TUI_H) return;
    cell_t *c = &cur_buf[y][x];
    strncpy(c->ch, utf8, 7);
    c->ch[7] = '\0';
    c->fg = fg;
    c->bg = bg;
}

static void put_str(int x, int y, const char *s, uint8_t fg, uint8_t bg) {
    char ch[2] = {0, 0};
    for (int i = 0; s[i] && x + i < TUI_W; i++) {
        ch[0] = s[i];
        put_cell(x + i, y, ch, fg, bg);
    }
}

static void fill_box(int x, int y, int w, int h, uint8_t fg, uint8_t bg) {
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            put_cell(x + i, y + j, " ", fg, bg);
        }
    }
}

static void draw_hbar(int x, int y, int w, uint16_t val, uint8_t fg, uint8_t bg) {
    static const char *HBLOCKS[8] = { " ", "▏", "▎", "▍", "▌", "▋", "▊", "▉" };
    int eighths = (int)(((int32_t)val * (w * 8)) / 65535);
    for (int i = 0; i < w; i++) {
        int rem = eighths - i * 8;
        if (rem >= 8) put_cell(x + i, y, "█", fg, bg);
        else if (rem > 0) put_cell(x + i, y, HBLOCKS[rem], fg, bg);
        else put_cell(x + i, y, " ", fg, bg);
    }
}

static void draw_bipolar(int x, int y, int w, uint16_t val, uint8_t fg, uint8_t bg) {
    int mid = w / 2;
    int pos = (int)(((int32_t)val * w) / 65535);
    for (int i = 0; i < w; i++) {
        if (i == mid) {
            put_cell(x + i, y, "│", 10, bg);
        } else if ((pos > mid && i > mid && i <= pos) || (pos < mid && i < mid && i >= pos)) {
            put_cell(x + i, y, "▪", fg, bg);
        } else {
            put_cell(x + i, y, "·", 5, bg);
        }
    }
}

static void draw_vbar(int x, int y, int w, int h, uint16_t val, uint8_t fg, uint8_t bg) {
    static const char *VBLOCKS[8] = { " ", "▁", "▂", "▃", "▄", "▅", "▆", "▇" };
    int eighths = (int)(((int32_t)val * (h * 8)) / 65535);
    for (int row = 0; row < h; row++) {
        int from_bot = (h - 1 - row) * 8;
        int rem = eighths - from_bot;
        const char *g = (rem >= 8) ? "█" : (rem > 0) ? VBLOCKS[rem] : " ";
        for (int col = 0; col < w; col++) {
            put_cell(x + col, y + row, g, fg, bg);
        }
    }
}

static void encode_braille(uint8_t mask, char out[4]) {
    uint32_t cp = 0x2800u + mask;
    out[0] = (char)(0xE0u | ((cp >> 12) & 0x0Fu));
    out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[2] = (char)(0x80u | (cp & 0x3Fu));
    out[3] = '\0';
}

static void sync_from_regs(void) {
    for (size_t i = 0; i < REGION_COUNT; i++) {
        lux_region_t *r = &regions[i];
        uint8_t reg = r->tag_a;
        if (r->kind == TK_BTN && reg < 25) {
            r->value = (sid_regs[reg] & r->tag_b) ? 1u : 0u;
        } else if (r->kind == TK_HBAR && reg < 25) {
            if (r->tag_b == 0xF0) r->value = (uint16_t)(((sid_regs[reg] >> 4) & 0x0F) * 4369u);
            else if (r->tag_b == 0x0F) r->value = (uint16_t)((sid_regs[reg] & 0x0F) * 4369u);
            else r->value = (uint16_t)(sid_regs[reg] * 257u);
        } else if (r->kind == TK_VBAR && reg < 25) {
            uint8_t nib = (r->tag_b == 0xF0) ? ((sid_regs[reg] >> 4) & 0x0F) : (sid_regs[reg] & 0x0F);
            r->value = (uint16_t)(nib * 4369u);
        } else if (r->kind == TK_KBD_V) {
            r->value = (r->tag_b == 0x07) ? (kbd_voice_mask == 0x07) : ((kbd_voice_mask & r->tag_b) != 0);
        }
    }
}

static void render_tui_frame(void) {
    char buf[32];
    fill_box(0, 0, TUI_W, TUI_H, 10, 0);

    /* Top bar */
    fill_box(0, 0, TUI_W, 1, 10, 8);
    put_str(1, 0, "LUX SID 80x24", 12, 8);

    snprintf(buf, sizeof(buf), "CHIP %u", (unsigned)(active_chip + 1));
    put_str(14, 0, buf, 10, 5);

    put_str(22, 0, " ARP ", arp_enabled ? 0 : 9, arp_enabled ? 11 : 0);

    if (sid_backend == 1) {
        snprintf(buf, sizeof(buf), "EMU %ux%u", (unsigned)sid_chips, (unsigned)sid_voices);
        put_str(28, 0, buf, 0, 12);
    } else if (sid_backend == 2) {
        snprintf(buf, sizeof(buf), " P1 %ux%u", (unsigned)sid_chips, (unsigned)sid_voices);
        put_str(28, 0, buf, 0, 11);
    } else {
        put_str(28, 0, " NO SID ", 10, 7);
    }

    put_str(37, 0, " V1 ", (kbd_voice_mask & 1) ? 0 : 9, (kbd_voice_mask & 1) ? 12 : 0);
    put_str(42, 0, " V2 ", (kbd_voice_mask & 2) ? 0 : 9, (kbd_voice_mask & 2) ? 12 : 0);
    put_str(47, 0, " V3 ", (kbd_voice_mask & 4) ? 0 : 9, (kbd_voice_mask & 4) ? 12 : 0);
    put_str(52, 0, " ALL ", (kbd_voice_mask == 7) ? 0 : 9, (kbd_voice_mask == 7) ? 12 : 0);
    put_str(59, 0, " GET ", 10, 13);
    put_str(65, 0, " PANIC ", 10, 7);
    put_str(73, 0, " QUIT ", 10, 5);

    /* Three 20-col voice strips */
    for (int v = 0; v < 3; v++) {
        int x0 = v * 20;
        fill_box(x0, 1, 19, 15, 10, 8);
        snprintf(buf, sizeof(buf), "V%d $D4%02X", v + 1, v * 7);
        put_str(x0 + 1, 1, buf, 4, 8);

        put_str(x0 + 1, 2, "FREQ", 9, 8);
        put_str(x0 + 1, 3, "PW  ", 9, 8);

        int bid = (v + 1) * 100;
        draw_hbar(x0 + 6, 2, 12, find_region((uint16_t)(bid + 0))->value, 12, 0);
        draw_hbar(x0 + 6, 3, 12, find_region((uint16_t)(bid + 1))->value, 12, 0);

        uint8_t cr = sid_regs[v * 7 + 4];
        put_str(x0 + 1,  4, " T ", (cr & 0x10) ? 0 : 9, (cr & 0x10) ? 2 : 0);
        put_str(x0 + 5,  4, " S ", (cr & 0x20) ? 0 : 9, (cr & 0x20) ? 2 : 0);
        put_str(x0 + 9,  4, " P ", (cr & 0x40) ? 0 : 9, (cr & 0x40) ? 2 : 0);
        put_str(x0 + 13, 4, " N ", (cr & 0x80) ? 0 : 9, (cr & 0x80) ? 2 : 0);

        put_str(x0 + 1,  5, " GT  ", (cr & 0x01) ? 0 : 9, (cr & 0x01) ? 2 : 0);
        put_str(x0 + 7,  5, " SY  ", (cr & 0x02) ? 0 : 9, (cr & 0x02) ? 2 : 0);
        put_str(x0 + 13, 5, " RG  ", (cr & 0x04) ? 0 : 9, (cr & 0x04) ? 2 : 0);

        put_str(x0 + 3, 6, "A   D   S   R", 9, 8);
        draw_vbar(x0 + 2,  7, 3, 5, find_region((uint16_t)(bid + 9))->value,  6, 0);
        draw_vbar(x0 + 6,  7, 3, 5, find_region((uint16_t)(bid + 10))->value, 6, 0);
        draw_vbar(x0 + 10, 7, 3, 5, find_region((uint16_t)(bid + 11))->value, 6, 0);
        draw_vbar(x0 + 14, 7, 3, 5, find_region((uint16_t)(bid + 12))->value, 6, 0);

        put_str(x0 + 1, 13, "SEMI", 9, 8);
        put_str(x0 + 1, 14, "CENT", 9, 8);
        draw_bipolar(x0 + 6, 13, 12, find_region((uint16_t)(bid + 13))->value, 12, 0);
        draw_bipolar(x0 + 6, 14, 12, find_region((uint16_t)(bid + 14))->value, 11, 0);
    }

    /* Right col: Filter + Braille Scope + Compact Hex */
    fill_box(60, 1, 20, 15, 10, 8);
    put_str(61, 1, "FILTER & SCOPE", 4, 8);
    put_str(61, 2, "V1", (sid_regs[0x17] & 0x01) ? 0 : 9, (sid_regs[0x17] & 0x01) ? 2 : 0);
    put_str(64, 2, "V2", (sid_regs[0x17] & 0x02) ? 0 : 9, (sid_regs[0x17] & 0x02) ? 2 : 0);
    put_str(67, 2, "V3", (sid_regs[0x17] & 0x04) ? 0 : 9, (sid_regs[0x17] & 0x04) ? 2 : 0);
    put_str(70, 2, "LP", (sid_regs[0x18] & 0x10) ? 0 : 9, (sid_regs[0x18] & 0x10) ? 2 : 0);
    put_str(73, 2, "BP", (sid_regs[0x18] & 0x20) ? 0 : 9, (sid_regs[0x18] & 0x20) ? 2 : 0);
    put_str(76, 2, "HP", (sid_regs[0x18] & 0x40) ? 0 : 9, (sid_regs[0x18] & 0x40) ? 2 : 0);

    put_str(61, 4, "FC ", 9, 8);
    put_str(61, 5, "RES", 9, 8);
    put_str(61, 6, "VOL", 9, 8);
    draw_hbar(65, 4, 13, find_region(TID_FLT_FC)->value,  12, 0);
    draw_hbar(65, 5, 13, find_region(TID_FLT_RES)->value, 12, 0);
    draw_hbar(65, 6, 13, find_region(TID_FLT_VOL)->value, 12, 0);

    /* Braille scope: 18x3 cells = 36x12 dots */
    fill_box(61, 8, 18, 3, 11, 0);
    uint8_t dots[12][36];
    memset(dots, 0, sizeof(dots));
    uint8_t wave = sid_regs[4] & 0xF0u;
    uint8_t pw   = sid_regs[3] & 0x0Fu;
    for (int dx = 0; dx < 36; dx++) {
        uint8_t ph = (uint8_t)((dx * 10 + scope_phase) & 0xFF);
        uint8_t out = 0xFFu;
        int any = 0;
        if (wave & 0x10u) { out &= (uint8_t)(ph < 128 ? ph * 2 : (255 - ph) * 2); any = 1; }
        if (wave & 0x20u) { out &= ph; any = 1; }
        if (wave & 0x40u) { out &= (ph >= (uint8_t)(pw * 16 + 16)) ? 0xFFu : 0x00u; any = 1; }
        if (wave & 0x80u) { out &= (uint8_t)((ph * 73u) ^ (ph >> 2)); any = 1; }
        int dy = any ? (11 - (out * 11) / 255) : 5;
        dots[dy][dx] = 1;
    }
    static const uint8_t BITMAP[4][2] = { {0x01,0x08}, {0x02,0x10}, {0x04,0x20}, {0x40,0x80} };
    for (int cy = 0; cy < 3; cy++) {
        for (int cx = 0; cx < 18; cx++) {
            uint8_t mask = 0;
            for (int r = 0; r < 4; r++) {
                for (int c = 0; c < 2; c++) {
                    if (dots[cy * 4 + r][cx * 2 + c]) mask |= BITMAP[r][c];
                }
            }
            char br[4];
            encode_braille(mask, br);
            put_cell(61 + cx, 8 + cy, br, 11, 0);
        }
    }

    /* Compact $D400-$D418 hex readout */
    for (int row = 0; row < 4; row++) {
        for (int col = 0; col < 7; col++) {
            int reg = row * 7 + col;
            if (reg >= 25) break;
            int changed = (sid_regs[reg] != prev_regs[reg]);
            snprintf(buf, sizeof(buf), "%02X", sid_regs[reg]);
            put_str(61 + col * 2 + (col > 0 ? col / 2 : 0), 12 + row, buf,
                    changed ? 0 : 10, changed ? 2 : 0);
        }
    }
    memcpy(prev_regs, sid_regs, 25);

    /* Bottom keyboard + octave */
    fill_box(1, 17, 4, 2, 10, 5);
    put_str(2, 17, "+", 10, 5);
    snprintf(buf, sizeof(buf), "O%d", (int)(3 + kbd_octave));
    put_str(2, 19, buf, 4, 0);
    fill_box(1, 21, 4, 2, 10, 5);
    put_str(2, 21, "-", 10, 5);

    static const uint8_t W_SEMI[14] = {0,2,4,5,7,9,11,12,14,16,17,19,21,23};
    static const int8_t  B_SEMI[14] = {1,3,-1,6,8,10,-1,13,15,-1,18,20,22,-1};
    for (int i = 0; i < 14; i++) {
        uint8_t act = (active_note == (int8_t)W_SEMI[i]);
        fill_box(6 + i * 5, 17, 4, 6, 0, act ? 11 : 10);
        for (int r = 17; r < 23; r++) put_cell(6 + i * 5 + 4, r, "│", 5, 0);
    }
    for (int i = 0; i < 14; i++) {
        if (B_SEMI[i] < 0) continue;
        uint8_t act = (active_note == B_SEMI[i]);
        fill_box(6 + i * 5 + 3, 17, 3, 3, 10, act ? 2 : 0);
    }

    put_str(1, 23, "Z-M/Q-U:Play | Mouse:Drag/Click | C:Chip | A:Arp | G:Get | Space:Panic | Esc:Quit", 9, 0);
}

static void flush_tui_ansi(void) {
    uint8_t last_fg = 255, last_bg = 255;
    int cur_x = -1, cur_y = -1;
    for (int y = 0; y < TUI_H; y++) {
        for (int x = 0; x < TUI_W; x++) {
            const cell_t *c = &cur_buf[y][x];
            const cell_t *p = &prev_buf[y][x];
            if (c->fg == p->fg && c->bg == p->bg && strcmp(c->ch, p->ch) == 0) continue;
            if (y != cur_y || x != cur_x) {
                printf("\x1b[%d;%dH", y + 1, x + 1);
            }
            if (c->fg != last_fg) {
                printf("\x1b[38;2;%u;%u;%um", PAL[c->fg].r, PAL[c->fg].g, PAL[c->fg].b);
                last_fg = c->fg;
            }
            if (c->bg != last_bg) {
                printf("\x1b[48;2;%u;%u;%um", PAL[c->bg].r, PAL[c->bg].g, PAL[c->bg].b);
                last_bg = c->bg;
            }
            fputs(c->ch, stdout);
            prev_buf[y][x] = *c;
            cur_y = y;
            cur_x = x + 1;
        }
    }
    fflush(stdout);
}

static uint16_t note_freq_for_voice(int8_t semi, int v) {
    return sid_client_note_freq(semi, kbd_octave, voice_semi[v], voice_cent[v],
                                arp_enabled, arp_step);
}

static void trigger_note(int8_t semi) {
    if (semi < 0 || semi >= 24) {
        active_note = -1;
        for (int v = 0; v < 3; v++) {
            if (kbd_voice_mask & (1u << v)) sid_regs[v * 7 + 4] &= (uint8_t)~0x01u;
        }
        sync_from_regs();
        return;
    }
    active_note = semi;
    for (int v = 0; v < 3; v++) {
        if (kbd_voice_mask & (1u << v)) {
            uint16_t f = note_freq_for_voice(semi, v);
            sid_regs[v * 7 + 0] = (uint8_t)(f & 0xFFu);
            sid_regs[v * 7 + 1] = (uint8_t)(f >> 8);
            sid_regs[v * 7 + 4] |= 0x01u;
        }
    }
    sync_from_regs();
}

static void pulse_sid_if_changed(void) {
    if (sid_client_pulse_diff(sid_ep, active_chip, sid_regs, last_pulsed_regs)) {
        remote_active[active_chip] = 1;
    }
}

static int sync_from_remote(void) {
    if (!sid_ep) return 0;
    uint8_t prev_b = sid_backend, prev_c = sid_chips, prev_v = sid_voices;
    int changed = 0;
    size_t rlen = 0;
    int rc = sid_client_query_backend(sid_ep, &sid_backend, &sid_chips, &sid_voices);
    if (sid_backend != prev_b || sid_chips != prev_c || sid_voices != prev_v) {
        changed = 1;
    }
    if (rc != 0) return changed;

    uint8_t rx[SRR_SID_NUM_REGS];
    if (srr_udp_request(sid_ep, SRR_SVC_SID_CHIP(active_chip), SRR_SID_OP_READ_REGS,
                        NULL, 0, rx, sizeof(rx), &rlen, 20) == 0 && rlen >= SRR_SID_NUM_REGS) {
        int any = 0;
        for (size_t i = 0; i < SRR_SID_NUM_REGS; i++) if (rx[i]) { any = 1; break; }
        if ((any || remote_active[active_chip]) && memcmp(rx, sid_regs, SRR_SID_NUM_REGS) != 0) {
            memcpy(sid_regs, rx, SRR_SID_NUM_REGS);
            memcpy(last_pulsed_regs, rx, SRR_SID_NUM_REGS);
            sync_from_regs();
            changed = 1;
        }
        remote_active[active_chip] = (uint8_t)any;
    }
    return changed;
}

static int on_tui_input(lux_region_t *hit, const lux_input_t *in, void *user) {
    (void)user;
    if (hit->kind == TK_QUIT && in->type == LUX_IN_POINTER_DOWN) { g_running = 0; return LUX_EVT_CONSUMED; }
    if (hit->kind == TK_CHIP && in->type == LUX_IN_POINTER_DOWN) {
        if (active_note >= 0) trigger_note(-1);
        active_chip = (uint8_t)((active_chip + 1u) % SRR_SID_MAX_CHIPS);
        memset(last_pulsed_regs, 0, SRR_SID_NUM_REGS);
        sync_from_remote();
        return LUX_EVT_CONSUMED;
    }
    if (hit->kind == TK_ARP && in->type == LUX_IN_POINTER_DOWN) { arp_enabled = !arp_enabled; arp_step = 0; return LUX_EVT_CONSUMED; }
    if (hit->kind == TK_GET && in->type == LUX_IN_POINTER_DOWN) { sync_from_remote(); return LUX_EVT_CONSUMED; }
    if (hit->kind == TK_PANIC && in->type == LUX_IN_POINTER_DOWN) {
        sid_regs[0x04] &= (uint8_t)~0x01u;
        sid_regs[0x0B] &= (uint8_t)~0x01u;
        sid_regs[0x12] &= (uint8_t)~0x01u;
        active_note = -1;
        sync_from_regs();
        return LUX_EVT_CONSUMED;
    }
    if (hit->kind == TK_KBD_V && in->type == LUX_IN_POINTER_DOWN) {
        if (active_note >= 0) trigger_note(-1);
        kbd_voice_mask = (hit->tag_b == 0x07) ? ((kbd_voice_mask == 7) ? 1u : 7u) : (kbd_voice_mask ^ hit->tag_b);
        sync_from_regs();
        return LUX_EVT_CONSUMED;
    }
    if (hit->kind == TK_OCT_BTN && in->type == LUX_IN_POINTER_DOWN) {
        if (active_note >= 0) trigger_note(-1);
        int no = (int)kbd_octave + (hit->tag_b == 1 ? 1 : -1);
        if (no < -2) no = -2;
        if (no > 2) no = 2;
        kbd_octave = (int8_t)no;
        return LUX_EVT_CONSUMED;
    }
    if (hit->kind == TK_BTN && in->type == LUX_IN_POINTER_DOWN) {
        sid_regs[hit->tag_a] ^= hit->tag_b;
        sync_from_regs();
        return LUX_EVT_CONSUMED;
    }
    if (hit->kind == TK_HBAR && hit->w > 0) {
        int rel = in->x - hit->x;
        if (rel < 0) rel = 0;
        if (rel >= hit->w) rel = hit->w - 1;
        uint16_t val = (uint16_t)((rel * 65535) / (hit->w > 1 ? hit->w - 1 : 1));
        hit->value = val;
        if (hit->tag_b == 0xF0) sid_regs[hit->tag_a] = (uint8_t)((sid_regs[hit->tag_a] & 0x0Fu) | ((val >> 12) << 4));
        else if (hit->tag_b == 0x0F) sid_regs[hit->tag_a] = (uint8_t)((sid_regs[hit->tag_a] & 0xF0u) | (val >> 12));
        else sid_regs[hit->tag_a] = (uint8_t)(val >> 8);
        return LUX_EVT_CONSUMED;
    }
    if (hit->kind == TK_VBAR && hit->h > 0) {
        int rel = (hit->y + hit->h - 1) - in->y;
        if (rel < 0) rel = 0;
        if (rel >= hit->h) rel = hit->h - 1;
        uint16_t val = (uint16_t)((rel * 65535) / (hit->h > 1 ? hit->h - 1 : 1));
        hit->value = val;
        uint8_t nib = (uint8_t)(val >> 12);
        if (hit->tag_b == 0xF0) sid_regs[hit->tag_a] = (uint8_t)((sid_regs[hit->tag_a] & 0x0Fu) | (nib << 4));
        else sid_regs[hit->tag_a] = (uint8_t)((sid_regs[hit->tag_a] & 0xF0u) | nib);
        return LUX_EVT_CONSUMED;
    }
    if ((hit->kind == TK_SEMI || hit->kind == TK_CENT) && hit->w > 0) {
        int rel = in->x - hit->x;
        if (rel < 0) rel = 0;
        if (rel >= hit->w) rel = hit->w - 1;
        uint16_t val = (uint16_t)((rel * 65535) / (hit->w > 1 ? hit->w - 1 : 1));
        if (abs((int)val - 32768) < 2500) val = 32768;
        hit->value = val;
        int v = hit->tag_a;
        if (hit->kind == TK_SEMI) voice_semi[v] = (int8_t)(((int32_t)val - 32768) * 12 / 32768);
        else voice_cent[v] = (int8_t)(((int32_t)val - 32768) * 100 / 32768);
        if (active_note >= 0 && (kbd_voice_mask & (1u << v))) {
            uint16_t f = note_freq_for_voice(active_note, v);
            sid_regs[v * 7 + 0] = (uint8_t)(f & 0xFFu);
            sid_regs[v * 7 + 1] = (uint8_t)(f >> 8);
        }
        return LUX_EVT_CONSUMED;
    }
    if (hit->kind == TK_KBD) {
        static const uint8_t W_SEMI[14] = {0,2,4,5,7,9,11,12,14,16,17,19,21,23};
        static const int8_t  B_SEMI[14] = {1,3,-1,6,8,10,-1,13,15,-1,18,20,22,-1};
        int col = in->x - hit->x;
        int row = in->y - hit->y;
        int idx = col / 5;
        if (idx < 0) idx = 0;
        if (idx > 13) idx = 13;
        int8_t semi = (int8_t)W_SEMI[idx];
        if (row < 3 && (col % 5) >= 3 && B_SEMI[idx] >= 0) semi = B_SEMI[idx];
        if (semi != active_note) trigger_note(semi);
        return LUX_EVT_CONSUMED;
    }
    return LUX_EVT_PASS;
}

static void nudge_tui_slider(lux_region_t *h, int dir) {
    if (!h || dir == 0) return;
    if (h->kind == TK_HBAR || h->kind == TK_VBAR) {
        if (h->tag_b == 0xF0 || h->tag_b == 0x0F) {
            int nib = (h->tag_b == 0xF0) ? ((sid_regs[h->tag_a] >> 4) & 0x0F)
                                         : (sid_regs[h->tag_a] & 0x0F);
            nib += dir;
            if (nib < 0) nib = 0;
            if (nib > 15) nib = 15;
            if (h->tag_b == 0xF0) {
                sid_regs[h->tag_a] = (uint8_t)((sid_regs[h->tag_a] & 0x0Fu) | (nib << 4));
            } else {
                sid_regs[h->tag_a] = (uint8_t)((sid_regs[h->tag_a] & 0xF0u) | nib);
            }
            h->value = (uint16_t)(nib * 4369u);
        } else {
            int val = (int)sid_regs[h->tag_a] + dir * 4;
            if (val < 0) val = 0;
            if (val > 255) val = 255;
            sid_regs[h->tag_a] = (uint8_t)val;
            h->value = (uint16_t)(val * 257u);
        }
    } else if (h->kind == TK_SEMI || h->kind == TK_CENT) {
        int v = h->tag_a;
        if (h->kind == TK_SEMI) {
            int s = (int)voice_semi[v] + dir;
            if (s < -12) s = -12;
            if (s > 12) s = 12;
            voice_semi[v] = (int8_t)s;
            h->value = (uint16_t)(32768 + (s * 32767) / 12);
        } else {
            int c = (int)voice_cent[v] + dir * 5;
            if (c < -100) c = -100;
            if (c > 100) c = 100;
            voice_cent[v] = (int8_t)c;
            h->value = (uint16_t)(32768 + (c * 32767) / 100);
        }
        if (active_note >= 0 && (kbd_voice_mask & (1u << v))) {
            uint16_t f = note_freq_for_voice(active_note, v);
            sid_regs[v * 7 + 0] = (uint8_t)(f & 0xFFu);
            sid_regs[v * 7 + 1] = (uint8_t)(f >> 8);
        }
    }
}

static int8_t key_to_semi(int ch) {
    switch (ch) {
        case 'z': case 'Z': return 0;  case 's': case 'S': return 1;  case 'x': case 'X': return 2;
        case 'd': case 'D': return 3;  case 'c': case 'C': return 4;  case 'v': case 'V': return 5;
        case 'g': case 'G': return 6;  case 'b': case 'B': return 7;  case 'h': case 'H': return 8;
        case 'n': case 'N': return 9;  case 'j': case 'J': return 10; case 'm': case 'M': return 11;
        case 'q': case 'Q': return 12; case '2': return 13; case 'w': case 'W': return 14;
        case '3': return 15; case 'e': case 'E': return 16; case 'r': case 'R': return 17;
        case '5': return 18; case 't': case 'T': return 19; case '6': return 20;
        case 'y': case 'Y': return 21; case '7': return 22; case 'u': case 'U': return 23;
        default: return -1;
    }
}

static void init_default_regs(void) {
    static const uint8_t DEF[25] = {
        0x2B, 0x11, 0x00, 0x08, 0x40, 0x19, 0xA6,
        0x36, 0x11, 0x00, 0x06, 0x20, 0x28, 0x95,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x88, 0x73, 0x1F
    };
    memcpy(sid_regs, DEF, 25);
    sync_from_regs();
}

int main(int argc, char **argv) {
    uint16_t sid_port = SRR_UDP_DEFAULT_PORT;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--check") == 0) {
            init_default_regs();
            memcpy(prev_regs, sid_regs, 25);
            lux_input_t click = { LUX_DIR_INPUT, LUX_IN_POINTER_DOWN, 0, 23, 0, 1, 0 }; /* TID_ARP */
            lux_route_input(regions, REGION_COUNT, &click, on_tui_input, NULL);
            render_tui_frame();
            printf("lux sid_tui self-check OK (80x24, %zu regions, arp=%u)\n", REGION_COUNT, (unsigned)arp_enabled);
            return arp_enabled ? 0 : 1;
        } else if (strcmp(argv[i], "--sid-port") == 0 && i + 1 < argc) {
            sid_port = (uint16_t)atoi(argv[++i]);
        }
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    init_default_regs();
    srr_udp_config_t scfg;
    srr_udp_default_config(&scfg);
    sid_ep = srr_udp_client_create("127.0.0.1", sid_port, &scfg);
    sync_from_remote();
    memcpy(prev_regs, sid_regs, 25);

    if (term_init() != 0) {
        fprintf(stderr, "sid_tui: requires an interactive TTY\n");
        if (sid_ep) srr_udp_close(sid_ep);
        return 1;
    }

    int sync_ticks = 0;
    int key_hold_ticks = 0;
    int frame_dirty = 1;
    char inbuf[128];

    while (g_running) {
        if (frame_dirty) {
            render_tui_frame();
            flush_tui_ansi();
            frame_dirty = 0;
        }

        struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN, .revents = 0 };
        int rc = poll(&pfd, 1, 33);
        if (rc > 0 && (pfd.revents & POLLIN)) {
            frame_dirty = 1;
            ssize_t n = read(STDIN_FILENO, inbuf, sizeof(inbuf));
            for (ssize_t i = 0; i < n; ) {
                if (inbuf[i] == '\x1b') {
                    if (i + 2 < n && inbuf[i + 1] == '[' && inbuf[i + 2] == '<') {
                        int btn = 0, mx = 0, my = 0;
                        char kind = 0;
                        int consumed = 0;
                        if (sscanf(inbuf + i + 3, "%d;%d;%d%c%n", &btn, &mx, &my, &kind, &consumed) == 4 &&
                            (kind == 'M' || kind == 'm')) {
                            if (kind == 'M' && (btn & 64)) {
                                int dir = ((btn & 3) == 0) ? 1 : ((btn & 3) == 1) ? -1 : 0;
                                if (dir != 0) {
                                    nudge_tui_slider(lux_hit_test(regions, REGION_COUNT,
                                                                  (int16_t)(mx - 1), (int16_t)(my - 1)),
                                                     dir);
                                }
                            } else {
                                uint8_t ev_type = (kind == 'm') ? LUX_IN_POINTER_UP
                                                : (btn & 32) ? LUX_IN_POINTER_MOVE : LUX_IN_POINTER_DOWN;
                                lux_input_t ev = { LUX_DIR_INPUT, ev_type, 0, (int16_t)(mx - 1), (int16_t)(my - 1), 1, 0 };
                                if (ev_type == LUX_IN_POINTER_UP) {
                                    grab_id = 0;
                                    if (active_note >= 0) trigger_note(-1);
                                } else if (ev_type == LUX_IN_POINTER_MOVE && grab_id != 0) {
                                    lux_region_t *g = find_region(grab_id);
                                    if (g) on_tui_input(g, &ev, NULL);
                                } else {
                                    lux_region_t *h = lux_hit_test(regions, REGION_COUNT, ev.x, ev.y);
                                    if (ev_type == LUX_IN_POINTER_DOWN && h &&
                                        (h->kind == TK_HBAR || h->kind == TK_VBAR || h->kind == TK_SEMI || h->kind == TK_CENT)) {
                                        grab_id = h->id;
                                    }
                                    lux_route_input(regions, REGION_COUNT, &ev, on_tui_input, NULL);
                                }
                            }
                            pulse_sid_if_changed();
                            i += 3 + consumed;
                            continue;
                        }
                    }
                    if (i + 1 < n && inbuf[i + 1] == '[') {
                        /* Skip CSI sequence (arrows, Home/End, F-keys, etc.) */
                        i += 2;
                        while (i < n && ((unsigned char)inbuf[i] < 0x40 || (unsigned char)inbuf[i] > 0x7E)) {
                            i++;
                        }
                        if (i < n) i++;
                        continue;
                    }
                    if (i + 2 < n && inbuf[i + 1] == 'O') {
                        /* Skip SS3 sequence (application-mode arrows, F1-F4) */
                        i += 3;
                        continue;
                    }
                    if (i + 1 < n) {
                        /* Skip Alt+key sequence */
                        i += 2;
                        continue;
                    }
                    g_running = 0; /* Bare Esc quits */
                    break;
                } else {
                    int ch = (unsigned char)inbuf[i++];
                    if (ch == ' ') {
                        lux_input_t p = { LUX_DIR_INPUT, LUX_IN_POINTER_DOWN, 0, 66, 0, 1, 0 };
                        lux_route_input(regions, REGION_COUNT, &p, on_tui_input, NULL);
                        pulse_sid_if_changed();
                    } else if (ch == 3) {
                        g_running = 0;
                    } else {
                        int8_t semi = key_to_semi(ch);
                        if (semi >= 0) {
                            trigger_note(semi);
                            pulse_sid_if_changed();
                            key_hold_ticks = 10;
                        }
                    }
                }
            }
        } else {
            if (key_hold_ticks > 0 && --key_hold_ticks == 0 && active_note >= 0) {
                trigger_note(-1);
                pulse_sid_if_changed();
                frame_dirty = 1;
            }
            if (active_note >= 0) {
                scope_phase = (uint16_t)((scope_phase + 19u) & 0xFFu);
                frame_dirty = 1;
                if (arp_enabled) {
                    arp_step = (uint8_t)((arp_step + 1u) % 3u);
                    for (int v = 0; v < 3; v++) {
                        if (kbd_voice_mask & (1u << v)) {
                            uint16_t f = note_freq_for_voice(active_note, v);
                            sid_regs[v * 7 + 0] = (uint8_t)(f & 0xFFu);
                            sid_regs[v * 7 + 1] = (uint8_t)(f >> 8);
                        }
                    }
                    pulse_sid_if_changed();
                }
            } else if (++sync_ticks >= 15) {
                sync_ticks = 0;
                if (sync_from_remote()) {
                    frame_dirty = 1;
                }
            }
        }
    }

    term_restore();
    if (sid_ep) srr_udp_close(sid_ep);
    return 0;
}
