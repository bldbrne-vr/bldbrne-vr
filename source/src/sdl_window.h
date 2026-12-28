// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include <span>
#include <string>

#include "common/types.h"
#include "core/libraries/pad/pad.h"
#include "input/controller.h"
#include "input/flat_mouse.h"

struct SDL_Window;
struct SDL_Gamepad;
union SDL_Event;

namespace Input {
class GameController;
}

namespace Frontend {

enum class WindowSystemType : u8 {
    Headless,
    Windows,
    X11,
    Wayland,
    Metal,
};

struct WindowSystemInfo {
    // Connection to a display server. This is used on X11 and Wayland platforms.
    void* display_connection = nullptr;

    // Render surface. This is a pointer to the native window handle, which depends
    // on the platform. e.g. HWND for Windows, Window for X11. If the surface is
    // set to nullptr, the video backend will run in headless mode.
    void* render_surface = nullptr;

    // Scale of the render surface. For hidpi systems, this will be >1.
    float render_surface_scale = 1.0f;

    // Window system type. Determines which GL context or Vulkan WSI is used.
    WindowSystemType type = WindowSystemType::Headless;
};

class WindowSDL {
    int keyboard_grab = 0;

public:
    explicit WindowSDL(s32 width, s32 height, Input::GameControllers* controllers,
                       std::string_view window_title);
    ~WindowSDL();

    struct PixelSize { s32 width, height; };
    static_assert(std::atomic<PixelSize>::is_always_lock_free);

    PixelSize GetPixelSize() const {
        return pixel_size.load(std::memory_order_relaxed);
    }
    s32 GetWidth() const {
        return GetPixelSize().width;
    }

    s32 GetHeight() const {
        return GetPixelSize().height;
    }

    bool IsOpen() const {
        return is_open;
    }

    [[nodiscard]] SDL_Window* GetSDLWindow() const {
        return window;
    }

    WindowSystemInfo GetWindowInfo() const {
        return window_info;
    }

    void SetIcon(std::span<const u8> png_data);

    void WaitEvent();
    void InitTimers();

    void RequestKeyboard();
    void ReleaseKeyboard();

private:
    void OnResize();
    void OnKeyboardMouseInput(const SDL_Event* event);
    void OnGamepadEvent(const SDL_Event* event);

private:
    void RefreshPixelSize();
    std::atomic<PixelSize> pixel_size;
    Input::GameControllers controllers{};
    WindowSystemInfo window_info{};
    SDL_Window* window{};
    bool flat_input{};
    bool mouse_released{};
    bool flat_text_box{}; // the keyboard types into a text box of the game, the pointer is free
    Input::FlatMouse::Attack attack;
    Input::FlatMouse::Wheel wheel;
    void CaptureFlatMouse();
    void DropFlatInput();
    void FlatWheel(Input::FlatMouse::Wheel::Do what);
    void FlatTextBox(bool open);
    bool is_shown{};
    bool is_open{true};
};

void SetWindowIcon(SDL_Window* window, const std::vector<u8>& png);
void SetDefaultWindowIcon(SDL_Window* window);

} // namespace Frontend
