// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#pragma once
#include "../asset_files.h"
#include <GL/gl.h>
#include <stb_image.h>
#include <memory>
#include <utility>

namespace Launcher {
using AssetDevice = std::filesystem::path;

struct AssetImage {
    GLuint view{};
    int width{}, height{};
    uintptr_t Texture() const { return view; }
    AssetImage() = default;
    AssetImage(const AssetImage&) = delete;
    AssetImage& operator=(AssetImage&& other) noexcept {
        std::swap(view, other.view);
        width = other.width;
        height = other.height;
        return *this;
    }
    AssetImage(AssetImage&& other) noexcept { *this = std::move(other); }
    ~AssetImage() { if (view) glDeleteTextures(1, &view); }
};

inline AssetImage LoadAssetImage(AssetDevice* root, int id) {
    AssetImage image;
    const auto path = AssetFilePath(*root, id);
    int channels{};
    if (!stbi_info(path.c_str(), &image.width, &image.height, &channels) ||
        image.width < 1 || image.height < 1 || image.width > 1024 || image.height > 1024)
        return {};
    std::unique_ptr<unsigned char, decltype(&stbi_image_free)> rgba(
        stbi_load(path.c_str(), &image.width, &image.height, &channels, 4), stbi_image_free);
    if (!rgba) return {};
    glGenTextures(1, &image.view);
    glBindTexture(GL_TEXTURE_2D, image.view);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, image.width, image.height, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, rgba.get());
    return image;
}
}
