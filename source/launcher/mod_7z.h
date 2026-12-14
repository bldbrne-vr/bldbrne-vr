// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#pragma once
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>

namespace Launcher::Mods {
struct ArchiveMember {
    std::string name;
    uint64_t size;
    unsigned crc, attributes;
    bool directory, supported;
};

class SevenZip {
public:
    explicit SevenZip(const std::filesystem::path& path);
    ~SevenZip();
    unsigned Count() const;
    ArchiveMember Member(unsigned index) const;
    bool Extract(unsigned index, FILE* output);
private:
    struct State;
    std::unique_ptr<State> state;
};
} // namespace Launcher::Mods
