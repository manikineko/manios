@echo off
setlocal EnableDelayedExpansion

REM CI gate: boots the kernel headlessly in QEMU under several machine
REM configurations and checks the serial console for each milestone's
REM marker, the shell's prompt, and the absence of a panic.
REM
REM Usage: tests\boot_smoke_test.bat [path-to-kernel-elf]

set "KERNEL=%~1"
if "%KERNEL%"=="" set "KERNEL=build\manios-zkt.elf"
set "TIMEOUT_SECS=15"
set "PROMPT=manios%% "

if not exist "%KERNEL%" (
    echo error: kernel image not found at %KERNEL% ^(build it first: make^) 1>&2
    exit /b 1
)

set "LOG=%TEMP%\manios_smoke_%RANDOM%.log"
set "QEMU_ERR=%TEMP%\manios_smoke_err_%RANDOM%.log"
set "FAILED=0"

call :run_case 8 486 "small old-hardware machine"
call :run_case 256 486 "typical memory size"
call :run_case 4096 qemu32 "RAM above 4 GiB must be ignored"

if exist "%LOG%" del /q "%LOG%"
if exist "%QEMU_ERR%" del /q "%QEMU_ERR%"
exit /b %FAILED%

:run_case
set "MEM=%~1"
set "CPU=%~2"
set "WHY=%~3"

type nul > "%LOG%"
type nul > "%QEMU_ERR%"

powershell -NoProfile -Command ^
  "$p = Start-Process -FilePath 'qemu-system-i386' -ArgumentList '-kernel','%KERNEL%','-cpu','%CPU%','-m','%MEM%','-serial','file:%LOG%','-display','none','-no-reboot' -RedirectStandardError '%QEMU_ERR%' -PassThru -NoNewWindow;" ^
  "$deadline = (Get-Date).AddSeconds(%TIMEOUT_SECS%);" ^
  "while ((Get-Date) -lt $deadline -and -not $p.HasExited) {" ^
  "  if (Test-Path '%LOG%') {" ^
  "    $c = Get-Content -Raw -ErrorAction SilentlyContinue '%LOG%';" ^
  "    if ($c -and ($c.Contains('%PROMPT%') -or $c.Contains('ZKT PANIC'))) { break }" ^
  "  }" ^
  "  Start-Sleep -Milliseconds 200;" ^
  "}" ^
  "if ($p.HasExited) { Add-Content -Path '%QEMU_ERR%' -Value '(QEMU exited on its own: triple fault, or failed to start)' }" ^
  "else { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }"

set "CASE_OK=1"
findstr /L /C:"ZKT PANIC" "%LOG%" >nul 2>&1 && set "CASE_OK=0"

for %%M in (
  "Milestone M1: kernel console reached."
  "Milestone M2: memory manager online (self-test passed)."
  "Milestone M3: interrupts online (PIT timer at 100 Hz)."
  "Milestone M4: kernel threads online (cooperative + preemptive scheduling, self-test passed)."
  "Milestone M5: driver framework online (keyboard + serial console input, mutex self-test passed)."
  "Milestone M6: ATA storage driver online."
  "Milestone M7: VFS online (namespaces, union directories, FAT; self-test passed)."
  "Milestone M8: userspace online (ring 3 processes, system calls; self-test passed)."
  "Milestone M9: libc, ABI v2 and shell online (self-test passed)."
  "Milestone M10: network online (IPv4/UDP, ZRP; loopback self-test passed)."
  "Milestone M11: graphics online (framebuffer, 2D library; self-test passed)."
  "Milestone M12: pipes, input devices and userspace file servers online (self-test passed)."
  "Milestone M13: cluster roles online (authenticated ZRP2, exports, cpu service; self-test passed)."
  "manios%% "
) do (
  findstr /L /C:%%M "%LOG%" >nul 2>&1 || set "CASE_OK=0"
)

if "%CASE_OK%"=="1" (
    echo PASS: %MEM% MiB, cpu=%CPU% ^(%WHY%^)
) else (
    echo FAIL: %MEM% MiB, cpu=%CPU% ^(%WHY%^)
    echo --- serial log ---
    type "%LOG%"
    echo --- qemu stderr ---
    type "%QEMU_ERR%"
    echo -------------------
    set "FAILED=1"
)
exit /b 0
