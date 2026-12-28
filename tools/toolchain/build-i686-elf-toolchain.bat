@echo off
setlocal EnableDelayedExpansion

REM Builds a dedicated i686-elf cross-compiler (binutils + GCC, C only,
REM no host libc linkage), per docs/FOUNDING-PROPOSAL.md 4.2.
REM
REM Usage: tools\toolchain\build-i686-elf-toolchain.bat
REM Installs into tools\toolchain\i686-elf\ (git-ignored).
REM
REM Building GNU binutils and GCC on Windows requires a POSIX shell (MSYS2,
REM Git Bash, or WSL). This script locates bash and runs the build script.

set "SCRIPT_DIR=%~dp0"
set "SH_SCRIPT=%SCRIPT_DIR%build-i686-elf-toolchain.sh"

where bash >nul 2>&1
if errorlevel 1 (
    echo error: bash not found in PATH. 1>&2
    echo Building the i686-elf cross-compiler on Windows requires MSYS2, Git Bash, or WSL. 1>&2
    exit /b 1
)

echo ==^> Running build-i686-elf-toolchain.sh via bash...
bash "%SH_SCRIPT%"
exit /b %ERRORLEVEL%
