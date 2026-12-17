# Linux PGO

The Linux builds use the same profile-guided optimisation as the Windows ones (`build_fast.cmd`):
ThinLTO plus a Clang profile of the renderer (`BBVR_PGO_SCOPE=VIDEO`; every other file builds as
without PGO). `build_linux.sh` is the Linux script. It needs Clang, LLD and `llvm-profdata` of
the **same LLVM version**: a profile only works with the compiler version that recorded it.

## Using a profile

Two profiles, as on Windows. Removing log calls changes the hot code, so each build has its own:

| Build | Profile |
|---|---|
| `build_linux.sh USE` (logging) | `tools/release/local/pgo/linux-log.profdata` |
| `build_linux.sh PLAY` (logs compiled out) | `tools/release/local/pgo/linux-nolog.profdata` |

`tools/release/local` is ignored by git. Profiles are kept out of the repository and archived with
a release, as on Windows.

Examples:
- `build_linux.sh PLAY`: the release emulator in `tools/release/local/build-linux-play/shadps4`.
- `build_linux.sh PLAY --portable`: the same for older systems (glibc 2.35). The sysroot comes from
  `scripts/linux_sysroot.py`, in `$BBVR_LINUX_SYSROOT`.
- `build_linux.sh PLAY --appimage <package> <out.AppImage>`: also an AppImage of an unpacked Linux
  package, with this emulator laid over it. It needs `launcher/linux/package_appimage.sh`.
- `build_linux.sh OFF`: no PGO and no ThinLTO.

### Profiles are path-neutral

Clang names a file-local function in a profile by its source file's **full path**. Neither
`-ffile-prefix-map` nor any other prefix map changes that (Clang 23). So a profile as recorded
carries the recording computer's folders. On any other computer its file-local functions, about
30% of them, never match.

The profiles are therefore kept with `@BBVR_SOURCE@/` in place of the source folder (`pgo_profile.sh
neutral`). `build_linux.sh` writes a copy with the builder's own folder back in (`pgo_profile.sh
localize`, into the build folder) and builds with that. The conversion goes through llvm-profdata's
text form, so counts, hashes and value profiles stay exactly as recorded. Converting a profile to
neutral and back gives a byte-identical text profile.

## Recording a profile

1. **Build the training emulator:** `build_linux.sh GENERATE` for the logging profile, or
   `build_linux.sh GENERATE_PLAY` for the play profile.
2. **Play it from three saves,** a run each. Set `LLVM_PROFILE_FILE=<folder>/%p.profraw` and
   `VR_PGO_DUMP_AFTER_S=65`; the emulator writes its profile after 65 s (`pgo_capture.h`).
   - **the launcher benchmark's own save;**
   - **a save in Iosefka's Clinic;**
   - **a player's own save** in the middle of the game.

   In each, look and swing around for the whole time. The current profiles were recorded with:
   - native stereo, DLSS on, render scale −20%, foveated rendering on;
   - 90 Hz;
   - continuous head swings and nods.
3. **Merge the runs:** `llvm-profdata merge -o recorded.profdata <folder>/*.profraw`.
4. **Make it path-neutral:**
   `pgo_profile.sh neutral recorded.profdata tools/release/local/pgo/linux-nolog.profdata <source folder>`.
   Use the source folder the training build was made from (this checkout's `source`). The script
   refuses a profile that still has an absolute path in it.

## The current profiles

Recorded 2026-12-13 with Clang 23.1.7 from the three saves above. They're path-neutral, and
attached to the pull request that added this script:

| Profile | Functions | Size |
|---|---|---|
| `linux-log.profdata` | 44,987 | 13 MB |
| `linux-nolog.profdata` | 42,420 | 11 MB |
