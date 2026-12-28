@echo off
setlocal EnableDelayedExpansion

REM Boots the ZKT kernel in QEMU with the serial console attached to the
REM terminal, and an NE2000 on QEMU's user-mode network (the guest is
REM 10.0.2.15, the host 10.0.2.2). See docs/FOUNDING-PROPOSAL.md 4.3.
REM
REM Usage: tools\qemu-run.bat [path-to-kernel-elf [extra QEMU arguments...]]
REM   e.g. tools\qemu-run.bat build\manios-zkt.elf -append "export=/boot"

set "KERNEL=%~1"
if "%KERNEL%"=="" set "KERNEL=build\manios-zkt.elf"

if not "%~1"=="" shift

set "EXTRA_ARGS="
:collect_args
if "%~1"=="" goto run_qemu
set "EXTRA_ARGS=!EXTRA_ARGS! %1"
shift
goto collect_args

:run_qemu
if not exist "%KERNEL%" (
    echo error: kernel image not found at %KERNEL% ^(build it first: make^) 1>&2
    exit /b 1
)

REM A 486 is QEMU's oldest CPU model and the closest to ZKT's i386 target.
qemu-system-i386 -kernel "%KERNEL%" -cpu 486 -serial stdio -m 32 ^
    -netdev user,id=n0 -device ne2k_isa,netdev=n0,iobase=0x300,irq=9 %EXTRA_ARGS%
exit /b %ERRORLEVEL%
