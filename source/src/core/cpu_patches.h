// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <filesystem>
#include <span>
#include <vector>

#include "common/types.h"

// ============================================================================
// Windows static guest red-zone protection
// ============================================================================

enum class WindowsGuestRedZoneProtectionMode : u32 {
    Disabled,
    StaticPatching,
};

namespace Core::WindowsGuestRedZoneProtection {

// Required for every Windows user of this Bloodborne build, including profiles saved with
// Disabled. Keep the legacy enum/config key readable; it cannot disable the runtime protection.
constexpr WindowsGuestRedZoneProtectionMode EffectiveMode(
    WindowsGuestRedZoneProtectionMode configured) noexcept {
#ifdef _WIN32
    return WindowsGuestRedZoneProtectionMode::StaticPatching;
#else
    return configured;
#endif
}

inline constexpr auto DefaultMode = EffectiveMode(WindowsGuestRedZoneProtectionMode::Disabled);

void SetActiveMode(WindowsGuestRedZoneProtectionMode mode) noexcept;
WindowsGuestRedZoneProtectionMode GetActiveMode() noexcept;
bool IsStaticPatchingEnabled() noexcept;

} // namespace Core::WindowsGuestRedZoneProtection

// ============================================================================
// End Windows static guest red-zone protection
// ============================================================================

namespace Core {

// Windows static guest red-zone protection
struct RedZonePatchResult {
    bool analysis_cache_hit{};
    bool analysis_cache_written{};
    u64 decoded_function_count{};
    u64 function_count{};
    u64 instruction_count{};
    u64 red_zone_function_count{};
    u64 memory_instruction_count{};
    u64 short_memory_instruction_count{};
    u64 patched_memory_instruction_count{};
    u64 stack_dependent_memory_instruction_count{};
    u64 control_flow_memory_instruction_count{};
    u64 unrelocatable_memory_instruction_count{};
    u64 indirect_red_zone_function_count{};
    u64 cpu_patch_instruction_count{};
    u64 patched_cpu_patch_instruction_count{};
    u64 unsupported_cpu_patch_instruction_count{};
};

/// Registers a module for patching, providing an area to generate trampoline code.
void RegisterPatchModule(void* module_ptr, u64 module_size, void* trampoline_area_ptr,
                         u64 trampoline_area_size);

/// Whole pages (`size` rounded up) of read-write-execute memory within a near jump (rel32) of
/// `code`'s module, for a hook stub that a 5-byte jump in the module reaches; nullptr if `code` is
/// in no registered module or the module's reserve (16 KB) is used up. Never freed.
void* ReserveNearCode(const void* code, u64 size);

/// Fixed-point bit shift for guest TSC frequency scaling factor (4.60 fixed-point).
constexpr u32 GuestTscMultiplierShift = 60;

/// Updates the guest TSC scaling factor when CPU/TSC frequency changes.
void UpdateGuestTscMultiplier();
const u64* GetGuestTscMultiplierPtr();
u64 GetGuestTscMultiplier();

/// Applies CPU patches that need to be done before beginning executions.
void PrePatchInstructions(u64 segment_addr, u64 segment_size);

/// Whether SSE4a instructions are substituted (a host without SSE4a, or VR_SIMULATE_NO_SSE4A=1).
bool HostLacksSse4a();

/// SSE4a encodings still present in an executable segment (after patching: the ones a CPU without
/// SSE4a would interpret after an exception every time they run), up to 16 sample addresses.
u64 CountSse4aLeft(u64 segment_addr, u64 segment_size, std::vector<u64>& samples);

/// Whether a fault at `code_address` is exactly at a site the CPU patcher rewrote, so the thread
/// can resume there (core/patch_fault.h: a torn fetch of a site being rewritten). Waits for a
/// rewrite in progress; logs once per site.
bool RetryAtPatchedSite(void* code_address);

// Windows static guest red-zone protection
/// Keeps Windows exception dispatch outside live guest red zones at faultable memory accesses.
RedZonePatchResult PatchRedZoneMemoryInstructions(
    u64 segment_addr, u64 segment_size, std::span<const uintptr_t> function_starts,
    const std::filesystem::path& cache_directory = {});

} // namespace Core
