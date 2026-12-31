// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 gfgerard and the Gyro4All contributors
// Additional permissions under GNU GPL version 3 section 7: see COPYING.md

// Zero-hook standalone owned Win32 layered overlay window (Gyro4AllOverlayWindow).
// Renders ImDrawData on CPU into a 32-bit premultiplied BGRA DIB section and presents it via
// UpdateLayeredWindow(ULW_ALPHA) on its own Win32 message thread. Zero graphics API hooks.
#include "panel.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace g4a::window {
namespace {

constexpr wchar_t kClassName[] = L"Gyro4AllOverlayWindow";
constexpr UINT kMsgSubmit = WM_APP + 1;
constexpr UINT kMsgHide = WM_APP + 2;
constexpr UINT kMsgSetOwner = WM_APP + 3;
constexpr UINT kMsgDestroy = WM_APP + 4;
constexpr UINT_PTR kHeartbeatTimer = 1;

CRITICAL_SECTION g_cs;
struct CsInit {
    CsInit() { InitializeCriticalSection(&g_cs); }
} g_cs_init;

struct ScopedCs {
    ScopedCs() { EnterCriticalSection(&g_cs); }
    ~ScopedCs() { LeaveCriticalSection(&g_cs); }
};

struct SnapVert {
    float x, y, u, v;
    uint32_t col;
};

struct SnapCmd {
    float clip[4];
    uint32_t elem_count;
    uint32_t idx_offset;
    uint32_t vtx_offset;
    uint32_t tex_id;
};

struct FrameSnapshot {
    uint64_t seq = 0;
    bool visible = false;
    float display_pos[2]{0, 0};
    float display_size[2]{0, 0};
    float fb_scale[2]{1, 1};
    std::vector<SnapCmd> cmds;
    std::vector<SnapVert> verts;
    std::vector<uint16_t> indices;
    uint32_t tex_w = 0, tex_h = 0;
    uint64_t tex_rev = 0;
};

// Shared state guarded by g_cs (except atomics).
std::atomic<HWND> g_overlay_hwnd{nullptr};
std::atomic<HWND> g_game_hwnd{nullptr};
std::atomic<bool> g_ready{false};
std::atomic<bool> g_running{false};
HANDLE g_thread = nullptr;
HANDLE g_started_event = nullptr;
DWORD g_thread_id = 0;

FrameSnapshot g_pending;
std::vector<uint8_t> g_atlas_rgba;  // RGBA32 CPU copy of font atlas
uint32_t g_atlas_w = 0, g_atlas_h = 0;
uint64_t g_atlas_rev = 0;
bool g_atlas_logged_too_big = false;

// Window-thread-only DIB state.
HDC g_mem_dc = nullptr;
HBITMAP g_dib = nullptr;
HGDIOBJ g_old_bmp = nullptr;
uint32_t* g_pixels = nullptr;
int g_dib_w = 0, g_dib_h = 0;
uint64_t g_rendered_seq = 0;
std::vector<uint8_t> g_local_atlas;
uint32_t g_local_atlas_w = 0, g_local_atlas_h = 0;
uint64_t g_local_atlas_rev = 0;
RECT g_prev_dirty{0, 0, 0, 0};

constexpr uint32_t kMaxAtlasDim = 4096u;

void destroy_dib() {
    if (g_mem_dc && g_old_bmp) SelectObject(g_mem_dc, g_old_bmp);
    g_old_bmp = nullptr;
    if (g_dib) DeleteObject(g_dib);
    g_dib = nullptr;
    if (g_mem_dc) DeleteDC(g_mem_dc);
    g_mem_dc = nullptr;
    g_pixels = nullptr;
    g_dib_w = 0;
    g_dib_h = 0;
    g_prev_dirty = {0, 0, 0, 0};
}

bool ensure_dib(int w, int h) {
    if (w <= 0 || h <= 0) return false;
    if (g_dib && g_dib_w == w && g_dib_h == h) return true;
    destroy_dib();
    HDC screen = GetDC(nullptr);
    g_mem_dc = CreateCompatibleDC(screen);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;  // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    g_dib = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!g_mem_dc || !g_dib || !bits) {
        destroy_dib();
        return false;
    }
    g_old_bmp = SelectObject(g_mem_dc, g_dib);
    g_pixels = static_cast<uint32_t*>(bits);
    g_dib_w = w;
    g_dib_h = h;
    std::memset(g_pixels, 0, size_t(w) * size_t(h) * 4u);
    g_prev_dirty = {0, 0, w, h};
    return true;
}

inline void sample_bilinear(const uint8_t* tex, int tw, int th, float u, float v, uint32_t& out_r, uint32_t& out_g,
                            uint32_t& out_b, uint32_t& out_a) {
    if (!tex || tw <= 0 || th <= 0) {
        out_r = out_g = out_b = out_a = 255;
        return;
    }
    const float fx = std::clamp(u, 0.0f, 1.0f) * float(tw) - 0.5f;
    const float fy = std::clamp(v, 0.0f, 1.0f) * float(th) - 0.5f;
    const int x0 = std::clamp(int(std::floor(fx)), 0, tw - 1);
    const int y0 = std::clamp(int(std::floor(fy)), 0, th - 1);
    const int x1 = std::min(x0 + 1, tw - 1);
    const int y1 = std::min(y0 + 1, th - 1);
    const float tx = std::clamp(fx - float(x0), 0.0f, 1.0f);
    const float ty = std::clamp(fy - float(y0), 0.0f, 1.0f);

    const uint32_t wx1 = uint32_t(tx * 256.0f + 0.5f);
    const uint32_t wy1 = uint32_t(ty * 256.0f + 0.5f);
    const uint32_t wx0 = 256u - wx1;
    const uint32_t wy0 = 256u - wy1;

    const uint8_t* p00 = tex + (size_t(y0) * size_t(tw) + size_t(x0)) * 4u;
    const uint8_t* p10 = tex + (size_t(y0) * size_t(tw) + size_t(x1)) * 4u;
    const uint8_t* p01 = tex + (size_t(y1) * size_t(tw) + size_t(x0)) * 4u;
    const uint8_t* p11 = tex + (size_t(y1) * size_t(tw) + size_t(x1)) * 4u;

    const uint32_t w00 = wx0 * wy0;
    const uint32_t w10 = wx1 * wy0;
    const uint32_t w01 = wx0 * wy1;
    const uint32_t w11 = wx1 * wy1;

    out_r = (p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11 + 32768u) >> 16;
    out_g = (p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11 + 32768u) >> 16;
    out_b = (p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11 + 32768u) >> 16;
    out_a = (p00[3] * w00 + p10[3] * w10 + p01[3] * w01 + p11[3] * w11 + 32768u) >> 16;
}

inline void blend_premul_bgra(uint32_t& dst, uint32_t sr, uint32_t sg, uint32_t sb, uint32_t sa) {
    if (sa == 0) return;
    if (sa >= 255) {
        dst = (255u << 24) | (sr << 16) | (sg << 8) | sb;
        return;
    }
    const uint32_t da = (dst >> 24) & 0xFFu;
    const uint32_t dr = (dst >> 16) & 0xFFu;
    const uint32_t dg = (dst >> 8) & 0xFFu;
    const uint32_t db = dst & 0xFFu;
    const uint32_t inv_a = 255u - sa;
    const uint32_t out_r = std::min(255u, (sr * sa + dr * inv_a + 127u) / 255u);
    const uint32_t out_g = std::min(255u, (sg * sa + dg * inv_a + 127u) / 255u);
    const uint32_t out_b = std::min(255u, (sb * sa + db * inv_a + 127u) / 255u);
    const uint32_t out_a = std::min(255u, sa + (da * inv_a + 127u) / 255u);
    dst = (out_a << 24) | (out_r << 16) | (out_g << 8) | out_b;
}

inline float edge_fn(float ax, float ay, float bx, float by, float px, float py) {
    return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
}

void rasterize_triangle(uint32_t* pixels, int dst_w, int dst_h, const uint8_t* tex, int tex_w, int tex_h,
                        int cx0, int cy0, int cx1, int cy1, const SnapVert& v0, const SnapVert& v1, const SnapVert& v2,
                        float ox, float oy, float sx, float sy) {
    const float x0 = (v0.x - ox) * sx, y0 = (v0.y - oy) * sy;
    const float x1 = (v1.x - ox) * sx, y1 = (v1.y - oy) * sy;
    const float x2 = (v2.x - ox) * sx, y2 = (v2.y - oy) * sy;

    const float area = edge_fn(x0, y0, x1, y1, x2, y2);
    if (std::fabs(area) < 1e-4f) return;

    const int min_x = std::max(cx0, int(std::floor(std::min({x0, x1, x2}))));
    const int max_x = std::min(cx1, int(std::ceil(std::max({x0, x1, x2}))));
    const int min_y = std::max(cy0, int(std::floor(std::min({y0, y1, y2}))));
    const int max_y = std::min(cy1, int(std::ceil(std::max({y0, y1, y2}))));
    if (min_x >= max_x || min_y >= max_y) return;

    const float inv_area = 1.0f / area;
    const bool ccw = area > 0.0f;
    const float sign = ccw ? 1.0f : -1.0f;

    // Normalized edge steps (scaled by sign * inv_area = 1 / |area| so inside <=> w0,w1,w2 >= 0).
    const float k = sign * inv_area;
    const float dx0 = (y2 - y1) * k, dy0 = (x1 - x2) * k;
    const float dx1 = (y0 - y2) * k, dy1 = (x2 - x0) * k;
    const float dx2 = (y1 - y0) * k, dy2 = (x0 - x1) * k;

    const float sx0 = float(min_x) + 0.5f;
    const float sy0 = float(min_y) + 0.5f;
    float w0_row = edge_fn(x1, y1, x2, y2, sx0, sy0) * k;
    float w1_row = edge_fn(x2, y2, x0, y0, sx0, sy0) * k;
    float w2_row = edge_fn(x0, y0, x1, y1, sx0, sy0) * k;

    // ImGui packed ABGR colors.
    const float r0 = float(v0.col & 0xFFu), g0 = float((v0.col >> 8) & 0xFFu);
    const float b0 = float((v0.col >> 16) & 0xFFu), a0 = float((v0.col >> 24) & 0xFFu);
    const float r1 = float(v1.col & 0xFFu), g1 = float((v1.col >> 8) & 0xFFu);
    const float b1 = float((v1.col >> 16) & 0xFFu), a1 = float((v1.col >> 24) & 0xFFu);
    const float r2 = float(v2.col & 0xFFu), g2 = float((v2.col >> 8) & 0xFFu);
    const float b2 = float((v2.col >> 16) & 0xFFu), a2 = float((v2.col >> 24) & 0xFFu);

    const bool flat_col = (v0.col == v1.col && v1.col == v2.col);
    const bool flat_uv = (std::fabs(v0.u - v1.u) < 1e-6f && std::fabs(v1.u - v2.u) < 1e-6f &&
                          std::fabs(v0.v - v1.v) < 1e-6f && std::fabs(v1.v - v2.v) < 1e-6f);

    uint32_t flat_tr = 255, flat_tg = 255, flat_tb = 255, flat_ta = 255;
    if (flat_uv) sample_bilinear(tex, tex_w, tex_h, v0.u, v0.v, flat_tr, flat_tg, flat_tb, flat_ta);

    const uint32_t fr = uint32_t(r0), fg = uint32_t(g0), fb = uint32_t(b0), fa = uint32_t(a0);
    const uint32_t fsr = (fr * flat_tr + 127u) / 255u;
    const uint32_t fsg = (fg * flat_tg + 127u) / 255u;
    const uint32_t fsb = (fb * flat_tb + 127u) / 255u;
    const uint32_t fsa = (fa * flat_ta + 127u) / 255u;

    for (int py = min_y; py < max_y; ++py) {
        uint32_t* row = pixels + size_t(py) * size_t(dst_w);
        float w0 = w0_row, w1 = w1_row, w2 = w2_row;
        for (int px = min_x; px < max_x; ++px) {
            if (w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) {
                if (flat_col && flat_uv) {
                    blend_premul_bgra(row[px], fsr, fsg, fsb, fsa);
                } else {
                    const uint32_t vr = flat_col ? fr : uint32_t(std::clamp(w0 * r0 + w1 * r1 + w2 * r2, 0.0f, 255.0f));
                    const uint32_t vg = flat_col ? fg : uint32_t(std::clamp(w0 * g0 + w1 * g1 + w2 * g2, 0.0f, 255.0f));
                    const uint32_t vb = flat_col ? fb : uint32_t(std::clamp(w0 * b0 + w1 * b1 + w2 * b2, 0.0f, 255.0f));
                    const uint32_t va = flat_col ? fa : uint32_t(std::clamp(w0 * a0 + w1 * a1 + w2 * a2, 0.0f, 255.0f));
                    uint32_t tr = flat_tr, tg = flat_tg, tb = flat_tb, ta = flat_ta;
                    if (!flat_uv) {
                        const float u = w0 * v0.u + w1 * v1.u + w2 * v2.u;
                        const float v = w0 * v0.v + w1 * v1.v + w2 * v2.v;
                        sample_bilinear(tex, tex_w, tex_h, u, v, tr, tg, tb, ta);
                    }
                    const uint32_t sr = (vr * tr + 127u) / 255u;
                    const uint32_t sg = (vg * tg + 127u) / 255u;
                    const uint32_t sb = (vb * tb + 127u) / 255u;
                    const uint32_t sa = (va * ta + 127u) / 255u;
                    blend_premul_bgra(row[px], sr, sg, sb, sa);
                }
            }
            w0 += dx0;
            w1 += dx1;
            w2 += dx2;
        }
        w0_row += dy0;
        w1_row += dy1;
        w2_row += dy2;
    }
    (void)dst_h;
}

void clear_rect(int x0, int y0, int x1, int y1) {
    if (!g_pixels) return;
    x0 = std::clamp(x0, 0, g_dib_w);
    y0 = std::clamp(y0, 0, g_dib_h);
    x1 = std::clamp(x1, 0, g_dib_w);
    y1 = std::clamp(y1, 0, g_dib_h);
    if (x0 >= x1 || y0 >= y1) return;
    const size_t bytes = size_t(x1 - x0) * 4u;
    for (int y = y0; y < y1; ++y) std::memset(g_pixels + size_t(y) * size_t(g_dib_w) + size_t(x0), 0, bytes);
}

void render_and_present(HWND hwnd) {
    FrameSnapshot snap;
    bool copy_atlas = false;
    {
        ScopedCs lock;
        if (!g_pending.visible) {
            if (IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_HIDE);
            return;
        }
        if (g_pending.seq == g_rendered_seq) return;
        snap = g_pending;
        g_rendered_seq = snap.seq;
        if (g_atlas_rev != g_local_atlas_rev && !g_atlas_rgba.empty()) {
            copy_atlas = true;
            g_local_atlas = g_atlas_rgba;
            g_local_atlas_w = g_atlas_w;
            g_local_atlas_h = g_atlas_h;
            g_local_atlas_rev = g_atlas_rev;
        }
    }
    (void)copy_atlas;

    HWND game = g_game_hwnd.load();
    if (!game || !IsWindow(game) || IsIconic(game)) {
        if (IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_HIDE);
        return;
    }

    RECT client{};
    if (!GetClientRect(game, &client)) return;
    const int cw = client.right - client.left;
    const int ch = client.bottom - client.top;
    if (cw <= 0 || ch <= 0) return;

    POINT origin{0, 0};
    ClientToScreen(game, &origin);

    if (!ensure_dib(cw, ch)) return;

    // Clear only the rectangle drawn in the previous frame.
    clear_rect(g_prev_dirty.left, g_prev_dirty.top, g_prev_dirty.right, g_prev_dirty.bottom);

    const float ox = snap.display_pos[0];
    const float oy = snap.display_pos[1];
    const float sx = (snap.display_size[0] > 0.0f) ? float(cw) / snap.display_size[0] : 1.0f;
    const float sy = (snap.display_size[1] > 0.0f) ? float(ch) / snap.display_size[1] : 1.0f;

    int dirty_l = cw, dirty_t = ch, dirty_r = 0, dirty_b = 0;
    const uint8_t* tex = g_local_atlas.empty() ? nullptr : g_local_atlas.data();
    const int tw = int(g_local_atlas_w);
    const int th = int(g_local_atlas_h);

    for (const SnapCmd& cmd : snap.cmds) {
        const int cx0 = std::max(0, int(std::floor((cmd.clip[0] - ox) * sx)));
        const int cy0 = std::max(0, int(std::floor((cmd.clip[1] - oy) * sy)));
        const int cx1 = std::min(cw, int(std::ceil((cmd.clip[2] - ox) * sx)));
        const int cy1 = std::min(ch, int(std::ceil((cmd.clip[3] - oy) * sy)));
        if (cx0 >= cx1 || cy0 >= cy1) continue;
        dirty_l = std::min(dirty_l, cx0);
        dirty_t = std::min(dirty_t, cy0);
        dirty_r = std::max(dirty_r, cx1);
        dirty_b = std::max(dirty_b, cy1);

        const uint32_t end = cmd.idx_offset + cmd.elem_count;
        for (uint32_t i = cmd.idx_offset; i + 2 < end && i + 2 < snap.indices.size(); i += 3) {
            const uint32_t i0 = cmd.vtx_offset + snap.indices[i + 0];
            const uint32_t i1 = cmd.vtx_offset + snap.indices[i + 1];
            const uint32_t i2 = cmd.vtx_offset + snap.indices[i + 2];
            if (i0 >= snap.verts.size() || i1 >= snap.verts.size() || i2 >= snap.verts.size()) continue;
            rasterize_triangle(g_pixels, cw, ch, tex, tw, th, cx0, cy0, cx1, cy1,
                               snap.verts[i0], snap.verts[i1], snap.verts[i2], ox, oy, sx, sy);
        }
    }

    if (dirty_r > dirty_l && dirty_b > dirty_t)
        g_prev_dirty = {dirty_l, dirty_t, dirty_r, dirty_b};
    else
        g_prev_dirty = {0, 0, 0, 0};

    SIZE sz{cw, ch};
    POINT src{0, 0};
    BLENDFUNCTION blend{};
    blend.BlendOp = AC_SRC_OVER;
    blend.SourceConstantAlpha = 255;
    blend.AlphaFormat = AC_SRC_ALPHA;

    HDC screen_dc = GetDC(nullptr);
    UpdateLayeredWindow(hwnd, screen_dc, &origin, &sz, g_mem_dc, &src, 0, &blend, ULW_ALPHA);
    ReleaseDC(nullptr, screen_dc);

    if (!IsWindowVisible(hwnd)) {
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        SetForegroundWindow(hwnd);
        SetFocus(hwnd);
    }
    present_seen();
}

void do_hide(HWND hwnd) {
    const bool had_focus = (GetForegroundWindow() == hwnd || GetFocus() == hwnd);
    if (IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_HIDE);
    if (had_focus) {
        HWND game = g_game_hwnd.load();
        if (game && IsWindow(game)) SetForegroundWindow(game);
    }
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case kMsgSubmit:
            render_and_present(hwnd);
            return 0;
        case kMsgHide:
            do_hide(hwnd);
            return 0;
        case kMsgSetOwner: {
            HWND game = reinterpret_cast<HWND>(wp);
            if (game && IsWindow(game)) SetWindowLongPtrW(hwnd, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(game));
            return 0;
        }
        case kMsgDestroy:
            DestroyWindow(hwnd);
            return 0;
        case WM_TIMER:
            if (wp == kHeartbeatTimer && g_ready.load()) present_seen();
            return 0;
        case WM_NCHITTEST:
            return HTCLIENT;
        case WM_SYSCOMMAND:
            // Prevent F10 / Alt from activating an invisible system menu loop on the overlay window.
            if ((wp & 0xFFF0) == SC_KEYMENU) return 0;
            break;
        case WM_CLOSE:
            window_message_from_overlay(hwnd, WM_KEYDOWN, VK_ESCAPE, 1);
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd, kHeartbeatTimer);
            destroy_dib();
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }

    const bool forward = (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) ||
                         (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) ||
                         msg == WM_CHAR || msg == WM_SYSCHAR ||
                         msg == WM_IME_CHAR || msg == WM_IME_COMPOSITION ||
                         msg == WM_SETFOCUS || msg == WM_KILLFOCUS ||
                         msg == WM_ACTIVATE || msg == WM_MOUSELEAVE;
    if (forward) {
        window_message_from_overlay(hwnd, msg, wp, lp);
        if ((msg >= WM_KEYFIRST && msg <= WM_KEYLAST) || msg == WM_CHAR || msg == WM_SYSCHAR) return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

DWORD WINAPI thread_main(void*) {
    g_thread_id = GetCurrentThreadId();
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    HWND game = g_game_hwnd.load();
    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED, kClassName, L"Gyro4All Overlay",
                                WS_POPUP, 0, 0, 64, 64, game && IsWindow(game) ? game : nullptr, nullptr, inst, nullptr);
    if (!hwnd) {
        log("window: CreateWindowExW failed (error %lu)", static_cast<unsigned long>(GetLastError()));
        SetEvent(g_started_event);
        return 0;
    }
    g_overlay_hwnd = hwnd;
    g_ready = true;
    SetTimer(hwnd, kHeartbeatTimer, 100, nullptr);
    present_seen();
    log("window: standalone layered overlay window ready (%p)", static_cast<void*>(hwnd));
    SetEvent(g_started_event);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_ready = false;
    g_overlay_hwnd = nullptr;
    destroy_dib();
    UnregisterClassW(kClassName, inst);
    return 0;
}

void update_atlas_locked(ImTextureData* tex) {
    if (!tex) return;
    if (tex->Status == ImTextureStatus_WantDestroy) {
        tex->SetTexID(ImTextureID_Invalid);
        tex->SetStatus(ImTextureStatus_Destroyed);
        return;
    }
    if (tex->Status != ImTextureStatus_WantCreate && tex->Status != ImTextureStatus_WantUpdates) return;
    if (!tex->Pixels || tex->Width <= 0 || tex->Height <= 0) return;
    if (tex->Format != ImTextureFormat_RGBA32 && tex->Format != ImTextureFormat_Alpha8) return;

    const uint32_t w = uint32_t(tex->Width);
    const uint32_t h = uint32_t(tex->Height);
    if (w > kMaxAtlasDim || h > kMaxAtlasDim) {
        if (!g_atlas_logged_too_big) {
            g_atlas_logged_too_big = true;
            log("window: texture %ux%u exceeds max %ux%u; skipped", w, h, kMaxAtlasDim, kMaxAtlasDim);
        }
        return;
    }

    const size_t total = size_t(w) * size_t(h) * 4u;
    const bool full = tex->Status == ImTextureStatus_WantCreate || w != g_atlas_w || h != g_atlas_h ||
                      g_atlas_rgba.size() != total || tex->Updates.Size == 0;
    if (full) {
        g_atlas_rgba.resize(total);
        if (tex->Format == ImTextureFormat_RGBA32) {
            std::memcpy(g_atlas_rgba.data(), tex->Pixels, total);
        } else {
            const auto* src = static_cast<const uint8_t*>(tex->Pixels);
            const size_t count = size_t(w) * size_t(h);
            for (size_t i = 0; i < count; ++i) {
                g_atlas_rgba[i * 4 + 0] = 255;
                g_atlas_rgba[i * 4 + 1] = 255;
                g_atlas_rgba[i * 4 + 2] = 255;
                g_atlas_rgba[i * 4 + 3] = src[i];
            }
        }
        g_atlas_w = w;
        g_atlas_h = h;
    } else {
        for (const ImTextureRect& r : tex->Updates) {
            if (r.w == 0 || r.h == 0) continue;
            const uint32_t x0 = std::min<uint32_t>(r.x, w);
            const uint32_t y0 = std::min<uint32_t>(r.y, h);
            const uint32_t x1 = std::min<uint32_t>(x0 + r.w, w);
            const uint32_t y1 = std::min<uint32_t>(y0 + r.h, h);
            for (uint32_t y = y0; y < y1; ++y) {
                uint8_t* dst = g_atlas_rgba.data() + (size_t(y) * size_t(w) + size_t(x0)) * 4u;
                if (tex->Format == ImTextureFormat_RGBA32) {
                    const auto* src = static_cast<const uint8_t*>(tex->Pixels) + (size_t(y) * size_t(w) + size_t(x0)) * 4u;
                    std::memcpy(dst, src, size_t(x1 - x0) * 4u);
                } else {
                    const auto* src = static_cast<const uint8_t*>(tex->Pixels) + (size_t(y) * size_t(w) + size_t(x0));
                    for (uint32_t i = 0; i < x1 - x0; ++i) {
                        dst[i * 4 + 0] = 255;
                        dst[i * 4 + 1] = 255;
                        dst[i * 4 + 2] = 255;
                        dst[i * 4 + 3] = src[i];
                    }
                }
            }
        }
    }
    ++g_atlas_rev;
    tex->SetTexID(static_cast<ImTextureID>(1));
    tex->SetStatus(ImTextureStatus_OK);
}

}  // namespace

bool init(HWND game_hwnd) {
    if (g_ready.load()) {
        set_game_window(game_hwnd);
        return true;
    }
    if (g_running.exchange(true)) return g_ready.load();

    g_game_hwnd = game_hwnd;
    g_started_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_started_event) {
        g_running = false;
        return false;
    }
    g_thread = CreateThread(nullptr, 0, &thread_main, nullptr, 0, &g_thread_id);
    if (!g_thread) {
        CloseHandle(g_started_event);
        g_started_event = nullptr;
        g_running = false;
        return false;
    }
    WaitForSingleObject(g_started_event, 3000);
    CloseHandle(g_started_event);
    g_started_event = nullptr;
    if (!g_ready.load()) {
        g_running = false;
        CloseHandle(g_thread);
        g_thread = nullptr;
        g_thread_id = 0;
        return false;
    }
    return true;
}

void shutdown() {
    if (!g_running.exchange(false)) return;
    HWND hwnd = g_overlay_hwnd.load();
    if (hwnd && IsWindow(hwnd)) PostMessageW(hwnd, kMsgDestroy, 0, 0);
    if (g_thread_id) PostThreadMessageW(g_thread_id, WM_QUIT, 0, 0);
    if (g_thread) {
        WaitForSingleObject(g_thread, 2000);
        CloseHandle(g_thread);
        g_thread = nullptr;
    }
    g_thread_id = 0;
    g_ready = false;
    g_overlay_hwnd = nullptr;
}

bool ready() { return g_ready.load(); }

void set_game_window(HWND game_hwnd) {
    g_game_hwnd = game_hwnd;
    HWND hwnd = g_overlay_hwnd.load();
    if (hwnd && IsWindow(hwnd)) PostMessageW(hwnd, kMsgSetOwner, reinterpret_cast<WPARAM>(game_hwnd), 0);
}

HWND overlay_hwnd() { return g_overlay_hwnd.load(); }

void submit(ImDrawData* data) {
    HWND hwnd = g_overlay_hwnd.load();
    if (!hwnd || !g_ready.load()) return;
    if (!data || !data->Valid || data->TotalVtxCount == 0 || data->CmdListsCount == 0) {
        hide();
        return;
    }
    {
        ScopedCs lock;
        if (data->Textures) {
            for (ImTextureData* tex : *data->Textures) update_atlas_locked(tex);
        }
        g_pending.display_pos[0] = data->DisplayPos.x;
        g_pending.display_pos[1] = data->DisplayPos.y;
        g_pending.display_size[0] = data->DisplaySize.x;
        g_pending.display_size[1] = data->DisplaySize.y;
        g_pending.fb_scale[0] = data->FramebufferScale.x;
        g_pending.fb_scale[1] = data->FramebufferScale.y;
        g_pending.cmds.clear();
        g_pending.verts.clear();
        g_pending.indices.clear();

        uint32_t vtx_base = 0;
        uint32_t idx_base = 0;
        for (int li = 0; li < data->CmdListsCount; ++li) {
            const ImDrawList* list = data->CmdLists[li];
            if (!list) continue;
            const size_t old_v = g_pending.verts.size();
            g_pending.verts.resize(old_v + size_t(list->VtxBuffer.Size));
            for (int vi = 0; vi < list->VtxBuffer.Size; ++vi) {
                const ImDrawVert& src = list->VtxBuffer[vi];
                g_pending.verts[old_v + size_t(vi)] = {src.pos.x, src.pos.y, src.uv.x, src.uv.y, src.col};
            }
            const size_t old_i = g_pending.indices.size();
            g_pending.indices.resize(old_i + size_t(list->IdxBuffer.Size));
            if (list->IdxBuffer.Size > 0)
                std::memcpy(g_pending.indices.data() + old_i, list->IdxBuffer.Data,
                            size_t(list->IdxBuffer.Size) * sizeof(uint16_t));
            for (int ci = 0; ci < list->CmdBuffer.Size; ++ci) {
                const ImDrawCmd& cmd = list->CmdBuffer[ci];
                if (cmd.UserCallback || cmd.ElemCount == 0) continue;
                g_pending.cmds.push_back({{cmd.ClipRect.x, cmd.ClipRect.y, cmd.ClipRect.z, cmd.ClipRect.w},
                                          cmd.ElemCount, idx_base + cmd.IdxOffset, vtx_base + cmd.VtxOffset,
                                          static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cmd.GetTexID()))});
            }
            vtx_base += uint32_t(list->VtxBuffer.Size);
            idx_base += uint32_t(list->IdxBuffer.Size);
        }
        g_pending.visible = !g_pending.cmds.empty();
        g_pending.tex_w = g_atlas_w;
        g_pending.tex_h = g_atlas_h;
        g_pending.tex_rev = g_atlas_rev;
        ++g_pending.seq;
    }
    PostMessageW(hwnd, kMsgSubmit, 0, 0);
}

void hide() {
    {
        ScopedCs lock;
        g_pending.visible = false;
        g_pending.cmds.clear();
        ++g_pending.seq;
    }
    HWND hwnd = g_overlay_hwnd.load();
    if (hwnd && IsWindow(hwnd)) PostMessageW(hwnd, kMsgHide, 0, 0);
}

}  // namespace g4a::window
