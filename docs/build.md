# EfiMirage build and development guide

[Project overview](../README.md) · [Installation and usage](usage.md)

For existing deployments, follow [Migrating from EfiGuard](usage.md#migrating-from-efiguard)
before replacing the driver or configuration file.

## Quick start

Run commands from the repository root. `just` also finds the root justfile when
invoked from a source subdirectory.

```sh
just                 # list tasks
just bootstrap       # one-time dependency setup; requires network access
just doctor          # offline prerequisite and pinned-revision checks
just build           # checks, RELEASE EFI + Windows console builds, publication
just verify          # recheck dist/release/ headers and checksums
just test-emulation  # OVMF self-tests for the Secure Boot emulation
```

On Arch Linux, host prerequisites are `just git make python gcc nasm
mingw-w64-gcc util-linux`. Standard POSIX utilities and GNU coreutils are also
used. Bootstrap installs Python dependencies only inside `deps/venv`; it does
not install host packages. Wine and MSVC are not needed for cross-compilation.

`just check` needs only `just`, Python, a POSIX shell, standard utilities, and
`flock`; it does not need EDK2, MinGW, network access, or the QEMU tooling.
`just test-unit` also needs GCC and the pinned EDK2/Zydis headers from bootstrap. It compiles
the loader and driver with native firmware mocks to check configuration boundaries and
boot-attempt lifetimes; it does not boot firmware or execute Windows images.
`just test-emulation` boots the images in OVMF using system QEMU/OVMF packages when
available, or the private `.tooling/` copy prepared with `python3 scripts/test/fetch-ovmf.py`
(see `docs/secureboot.md`). `just doctor` checks
build tools and dependency checkouts, not Windows/firmware runtime compatibility.

## GitHub Actions

The workflows use the same `just` commands as local builds, in an Arch Linux container on
GitHub-hosted Linux runners. Host packages follow Arch's rolling repositories; EDK2 and the
source submodules remain pinned by the repository. Each run bootstraps a fresh workspace.
Container build steps trust only the checkout path through job-local Git environment settings;
they do not write global Git configuration or disable ownership checks for other repositories.

- **CI** (`.github/workflows/ci.yaml`) runs on branch pushes and pull requests that change
  application/driver code, headers, scripts/tests, EDK2 or Visual Studio build files, `justfile`,
  submodule or formatting configuration, or Actions workflows. README, changelog, `docs/`,
  `.github/img/`, and issue-template-only changes do not start CI. Mixed code/documentation changes
  still run it, and manual dispatch is always available. CI checks scripts and pipeline tests,
  runs the native loader/driver tests, builds the release EFI and Windows console images, and
  verifies the bundle.
  A newer run on the same ref cancels the previous CI run.
- **CD** (`.github/workflows/release.yaml`) runs on every pushed tag, builds the release
  profile, and creates a **draft GitHub Release** named after the tag once the build passes.
  Manual dispatch on a branch offers `release`, `debug`, or `noopt` and produces Actions
  artifacts only. Dispatch on a tag always builds `release` and runs the release job too.
  Checks and native regression tests must pass before the bundle is uploaded.

A path-filtered CI workflow emits no check for documentation-only pull requests. If repository
rules require that check for every PR, use an always-running status gate instead of requiring
this filtered workflow unconditionally.

Download `efimirage-x64-<profile>` from the **CD run's Artifacts** section. Its ZIP contains
`EfiMirageDxe.efi`, `Loader.efi`, `EfiDSEFix.exe`, `install-vbs-task.ps1`, and
`SHA256SUMS` at the archive root. Retention uses the repository's
artifact-retention setting. Component build logs are uploaded by both
workflows, including after build failures, and retained for 14 days when available.

For tag runs, a separate release job downloads only the deployment artifact, verifies it again,
then attaches `efimirage-x64.zip` to the draft release. The ZIP contains the same five files at
its root; build logs are not release assets. Rerunning the workflow updates the release notes
and replaces the same-named asset.

Release notes come from the section of `CHANGELOG.md` whose version matches the tag exactly:
`2.2.0` selects `## [2.2.0]`, not `[Unreleased]`, `[2.2.01]`, or `[v2.2.0]`. Missing, empty, or
duplicate version sections fail the release job before a GitHub Release is created. Preview the
selection and metadata check with `python3 scripts/release-notes.py --verify-metadata -- 2.2.3`.

CI and build jobs use read-only repository permissions. Only the tag-only release job has
`contents: write`, using the built-in `GITHUB_TOKEN`; no extra repository secrets are required.
Checkout credentials are not persisted. Neither workflow signs binaries or installs them on a
machine. CI runs both OVMF suites on release, debug, and noopt images. Live Windows tests remain
separate from these workflows. Tagged releases also refuse a tag that disagrees with the package,
module, or Windows resource versions.

### Preparing a release

1. Set the release version in `EfiMiragePkg.dec`, `EfiMiragePkg.dsc`, and the four project
   `.inf` files. Update both numeric and string versions in
   `Application/EfiDSEFix/src/resource.rc`; Windows numeric versions use four components.
   Do not change UEFI specification or dependency versions. Change the configuration-protocol
   version only when its ABI or semantics change, as they do for `FakeDma` in 2.2.0.
2. Move the changelog entries into a dated version section and leave an empty `[Unreleased]`
   section above it. Keep each entry on one line of at most 100 characters.
3. Run `just build release`, `just verify release`, and `just test-emulation release`.
4. Commit the release changes, then create an annotated tag matching the changelog version
   (for example, `git tag -a 2.2.0 -m "Release 2.2.0"`). Push the commit and that tag to run CD.
5. After CD succeeds, open the generated draft under **Releases**, review its changelog notes
   and attached `efimirage-x64.zip`, then publish it. No manual release creation or asset upload
   is needed.

## Workspace layout

```text
Application/             upstream Loader and EfiDSEFix sources
  SecureBootTest/        OVMF boot-services self-test for the emulation
  SecureBootRuntimeTest/ OVMF post-SetVirtualAddressMap self-test
EfiMirageDxe/            upstream runtime driver and Zydis submodule
Include/                 shared driver/loader/client interfaces
EfiMiragePkg.{dsc,dec}   EDK2 package definitions
EfiMirage.{sln,props}    native Visual Studio build definitions
justfile                 supported task entry points
scripts/                 build orchestration and artifact verification
  test/                  pipeline regression tests, OVMF harness, Windows smoke test
  compat/mingw/          Windows headers needed for Linux cross-compilation
docs/                    installation, build, architecture, and emulation guides

deps/                    ignored: pinned EDK2 checkout, Python venv, task lock
out/                     ignored: intermediate and component build products
  edk2-ws/               EDK2 Conf/ state and Build/ tree
  packages/EfiMiragePkg  generated symlink to the repository root
  efi/<profile>/         EFI images, .debug symbols, .map files
  windows/<profile>/     console/ and native/ outputs, each with its own obj/
  logs/                  complete component build output
  bootstrap/             generated Python requirements
dist/<profile>/          ignored: complete, verified deployment bundle
.local/                  ignored: temporary regression-test workspaces
.tooling/                ignored: private QEMU + OVMF for the emulation tests
```

Source, scripts, tests, and documentation belong to the same Git repository.
Do not put local credentials, machine access keys, or deployed-machine state in
it. Nothing in the build pipeline connects to or changes a Windows host.

## Build pipeline

`just build [profile]` performs these steps in order:

1. Check build prerequisites and pinned dependency revisions.
2. Run `just check`'s checks: justfile formatting, shell/Python syntax, and
   synthetic artifact/build-failure regression tests, then `just test-unit`'s native loader
   and driver regression tests. A failing test stops the build before publication.
3. Build the EFI driver and loader. A nonzero EDK2 exit status stops the pipeline.
4. Build the Windows console utility. A compiler or linker error stops the pipeline.
5. Validate all three images: x64 PE32+ headers, expected subsystems, section
   bounds, and 4 KiB EFI file/section alignment.
6. Include `scripts/install-vbs-task.ps1`, prepare and verify a complete bundle with
   `SHA256SUMS`, then publish it to `dist/<profile>/`. Failed builds leave the previously
   published bundle alone.

Publication uses a prepared directory and two renames with rollback on failure;
it is not an atomic directory exchange. Tasks invoked through `just` share a
nonblocking workspace lock, so a second task refuses to race a build or clean.
A process or machine crash during publication can leave a `.PROFILE-previous-*`
backup in `dist/`; preserve it when recovering an interrupted publication.

Component recipes (`just efi`, `just windows`, `just native`) write **only to
out/**. They do not update published bundles. Use `just build` when you want a
complete bundle built from the current sources. Call the `just` recipes rather
than individual implementation scripts to get task locking and captured logs.

### Profiles and optional builds

| Command | EFI target | Windows configuration | Published bundle |
|---|---|---|---|
| `just build` / `just build release` | RELEASE | `-O2 -DNDEBUG` | `dist/release/` |
| `just build debug` | DEBUG | `-O0 -g -D_DEBUG` | `dist/debug/` |
| `just build noopt` | NOOPT | `-O0 -g -D_DEBUG` | `dist/noopt/` |
| `just native [profile]` | not built | native subsystem | none |

Profiles are lowercase. Each has isolated component outputs; debug/noopt cannot
replace release bundles. Windows has no separate NOOPT configuration, so that
profile uses the debug compiler flags in a separate output directory.

Every published bundle contains exactly:

```text
EfiMirageDxe.efi
Loader.efi
EfiDSEFix.exe
install-vbs-task.ps1
SHA256SUMS
```

Run `install-vbs-task.ps1` from a permanent extracted bundle location on Windows to
install the boot-time VBS task. By default it selects the adjacent `EfiDSEFix.exe`;
`-Exe` can select another executable and is resolved to an absolute path at installation.
Do not move the executable while the task is installed.

`just verify debug` selects a different bundle. Verification checks the complete
file set and recomputes checksums, including the installer, as well as inspecting
PE headers. It does not prove that a bundle matches later source edits, nor that
it will boot.
The pipeline does not sign images or create boot entries.

With Wine installed, `python3 scripts/test/test-windows-cli.py release` runs the built
Windows utility and checks exact command parsing without changing host firmware state.
`scripts/test/windev-smoke.ps1` exercises it on Windows; when the driver is loaded,
that smoke test restores the original CI value after the write test.

### Logs and cleanup

Full build output is saved to `out/logs/efi-<profile>.log`,
`windows-<profile>.log`, or `native-<profile>.log`. Successful builds print a
short summary; failures print the last 80 log lines and the full log path.
The next build of the same component/profile replaces its log.

```sh
just clean           # asks for confirmation; removes out/ and dist/ only
just build           # cold rebuild, reusing deps/
```

`just --yes clean` skips the confirmation for unattended use. No task runs
`git clean`, resets edits, deletes dependency checkouts, or changes Git history.

## Dependencies and toolchain details

`scripts/common.sh` pins EDK2 to `edk2-stable202608` and its exact commit. Bootstrap
initializes only the required EDK2 submodules, plus Zydis and its Zycore dependency
at the commits recorded by this repository. Existing checkouts at different
revisions are refused rather than overwritten. Bootstrap can be rerun: the venv
is reused, Python requirements are installed when their input hash changes,
and BaseTools uses incremental make. Host tools and EDK2's ranged Python
requirements are **not** a fully locked or bit-for-bit reproducible toolchain.

EDK2 resolves `EfiMiragePkg/...` through `out/packages/EfiMiragePkg`; its private
workspace keeps generated Conf/ and Build/ files out of the dependency checkout.
The added `SafeIntLib` mapping is needed by the loader's current library chain.
EDK2's optional PDB-copy make rules ignore missing PDB files themselves; there
is no wrapper exception that converts a failed build into success.

The MinGW build uses the repository's x64 `ntdllp.lib`, an explicit
`NtProcessStartupW` entry point, and no CRT. The console variant additionally
links `kernel32` for `WriteConsoleW`. The compatibility headers and the two
existing source adjustments preserve the upstream Vista-targeted ABI.

The optional native-subsystem executable uses `NtDisplayString` and cannot be
launched as a normal Win32 process. It stays in
`out/windows/<profile>/native/`, never in a published bundle.

## Manual builds

The Linux `just` workflow above is the standard build path. The manual EDK2 and
Visual Studio workflows remain available for other environments.

### EFI driver and loader

EfiMirage requires EDK2 to build. If you don't have EDK2 installed, follow the steps in [Getting
Started with
EDK2](https://github.com/tianocore/tianocore.github.io/wiki/Getting-Started-with-EDK-II) first as
the EDK2 build system is fairly complex to set up. This section assumes you have a `workspace`
directory that your `WORKSPACE` environment variable points to, with a copy of EDK2 checked out in
`workspace/edk2`. Supported compilers are MSVC, Clang, GCC and ICC.
1. Clone the EfiMirage repository into `workspace/edk2/EfiMiragePkg`.
2. Open a prompt or shell that sets up the environment variables for EDK2.
3. Run `build -a X64 -t VS2019 -p EfiMiragePkg/EfiMiragePkg.dsc -b RELEASE`, substituting your
   toolchain for VS2019.

This will produce `EfiMirageDxe.efi` and `Loader.efi` in
`workspace/Build/EfiMirage/RELEASE_VS2019/X64`.

### Windows utility

For a native Windows build, EfiDSEFix uses Visual Studio. The Linux workflow above
cross-compiles it with MinGW-w64 instead.
1. Open `EfiMirage.sln` and build the solution.

The output binary `EfiDSEFix.exe` will be in `Application/EfiDSEFix/bin`.

### VisualUefi projects

The Visual Studio solution also includes projects for `EfiMirageDxe.efi` and `Loader.efi` which can
be used with [VisualUefi](https://github.com/ionescu007/VisualUefi), but these projects are not
built by default as they will not link without additional code, and the build output will be
inferior (bigger) than what EDK2 produces. `Loader.efi` will not link at all due to VisualUefi
missing UefiBootManagerLib. These project files are thus meant as a development aid only and the EFI
files should still be compiled with EDK2. To set up VisualUefi for this purpose, clone the
repository into `workspace/VisualUefi` and open `EfiMirage.sln`.

## Validation status

Local validation on 2026-11-10 passed: release, debug, and noopt bundle builds,
optional native-subsystem builds, bundle verification, and the pipeline
regression suite. Debug/noopt/native builds left the release bundle unchanged.
Existing pinned dependencies were reused.

The loader uses the pinned EDK2 declarations for its private boot manager calls. Build all
three profiles when changing those calls: `noopt` exposes ABI mismatches that LTO may hide.
A successful build is not a substitute for booting the images under OVMF or on Windows.

### Runtime testing

The Windows smoke test (2026-11-06, Windows 11 Pro build 26300.9711 with Secure
Boot enabled) records successful help/information commands and expected failure
statuses without a loaded driver. With the driver loaded, the Secure Boot
emulation was verified on 2026-11-12 on Windows 11 with Secure Boot disabled in
the firmware: `EfiDSEFix -s` reported every source as enabled,
`Confirm-SecureBootUEFI` returned True and the `UEFISecureBootEnabled` registry
value flipped from 0 to 1, over repeated boots. Cryptographic authorization
remains a planned feature.

For a manual console smoke test on Windows, copy `scripts/test/windev-smoke.ps1` and the
console executable to that host, then run:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\windev-smoke.ps1 -Path .\EfiDSEFix.exe
```

The script probes `-c` first and expects the backdoor-dependent commands to succeed when a
working driver is loaded and to fail with `STATUS_INVALID_PARAMETER` when it is not, so the
same run is meaningful in both states. It includes state-changing commands (`-d` disables
DSE) and is not a general loaded-driver diagnostic. It skips
native-subsystem images. No remote access credentials or host-specific paths are
required by the script.
