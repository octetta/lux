#define _POSIX_C_SOURCE 200809L
#include "lux/lux.h"
#include "lux/lux_srr.h"
#include "../common/sid_client.h"
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {
    KIND_PANEL    = 0,
    KIND_BUTTON   = 1,
    KIND_HBAR     = 2,
    KIND_VBAR     = 3,
    KIND_ADSR     = 4,
    KIND_HEXGRID  = 5,
    KIND_SCOPE    = 6,
    KIND_KBD      = 7,
    KIND_PRESET   = 8,
    KIND_PANIC    = 9,
    KIND_KBD_VOICE = 10,
    KIND_GET_REGS = 11,
    KIND_OCT_BTN  = 12,
    KIND_OCT_LBL  = 13,
    KIND_SEMI     = 14,
    KIND_CENT     = 15,
    KIND_CHIP_SEL = 16,
    KIND_ARP      = 17,
    KIND_SID_STAT = 18
};

enum {
    ID_ROOT         = 0x0001,
    ID_TOPBAR       = 0x0002,
    ID_PRESET_PREV  = 0x0003,
    ID_PRESET_NEXT  = 0x0004,
    ID_PANIC        = 0x0005,
    ID_KBD_V1       = 0x0006,
    ID_KBD_V2       = 0x0007,
    ID_KBD_V3       = 0x0008,
    ID_KBD_ALL      = 0x0009,
    ID_GET_REGS     = 0x000A,
    ID_CHIP_SEL     = 0x000B,
    ID_ARP          = 0x000C,
    ID_SID_STATUS   = 0x000D,
    ID_KBD_OCT_UP   = 0x0051,
    ID_KBD_OCT_LBL  = 0x0052,
    ID_KBD_OCT_DN   = 0x0053,

    /* Voice 1..3 base IDs: 0x0010, 0x0020, 0x0030 */
    ID_V1_PANEL     = 0x0010,
    ID_V2_PANEL     = 0x0020,
    ID_V3_PANEL     = 0x0030,

    /* Right column: Filter + Register Matrix + Scope */
    ID_FLT_PANEL    = 0x0040,
    ID_FLT_V1       = 0x0041,
    ID_FLT_V2       = 0x0042,
    ID_FLT_V3       = 0x0043,
    ID_FLT_LP       = 0x0044,
    ID_FLT_BP       = 0x0045,
    ID_FLT_HP       = 0x0046,
    ID_FLT_FC       = 0x0047,
    ID_FLT_RES      = 0x0048,
    ID_FLT_VOL      = 0x0049,
    ID_HEXGRID      = 0x004A,
    ID_SCOPE        = 0x004B,

    /* Bottom 2-octave keyboard */
    ID_KBD          = 0x0050
};

typedef struct {
    const char *name;
    uint8_t     regs[25];
} sid_preset_t;

static const sid_preset_t PRESETS[] = {
    {
        "PWM LEAD",
        {
            0x2B, 0x11, 0x00, 0x08, 0x40, 0x19, 0xA6, /* V1: Pulse, A=1 D=9 S=A R=6 */
            0x36, 0x11, 0x00, 0x06, 0x20, 0x28, 0x95, /* V2: Saw detuned */
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* V3: Off */
            0x00, 0x88, 0x73, 0x1F                    /* Filter: FC=0x440, Res=7, V1+V2, LP, Vol=15 */
        }
    },
    {
        "303 ACID BASS",
        {
            0x56, 0x08, 0x00, 0x04, 0x20, 0x07, 0x43, /* V1: Saw, punchy decay */
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x42, 0xD1, 0x1F                    /* Filter: Low FC, High Res=13, V1, LP */
        }
    },
    {
        "SYNC SCREAM",
        {
            0x2B, 0x11, 0x00, 0x08, 0x22, 0x0A, 0xC6, /* V1: Saw + Sync */
            0x70, 0x1D, 0x00, 0x08, 0x10, 0x00, 0xF0, /* V2: Tri master */
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0xB8, 0x81, 0x1F
        }
    },
    {
        "SID 808 KICK",
        {
            0xE0, 0x02, 0x00, 0x08, 0x10, 0x05, 0x02, /* V1: Low Triangle, rapid decay */
            0x00, 0x20, 0x00, 0x00, 0x80, 0x01, 0x01, /* V2: Short noise click */
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x35, 0x41, 0x1F
        }
    }
};

static uint8_t  sid_regs[25];
static uint8_t  chip_regs[SRR_SID_MAX_CHIPS][25];
static uint8_t  prev_regs[25];
static uint8_t  last_pulsed_regs[25];
static uint8_t  remote_active[SRR_SID_MAX_CHIPS];
static uint8_t  active_chip = 0;
static srr_udp_endpoint_t *sid_ep = NULL;
static uint8_t  preset_idx = 0;
static int8_t   active_note = -1;
static int8_t   kbd_octave = 0; /* -2..+2 octave shift (base O3) */
static int8_t   voice_semi[3] = { 0, 0, 0 }; /* -12..+12 semitones per voice */
static int8_t   voice_cent[3] = { 0, 0, 0 }; /* -100..+100 cents per voice */
static uint8_t  kbd_voice_mask = 0x01; /* Bitmask: bit 0=V1, 1=V2, 2=V3 */
static uint8_t  kbd_pointer_down = 0;
static uint8_t  arp_enabled = 0;
static uint8_t  arp_step = 0;
static uint16_t grab_region_id = 0;
static uint8_t  sid_backend = 0; /* 0=none, 1=emu, 2=p1, 3=headless */
static uint8_t  sid_chips = 0;
static uint8_t  sid_voices = 0;
static uint8_t  sid_probe_ticks = 0;
static int8_t   live_scope[16];
static uint8_t  has_live_scope = 0;
static uint16_t telem_age_ticks = 0;
static uint16_t scope_phase = 0;
static lux_flow_t flow_state;
static uint8_t  in_flight_ticks = 0;

/* Voice strip layout helper: 3 strips at x = 8, 152, 296 (width 138 each) */
#define VOICE_REGIONS(v_idx, base_id, x0)     { (base_id) + 0, ID_ROOT,     (x0),       44, 138, 240, LUX_REG_DIRTY, KIND_PANEL,  (v_idx), 0x00, 0 },     { (base_id) + 1, (base_id),   (x0) + 38,  66,  92,  11, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_HBAR,   (uint8_t)((v_idx)*7 + 1), 0x00, 0x4000 },     { (base_id) + 2, (base_id),   (x0) + 38,  82,  92,  11, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_HBAR,   (uint8_t)((v_idx)*7 + 3), 0x00, 0x8000 },     { (base_id) + 3, (base_id),   (x0) + 8,  100,  28,  16, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_BUTTON, (uint8_t)((v_idx)*7 + 4), 0x10, 0 },     { (base_id) + 4, (base_id),   (x0) + 39, 100,  28,  16, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_BUTTON, (uint8_t)((v_idx)*7 + 4), 0x20, 0 },     { (base_id) + 5, (base_id),   (x0) + 70, 100,  28,  16, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_BUTTON, (uint8_t)((v_idx)*7 + 4), 0x40, 0 },     { (base_id) + 6, (base_id),   (x0) + 101,100,  29,  16, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_BUTTON, (uint8_t)((v_idx)*7 + 4), 0x80, 0 },     { (base_id) + 7, (base_id),   (x0) + 8,  120,  38,  16, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_BUTTON, (uint8_t)((v_idx)*7 + 4), 0x01, 0 },     { (base_id) + 8, (base_id),   (x0) + 50, 120,  38,  16, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_BUTTON, (uint8_t)((v_idx)*7 + 4), 0x02, 0 },     { (base_id) + 9, (base_id),   (x0) + 92, 120,  38,  16, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_BUTTON, (uint8_t)((v_idx)*7 + 4), 0x04, 0 },     { (base_id) + 10,(base_id),   (x0) + 10, 152,  24,  58, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_VBAR,   (uint8_t)((v_idx)*7 + 5), 0xF0, 0 },     { (base_id) + 11,(base_id),   (x0) + 41, 152,  24,  58, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_VBAR,   (uint8_t)((v_idx)*7 + 5), 0x0F, 0 },     { (base_id) + 12,(base_id),   (x0) + 72, 152,  24,  58, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_VBAR,   (uint8_t)((v_idx)*7 + 6), 0xF0, 0 },     { (base_id) + 13,(base_id),   (x0) + 103,152,  24,  58, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_VBAR,   (uint8_t)((v_idx)*7 + 6), 0x0F, 0 },     { (base_id) + 14,(base_id),   (x0) + 8,  214, 122,  32, LUX_REG_DIRTY,                     KIND_ADSR,   (v_idx), 0x00, 0 },     { (base_id) + 15,(base_id),   (x0) + 38, 250,  92,  11, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_SEMI,   (v_idx), 0x00, 32768 },     { (base_id) + 16,(base_id),   (x0) + 38, 265,  92,  11, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_CENT,   (v_idx), 0x00, 32768 }

static lux_region_t regions[] = {
    /* Root & Top Bar */
    { ID_ROOT,        0x0000,   0,   0, 640, 360, LUX_REG_DIRTY, KIND_PANEL,  0x00, 0x00, 0 },
    { ID_TOPBAR,      ID_ROOT,  8,   8, 624,  28, LUX_REG_DIRTY, KIND_PANEL,  0x00, 0x00, 0 },
    { ID_CHIP_SEL,    ID_TOPBAR, 62, 13,  44,  18, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_CHIP_SEL,  0x00, 0x00, 0 },
    { ID_ARP,         ID_TOPBAR,112, 13,  34,  18, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_ARP,       0x00, 0x00, 0 },
    { ID_SID_STATUS,  ID_TOPBAR,150, 13,  56,  18, LUX_REG_DIRTY,                     KIND_SID_STAT,  0x00, 0x00, 0 },
    { ID_KBD_V1,      ID_TOPBAR,212, 13,  26,  18, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_KBD_VOICE, 0x00, 0x01, 1 },
    { ID_KBD_V2,      ID_TOPBAR,241, 13,  26,  18, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_KBD_VOICE, 0x00, 0x02, 0 },
    { ID_KBD_V3,      ID_TOPBAR,270, 13,  26,  18, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_KBD_VOICE, 0x00, 0x04, 0 },
    { ID_KBD_ALL,     ID_TOPBAR,299, 13,  34,  18, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_KBD_VOICE, 0x00, 0x07, 0 },
    { ID_PRESET_PREV, ID_TOPBAR,356, 13,  22,  18, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_PRESET, 0x00, 0xFF, 0 },
    { ID_PRESET_NEXT, ID_TOPBAR,490, 13,  22,  18, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_PRESET, 0x00, 0x01, 0 },
    { ID_GET_REGS,    ID_TOPBAR,520, 13,  48,  18, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_GET_REGS, 0x00, 0x00, 0 },
    { ID_PANIC,       ID_TOPBAR,574, 13,  50,  18, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_PANIC,  0x00, 0x00, 0 },

    /* Three 7-register Voice Strips */
    VOICE_REGIONS(0, ID_V1_PANEL,   8),
    VOICE_REGIONS(1, ID_V2_PANEL, 152),
    VOICE_REGIONS(2, ID_V3_PANEL, 296),

    /* Right Column: Global Filter, Register Matrix & Scope */
    { ID_FLT_PANEL, ID_ROOT,      440,  44, 192, 240, LUX_REG_DIRTY, KIND_PANEL,  0x00, 0x00, 0 },
    { ID_FLT_V1,    ID_FLT_PANEL, 448,  66,  26,  16, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_BUTTON, 0x17, 0x01, 0 },
    { ID_FLT_V2,    ID_FLT_PANEL, 477,  66,  26,  16, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_BUTTON, 0x17, 0x02, 0 },
    { ID_FLT_V3,    ID_FLT_PANEL, 506,  66,  26,  16, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_BUTTON, 0x17, 0x04, 0 },
    { ID_FLT_LP,    ID_FLT_PANEL, 540,  66,  26,  16, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_BUTTON, 0x18, 0x10, 0 },
    { ID_FLT_BP,    ID_FLT_PANEL, 569,  66,  26,  16, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_BUTTON, 0x18, 0x20, 0 },
    { ID_FLT_HP,    ID_FLT_PANEL, 598,  66,  26,  16, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_BUTTON, 0x18, 0x40, 0 },

    { ID_FLT_FC,    ID_FLT_PANEL, 474,  88, 150,  11, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_HBAR,   0x16, 0x00, 0 },
    { ID_FLT_RES,   ID_FLT_PANEL, 474, 104, 150,  11, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_HBAR,   0x17, 0xF0, 0 },
    { ID_FLT_VOL,   ID_FLT_PANEL, 474, 120, 150,  11, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_HBAR,   0x18, 0x0F, 0 },

    { ID_HEXGRID,   ID_FLT_PANEL, 448, 148, 176,  78, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_HEXGRID,0x00, 0x00, 0 },
    { ID_SCOPE,     ID_FLT_PANEL, 448, 238, 176,  38, LUX_REG_DIRTY,                     KIND_SCOPE,  0x00, 0x00, 0 },

    /* Bottom 2-octave Keyboard + Octave -/+ */
    { ID_KBD_OCT_UP,  ID_ROOT,        8, 292,  44,  19, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_OCT_BTN, 0x00, 0x01, 0 },
    { ID_KBD_OCT_LBL, ID_ROOT,        8, 313,  44,  18, LUX_REG_DIRTY,                     KIND_OCT_LBL, 0x00, 0x00, 0 },
    { ID_KBD_OCT_DN,  ID_ROOT,        8, 333,  44,  19, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_OCT_BTN, 0x00, 0xFF, 0 },
    { ID_KBD,         ID_ROOT,       56, 292, 576,  60, LUX_REG_SENSITIVE | LUX_REG_DIRTY, KIND_KBD,     0x00, 0x00, 0 }
};

#define REGION_COUNT (sizeof(regions) / sizeof(regions[0]))

static lux_region_t *find_region(uint16_t id) {
    for (size_t i = 0; i < REGION_COUNT; i++) {
        if (regions[i].id == id) return &regions[i];
    }
    return NULL;
}

static void mark_dirty(uint16_t id) {
    lux_region_t *r = find_region(id);
    if (r) r->flags |= LUX_REG_DIRTY;
}

static void sync_regions_from_regs(void) {
    for (size_t i = 0; i < REGION_COUNT; i++) {
        lux_region_t *r = &regions[i];
        uint16_t prev = r->value;
        uint8_t reg = r->tag_a;
        if (r->kind == KIND_BUTTON && reg < 25) {
            r->value = (sid_regs[reg] & r->tag_b) ? 1u : 0u;
        } else if (r->kind == KIND_HBAR && reg < 25) {
            if (r->tag_b == 0xF0) {
                r->value = (uint16_t)(((sid_regs[reg] >> 4) & 0x0F) * 4369u);
            } else if (r->tag_b == 0x0F) {
                r->value = (uint16_t)((sid_regs[reg] & 0x0F) * 4369u);
            } else {
                r->value = (uint16_t)(sid_regs[reg] * 257u);
            }
        } else if (r->kind == KIND_VBAR && reg < 25) {
            uint8_t nib = (r->tag_b == 0xF0) ? ((sid_regs[reg] >> 4) & 0x0F) : (sid_regs[reg] & 0x0F);
            r->value = (uint16_t)(nib * 4369u);
        } else if (r->kind == KIND_ADSR && reg < 3) {
            uint8_t base = (uint8_t)(reg * 7u);
            r->value = (uint16_t)(((uint16_t)sid_regs[base + 5] << 8) | sid_regs[base + 6]);
        } else if (r->kind == KIND_CHIP_SEL) {
            r->value = active_chip;
        } else if (r->kind == KIND_KBD_VOICE) {
            r->value = (r->tag_b == 0x07) ? ((kbd_voice_mask == 0x07) ? 1u : 0u)
                                          : ((kbd_voice_mask & r->tag_b) ? 1u : 0u);
        }
        if (r->value != prev) {
            r->flags |= LUX_REG_DIRTY;
        }
    }
}

static void apply_preset(uint8_t idx) {
    preset_idx = (uint8_t)(idx % (sizeof(PRESETS) / sizeof(PRESETS[0])));
    memcpy(sid_regs, PRESETS[preset_idx].regs, 25);
    sync_regions_from_regs();
    lux_mark_all_dirty(regions, REGION_COUNT);
}

static const char *button_label(const lux_region_t *r) {
    if (r->id == ID_FLT_V1) return "V1";
    if (r->id == ID_FLT_V2) return "V2";
    if (r->id == ID_FLT_V3) return "V3";
    if (r->id == ID_FLT_LP) return "LP";
    if (r->id == ID_FLT_BP) return "BP";
    if (r->id == ID_FLT_HP) return "HP";
    switch (r->tag_b) {
        case 0x10: return "TRI";
        case 0x20: return "SAW";
        case 0x40: return "PUL";
        case 0x80: return "NOI";
        case 0x01: return "GATE";
        case 0x02: return "SYNC";
        case 0x04: return "RING";
        default:   return "?";
    }
}

static void render_region(lux_writer_t *w, const lux_region_t *r, uint8_t flush) {
    char txt[32];
    lux_begin_batch(w, r, flush);

    if (r->kind == KIND_PANEL) {
        lux_emit_fill_rect(w, r->id == ID_ROOT ? 0 : 8, r->x, r->y, r->w, r->h);
        lux_emit_stroke_rect(w, 5, r->x, r->y, r->w, r->h);

        if (r->id == ID_TOPBAR) {
            lux_emit_text(w, 12, 0xFF, 1, r->x + 8, r->y + 10, "LUX SID", 7);
            lux_emit_fill_rect(w, 0, r->x + 374, r->y + 5, 104, 18);
            lux_emit_stroke_rect(w, 5, r->x + 374, r->y + 5, 104, 18);
            const char *pname = PRESETS[preset_idx].name;
            lux_emit_text(w, 4, 0xFF, 1, r->x + 382, r->y + 10, pname, (uint8_t)strlen(pname));
        } else if (r->id == ID_V1_PANEL || r->id == ID_V2_PANEL || r->id == ID_V3_PANEL) {
            uint8_t v = r->tag_a;
            snprintf(txt, sizeof(txt), "VOICE %u  $D4%02X", (unsigned)(v + 1), (unsigned)(v * 7));
            lux_emit_text(w, 4, 0xFF, 1, r->x + 8, r->y + 7, txt, (uint8_t)strlen(txt));
            lux_emit_line(w, 5, r->x + 4, r->y + 18, r->x + r->w - 4, r->y + 18);
            lux_emit_text(w, 9, 0xFF, 1, r->x + 8, r->y + 24, "FREQ", 4);
            lux_emit_text(w, 9, 0xFF, 1, r->x + 8, r->y + 40, "PW", 2);
            lux_emit_text(w, 9, 0xFF, 1, r->x + 19, r->y + 98, "A", 1);
            lux_emit_text(w, 9, 0xFF, 1, r->x + 50, r->y + 98, "D", 1);
            lux_emit_text(w, 9, 0xFF, 1, r->x + 81, r->y + 98, "S", 1);
            lux_emit_text(w, 9, 0xFF, 1, r->x + 112, r->y + 98, "R", 1);
            lux_emit_text(w, 9, 0xFF, 1, r->x + 6, r->y + 208, "SEMI", 4);
            lux_emit_text(w, 9, 0xFF, 1, r->x + 6, r->y + 223, "CENT", 4);
        } else if (r->id == ID_FLT_PANEL) {
            lux_emit_text(w, 4, 0xFF, 1, r->x + 8, r->y + 7, "FILTER & MASTER", 15);
            lux_emit_line(w, 5, r->x + 4, r->y + 18, r->x + r->w - 4, r->y + 18);
            lux_emit_text(w, 9, 0xFF, 1, r->x + 8, r->y + 46, "FC", 2);
            lux_emit_text(w, 9, 0xFF, 1, r->x + 8, r->y + 62, "RES", 3);
            lux_emit_text(w, 9, 0xFF, 1, r->x + 8, r->y + 78, "VOL", 3);
            lux_emit_text(w, 9, 0xFF, 1, r->x + 8, r->y + 94, "REGISTERS $D400-$D418", 21);
            lux_emit_text(w, 9, 0xFF, 1, r->x + 8, r->y + 184, "SID OUTPUT SCOPE", 16);
        }
    } else if (r->kind == KIND_PRESET) {
        lux_emit_fill_rect(w, 5, r->x, r->y, r->w, r->h);
        lux_emit_stroke_rect(w, 10, r->x, r->y, r->w, r->h);
        lux_emit_text(w, 10, 0xFF, 1, r->x + 8, r->y + 5, r->tag_b == 0xFF ? "<" : ">", 1);
    } else if (r->kind == KIND_PANIC) {
        lux_emit_fill_rect(w, 7, r->x, r->y, r->w, r->h);
        lux_emit_stroke_rect(w, 10, r->x, r->y, r->w, r->h);
        lux_emit_text(w, 10, 0xFF, 1, r->x + 10, r->y + 5, "PANIC", 5);
    } else if (r->kind == KIND_GET_REGS) {
        lux_emit_fill_rect(w, 13, r->x, r->y, r->w, r->h);
        lux_emit_stroke_rect(w, 10, r->x, r->y, r->w, r->h);
        lux_emit_text(w, 10, 0xFF, 1, r->x + 5, r->y + 5, "GET REG", 7);
    } else if (r->kind == KIND_CHIP_SEL) {
        snprintf(txt, sizeof(txt), "CHIP %u", (unsigned)(active_chip + 1));
        lux_emit_fill_rect(w, 5, r->x, r->y, r->w, r->h);
        lux_emit_stroke_rect(w, 10, r->x, r->y, r->w, r->h);
        lux_emit_text(w, 10, 0xFF, 1, r->x + 6, r->y + 5, txt, (uint8_t)strlen(txt));
    } else if (r->kind == KIND_ARP) {
        lux_emit_fill_rect(w, arp_enabled ? 11 : 0, r->x, r->y, r->w, r->h);
        lux_emit_stroke_rect(w, arp_enabled ? 10 : 5, r->x, r->y, r->w, r->h);
        lux_emit_text(w, arp_enabled ? 0 : 9, 0xFF, 1, r->x + 8, r->y + 5, "ARP", 3);
    } else if (r->kind == KIND_SID_STAT) {
        uint8_t bg = 7;  /* Red: NO SID */
        uint8_t fg = 10; /* White */
        if (sid_backend == 1) {
            bg = 12; fg = 0; /* Green: EMU */
            snprintf(txt, sizeof(txt), "EMU %ux%u", (unsigned)sid_chips, (unsigned)sid_voices);
        } else if (sid_backend == 2) {
            bg = 11; fg = 0; /* Amber: Real P1 */
            snprintf(txt, sizeof(txt), "P1 %ux%u", (unsigned)sid_chips, (unsigned)sid_voices);
        } else if (sid_backend == 3) {
            bg = 5; fg = 10; /* Slate: Headless */
            snprintf(txt, sizeof(txt), "LOG %ux%u", (unsigned)sid_chips, (unsigned)sid_voices);
        } else {
            snprintf(txt, sizeof(txt), "NO SID");
        }
        uint8_t len = (uint8_t)strlen(txt);
        lux_emit_fill_rect(w, bg, r->x, r->y, r->w, r->h);
        lux_emit_stroke_rect(w, 10, r->x, r->y, r->w, r->h);
        int16_t tx = r->x + (r->w - (int16_t)(len * 5)) / 2;
        lux_emit_text(w, fg, 0xFF, 1, tx, r->y + 5, txt, len);
    } else if (r->kind == KIND_OCT_BTN) {
        lux_emit_fill_rect(w, 5, r->x, r->y, r->w, r->h);
        lux_emit_stroke_rect(w, 10, r->x, r->y, r->w, r->h);
        lux_emit_text(w, 10, 0xFF, 1, r->x + 19, r->y + 6, r->tag_b == 0x01 ? "+" : "-", 1);
    } else if (r->kind == KIND_OCT_LBL) {
        lux_emit_fill_rect(w, 0, r->x, r->y, r->w, r->h);
        lux_emit_stroke_rect(w, 5, r->x, r->y, r->w, r->h);
        snprintf(txt, sizeof(txt), "OCT %d", (int)(3 + kbd_octave));
        lux_emit_text(w, 4, 0xFF, 1, r->x + 9, r->y + 5, txt, (uint8_t)strlen(txt));
    } else if (r->kind == KIND_KBD_VOICE) {
        const char *lbl = (r->tag_b == 0x07) ? "ALL"
                        : (r->tag_b == 0x01) ? "V1"
                        : (r->tag_b == 0x02) ? "V2" : "V3";
        uint8_t len = (uint8_t)strlen(lbl);
        lux_emit_fill_rect(w, r->value ? 12 : 0, r->x, r->y, r->w, r->h);
        lux_emit_stroke_rect(w, r->value ? 10 : 5, r->x, r->y, r->w, r->h);
        int16_t tx = r->x + (r->w - (int16_t)(len * 5)) / 2;
        lux_emit_text(w, r->value ? 0 : 9, 0xFF, 1, tx, r->y + 5, lbl, len);
    } else if (r->kind == KIND_HBAR) {
        lux_emit_hbar(w, 12, 0, r->x, r->y, r->w, r->h, r->value);
        lux_emit_stroke_rect(w, 5, r->x, r->y, r->w, r->h);
    } else if (r->kind == KIND_VBAR) {
        lux_emit_vbar(w, 6, 0, r->x, r->y, r->w, r->h, r->value);
        lux_emit_stroke_rect(w, 5, r->x, r->y, r->w, r->h);
    } else if (r->kind == KIND_SEMI || r->kind == KIND_CENT) {
        lux_emit_fill_rect(w, 0, r->x, r->y, r->w, r->h);
        int16_t cx = r->x + r->w / 2;
        int16_t px = r->x + (int16_t)(((int32_t)r->value * r->w) / 65535);
        uint8_t col = (r->kind == KIND_SEMI) ? 12 : 11;
        if (px > cx) {
            lux_emit_fill_rect(w, col, cx, r->y + 1, px - cx, r->h - 2);
        } else if (px < cx) {
            lux_emit_fill_rect(w, col, px, r->y + 1, cx - px, r->h - 2);
        }
        lux_emit_line(w, 10, cx, r->y, cx, r->y + r->h - 1);
        lux_emit_stroke_rect(w, 5, r->x, r->y, r->w, r->h);
    } else if (r->kind == KIND_BUTTON) {
        const char *lbl = button_label(r);
        uint8_t len = (uint8_t)strlen(lbl);
        lux_emit_fill_rect(w, r->value ? 2 : 0, r->x, r->y, r->w, r->h);
        lux_emit_stroke_rect(w, r->value ? 10 : 5, r->x, r->y, r->w, r->h);
        int16_t tx = r->x + (r->w - (int16_t)(len * 5)) / 2;
        lux_emit_text(w, r->value ? 0 : 9, 0xFF, 1, tx, r->y + 4, lbl, len);
    } else if (r->kind == KIND_ADSR) {
        uint8_t base = (uint8_t)(r->tag_a * 7);
        uint8_t a = (sid_regs[base + 5] >> 4) & 0x0F;
        uint8_t d = sid_regs[base + 5] & 0x0F;
        uint8_t s = (sid_regs[base + 6] >> 4) & 0x0F;
        uint8_t rel = sid_regs[base + 6] & 0x0F;

        lux_emit_fill_rect(w, 0, r->x, r->y, r->w, r->h);
        lux_emit_stroke_rect(w, 5, r->x, r->y, r->w, r->h);

        int16_t x0 = r->x + 4;
        int16_t x_end = r->x + r->w - 4;
        int16_t y_bot = r->y + r->h - 4;
        int16_t y_top = r->y + 4;
        int16_t h_span = y_bot - y_top;
        int16_t seg_max = (x_end - x0 - 16) / 3; /* Leave at least 16px for Sustain */
        int16_t x_a = x0 + (int16_t)(2 + (a * seg_max) / 15);
        int16_t x_d = x_a + (int16_t)(2 + (d * seg_max) / 15);
        int16_t y_s = y_bot - (int16_t)((s * h_span) / 15);
        int16_t x_r = x_end;
        int16_t x_s = x_r - (int16_t)(2 + (rel * seg_max) / 15);

        int16_t pts[10] = {
            x0,  y_bot,
            x_a, y_top,
            x_d, y_s,
            x_s, y_s,
            x_r, y_bot
        };
        lux_emit_polyline(w, 12, pts, 5);
    } else if (r->kind == KIND_HEXGRID) {
        lux_emit_fill_rect(w, 0, r->x, r->y, r->w, r->h);
        lux_emit_stroke_rect(w, 5, r->x, r->y, r->w, r->h);
        for (uint8_t i = 0; i < 25; i++) {
            int16_t col = i % 7;
            int16_t row = i / 7;
            int16_t cx = r->x + 5 + col * 24;
            int16_t cy = r->y + 6 + row * 18;
            uint8_t changed = (sid_regs[i] != prev_regs[i]);
            if (changed) {
                lux_emit_fill_rect(w, 2, cx - 1, cy - 1, 21, 13);
            }
            snprintf(txt, sizeof(txt), "%02X", sid_regs[i]);
            lux_emit_text(w, changed ? 0 : 10, 0xFF, 1, cx + 3, cy + 2, txt, 2);
        }
        memcpy(prev_regs, sid_regs, 25);
    } else if (r->kind == KIND_SCOPE) {
        lux_emit_fill_rect(w, 0, r->x, r->y, r->w, r->h);
        lux_emit_stroke_rect(w, 5, r->x, r->y, r->w, r->h);
        lux_emit_line(w, 8, r->x + 2, r->y + r->h / 2, r->x + r->w - 2, r->y + r->h / 2);

        int16_t mid  = r->y + r->h / 2;
        int16_t amp  = (r->h / 2) - 5;

        int live_active = 0;
        if (has_live_scope) {
            for (int i = 0; i < 16; i++) {
                if (live_scope[i] != 0) { live_active = 1; break; }
            }
        }

        if (live_active) {
            int16_t pts[32];
            for (uint8_t i = 0; i < 16; i++) {
                pts[i * 2]     = r->x + 4 + (int16_t)((i * (r->w - 8)) / 15);
                pts[i * 2 + 1] = mid - (int16_t)((live_scope[i] * amp) / 127);
            }
            lux_emit_polyline(w, 11, pts, 16);
        } else {
            int16_t pts[64];
            uint8_t v_base = (kbd_voice_mask & 0x01u) ? 0u
                           : (kbd_voice_mask & 0x02u) ? 7u
                           : (kbd_voice_mask & 0x04u) ? 14u : 0u;
            uint8_t wave = sid_regs[v_base + 4] & 0xF0u;
            uint8_t pw   = sid_regs[v_base + 3] & 0x0Fu;

            for (uint8_t i = 0; i < 32; i++) {
                uint8_t ph = (uint8_t)((i * 12 + scope_phase) & 0xFF);
                uint8_t out = 0xFFu;
                int any = 0;
                if (wave & 0x10u) { /* Tri */
                    uint8_t tri = (uint8_t)(ph < 128 ? ph * 2 : (255 - ph) * 2);
                    out &= tri;
                    any = 1;
                }
                if (wave & 0x20u) { /* Saw */
                    out &= ph;
                    any = 1;
                }
                if (wave & 0x40u) { /* Pulse */
                    uint8_t pul = (ph >= (uint8_t)(pw * 16 + 16)) ? 0xFFu : 0x00u;
                    out &= pul;
                    any = 1;
                }
                if (wave & 0x80u) { /* Noise */
                    uint8_t lfsr = (uint8_t)((ph * 73u) ^ (ph >> 2));
                    out &= lfsr;
                    any = 1;
                }
                int16_t s = any ? (int16_t)(((int)out - 128) * amp / 128) : 0;
                pts[i * 2]     = r->x + 4 + (int16_t)((i * (r->w - 8)) / 31);
                pts[i * 2 + 1] = mid - s;
            }
            lux_emit_polyline(w, 11, pts, 32);
        }
    } else if (r->kind == KIND_KBD) {
        /* 14 white keys across 2 octaves (C3..B4), 24 semitones total */
        static const uint8_t WHITE_TO_SEMI[14] = {
            0, 2, 4, 5, 7, 9, 11, 12, 14, 16, 17, 19, 21, 23
        };
        static const int8_t BLACK_AFTER_WHITE[14] = {
            1, 3, -1, 6, 8, 10, -1, 13, 15, -1, 18, 20, 22, -1
        };

        lux_emit_fill_rect(w, 0, r->x, r->y, r->w, r->h);
        int16_t kw = r->w / 14;
        for (int i = 0; i < 14; i++) {
            int16_t kx = r->x + i * kw;
            int16_t w_actual = (i == 13) ? (r->w - i * kw) : kw;
            uint8_t is_active = (active_note == (int8_t)WHITE_TO_SEMI[i]);
            lux_emit_fill_rect(w, is_active ? 11 : 10, kx + 1, r->y + 1, w_actual - 2, r->h - 2);
            lux_emit_stroke_rect(w, 0, kx, r->y, w_actual, r->h);
        }
        for (int i = 0; i < 14; i++) {
            int8_t semi = BLACK_AFTER_WHITE[i];
            if (semi < 0) continue;
            int16_t bx = r->x + (i + 1) * kw - (kw * 3) / 10;
            int16_t bw = (kw * 6) / 10;
            int16_t bh = (r->h * 62) / 100;
            uint8_t is_active = (active_note == semi);
            lux_emit_fill_rect(w, is_active ? 2 : 0, bx, r->y + 1, bw, bh);
            lux_emit_stroke_rect(w, 5, bx, r->y + 1, bw, bh);
        }
    }

    lux_end_batch(w);
}

static size_t flush_dirty(uint8_t *out_buf, size_t cap) {
    if (!lux_flow_can_flush(&flow_state)) {
        flow_state.dirty_pending = 1;
        return 0;
    }
    lux_writer_t w;
    lux_writer_init(&w, out_buf, cap);

    size_t dirty_total = 0;
    for (size_t i = 0; i < REGION_COUNT; i++) {
        if (regions[i].flags & LUX_REG_DIRTY) dirty_total++;
    }

    size_t emitted = 0;
    size_t last_batch_off = (size_t)-1;
    for (size_t i = 0; i < REGION_COUNT; i++) {
        if (regions[i].flags & LUX_REG_DIRTY) {
            emitted++;
            uint8_t is_last = (emitted == dirty_total) ? 1u : 0u;
            size_t batch_off = w.len;
            render_region(&w, &regions[i], is_last);
            if (w.overflow) {
                flow_state.dirty_pending = 1;
                if (last_batch_off != (size_t)-1) {
                    out_buf[last_batch_off + 1] |= LUX_DRAW_FLUSH;
                }
                break;
            }
            last_batch_off = batch_off;
            regions[i].flags &= (uint8_t)~LUX_REG_DIRTY;
        }
    }
    if (w.len > 0) {
        lux_flow_on_flush(&flow_state);
        in_flight_ticks = 0;
    }
    return w.len;
}

/* Flush dirty regions over lux_bus_t in <= 1400-byte SRR_UDP_MAX_MTU chunks */
static size_t flush_dirty_bus(lux_bus_t *bus) {
    if (!lux_flow_can_flush(&flow_state)) {
        flow_state.dirty_pending = 1;
        return 0;
    }

    size_t dirty_total = 0;
    for (size_t i = 0; i < REGION_COUNT; i++) {
        if (regions[i].flags & LUX_REG_DIRTY) dirty_total++;
    }
    if (dirty_total == 0) return 0;

    uint8_t chunk[1400];
    lux_writer_t w;
    lux_writer_init(&w, chunk, sizeof(chunk));

    size_t total_sent = 0;
    size_t emitted = 0;
    size_t last_batch_off = (size_t)-1;

    for (size_t i = 0; i < REGION_COUNT; ) {
        if (!(regions[i].flags & LUX_REG_DIRTY)) {
            i++;
            continue;
        }
        uint8_t is_last = (emitted + 1 == dirty_total) ? 1u : 0u;
        size_t batch_off = w.len;
        render_region(&w, &regions[i], is_last);
        if (w.overflow) {
            if (w.len == 0) {
                /* Single region exceeds MTU; skip to avoid infinite loop */
                regions[i].flags &= (uint8_t)~LUX_REG_DIRTY;
                emitted++;
                i++;
                lux_writer_init(&w, chunk, sizeof(chunk));
                last_batch_off = (size_t)-1;
                continue;
            }
            /* Send accumulated chunk, then retry this region in a fresh chunk */
            if (bus->send_frame(bus->ctx, chunk, w.len) == 0) {
                total_sent += w.len;
            }
            lux_writer_init(&w, chunk, sizeof(chunk));
            last_batch_off = (size_t)-1;
            continue;
        }
        last_batch_off = batch_off;
        regions[i].flags &= (uint8_t)~LUX_REG_DIRTY;
        emitted++;
        i++;
    }

    if (w.len > 0) {
        if (last_batch_off != (size_t)-1) {
            chunk[last_batch_off + 1] |= LUX_DRAW_FLUSH;
        }
        if (bus->send_frame(bus->ctx, chunk, w.len) == 0) {
            total_sent += w.len;
        }
    }

    if (total_sent > 0) {
        lux_flow_on_flush(&flow_state);
        in_flight_ticks = 0;
    }
    return total_sent;
}

static int8_t kbd_hit_semitone(const lux_region_t *kbd, int16_t x, int16_t y) {
    static const uint8_t WHITE_TO_SEMI[14] = {
        0, 2, 4, 5, 7, 9, 11, 12, 14, 16, 17, 19, 21, 23
    };
    static const int8_t BLACK_AFTER_WHITE[14] = {
        1, 3, -1, 6, 8, 10, -1, 13, 15, -1, 18, 20, 22, -1
    };

    int16_t kw = kbd->w / 14;
    int16_t bh = (kbd->h * 62) / 100;
    if (y - kbd->y <= bh) {
        for (int i = 0; i < 14; i++) {
            int8_t semi = BLACK_AFTER_WHITE[i];
            if (semi < 0) continue;
            int16_t bx = kbd->x + (i + 1) * kw - (kw * 3) / 10;
            int16_t bw = (kw * 6) / 10;
            if (x >= bx && x < bx + bw) return semi;
        }
    }
    int idx = (x - kbd->x) / kw;
    if (idx < 0) idx = 0;
    if (idx > 13) idx = 13;
    return (int8_t)WHITE_TO_SEMI[idx];
}

static uint16_t note_freq_for_voice(int8_t semi, int v) {
    return sid_client_note_freq(semi, kbd_octave, voice_semi[v], voice_cent[v],
                                arp_enabled, arp_step);
}

static void trigger_note(int8_t semi) {
    static const uint16_t VOICE_PANELS[3] = { ID_V1_PANEL, ID_V2_PANEL, ID_V3_PANEL };

    if (semi < 0 || semi >= 24) {
        active_note = -1;
        for (int v = 0; v < 3; v++) {
            if (kbd_voice_mask & (1u << v)) {
                sid_regs[v * 7 + 4] &= (uint8_t)~0x01u;
                mark_dirty((uint16_t)(VOICE_PANELS[v] + 7));
            }
        }
        sync_regions_from_regs();
        mark_dirty(ID_HEXGRID);
        mark_dirty(ID_KBD);
        return;
    }
    active_note = semi;
    for (int v = 0; v < 3; v++) {
        if (kbd_voice_mask & (1u << v)) {
            uint16_t f = note_freq_for_voice(semi, v);
            int base = v * 7;
            sid_regs[base + 0] = (uint8_t)(f & 0xFFu);
            sid_regs[base + 1] = (uint8_t)(f >> 8);
            sid_regs[base + 4] |= 0x01u;
            mark_dirty((uint16_t)(VOICE_PANELS[v] + 1));
            mark_dirty((uint16_t)(VOICE_PANELS[v] + 7));
        }
    }
    sync_regions_from_regs();
    mark_dirty(ID_HEXGRID);
    mark_dirty(ID_SCOPE);
    mark_dirty(ID_KBD);
}

static int on_region_input(lux_region_t *hit, const lux_input_t *in, void *user) {
    (void)user;
    if (hit->kind == KIND_PRESET && in->type == LUX_IN_POINTER_DOWN) {
        uint8_t n = (uint8_t)(sizeof(PRESETS) / sizeof(PRESETS[0]));
        apply_preset((uint8_t)((preset_idx + n + (hit->tag_b == 0xFF ? -1 : 1)) % n));
        return LUX_EVT_CONSUMED;
    } else if (hit->kind == KIND_OCT_BTN && in->type == LUX_IN_POINTER_DOWN) {
        if (active_note >= 0) {
            trigger_note(-1);
        }
        int next_oct = (int)kbd_octave + (hit->tag_b == 0x01 ? 1 : -1);
        if (next_oct < -2) next_oct = -2;
        if (next_oct > 2)  next_oct = 2;
        kbd_octave = (int8_t)next_oct;
        mark_dirty(ID_KBD_OCT_LBL);
        return LUX_EVT_CONSUMED;
    } else if (hit->kind == KIND_KBD_VOICE && in->type == LUX_IN_POINTER_DOWN) {
        if (active_note >= 0) {
            trigger_note(-1);
        }
        if (hit->tag_b == 0x07) {
            kbd_voice_mask = (kbd_voice_mask == 0x07) ? 0x01u : 0x07u;
        } else {
            kbd_voice_mask ^= hit->tag_b;
        }
        sync_regions_from_regs();
        mark_dirty(ID_KBD_V1);
        mark_dirty(ID_KBD_V2);
        mark_dirty(ID_KBD_V3);
        mark_dirty(ID_KBD_ALL);
        return LUX_EVT_CONSUMED;
    } else if (hit->kind == KIND_CHIP_SEL && in->type == LUX_IN_POINTER_DOWN) {
        if (active_note >= 0) trigger_note(-1);
        memcpy(chip_regs[active_chip], sid_regs, 25);
        active_chip = (uint8_t)((active_chip + 1u) % SRR_SID_MAX_CHIPS);
        memcpy(sid_regs, chip_regs[active_chip], 25);
        if (sid_ep) {
            uint8_t rx_regs[SRR_SID_NUM_REGS];
            size_t rlen = 0;
            int got_active = 0;
            if (srr_udp_request(sid_ep, SRR_SVC_SID_CHIP(active_chip), SRR_SID_OP_READ_REGS,
                                NULL, 0, rx_regs, sizeof(rx_regs), &rlen, 30) == 0 &&
                rlen >= SRR_SID_NUM_REGS) {
                for (size_t i = 0; i < SRR_SID_NUM_REGS; i++) {
                    if (rx_regs[i] != 0) { got_active = 1; break; }
                }
            }
            if (got_active) {
                memcpy(sid_regs, rx_regs, SRR_SID_NUM_REGS);
                memcpy(chip_regs[active_chip], rx_regs, SRR_SID_NUM_REGS);
                memcpy(last_pulsed_regs, rx_regs, SRR_SID_NUM_REGS);
            } else {
                memset(last_pulsed_regs, 0, SRR_SID_NUM_REGS);
            }
        } else {
            memcpy(last_pulsed_regs, sid_regs, 25);
        }
        sync_regions_from_regs();
        mark_dirty(ID_CHIP_SEL);
        mark_dirty(ID_HEXGRID);
        mark_dirty(ID_SCOPE);
        return LUX_EVT_CONSUMED;
    } else if (hit->kind == KIND_ARP && in->type == LUX_IN_POINTER_DOWN) {
        arp_enabled = !arp_enabled;
        arp_step = 0;
        mark_dirty(ID_ARP);
        return LUX_EVT_CONSUMED;
    } else if (hit->kind == KIND_GET_REGS && in->type == LUX_IN_POINTER_DOWN) {
        if (sid_ep) {
            uint8_t rx_regs[SRR_SID_NUM_REGS];
            size_t rlen = 0;
            if (srr_udp_request(sid_ep, SRR_SVC_SID_CHIP(active_chip), SRR_SID_OP_READ_REGS,
                                NULL, 0, rx_regs, sizeof(rx_regs), &rlen, 100) == 0 &&
                rlen >= SRR_SID_NUM_REGS) {
                memcpy(sid_regs, rx_regs, SRR_SID_NUM_REGS);
                memcpy(chip_regs[active_chip], rx_regs, SRR_SID_NUM_REGS);
                memcpy(last_pulsed_regs, rx_regs, SRR_SID_NUM_REGS);
                active_note = -1;
                sync_regions_from_regs();
                mark_dirty(ID_HEXGRID);
                mark_dirty(ID_SCOPE);
            }
        }
        return LUX_EVT_CONSUMED;
    } else if (hit->kind == KIND_PANIC && in->type == LUX_IN_POINTER_DOWN) {
        sid_regs[0x04] &= (uint8_t)~0x01u;
        sid_regs[0x0B] &= (uint8_t)~0x01u;
        sid_regs[0x12] &= (uint8_t)~0x01u;
        active_note = -1;
        sync_regions_from_regs();
        mark_dirty(ID_HEXGRID);
        mark_dirty(ID_SCOPE);
        return LUX_EVT_CONSUMED;
    } else if (hit->kind == KIND_HBAR && hit->w > 0) {
        int32_t rel = in->x - hit->x;
        if (rel < 0) rel = 0;
        if (rel > hit->w) rel = hit->w;
        hit->value = (uint16_t)((rel * 65535) / hit->w);
        if (hit->tag_b == 0xF0) {
            uint8_t nib = (uint8_t)(hit->value >> 12);
            sid_regs[hit->tag_a] = (uint8_t)((sid_regs[hit->tag_a] & 0x0Fu) | (nib << 4));
        } else if (hit->tag_b == 0x0F) {
            uint8_t nib = (uint8_t)(hit->value >> 12);
            sid_regs[hit->tag_a] = (uint8_t)((sid_regs[hit->tag_a] & 0xF0u) | nib);
        } else {
            sid_regs[hit->tag_a] = (uint8_t)(hit->value >> 8);
        }
        hit->flags |= LUX_REG_DIRTY;
        mark_dirty(ID_HEXGRID);
        mark_dirty(ID_SCOPE);
        return LUX_EVT_CONSUMED;
    } else if ((hit->kind == KIND_SEMI || hit->kind == KIND_CENT) && hit->w > 0 && hit->tag_a < 3) {
        int32_t rel = in->x - hit->x;
        if (rel < 0) rel = 0;
        if (rel > hit->w) rel = hit->w;
        uint16_t val = (uint16_t)((rel * 65535) / hit->w);
        if (abs((int)val - 32768) < 1500) val = 32768; /* Center snap to 0 */
        hit->value = val;
        int v = hit->tag_a;
        if (hit->kind == KIND_SEMI) {
            int32_t s = ((int32_t)val - 32768) * 12;
            voice_semi[v] = (int8_t)((s >= 0 ? s + 16384 : s - 16384) / 32768);
        } else {
            voice_cent[v] = (int8_t)(((int32_t)val - 32768) * 100 / 32768);
        }
        hit->flags |= LUX_REG_DIRTY;
        if (active_note >= 0 && (kbd_voice_mask & (1u << v))) {
            uint16_t f = note_freq_for_voice(active_note, v);
            int base = v * 7;
            sid_regs[base + 0] = (uint8_t)(f & 0xFFu);
            sid_regs[base + 1] = (uint8_t)(f >> 8);
            sync_regions_from_regs();
            mark_dirty((uint16_t)(hit->parent_id + 1));
            mark_dirty(ID_HEXGRID);
        }
        return LUX_EVT_CONSUMED;
    } else if (hit->kind == KIND_VBAR && hit->h > 0) {
        int32_t rel = (hit->y + hit->h) - in->y;
        if (rel < 0) rel = 0;
        if (rel > hit->h) rel = hit->h;
        hit->value = (uint16_t)((rel * 65535) / hit->h);
        uint8_t nib = (uint8_t)(hit->value >> 12);
        if (hit->tag_b == 0xF0) {
            sid_regs[hit->tag_a] = (uint8_t)((sid_regs[hit->tag_a] & 0x0Fu) | (nib << 4));
        } else {
            sid_regs[hit->tag_a] = (uint8_t)((sid_regs[hit->tag_a] & 0xF0u) | nib);
        }
        hit->flags |= LUX_REG_DIRTY;
        mark_dirty((uint16_t)(hit->parent_id + 14));
        mark_dirty(ID_HEXGRID);
        return LUX_EVT_CONSUMED;
    } else if (hit->kind == KIND_BUTTON && in->type == LUX_IN_POINTER_DOWN) {
        hit->value ^= 1u;
        if (hit->value) sid_regs[hit->tag_a] |= hit->tag_b;
        else sid_regs[hit->tag_a] &= (uint8_t)~hit->tag_b;
        hit->flags |= LUX_REG_DIRTY;
        mark_dirty(ID_HEXGRID);
        mark_dirty(ID_SCOPE);
        return LUX_EVT_CONSUMED;
    } else if (hit->kind == KIND_HEXGRID && in->type == LUX_IN_POINTER_DOWN) {
        int col = (in->x - (hit->x + 5)) / 24;
        int row = (in->y - (hit->y + 6)) / 18;
        if (col >= 0 && col < 7 && row >= 0 && row < 4) {
            int reg = row * 7 + col;
            if (reg < 25) {
                sid_regs[reg] = (uint8_t)(sid_regs[reg] + 0x11u);
                sync_regions_from_regs();
                mark_dirty(ID_HEXGRID);
                mark_dirty(ID_SCOPE);
            }
        }
        return LUX_EVT_CONSUMED;
    } else if (hit->kind == KIND_KBD) {
        kbd_pointer_down = 1;
        int8_t semi = kbd_hit_semitone(hit, in->x, in->y);
        if (semi != active_note) {
            trigger_note(semi);
        }
        return LUX_EVT_CONSUMED;
    }
    return LUX_EVT_PASS;
}

static int8_t keycode_to_semitone(uint16_t code) {
    /* Lower octave (Z S X D C V G B H N J M) + Upper octave (Q 2 W 3 E R 5 T 6 Y 7 U) */
    switch (code) {
        case 'Z': return 0;  case 'S': return 1;  case 'X': return 2;  case 'D': return 3;
        case 'C': return 4;  case 'V': return 5;  case 'G': return 6;  case 'B': return 7;
        case 'H': return 8;  case 'N': return 9;  case 'J': return 10; case 'M': return 11;
        case 'Q': return 12; case '2': return 13; case 'W': return 14; case '3': return 15;
        case 'E': return 16; case 'R': return 17; case '5': return 18; case 'T': return 19;
        case '6': return 20; case 'Y': return 21; case '7': return 22; case 'U': return 23;
        default:  return -1;
    }
}

static void nudge_region_slider(lux_region_t *hit, int dir) {
    if (!hit || dir == 0) return;
    if (hit->kind == KIND_HBAR || hit->kind == KIND_VBAR) {
        if (hit->tag_b == 0xF0 || hit->tag_b == 0x0F) {
            int nib = (hit->tag_b == 0xF0) ? ((sid_regs[hit->tag_a] >> 4) & 0x0F)
                                           : (sid_regs[hit->tag_a] & 0x0F);
            nib += dir;
            if (nib < 0) nib = 0;
            if (nib > 15) nib = 15;
            if (hit->tag_b == 0xF0) {
                sid_regs[hit->tag_a] = (uint8_t)((sid_regs[hit->tag_a] & 0x0Fu) | (nib << 4));
            } else {
                sid_regs[hit->tag_a] = (uint8_t)((sid_regs[hit->tag_a] & 0xF0u) | nib);
            }
            hit->value = (uint16_t)(nib * 4369u);
        } else {
            int val = (int)sid_regs[hit->tag_a] + dir * 4;
            if (val < 0) val = 0;
            if (val > 255) val = 255;
            sid_regs[hit->tag_a] = (uint8_t)val;
            hit->value = (uint16_t)(val * 257u);
        }
        hit->flags |= LUX_REG_DIRTY;
        if (hit->kind == KIND_VBAR) {
            mark_dirty((uint16_t)(hit->parent_id + 14));
        }
        mark_dirty(ID_HEXGRID);
        mark_dirty(ID_SCOPE);
    } else if ((hit->kind == KIND_SEMI || hit->kind == KIND_CENT) && hit->tag_a < 3) {
        int v = hit->tag_a;
        if (hit->kind == KIND_SEMI) {
            int s = (int)voice_semi[v] + dir;
            if (s < -12) s = -12;
            if (s > 12) s = 12;
            voice_semi[v] = (int8_t)s;
            hit->value = (uint16_t)(32768 + (s * 32767) / 12);
        } else {
            int c = (int)voice_cent[v] + dir * 5;
            if (c < -100) c = -100;
            if (c > 100) c = 100;
            voice_cent[v] = (int8_t)c;
            hit->value = (uint16_t)(32768 + (c * 32767) / 100);
        }
        hit->flags |= LUX_REG_DIRTY;
        if (active_note >= 0 && (kbd_voice_mask & (1u << v))) {
            uint16_t f = note_freq_for_voice(active_note, v);
            int base = v * 7;
            sid_regs[base + 0] = (uint8_t)(f & 0xFFu);
            sid_regs[base + 1] = (uint8_t)(f >> 8);
            sync_regions_from_regs();
            mark_dirty((uint16_t)(hit->parent_id + 1));
            mark_dirty(ID_HEXGRID);
        }
    }
}

static void handle_input(const lux_input_t *in) {
    if (in->type == LUX_IN_ACK) {
        lux_flow_on_ack(&flow_state);
        in_flight_ticks = 0;
        return;
    }
    if (in->type == LUX_IN_EXPOSE) {
        lux_flow_on_expose(&flow_state);
        in_flight_ticks = 0;
        lux_mark_all_dirty(regions, REGION_COUNT);
        return;
    }
    if (in->type == LUX_IN_POINTER_UP) {
        grab_region_id = 0;
        if (kbd_pointer_down) {
            kbd_pointer_down = 0;
            if (active_note >= 0) {
                trigger_note(-1);
            }
        }
        return;
    }
    if (in->type == LUX_IN_KEY_DOWN) {
        if ((in->modifiers & 6u) == 0) { /* Ignore Ctrl/Alt browser shortcuts (e.g. Ctrl+Shift+R) */
            int8_t semi = keycode_to_semitone(in->code);
            if (semi >= 0 && semi != active_note) {
                trigger_note(semi);
            }
        }
        return;
    }
    if (in->type == LUX_IN_KEY_UP) {
        int8_t semi = keycode_to_semitone(in->code);
        if (semi >= 0 && semi == active_note) {
            trigger_note(-1);
        }
        return;
    }
    if (in->type == LUX_IN_POINTER_DOWN) {
        if (in->code == 64 || in->code == 65) {
            nudge_region_slider(lux_hit_test(regions, REGION_COUNT, in->x, in->y),
                                (in->code == 64) ? 1 : -1);
            return;
        }
        lux_region_t *hit = lux_hit_test(regions, REGION_COUNT, in->x, in->y);
        if (hit && (hit->kind == KIND_HBAR || hit->kind == KIND_VBAR ||
                    hit->kind == KIND_SEMI || hit->kind == KIND_CENT)) {
            grab_region_id = hit->id;
        }
        lux_route_input(regions, REGION_COUNT, in, on_region_input, NULL);
    } else if (in->type == LUX_IN_POINTER_MOVE && in->code != 0) {
        if (grab_region_id != 0) {
            lux_region_t *grab = find_region(grab_region_id);
            if (grab) {
                on_region_input(grab, in, NULL);
                return;
            }
        }
        lux_route_input(regions, REGION_COUNT, in, on_region_input, NULL);
    }
}

static void probe_sid_status(void) {
    if (!sid_ep) return;
    uint8_t prev_b = sid_backend;
    uint8_t prev_c = sid_chips;
    uint8_t prev_v = sid_voices;

    size_t rlen = 0;
    sid_client_query_backend(sid_ep, &sid_backend, &sid_chips, &sid_voices);

    if (sid_backend != prev_b || sid_chips != prev_c || sid_voices != prev_v) {
        mark_dirty(ID_SID_STATUS);
        if (prev_b == 0 && sid_backend != 0) {
            memset(last_pulsed_regs, 0, SRR_SID_NUM_REGS);
        }
    }

    /* Passive sync: reflect external edits (e.g. from sid_tui) when idle */
    if (sid_backend != 0 && active_note < 0 && grab_region_id == 0) {
        uint8_t rx[SRR_SID_NUM_REGS];
        if (srr_udp_request(sid_ep, SRR_SVC_SID_CHIP(active_chip), SRR_SID_OP_READ_REGS,
                            NULL, 0, rx, sizeof(rx), &rlen, 15) == 0 &&
            rlen >= SRR_SID_NUM_REGS) {
            int any = 0;
            for (size_t i = 0; i < SRR_SID_NUM_REGS; i++) if (rx[i]) { any = 1; break; }
            if ((any || remote_active[active_chip]) && memcmp(rx, sid_regs, SRR_SID_NUM_REGS) != 0) {
                memcpy(sid_regs, rx, SRR_SID_NUM_REGS);
                memcpy(chip_regs[active_chip], rx, SRR_SID_NUM_REGS);
                memcpy(last_pulsed_regs, rx, SRR_SID_NUM_REGS);
                sync_regions_from_regs();
                mark_dirty(ID_HEXGRID);
                mark_dirty(ID_SCOPE);
            }
            remote_active[active_chip] = (uint8_t)any;
        }
    }
}

static void pulse_sid_if_changed(void) {
    if (sid_client_pulse_diff(sid_ep, active_chip, sid_regs, last_pulsed_regs)) {
        memcpy(chip_regs[active_chip], sid_regs, SRR_SID_NUM_REGS);
        remote_active[active_chip] = 1;
    }
}

typedef struct {
    srr_udp_endpoint_t *srv;
    srr_udp_peer_t     *peer;
    uint64_t            last_trans_id;
} ui_srr_transport_t;

static int ui_srr_tx(void *transport, uint16_t service_id, const void *buf, size_t len) {
    ui_srr_transport_t *ut = (ui_srr_transport_t *)transport;
    if (!ut || !ut->srv || !ut->peer) return -1;
    return srr_udp_server_reply(ut->srv, ut->peer, ut->last_trans_id,
                                service_id, LUX_SRR_OP_DRAW, buf, len, false);
}

static int ui_srr_rx(void *transport, uint16_t service_id, void *buf, size_t cap, size_t *out_len) {
    ui_srr_transport_t *ut = (ui_srr_transport_t *)transport;
    if (!ut || !ut->srv) return -1;

    srr_wire_header_t hdr;
    srr_udp_peer_t *peer = NULL;
    size_t plen = 0;
    int rc = srr_udp_server_receive(ut->srv, &hdr, (uint8_t *)buf, cap, &plen, &peer, 33);
    if (rc != 0) return -1;

    if (hdr.service_id == service_id && hdr.operation_id == LUX_SRR_OP_TELEMETRY && plen >= 20) {
        const uint8_t *t = (const uint8_t *)buf;
        uint8_t next_b = (t[0] == 0) ? 3u : t[0];
        uint8_t prev_b = sid_backend;
        if (next_b != sid_backend || t[1] != sid_chips || t[2] != sid_voices) {
            sid_backend = next_b;
            sid_chips   = t[1];
            sid_voices  = t[2];
            mark_dirty(ID_SID_STATUS);
            if (prev_b == 0 && sid_backend != 0) {
                memset(last_pulsed_regs, 0, SRR_SID_NUM_REGS);
            }
        }
        memcpy(live_scope, t + 4, 16);
        has_live_scope = (sid_backend == 1u);
        telem_age_ticks = 0;
        if (has_live_scope) {
            mark_dirty(ID_SCOPE);
        }
        srr_udp_peer_free(peer);
        return -1;
    }

    if (hdr.service_id != service_id || hdr.operation_id != LUX_SRR_OP_INPUT) {
        srr_udp_peer_free(peer);
        return -1;
    }
    if (ut->peer) srr_udp_peer_free(ut->peer);
    ut->peer = peer;
    ut->last_trans_id = hdr.trans_id;
    *out_len = plen;
    return 0;
}

static int parent_stdin_closed(void) {
    struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN, .revents = 0 };
    if (poll(&pfd, 1, 0) > 0) {
        if (pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) return 1;
        if (pfd.revents & POLLIN) {
            char b;
            if (read(STDIN_FILENO, &b, 1) <= 0) return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    uint16_t listen_port = 9100u;
    uint16_t sid_port = SRR_UDP_DEFAULT_PORT;
    int use_sid_udp = 1;
    int watch_stdin = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--check") == 0) {
            lux_flow_init(&flow_state);
            apply_preset(0);
            memcpy(prev_regs, sid_regs, 25);
            uint8_t packet[8192];
            lux_input_t expose = { LUX_DIR_INPUT, LUX_IN_EXPOSE, 0, 0, 0, 0, 0 };
            handle_input(&expose);
            size_t n = flush_dirty(packet, sizeof(packet));
            printf("lux sid_console self-check OK: %zu bytes (%zu regions)\n", n, REGION_COUNT);
            return n > 0 ? 0 : 1;
        } else if (strcmp(argv[i], "--sid-port") == 0 && i + 1 < argc) {
            sid_port = (uint16_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--no-sid") == 0) {
            use_sid_udp = 0;
        } else if (strcmp(argv[i], "--parent-stdin") == 0) {
            watch_stdin = 1;
        } else {
            listen_port = (uint16_t)atoi(argv[i]);
        }
    }

    lux_flow_init(&flow_state);
    apply_preset(0);
    for (size_t c = 0; c < SRR_SID_MAX_CHIPS; c++) {
        memcpy(chip_regs[c], sid_regs, 25);
    }
    memcpy(prev_regs, sid_regs, 25);

    if (use_sid_udp) {
        srr_udp_config_t scfg;
        srr_udp_default_config(&scfg);
        sid_ep = srr_udp_client_create("127.0.0.1", sid_port, &scfg);
        if (sid_ep) {
            uint8_t rx_regs[SRR_SID_NUM_REGS];
            size_t rlen = 0;
            int got_active_sid = 0;
            if (srr_udp_request(sid_ep, SRR_SVC_SID, SRR_SID_OP_READ_REGS,
                                NULL, 0, rx_regs, sizeof(rx_regs), &rlen, 30) == 0 &&
                rlen >= SRR_SID_NUM_REGS) {
                for (size_t i = 0; i < SRR_SID_NUM_REGS; i++) {
                    if (rx_regs[i] != 0) {
                        got_active_sid = 1;
                        break;
                    }
                }
            }
            if (got_active_sid) {
                memcpy(sid_regs, rx_regs, SRR_SID_NUM_REGS);
                memcpy(chip_regs[0], rx_regs, SRR_SID_NUM_REGS);
                memcpy(prev_regs, rx_regs, SRR_SID_NUM_REGS);
                memcpy(last_pulsed_regs, rx_regs, SRR_SID_NUM_REGS);
                sync_regions_from_regs();
            } else {
                /* Fresh/unreachable SID: keep preset 0 locally without blasting on startup */
                memset(last_pulsed_regs, 0, SRR_SID_NUM_REGS);
            }
            probe_sid_status();
        }
    }

    srr_udp_config_t ui_cfg;
    srr_udp_default_config(&ui_cfg);
    ui_cfg.port = listen_port;
    ui_cfg.default_timeout_ms = 33;

    srr_udp_endpoint_t *ui_srv = srr_udp_server_create(listen_port, &ui_cfg);
    if (!ui_srv) {
        fprintf(stderr, "sid_console: failed to bind SRR UDP port %u\n", (unsigned)listen_port);
        if (sid_ep) srr_udp_close(sid_ep);
        return 1;
    }

    ui_srr_transport_t ui_tr = { ui_srv, NULL, 0 };
    lux_srr_ctx_t ui_srr = { &ui_tr, LUX_SRR_SVC_UI, ui_srr_tx, ui_srr_rx };
    lux_bus_t ui_bus;
    lux_bus_bind_srr(&ui_bus, &ui_srr);

    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("listening on srr_udp :%u svc=0x%04X (%zu regions)\n",
           (unsigned)listen_port, LUX_SRR_SVC_UI, REGION_COUNT);

    uint8_t rx_buf[256];

    for (;;) {
        if (watch_stdin && parent_stdin_closed()) {
            break;
        }
        size_t rlen = 0;
        if (ui_bus.poll_frame(ui_bus.ctx, rx_buf, sizeof(rx_buf), &rlen) == 0 &&
            rlen >= LUX_INPUT_WIRE_SIZE) {
            lux_input_t in;
            if (lux_read_input(rx_buf, rlen, &in) == 0) {
                uint8_t before[SRR_SID_NUM_REGS];
                memcpy(before, sid_regs, SRR_SID_NUM_REGS);
                handle_input(&in);
                if (memcmp(before, sid_regs, SRR_SID_NUM_REGS) != 0) {
                    pulse_sid_if_changed();
                }
            }
        } else if (ui_tr.peer) {
            if (flow_state.in_flight && ++in_flight_ticks >= 15) {
                /* Recover if a UDP ACK packet was lost or a client disconnected */
                lux_flow_on_ack(&flow_state);
                in_flight_ticks = 0;
            }
            if (++telem_age_ticks >= 90 && ++sid_probe_ticks >= 45) {
                sid_probe_ticks = 0;
                has_live_scope = 0;
                probe_sid_status();
            } else if (sid_backend != 0 && active_note < 0 && grab_region_id == 0 && ++sid_probe_ticks >= 20) {
                sid_probe_ticks = 0;
                probe_sid_status();
            }
            if (active_note >= 0) {
                /* Animate SID scope (and advance C64 chord arpeggio if enabled) */
                scope_phase = (uint16_t)((scope_phase + 19u) & 0xFFu);
                mark_dirty(ID_SCOPE);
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
                    mark_dirty(ID_HEXGRID);
                }
            }
        }

        if (ui_tr.peer) {
            flush_dirty_bus(&ui_bus);
        }
    }

    if (ui_tr.peer) srr_udp_peer_free(ui_tr.peer);
    srr_udp_close(ui_srv);
    if (sid_ep) srr_udp_close(sid_ep);
    return 0;
}
