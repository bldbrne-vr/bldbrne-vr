# Bldbrne-VR on Linux

The native runtime incorporates Dr-Bongjoose’s [Linux build fixes from PR #41](https://github.com/bldbrne-vr/bldbrne-vr/pull/41). The contributor tested their version in-game on a Valve Index with SteamVR and NVIDIA. The launcher and portable packaging described here are maintained in this tree.

Extract the Linux archive into its own folder and run `./Bldbrne-VR`. Select the Bloodborne 1.09 folder containing `eboot.bin`. The launcher checks executable signatures and shows whether it found The Old Hunters. Select a separate DLC folder if needed.

The archive includes `LINUX-RUNTIME.txt` with the glibc and libstdc++ versions imported by its binaries. These depend on the distribution used to build the archive. Compare its glibc entry with `ldd --version` on the gaming PC.

The frontend requires x86-64 Linux, Python 3.12 or newer with Tk, an OpenGL 3 desktop driver, and an X11 or XWayland display. Fontconfig selects the installed sans, serif and italic faces (Liberation or DejaVu work well). Playing requires a working Vulkan driver and an active native OpenXR runtime. Start the headset first. `./Bldbrne-VR --headset` prints the name and per-eye sizes reported by OpenXR.

The headset report also includes the Vulkan GPU's UUID when available. On hybrid systems Perf Scan uses this ID to measure the same GPU the headset uses. An active refresh rate of zero means the runtime did not supply one. In that case, choose the headset's rate in Perf Scan to override its 90 Hz default.

Player data lives under `$XDG_DATA_HOME/Bldbrne-VR`, defaulting to `~/.local/share/Bldbrne-VR`. Saves and settings persist across versions. Perf Scan creates a separate emulator profile for its benchmark save. Updates use the official GitHub release feed and require a published Linux archive with its digest.

## Using the launcher

Use the sidebar to edit VR settings, manage ZIP and 7z mods, or explore controller bindings in the main window. Controls has separate gameplay and menu diagrams for Quest, PS VR2, Steam Frame and Index. Vive and Windows MR have searchable bindings. Perf Scan keeps reports under `benchmarks/` in the player data folder. Open a report to see measured FPS and GPU frame time. Play, the VR settings tabs, illustrated Controls, the Mod library and Perf Scan use the Windows ImGui layouts. Search across tabs or select a setting link in the controls guide. Play style and handedness are saved in vr.ini when you select Save settings or launch. A scan reuses its own shader cache between trials. Confirmed recommendations, limited-headroom fallbacks and single-run estimates are labeled separately. A saved suggestion can be applied again after the launcher checks the current configuration and headset. Older reports are available for viewing.

On first launch, Play shows the upscaler or reduced far shadows selected for your GPU and offers a Perf Scan. The wide desktop mirror in optional setup opens fullscreen and shows both eyes at full frame rate. With the option off, the normal desktop mirror opens in a window. For a single command-line launch, `--fullscreen` or `--no-fullscreen` overrides the window mode.

**Desktop shortcut** creates an entry that opens this copy of the launcher. Move the portable folder first if you plan to keep it somewhere else. Run the shortcut action again after moving it.

## Building

Build the emulator with the repository's Linux SDL build instructions and populated submodules. Build the launcher and benchmark runtime separately.

```sh
cmake -S launcher -B build-launcher -DCMAKE_BUILD_TYPE=Release
cmake --build build-launcher --parallel
cmake --install build-launcher --prefix "$PWD/linux-launcher"
cmake -S launcher/benchmark_runtime -B build-mock -DCMAKE_BUILD_TYPE=Release
cmake --build build-mock --target benchmark_xr --parallel
python3 launcher/linux/smoke_test.py linux-launcher
xvfb-run -a python3 launcher/linux/smoke_pointer.py linux-launcher
```

Use `python3 launcher/linux/package.py --help` for the portable packaging inputs. Use the same release fixture and license directory as the Windows packaging job. Packaging uses GNU readelf from binutils to record binary requirements. The packager verifies the benchmark save manifest and the pinned upstream Linux Real-ESRGAN archive. Set `-DBBVR_VERSION=<release>` when configuring the launcher for distribution.

## Validation scope

The launcher smoke test uses disposable game metadata and a recording executable to check launch arguments, settings, saves and mod handling. Hardware validation requires a Linux Vulkan GPU, headset and game installation. The current Linux backend offers native rendering and DIBR. The native Linux package includes NVIDIA DLSS Super Resolution and the FSR 3.1.5 and FSR 4 v0.7 INT8 providers. Graphics exposes them when the corresponding device capabilities and files are present. Linux does not include the Windows DLSS 5 or FSR 4.1.2 providers.

## Packaging the native upscalers

Fetch the pinned NVIDIA SDK with `python3 tools/upscalers/fetch_temporal_dependencies.py --provider dlss-linux`. Configure the project's `adapted/dlss_bridge` with `DLSS_SDK_ROOT` pointing to the verified `local/dependencies/dlss-linux` tree and `VR_DLSS_PROJECT_ID=912f2bf4-a4f6-52b1-ab87-390c03f12ff9`. Build `adapted/fsr4_bridge` against Linux Vulkan headers and loader. Both source directories are under `tools/upscalers`. Pass the resulting shared libraries, verified SDK tree, and the Windows release's FSR shader manifest to the packager. It checks the shader assets against that manifest and includes the guarded pass 11 for every preset and height tier.

For FSR 3.1.5 use FireBurn/FSR-Vulkan at c64f093404125e960813f95f1996c14780f0dd69. Set `FSR31_SOURCE` to that checkout, put DXC and spirv-val on PATH and run `adapted/fsr31_bridge/build_ldr.py` using Python. Configure `adapted/fsr31_bridge` with `-DFSR31_SOURCE=<checkout> -DFSR31_PRODUCTION=ON`, build and run ctest. The package takes the resulting shared library and the release FSR 3.1.5 license directory.
