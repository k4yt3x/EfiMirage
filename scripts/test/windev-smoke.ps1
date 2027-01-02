# Smoke test for a cross-compiled EfiDSEFix.exe on the Windows host.
#
# Verifies that the MinGW link produced a binary that actually loads and runs,
# and that command dispatch and NTSTATUS propagation work. It probes -c first:
# without a working driver, backdoor commands must fail; with a working driver,
# they must succeed. The original CI value is restored in a finally block.
#
# ONLY VALID FOR THE CONSOLE BUILD (EfiDSEFix.exe). The native-subsystem build
# (EfiDSEFix-native.exe, SUBSYSTEM_NATIVE / 0x1) is rejected by the Win32
# loader with "The %1 application cannot be run in Win32 mode" -- it can only be
# started by the kernel during early boot. This script therefore refuses to run
# against a native-subsystem image rather than reporting failures that say
# nothing about the binary.
#
# Usage, from the Windows host:
#   powershell -NoProfile -ExecutionPolicy Bypass -File windev-smoke.ps1 [-Path <exe>]
#
# Copy the script and console executable to the test host before invoking it.
param(
    [string]$Path = '.\EfiDSEFix.exe'
)

if (-not (Test-Path $Path)) {
    Write-Error "not found: $Path"
    exit 1
}

# Read the PE subsystem so a native-subsystem image is rejected up front.
# 0xE_lfanew at 0x3C; optional header starts at e_lfanew + 24; Subsystem is at
# offset 0x44 into the optional header (PE32+).
$bytes = [System.IO.File]::ReadAllBytes((Resolve-Path $Path))
if ($bytes.Length -lt 0x100) {
    Write-Error "not a PE file: $Path"
    exit 1
}
$e_lfanew = [BitConverter]::ToInt32($bytes, 0x3C)
$subsystem = [BitConverter]::ToUInt16($bytes, $e_lfanew + 24 + 0x44)

Write-Host ("subsystem: 0x{0:X2}" -f $subsystem)
if ($subsystem -eq 0x01) {
    Write-Host 'This is a NATIVE-subsystem build (EfiDSEFix-native.exe).'
    Write-Host 'It cannot run as a Win32 process; skipping. Nothing is wrong with the binary.'
    exit 0
}
if ($subsystem -ne 0x03) {
    Write-Host "unexpected subsystem 0x$('{0:X2}' -f $subsystem); expected 0x03 (console)"
    exit 1
}

# Exact command dispatch is checked before privileges; invalid syntax always fails.
$expected = [ordered]@{
    ''   = 0x00000000
    '-h' = 0x00000000
    '-i' = 0x00000000
    '-z' = 0xC000000D
    '-vfoo' = 0xC000000D
    '-hfoo' = 0xC000000D
    '-c 1' = 0xC000000D
    '-e 123xyz' = 0xC000000D
    '-e 100000000' = 0xC000000D
    '-c' = 0xC000000D
    '-r' = 0xC000000D
    '-d' = 0xC000000D
    # Reads firmware variables and the registry only: 0 when every source agrees,
    # STATUS_UNSUCCESSFUL (0xC0000001) when they do not, which is legitimate on a
    # machine without EfiMirage.
    '-s' = 0x00000000
}

# The backdoor-dependent commands succeed when a working driver is loaded and fail without one.
# Probe once with -c so the same script is meaningful in both states. A failed launch must not
# look like a successful probe: $null -band 0xFFFFFFFF is 0, which would read as "loaded".
$driverLoaded = $false
try {
    $probe = Start-Process -FilePath $Path -ArgumentList '-c' -Wait -PassThru -NoNewWindow -ErrorAction Stop
    $driverLoaded = ($null -ne $probe) -and ((($probe.ExitCode -band 0xFFFFFFFF) -eq 0))
} catch {
    Write-Host ("probe failed: {0}" -f $_.Exception.Message)
}
Write-Host ("driver loaded: {0}" -f $driverLoaded)
if ($driverLoaded) {
    $expected['-c'] = 0x00000000
    $expected['-r'] = 0x00000000
    $expected.Remove('-d')
}

$failed = 0
foreach ($a in $expected.Keys) {
    $got = $null
    try {
        # -ArgumentList rejects an empty array, so omit it for the no-argument case.
        $spArgs = @{
            FilePath     = $Path
            Wait         = $true
            PassThru     = $true
            NoNewWindow  = $true
            ErrorAction  = 'Stop'
        }
        if ($a -ne '') { $spArgs['ArgumentList'] = $a }
        $p = Start-Process @spArgs
        $got = $p.ExitCode
    } catch {
        # Report the loader's own message; guessing at an exit code here would
        # hide a link or image-layout problem behind a plausible-looking number.
        '{0,-5} LAUNCH FAILED: {1}' -f "[$a]", $_.Exception.Message
        $failed++
        continue
    }

    $want = $expected[$a]
    $got32 = $got -band 0xFFFFFFFF
    # -s is a report, not an action: STATUS_UNSUCCESSFUL means "not consistently enabled",
    # which is a legitimate result on firmware without Secure Boot rather than a failure.
    $ok = ($got32 -eq $want) -or ($a -eq '-s' -and $got32 -in 0, 0xC0000001) -or
        (-not $driverLoaded -and $a -in @('-c', '-r', '-d') -and
            $got32 -in @(0xC000000D, 0xC00000BB, 0xC000000E))
    if (-not $ok) { $failed++ }
    '{0,-5} want 0x{1:X8} got 0x{2:X8}  {3}' -f "[$a]", $want, $got32, $(if ($ok) {'ok'} else {'MISMATCH'})
}

if ($driverLoaded) {
    $readOutput = & $Path -r 2>&1
    $readStatus = $LASTEXITCODE -band 0xFFFFFFFF
    $match = [regex]::Match(($readOutput -join "`n"), 'value: 0x([0-9a-fA-F]+)')
    if ($readStatus -ne 0 -or -not $match.Success) {
        Write-Host 'Cannot capture the original CI value; refusing to change DSE.'
        $failed++
    } else {
        $original = $match.Groups[1].Value
        try {
            $disabled = Start-Process -FilePath $Path -ArgumentList '-d' -Wait -PassThru -NoNewWindow -ErrorAction Stop
            if (($disabled.ExitCode -band 0xFFFFFFFF) -ne 0) {
                Write-Host ('[-d] failed: 0x{0:X8}' -f ($disabled.ExitCode -band 0xFFFFFFFF))
                $failed++
            }
        } catch {
            Write-Host ("[-d] launch failed: {0}" -f $_.Exception.Message)
            $failed++
        } finally {
            try {
                $restore = Start-Process -FilePath $Path -ArgumentList "-e $original" -Wait -PassThru -NoNewWindow -ErrorAction Stop
                if (($restore.ExitCode -band 0xFFFFFFFF) -ne 0) {
                    Write-Host ('[-e] CI restoration failed: 0x{0:X8}' -f ($restore.ExitCode -band 0xFFFFFFFF))
                    $failed++
                }
            } catch {
                Write-Host ("[-e] CI restoration could not start: {0}" -f $_.Exception.Message)
                $failed++
            }
        }
    }
}

Write-Host ''
if ($failed -gt 0) {
    Write-Host "$failed check(s) failed"
    exit 1
}
Write-Host 'all checks passed'
