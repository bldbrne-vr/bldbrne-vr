// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// The launcher's picture on a flat panel in the headset, with a controller as its mouse.
// Nothing here knows the launcher's UI: pictures go in, pointer input comes out.
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Launcher {

struct PanelInput {
    bool over{};       // the controller points at the panel
    bool down{};       // its trigger is held
    bool back{};       // B was pressed since the last Take
    float u{}, v{};    // where it points, 0..1 from the panel's top left
    float scroll{};    // thumbstick, up positive, summed since the last Take
};

// One session at a time, on its own thread. The other calls never wait for the headset.
class HeadsetPanel {
public:
    HeadsetPanel() = default;
    ~HeadsetPanel();
    HeadsetPanel(const HeadsetPanel&) = delete;
    HeadsetPanel& operator=(const HeadsetPanel&) = delete;

    bool Start();       // false while an earlier session is still closing
    void RequestStop(); // returns at once; Idle() tells when the headset is free
    bool Idle() const { return idle.load(std::memory_order_acquire); }
    bool Showing() const { return showing.load(std::memory_order_relaxed); }
    // RGBA, top row first; copied.
    void Show(const uint8_t* rgba, int width, int height);
    PanelInput Take();
    std::string Status() const;

private:
    class Session;
    struct Picture {
        std::vector<uint8_t> pixels;
        int width{}, height{};
        uint64_t serial{};
    };
    void Run();
    void SetStatus(std::string text);

    std::thread worker;
    std::atomic<bool> idle{true}, stopping{false}, showing{false};
    mutable std::mutex mutex; // picture, input, status
    Picture picture;
    PanelInput input;
    std::string status;
};

} // namespace Launcher
