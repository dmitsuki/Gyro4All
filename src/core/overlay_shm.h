// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 gfgerard and the Gyro4All contributors
// Additional permissions under GNU GPL version 3 section 7: see COPYING.md

#pragma once
// Shared-memory ABI between Windows/Wine gyro4all.dll (clang-cl/MSVC) and the Linux Vulkan implicit layer
// libgyro4all_vk_layer.so (clang++/g++).
//
// Strictly C11 and C++20 compatible: only fixed-width integers (<stdint.h>), floats, and explicit padding are used.
// No platform-specific types, no bool, no pointers.
//
// Double-buffered frame protocol (SPSC, lock-free):
//   - Panel (producer) writes draw commands, vertices, and indices into frames[active_slot ^ 1], updates
//     panel_visible / active_slot with release semantics, then increments frame_seq with release semantics.
//   - Layer (consumer) reads frame_seq with acquire semantics; when it changes, reads active_slot and panel_visible
//     with acquire semantics and renders frames[active_slot].
//   - Texture updates: Panel writes tex_rgba (full image or dirty rect) and tex_width/height/bytes/dirty_*, then
//     increments tex_revision with release semantics. Full upload is requested whenever tex_dirty_w == 0.
//   - Liveness: Layer increments layer_present_seq monotonically on every vkQueuePresentKHR with release semantics.
//     CRITICAL: Do NOT rely on cross-epoch timestamps (Linux CLOCK_MONOTONIC vs Wine GetTickCount64) to detect
//     whether the layer is active. The panel compares successive reads of layer_present_seq against its own clock.

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#define G4A_SHM_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#define G4A_SHM_ALIGNOF(T) alignof(T)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define G4A_SHM_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#define G4A_SHM_ALIGNOF(T) _Alignof(T)
#else
#define G4A_SHM_STATIC_ASSERT(cond, msg) typedef char g4a_shm_static_assert_##__LINE__[(cond) ? 1 : -1]
#define G4A_SHM_ALIGNOF(T) sizeof(void*)
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define G4A_SHM_MAGIC       0x4F413447u /* 'G4AO' little-endian */
#define G4A_SHM_VERSION     1u
#define G4A_SHM_PREFIX      "gyro4all-ovl-"
#define G4A_SHM_SUFFIX      ".shm"

#define G4A_SHM_MAX_CMDS    4096u
#define G4A_SHM_MAX_VERTS   65536u
#define G4A_SHM_MAX_INDICES 196608u
#define G4A_SHM_MAX_TEX_W   2048u
#define G4A_SHM_MAX_TEX_H   2048u
#define G4A_SHM_TEX_BYTES   (G4A_SHM_MAX_TEX_W * G4A_SHM_MAX_TEX_H * 4u)

#define G4A_SHM_HEADER_SIZE 4096u

// Matches ImDrawVert layout (20 bytes: position xy, uv, packed ABGR color).
typedef struct G4aShmDrawVert {
    float x;
    float y;
    float u;
    float v;
    uint32_t col;
} G4aShmDrawVert;

// One indexed draw call with scissor rectangle (32 bytes).
typedef struct G4aShmDrawCmd {
    float clip_rect[4];
    uint32_t elem_count;
    uint32_t idx_offset;
    uint32_t vtx_offset;
    uint32_t tex_id;
} G4aShmDrawCmd;

// One complete frame of overlay geometry (double-buffered in G4aShmRegion::frames).
typedef struct G4aShmFrame {
    float display_pos[2];
    float display_size[2];
    float fb_scale[2];
    uint32_t cmd_count;
    uint32_t vtx_count;
    uint32_t idx_count;
    uint32_t _pad;
    G4aShmDrawCmd cmds[G4A_SHM_MAX_CMDS];
    G4aShmDrawVert verts[G4A_SHM_MAX_VERTS];
    uint16_t indices[G4A_SHM_MAX_INDICES];
} G4aShmFrame;

// Control header, explicitly padded to exactly one 4096-byte page.
// Fields before reserved[] sum to 88 bytes:
//   0..7:   magic, version
//   8..39:  layer -> panel (layer_ready, swapchain_width, swapchain_height, vk_format, vk_color_space, _pad_layer,
//           layer_present_seq)
//   40..87: panel -> layer (panel_visible, active_slot, frame_seq, tex_revision, tex_width, tex_height, tex_bytes,
//           tex_dirty_x, tex_dirty_y, tex_dirty_w, tex_dirty_h)
typedef struct G4aShmHeader {
    uint32_t magic;
    uint32_t version;

    // Layer -> Panel fields.
    uint32_t layer_ready;
    uint32_t swapchain_width;
    uint32_t swapchain_height;
    uint32_t vk_format;
    uint32_t vk_color_space;
    uint32_t _pad_layer;
    // Monotonically incremented on every vkQueuePresentKHR. Used for liveness instead of timestamps because Linux
    // CLOCK_MONOTONIC and Wine GetTickCount64 do not share an epoch.
    uint64_t layer_present_seq;

    // Panel -> Layer fields.
    uint32_t panel_visible; // 0 = hidden, 1 = visible
    uint32_t active_slot;   // 0 or 1, double-buffered frame index
    uint64_t frame_seq;     // incremented after writing inactive slot and flipping active_slot
    uint32_t tex_revision;  // incremented whenever tex_rgba is updated
    uint32_t tex_width;
    uint32_t tex_height;
    uint32_t tex_bytes;
    uint32_t tex_dirty_x;   // optional dirty rect; full upload when tex_dirty_w == 0
    uint32_t tex_dirty_y;
    uint32_t tex_dirty_w;
    uint32_t tex_dirty_h;

    uint8_t reserved[G4A_SHM_HEADER_SIZE - 88u];
} G4aShmHeader;

// Complete shared-memory mapping layout.
typedef struct G4aShmRegion {
    G4aShmHeader header;
    G4aShmFrame frames[2];
    uint8_t tex_rgba[G4A_SHM_TEX_BYTES];
} G4aShmRegion;

G4A_SHM_STATIC_ASSERT(sizeof(G4aShmDrawVert) == 20u, "G4aShmDrawVert must be 20 bytes");
G4A_SHM_STATIC_ASSERT(G4A_SHM_ALIGNOF(G4aShmDrawVert) == 4u, "G4aShmDrawVert alignment must be 4");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmDrawVert, x) == 0u, "G4aShmDrawVert.x offset must be 0");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmDrawVert, y) == 4u, "G4aShmDrawVert.y offset must be 4");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmDrawVert, u) == 8u, "G4aShmDrawVert.u offset must be 8");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmDrawVert, v) == 12u, "G4aShmDrawVert.v offset must be 12");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmDrawVert, col) == 16u, "G4aShmDrawVert.col offset must be 16");

G4A_SHM_STATIC_ASSERT(sizeof(G4aShmDrawCmd) == 32u, "G4aShmDrawCmd must be 32 bytes");
G4A_SHM_STATIC_ASSERT(G4A_SHM_ALIGNOF(G4aShmDrawCmd) == 4u, "G4aShmDrawCmd alignment must be 4");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmDrawCmd, elem_count) == 16u, "G4aShmDrawCmd.elem_count offset must be 16");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmDrawCmd, idx_offset) == 20u, "G4aShmDrawCmd.idx_offset offset must be 20");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmDrawCmd, vtx_offset) == 24u, "G4aShmDrawCmd.vtx_offset offset must be 24");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmDrawCmd, tex_id) == 28u, "G4aShmDrawCmd.tex_id offset must be 28");

G4A_SHM_STATIC_ASSERT(G4A_SHM_ALIGNOF(G4aShmFrame) == 4u, "G4aShmFrame alignment must be 4");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmFrame, display_pos) == 0u, "G4aShmFrame.display_pos offset must be 0");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmFrame, display_size) == 8u, "G4aShmFrame.display_size offset must be 8");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmFrame, fb_scale) == 16u, "G4aShmFrame.fb_scale offset must be 16");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmFrame, cmd_count) == 24u, "G4aShmFrame.cmd_count offset must be 24");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmFrame, vtx_count) == 28u, "G4aShmFrame.vtx_count offset must be 28");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmFrame, idx_count) == 32u, "G4aShmFrame.idx_count offset must be 32");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmFrame, cmds) == 40u, "G4aShmFrame.cmds offset must be 40");
G4A_SHM_STATIC_ASSERT(sizeof(G4aShmFrame) == (40u + G4A_SHM_MAX_CMDS * 32u + G4A_SHM_MAX_VERTS * 20u +
                                              G4A_SHM_MAX_INDICES * 2u),
                      "G4aShmFrame must have no unexpected padding");
G4A_SHM_STATIC_ASSERT(sizeof(G4aShmFrame) % 8u == 0u, "G4aShmFrame size must be a multiple of 8");

G4A_SHM_STATIC_ASSERT(sizeof(G4aShmHeader) == G4A_SHM_HEADER_SIZE, "G4aShmHeader must be exactly 4096 bytes");
G4A_SHM_STATIC_ASSERT(G4A_SHM_ALIGNOF(G4aShmHeader) == 8u, "G4aShmHeader alignment must be 8");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmHeader, magic) == 0u, "G4aShmHeader.magic offset must be 0");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmHeader, version) == 4u, "G4aShmHeader.version offset must be 4");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmHeader, layer_ready) == 8u, "G4aShmHeader.layer_ready offset must be 8");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmHeader, layer_present_seq) == 32u,
                      "G4aShmHeader.layer_present_seq offset must be 32");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmHeader, panel_visible) == 40u, "G4aShmHeader.panel_visible offset must be 40");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmHeader, active_slot) == 44u, "G4aShmHeader.active_slot offset must be 44");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmHeader, frame_seq) == 48u, "G4aShmHeader.frame_seq offset must be 48");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmHeader, tex_revision) == 56u, "G4aShmHeader.tex_revision offset must be 56");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmHeader, tex_dirty_x) == 72u, "G4aShmHeader.tex_dirty_x offset must be 72");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmHeader, reserved) == 88u, "G4aShmHeader.reserved offset must be 88");

G4A_SHM_STATIC_ASSERT(G4A_SHM_ALIGNOF(G4aShmRegion) == 8u, "G4aShmRegion alignment must be 8");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmRegion, header) == 0u, "G4aShmRegion.header offset must be 0");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmRegion, frames) == G4A_SHM_HEADER_SIZE,
                      "G4aShmRegion.frames must start at offset 4096");
G4A_SHM_STATIC_ASSERT(offsetof(G4aShmRegion, tex_rgba) == (G4A_SHM_HEADER_SIZE + 2u * sizeof(G4aShmFrame)),
                      "G4aShmRegion.tex_rgba must immediately follow frames[2]");
G4A_SHM_STATIC_ASSERT(sizeof(G4aShmRegion) == (G4A_SHM_HEADER_SIZE + 2u * sizeof(G4aShmFrame) + G4A_SHM_TEX_BYTES),
                      "G4aShmRegion must have no unexpected padding");

#ifdef __cplusplus
} // extern "C"

// Inline C++20 atomic helpers for cross-process shared-memory synchronization.
// Uses __atomic_* builtins on Clang/GCC (including clang-cl) to handle const pointers without const_cast,
// std::atomic_ref when available in C++20 standard libraries (e.g., MSVC /std:c++20), and MSVC interlocked intrinsics
// as a final fallback.
#include <atomic>
#if defined(_MSC_VER) && !defined(__clang__) && !(defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L)
#include <intrin.h>
#endif

namespace g4a_shm {

#if defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L
#if defined(_M_X64) || defined(__x86_64__) || defined(__aarch64__)
static_assert(std::atomic_ref<uint32_t>::is_always_lock_free, "uint32_t atomic_ref must be lock-free");
static_assert(std::atomic_ref<uint64_t>::is_always_lock_free, "uint64_t atomic_ref must be lock-free");
#endif
#endif

inline uint32_t load_acquire(const uint32_t* p) noexcept {
#if defined(__clang__) || defined(__GNUC__)
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#elif defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L
    return std::atomic_ref<uint32_t>(*const_cast<uint32_t*>(p)).load(std::memory_order_acquire);
#else
    long v = _InterlockedOr(reinterpret_cast<volatile long*>(const_cast<uint32_t*>(p)), 0);
    return static_cast<uint32_t>(v);
#endif
}

inline uint64_t load_acquire(const uint64_t* p) noexcept {
#if defined(__clang__) || defined(__GNUC__)
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#elif defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L
    return std::atomic_ref<uint64_t>(*const_cast<uint64_t*>(p)).load(std::memory_order_acquire);
#else
    long long v = _InterlockedOr64(reinterpret_cast<volatile long long*>(const_cast<uint64_t*>(p)), 0);
    return static_cast<uint64_t>(v);
#endif
}

inline uint32_t load_relaxed(const uint32_t* p) noexcept {
#if defined(__clang__) || defined(__GNUC__)
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#elif defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L
    return std::atomic_ref<uint32_t>(*const_cast<uint32_t*>(p)).load(std::memory_order_relaxed);
#else
    return *static_cast<const volatile uint32_t*>(p);
#endif
}

inline uint64_t load_relaxed(const uint64_t* p) noexcept {
#if defined(__clang__) || defined(__GNUC__)
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#elif defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L
    return std::atomic_ref<uint64_t>(*const_cast<uint64_t*>(p)).load(std::memory_order_relaxed);
#else
    long long v = _InterlockedOr64(reinterpret_cast<volatile long long*>(const_cast<uint64_t*>(p)), 0);
    return static_cast<uint64_t>(v);
#endif
}

inline void store_release(uint32_t* p, uint32_t value) noexcept {
#if defined(__clang__) || defined(__GNUC__)
    __atomic_store_n(p, value, __ATOMIC_RELEASE);
#elif defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L
    std::atomic_ref<uint32_t>(*p).store(value, std::memory_order_release);
#else
    _InterlockedExchange(reinterpret_cast<volatile long*>(p), static_cast<long>(value));
#endif
}

inline void store_release(uint64_t* p, uint64_t value) noexcept {
#if defined(__clang__) || defined(__GNUC__)
    __atomic_store_n(p, value, __ATOMIC_RELEASE);
#elif defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L
    std::atomic_ref<uint64_t>(*p).store(value, std::memory_order_release);
#else
    _InterlockedExchange64(reinterpret_cast<volatile long long*>(p), static_cast<long long>(value));
#endif
}

inline void store_relaxed(uint32_t* p, uint32_t value) noexcept {
#if defined(__clang__) || defined(__GNUC__)
    __atomic_store_n(p, value, __ATOMIC_RELAXED);
#elif defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L
    std::atomic_ref<uint32_t>(*p).store(value, std::memory_order_relaxed);
#else
    *static_cast<volatile uint32_t*>(p) = value;
#endif
}

inline void store_relaxed(uint64_t* p, uint64_t value) noexcept {
#if defined(__clang__) || defined(__GNUC__)
    __atomic_store_n(p, value, __ATOMIC_RELAXED);
#elif defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L
    std::atomic_ref<uint64_t>(*p).store(value, std::memory_order_relaxed);
#else
    _InterlockedExchange64(reinterpret_cast<volatile long long*>(p), static_cast<long long>(value));
#endif
}

inline uint32_t fetch_add_release(uint32_t* p, uint32_t delta = 1u) noexcept {
#if defined(__clang__) || defined(__GNUC__)
    return __atomic_fetch_add(p, delta, __ATOMIC_RELEASE);
#elif defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L
    return std::atomic_ref<uint32_t>(*p).fetch_add(delta, std::memory_order_release);
#else
    return static_cast<uint32_t>(
        _InterlockedExchangeAdd(reinterpret_cast<volatile long*>(p), static_cast<long>(delta)));
#endif
}

inline uint64_t fetch_add_release(uint64_t* p, uint64_t delta = 1u) noexcept {
#if defined(__clang__) || defined(__GNUC__)
    return __atomic_fetch_add(p, delta, __ATOMIC_RELEASE);
#elif defined(__cpp_lib_atomic_ref) && __cpp_lib_atomic_ref >= 201806L
    return std::atomic_ref<uint64_t>(*p).fetch_add(delta, std::memory_order_release);
#else
    return static_cast<uint64_t>(
        _InterlockedExchangeAdd64(reinterpret_cast<volatile long long*>(p), static_cast<long long>(delta)));
#endif
}

inline void fence_release() noexcept {
    std::atomic_thread_fence(std::memory_order_release);
}

inline void fence_acquire() noexcept {
    std::atomic_thread_fence(std::memory_order_acquire);
}

} // namespace g4a_shm
#endif
