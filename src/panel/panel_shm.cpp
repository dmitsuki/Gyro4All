// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 gfgerard and the Gyro4All contributors
// Additional permissions under GNU GPL version 3 section 7: see COPYING.md

// Shared-memory overlay producer for the Linux Vulkan implicit layer (libgyro4all_vk_layer.so).
// Zero DX/VK/GL hooks: gyro4all.dll creates a file-backed shared mapping visible in Linux /proc/self/maps,
// writes double-buffered ImDrawData geometry + font atlas RGBA32 pixels into it, and monitors
// header->layer_present_seq against the local Windows clock (GetTickCount64) to track layer liveness.
#include "panel.hpp"

#include <overlay_shm.h>

#include <imgui.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace g4a::shm {
namespace {

static_assert(sizeof(ImDrawVert) == sizeof(G4aShmDrawVert), "ImDrawVert must match G4aShmDrawVert");
static_assert(offsetof(ImDrawVert, pos) == offsetof(G4aShmDrawVert, x), "ImDrawVert.pos offset mismatch");
static_assert(offsetof(ImDrawVert, uv) == offsetof(G4aShmDrawVert, u), "ImDrawVert.uv offset mismatch");
static_assert(offsetof(ImDrawVert, col) == offsetof(G4aShmDrawVert, col), "ImDrawVert.col offset mismatch");
static_assert(sizeof(ImDrawIdx) == sizeof(uint16_t), "G4aShmFrame expects 16-bit ImDrawIdx");

CRITICAL_SECTION g_cs;
struct CsInit {
    CsInit() { InitializeCriticalSection(&g_cs); }
} g_cs_init;

struct ScopedCs {
    ScopedCs() { EnterCriticalSection(&g_cs); }
    ~ScopedCs() { LeaveCriticalSection(&g_cs); }
};

HANDLE g_file = INVALID_HANDLE_VALUE;
HANDLE g_mapping = nullptr;
G4aShmRegion* g_region = nullptr;
std::wstring g_path;

uint64_t g_last_present_seq = 0;
ULONGLONG g_last_seen_ms = 0;
uint32_t g_tex_width = 0;
uint32_t g_tex_height = 0;
bool g_tex_uploaded_once = false;
bool g_logged_tex_too_big = false;
bool g_logged_geom_truncated = false;

constexpr ULONGLONG kLayerTimeoutMs = 1000;

std::wstring self_dir() {
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&self_dir), &self))
        return {};
    wchar_t path[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
    if (!n || n >= MAX_PATH) return {};
    wchar_t* slash = wcsrchr(path, L'\\');
    if (slash) *slash = L'\0';
    return path;
}

std::string to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

HANDLE try_open_shm(const std::wstring& path) {
    return CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, nullptr);
}

void copy_row_to_rgba(uint8_t* dst_rgba, const ImTextureData* tex, int x, int y, int w) {
    if (tex->Format == ImTextureFormat_RGBA32) {
        const auto* src = static_cast<const uint8_t*>(tex->Pixels) + (size_t(y) * size_t(tex->Width) + size_t(x)) * 4u;
        std::memcpy(dst_rgba, src, size_t(w) * 4u);
    } else if (tex->Format == ImTextureFormat_Alpha8) {
        const auto* src = static_cast<const uint8_t*>(tex->Pixels) + (size_t(y) * size_t(tex->Width) + size_t(x));
        for (int i = 0; i < w; ++i) {
            dst_rgba[i * 4 + 0] = 255;
            dst_rgba[i * 4 + 1] = 255;
            dst_rgba[i * 4 + 2] = 255;
            dst_rgba[i * 4 + 3] = src[i];
        }
    }
}

void upload_texture(G4aShmRegion* region, ImTextureData* tex) {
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
    if (w > G4A_SHM_MAX_TEX_W || h > G4A_SHM_MAX_TEX_H) {
        if (!g_logged_tex_too_big) {
            g_logged_tex_too_big = true;
            log("shm: texture %ux%u exceeds SHM max %ux%u; skipped", w, h, G4A_SHM_MAX_TEX_W, G4A_SHM_MAX_TEX_H);
        }
        return;
    }

    const bool full_upload = !g_tex_uploaded_once || tex->Status == ImTextureStatus_WantCreate ||
                             w != g_tex_width || h != g_tex_height || tex->Updates.Size == 0;
    const size_t row_bytes = size_t(w) * 4u;
    const uint32_t total_bytes = uint32_t(row_bytes * size_t(h));
    G4aShmHeader* hdr = &region->header;

    if (full_upload) {
        if (tex->Format == ImTextureFormat_RGBA32) {
            std::memcpy(region->tex_rgba, tex->Pixels, total_bytes);
        } else {
            const auto* src = static_cast<const uint8_t*>(tex->Pixels);
            const size_t count = size_t(w) * size_t(h);
            for (size_t i = 0; i < count; ++i) {
                region->tex_rgba[i * 4 + 0] = 255;
                region->tex_rgba[i * 4 + 1] = 255;
                region->tex_rgba[i * 4 + 2] = 255;
                region->tex_rgba[i * 4 + 3] = src[i];
            }
        }
        g4a_shm::store_relaxed(&hdr->tex_width, w);
        g4a_shm::store_relaxed(&hdr->tex_height, h);
        g4a_shm::store_relaxed(&hdr->tex_bytes, total_bytes);
        g4a_shm::store_relaxed(&hdr->tex_dirty_x, 0u);
        g4a_shm::store_relaxed(&hdr->tex_dirty_y, 0u);
        g4a_shm::store_relaxed(&hdr->tex_dirty_w, 0u);
        g4a_shm::store_relaxed(&hdr->tex_dirty_h, 0u);
        g_tex_width = w;
        g_tex_height = h;
        g_tex_uploaded_once = true;
    } else {
        uint32_t min_x = w, min_y = h, max_x = 0, max_y = 0;
        for (const ImTextureRect& r : tex->Updates) {
            if (r.w == 0 || r.h == 0) continue;
            const uint32_t x0 = std::min<uint32_t>(r.x, w);
            const uint32_t y0 = std::min<uint32_t>(r.y, h);
            const uint32_t x1 = std::min<uint32_t>(x0 + r.w, w);
            const uint32_t y1 = std::min<uint32_t>(y0 + r.h, h);
            for (uint32_t y = y0; y < y1; ++y) {
                uint8_t* dst = region->tex_rgba + (size_t(y) * size_t(w) + size_t(x0)) * 4u;
                copy_row_to_rgba(dst, tex, int(x0), int(y), int(x1 - x0));
            }
            min_x = std::min(min_x, x0);
            min_y = std::min(min_y, y0);
            max_x = std::max(max_x, x1);
            max_y = std::max(max_y, y1);
        }
        g4a_shm::store_relaxed(&hdr->tex_width, w);
        g4a_shm::store_relaxed(&hdr->tex_height, h);
        g4a_shm::store_relaxed(&hdr->tex_bytes, total_bytes);
        if (max_x > min_x && max_y > min_y) {
            g4a_shm::store_relaxed(&hdr->tex_dirty_x, min_x);
            g4a_shm::store_relaxed(&hdr->tex_dirty_y, min_y);
            g4a_shm::store_relaxed(&hdr->tex_dirty_w, max_x - min_x);
            g4a_shm::store_relaxed(&hdr->tex_dirty_h, max_y - min_y);
        } else {
            g4a_shm::store_relaxed(&hdr->tex_dirty_x, 0u);
            g4a_shm::store_relaxed(&hdr->tex_dirty_y, 0u);
            g4a_shm::store_relaxed(&hdr->tex_dirty_w, 0u);
            g4a_shm::store_relaxed(&hdr->tex_dirty_h, 0u);
        }
    }

    g4a_shm::fence_release();
    g4a_shm::fetch_add_release(&hdr->tex_revision, 1u);
    tex->SetTexID(static_cast<ImTextureID>(1));
    tex->SetStatus(ImTextureStatus_OK);
}

void cleanup_locked() {
    if (g_region) {
        g4a_shm::store_release(&g_region->header.panel_visible, 0u);
        UnmapViewOfFile(g_region);
        g_region = nullptr;
    }
    if (g_mapping) {
        CloseHandle(g_mapping);
        g_mapping = nullptr;
    }
    if (g_file != INVALID_HANDLE_VALUE) {
        CloseHandle(g_file);
        g_file = INVALID_HANDLE_VALUE;
    }
    if (!g_path.empty()) {
        DeleteFileW(g_path.c_str());
        g_path.clear();
    }
    g_last_present_seq = 0;
    g_last_seen_ms = 0;
    g_tex_width = 0;
    g_tex_height = 0;
    g_tex_uploaded_once = false;
    g_logged_tex_too_big = false;
    g_logged_geom_truncated = false;
}

}  // namespace

bool init(const wchar_t* mod_dir) {
    ScopedCs lock;
    if (g_region) return true;

    const DWORD pid = GetCurrentProcessId();
    const uint64_t uid = GetTickCount64() ^ (uint64_t(pid) << 32);
    wchar_t filename[128] = {};
    swprintf_s(filename, L"gyro4all-ovl-%lu-%016llx.shm", static_cast<unsigned long>(pid),
               static_cast<unsigned long long>(uid));

    // Attempt 1: Z:\tmp\gyro4all-ovl-<pid>-<uid>.shm (visible directly as /tmp/gyro4all-ovl-*.shm in Linux /proc/self/maps).
    std::wstring candidate = std::wstring(L"Z:\\tmp\\") + filename;
    HANDLE file = try_open_shm(candidate);
    bool used_fallback = false;
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD err1 = GetLastError();
        std::wstring base = (mod_dir && *mod_dir) ? std::wstring(mod_dir) : self_dir();
        if (!base.empty()) {
            while (!base.empty() && (base.back() == L'\\' || base.back() == L'/')) base.pop_back();
            candidate = base + L"\\." + filename;
            file = try_open_shm(candidate);
            used_fallback = (file != INVALID_HANDLE_VALUE);
        }
        if (file == INVALID_HANDLE_VALUE) {
            log("shm: failed to create SHM file (Z:\\tmp error %lu, fallback error %lu)",
                static_cast<unsigned long>(err1), static_cast<unsigned long>(GetLastError()));
            return false;
        }
    }

    LARGE_INTEGER size{};
    size.QuadPart = static_cast<LONGLONG>(sizeof(G4aShmRegion));
    if (!SetFilePointerEx(file, size, nullptr, FILE_BEGIN) || !SetEndOfFile(file)) {
        log("shm: failed to size SHM file to %zu bytes (error %lu)", sizeof(G4aShmRegion),
            static_cast<unsigned long>(GetLastError()));
        CloseHandle(file);
        DeleteFileW(candidate.c_str());
        return false;
    }

    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READWRITE, 0,
                                        static_cast<DWORD>(sizeof(G4aShmRegion)), nullptr);
    if (!mapping) {
        log("shm: CreateFileMappingW failed (error %lu)", static_cast<unsigned long>(GetLastError()));
        CloseHandle(file);
        DeleteFileW(candidate.c_str());
        return false;
    }

    void* view = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(G4aShmRegion));
    if (!view) {
        log("shm: MapViewOfFile failed (error %lu)", static_cast<unsigned long>(GetLastError()));
        CloseHandle(mapping);
        CloseHandle(file);
        DeleteFileW(candidate.c_str());
        return false;
    }

    auto* region = static_cast<G4aShmRegion*>(view);
    // Zero only the control header page (never touch 16 MB tex_rgba on startup so sparse backing stays light).
    std::memset(&region->header, 0, sizeof(G4aShmHeader));
    region->header.version = G4A_SHM_VERSION;
    g4a_shm::fence_release();
    g4a_shm::store_release(&region->header.magic, G4A_SHM_MAGIC);

    g_file = file;
    g_mapping = mapping;
    g_region = region;
    g_path = candidate;
    g_last_present_seq = 0;
    g_last_seen_ms = 0;
    g_tex_width = 0;
    g_tex_height = 0;
    g_tex_uploaded_once = false;

    if (used_fallback)
        log("shm: created %s (fallback in mod dir, %zu bytes)", to_utf8(std::wstring(L".") + filename).c_str(),
            sizeof(G4aShmRegion));
    else
        log("shm: created %s (%zu bytes)", to_utf8(candidate).c_str(), sizeof(G4aShmRegion));
    return true;
}

void shutdown() {
    ScopedCs lock;
    cleanup_locked();
}

bool ready() {
    ScopedCs lock;
    return g_region != nullptr;
}

bool layer_active() {
    uint32_t sw = 0, sh = 0;
    bool saw_present = false;
    bool active = false;
    {
        ScopedCs lock;
        if (!g_region) return false;
        const G4aShmHeader* hdr = &g_region->header;
        const uint32_t lr = g4a_shm::load_acquire(&hdr->layer_ready);
        const uint64_t seq = g4a_shm::load_acquire(&hdr->layer_present_seq);
        const ULONGLONG now = GetTickCount64();
        if (lr != 0 && seq != g_last_present_seq) {
            g_last_present_seq = seq;
            g_last_seen_ms = now;
            sw = g4a_shm::load_relaxed(&hdr->swapchain_width);
            sh = g4a_shm::load_relaxed(&hdr->swapchain_height);
            saw_present = true;
        }
        active = g_last_seen_ms != 0 && (now - g_last_seen_ms) <= kLayerTimeoutMs;
    }
    if (saw_present) {
        present_seen();
        if (sw > 0 && sh > 0) backbuffer_size(sw, sh, true);
    }
    return active;
}

void set_hidden() {
    ScopedCs lock;
    if (!g_region) return;
    g4a_shm::store_release(&g_region->header.panel_visible, 0u);
}

bool publish(ImDrawData* data) {
    ScopedCs lock;
    if (!g_region) return false;
    G4aShmHeader* hdr = &g_region->header;

    if (!data || !data->Valid || data->TotalVtxCount == 0 || data->CmdListsCount == 0) {
        g4a_shm::store_release(&hdr->panel_visible, 0u);
        return true;
    }

    if (data->Textures) {
        for (ImTextureData* tex : *data->Textures) upload_texture(g_region, tex);
    }

    const uint32_t slot = 1u - (g4a_shm::load_relaxed(&hdr->active_slot) & 1u);
    G4aShmFrame& frame = g_region->frames[slot];
    frame.display_pos[0] = data->DisplayPos.x;
    frame.display_pos[1] = data->DisplayPos.y;
    frame.display_size[0] = data->DisplaySize.x;
    frame.display_size[1] = data->DisplaySize.y;
    frame.fb_scale[0] = data->FramebufferScale.x;
    frame.fb_scale[1] = data->FramebufferScale.y;

    uint32_t cmd_out = 0;
    uint32_t vtx_out = 0;
    uint32_t idx_out = 0;
    bool truncated = false;

    for (int list_i = 0; list_i < data->CmdListsCount; ++list_i) {
        const ImDrawList* list = data->CmdLists[list_i];
        if (!list) continue;
        const uint32_t lv = uint32_t(list->VtxBuffer.Size);
        const uint32_t li = uint32_t(list->IdxBuffer.Size);
        if (vtx_out + lv > G4A_SHM_MAX_VERTS || idx_out + li > G4A_SHM_MAX_INDICES) {
            truncated = true;
            break;
        }
        if (lv > 0) std::memcpy(frame.verts + vtx_out, list->VtxBuffer.Data, size_t(lv) * sizeof(G4aShmDrawVert));
        if (li > 0) std::memcpy(frame.indices + idx_out, list->IdxBuffer.Data, size_t(li) * sizeof(uint16_t));

        for (int ci = 0; ci < list->CmdBuffer.Size; ++ci) {
            const ImDrawCmd& cmd = list->CmdBuffer[ci];
            if (cmd.UserCallback || cmd.ElemCount == 0) continue;
            if (cmd_out >= G4A_SHM_MAX_CMDS) {
                truncated = true;
                break;
            }
            if (cmd.IdxOffset + cmd.ElemCount > li) continue;
            G4aShmDrawCmd& out = frame.cmds[cmd_out++];
            out.clip_rect[0] = cmd.ClipRect.x;
            out.clip_rect[1] = cmd.ClipRect.y;
            out.clip_rect[2] = cmd.ClipRect.z;
            out.clip_rect[3] = cmd.ClipRect.w;
            out.elem_count = cmd.ElemCount;
            out.idx_offset = idx_out + cmd.IdxOffset;
            out.vtx_offset = vtx_out + cmd.VtxOffset;
            out.tex_id = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(cmd.GetTexID()));
        }
        vtx_out += lv;
        idx_out += li;
        if (truncated) break;
    }

    if (truncated && !g_logged_geom_truncated) {
        g_logged_geom_truncated = true;
        log("shm: frame geometry exceeded SHM capacity (cmds=%u/%u verts=%u/%u idx=%u/%u); truncated",
            cmd_out, G4A_SHM_MAX_CMDS, vtx_out, G4A_SHM_MAX_VERTS, idx_out, G4A_SHM_MAX_INDICES);
    }

    frame.cmd_count = cmd_out;
    frame.vtx_count = vtx_out;
    frame.idx_count = idx_out;
    frame._pad = 0;

    g4a_shm::fence_release();
    g4a_shm::store_release(&hdr->panel_visible, cmd_out > 0 ? 1u : 0u);
    g4a_shm::store_release(&hdr->active_slot, slot);
    g4a_shm::fetch_add_release(&hdr->frame_seq, 1u);
    return true;
}

}  // namespace g4a::shm
