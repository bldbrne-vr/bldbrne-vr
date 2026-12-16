// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
// headset_panel_check <libbenchmark_xr.so> <empty folder>: the launcher's headset panel against the
// mock headset. Starts no real OpenXR runtime.
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <thread>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "check.h"
#include "headset_panel.h"
#include "stb_image.h"
using namespace std::chrono_literals;
namespace fs = std::filesystem;
namespace {
bool Until(std::function<bool()> done, std::chrono::milliseconds limit = 6s) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (!done()) {
        if (std::chrono::steady_clock::now() > end) return false;
        std::this_thread::sleep_for(5ms);
    }
    return true;
}
// Four quarters: red, green / blue, white.
std::vector<uint8_t> Quarters(int w, int h) {
    std::vector<uint8_t> p(size_t(w) * h * 4, 255);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            uint8_t* at = &p[(size_t(y) * w + x) * 4];
            const bool right = x >= w / 2, low = y >= h / 2;
            at[0] = right == low ? 255 : 0;
            at[1] = right ? 255 : 0;
            at[2] = low ? 255 : 0;
        }
    return p;
}
std::string Read(const fs::path& path) {
    std::ifstream in(path);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}
} // namespace
int main(int argc, char** argv) {
    if (argc != 3) return 2;
    const fs::path work = fs::absolute(argv[2]);
    fs::create_directories(work);
    std::ofstream(work / "runtime.json")
        << "{\"file_format_version\":\"1.0.0\",\"runtime\":{\"library_path\":\""
        << fs::absolute(argv[1]).string() << "\"}}";
    setenv("MOCKXR_DUMP_DIR", work.c_str(), 1);
    setenv("MOCKXR_STATIC", "1", 1);
    Launcher::HeadsetPanel panel;

    // No runtime: a reason, soon, and the panel can be started again.
    setenv("XR_RUNTIME_JSON", (work / "missing.json").c_str(), 1);
    CHECK(panel.Idle() && panel.Start());
    CHECK(Until([&] { return panel.Idle(); }, 5s));
    CHECK(!panel.Status().empty());
    std::printf("without a runtime: %s\n", panel.Status().c_str());

    setenv("XR_RUNTIME_JSON", (work / "runtime.json").c_str(), 1);
    int dumps = 0;
    const auto shows = [&](int w, int h) {
        const std::string name = "panel" + std::to_string(++dumps);
        std::ofstream(work / "dump_now.tmp") << name << "\n";
        fs::rename(work / "dump_now.tmp", work / "dump_now");
        const fs::path file = work / (name + "_quad.png");
        if (!Until([&] { return fs::exists(file) && !fs::exists(work / "dump_now"); })) return false;
        std::this_thread::sleep_for(300ms);
        int iw = 0, ih = 0, n = 0;
        uint8_t* p = stbi_load(file.c_str(), &iw, &ih, &n, 4);
        if (!p) return false;
        const auto want = Quarters(w, h);
        int wrong = 0;
        for (size_t i = 0; iw == w && ih == h && i < want.size(); ++i)
            wrong += i % 4 != 3 && std::abs(int(p[i]) - int(want[i])) > 1;
        stbi_image_free(p);
        std::printf("dump %s: %dx%d, %d wrong\n", name.c_str(), iw, ih, wrong);
        return iw == w && ih == h && wrong == 0;
    };
    const auto picture = Quarters(1024, 768);
    CHECK(panel.Start());
    CHECK(!panel.Start());
    panel.Show(picture.data(), 1024, 768);
    CHECK(Until([&] { return panel.Showing(); }));
    std::printf("status: %s\n", panel.Status().c_str());
    CHECK(shows(1024, 768));

    // The mock's right hand rests at (0.2, 1.2) looking ahead, the head at height 1.6.
    const auto rest = panel.Take();
    std::printf("points at %.3f %.3f over %d\n", rest.u, rest.v, rest.over);
    CHECK(rest.over && !rest.down && !rest.back && rest.scroll == 0);
    CHECK(std::abs(rest.u - .618f) < .02f && std::abs(rest.v - .814f) < .02f);
    std::ofstream(work / "input.tmp") << "wait 0.2\ntrigger_right 0.3\nturn 0.3 0 1\nbutton_b 0.3\n"
                                         "turn 0.3 0 0.1\n";
    fs::rename(work / "input.tmp", work / "input.txt");
    int presses = 0, releases = 0, backs = 0;
    float scroll = 0;
    bool down = false;
    const auto end = std::chrono::steady_clock::now() + 4s;
    while (std::chrono::steady_clock::now() < end) {
        const auto in = panel.Take();
        presses += in.down && !down;
        releases += !in.down && down;
        down = in.down;
        backs += in.back;
        scroll += in.scroll;
        std::this_thread::sleep_for(3ms);
    }
    std::printf("presses %d releases %d backs %d scroll %.2f\n", presses, releases, backs, scroll);
    CHECK(presses == 1 && releases == 1 && backs == 1);
    CHECK(scroll > 2 && scroll < 12);

    // Recentred elsewhere: the panel comes along and is straight ahead again.
    std::ofstream(work / "input.tmp") << "drift 0.1 1.0 0\nwait 0.3\nrecenter_pose 0.2 200\n";
    fs::rename(work / "input.tmp", work / "input.txt");
    std::this_thread::sleep_for(2s);
    const auto moved = panel.Take();
    std::printf("after recentring points at %.3f %.3f\n", moved.u, moved.v);
    CHECK(moved.over && std::abs(moved.u - .029f) < .02f && std::abs(moved.v - .814f) < .02f);

    const auto wide = Quarters(1600, 900);
    panel.Show(wide.data(), 1600, 900);
    std::this_thread::sleep_for(200ms);
    CHECK(shows(1600, 900));

    for (int round = 0; round < 2; ++round) {
        const auto began = std::chrono::steady_clock::now();
        panel.RequestStop();
        CHECK(std::chrono::steady_clock::now() - began < 5ms);
        CHECK(Until([&] { return panel.Idle(); }, 3s));
        std::printf("let go after %lld ms, status '%s'\n",
                    (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - began).count(), panel.Status().c_str());
        CHECK(!panel.Showing() && panel.Status().empty());
        if (round == 0) {
            CHECK(panel.Start());
            CHECK(Until([&] { return panel.Showing(); }));
            CHECK(shows(1600, 900));
        }
    }
    std::istringstream log(Read(work / "mockxr.log"));
    for (std::string line; std::getline(log, line);)
        if (line.find("ERROR") != std::string::npos) {
            std::printf("mock: %s\n", line.c_str());
            CHECK(line.find("is not an interaction profile") != std::string::npos ||
                  line.find(", not enabled") != std::string::npos);
        }
    return Finish("headset panel");
}
