@echo off
setlocal enabledelayedexpansion

:: Background jobs re-enter this file as `build_all.bat :worker TARGET DISPLAY`; the
:: rest of the settings come from the parent through the environment.
if "%~1"==":worker" (
    call :worker %2 %3
    exit /b
)

:: `shift` below moves %0 too, so remember the script path now.
set "SELF=%~f0"
set "SCRIPT_DIR=%~dp0"
set "SCRIPT_DIR=%SCRIPT_DIR:~0,-1%"

if not defined BUILD_TYPE set "BUILD_TYPE=MinSizeRel"
if not defined MAX_PARALLEL set "MAX_PARALLEL=3"

:: Parse flags (--clean, -p, -j) before positional targets.
set "CLEAN=0"
set "POSARGS="
:parse_args
if "%~1"=="" goto parse_done
if /i "%~1"=="--clean" ( set "CLEAN=1" & shift & goto parse_args )
if /i "%~1"=="-p"      ( set "MAX_PARALLEL=%~2" & shift & shift & goto parse_args )
if /i "%~1"=="-j"      ( set "JOBS_PER_BUILD=%~2" & shift & shift & goto parse_args )
if /i "%~1"=="--help"  goto show_help
if /i "%~1"=="-h"      goto show_help
set "POSARGS=!POSARGS! %~1"
shift
goto parse_args
:parse_done

:: JOBS_PER_BUILD default = ceil(NUMBER_OF_PROCESSORS / MAX_PARALLEL)
if not defined JOBS_PER_BUILD (
    set /a "JOBS_PER_BUILD=(%NUMBER_OF_PROCESSORS% + %MAX_PARALLEL% - 1) / %MAX_PARALLEL%"
)

:: Pico SDK cmake bootstrap: the VS Code Pico extension puts cmake on PATH only in
:: its own terminals, so a plain cmd.exe run needs the SDK copy (newest installed).
where cmake >nul 2>&1
if !errorlevel! neq 0 (
    set "PICO_CMAKE_BIN="
    for /f "delims=" %%D in ('dir /b /ad /on "%USERPROFILE%\.pico-sdk\cmake" 2^>nul') do (
        if exist "%USERPROFILE%\.pico-sdk\cmake\%%D\bin\cmake.exe" set "PICO_CMAKE_BIN=%USERPROFILE%\.pico-sdk\cmake\%%D\bin"
    )
    if defined PICO_CMAKE_BIN set "PATH=!PICO_CMAKE_BIN!;%PATH%"
)

:: Auto-detect Ninja from Pico SDK (newest installed version — no hardcoded pin) or
:: system PATH
if not defined CMAKE_GENERATOR (
    set "PICO_NINJA="
    for /f "delims=" %%D in ('dir /b /ad /on "%USERPROFILE%\.pico-sdk\ninja" 2^>nul') do (
        if exist "%USERPROFILE%\.pico-sdk\ninja\%%D\ninja.exe" set "PICO_NINJA=%USERPROFILE%\.pico-sdk\ninja\%%D\ninja.exe"
    )
    if defined PICO_NINJA (
        set "CMAKE_GENERATOR=Ninja"
        set "CMAKE_MAKE_PROGRAM=!PICO_NINJA!"
    ) else (
        where ninja >nul 2>&1
        if !errorlevel! equ 0 (
            set "CMAKE_GENERATOR=Ninja"
        ) else (
            where nmake >nul 2>&1
            if !errorlevel! equ 0 (
                set "CMAKE_GENERATOR=NMake Makefiles"
            ) else (
                echo Error: no build tool found (ninja or nmake)
                exit /b 1
            )
        )
    )
)

:: ccache if available
set "CCACHE_ARGS="
set "HAVE_CCACHE=0"
where ccache >nul 2>&1
if !errorlevel! equ 0 (
    set "CCACHE_ARGS=-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DCMAKE_ASM_COMPILER_LAUNCHER=ccache"
    if not defined CCACHE_DIR set "CCACHE_DIR=%USERPROFILE%\.ccache"
    ccache --max-size=5G >nul 2>&1
    set "HAVE_CCACHE=1"
)

:: All available targets (RP2350 only — RP2040 boards were dropped)
set "ALL_TARGETS=MURM MURM2 PICO_PC PICO_DV ZERO2 PICO_PC2 FRUIT_JAM MURM_W MURM2_W PICO_DV_W PICO_PC_W MURM_WS MURM2_WS PICO_DV_WS PICO_PC_WS"
set "TFT_TARGETS=MURM MURM2"
set "TFT_ST_TARGETS="
set "SOFTTV_TARGETS=MURM MURM2"
:: Second image of the same board with -DZERO2_PIO_USB=ON (USB host on the second
:: Type-C). Not a display mode; it costs ~18 KB of SRAM, hence a separate firmware.
set "PIOUSB_TARGETS=ZERO2"
:: Display on GPIO 12-19 (the RP2350 HSTX pins). Base names: _W/_WS count as their base
:: board. They ship ONLY the HSTX image (-DHDMI_HSTX=TMDS), which drives VGA too (owner
:: 2026-11-26; PICO_PC2 cannot run PIO at all). Other VGA_HDMI images are pinned to PIO.
set "HSTX_TARGETS=PICO_PC MURM2 PICO_PC2 FRUIT_JAM"

if "%POSARGS%"=="" (
    set "TARGETS=%ALL_TARGETS%"
) else (
    set "TARGETS=%POSARGS%"
)

:: HOST is not a board: it is the SDL2 PC build (host/README.md) in build-all\host,
:: built before the firmware pairs and never part of "all". Unknown names are an error.
set "BUILD_HOST=0"
set "FW_TARGETS="
for %%T in (%TARGETS%) do (
    set "KNOWN=0"
    if /i "%%T"=="HOST" (
        set "BUILD_HOST=1"
        set "KNOWN=1"
    )
    for %%K in (%ALL_TARGETS% UNIVERSAL UNIVERSAL_W) do if "%%T"=="%%K" (
        set "FW_TARGETS=!FW_TARGETS! %%T"
        set "KNOWN=1"
    )
    if "!KNOWN!"=="0" (
        echo Error: unknown target %%T ^(known: %ALL_TARGETS% UNIVERSAL UNIVERSAL_W HOST^)
        exit /b 1
    )
)
set "TARGETS=%FW_TARGETS%"

if "%BUILD_HOST%"=="1" (
    call :build_host
    if errorlevel 1 exit /b 1
    if not defined TARGETS exit /b 0
)

:: Build PAIRS list as "TARGET:DISPLAY TARGET:DISPLAY ..."
set "PAIRS="
for %%T in (%TARGETS%) do (
    set "BASE_BOARD=%%T"
    set "BASE_BOARD=!BASE_BOARD:_WS=!"
    set "BASE_BOARD=!BASE_BOARD:_W=!"
    set "IS_HSTX=0"
    for %%M in (%HSTX_TARGETS%) do ( if "!BASE_BOARD!"=="%%M" set "IS_HSTX=1" )
    if "!IS_HSTX!"=="1" ( set "PAIRS=!PAIRS! %%T:HSTX" ) else ( set "PAIRS=!PAIRS! %%T:VGA_HDMI" )
    for %%M in (%TFT_TARGETS%) do ( if "%%T"=="%%M" set "PAIRS=!PAIRS! %%T:TFT_ILI9341" )
    for %%M in (%TFT_ST_TARGETS%) do ( if "%%T"=="%%M" set "PAIRS=!PAIRS! %%T:TFT_ST7789" )
    for %%M in (%SOFTTV_TARGETS%) do ( if "%%T"=="%%M" set "PAIRS=!PAIRS! %%T:SOFTTV" )
    for %%M in (%PIOUSB_TARGETS%) do ( if "%%T"=="%%M" set "PAIRS=!PAIRS! %%T:PIOUSB" )
)

:: Count pairs
set "PAIRS_COUNT=0"
for %%P in (%PAIRS%) do set /a PAIRS_COUNT+=1

echo === pico-speccy multi-target build ===
echo Targets:          %TARGETS%
echo Pairs:            %PAIRS_COUNT%
echo Build type:       %BUILD_TYPE%
echo Generator:        %CMAKE_GENERATOR%
echo Parallel targets: %MAX_PARALLEL%  (jobs per target: %JOBS_PER_BUILD%, CPUs=%NUMBER_OF_PROCESSORS%)
if "%HAVE_CCACHE%"=="1" ( echo ccache:           enabled ) else ( echo ccache:           not installed ^(choco install ccache / scoop install ccache^) )
echo Clean first:      %CLEAN%
echo.

set "OUTPUT_DIR=%SCRIPT_DIR%\firmware"
set "BUILD_ROOT=%SCRIPT_DIR%\build-all"
set "LOG_DIR=%BUILD_ROOT%\logs"
set "STATE_DIR=%LOG_DIR%\.state"
if not exist "%OUTPUT_DIR%" mkdir "%OUTPUT_DIR%"
if not exist "%LOG_DIR%"    mkdir "%LOG_DIR%"
if exist "%STATE_DIR%" rmdir /s /q "%STATE_DIR%"
mkdir "%STATE_DIR%"

:: Optional clean
if "%CLEAN%"=="1" (
    for %%P in (%PAIRS%) do (
        for /f "tokens=1,2 delims=:" %%A in ("%%P") do (
            if "%%B"=="VGA_HDMI" ( set "BD=%BUILD_ROOT%\%%A" ) else ( set "BD=%BUILD_ROOT%\%%A-%%B" )
            if exist "!BD!" (
                echo Cleaning !BD! ...
                rmdir /s /q "!BD!"
            )
        )
    )
    echo.
)

:: Comments inside ( ) blocks must be rem: a :: line there breaks the parser.
:: Launch pairs with bounded concurrency.
:: Each background worker is `build_all.bat :worker TARGET DISPLAY` in a cmd of its own.
:: We track running count via marker files in %STATE_DIR%.
set "START_TIME=%TIME%"

for %%P in (%PAIRS%) do (
    for /f "tokens=1,2 delims=:" %%A in ("%%P") do (
        call :wait_slot
        echo Starting %%A:%%B ...
        rem Unique marker per job: %%A-%%B.running
        type nul > "%STATE_DIR%\%%A-%%B.running"
        rem A worker that died before its own marker counts as failed, not as running.
        start "" /b cmd /c "cmd /c ""%SELF%" :worker %%A %%B" > "%LOG_DIR%\%%A-%%B.log" 2>&1 & if exist "%STATE_DIR%\%%A-%%B.running" ren "%STATE_DIR%\%%A-%%B.running" "%%A-%%B.fail""
    )
)

:: Wait for all to finish
:wait_all
call :count_running RUNNING
if !RUNNING! gtr 0 (
    ping -n 2 127.0.0.1 >nul
    goto wait_all
)

echo.
echo ========================================
echo  Build summary
echo ========================================

set "SUCCEEDED="
set "FAILED="
for %%F in ("%STATE_DIR%\*.ok") do (
    set "N=%%~nF"
    set "SUCCEEDED=!SUCCEEDED! !N!"
)
for %%F in ("%STATE_DIR%\*.fail") do (
    set "N=%%~nF"
    set "FAILED=!FAILED! !N!"
)

if defined SUCCEEDED (
    rem Start from a clean firmware dir so it only holds this run's current-version
    rem uf2s (no stale files from earlier PORT_VERSION/clock builds).
    del /q "%OUTPUT_DIR%\*.uf2" 2>nul
    echo Succeeded:!SUCCEEDED!
    for %%E in (!SUCCEEDED!) do (
        set "ENTRY=%%E"
        rem %%E is "TARGET-DISPLAY"; reconstruct build dir
        for /f "tokens=1,* delims=-" %%A in ("%%E") do (
            set "T=%%A"
            set "D=%%B"
        )
        rem Handle TARGET names containing '-' (e.g. MURM_P1-VGA_HDMI has none, but robustness)
        if "!D!"=="VGA_HDMI" (
            set "BD=%BUILD_ROOT%\!T!"
        ) else (
            set "BD=%BUILD_ROOT%\!T!-!D!"
        )
        rem Copy only the uf2 from THIS run's CMake config (BUILD_NAME embeds the
        rem current PORT_VERSION), not every stale *.uf2 left in the bin dir from
        rem earlier builds with different versions/clocks.
        set "BUILD_NAME="
        for /f "tokens=3" %%N in ('findstr /c:"-- BUILD_NAME:" "%LOG_DIR%\!T!-!D!.log" 2^>nul') do set "BUILD_NAME=%%N"
        if not defined BUILD_NAME (
            echo   !! could not determine BUILD_NAME from %LOG_DIR%\!T!-!D!.log -- skipping
        ) else (
            set "FW=!BD!\bin\%BUILD_TYPE%\!BUILD_NAME!.uf2"
            if exist "!FW!" (
                copy /y "!FW!" "%OUTPUT_DIR%\" >nul
                echo   !BUILD_NAME!.uf2
            ) else (
                echo   !! expected !FW! not found
            )
        )
    )
    echo.
    echo All .uf2 files copied to: %OUTPUT_DIR%\
)

if defined FAILED (
    echo.
    echo Failed:!FAILED!
    echo   See logs in %LOG_DIR%\
    rmdir /s /q "%STATE_DIR%"
    exit /b 1
)

if "%HAVE_CCACHE%"=="1" (
    echo.
    ccache -s 2>nul | findstr /i "cache"
)

rmdir /s /q "%STATE_DIR%"
echo.
echo All builds completed successfully!
goto :eof

:::::::::::::::::::::::::::::::::::::::::::::::::::::
:: Helpers
:::::::::::::::::::::::::::::::::::::::::::::::::::::

:: A goto inside the launch loop would end the loop, hence a subroutine.
:wait_slot
call :count_running RUNNING
if !RUNNING! geq %MAX_PARALLEL% (
    ping -n 2 127.0.0.1 >nul
    goto wait_slot
)
goto :eof

:: SDL2 PC build. MINGW_BIN / SDL2_DIR override the search in
:: %USERPROFILE%\.pico-speccy-tools (host/README.md, Windows).
:build_host
setlocal enabledelayedexpansion
set "TOOLS=%USERPROFILE%\.pico-speccy-tools"
set "HOST_DIR=%SCRIPT_DIR%\build-all\host"
set "HOST_LOG=%SCRIPT_DIR%\build-all\logs\HOST.log"
if not defined MINGW_BIN if exist "%TOOLS%\mingw\mingw64\bin\g++.exe" set "MINGW_BIN=%TOOLS%\mingw\mingw64\bin"
if defined MINGW_BIN set "PATH=!MINGW_BIN!;!PATH!"
where g++ >nul 2>&1
if !errorlevel! neq 0 (
    echo Error: HOST needs mingw-w64 g++ ^(MINGW_BIN or PATH, see host\README.md^)
    exit /b 1
)
if not defined SDL2_DIR for /f "delims=" %%D in ('dir /b /ad /on "%TOOLS%\sdl2" 2^>nul') do (
    if exist "%TOOLS%\sdl2\%%D\x86_64-w64-mingw32\lib\cmake\SDL2" set "SDL2_DIR=%TOOLS%\sdl2\%%D\x86_64-w64-mingw32\lib\cmake\SDL2"
)
if not defined SDL2_DIR (
    echo Error: HOST needs the SDL2 mingw development package ^(SDL2_DIR, see host\README.md^)
    exit /b 1
)
if "%CLEAN%"=="1" if exist "%HOST_DIR%" rmdir /s /q "%HOST_DIR%"
if not exist "%SCRIPT_DIR%\build-all\logs" mkdir "%SCRIPT_DIR%\build-all\logs"
set "H_ARGS=-S "%SCRIPT_DIR%\host" -B "%HOST_DIR%" -G "%CMAKE_GENERATOR%" -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ "-DSDL2_DIR=!SDL2_DIR:\=/!""
if defined CMAKE_MAKE_PROGRAM set "H_ARGS=!H_ARGS! "-DCMAKE_MAKE_PROGRAM=!CMAKE_MAKE_PROGRAM:\=/!""
echo === pico-speccy host (PC) build -^> build-all\host ===
cmake !H_ARGS! >"%HOST_LOG%" 2>&1
if !errorlevel! equ 0 cmake --build "%HOST_DIR%" --parallel %NUMBER_OF_PROCESSORS% >>"%HOST_LOG%" 2>&1
if !errorlevel! neq 0 (
    echo [FAIL] HOST    see %HOST_LOG%
    findstr /i /c:"error" /c:"undefined reference" "%HOST_LOG%"
    exit /b 1
)

:: The release archive, the one build_all.sh HOST_WIN makes: pico-speccy.exe without
:: its debug info (the build dir keeps the full one), SDL2.dll, SDL's README and
:: LICENSE in firmware\pico-speccy-host-win-x86_64-<version>.zip. This platform's
:: older archives go first, whatever their version.
set "HOST_VER="
for /f tokens^=2^ delims^=^" %%V in ('findstr /b /c:"set (PORT_VERSION " "%SCRIPT_DIR%\CMakeLists.txt"') do set "HOST_VER=%%V"
if not defined HOST_VER goto host_pkg_fail
set "PKG=pico-speccy-host-win-x86_64-!HOST_VER!"
set "STAGE=%HOST_DIR%\package"
set "FW_DIR=%SCRIPT_DIR%\firmware"
if exist "%STAGE%" rmdir /s /q "%STAGE%"
mkdir "%STAGE%\!PKG!"
if not exist "%FW_DIR%" mkdir "%FW_DIR%"
echo PACKAGE: !PKG!.zip >>"%HOST_LOG%"
strip -o "%STAGE%\!PKG!\pico-speccy.exe" "%HOST_DIR%\pico-speccy.exe" >>"%HOST_LOG%" 2>&1
if !errorlevel! neq 0 goto host_pkg_fail
copy /y "%HOST_DIR%\SDL2.dll" "%STAGE%\!PKG!\" >>"%HOST_LOG%" 2>&1
if !errorlevel! neq 0 goto host_pkg_fail
copy /y "%SCRIPT_DIR%\LICENSE" "%STAGE%\!PKG!\" >>"%HOST_LOG%" 2>&1
if !errorlevel! neq 0 goto host_pkg_fail
set "SDL_README=!SDL2_DIR!\..\..\..\..\README-SDL.txt"
if exist "!SDL_README!" copy /y "!SDL_README!" "%STAGE%\!PKG!\" >>"%HOST_LOG%" 2>&1
del /q "%FW_DIR%\pico-speccy-host-win-*" >nul 2>&1
:: Windows' own bsdtar writes a zip by the extension (-a); a GNU tar that comes first
:: on PATH with Git or MSYS does not, hence the full path. PowerShell without it.
set "SYSTAR=%SystemRoot%\System32\tar.exe"
if exist "%SYSTAR%" (
    "%SYSTAR%" -a -c -f "%FW_DIR%\!PKG!.zip" -C "%STAGE%" "!PKG!" >>"%HOST_LOG%" 2>&1
) else (
    powershell -NoProfile -ExecutionPolicy Bypass -Command "Compress-Archive -LiteralPath '%STAGE%\!PKG!' -DestinationPath '%FW_DIR%\!PKG!.zip' -Force" >>"%HOST_LOG%" 2>&1
)
if !errorlevel! neq 0 goto host_pkg_fail
if not exist "%FW_DIR%\!PKG!.zip" goto host_pkg_fail
rmdir /s /q "%STAGE%"
echo [OK]   HOST -^> build-all\host\pico-speccy.exe
echo        firmware\!PKG!.zip
exit /b 0

:host_pkg_fail
echo [FAIL] HOST package    see %HOST_LOG%
exit /b 1

:count_running
set /a _CNT=0
for %%F in ("%STATE_DIR%\*.running") do set /a _CNT+=1
set "%~1=!_CNT!"
goto :eof

:show_help
echo Usage: %~nx0 [--clean] [-j JOBS_PER_BUILD] [-p MAX_PARALLEL] [TARGETS...]
echo.
echo Env vars: BUILD_TYPE, MAX_PARALLEL, JOBS_PER_BUILD, CMAKE_GENERATOR
echo Targets:  MURM MURM2 PICO_PC PICO_DV ZERO2 PICO_PC2 FRUIT_JAM MURM_W MURM2_W PICO_DV_W PICO_PC_W MURM_WS MURM2_WS PICO_DV_WS PICO_PC_WS (default: all)
echo           HOST = the SDL2 PC build in build-all\host ^(not part of "all"^), packed with
echo                  SDL2.dll into firmware\pico-speccy-host-win-x86_64-^<ver^>.zip
echo           UNIVERSAL = one image for MURM/MURM2/PICO_PC/PICO_DV/ZERO2 (not part of "all")
exit /b 0

:::::::::::::::::::::::::::::::::::::::::::::::::::::
:: Worker subroutine: called as `%0 :worker TARGET DISPLAY`
:: Runs one build, drops .ok/.fail marker, removes .running marker.
:::::::::::::::::::::::::::::::::::::::::::::::::::::
:worker
setlocal enabledelayedexpansion
set "W_TARGET=%~1"
set "W_DISPLAY=%~2"
set "W_MARK=%STATE_DIR%\%W_TARGET%-%W_DISPLAY%"

if "%W_DISPLAY%"=="VGA_HDMI" (
    set "W_BUILD_DIR=%BUILD_ROOT%\%W_TARGET%"
    set "W_LABEL=%W_TARGET% (VGA_HDMI)"
) else (
    set "W_BUILD_DIR=%BUILD_ROOT%\%W_TARGET%-%W_DISPLAY%"
    set "W_LABEL=%W_TARGET% (%W_DISPLAY%)"
)

echo ========================================
echo  Building: %W_LABEL%
echo  Build dir: %W_BUILD_DIR%
echo ========================================

:: Clean stale CMake cache if generator or platform changed
if exist "%W_BUILD_DIR%\CMakeCache.txt" (
    set "W_NEED_CLEAN=0"
    for /f "tokens=2 delims==" %%G in ('findstr /b "CMAKE_GENERATOR:INTERNAL=" "%W_BUILD_DIR%\CMakeCache.txt" 2^>nul') do (
        if not "%%G"=="%CMAKE_GENERATOR%" (
            echo   Generator changed, cleaning cache...
            set "W_NEED_CLEAN=1"
        )
    )
    set "W_EXPECTED=rp2350-arm-s"
    for /f "tokens=2 delims==" %%G in ('findstr /b "PICO_PLATFORM:" "%W_BUILD_DIR%\CMakeCache.txt" 2^>nul') do (
        if not "%%G"=="!W_EXPECTED!" (
            echo   Platform changed ^(%%G -^> !W_EXPECTED!^), cleaning cache...
            set "W_NEED_CLEAN=1"
        )
    )
    if "!W_NEED_CLEAN!"=="1" (
        del /q "%W_BUILD_DIR%\CMakeCache.txt" 2>nul
        rmdir /s /q "%W_BUILD_DIR%\CMakeFiles" 2>nul
    )
)

if not exist "%W_BUILD_DIR%" mkdir "%W_BUILD_DIR%"

set "W_FLAGS=-D%W_TARGET%=ON"

if "%W_DISPLAY%"=="TFT_ILI9341" set "W_FLAGS=!W_FLAGS! -DTFT=ON -DILI9341=ON -DVGA_HDMI=OFF"
if "%W_DISPLAY%"=="TFT_ST7789"  set "W_FLAGS=!W_FLAGS! -DTFT=ON -DST7789=ON -DVGA_HDMI=OFF"
if "%W_DISPLAY%"=="SOFTTV"      set "W_FLAGS=!W_FLAGS! -DSOFTTV=ON -DVGA_HDMI=OFF"

:: Always explicit: the option default only applies to a fresh cache, so a build dir
:: configured while ZERO2_PIO_USB was still ON would keep emitting the PIOUSB image
:: under the plain name.
if "%W_DISPLAY%"=="PIOUSB" (
    set "W_FLAGS=!W_FLAGS! -DZERO2_PIO_USB=ON"
) else (
    set "W_FLAGS=!W_FLAGS! -DZERO2_PIO_USB=OFF"
)
:: HDMI back-end, explicit for the same reason: HSTX pair = TMDS, everything else PIO.
if "%W_DISPLAY%"=="HSTX" (
    set "W_FLAGS=!W_FLAGS! -DHDMI_HSTX=TMDS"
) else (
    set "W_FLAGS=!W_FLAGS! -DHDMI_HSTX=OFF"
)

set "W_ARGS=-B "%W_BUILD_DIR%" -S "%SCRIPT_DIR%" -G "%CMAKE_GENERATOR%" !W_FLAGS! %CCACHE_ARGS% -DCMAKE_BUILD_TYPE=%BUILD_TYPE%"
if defined CMAKE_MAKE_PROGRAM set "W_ARGS=!W_ARGS! -DCMAKE_MAKE_PROGRAM=!CMAKE_MAKE_PROGRAM!"

cmake !W_ARGS!
if !errorlevel! neq 0 goto worker_fail
cmake --build "%W_BUILD_DIR%" --parallel %JOBS_PER_BUILD%
if !errorlevel! neq 0 goto worker_fail

echo.
echo [OK] %W_LABEL% build succeeded
type nul > "%W_MARK%.ok"
del /q "%W_MARK%.running" 2>nul
endlocal
exit /b 0

:worker_fail
echo.
echo [FAIL] %W_LABEL% build failed
type nul > "%W_MARK%.fail"
del /q "%W_MARK%.running" 2>nul
endlocal
exit /b 1
