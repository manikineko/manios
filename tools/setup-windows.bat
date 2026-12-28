@echo off
setlocal EnableDelayedExpansion

REM Detects tools required to build and run ManiOS on Windows and offers
REM to install any missing ones automatically using winget.
REM
REM Usage: tools\setup-windows.bat

echo.
echo ManiOS Windows Environment Check
echo ================================
echo.

set "MISSING_MAKE=0"
set "MISSING_PYTHON=0"
set "MISSING_QEMU=0"
set "MISSING_BASH=0"
set "MISSING_GCC=0"
set "HAS_WSL=0"
set "ANY_MISSING=0"

where wsl >nul 2>&1
if errorlevel 1 (
    echo [MISSING] wsl ^(recommended on Windows^)
) else (
    echo [OK]      wsl
    set "HAS_WSL=1"
)

where make >nul 2>&1
if errorlevel 1 (
    echo [MISSING] make
    set "MISSING_MAKE=1"
    set "ANY_MISSING=1"
) else (
    echo [OK]      make
)

where python3 >nul 2>&1
if errorlevel 1 (
    where python >nul 2>&1
    if errorlevel 1 (
        echo [MISSING] python / python3
        set "MISSING_PYTHON=1"
        set "ANY_MISSING=1"
    ) else (
        echo [OK]      python
    )
) else (
    echo [OK]      python3
)

where qemu-system-i386 >nul 2>&1
if errorlevel 1 (
    echo [MISSING] qemu-system-i386
    set "MISSING_QEMU=1"
    set "ANY_MISSING=1"
) else (
    echo [OK]      qemu-system-i386
)

where bash >nul 2>&1
if errorlevel 1 (
    echo [MISSING] bash ^(Git Bash / MSYS2 / WSL^)
    set "MISSING_BASH=1"
    set "ANY_MISSING=1"
) else (
    echo [OK]      bash
)

if exist "tools\toolchain\i686-elf\bin\i686-elf-gcc.exe" (
    echo [OK]      i686-elf-gcc ^(local toolchain^)
) else if exist "tools\toolchain\i686-elf\bin\i686-elf-gcc" (
    echo [OK]      i686-elf-gcc ^(local toolchain^)
) else (
    where i686-elf-gcc >nul 2>&1
    if errorlevel 1 (
        echo [MISSING] i686-elf-gcc ^(tools\toolchain\i686-elf\bin\^)
        set "MISSING_GCC=1"
        set "ANY_MISSING=1"
    ) else (
        echo [OK]      i686-elf-gcc ^(PATH^)
    )
)

echo.
if "%ANY_MISSING%"=="0" (
    echo All required tools are installed! You can run: npm run build
    exit /b 0
)

where winget >nul 2>&1
if errorlevel 1 (
    echo error: winget is not available on this system. 1>&2
    echo Please install the missing tools manually or install App Installer from the Microsoft Store. 1>&2
    exit /b 1
)

set /p "ANSWER=Install missing tools automatically? [Y/N]: "
if /i not "%ANSWER%"=="Y" (
    echo Skipped automatic installation.
    exit /b 0
)

echo.
if "%MISSING_MAKE%"=="1" (
    echo ==^> Installing GNU Make via winget...
    winget install --id ezwinports.make -e --accept-source-agreements --accept-package-agreements
)

if "%MISSING_PYTHON%"=="1" (
    echo ==^> Installing Python 3 via winget...
    winget install --id Python.Python.3.12 -e --accept-source-agreements --accept-package-agreements
)

if "%MISSING_QEMU%"=="1" (
    echo ==^> Installing QEMU via winget...
    winget install --id SoftwareFreedomConservancy.QEMU -e --accept-source-agreements --accept-package-agreements
)

if "%MISSING_BASH%"=="1" (
    echo ==^> Installing Git for Windows ^(includes Git Bash^) via winget...
    winget install --id Git.Git -e --accept-source-agreements --accept-package-agreements
)

if "%MISSING_GCC%"=="1" (
    echo.
    if "%HAS_WSL%"=="1" (
        echo WSL detected! For the cleanest build without Windows toolchain issues, run:
        echo   wsl make toolchain
        echo   wsl make all
    ) else (
        where bash >nul 2>&1
        if errorlevel 1 (
            echo Note: Restart your terminal so newly installed tools ^(bash/make/qemu/python^) are in PATH,
            echo then run: npm run toolchain:build
        ) else (
            set /p "BUILD_TC=Build the i686-elf cross-compiler now? (takes several minutes) [Y/N]: "
            if /i "!BUILD_TC!"=="Y" (
                call "tools\toolchain\build-i686-elf-toolchain.bat"
            ) else (
                echo You can build it later with: npm run toolchain:build
            )
        )
    )
)

echo.
echo Done! Restart your terminal if new tools were installed so PATH updates take effect.
exit /b 0
