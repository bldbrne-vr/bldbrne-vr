// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#include "common/render_diagnostic.h"
#include "common/path_util.h"
#include "common/scm_rev.h"
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace Common::RenderDiagnostic {
void Write(std::string_view message) noexcept {
    try {
        static std::mutex mutex;
        static unsigned records = 0;
        std::scoped_lock lock{mutex};
        if (records++ >= 64) return;
        const auto dir = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        const auto path = dir / "render-diagnostics.txt";
        const auto size = std::filesystem::file_size(path, ec);
        // Retain one bounded previous file; never grow indefinitely across launches.
        if (!ec && size >= 256 * 1024) {
            const auto previous = dir / "render-diagnostics.previous.txt";
            std::filesystem::remove(previous, ec);
            ec.clear();
            std::filesystem::rename(path, previous, ec);
            if (ec) return;
        }
        const auto now = std::time(nullptr);
        std::tm utc{};
#ifdef _WIN32
        gmtime_s(&utc, &now);
        const auto pid = GetCurrentProcessId();
#else
        gmtime_r(&now, &utc);
        const auto pid = getpid();
#endif
        char stamp[32]{};
        std::strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &utc);
        // Stamp startup records too: a crash may precede the first VR settings snapshot.
        const auto line = fmt::format("{} pid={} build={} release={} rev={} {}\n", stamp, pid,
            g_version, g_scm_desc[0] ? g_scm_desc : "unknown",
            g_scm_rev[0] ? g_scm_rev : "unknown", message.substr(0, 2048));
#ifdef _WIN32
        FILE* file = _wfopen(path.c_str(), L"ab");
#else
        FILE* file = std::fopen(path.c_str(), "ab");
#endif
        if (file) {
            std::fwrite(line.data(), 1, line.size(), file);
            std::fclose(file);
        }
    } catch (...) { /* Diagnostics must never break rendering. */ }
}
namespace {
std::mutex game_mutex;
std::string game_line;
} // namespace
void SetGame(std::string line) noexcept {
    try {
        {
            std::scoped_lock lock{game_mutex};
            game_line = line;
        }
        Write(line);
    } catch (...) { /* Diagnostics must never break the boot. */ }
}
std::string Game() {
    std::scoped_lock lock{game_mutex};
    return game_line.empty() ? std::string{"Game: unknown"} : game_line;
}
std::string MaskAddresses(std::string_view text) {
    static const std::uint64_t salt = [] {
        std::random_device device;
        return (std::uint64_t{device()} << 32) ^ device();
    }();
    std::string out;
    out.reserve(text.size());
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    size_t i = 0;
    while (i < text.size()) {
        // An address starts at a digit that does not continue a number or a dotted word.
        if (digit(text[i]) && (i == 0 || (!digit(text[i - 1]) && text[i - 1] != '.'))) {
            unsigned parts[4]{};
            size_t j = i;
            int n = 0;
            bool ok = true;
            for (; n < 4; ++n) {
                size_t k = j;
                unsigned v = 0;
                while (k < text.size() && digit(text[k]) && k - j < 3) {
                    v = v * 10 + unsigned(text[k] - '0');
                    ++k;
                }
                if (k == j || v > 255 || (k < text.size() && digit(text[k]))) {
                    ok = false;
                    break;
                }
                parts[n] = v;
                j = k;
                if (n < 3) {
                    if (j >= text.size() || text[j] != '.') {
                        ok = false;
                        break;
                    }
                    ++j;
                }
            }
            const bool ends = j >= text.size() ||
                              (text[j] != '.' || j + 1 >= text.size() || !digit(text[j + 1]));
            if (ok && n == 4 && ends) {
                const unsigned a = parts[0], b = parts[1];
                const bool keep = a == 0 || a == 10 || a == 127 || (a == 169 && b == 254) ||
                                  (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) ||
                                  (a == 100 && b >= 64 && b <= 127) || a >= 224;
                if (keep) {
                    out.append(text.substr(i, j - i));
                } else {
                    std::uint64_t h = salt ^ 0xcbf29ce484222325ull;
                    for (const unsigned p : parts) {
                        h = (h ^ p) * 0x100000001b3ull;
                    }
                    out += fmt::format("{}.x.x.x~{:04x}", a, unsigned(h >> 48));
                }
                i = j;
                continue;
            }
            // Not an address: copy the whole run of digits and dots so its tail is not read as one.
            size_t k = i;
            while (k < text.size() && (digit(text[k]) || text[k] == '.')) {
                ++k;
            }
            out.append(text.substr(i, k - i));
            i = k;
            continue;
        }
        out += text[i];
        ++i;
    }
    return out;
}
namespace {
// Callers include game hooks and network handlers holding session locks.
// Keep their critical section to copying a bounded message. Only the
// consumer formats, masks addresses, rotates files or touches the disk.
struct CoopNote {
    std::chrono::system_clock::time_point timestamp;
    std::array<char, 1024> text;
    std::size_t length;
};

// One file's worth of notes. Past it the file starts over ("it gets cleared when it hits 30000
// notes, and then starts being written again", 2026-12-17): a long session keeps its latest notes
// (a summon alone writes 40-50 lines) where it used to lose every one after the 3000th.
// (TEST VR_COOP_TEST_NOTE_LIMIT=<n>: a small file.)
unsigned CoopNoteLimit() noexcept {
    static const unsigned limit = [] {
        if (const char* const v = std::getenv("VR_COOP_TEST_NOTE_LIMIT")) {
            const unsigned long n = std::strtoul(v, nullptr, 10);
            if (n >= 2 && n <= 1'000'000)
                return static_cast<unsigned>(n);
        }
        return 30000u;
    }();
    return limit;
}
void AppendCoopNote(const CoopNote& note, unsigned index) noexcept {
    try {
        const auto dir = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        const auto path = dir / "coop.txt";
        if (index == 0) {
            const auto previous = dir / "coop.previous.txt";
            std::filesystem::remove(previous, ec);
            ec.clear();
            std::filesystem::rename(path, previous, ec);
        }
        using namespace std::chrono;
        const auto now = note.timestamp;
        const auto secs = system_clock::to_time_t(now);
        const auto ms = duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000;
        std::tm utc{};
#ifdef _WIN32
        gmtime_s(&utc, &secs);
#else
        gmtime_r(&secs, &utc);
#endif
        char stamp[32]{};
        std::strftime(stamp, sizeof(stamp), "%H:%M:%S", &utc);
        // The file is full: this note begins it again.
        const bool over = index != 0 && index % CoopNoteLimit() == 0;
        std::string line;
        if (index == 0 || over) {
            line = fmt::format("Bldbrne-VR co-op notes (times UTC), release {} build {}{}\n",
                               g_scm_desc[0] ? g_scm_desc : "unknown", g_version,
                               over ? fmt::format(" (started over after {} notes)", CoopNoteLimit())
                                    : std::string{});
        }
        line += fmt::format("{}.{:03} {}\n", stamp, ms,
                            MaskAddresses({note.text.data(), note.length}));
#ifdef _WIN32
        FILE* file = _wfopen(path.c_str(), over ? L"wb" : L"ab");
#else
        FILE* file = std::fopen(path.c_str(), over ? "wb" : "ab");
#endif
        if (file) {
            std::fwrite(line.data(), 1, line.size(), file);
            std::fclose(file);
        }
    } catch (...) { /* Diagnostics must never break the game. */ }
}

// Keep the admission gate alive through the writer's shutdown. A late
// relay notification must not restart or access the stopped writer.
std::mutex coop_mutex;
bool coop_stopping = false;

class CoopWriter {
public:
    CoopWriter() : worker([this] { Run(); }) {}
    ~CoopWriter() {
        {
            std::lock_guard lock(coop_mutex);
            coop_stopping = true;
        }
        ready.notify_one();
        worker.join();
    }

    // The emulator normally uses quick_exit, bypassing static destructors.
    // Give the last notes a chance to reach disk without depending on I/O.
    void DrainForExit() noexcept {
        try {
            std::unique_lock lock(coop_mutex, std::try_to_lock);
            if (!lock || coop_stopping)
                return;
            coop_stopping = true;
            // quick_exit skips the destructor. Release the thread handle
            // even if the filesystem stays blocked past the drain deadline.
            worker.detach();
            ready.notify_one();
            ready.wait_for(lock, std::chrono::milliseconds(50), [this] { return drained; });
        } catch (...) {}
    }

    // Caller holds coop_mutex. Drop diagnostic notes on overload instead
    // of waiting for queue space or allocating more memory.
    void Push(std::string_view message) {
        if (written - read == queue.size())
            return;
        auto& note = queue[written % queue.size()];
        note.timestamp = std::chrono::system_clock::now();
        note.length = message.copy(note.text.data(), note.text.size());
        const bool was_empty = written == read;
        ++written;
        if (was_empty)
            ready.notify_one();
    }

private:
    void Run() {
        for (;;) {
            CoopNote note;
            unsigned index;
            {
                std::unique_lock lock(coop_mutex);
                ready.wait(lock, [this] { return read != written || coop_stopping; });
                if (read == written) {
                    drained = true;
                    ready.notify_all();
                    return;
                }
                index = read++;
                note = queue[index % queue.size()];
            }
            AppendCoopNote(note, index);
        }
    }

    std::array<CoopNote, 64> queue{};
    unsigned read = 0;
    unsigned written = 0;
    bool drained = false;
    std::condition_variable ready;
    std::thread worker;
};
} // namespace

void WriteCoop(std::string_view message) noexcept {
    try {
        std::lock_guard lock(coop_mutex);
        if (coop_stopping)
            return;
        static CoopWriter writer;
        [[maybe_unused]] static const int registered =
            std::at_quick_exit([] { writer.DrainForExit(); });
        writer.Push(message);
    } catch (...) { /* Diagnostics must never break the game. */ }
}

void WriteHeadset(std::string_view system, unsigned width0, unsigned height0, unsigned width1,
                  unsigned height1, unsigned max_width, unsigned max_height) noexcept {
    try {
        std::string name;
        for (const char c : system.substr(0, 64))
            if (c >= 0x20 && c < 0x7f && c != '"' && c != '\\')
                name.push_back(c);
        const auto text =
            fmt::format("{{\"system\": \"{}\", \"width\": [{}, {}], \"height\": [{}, {}], \"max_width\": {}, \"max_height\": {}}}\n",
                        name, width0, width1, height0, height1, max_width, max_height);
        const auto dir = Common::FS::GetUserPath(Common::FS::PathType::LogDir);
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
#ifdef _WIN32
        FILE* file = _wfopen((dir / "headset.json").c_str(), L"wb");
#else
        FILE* file = std::fopen((dir / "headset.json").c_str(), "wb");
#endif
        if (file) {
            std::fwrite(text.data(), 1, text.size(), file);
            std::fclose(file);
        }
    } catch (...) { /* Diagnostics must never break rendering. */ }
}
}
