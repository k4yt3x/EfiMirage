# Changelog

## [Unreleased]

## [2.2.3] - 2027-01-02

### Fixed

- Windows boot apps that return to the menu no longer prevent patching a later boot attempt.
- A returned Windows loader no longer leaves trusted fake-VBS state for the next boot.
- VBS-only setups keep the policy variable unreadable at runtime with Secure Boot emulation off.
- VBS and DMA query patches verify unique matches and function context before writing.
- A failed VBS query-site check no longer applies a partial set of emulation patches.
- The patched code-integrity query honors Windows' buffer and optional return-length rules.
- Out-of-range PE exports, resources, and unwind data are rejected before patching.
- Missing Windows image versions or sections skip unsafe patches instead of crashing boot.
- The loader finds its driver on its own volume before searching other volumes.
- The loader rejects directories, oversized files, and malformed UTF-16 configuration.
- The loader disarms its watchdog and clears BootCurrent after a boot attempt returns.
- `EfiDSEFix` rejects extra or malformed command arguments before requesting privileges.
- `EfiDSEFix -e <hex>` uses exactly the CI value supplied, including HVCI bits.
- `EfiDSEFix -a` creates missing DeviceGuard keys and volatile HVCI state.
- `EfiDSEFix -i` reports DMA state without failing on unsupported queries.
- `EfiDSEFix -i` reports a failed supported query instead of hiding its error.
- Noopt loader builds no longer crash from mismatched boot-manager calling conventions.
- CI boots release, debug, and noopt firmware tests under OVMF.
- Release tags with mismatched embedded versions fail before a draft release is created.

## [2.2.2] - 2026-12-29

### Fixed

- VBS/HVCI and Kernel DMA Protection reports on Windows 11 builds with different kernel layouts.

## [2.2.1] - 2026-11-20

### Changed

- Kernel DMA Protection emulation is now on by default.

## [2.2.0] - 2026-11-20

### Added

- Kernel DMA Protection state emulation (`FakeDma`), off by default.

### Changed

- Pair the 2.2.0 loader and driver; configuration protocol is now 0x101.

## [2.1.0] - 2026-11-20

### Added

- VBS and memory integrity emulation, on by default and configurable per boot.
- `EfiDSEFix -v` reports VBS/HVCI surfaces; `-a` restores registry and CI state.
- Release bundles include `install-vbs-task.ps1` to run `-a` at boot as SYSTEM.

### Changed

- Documentation-only pushes and pull requests no longer trigger CI.

### Fixed

- Failed VBS disablement no longer lets `EfiDSEFix` access kernel memory.
- `EfiDSEFix -a` refuses inactive emulation and reports incomplete state restoration.
- `EfiDSEFix -a` replaces persistent HVCI state keys with volatile ones.

## [2.0.0] - 2026-11-15

### Added

- Secure Boot state emulation, enabled by default and configurable per boot.
- Unattended configuration through `EfiMirage.cfg`, with `HOME` overrides.
- `EfiDSEFix -s` compares Secure Boot state across firmware, Windows, and the registry.
- A Linux `just` workflow for cross-compilation, bundle verification, and firmware tests.
- GitHub Actions checks for pushes and pull requests.
- Tag-triggered draft GitHub Releases with changelog notes and verified x64 bundles.

### Changed

- **Breaking:** EfiGuard becomes EfiMirage; [upgrade guide](docs/usage.md#migrating-from-efiguard).

### Fixed

- `EfiDSEFix` output redirected to a file or pipe is no longer lost.
- Failed Windows boots no longer leave the memory-access hook active for a fallback OS.
