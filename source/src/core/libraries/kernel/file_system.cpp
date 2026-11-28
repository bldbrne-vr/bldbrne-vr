// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <unordered_map>

#ifdef _WIN32
#include <sys/utime.h>
#else
#include <sys/time.h>
#endif
#include <ranges>
#include <magic_enum/magic_enum.hpp>

#include "common/assert.h"
#include "common/slow_scope.h"
#include "common/error.h"
#include "common/logging/log.h"
#include "common/scope_exit.h"
#include "common/singleton.h"
#include "common/string_util.h"
#include "core/file_sys/devices/console_device.h"
#include "core/file_sys/devices/deci_tty_device.h"
#include "core/file_sys/devices/logger.h"
#include "core/file_sys/devices/nop_device.h"
#include "core/file_sys/devices/random_device.h"
#include "core/file_sys/devices/rng_device.h"
#include "core/file_sys/devices/srandom_device.h"
#include "core/file_sys/devices/urandom_device.h"
#include "core/file_sys/devices/zero_device.h"
#include "core/file_sys/directories/normal_directory.h"
#include "core/file_sys/directories/pfs_directory.h"
#include "core/file_sys/fs.h"
#include "core/file_sys/staged_read.h"
#include "core/file_sys/backends/host_fs.h"
#include "core/file_sys/file_override.h"
#include "core/vr/soft_save.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/kernel/file_system.h"
#include "core/libraries/kernel/orbis_error.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/libs.h"
#include "core/libraries/network/sockets.h"
#include "core/memory.h"
#include "kernel.h"

#ifdef _WIN32
#include <io.h>
#include <winsock2.h>
#else
#include <sys/select.h>
#include <sys/stat.h>
#endif

namespace D = Core::Devices;
namespace fs = std::filesystem;
using FactoryDevice = std::function<std::shared_ptr<D::BaseDevice>(u32, const char*, int, u16)>;

#define GET_DEVICE_FD(fd)                                                                          \
    [](u32, const char*, int, u16) {                                                               \
        return Common::Singleton<Core::FileSys::HandleTable>::Instance()->GetFile(fd)->device;     \
    }

// prefix path, only dev devices
static std::map<std::string, FactoryDevice> available_device = {
    // clang-format off
    {"/dev/stdin", GET_DEVICE_FD(0)},
    {"/dev/stdout", GET_DEVICE_FD(1)},
    {"/dev/stderr", GET_DEVICE_FD(2)},

    {"/dev/fd/0", GET_DEVICE_FD(0)},
    {"/dev/fd/1", GET_DEVICE_FD(1)},
    {"/dev/fd/2", GET_DEVICE_FD(2)},

    {"/dev/deci_stdin", GET_DEVICE_FD(0)},
    {"/dev/deci_stdout", GET_DEVICE_FD(1)},
    {"/dev/deci_stderr", GET_DEVICE_FD(2)},

    {"/dev/null", &D::NopDevice::Create},

    {"/dev/urandom",  &D::URandomDevice::Create },
    {"/dev/random",   &D::RandomDevice::Create },
    {"/dev/srandom",  &D::SRandomDevice::Create },
    {"/dev/console",  &D::ConsoleDevice::Create },
    {"/dev/deci_tty6",&D::DeciTtyDevice::Create },
    {"/dev/deci_tty7",&D::DeciTtyDevice::Create },
    {"/dev/rng",      &D::RngDevice::Create },
    {"/dev/zero",  &D::ZeroDevice::Create },
    // clang-format on
};

namespace Libraries::Kernel {

namespace {

struct FlockKey {
    Common::FS::FileIdentity identity{};
    std::string fallback_name{};

    bool HasIdentity() const {
        return identity.device != 0 || identity.file_lo != 0 || identity.file_hi != 0;
    }

    bool operator==(const FlockKey& o) const {
        if (HasIdentity() && o.HasIdentity()) {
            return identity == o.identity;
        }
        if (!HasIdentity() && !o.HasIdentity()) {
            return fallback_name == o.fallback_name;
        }
        return false;
    }
};

struct FlockKeyHash {
    size_t operator()(const FlockKey& k) const noexcept {
        if (k.HasIdentity()) {
            size_t h = std::hash<u64>{}(k.identity.device);
            h ^= std::hash<u64>{}(k.identity.file_lo) + 0x9e3779b9 + (h << 6) + (h >> 2);
            h ^= std::hash<u64>{}(k.identity.file_hi) + 0x9e3779b9 + (h << 6) + (h >> 2);
            return h;
        }
        return std::hash<std::string>{}(k.fallback_name);
    }
};

struct FlockState {
    std::mutex mtx;
    std::condition_variable cv;
    bool is_exclusive = false;
    Core::FileSys::File* exclusive_owner = nullptr;
    std::unordered_map<Core::FileSys::File*, u32> shared_holders;
    u32 total_waiters = 0;
};

std::mutex g_flock_map_mtx;
std::unordered_map<FlockKey, std::shared_ptr<FlockState>, FlockKeyHash> g_flock_states;

FlockKey GetFileLockKey(Core::FileSys::File* file) {
    if (!file->m_host_name.empty()) {
        if (auto info = Common::FS::GetFileInfo(file->m_host_name)) {
            return FlockKey{.identity = info->identity};
        }
        return FlockKey{.fallback_name = file->m_host_name.string()};
    }
    return FlockKey{.fallback_name = file->m_guest_name};
}

void ReleaseFlockState(Core::FileSys::File* file) {
    const FlockKey key = GetFileLockKey(file);
    std::shared_ptr<FlockState> state;
    {
        std::scoped_lock lock{g_flock_map_mtx};
        auto it = g_flock_states.find(key);
        if (it != g_flock_states.end()) {
            state = it->second;
        }
    }
    if (state) {
        std::scoped_lock lock{state->mtx};
        bool changed = false;
        if (state->is_exclusive && state->exclusive_owner == file) {
            state->is_exclusive = false;
            state->exclusive_owner = nullptr;
            changed = true;
        }
        if (state->shared_holders.erase(file) > 0) {
            changed = true;
        }
        if (changed) {
            state->cv.notify_all();
        }
        if (!state->is_exclusive && state->shared_holders.empty() && state->total_waiters == 0) {
            std::scoped_lock map_lock{g_flock_map_mtx};
            if (!state->is_exclusive && state->shared_holders.empty() &&
                state->total_waiters == 0) {
                g_flock_states.erase(key);
            }
        }
    }
}

} // anonymous namespace

s32 PS4_SYSV_ABI open(const char* raw_path, s32 flags, u16 mode) {
    if (raw_path == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }

    LOG_INFO(Kernel_Fs, "path = {} flags = {:#x} mode = {:#o}", raw_path, flags, mode);

    if (raw_path[0] == '\0') {
        *__Error() = POSIX_ENOENT;
        return -1;
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();

    bool read = (flags & 0x3) == ORBIS_KERNEL_O_RDONLY;
    bool write = (flags & 0x3) == ORBIS_KERNEL_O_WRONLY;
    bool rdwr = (flags & 0x3) == ORBIS_KERNEL_O_RDWR;

    if (!read && !write && !rdwr) {
        // Start by checking for invalid flags.
        *__Error() = POSIX_EINVAL;
        LOG_ERROR(Kernel_Fs, "Opening path {} failed, invalid flags {:#x}", raw_path, flags);
        return -1;
    }

    if (strlen(raw_path) >= ORBIS_MAX_PATH) {
        *__Error() = POSIX_ENAMETOOLONG;
        LOG_ERROR(Kernel_Fs, "Opening path {} failed, path is too long", raw_path);
        return -1;
    }

    bool nonblock = (flags & ORBIS_KERNEL_O_NONBLOCK) != 0;
    bool append = (flags & ORBIS_KERNEL_O_APPEND) != 0;
    // Flags fsync and sync behave the same
    bool sync = (flags & ORBIS_KERNEL_O_SYNC) != 0 || (flags & ORBIS_KERNEL_O_FSYNC) != 0;
    bool create = (flags & ORBIS_KERNEL_O_CREAT) != 0;
    bool truncate = (flags & ORBIS_KERNEL_O_TRUNC) != 0;
    bool excl = (flags & ORBIS_KERNEL_O_EXCL) != 0;
    bool dsync = (flags & ORBIS_KERNEL_O_DSYNC) != 0;
    bool direct = (flags & ORBIS_KERNEL_O_DIRECT) != 0;
    bool directory = (flags & ORBIS_KERNEL_O_DIRECTORY) != 0;

    if (truncate && !write && !rdwr) {
        *__Error() = POSIX_EINVAL;
        LOG_ERROR(Kernel_Fs, "Opening path {} failed, O_TRUNC specified without write access",
                  raw_path);
        return -1;
    }

    if (sync || direct || dsync || nonblock) {
        LOG_WARNING(Kernel_Fs, "flags {:#x} not fully handled", flags);
    }

    const auto sanitized_path = Core::FileSys::MntPoints::SanitizeGuestPath(raw_path);
    if (!sanitized_path) {
        *__Error() = POSIX_EINVAL;
        LOG_ERROR(Kernel_Fs, "Opening path {} failed, invalid path", raw_path);
        return -1;
    }
    const std::string& path = *sanitized_path;
    auto soft_save_io = VR::SoftSave::LockIo(path);
    u32 handle = h->CreateHandle();
    auto* file = h->GetFile(handle);

    if (path.starts_with("/dev/")) {
        for (const auto& [prefix, factory] : available_device) {
            if (path == prefix) {
                file->is_opened = true;
                file->type = Core::FileSys::FileType::Device;
                file->m_guest_name = path;
                file->device = factory(handle, path.data(), flags, mode);
                return handle;
            }
        }
    }

    bool read_only = false;
    bool snapshot_read = false;
    file->m_guest_name = path;
    file->m_host_name = mnt->GetHostPath(file->m_guest_name, &read_only);
    bool exists = mnt->Exists(file->m_guest_name);

    if (create) {
        if (excl && exists) {
            // Error if file exists
            h->DeleteHandle(handle);
            *__Error() = POSIX_EEXIST;
            LOG_ERROR(Kernel_Fs, "Creating {} failed, file already exists", raw_path);
            return -1;
        }

        if (!exists) {
            if (read_only) {
                // Can't create files in a read only directory
                h->DeleteHandle(handle);
                *__Error() = POSIX_EROFS;
                LOG_ERROR(Kernel_Fs, "Creating {} failed, path is read-only", raw_path);
                return -1;
            }
            const auto parent = fs::path(file->m_guest_name).parent_path().generic_string();
            if (!mnt->IsDirectory(parent)) {
                h->DeleteHandle(handle);
                *__Error() = mnt->Exists(parent) ? POSIX_ENOTDIR : POSIX_ENOENT;
                LOG_ERROR(Kernel_Fs, "Creating {} failed, parent is not a directory", raw_path);
                return -1;
            }
            // Create a file if it doesn't exist
            Common::FS::IOFile out(file->m_host_name, Common::FS::FileAccessMode::Create);
            mnt->InvalidateCache(file->m_guest_name);
        }
    } else if (!exists) {
        // If we're not creating a file, and it doesn't exist, return ENOENT
        h->DeleteHandle(handle);
        *__Error() = POSIX_ENOENT;
        LOG_ERROR(Kernel_Fs, "Opening path {} failed, file does not exist", raw_path);
        return -1;
    }

    if (mnt->IsDirectory(file->m_guest_name) || directory) {
        // Directories can be opened even if the directory flag isn't set.
        // In these cases, error behavior is identical to the directory code path.
        directory = true;
    }

    if (directory) {
        if (!mnt->IsDirectory(file->m_guest_name)) {
            // If the opened file is not a directory, return ENOTDIR.
            // This will trigger when create & directory is specified, this is expected.
            h->DeleteHandle(handle);
            *__Error() = POSIX_ENOTDIR;
            LOG_ERROR(Kernel_Fs, "Opening directory {} failed, file is not a directory", raw_path);
            return -1;
        }

        if (write || rdwr) {
            // Cannot open directories with any type of write access
            h->DeleteHandle(handle);
            *__Error() = POSIX_EISDIR;
            LOG_ERROR(Kernel_Fs, "Opening directory {} failed, cannot open directories for writing",
                      raw_path);
            return -1;
        }

        if (truncate) {
            // Cannot open directories with truncate
            h->DeleteHandle(handle);
            *__Error() = POSIX_EISDIR;
            LOG_ERROR(Kernel_Fs, "Opening directory {} failed, cannot truncate directories",
                      raw_path);
            return -1;
        }

        file->type = Core::FileSys::FileType::Directory;
        file->is_opened = true;
        if (file->m_guest_name.starts_with("/app0") || file->m_guest_name.starts_with("/addcont")) {
            // TODO: Properly identify type for paths like "/app0/.."
            file->directory = Core::Directories::PfsDirectory::Create(file->m_guest_name);
        } else {
            file->directory = Core::Directories::NormalDirectory::Create(file->m_guest_name);
        }
    } else {
        file->type = Core::FileSys::FileType::Regular;

        // Reject writes to read-only mounts up front, so we can report
        // the right errno instead of a generic open failure.
        if ((write || rdwr || truncate) && read_only) {
            h->DeleteHandle(handle);
            *__Error() = POSIX_EROFS;
            LOG_ERROR(Kernel_Fs, "Opening {} for writing failed, path is read-only", raw_path);
            return -1;
        }

        // Map the guest open flags onto a single host access mode.
        Common::FS::FileAccessMode access_mode;
        if (read) {
            access_mode = Common::FS::FileAccessMode::Read;
        } else if (write) {
            access_mode =
                append ? Common::FS::FileAccessMode::Append : Common::FS::FileAccessMode::Write;
        } else if (rdwr) {
            access_mode = append ? Common::FS::FileAccessMode::ReadAppend
                                 : Common::FS::FileAccessMode::ReadWrite;
        } else {
            access_mode = Common::FS::FileAccessMode::Read;
        }

        const auto snapshot_source = VR::SoftSave::ReadOverride(
            file->m_guest_name, read && !write && !rdwr && !truncate && !create && !append);
        snapshot_read = !snapshot_source.empty();
        if (snapshot_read) {
            file->m_host_name = snapshot_source;
            file->handle = std::make_unique<Core::FileSys::HostFile>(
                snapshot_source, Common::FS::FileAccessMode::Read, true);
        } else {
            file->handle = mnt->Open(file->m_guest_name, access_mode);
        }
        if (!file->handle || !file->handle->IsOpen()) {
            h->DeleteHandle(handle);
            auto mount = mnt->GetMount(raw_path);
            *__Error() =
                mount ? (write || rdwr || truncate) && mount->read_only ? POSIX_EROFS : POSIX_EIO
                      : POSIX_EINVAL;
            LOG_ERROR(Kernel_Fs, "Opening {} failed, backend did not serve the file", raw_path);
            return -1;
        }

        if (truncate) {
            if (auto* host = file->handle->GetHostFile()) {
                host->SetSize(0);
            }
        }
    }

    file->is_opened = true;
    if (file->type == Core::FileSys::FileType::Regular) {
        VR::SoftSave::NoteOpen(handle, file->m_guest_name, write || rdwr || truncate, snapshot_read);
    }
    return handle;
}

s32 PS4_SYSV_ABI posix_open(const char* filename, s32 flags, u16 mode) {
    return open(filename, flags, mode);
}

s32 PS4_SYSV_ABI sceKernelOpen(const char* path, s32 flags, /* SceKernelMode*/ u16 mode) {
    s32 result = open(path, flags, mode);
    if (result < 0) {
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI close(s32 fd) {
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }
    if (fd < 3) {
        *__Error() = POSIX_EPERM;
        return -1;
    }
    auto soft_save_io = VR::SoftSave::LockIo(file->m_guest_name);
    ReleaseFlockState(file);
    if (file->type == Core::FileSys::FileType::Regular) {
        file->handle.reset();
    } else if (file->type == Core::FileSys::FileType::Socket) {
        file->socket->Close();
    } else if (file->type == Core::FileSys::FileType::Equeue) {
        CloseEqueue(fd); // upstream #5783: the queue's waiters end and it leaves the map
    }
    file->is_opened = false;
    LOG_INFO(Kernel_Fs, "Closing {}", file->m_guest_name);
    VR::SoftSave::NoteClose(fd, file->m_guest_name);
    // FIXME: Lock file mutex before deleting it?
    h->DeleteHandle(fd);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI posix_close(s32 fd) {
    return close(fd);
}

s32 PS4_SYSV_ABI sceKernelClose(s32 fd) {
    s32 result = close(fd);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s64 PS4_SYSV_ABI write(s32 fd, const void* buf, u64 nbytes) {
    if (nbytes > 0 && buf == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    std::scoped_lock lk{file->m_mutex};
    if (file->type == Core::FileSys::FileType::Device) {
        s64 result = file->device->write(buf, nbytes);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    } else if (file->type == Core::FileSys::FileType::Socket) {
        // Socket functions handle errnos internally.
        return file->socket->SendPacket(buf, nbytes, 0, nullptr, 0);
    } else if (file->type == Core::FileSys::FileType::Directory) {
        *__Error() = POSIX_EISDIR;
        return -1;
    }

    if (file->IsReadOnly()) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    return file->Write(buf, nbytes);
}

s64 PS4_SYSV_ABI posix_write(s32 fd, const void* buf, u64 nbytes) {
    return write(fd, buf, nbytes);
}

s64 PS4_SYSV_ABI sceKernelWrite(s32 fd, const void* buf, u64 nbytes) {
    s64 result = write(fd, buf, nbytes);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s64 ReadFile(Core::FileSys::File* file, void* buf, u64 nbytes) {
    Common::Slow::Scope slow{Common::Slow::FileRead, nbytes};
    const auto result = Core::FileSys::ThreadReadBuffer().Copy(buf, nbytes,
        [file](u8* data, size_t size) { return file->Read(data, size); },
        [](VAddr addr, u64 size) { Core::Memory::Instance()->InvalidateMemory(addr, size); });
    if (!result) {
        *__Error() = POSIX_ENOMEM;
        return -1;
    }
    return *result;
}

s64 PS4_SYSV_ABI readv(s32 fd, const OrbisKernelIovec* iov, s32 iovcnt) {
    if (iovcnt <= 0 || iovcnt > 1024) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }
    if (iov == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    std::scoped_lock lk{file->m_mutex};
    if (file->type == Core::FileSys::FileType::Device) {
        s64 result = file->device->readv(iov, iovcnt);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    } else if (file->type == Core::FileSys::FileType::Directory) {
        s64 result = file->directory->readv(iov, iovcnt);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    }

    if (file->IsWriteOnly()) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    s64 total_read = 0;
    for (s32 i = 0; i < iovcnt; i++) {
        if (iov[i].iov_len == 0) {
            continue;
        }
        if (iov[i].iov_base == nullptr) {
            *__Error() = POSIX_EFAULT;
            return -1;
        }
        s64 bytes = ReadFile(file, iov[i].iov_base, iov[i].iov_len);
        if (bytes < 0) {
            return total_read > 0 ? total_read : -1;
        }
        total_read += bytes;
        if (static_cast<u64>(bytes) < iov[i].iov_len) {
            break;
        }
    }
    return total_read;
}

s64 PS4_SYSV_ABI posix_readv(s32 fd, const OrbisKernelIovec* iov, s32 iovcnt) {
    return readv(fd, iov, iovcnt);
}

s64 PS4_SYSV_ABI sceKernelReadv(s32 fd, const OrbisKernelIovec* iov, s32 iovcnt) {
    s64 result = readv(fd, iov, iovcnt);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s64 PS4_SYSV_ABI writev(s32 fd, const OrbisKernelIovec* iov, s32 iovcnt) {
    if (iovcnt <= 0 || iovcnt > 1024) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }
    if (iov == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    std::scoped_lock lk{file->m_mutex};

    if (file->type == Core::FileSys::FileType::Device) {
        s64 result = file->device->writev(iov, iovcnt);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    } else if (file->type == Core::FileSys::FileType::Directory) {
        *__Error() = POSIX_EISDIR;
        return -1;
    }

    if (file->IsReadOnly()) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    s64 total_written = 0;
    for (s32 i = 0; i < iovcnt; i++) {
        if (iov[i].iov_len == 0) {
            continue;
        }
        if (iov[i].iov_base == nullptr) {
            *__Error() = POSIX_EFAULT;
            return -1;
        }
        s64 bytes = file->Write(iov[i].iov_base, iov[i].iov_len);
        if (bytes < 0) {
            return total_written > 0 ? total_written : -1;
        }
        total_written += bytes;
        if (static_cast<u64>(bytes) < iov[i].iov_len) {
            break;
        }
    }
    return total_written;
}

s64 PS4_SYSV_ABI posix_writev(s32 fd, const OrbisKernelIovec* iov, s32 iovcnt) {
    return writev(fd, iov, iovcnt);
}

s64 PS4_SYSV_ABI sceKernelWritev(s32 fd, const OrbisKernelIovec* iov, s32 iovcnt) {
    s64 result = writev(fd, iov, iovcnt);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s64 PS4_SYSV_ABI posix_lseek(s32 fd, s64 offset, s32 whence) {
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    std::scoped_lock lk{file->m_mutex};
    if (file->type == Core::FileSys::FileType::Device) {
        s64 result = file->device->lseek(offset, whence);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    } else if (file->type == Core::FileSys::FileType::Directory) {
        s64 result = file->directory->lseek(offset, whence);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    }

    Common::FS::SeekOrigin origin{};
    if (whence == 0) {
        origin = Common::FS::SeekOrigin::SetOrigin;
    } else if (whence == 1) {
        origin = Common::FS::SeekOrigin::CurrentPosition;
    } else if (whence == 2) {
        origin = Common::FS::SeekOrigin::End;
    } else if (whence == 3 || whence == 4) {
        // SEEK_DATA / SEEK_HOLE not supported by the backend
        *__Error() = POSIX_ENOTTY;
        return -1;
    } else {
        // whence parameter is invalid
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    if (!file->Seek(offset, origin)) {
        if (errno != 0) {
            // Seek failed in platform-specific code, errno needs to be converted.
            SetPosixErrno(errno);
            return -1;
        }
        // Shouldn't be possible, but just in case.
        return -1;
    }

    s64 result = file->Tell();
    if (result < 0) {
        // Tell failed in platform-specific code, errno needs to be converted.
        SetPosixErrno(errno);
        return -1;
    }
    return result;
}

s64 PS4_SYSV_ABI sceKernelLseek(s32 fd, s64 offset, s32 whence) {
    s64 result = posix_lseek(fd, offset, whence);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s64 PS4_SYSV_ABI read(s32 fd, void* buf, u64 nbytes) {
    if (nbytes > 0 && buf == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    std::scoped_lock lk{file->m_mutex};
    if (file->type == Core::FileSys::FileType::Device) {
        s64 result = file->device->read(buf, nbytes);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    } else if (file->type == Core::FileSys::FileType::Directory) {
        s64 result = file->directory->read(buf, nbytes);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    } else if (file->type == Core::FileSys::FileType::Socket) {
        // Socket functions handle errnos internally.
        return file->socket->ReceivePacket(buf, nbytes, 0, nullptr, 0);
    }

    if (file->IsWriteOnly()) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    return ReadFile(file, buf, nbytes);
}

s64 PS4_SYSV_ABI posix_read(s32 fd, void* buf, u64 nbytes) {
    return read(fd, buf, nbytes);
}

s64 PS4_SYSV_ABI sceKernelRead(s32 fd, void* buf, u64 nbytes) {
    s64 result = read(fd, buf, nbytes);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_mkdir(const char* path, u16 mode) {
    if (path == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    auto soft_save_io = VR::SoftSave::LockIo(path);
    LOG_INFO(Kernel_Fs, "path = {} mode = {:#o}", path, mode);
    if (strlen(path) >= ORBIS_MAX_PATH) {
        *__Error() = POSIX_ENAMETOOLONG;
        return -1;
    }
    std::string sanitized_path(path);
    while (sanitized_path.length() > 1 && sanitized_path.back() == '/') {
        sanitized_path.pop_back();
    }

    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    bool ro = false;
    const auto dir_name = mnt->GetHostPath(sanitized_path, &ro);
    LOG_INFO(Kernel_Fs, "path = {} -> host = {}", path, dir_name.string());

    if (mnt->Exists(sanitized_path)) {
        *__Error() = POSIX_EEXIST;
        return -1;
    }

    if (ro) {
        *__Error() = POSIX_EROFS;
        return -1;
    }

    const auto parent = fs::path(sanitized_path).parent_path().generic_string();
    if (!mnt->IsDirectory(parent)) {
        *__Error() = mnt->Exists(parent) ? POSIX_ENOTDIR : POSIX_ENOENT;
        return -1;
    }

    std::error_code ec;
    if (dir_name.empty() || !fs::create_directory(dir_name, ec)) {
        if (ec == std::errc::no_such_file_or_directory) {
            *__Error() = POSIX_ENOENT;
            return -1;
        }
        *__Error() = (ec.value() == EACCES || ec.value() == EPERM) ? POSIX_EACCES : POSIX_EIO;
        return -1;
    }

    mnt->InvalidateCache(sanitized_path);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelMkdir(const char* path, u16 mode) {
    s32 result = posix_mkdir(path, mode);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_rmdir(const char* path) {
    if (path == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    auto soft_save_io = VR::SoftSave::LockIo(path ? path : "");
    if (strlen(path) >= ORBIS_MAX_PATH) {
        *__Error() = POSIX_ENAMETOOLONG;
        return -1;
    }
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    bool ro = false;

    std::string sanitized_path(path);
    while (sanitized_path.length() > 1 && sanitized_path.back() == '/') {
        sanitized_path.pop_back();
    }

    const auto* mount = mnt->GetMount(sanitized_path);
    if (sanitized_path == "/" || (mount && sanitized_path == mount->mount)) {
        LOG_WARNING(Kernel_Fs, "Cannot remove mount point '{}'", sanitized_path);
        *__Error() = POSIX_EBUSY;
        return -1;
    }

    const fs::path dir_name = mnt->GetHostPath(sanitized_path, &ro);
    LOG_INFO(Kernel_Fs, "path = {} -> host = {}", path, dir_name.string());

    if (ro) {
        *__Error() = POSIX_EROFS;
        return -1;
    }

    std::error_code ec;
    if (dir_name.empty() || !fs::exists(dir_name, ec)) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }

    if (!fs::is_directory(dir_name, ec)) {
        *__Error() = POSIX_ENOTDIR;
        return -1;
    }

    fs::remove(dir_name, ec);

    if (ec == std::errc::directory_not_empty) {
        *__Error() = POSIX_ENOTEMPTY;
        return -1;
    }
    if (ec) {
        LOG_ERROR(Kernel_Fs, "remove failed: {}", ec.message());
        *__Error() = (ec.value() == EACCES || ec.value() == EPERM) ? POSIX_EACCES : POSIX_EIO;
        return -1;
    }
    mnt->InvalidateCache(sanitized_path);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelRmdir(const char* path) {
    s32 result = posix_rmdir(path);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_access(const char* path, s32 mode) {
    if (path == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    if (path[0] == '\0') {
        *__Error() = POSIX_ENOENT;
        return -1;
    }
    LOG_INFO(Kernel_Fs, "(PARTIAL) path = {}, mode = {}", path, mode);
    if (strlen(path) >= ORBIS_MAX_PATH) {
        *__Error() = POSIX_ENAMETOOLONG;
        return -1;
    }

    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    const bool is_root = strncmp(path, "/", 2) == 0;
    if (is_root) {
        LOG_WARNING(Kernel_Fs, "Checking accessibility of filesystem root");
        if (mode & ORBIS_KERNEL_W_OK) {
            *__Error() = POSIX_EROFS;
            return -1;
        }
        return ORBIS_OK;
    }

    const bool is_dir = mnt->IsDirectory(path);
    const bool is_file = !is_dir && mnt->Exists(path);
    if (!is_dir && !is_file) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }

    if (mode & ORBIS_KERNEL_W_OK) {
        bool ro = false;
        mnt->GetHostPath(path, &ro);
        if (ro) {
            *__Error() = POSIX_EROFS;
            return -1;
        }
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI posix_chdir(const char* path) {
    if (path == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    LOG_DEBUG(Kernel_Fs, "path = {} denied in sandbox", path);
    *__Error() = POSIX_EPERM;
    return -1;
}

s32 PS4_SYSV_ABI posix_stat(const char* path, OrbisKernelStat* sb) {
    if (path == nullptr || sb == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    if (path[0] == '\0') {
        *__Error() = POSIX_ENOENT;
        return -1;
    }
    LOG_DEBUG(Kernel_Fs, "(PARTIAL) path = {}", path);
    if (strlen(path) >= ORBIS_MAX_PATH) {
        *__Error() = POSIX_ENAMETOOLONG;
        return -1;
    }
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    bool is_read_only = false;
    const auto path_name = mnt->GetHostPath(path, &is_read_only);
    std::memset(sb, 0, sizeof(OrbisKernelStat));

    const bool is_dir = mnt->IsDirectory(path);
    const bool is_file = !is_dir && mnt->Exists(path);
    const bool is_root = strncmp(path, "/", 2) == 0;
    if (!is_dir && !is_file && !is_root) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }
    if (is_root) {
        LOG_WARNING(Kernel_Fs, "Attempting to access filesystem root");
        sb->st_mode = 0000777u | 0040000u;
        sb->st_ino = 2;
        sb->st_nlink = 2;
        sb->st_size = 65536;
        sb->st_blksize = 65536;
        sb->st_blocks = 128;
        return ORBIS_OK;
    }

    // get the difference between file clock and system clock
    const auto now_sys = std::chrono::system_clock::now();
    const auto now_file = fs::file_time_type::clock::now();
    // calculate the file modified time
    std::error_code ec;
    const auto mtime =
        fs::exists(path_name, ec) ? fs::last_write_time(path_name, ec) : fs::file_time_type{};
    const auto mtimestamp = now_sys + (mtime - now_file);

    // A directory's identity and dates (upstream #5701); a file's are read below, through the
    // fork's save-file and override-aware paths.
    Core::FileSys::FileStat fst{};
    const bool exists = is_dir && mnt->Stat(path, fst);

    if (exists && fst.inode != 0) {
        sb->st_ino = fst.inode;
        sb->st_size = static_cast<s64>(fst.size);
        if (fst.mtime_sec != 0 || fst.mtime_nsec != 0) {
            sb->st_mtim.tv_sec = fst.mtime_sec;
            sb->st_mtim.tv_nsec = fst.mtime_nsec;
            sb->st_atim.tv_sec = fst.atime_sec;
            sb->st_atim.tv_nsec = fst.atime_nsec;
            sb->st_ctim.tv_sec = fst.ctime_sec;
            sb->st_ctim.tv_nsec = fst.ctime_nsec;
        } else {
            sb->st_mtim.tv_sec =
                std::chrono::duration_cast<std::chrono::seconds>(mtimestamp.time_since_epoch())
                    .count();
        }
    }

    if (is_dir) {
        sb->st_mode = 0000777u | 0040000u;
        sb->st_nlink = 2;
        sb->st_size = 65536;
        sb->st_blksize = 65536;
        sb->st_blocks = 128;
    } else {
        sb->st_mode = (is_read_only ? 0000555u : 0000666u) | 0100000u;
        sb->st_nlink = 1;
        // A save file: its size and times from the path, as HostFile::Stat reports them. A second
        // handle opened here denies writers, so on Windows it failed while the game held the file
        // open to write it - logged as "permission denied" at every save (2026-11-03; the save
        // itself was written, this fell back to the size on disk). Other paths keep the open: a
        // file the emulator serves itself (file_override.h) differs from the one on disk.
        Core::FileSys::FileStat fst{};
        bool save_file = false;
        if (std::error_code save_ec; std::string_view{path}.starts_with("/savedata") &&
                                     fs::is_regular_file(path_name, save_ec)) {
            const auto size = fs::file_size(path_name, save_ec);
            save_file = !save_ec;
            if (save_file) {
                fst.size = size;
                Core::FileSys::HostFile::StatTimes(path_name, fst);
                // Its stable identity (upstream #5309), read without opening it for access.
                if (const auto info = Common::FS::GetFileInfo(path_name)) {
                    fst.inode = Core::FileSys::GetGuestInode(
                                    Core::FileSys::FileIdentity{.host = info->identity})
                                    .value_or(0);
                }
            }
        }
        std::unique_ptr<Core::FileSys::IFile> handle;
        if (!save_file) {
            // (A stat's open: a switched layer decides as for the open that follows, which it
            // keeps, and counts no load: file_override.h FileOverrideStatScope.)
            const Core::FileSys::FileOverrideStatScope stat_scope;
            handle = mnt->Open(path, /*writable=*/false);
            if (handle) {
                handle->Stat(fst);
            }
        }
        if (save_file || handle) {
            // A file the emulator serves itself (file_override.h) has no host identity: 0 keeps
            // the default rather than failing the call.
            if (fst.inode != 0) {
                sb->st_ino = fst.inode;
            }
            sb->st_size = static_cast<s64>(fst.size);
            if (fst.mtime_sec != 0 || fst.mtime_nsec != 0) {
                sb->st_mtim.tv_sec = fst.mtime_sec;
                sb->st_mtim.tv_nsec = fst.mtime_nsec;
                sb->st_atim.tv_sec = fst.atime_sec;
                sb->st_atim.tv_nsec = fst.atime_nsec;
                sb->st_ctim.tv_sec = fst.ctime_sec;
                sb->st_ctim.tv_nsec = fst.ctime_nsec;
            } else {
                sb->st_mtim.tv_sec =
                    std::chrono::duration_cast<std::chrono::seconds>(mtimestamp.time_since_epoch())
                        .count();
            }
        } else {
            sb->st_mtim.tv_sec =
                std::chrono::duration_cast<std::chrono::seconds>(mtimestamp.time_since_epoch())
                    .count();
        }
        sb->st_blksize = is_read_only ? 65536 : 32768;
        sb->st_blocks = (sb->st_size + 511) / 512;
        // TODO incomplete
    }

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI posix_lstat(const char* path, OrbisKernelStat* sb) {
    return posix_stat(path, sb);
}

s32 PS4_SYSV_ABI sceKernelStat(const char* path, OrbisKernelStat* sb) {
    s32 result = posix_stat(path, sb);
    if (result < 0) {
        if (*__Error() == POSIX_ENOENT) {
            LOG_INFO(Kernel_Fs, "no entry for {}", path);
        } else {
            LOG_ERROR(Kernel_Fs, "error = {} for {}", *__Error(), path);
        }
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI sceKernelCheckReachability(const char* path) {
    if (path == nullptr || path[0] != '/') {
        return ORBIS_KERNEL_ERROR_ENOENT;
    }

    const std::string_view view{path};
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    auto is_virtual_device_dir = [](const std::string& dir) {
        for (const auto& prefix : available_device | std::views::keys) {
            if (prefix.size() > dir.size() && prefix.starts_with(dir) &&
                prefix[dir.size()] == '/') {
                return true;
            }
        }
        return false;
    };
    auto resolve_component = [mnt](const std::string& parent_dir, std::string_view comp,
                                   bool require_dir, std::string& out_name) -> bool {
        auto dir = mnt->OpenDir(parent_dir.empty() ? "/" : parent_dir);
        if (!dir) {
            return false;
        }
        const std::string lower_comp = Common::ToLower(comp);
        u32 ci_count = 0;
        Core::FileSys::DirEntry ci_entry{};
        Core::FileSys::DirEntry entry{};
        while (dir->Next(entry)) {
            if (entry.name == comp) {
                if (require_dir && !entry.is_directory) {
                    return false;
                }
                out_name = entry.name;
                return true;
            }
            if (Common::ToLower(entry.name) == lower_comp) {
                ++ci_count;
                if (ci_count == 1) {
                    ci_entry = entry;
                }
            }
        }
        if (ci_count == 1 && (!require_dir || ci_entry.is_directory)) {
            out_name = ci_entry.name;
            return true;
        }
        return false;
    };

    std::string cur;
    cur.reserve(ORBIS_MAX_PATH);
    size_t pos = 0;

    while (pos < view.size()) {
        while (pos < view.size() && view[pos] == '/') {
            ++pos;
        }
        if (pos >= view.size()) {
            break;
        }
        const size_t end = view.find('/', pos);
        const bool has_slash = (end != std::string_view::npos);
        const std::string_view comp = view.substr(pos, has_slash ? end - pos : view.size() - pos);
        pos = has_slash ? end + 1 : view.size();

        if (comp == ".") {
            continue;
        }
        if (comp == "..") {
            const size_t slash = cur.rfind('/');
            cur.resize(slash == std::string::npos ? 0 : slash);
            continue;
        }
        if (comp.size() > 255 || cur.size() + 1 + comp.size() >= ORBIS_MAX_PATH) {
            return ORBIS_KERNEL_ERROR_ENOENT;
        }

        std::string resolved;
        const std::string candidate = cur + "/" + std::string(comp);
        if (has_slash) {
            if (is_virtual_device_dir(candidate)) {
                cur = candidate;
            } else if (resolve_component(cur, comp, true, resolved)) {
                cur.push_back('/');
                cur.append(resolved);
            } else {
                return ORBIS_KERNEL_ERROR_ENOENT;
            }
        } else {
            if (available_device.contains(candidate) || is_virtual_device_dir(candidate) ||
                resolve_component(cur, comp, false, resolved)) {
                return ORBIS_OK;
            }
            return ORBIS_KERNEL_ERROR_ENOENT;
        }
    }

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI fstat(s32 fd, OrbisKernelStat* sb) {
    LOG_DEBUG(Kernel_Fs, "(PARTIAL) fd = {}", fd);
    if (sb == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }
    std::memset(sb, 0, sizeof(OrbisKernelStat));

    switch (file->type) {
    case Core::FileSys::FileType::Device: {
        s32 result = file->device->fstat(sb);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    }
    case Core::FileSys::FileType::Regular: {
        const bool is_read_only = file->handle ? file->handle->IsReadOnly() : file->IsReadOnly();
        sb->st_mode = (is_read_only ? 0000555u : 0000666u) | 0100000u;
        sb->st_nlink = 1;
        sb->st_blksize = is_read_only ? 65536 : 32768;
        Core::FileSys::FileStat fst{};
        if (file->handle) {
            file->handle->Stat(fst);
        }
        // An emulator-served file (file_override.h) has no inode: keep the default, as stat does.
        if (fst.inode != 0) {
            sb->st_ino = fst.inode;
        }
        sb->st_size = static_cast<s64>(fst.size);
        sb->st_blocks = (sb->st_size + 511) / 512;
        sb->st_mtim.tv_sec = fst.mtime_sec;
        sb->st_mtim.tv_nsec = fst.mtime_nsec;
        sb->st_atim.tv_sec = fst.atime_sec;
        sb->st_atim.tv_nsec = fst.atime_nsec;
        sb->st_ctim.tv_sec = fst.ctime_sec;
        sb->st_ctim.tv_nsec = fst.ctime_nsec;
        // TODO incomplete
        break;
    }
    case Core::FileSys::FileType::Directory: {
        s32 result = file->directory->fstat(sb);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        sb->st_nlink = 2;
        return result;
    }
    case Core::FileSys::FileType::Socket: {
        // Socket functions handle errnos internally
        return file->socket->fstat(sb);
    }
    case Core::FileSys::FileType::Epoll:
    case Core::FileSys::FileType::Resolver:
    case Core::FileSys::FileType::Equeue: {
        const s32 result = FstatEqueue(fd, sb);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    }
    default:
        UNREACHABLE_MSG("{}", u32(file->type.load()));
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI posix_fstat(s32 fd, OrbisKernelStat* sb) {
    return fstat(fd, sb);
}

s32 PS4_SYSV_ABI sceKernelFstat(s32 fd, OrbisKernelStat* sb) {
    s32 result = fstat(fd, sb);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_ftruncate(s32 fd, s64 length) {
    if (length < 0) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);

    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    if (file->type == Core::FileSys::FileType::Device) {
        s32 result = file->device->ftruncate(length);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    }

    if (file->type == Core::FileSys::FileType::Directory ||
        (file->handle && file->handle->IsReadOnly())) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    if (file->m_host_name.empty()) {
        *__Error() = POSIX_EACCES;
        return -1;
    }
    auto* host = file->GetHostFile();
    if (host == nullptr) {
        *__Error() = POSIX_EROFS;
        return -1;
    }
    if (!host->SetSize(length)) {
        *__Error() = POSIX_EIO;
        return -1;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelFtruncate(s32 fd, s64 length) {
    s32 result = posix_ftruncate(fd, length);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_truncate(const char* path, s64 length) {
    if (!path) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    if (strlen(path) >= ORBIS_MAX_PATH) {
        *__Error() = POSIX_ENAMETOOLONG;
        return -1;
    }
    if (length < 0) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    if (!mnt->Exists(path)) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }
    if (mnt->IsDirectory(path)) {
        *__Error() = POSIX_EISDIR;
        return -1;
    }

    bool ro = false;
    const auto host_path = mnt->GetHostPath(path, &ro);
    if (ro) {
        *__Error() = POSIX_EROFS;
        return -1;
    }
    if (host_path.empty()) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }

    std::error_code ec;
    fs::resize_file(host_path, static_cast<u64>(length), ec);
    if (ec) {
        *__Error() = NativeToPosixErrno(ec.value());
        return -1;
    }
    return 0;
}

s32 PS4_SYSV_ABI sceKernelTruncate(const char* path, s64 length) {
    s32 result = posix_truncate(path, length);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "path = {}, length = {}, error = {}", path ? path : "(null)", length,
                  *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_chmod(const char* path, u32 mode) {
    if (!path) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    if (strlen(path) >= ORBIS_MAX_PATH) {
        *__Error() = POSIX_ENAMETOOLONG;
        return -1;
    }

    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    if (!mnt->Exists(path)) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }

    bool ro = false;
    const auto host_path = mnt->GetHostPath(path, &ro);
    if (ro) {
        *__Error() = POSIX_EROFS;
        return -1;
    }
    if (host_path.empty()) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }

    std::error_code ec;
    const auto host_perms =
        static_cast<fs::perms>(mode & 07777) | fs::perms::owner_read | fs::perms::owner_write;
    fs::permissions(host_path, host_perms, ec);
    if (ec) {
        *__Error() = NativeToPosixErrno(ec.value());
        return -1;
    }
    return 0;
}

s32 PS4_SYSV_ABI sceKernelChmod(const char* path, u32 mode) {
    s32 result = posix_chmod(path, mode);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "path = {}, mode = {:o}, error = {}", path ? path : "(null)", mode,
                  *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_fchmod(s32 fd, u32 mode) {
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    if (file->type != Core::FileSys::FileType::Regular &&
        file->type != Core::FileSys::FileType::Directory) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    const auto* mount = mnt->GetMount(file->m_guest_name);
    if (mount && mount->read_only) {
        *__Error() = POSIX_EROFS;
        return -1;
    }

    if (file->m_host_name.empty()) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    std::error_code ec;
    const auto host_perms =
        static_cast<fs::perms>(mode & 07777) | fs::perms::owner_read | fs::perms::owner_write;
    fs::permissions(file->m_host_name, host_perms, ec);
    if (ec) {
        *__Error() = NativeToPosixErrno(ec.value());
        return -1;
    }

    return 0;
}

s32 PS4_SYSV_ABI sceKernelFchmod(s32 fd, u32 mode) {
    s32 result = posix_fchmod(fd, mode);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "fd = {}, mode = {:o}, error = {}", fd, mode, *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_utimes(const char* path, const OrbisKernelTimeval* times) {
    if (!path) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    if (strlen(path) >= ORBIS_MAX_PATH) {
        *__Error() = POSIX_ENAMETOOLONG;
        return -1;
    }

    if (times) {
        if (times[0].tv_usec < 0 || times[0].tv_usec >= 1'000'000 || times[1].tv_usec < 0 ||
            times[1].tv_usec >= 1'000'000) {
            *__Error() = POSIX_EINVAL;
            return -1;
        }
    }

    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    if (!mnt->Exists(path)) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }

    bool ro = false;
    const auto host_path = mnt->GetHostPath(path, &ro);
    if (ro) {
        *__Error() = POSIX_EROFS;
        return -1;
    }
    if (host_path.empty()) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }

#ifdef _WIN32
    if (times) {
        struct __utimbuf64 ubuf;
        ubuf.actime = times[0].tv_sec;
        ubuf.modtime = times[1].tv_sec;
        if (_wutime64(host_path.c_str(), &ubuf) != 0) {
            *__Error() = NativeToPosixErrno(errno);
            return -1;
        }
    } else {
        if (_wutime64(host_path.c_str(), nullptr) != 0) {
            *__Error() = NativeToPosixErrno(errno);
            return -1;
        }
    }
#else
    if (times) {
        struct timeval tv[2];
        tv[0].tv_sec = static_cast<time_t>(times[0].tv_sec);
        tv[0].tv_usec = static_cast<suseconds_t>(times[0].tv_usec);
        tv[1].tv_sec = static_cast<time_t>(times[1].tv_sec);
        tv[1].tv_usec = static_cast<suseconds_t>(times[1].tv_usec);
        if (::utimes(host_path.c_str(), tv) != 0) {
            *__Error() = NativeToPosixErrno(errno);
            return -1;
        }
    } else {
        if (::utimes(host_path.c_str(), nullptr) != 0) {
            *__Error() = NativeToPosixErrno(errno);
            return -1;
        }
    }
#endif

    return 0;
}

s32 PS4_SYSV_ABI sceKernelUtimes(const char* path, const OrbisKernelTimeval* times) {
    s32 result = posix_utimes(path, times);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "path = {}, error = {}", path ? path : "(null)", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_futimes(s32 fd, const OrbisKernelTimeval* times) {
    if (times) {
        if (times[0].tv_usec < 0 || times[0].tv_usec >= 1'000'000 || times[1].tv_usec < 0 ||
            times[1].tv_usec >= 1'000'000) {
            *__Error() = POSIX_EINVAL;
            return -1;
        }
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    if (file->type != Core::FileSys::FileType::Regular &&
        file->type != Core::FileSys::FileType::Directory) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    const auto* mount = mnt->GetMount(file->m_guest_name);
    if (mount && mount->read_only) {
        *__Error() = POSIX_EROFS;
        return -1;
    }

    if (file->m_host_name.empty()) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

#ifdef _WIN32
    if (times) {
        struct __utimbuf64 ubuf;
        ubuf.actime = times[0].tv_sec;
        ubuf.modtime = times[1].tv_sec;
        if (_wutime64(file->m_host_name.c_str(), &ubuf) != 0) {
            *__Error() = NativeToPosixErrno(errno);
            return -1;
        }
    } else {
        if (_wutime64(file->m_host_name.c_str(), nullptr) != 0) {
            *__Error() = NativeToPosixErrno(errno);
            return -1;
        }
    }
#else
    if (times) {
        struct timeval tv[2];
        tv[0].tv_sec = static_cast<time_t>(times[0].tv_sec);
        tv[0].tv_usec = static_cast<suseconds_t>(times[0].tv_usec);
        tv[1].tv_sec = static_cast<time_t>(times[1].tv_sec);
        tv[1].tv_usec = static_cast<suseconds_t>(times[1].tv_usec);
        if (::utimes(file->m_host_name.c_str(), tv) != 0) {
            *__Error() = NativeToPosixErrno(errno);
            return -1;
        }
    } else {
        if (::utimes(file->m_host_name.c_str(), nullptr) != 0) {
            *__Error() = NativeToPosixErrno(errno);
            return -1;
        }
    }
#endif

    return 0;
}

s32 PS4_SYSV_ABI sceKernelFutimes(s32 fd, const OrbisKernelTimeval* times) {
    s32 result = posix_futimes(fd, times);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "fd = {}, error = {}", fd, *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_rename(const char* from, const char* to) {
    if (from == nullptr || to == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    if (from[0] == '\0' || to[0] == '\0') {
        *__Error() = POSIX_ENOENT;
        return -1;
    }
    if (strlen(from) >= ORBIS_MAX_PATH || strlen(to) >= ORBIS_MAX_PATH) {
        *__Error() = POSIX_ENAMETOOLONG;
        return -1;
    }
    auto soft_save_io = VR::SoftSave::LockIo(from, to);
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    bool ro = false;
    const auto src_path = mnt->GetHostPath(from, &ro);
    if (ro) {
        *__Error() = POSIX_EROFS;
        return -1;
    }
    std::error_code ec;
    if (!fs::exists(src_path, ec)) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }
    const auto dst_path = mnt->GetHostPath(to, &ro);
    if (ro) {
        *__Error() = POSIX_EROFS;
        return -1;
    }
    std::string dst_guest(to);
    while (dst_guest.length() > 1 && dst_guest.back() == '/') {
        dst_guest.pop_back();
    }
    const auto dst_parent = fs::path(dst_guest).parent_path().generic_string();
    if (!mnt->IsDirectory(dst_parent)) {
        *__Error() = mnt->Exists(dst_parent) ? POSIX_ENOTDIR : POSIX_ENOENT;
        return -1;
    }
    if (src_path == dst_path ||
        (fs::exists(dst_path, ec) && fs::equivalent(src_path, dst_path, ec))) {
        return ORBIS_OK;
    }
    const bool src_is_dir = fs::is_directory(src_path, ec);
    const bool dst_is_dir = fs::is_directory(dst_path, ec);

    if (src_is_dir) {
        // A directory can't be moved into itself.
        const auto rel = dst_path.lexically_relative(src_path);
        if (!rel.empty() && *rel.begin() != "..") {
            *__Error() = POSIX_EINVAL;
            return -1;
        }
    }

    if (fs::exists(dst_path, ec)) {
        if (src_is_dir && !dst_is_dir) {
            *__Error() = POSIX_ENOTDIR;
            return -1;
        }
        if (!src_is_dir && dst_is_dir) {
            *__Error() = POSIX_EISDIR;
            return -1;
        }
        if (dst_is_dir && !fs::is_empty(dst_path, ec)) {
            *__Error() = POSIX_ENOTEMPTY;
            return -1;
        }
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto file = h->GetFile(src_path);
    Common::FS::FileAccessMode access_mode = Common::FS::FileAccessMode::ReadWrite;
    s64 file_pos = 0;
    if (file) {
        if (auto* host = file->GetHostFile()) {
            access_mode = host->GetAccessMode();
        }
        file_pos = file->Tell();
        file->handle.reset();
    }

    // Try atomic rename first
    fs::rename(src_path, dst_path, ec);
    if (ec) {
        // Fallback to copy + remove if atomic rename failed (e.g. cross-device)
        ec.clear();
        fs::copy(src_path, dst_path,
                 fs::copy_options::overwrite_existing | fs::copy_options::recursive, ec);
        if (ec) {
            *__Error() = POSIX_EIO;
            if (file) {
                file->handle = mnt->Open(std::string_view(from), access_mode);
                if (file->handle && file_pos > 0) {
                    file->Seek(file_pos);
                }
            }
            return -1;
        }
        fs::remove_all(src_path, ec);
    }

    if (file) {
        // Reopen through the mount stack at the destination guest path.
        file->handle = mnt->Open(std::string_view(to), access_mode);
        if (file->handle && file_pos > 0) {
            file->Seek(file_pos);
        }
        file->m_host_name = dst_path;
        file->m_guest_name = to;
    }

    mnt->InvalidateCache(from);
    mnt->InvalidateCache(to);

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelRename(const char* from, const char* to) {
    s32 result = posix_rename(from, to);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s64 PS4_SYSV_ABI posix_preadv(s32 fd, const OrbisKernelIovec* iov, s32 iovcnt, s64 offset) {
    if (offset < 0 || iovcnt <= 0 || iovcnt > 1024) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }
    if (iov == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    std::scoped_lock lk{file->m_mutex};
    if (file->type == Core::FileSys::FileType::Device) {
        s64 result = file->device->preadv(iov, iovcnt, offset);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    } else if (file->type == Core::FileSys::FileType::Directory) {
        s64 result = file->directory->preadv(iov, iovcnt, offset);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    }

    if (file->IsWriteOnly()) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    const s64 pos = file->Tell();
    SCOPE_EXIT {
        file->Seek(pos);
    };
    if (!file->Seek(offset)) {
        *__Error() = POSIX_EIO;
        return -1;
    }
    s64 total_read = 0;
    for (s32 i = 0; i < iovcnt; i++) {
        if (iov[i].iov_len == 0) {
            continue;
        }
        if (iov[i].iov_base == nullptr) {
            *__Error() = POSIX_EFAULT;
            return -1;
        }
        s64 bytes = ReadFile(file, iov[i].iov_base, iov[i].iov_len);
        if (bytes < 0) {
            return total_read > 0 ? total_read : -1;
        }
        total_read += bytes;
        if (static_cast<u64>(bytes) < iov[i].iov_len) {
            break;
        }
    }
    return total_read;
}

s64 PS4_SYSV_ABI sceKernelPreadv(s32 fd, const OrbisKernelIovec* iov, s32 iovcnt, s64 offset) {
    s64 result = posix_preadv(fd, iov, iovcnt, offset);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s64 PS4_SYSV_ABI posix_pread(s32 fd, void* buf, u64 nbytes, s64 offset) {
    OrbisKernelIovec iovec{buf, nbytes};
    return posix_preadv(fd, &iovec, 1, offset);
}

s64 PS4_SYSV_ABI sceKernelPread(s32 fd, void* buf, u64 nbytes, s64 offset) {
    OrbisKernelIovec iovec{buf, nbytes};
    return sceKernelPreadv(fd, &iovec, 1, offset);
}

s32 PS4_SYSV_ABI posix_fsync(s32 fd) {
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    std::scoped_lock lk{file->m_mutex};
    if (file->type == Core::FileSys::FileType::Device) {
        s32 result = file->device->fsync();
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    }
    file->Flush();
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelFsync(s32 fd) {
    s32 result = posix_fsync(fd);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_fdatasync(s32 fd) {
    return posix_fsync(fd);
}

s32 PS4_SYSV_ABI sceKernelFdatasync(s32 fd) {
    s32 result = posix_fdatasync(fd);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

void PS4_SYSV_ABI posix_sync() {
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    h->FlushAll();
}

void PS4_SYSV_ABI sceKernelSync() {
    posix_sync();
}

s32 PS4_SYSV_ABI posix_flock(s32 fd, s32 operation) {
    LOG_TRACE(Kernel_Fs, "fd = {}, operation = {:#x}", fd, operation);

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    if (file->type == Core::FileSys::FileType::Socket) {
        *__Error() = POSIX_EOPNOTSUPP;
        return -1;
    }

    constexpr s32 valid_mask =
        ORBIS_KERNEL_LOCK_SH | ORBIS_KERNEL_LOCK_EX | ORBIS_KERNEL_LOCK_NB | ORBIS_KERNEL_LOCK_UN;
    if ((operation & ~valid_mask) != 0) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    const s32 lock_op =
        operation & (ORBIS_KERNEL_LOCK_SH | ORBIS_KERNEL_LOCK_EX | ORBIS_KERNEL_LOCK_UN);
    if (lock_op != ORBIS_KERNEL_LOCK_SH && lock_op != ORBIS_KERNEL_LOCK_EX &&
        lock_op != ORBIS_KERNEL_LOCK_UN) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    const bool non_blocking = (operation & ORBIS_KERNEL_LOCK_NB) != 0;
    const FlockKey key = GetFileLockKey(file);

    std::shared_ptr<FlockState> state;
    {
        std::scoped_lock lock{g_flock_map_mtx};
        auto it = g_flock_states.find(key);
        if (it == g_flock_states.end()) {
            if (lock_op == ORBIS_KERNEL_LOCK_UN) {
                return ORBIS_OK;
            }
            state = std::make_shared<FlockState>();
            g_flock_states.emplace(key, state);
        } else {
            state = it->second;
        }
    }

    std::unique_lock lock{state->mtx};
    if (!file->is_opened) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    switch (lock_op) {
    case ORBIS_KERNEL_LOCK_EX: {
        // If this descriptor already holds exclusive lock, idempotent success.
        if (state->is_exclusive && state->exclusive_owner == file) {
            return ORBIS_OK;
        }

        auto can_acquire = [&]() {
            if (!file->is_opened) {
                return true;
            }
            if (state->is_exclusive) {
                return false;
            }
            if (state->shared_holders.empty()) {
                return true;
            }
            // Allow atomic upgrade if this descriptor is the sole shared lock holder.
            if (state->shared_holders.size() == 1 && state->shared_holders.contains(file)) {
                return true;
            }
            return false;
        };

        if (!can_acquire()) {
            if (non_blocking) {
                *__Error() = POSIX_EWOULDBLOCK;
                LOG_TRACE(Kernel_Fs, "flock: fd = {} LOCK_EX would block", fd);
                return -1;
            }
            state->total_waiters++;
            state->cv.wait(lock, can_acquire);
            state->total_waiters--;
        }

        if (!file->is_opened) {
            *__Error() = POSIX_EBADF;
            return -1;
        }

        state->shared_holders.erase(file);
        state->is_exclusive = true;
        state->exclusive_owner = file;
        return ORBIS_OK;
    }

    case ORBIS_KERNEL_LOCK_SH: {
        // If this descriptor holds exclusive lock, downgrade to shared.
        if (state->is_exclusive && state->exclusive_owner == file) {
            state->is_exclusive = false;
            state->exclusive_owner = nullptr;
            state->shared_holders[file] = 1;
            state->cv.notify_all();
            return ORBIS_OK;
        }

        auto can_acquire = [&]() { return !file->is_opened || !state->is_exclusive; };

        if (!can_acquire()) {
            if (non_blocking) {
                *__Error() = POSIX_EWOULDBLOCK;
                LOG_TRACE(Kernel_Fs, "flock: fd = {} LOCK_SH would block", fd);
                return -1;
            }
            state->total_waiters++;
            state->cv.wait(lock, can_acquire);
            state->total_waiters--;
        }

        if (!file->is_opened) {
            *__Error() = POSIX_EBADF;
            return -1;
        }

        state->shared_holders[file]++;
        return ORBIS_OK;
    }

    case ORBIS_KERNEL_LOCK_UN: {
        bool changed = false;
        if (state->is_exclusive && state->exclusive_owner == file) {
            state->is_exclusive = false;
            state->exclusive_owner = nullptr;
            changed = true;
        }
        if (state->shared_holders.erase(file) > 0) {
            changed = true;
        }
        if (changed) {
            state->cv.notify_all();
        }
        if (!state->is_exclusive && state->shared_holders.empty() && state->total_waiters == 0) {
            std::scoped_lock map_lock{g_flock_map_mtx};
            if (!state->is_exclusive && state->shared_holders.empty() &&
                state->total_waiters == 0) {
                g_flock_states.erase(key);
            }
        }
        return ORBIS_OK;
    }

    default:
        *__Error() = POSIX_EINVAL;
        return -1;
    }
}

s32 PS4_SYSV_ABI sceKernelFlock(s32 fd, s32 operation) {
    s32 result = posix_flock(fd, operation);
    if (result < 0) {
        if (*__Error() != POSIX_EWOULDBLOCK) {
            LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        }
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

static s64 GetDents(s32 fd, char* buf, u64 nbytes, s64* basep) {
    if (buf == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    if (nbytes < 512) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }

    switch (file->type) {
    case Core::FileSys::FileType::Directory: {
        s64 result = file->directory->getdents(buf, nbytes, basep);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    }
    case Core::FileSys::FileType::Device: {
        s64 result = file->device->getdents(buf, nbytes, basep);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    }
    default: {
        // Not directory or device
        *__Error() = POSIX_ENOTDIR;
        return -1;
    }
    }

    return ORBIS_OK;
}

s64 PS4_SYSV_ABI posix_getdents(s32 fd, char* buf, u64 nbytes) {
    return GetDents(fd, buf, nbytes, nullptr);
}

s64 PS4_SYSV_ABI sceKernelGetdents(s32 fd, char* buf, u64 nbytes) {
    s64 result = posix_getdents(fd, buf, nbytes);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s64 PS4_SYSV_ABI getdirentries(s32 fd, char* buf, u64 nbytes, s64* basep) {
    return GetDents(fd, buf, nbytes, basep);
}

s64 PS4_SYSV_ABI posix_getdirentries(s32 fd, char* buf, u64 nbytes, s64* basep) {
    return GetDents(fd, buf, nbytes, basep);
}

s64 PS4_SYSV_ABI sceKernelGetdirentries(s32 fd, char* buf, u64 nbytes, s64* basep) {
    s64 result = GetDents(fd, buf, nbytes, basep);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s64 PS4_SYSV_ABI posix_pwritev(s32 fd, const OrbisKernelIovec* iov, s32 iovcnt, s64 offset) {
    if (offset < 0 || iovcnt <= 0 || iovcnt > 1024) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }
    if (iov == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* file = h->GetFile(fd);
    if (file == nullptr) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    std::scoped_lock lk{file->m_mutex};

    if (file->type == Core::FileSys::FileType::Device) {
        s64 result = file->device->pwritev(iov, iovcnt, offset);
        if (result < 0) {
            ErrSceToPosix(result);
            return -1;
        }
        return result;
    } else if (file->type == Core::FileSys::FileType::Directory) {
        *__Error() = POSIX_EISDIR;
        return -1;
    }

    if (file->IsReadOnly()) {
        *__Error() = POSIX_EBADF;
        return -1;
    }

    const s64 pos = file->Tell();
    SCOPE_EXIT {
        file->Seek(pos);
    };
    if (!file->Seek(offset)) {
        *__Error() = POSIX_EIO;
        return -1;
    }
    s64 total_written = 0;
    for (s32 i = 0; i < iovcnt; i++) {
        if (iov[i].iov_len == 0) {
            continue;
        }
        if (iov[i].iov_base == nullptr) {
            *__Error() = POSIX_EFAULT;
            return -1;
        }
        s64 bytes = file->Write(iov[i].iov_base, iov[i].iov_len);
        if (bytes < 0) {
            return total_written > 0 ? total_written : -1;
        }
        total_written += bytes;
        if (static_cast<u64>(bytes) < iov[i].iov_len) {
            break;
        }
    }
    return total_written;
}

s64 PS4_SYSV_ABI posix_pwrite(s32 fd, void* buf, u64 nbytes, s64 offset) {
    OrbisKernelIovec iovec{buf, nbytes};
    return posix_pwritev(fd, &iovec, 1, offset);
}

s64 PS4_SYSV_ABI sceKernelPwrite(s32 fd, void* buf, u64 nbytes, s64 offset) {
    s64 result = posix_pwrite(fd, buf, nbytes, offset);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s64 PS4_SYSV_ABI sceKernelPwritev(s32 fd, const OrbisKernelIovec* iov, s32 iovcnt, s64 offset) {
    s64 result = posix_pwritev(fd, iov, iovcnt, offset);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

s32 PS4_SYSV_ABI posix_unlink(const char* path) {
    if (path == nullptr) {
        *__Error() = POSIX_EFAULT;
        return -1;
    }
    auto soft_save_io = VR::SoftSave::LockIo(path);
    if (strlen(path) >= ORBIS_MAX_PATH) {
        *__Error() = POSIX_ENAMETOOLONG;
        return -1;
    }

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();

    if (!mnt->Exists(path)) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }

    bool ro = false;
    const auto host_path = mnt->GetHostPath(path, &ro);
    if (host_path.empty()) {
        *__Error() = POSIX_ENOENT;
        return -1;
    }

    if (ro) {
        *__Error() = POSIX_EROFS;
        return -1;
    }

    if (fs::is_directory(host_path)) {
        *__Error() = POSIX_EPERM;
        return -1;
    }

    auto* file = h->GetFile(host_path);
    if (file == nullptr) {
        // File to unlink hasn't been opened, manually open and unlink it.
        Common::FS::IOFile file(host_path, Common::FS::FileAccessMode::ReadWrite);
        file.Unlink();
    } else if (auto* host = file->GetHostFile()) {
        host->Unlink();
    }

    mnt->InvalidateCache(path);

    LOG_INFO(Kernel_Fs, "Unlinked {}", path);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelUnlink(const char* path) {
    s32 result = posix_unlink(path);
    if (result < 0) {
        LOG_ERROR(Kernel_Fs, "error = {}", *__Error());
        return ErrnoToSceKernelError(*__Error());
    }
    return result;
}

#ifdef _WIN32

typedef struct {
    u64 fds_bits[16];
} fd_set_posix;

static void FD_SET_POSIX(s32 fd, fd_set_posix* set) {
    set->fds_bits[fd / (8 * sizeof(u64))] |= (1ULL << (fd % (8 * sizeof(u64))));
}

static void FD_CLR_POSIX(s32 fd, fd_set_posix* set) {
    set->fds_bits[fd / (8 * sizeof(u64))] &= ~(1ULL << (fd % (8 * sizeof(u64))));
}

static bool FD_ISSET_POSIX(s32 fd, fd_set_posix* set) {
    return (set->fds_bits[fd / (8 * sizeof(u64))] & (1ULL << (fd % (8 * sizeof(u64))))) != 0;
}

static void FD_ZERO_POSIX(fd_set_posix* set) {
    std::memset(set, 0, sizeof(fd_set_posix));
}

s32 PS4_SYSV_ABI posix_select(s32 nfds, fd_set_posix* readfds, fd_set_posix* writefds,
                              fd_set_posix* exceptfds, OrbisKernelTimeval* timeout) {
    LOG_DEBUG(Kernel_Fs, "nfds = {}, readfds = {}, writefds = {}, exceptfds = {}, timeout = {}",
              nfds, fmt::ptr(readfds), fmt::ptr(writefds), fmt::ptr(exceptfds), fmt::ptr(timeout));

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();

    fd_set read_host = {}, write_host = {}, except_host = {};
    FD_ZERO(&read_host);
    FD_ZERO(&write_host);
    FD_ZERO(&except_host);

    fd_set_posix read_ready, write_ready, except_ready;
    FD_ZERO_POSIX(&read_ready);
    FD_ZERO_POSIX(&write_ready);
    FD_ZERO_POSIX(&except_ready);

    std::map<s32, s32> host_to_guest;
    s32 socket_max_fd = -1;

    for (s32 i = 0; i < nfds; ++i) {
        bool want_read = readfds && FD_ISSET_POSIX(i, readfds);
        bool want_write = writefds && FD_ISSET_POSIX(i, writefds);
        bool want_except = exceptfds && FD_ISSET_POSIX(i, exceptfds);
        if (!(want_read || want_write || want_except)) {
            continue;
        }

        auto* file = h->GetFile(i);
        if (!file || !file->is_opened ||
            (file->type == Core::FileSys::FileType::Regular && !file->IsBackendOpen())) {
            LOG_ERROR(Kernel_Fs, "posix_select: fd {} is null, closed or invalid", i);
            *__Error() = POSIX_EBADF;
            return -1;
        }

        s32 native_fd = -1;
        switch (file->type) {
        case Core::FileSys::FileType::Regular:
            if (auto* host = file->GetHostFile()) {
                native_fd = static_cast<s32>(host->GetFileMapping());
            }
            break;
        case Core::FileSys::FileType::Socket: {
            auto sock = file->socket->Native();
            native_fd = sock ? static_cast<s32>(*sock) : -1;
            break;
        }
        case Core::FileSys::FileType::Device:
            native_fd = -1;
            break;
        default:
            UNREACHABLE();
            break;
        }

        if (file->type == Core::FileSys::FileType::Regular ||
            file->type == Core::FileSys::FileType::Device) {
            // Disk files always ready
            // For devices, stdin (fd 0) is never read-ready.
            if (want_read && i != 0) {
                FD_SET_POSIX(i, &read_ready);
            }
            if (want_write) {
                FD_SET_POSIX(i, &write_ready);
            }
            // exceptfds not supported on regular files
        } else if (file->type == Core::FileSys::FileType::Socket) {
            if (want_read) {
                FD_SET(native_fd, &read_host);
            }
            if (want_write) {
                FD_SET(native_fd, &write_host);
            }
            if (want_except) {
                FD_SET(native_fd, &except_host);
            }
            socket_max_fd = std::max(socket_max_fd, native_fd);
        }

        if (native_fd == -1) {
            LOG_WARNING(Kernel_Fs, "Unsupported fd {}", i);
            continue;
        }

        host_to_guest[native_fd] = i;
    }

    LOG_DEBUG(Kernel_Fs,
              "Before select(): read_host.fd_count = {}, write_host.fd_count = {}, "
              "except_host.fd_count = {}",
              read_host.fd_count, write_host.fd_count, except_host.fd_count);

    if (read_host.fd_count == 0 && write_host.fd_count == 0 && except_host.fd_count == 0) {
        LOG_WARNING(Kernel_Fs, "No sockets in fd_sets, select() will return immediately");
    }

    if (readfds) {
        FD_ZERO_POSIX(readfds);
    }
    if (writefds) {
        FD_ZERO_POSIX(writefds);
    }
    if (exceptfds) {
        FD_ZERO_POSIX(exceptfds);
    }

    s32 result = 0;
    if (socket_max_fd != -1) {
        timeval tv = {};
        timeval* tv_ptr = nullptr;
        if (timeout) {
            tv.tv_sec = timeout->tv_sec;
            tv.tv_usec = timeout->tv_usec;
            tv_ptr = &tv;
        }
        result = select(0, read_host.fd_count > 0 ? &read_host : nullptr,
                        write_host.fd_count > 0 ? &write_host : nullptr,
                        except_host.fd_count > 0 ? &except_host : nullptr, tv_ptr);
        if (result == SOCKET_ERROR) {
            s32 err = WSAGetLastError();
            LOG_ERROR(Kernel_Fs, "select() failed with error {}", err);
            switch (err) {
            case WSAEFAULT:
                *__Error() = POSIX_EFAULT;
                break;
            case WSAEINVAL:
                *__Error() = POSIX_EINVAL;
                break;
            case WSAENOBUFS:
                *__Error() = POSIX_ENOBUFS;
                break;
            default:
                LOG_ERROR(Kernel_Fs, "Unhandled error case {}", err);
                break;
            }
            return -1;
        }

        for (s32 i = 0; i < read_host.fd_count; ++i) {
            s32 fd = static_cast<s32>(read_host.fd_array[i]);
            FD_SET_POSIX(host_to_guest[fd], readfds);
        }
        for (s32 i = 0; i < write_host.fd_count; ++i) {
            s32 fd = static_cast<s32>(write_host.fd_array[i]);
            FD_SET_POSIX(host_to_guest[fd], writefds);
        }
        for (s32 i = 0; i < except_host.fd_count; ++i) {
            s32 fd = static_cast<s32>(except_host.fd_array[i]);
            FD_SET_POSIX(host_to_guest[fd], exceptfds);
        }
    }

    // Add regular/device files ready count
    s32 disk_ready = 0;
    for (s32 i = 0; i < nfds; ++i) {
        if (FD_ISSET_POSIX(i, &read_ready)) {
            FD_SET_POSIX(i, readfds);
            disk_ready++;
        }
        if (FD_ISSET_POSIX(i, &write_ready)) {
            FD_SET_POSIX(i, writefds);
            disk_ready++;
        }
    }

    return result + disk_ready;
}
#else
s32 PS4_SYSV_ABI posix_select(s32 nfds, fd_set* readfds, fd_set* writefds, fd_set* exceptfds,
                              OrbisKernelTimeval* timeout) {
    LOG_DEBUG(Kernel_Fs, "nfds = {}, readfds = {}, writefds = {}, exceptfds = {}, timeout = {}",
              nfds, fmt::ptr(readfds), fmt::ptr(writefds), fmt::ptr(exceptfds), fmt::ptr(timeout));

    auto* h = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    fd_set read_host, write_host, except_host;
    FD_ZERO(&read_host);
    FD_ZERO(&write_host);
    FD_ZERO(&except_host);

    std::map<s32, s32> host_to_guest;
    s32 max_fd = -1;

    for (s32 i = 0; i < nfds; ++i) {
        auto read = readfds && FD_ISSET(i, readfds);
        auto write = writefds && FD_ISSET(i, writefds);
        auto except = exceptfds && FD_ISSET(i, exceptfds);
        if (read || write || except) {
            auto* file = h->GetFile(i);
            if (file == nullptr ||
                ((file->type == Core::FileSys::FileType::Regular && !file->IsBackendOpen()) ||
                 (file->type == Core::FileSys::FileType::Socket && !file->is_opened))) {
                LOG_ERROR(Kernel_Fs, "fd {} is null or not opened", i);
                *__Error() = POSIX_EBADF;
                return -1;
            }

            s32 native_fd = [&] {
                switch (file->type) {
                case Core::FileSys::FileType::Regular:
                    if (auto* host = file->GetHostFile()) {
                        return static_cast<s32>(host->GetFileMapping());
                    }
                    return -1;
                case Core::FileSys::FileType::Device:
                    return -1;
                case Core::FileSys::FileType::Socket: {
                    auto sock = file->socket->Native();
                    // until P2P sockets contain a proper socket
                    return sock ? static_cast<s32>(*sock) : -1;
                }
                default:
                    UNREACHABLE();
                }
            }();
            if (native_fd == -1) {
                LOG_WARNING(Kernel_Fs, "Unsupported fd {}", i);
                continue;
            }
            host_to_guest.emplace(native_fd, i);

            max_fd = std::max(max_fd, native_fd);

            if (read) {
                FD_SET(native_fd, &read_host);
            }
            if (write) {
                FD_SET(native_fd, &write_host);
            }
            if (except) {
                FD_SET(native_fd, &except_host);
            }
        }
    }

    if (max_fd == -1) {
        LOG_WARNING(Kernel_Fs, "all requested file descriptors are unsupported");
        return 0;
    }

    s32 ret = select(max_fd + 1, &read_host, &write_host, &except_host, (timeval*)timeout);

    if (ret > 0) {
        if (readfds) {
            FD_ZERO(readfds);
        }
        if (writefds) {
            FD_ZERO(writefds);
        }
        if (exceptfds) {
            FD_ZERO(exceptfds);
        }

        for (s32 i = 0; i < max_fd + 1; ++i) {
            if (readfds && FD_ISSET(i, &read_host)) {
                FD_SET(host_to_guest[i], readfds);
            }
            if (writefds && FD_ISSET(i, &write_host)) {
                FD_SET(host_to_guest[i], writefds);
            }
            if (exceptfds && FD_ISSET(i, &except_host)) {
                FD_SET(host_to_guest[i], exceptfds);
            }
        }
    }
    if (ret < 0) {
        s32 error = errno;
        LOG_ERROR(Kernel_Fs, "native select call failed with {} ({})", error,
                  Common::NativeErrorToString(error));
        SetPosixErrno(error);
    }

    return ret;
}
#endif

void RegisterFileSystem(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("6c3rCVE-fTU", "libkernel", 1, "libkernel", open);
    LIB_FUNCTION("wuCroIGjt2g", "libScePosix", 1, "libkernel", posix_open);
    LIB_FUNCTION("wuCroIGjt2g", "libkernel", 1, "libkernel", posix_open);
    LIB_FUNCTION("1G3lF1Gg1k8", "libkernel", 1, "libkernel", sceKernelOpen);
    LIB_FUNCTION("NNtFaKJbPt0", "libkernel", 1, "libkernel", close);
    LIB_FUNCTION("bY-PO6JhzhQ", "libScePosix", 1, "libkernel", posix_close);
    LIB_FUNCTION("bY-PO6JhzhQ", "libkernel", 1, "libkernel", posix_close);
    LIB_FUNCTION("UK2Tl2DWUns", "libkernel", 1, "libkernel", sceKernelClose);
    LIB_FUNCTION("FxVZqBAA7ks", "libkernel", 1, "libkernel", write);
    LIB_FUNCTION("FN4gaPmuFV8", "libScePosix", 1, "libkernel", posix_write);
    LIB_FUNCTION("FN4gaPmuFV8", "libkernel", 1, "libkernel", posix_write);
    LIB_FUNCTION("4wSze92BhLI", "libkernel", 1, "libkernel", sceKernelWrite);
    LIB_FUNCTION("+WRlkKjZvag", "libkernel", 1, "libkernel", readv);
    LIB_FUNCTION("I7ImcLds-uU", "libkernel", 1, "libkernel", readv);
    LIB_FUNCTION("QqxBetgJH+g", "libkernel", 1, "libkernel", sceKernelReadv);
    LIB_FUNCTION("YSHRBRLn2pI", "libkernel", 1, "libkernel", writev);
    LIB_FUNCTION("Z2aKdxzS4KE", "libkernel", 1, "libkernel", writev);
    LIB_FUNCTION("kAt6VDbHmro", "libkernel", 1, "libkernel", sceKernelWritev);
    LIB_FUNCTION("Oy6IpwgtYOk", "libScePosix", 1, "libkernel", posix_lseek);
    LIB_FUNCTION("Oy6IpwgtYOk", "libkernel", 1, "libkernel", posix_lseek);
    LIB_FUNCTION("oib76F-12fk", "libkernel", 1, "libkernel", sceKernelLseek);
    LIB_FUNCTION("DRuBt2pvICk", "libkernel", 1, "libkernel", read);
    LIB_FUNCTION("AqBioC2vF3I", "libScePosix", 1, "libkernel", posix_read);
    LIB_FUNCTION("AqBioC2vF3I", "libkernel", 1, "libkernel", posix_read);
    LIB_FUNCTION("Cg4srZ6TKbU", "libkernel", 1, "libkernel", sceKernelRead);
    LIB_FUNCTION("JGMio+21L4c", "libScePosix", 1, "libkernel", posix_mkdir);
    LIB_FUNCTION("JGMio+21L4c", "libkernel", 1, "libkernel", posix_mkdir);
    LIB_FUNCTION("1-LFLmRFxxM", "libkernel", 1, "libkernel", sceKernelMkdir);
    LIB_FUNCTION("c7ZnT7V1B98", "libScePosix", 1, "libkernel", posix_rmdir);
    LIB_FUNCTION("c7ZnT7V1B98", "libkernel", 1, "libkernel", posix_rmdir);
    LIB_FUNCTION("naInUjYt3so", "libkernel", 1, "libkernel", sceKernelRmdir);
    LIB_FUNCTION("8vE6Z6VEYyk", "libkernel_psmkit", 1, "libkernel", posix_access);
    LIB_FUNCTION("6mMQ1MSPW-Q", "libkernel", 1, "libkernel", posix_chdir);
    LIB_FUNCTION("6mMQ1MSPW-Q", "libkernel_psmkit", 1, "libkernel", posix_chdir);
    LIB_FUNCTION("DRGXpDDh8Ng", "libkernel", 1, "libkernel", posix_lstat);
    LIB_FUNCTION("DRGXpDDh8Ng", "libkernel_psmkit", 1, "libkernel", posix_lstat);
    LIB_FUNCTION("E6ao34wPw+U", "libScePosix", 1, "libkernel", posix_stat);
    LIB_FUNCTION("E6ao34wPw+U", "libkernel", 1, "libkernel", posix_stat);
    LIB_FUNCTION("eV9wAD2riIA", "libkernel", 1, "libkernel", sceKernelStat);
    LIB_FUNCTION("uWyW3v98sU4", "libkernel", 1, "libkernel", sceKernelCheckReachability);
    LIB_FUNCTION("mqQMh1zPPT8", "libScePosix", 1, "libkernel", posix_fstat);
    LIB_FUNCTION("mqQMh1zPPT8", "libkernel", 1, "libkernel", posix_fstat);
    LIB_FUNCTION("A0O5kF5x4LQ", "libkernel", 1, "libkernel", posix_fstat);
    LIB_FUNCTION("kBwCPsYX-m4", "libkernel", 1, "libkernel", sceKernelFstat);
    LIB_FUNCTION("ih4CD9-gghM", "libkernel", 1, "libkernel", posix_ftruncate);
    LIB_FUNCTION("ih4CD9-gghM", "libScePosix", 1, "libkernel", posix_ftruncate);
    LIB_FUNCTION("VW3TVZiM4-E", "libkernel", 1, "libkernel", sceKernelFtruncate);
    LIB_FUNCTION("ayrtszI7GBg", "libkernel", 1, "libkernel", posix_truncate);
    LIB_FUNCTION("ayrtszI7GBg", "libScePosix", 1, "libkernel", posix_truncate);
    LIB_FUNCTION("WlyEA-sLDf0", "libkernel", 1, "libkernel", sceKernelTruncate);
    LIB_FUNCTION("z0dtnPxYgtg", "libkernel", 1, "libkernel", posix_chmod);
    LIB_FUNCTION("z0dtnPxYgtg", "libScePosix", 1, "libkernel", posix_chmod);
    LIB_FUNCTION("fgIsQ10xYVA", "libkernel", 1, "libkernel", sceKernelChmod);
    LIB_FUNCTION("n01yNbQO5W4", "libkernel", 1, "libkernel", posix_fchmod);
    LIB_FUNCTION("n01yNbQO5W4", "libScePosix", 1, "libkernel", posix_fchmod);
    LIB_FUNCTION("UtszJWHrDcA", "libkernel", 1, "libkernel", sceKernelFchmod);
    LIB_FUNCTION("GDuV00CHrUg", "libkernel", 1, "libkernel", posix_utimes);
    LIB_FUNCTION("GDuV00CHrUg", "libScePosix", 1, "libkernel", posix_utimes);
    LIB_FUNCTION("0Cq8ipKr9n0", "libkernel", 1, "libkernel", sceKernelUtimes);
    LIB_FUNCTION("+0EDo7YzcoU", "libkernel", 1, "libkernel", posix_futimes);
    LIB_FUNCTION("+0EDo7YzcoU", "libScePosix", 1, "libkernel", posix_futimes);
    LIB_FUNCTION("NLq2b1jOaN0", "libkernel", 1, "libkernel", sceKernelFutimes);
    LIB_FUNCTION("NN01qLRhiqU", "libScePosix", 1, "libkernel", posix_rename);
    LIB_FUNCTION("NN01qLRhiqU", "libkernel", 1, "libkernel", posix_rename);
    LIB_FUNCTION("52NcYU9+lEo", "libkernel", 1, "libkernel", sceKernelRename);
    LIB_FUNCTION("ZaRzaapAZwM", "libkernel", 1, "libkernel", posix_preadv);
    LIB_FUNCTION("yTj62I7kw4s", "libkernel", 1, "libkernel", sceKernelPreadv);
    LIB_FUNCTION("ezv-RSBNKqI", "libScePosix", 1, "libkernel", posix_pread);
    LIB_FUNCTION("ezv-RSBNKqI", "libkernel", 1, "libkernel", posix_pread);
    LIB_FUNCTION("+r3rMFwItV4", "libkernel", 1, "libkernel", sceKernelPread);
    LIB_FUNCTION("juWbTNM+8hw", "libScePosix", 1, "libkernel", posix_fsync);
    LIB_FUNCTION("juWbTNM+8hw", "libkernel", 1, "libkernel", posix_fsync);
    LIB_FUNCTION("fTx66l5iWIA", "libkernel", 1, "libkernel", sceKernelFsync);
    LIB_FUNCTION("KIbJFQ0I1Cg", "libkernel", 1, "libkernel", posix_fdatasync);
    LIB_FUNCTION("KIbJFQ0I1Cg", "libScePosix", 1, "libkernel", posix_fdatasync);
    LIB_FUNCTION("30Rh4ixbKy4", "libkernel", 1, "libkernel", sceKernelFdatasync);
    LIB_FUNCTION("Y2OqwJQ3lr8", "libkernel", 1, "libkernel", posix_sync);
    LIB_FUNCTION("Y2OqwJQ3lr8", "libScePosix", 1, "libkernel", posix_sync);
    LIB_FUNCTION("uvT2iYBBnkY", "libkernel", 1, "libkernel", sceKernelSync);
    LIB_FUNCTION("j2AIqSqJP0w", "libkernel", 1, "libkernel", sceKernelGetdents);
    LIB_FUNCTION("sfKygSjIbI8", "libkernel", 1, "libkernel", getdirentries);
    LIB_FUNCTION("f09KvIPy-QY", "libkernel", 1, "libkernel", getdirentries);
    LIB_FUNCTION("2G6i6hMIUUY", "libkernel", 1, "libkernel", posix_getdents);
    LIB_FUNCTION("taRWhTJFTgE", "libkernel", 1, "libkernel", sceKernelGetdirentries);
    LIB_FUNCTION("C2kJ-byS5rM", "libkernel", 1, "libkernel", posix_pwrite);
    LIB_FUNCTION("C2kJ-byS5rM", "libScePosix", 1, "libkernel", posix_pwrite);
    LIB_FUNCTION("FCcmRZhWtOk", "libScePosix", 1, "libkernel", posix_pwritev);
    LIB_FUNCTION("FCcmRZhWtOk", "libkernel", 1, "libkernel", posix_pwritev);
    LIB_FUNCTION("nKWi-N2HBV4", "libkernel", 1, "libkernel", sceKernelPwrite);
    LIB_FUNCTION("mBd4AfLP+u8", "libkernel", 1, "libkernel", sceKernelPwritev);
    LIB_FUNCTION("VAzswvTOCzI", "libkernel", 1, "libkernel", posix_unlink);
    LIB_FUNCTION("VAzswvTOCzI", "libScePosix", 1, "libkernel", posix_unlink);
    LIB_FUNCTION("9eMlfusH4sU", "libkernel", 1, "libkernel", posix_flock);
    LIB_FUNCTION("9eMlfusH4sU", "libScePosix", 1, "libkernel", posix_flock);
    LIB_FUNCTION("YDg-SQj66AQ", "libkernel", 1, "libkernel", sceKernelFlock);
    LIB_FUNCTION("AUXVxWeJU-A", "libkernel", 1, "libkernel", sceKernelUnlink);
    LIB_FUNCTION("T8fER+tIGgk", "libScePosix", 1, "libkernel", posix_select);
    LIB_FUNCTION("T8fER+tIGgk", "libkernel", 1, "libkernel", posix_select);
}

} // namespace Libraries::Kernel
