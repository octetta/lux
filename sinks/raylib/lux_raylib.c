/*
 * lux_raylib — Minimal standalone native raylib display sink for any lux engine.
 *
 * Connects over srr_udp to a lux engine (default 127.0.0.1:9100, svc 0x0060),
 * decodes LUX_DIR_DRAW batches onto a persistent 640x360 RenderTexture2D, and
 * forwards mouse/wheel/key events as 12-byte LUX_DIR_INPUT photons.
 */

#include "lux/lux.h"
#include "lux/lux_srr.h"
#include "srr/srr_udp.h"
#include "raylib.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static Color PAL[16] = {
    {0x11,0x13,0x17,255}, {0xf4,0xf1,0xde,255}, {0xe0,0x7a,0x5f,255}, {0x81,0xb2,0x9a,255},
    {0xf2,0xcc,0x8f,255}, {0x3d,0x40,0x5b,255}, {0x5f,0xa8,0xd3,255}, {0xbc,0x47,0x49,255},
    {0x2b,0x2d,0x42,255}, {0x8d,0x99,0xae,255}, {0xed,0xf2,0xf4,255}, {0xff,0xb7,0x03,255},
    {0x06,0xd6,0xa0,255}, {0x11,0x8a,0xb2,255}, {0xef,0x47,0x6f,255}, {0x07,0x3b,0x4c,255}
};

static int16_t rd_i16(const uint8_t *p) { return (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8)); }
static uint16_t rd_u16(const uint8_t *p) { return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8)); }

static void send_in(srr_udp_endpoint_t *ep, uint8_t type, int16_t x, int16_t y, uint16_t code) {
    uint8_t pkt[LUX_INPUT_WIRE_SIZE];
    lux_input_t in = { LUX_DIR_INPUT, type, 0, x, y, code, 0 };
    lux_write_input(pkt, sizeof(pkt), &in);
    srr_udp_pulse(ep, LUX_SRR_SVC_UI, LUX_SRR_OP_INPUT, pkt, sizeof(pkt));
}

static void exec_batch(const uint8_t *ops, size_t len) {
    size_t p = 0;
    while (p < len) {
        uint8_t op = ops[p++];
        switch (op) {
            case LUX_OP_FILL_RECT:
                if (p + 9 > len) return;
                DrawRectangle(rd_i16(ops + p + 1), rd_i16(ops + p + 3),
                              rd_i16(ops + p + 5), rd_i16(ops + p + 7), PAL[ops[p] & 15]);
                p += 9;
                break;
            case LUX_OP_STROKE_RECT:
                if (p + 9 > len) return;
                DrawRectangleLines(rd_i16(ops + p + 1), rd_i16(ops + p + 3),
                                   rd_i16(ops + p + 5), rd_i16(ops + p + 7), PAL[ops[p] & 15]);
                p += 9;
                break;
            case LUX_OP_LINE:
                if (p + 9 > len) return;
                DrawLine(rd_i16(ops + p + 1), rd_i16(ops + p + 3),
                         rd_i16(ops + p + 5), rd_i16(ops + p + 7), PAL[ops[p] & 15]);
                p += 9;
                break;
            case LUX_OP_POLYLINE: {
                if (p + 2 > len) return;
                Color c = PAL[ops[p] & 15];
                uint8_t n = ops[p + 1];
                p += 2;
                if (p + (size_t)n * 4 > len) return;
                for (uint8_t i = 1; i < n; i++) {
                    DrawLine(rd_i16(ops + p + (i - 1) * 4), rd_i16(ops + p + (i - 1) * 4 + 2),
                             rd_i16(ops + p + i * 4), rd_i16(ops + p + i * 4 + 2), c);
                }
                p += (size_t)n * 4;
                break;
            }
            case LUX_OP_CIRCLE:
                if (p + 8 > len) return;
                if (ops[p + 1]) DrawCircle(rd_i16(ops + p + 2), rd_i16(ops + p + 4), rd_u16(ops + p + 6), PAL[ops[p] & 15]);
                else DrawCircleLines(rd_i16(ops + p + 2), rd_i16(ops + p + 4), rd_u16(ops + p + 6), PAL[ops[p] & 15]);
                p += 8;
                break;
            case LUX_OP_TEXT: {
                if (p + 8 > len) return;
                uint8_t fg = ops[p] & 15, bg = ops[p + 1], sc = ops[p + 2] ? ops[p + 2] : 1;
                int16_t tx = rd_i16(ops + p + 3), ty = rd_i16(ops + p + 5);
                uint8_t slen = ops[p + 7];
                p += 8;
                if (p + slen > len) return;
                char buf[256];
                for (uint8_t i = 0; i < slen; i++) buf[i] = (char)ops[p + i];
                buf[slen] = '\0';
                if (bg != 0xFF) DrawRectangle(tx, ty, (int)slen * 6 * sc, 8 * sc, PAL[bg & 15]);
                DrawText(buf, tx, ty, 8 * sc, PAL[fg]);
                p += slen;
                break;
            }
            case LUX_OP_BITMAP_1BPP: {
                if (p + 8 > len) return;
                Color fg = PAL[ops[p] & 15];
                uint8_t bg = ops[p + 1], bw = ops[p + 6], bh = ops[p + 7];
                int16_t bx = rd_i16(ops + p + 2), by = rd_i16(ops + p + 4);
                size_t bytes = ((size_t)bw * bh + 7u) / 8u;
                p += 8;
                if (p + bytes > len) return;
                for (int y = 0; y < bh; y++) {
                    for (int x = 0; x < bw; x++) {
                        int bit = y * bw + x;
                        if ((ops[p + (bit >> 3)] >> (7 - (bit & 7))) & 1) DrawPixel(bx + x, by + y, fg);
                        else if (bg != 0xFF) DrawPixel(bx + x, by + y, PAL[bg & 15]);
                    }
                }
                p += bytes;
                break;
            }
            case LUX_OP_HBAR:
            case LUX_OP_VBAR: {
                if (p + 12 > len) return;
                Color fg = PAL[ops[p] & 15], bg = PAL[ops[p + 1] & 15];
                int16_t x = rd_i16(ops + p + 2), y = rd_i16(ops + p + 4);
                int16_t w = rd_i16(ops + p + 6), h = rd_i16(ops + p + 8);
                uint16_t val = rd_u16(ops + p + 10);
                DrawRectangle(x, y, w, h, bg);
                if (op == LUX_OP_HBAR) DrawRectangle(x, y, (w * val) / 65535, h, fg);
                else { int fh = (h * val) / 65535; DrawRectangle(x, y + h - fh, w, fh, fg); }
                p += 12;
                break;
            }
            case LUX_OP_PALETTE:
                if (p + 4 > len) return;
                PAL[ops[p] & 15] = (Color){ ops[p + 1], ops[p + 2], ops[p + 3], 255 };
                p += 4;
                break;
            case LUX_OP_BLIT_REGION:
                if (p + 12 > len) return;
                p += 12; /* Handled when double-buffered */
                break;
            default:
                return;
        }
    }
}

int main(int argc, char **argv) {
    uint16_t port = (argc > 1) ? (uint16_t)atoi(argv[1]) : 9100u;
    srr_udp_config_t cfg;
    srr_udp_default_config(&cfg);
    srr_udp_endpoint_t *ep = srr_udp_client_create("127.0.0.1", port, &cfg);
    if (!ep) return 1;

    InitWindow(960, 540, "lux — raylib sink");
    SetTargetFPS(60);
    RenderTexture2D rt = LoadRenderTexture(640, 360);
    BeginTextureMode(rt);
    ClearBackground(PAL[0]);
    EndTextureMode();
    send_in(ep, LUX_IN_EXPOSE, 0, 0, 0);

    uint8_t rx[2048];
    srr_wire_header_t hdr;
    size_t rlen = 0;

    while (!WindowShouldClose()) {
        int16_t mx = (int16_t)(GetMouseX() * 640 / GetScreenWidth());
        int16_t my = (int16_t)(GetMouseY() * 360 / GetScreenHeight());
        if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT))  send_in(ep, LUX_IN_POINTER_DOWN, mx, my, 1);
        if (IsMouseButtonDown(MOUSE_BUTTON_LEFT))     send_in(ep, LUX_IN_POINTER_MOVE, mx, my, 1);
        if (IsMouseButtonReleased(MOUSE_BUTTON_LEFT)) send_in(ep, LUX_IN_POINTER_UP,   mx, my, 0);
        float wh = GetMouseWheelMove();
        if (wh != 0.0f) send_in(ep, LUX_IN_POINTER_DOWN, mx, my, wh > 0.0f ? 64 : 65);

        BeginTextureMode(rt);
        while (srr_udp_client_poll(ep, &hdr, rx, sizeof(rx), &rlen, 0) == 0) {
            if (hdr.service_id != LUX_SRR_SVC_UI || hdr.operation_id != LUX_SRR_OP_DRAW) continue;
            size_t off = 0;
            int need_ack = 0;
            while (off + LUX_BATCH_HDR_SIZE <= rlen) {
                lux_draw_batch_t b;
                if (lux_read_batch_hdr(rx + off, rlen - off, &b) != 0) break;
                off += LUX_BATCH_HDR_SIZE;
                if (off + b.byte_len > rlen) break;
                BeginScissorMode(b.clip_x, b.clip_y, b.clip_w, b.clip_h);
                exec_batch(rx + off, b.byte_len);
                EndScissorMode();
                if (b.flags & LUX_DRAW_FLUSH) need_ack = 1;
                off += b.byte_len;
            }
            if (need_ack) send_in(ep, LUX_IN_ACK, 0, 0, 0);
        }
        EndTextureMode();

        BeginDrawing();
        DrawTexturePro(rt.texture, (Rectangle){0, 0, 640, -360},
                       (Rectangle){0, 0, (float)GetScreenWidth(), (float)GetScreenHeight()},
                       (Vector2){0, 0}, 0.0f, WHITE);
        EndDrawing();
    }

    UnloadRenderTexture(rt);
    CloseWindow();
    srr_udp_close(ep);
    return 0;
}
