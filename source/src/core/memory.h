// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <map>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include "common/enum.h"
#include "common/shared_first_mutex.h"
#include "video_core/native_stereo/sparse_range_cache.h"
#include "video_core/native_stereo/upload_batch.h"
#include "common/singleton.h"
#include "common/types.h"
#include "core/address_space.h"
#include "core/libraries/kernel/memory.h"

namespace Vulkan {
class Rasterizer;
}

namespace Libraries::Kernel {
struct OrbisQueryInfo;
}

namespace Core::Devtools::Widget {
class MemoryMapViewer;
}

namespace Core {

constexpr u64 DEFAULT_MAPPING_BASE = 0x200000000;

enum class MemoryProt : u32 {
    NoAccess = 0,
    CpuRead = 1,
    CpuWrite = 2,
    CpuReadWrite = 3,
    CpuExec = 4,
    GpuRead = 16,
    GpuWrite = 32,
    GpuReadWrite = 48,
};
DECLARE_ENUM_FLAG_OPERATORS(MemoryProt)

enum class MemoryMapFlags : u32 {
    NoFlags = 0,
    Shared = 1,
    Private = 2,
    Fixed = 0x10,
    NoOverwrite = 0x80,
    Void = 0x100,
    Stack = 0x400,
    NoSync = 0x800,
    Anon = 0x1000,
    System = 0x2000,
    NoCore = 0x20000,
    NoCoalesce = 0x400000,
};
DECLARE_ENUM_FLAG_OPERATORS(MemoryMapFlags)

enum class PhysicalMemoryType : u32 {
    Free = 0,
    Allocated = 1,
    Mapped = 2,
    Pooled = 3,
    Committed = 4,
    Flexible = 5,
};

struct PhysicalMemoryArea {
    PAddr base = 0;
    u64 size = 0;
    s32 memory_type = 0;
    PhysicalMemoryType dma_type = PhysicalMemoryType::Free;

    PAddr GetEnd() const {
        return base + size;
    }

    bool CanMergeWith(const PhysicalMemoryArea& next) const {
        if (base + size != next.base) {
            return false;
        }
        if (memory_type != next.memory_type) {
            return false;
        }
        if (dma_type != next.dma_type) {
            return false;
        }
        return true;
    }
};

enum class VMAType : u32 {
    Free = 0,
    Reserved = 1,
    Direct = 2,
    Flexible = 3,
    Pooled = 4,
    PoolReserved = 5,
    Stack = 6,
    Code = 7,
    File = 8,
    System = 9,
};

struct VirtualMemoryArea {
    VAddr base = 0;
    u64 size = 0;
    std::map<uintptr_t, PhysicalMemoryArea> phys_areas;
    VMAType type = VMAType::Free;
    MemoryProt prot = MemoryProt::NoAccess;
    std::string name = "";
    s32 fd = 0;
    bool disallow_merge = false;

    bool Contains(VAddr addr, u64 size) const {
        return addr >= base && (addr + size) <= (base + this->size);
    }

    bool Overlaps(VAddr addr, u64 size) const {
        return addr < (base + this->size) && (addr + size) > base;
    }

    bool IsFree() const noexcept {
        return type == VMAType::Free;
    }

    bool IsMapped() const noexcept {
        return type != VMAType::Free && type != VMAType::Reserved && type != VMAType::PoolReserved;
    }

    bool CanMergeWith(VirtualMemoryArea& next) {
        if (disallow_merge || next.disallow_merge) {
            return false;
        }
        if (base + size != next.base) {
            return false;
        }
        if (type == VMAType::Direct && next.type == VMAType::Direct) {
            auto& last_phys = std::prev(phys_areas.end())->second;
            auto& first_next_phys = next.phys_areas.begin()->second;
            if (last_phys.base + last_phys.size != first_next_phys.base ||
                last_phys.memory_type != first_next_phys.memory_type) {
                return false;
            }
        }
        if (prot != next.prot || type != next.type) {
            return false;
        }
        if (name.compare(next.name) != 0) {
            return false;
        }

        return true;
    }
};

class MemoryManager {
    using PhysMap = std::map<PAddr, PhysicalMemoryArea>;
    using PhysHandle = PhysMap::iterator;

    using VMAMap = std::map<VAddr, VirtualMemoryArea>;
    using VMAHandle = VMAMap::iterator;

public:
    explicit MemoryManager();
    ~MemoryManager();

    void SetRasterizer(Vulkan::Rasterizer* rasterizer_) {
        rasterizer = rasterizer_;
    }

    AddressSpace& GetAddressSpace() {
        return impl;
    }

    u64 GetTotalDirectSize() const {
        return total_direct_size;
    }

    u64 GetTotalFlexibleSize() const {
        return total_flexible_size;
    }

    u64 GetAvailableFlexibleSize() const {
        return total_flexible_size - flexible_usage;
    }

    VAddr SystemReservedVirtualBase() noexcept {
        return impl.SystemReservedVirtualBase();
    }

    bool IsValidGpuMapping(VAddr virtual_addr, u64 size) {
        // The PS4's GPU can only handle 40 bit addresses.
        const VAddr max_gpu_address{0x10000000000};
        return virtual_addr + size < max_gpu_address;
    }

    /// FAST_CPU_SPARSE_FAST (default on, '0' off; flat and VR alike, every answer is the same):
    /// IsValidMapping tests the area map's bounds copied at construction instead of walking the
    /// tree; CopySparseMemory copies a range inside the area its thread looked up last (or the
    /// one cached in the range's slot) with one memcpy, at any size; TryWriteBacking's release
    /// keeps the cached areas valid (it changes no area). Read once at start-up.
    static const bool sparse_fast;
    /// FAST_CPU_SPARSE_FAST_VERIFY=1: every mapping test also reads the bounds from the tree and
    /// every cached area is checked against the tree's; a mismatch is logged and the tree's
    /// answer used. Read once at start-up.
    static const bool sparse_fast_verify;

    bool IsValidMapping(const VAddr virtual_addr, const u64 size = 0) {
        // FAST_CPU_SPARSE_FAST: the area map's outer bounds never move after construction (areas
        // are only split and merged inside them), so their copies answer the boundary test. The
        // tree took three dependent loads (its head, next to the mutex word every reader writes,
        // then the last and the first area): ~0.4% of Stage B in StreamBuffer::Copy alone.
        VAddr lower = vma_lower;
        VAddr end_addr = vma_upper;
        if (!sparse_fast || sparse_fast_verify) [[unlikely]] {
            const auto end_it = std::prev(vma_map.end());
            end_addr = end_it->first + end_it->second.size;
            lower = vma_map.begin()->first;
            if (sparse_fast_verify) {
                VerifyMappingBounds(lower, end_addr);
            }
        }

        // If the address fails boundary checks, return early.
        if (virtual_addr < lower || virtual_addr >= end_addr) {
            return false;
        }

#if defined(__linux__) && defined(ARCH_X86_64)
        // The Linux driver may already own islands inside those outer bounds.
        // Do not consult the mutable VMA map for single-address fast-path queries.
        if (!driver_gaps.empty() && driver_gaps.find(virtual_addr) != driver_gaps.end()) [[unlikely]] {
            return false;
        }
#endif
        // If size is zero and boundary checks succeed, then skip more robust checking
        if (size == 0) {
            return true;
        }

        // Now make sure the full address range is contained in vma_map.
        auto vma_handle = FindVMA(virtual_addr);
        auto addr_to_check = virtual_addr;
        u64 size_to_validate = size;
        while (vma_handle != vma_map.end() && size_to_validate > 0) {
            const auto offset_in_vma = addr_to_check - vma_handle->second.base;
            const auto size_in_vma =
                std::min<u64>(vma_handle->second.size - offset_in_vma, size_to_validate);
            size_to_validate -= size_in_vma;
            addr_to_check += size_in_vma;
            vma_handle++;

            // Make sure there isn't any gap here
            if (size_to_validate > 0 && vma_handle != vma_map.end() &&
                addr_to_check != vma_handle->second.base) {
                return false;
            }
        }

        // If we reach this point and size to validate is not positive, then this mapping is valid.
        return size_to_validate <= 0;
    }

    // Inspect a small CPU-readable guest span while its mappings are pinned. The visitor
    // must not retain the span or call back into the memory manager.
    template <typename Visitor>
    bool InspectReadableRange(VAddr address, u64 size, Visitor&& visit) {
        std::shared_lock lock{mutex};
        if (!ReadableLocked(address, size)) {
            return false;
        }
        return visit(std::span<const u8>{reinterpret_cast<const u8*>(address), size});
    }

    // Resolve a short chain of guest data pointers under one non-blocking
    // mapping pin. No nested manager calls, waits or escaping spans in visit.
    template <typename Visitor>
    bool TryVisitCpuRanges(Visitor&& visit) {
        std::shared_lock lock{mutex, std::try_to_lock};
        if (!lock) return false;
        const auto range = [&](VAddr address, size_t bytes, bool writable) -> std::span<u8> {
            if (!bytes || address < vma_lower || address >= vma_upper ||
                bytes > vma_upper - address) return {};
            auto it = FindVMA(address);
            const auto end = address + bytes;
            for (auto at = address; at < end; ++it) {
                if (it == vma_map.end() || it->first > at || !HasPhysicalBacking(it->second) ||
                    !True(it->second.prot & MemoryProt::CpuRead) ||
                    (writable && !True(it->second.prot & MemoryProt::CpuWrite))) return {};
                const auto next = it->first + it->second.size;
                if (next <= at) return {};
                at = next;
            }
            return {reinterpret_cast<u8*>(address), bytes};
        };
        return visit([&](VAddr a, size_t n) -> std::span<const u8> { return range(a, n, false); },
                     [&](VAddr a, size_t n) { return range(a, n, true); });
    }

    u64 ClampRangeSize(VAddr virtual_addr, u64 size);

    // A speculative read from a page-fault handler must neither wait for a mapping
    // writer nor fault on the guest's page protections. Visit only a pinned,
    // contiguous slice of the physical backing. The visitor cannot retain the span.
    template <typename Visitor>
    bool TryInspectBacking(VAddr address, u64 size, Visitor&& visit) {
        std::shared_lock lock{mutex, std::try_to_lock};
        if (!lock || !size || address < vma_lower || address >= vma_upper ||
            size > vma_upper - address) {
            return false;
        }
        const auto& area = FindVMA(address)->second;
        const auto offset = address - area.base;
        if (!HasPhysicalBacking(area) || !True(area.prot & MemoryProt::CpuRead) ||
            offset >= area.size || size > area.size - offset) {
            return false;
        }
        auto part = area.phys_areas.upper_bound(offset);
        if (part == area.phys_areas.begin()) {
            return false;
        }
        --part;
        const auto within = offset - part->first;
        const auto& physical = part->second;
        const u64 backing_size = impl.BackingSizeBytes();
        if (within >= physical.size || size > physical.size - within ||
            physical.base >= backing_size || within >= backing_size - physical.base ||
            size > backing_size - physical.base - within) {
            return false;
        }
        visit(std::span<const u8>{impl.BackingBase() + physical.base + within, size});
        return true;
    }

    void SetPrtArea(u32 id, VAddr address, u64 size);

    void CopySparseMemory(VAddr source, u8* dest, u64 size);
    /// A/B switch 1 (FAST_CPU_SPARSE_HOLD, on unless '0'): the mapping lock held shared for a run
    /// of this thread's CopySparseMemory calls (Rasterizer::PrepareConstants: one draw's
    /// constants), which then skip their own lock and release, each an atomic on a line every
    /// reader thread shares. Nothing that waits for another thread or takes the lock exclusively
    /// may run inside one.
    class SparseReadHold {
    public:
        explicit SparseReadHold(MemoryManager& memory);
        ~SparseReadHold();
        SparseReadHold(const SparseReadHold&) = delete;
        SparseReadHold& operator=(const SparseReadHold&) = delete;

    private:
        MemoryManager* held{};
    };
    void QueueSparseMemory(VAddr source, u8* dest, u64 size);
    void CopySparseMemoryBatch(std::span<const ScratchBatch::Range> ranges, u8* dest,
                               std::span<const u32> offsets);


    // Guest-to-guest mirror. Both ranges stay pinned through the last write.
    bool TryMirrorBacking(VAddr dst, VAddr src, u64 size);
    bool TryWriteBacking(void* address, const void* data, u64 size);

    void SetupMemoryRegions(u64 flexible_size, bool use_extended_mem1, bool use_extended_mem2);

    PAddr PoolExpand(PAddr search_start, PAddr search_end, u64 size, u64 alignment);

    PAddr Allocate(PAddr search_start, PAddr search_end, u64 size, u64 alignment, s32 memory_type);

    s32 Free(PAddr phys_addr, u64 size, bool is_checked);

    s32 PoolCommit(VAddr virtual_addr, u64 size, MemoryProt prot, s32 mtype);

    s32 MapMemory(void** out_addr, VAddr virtual_addr, u64 size, MemoryProt prot,
                  MemoryMapFlags flags, VMAType type, std::string_view name = "anon",
                  bool validate_dmem = false, PAddr phys_addr = -1, u64 alignment = 0);

    s32 MapFile(void** out_addr, VAddr virtual_addr, u64 size, MemoryProt prot,
                MemoryMapFlags flags, s32 fd, s64 phys_addr);

    s32 PoolDecommit(VAddr virtual_addr, u64 size);

    s32 UnmapMemory(VAddr virtual_addr, u64 size);

    s32 QueryProtection(VAddr addr, void** start, void** end, u32* prot);

    s32 Protect(VAddr addr, u64 size, MemoryProt prot);

    s64 ProtectBytes(VAddr addr, VirtualMemoryArea& vma_base, u64 size, MemoryProt prot);

    s32 VirtualQuery(VAddr addr, s32 flags, ::Libraries::Kernel::OrbisVirtualQueryInfo* info);

    s32 DirectMemoryQuery(PAddr addr, bool find_next,
                          ::Libraries::Kernel::OrbisQueryInfo* out_info);

    s32 DirectQueryAvailable(PAddr search_start, PAddr search_end, u64 alignment,
                             PAddr* phys_addr_out, u64* size_out);

    s32 GetDirectMemoryType(PAddr addr, s32* directMemoryTypeOut, void** directMemoryStartOut,
                            void** directMemoryEndOut);

    s32 IsStack(VAddr addr, void** start, void** end);

    s32 SetDirectMemoryType(VAddr addr, u64 size, s32 memory_type);

    void NameVirtualRange(VAddr virtual_addr, u64 size, std::string_view name);

    s32 GetMemoryPoolStats(::Libraries::Kernel::OrbisKernelMemoryPoolBlockStats* stats);

    void InvalidateMemory(VAddr addr, u64 size) const;
    /// The game's GPU memory allocator handed [addr, addr + size) out again: what the GPU wrote
    /// there is dead (core/vr/bloodborne_gpu_memory.cpp).
    void NoteFreshGpuRange(VAddr addr, u64 size) const;
    /// Invalidate tracking after a protection change; no texture bytes have been written.
    void InvalidateProtection(VAddr addr, u64 size) const;

private:
    bool ReadableLocked(VAddr address, u64 size) {
        if (!size || address < vma_lower || address >= vma_upper || size > vma_upper - address)
            return false;
        const VAddr end = address + size;
        auto area = FindVMA(address);
        for (VAddr at = address; at < end; ++area) {
            if (area == vma_map.end() || area->first > at || !area->second.IsMapped() ||
                !True(area->second.prot & MemoryProt::CpuRead))
                return false;
            const VAddr next = area->first + area->second.size;
            if (next <= at) return false;
            at = next;
        }
        return true;
    }

    VMAHandle FindVMA(VAddr target) {
        return std::prev(vma_map.upper_bound(target));
    }

    PhysHandle FindDmemArea(PAddr target) {
        return std::prev(dmem_map.upper_bound(target));
    }

    PhysHandle FindFmemArea(PAddr target) {
        return std::prev(fmem_map.upper_bound(target));
    }

    static bool HasPhysicalBacking(const VirtualMemoryArea& vma) {
        return vma.type == VMAType::Direct || vma.type == VMAType::Flexible ||
               vma.type == VMAType::Pooled;
    }

    VMAHandle CreateArea(VAddr virtual_addr, u64 size, MemoryProt prot, MemoryMapFlags flags,
                         VMAType type, std::string_view name, u64 alignment);

    VAddr SearchFree(VAddr virtual_addr, u64 size, u32 alignment);

    VMAHandle MergeAdjacent(VMAMap& map, VMAHandle iter);

    PhysHandle MergeAdjacent(PhysMap& map, PhysHandle iter);

    VMAHandle CarveVMA(VAddr virtual_addr, u64 size);

    PhysHandle CarvePhysArea(PhysMap& map, PAddr addr, u64 size);

    VMAHandle Split(VMAHandle vma_handle, u64 offset_in_vma);

    PhysHandle Split(PhysMap& map, PhysHandle dmem_handle, u64 offset_in_area);

    u64 UnmapBytesFromEntry(VAddr virtual_addr, VirtualMemoryArea vma_base, u64 size);

    s32 UnmapMemoryImpl(VAddr virtual_addr, u64 size);

    /// FAST_CPU_SPARSE_FAST_VERIFY: the tree's bounds against the copies (any thread).
    void VerifyMappingBounds(VAddr lower, VAddr upper) const;
    /// FAST_CPU_SPARSE_FAST_VERIFY: a cached area against the tree's (caller holds the mutex);
    /// false on a mismatch, which is logged.
    bool VerifySparseHit(const ScratchSparse::RangeCache::Entry& hit, VAddr virtual_addr);

private:
    AddressSpace impl;
    PhysMap dmem_map;
    PhysMap fmem_map;
    VMAMap vma_map;
    ScratchSparse::MappingMutex mutex{};
    std::mutex unmap_mutex{};
    u64 total_direct_size{};
    u64 total_flexible_size{};
    u64 flexible_usage{};
    u64 pool_budget{};
    s32 sdk_version{};
    Vulkan::Rasterizer* rasterizer{};
    // FAST_CPU_SPARSE_FAST: the area map's first base and last end, set at construction and
    // never written again (next to fields only the guest's mapping calls write).
    VAddr vma_lower{};
    VAddr vma_upper{};
#if defined(__linux__) && defined(ARCH_X86_64)
    boost::icl::interval_set<VAddr> driver_gaps;
#endif

    struct PrtArea {
        VAddr start;
        VAddr end;
        bool mapped;

        bool Overlaps(VAddr test_address, u64 test_size) const {
            const VAddr overlap_end = test_address + test_size;
            return start < overlap_end && test_address < end;
        }
    };
    std::array<PrtArea, 3> prt_areas{};

    friend class ::Core::Devtools::Widget::MemoryMapViewer;
};

using Memory = Common::Singleton<MemoryManager>;

} // namespace Core
