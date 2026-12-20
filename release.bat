@echo off
set "GAME_EXE=MechAssault"
cd /d "%~dp0"
rem mechassault-recomp: release.bat [build folder name] [2002 build folder name]: out\build\release unless named (rev1:
rem out\build\rev1); the second, built with MECHASSAULT_RELEASE_DIR=2002 (CMakeLists.txt), gives the package the
rem original 2002 release's program (issue #11). Without it a 2002 copy is refused at start.
set "OUT=out\build\release"
if not "%~1"=="" set "OUT=out\build\%~1"
set "OUT2002="
if not "%~2"=="" set "OUT2002=out\build\%~2"
rem the Visual C++ runtime beside the executable, so a fresh Windows install needs nothing more
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -property installationPath`) do set "VSDIR=%%i"
for /d %%v in ("%VSDIR%\VC\Redist\MSVC\1*") do for /d %%c in ("%%v\x64\Microsoft.VC*.CRT") do set "VCRUNTIME=%%c"
if not exist "%OUT%\%GAME_EXE%.exe" call build.bat || exit /b 1
rem the configure step writes where the SDK is
if not exist "%OUT%\sdk_dir.txt" cmake --preset release >nul || exit /b 1
if not exist "%OUT%\sdk_dir.txt" echo %OUT%\sdk_dir.txt was not written, update the SDK. && exit /b 1
set /p SDK=<"%OUT%\sdk_dir.txt"
del /q "%GAME_EXE%.zip" 2>nul
rem mechassault-recomp: the portable layout
rem   MechAssault\MechAssault.exe, README.txt, recomplauncher.json, licenses\, resources\{game,settings,saves,logs,runtime\compiler}
rem The executable links the C runtime statically (MECHASSAULT_STATIC_CRT), so the root holds one file to start.
set "PKG=%OUT%\package\%GAME_EXE%"
rd /s /q "%OUT%\package" 2>nul
mkdir "%PKG%\licenses" "%PKG%\resources\game" "%PKG%\resources\settings" "%PKG%\resources\saves" "%PKG%\resources\logs" "%PKG%\resources\runtime"
copy /y "%OUT%\%GAME_EXE%.exe" "%PKG%\" >nul || exit /b 1
copy /y docs\release\README.txt "%PKG%\README.txt" >nul
copy /y "docs\release\ANTIVIRUS.txt" "%PKG%\" >nul || exit /b 1
rem mechassault-recomp: RecompLauncher reads recomplauncher.json from the top of the release, beside the program
copy /y recomplauncher.json "%PKG%\" >nul || exit /b 1
copy /y "%SDK%\THIRD_PARTY.txt" "%PKG%\licenses\" >nul
copy /y "%SDK%\LICENSE" "%PKG%\licenses\XboxXBE-Recomp-LICENSE.txt" >nul
copy /y "%SDK%\tools\LLVM-LICENSE.txt" "%PKG%\licenses\" >nul
rem mechassault-recomp: the licences of the libraries Online Play links in (online/CMakeLists.txt writes them)
if exist "%OUT%\licenses\*.txt" copy /y "%OUT%\licenses\*.txt" "%PKG%\licenses\" >nul
rem the compiler without its work folder or any built game code: the first start builds the game from the player's copy
robocopy "%OUT%\compiler" "%PKG%\resources\runtime\compiler" /e /xd work /xf *.dll *.obj *.lib *.pdb /njh /njs /nfl /ndl >nul
if errorlevel 8 exit /b 1
rem the import library of MechAssault.exe, which the game DLL links against on the player's PC (no game code)
copy /y "%OUT%\compiler\MechAssault.lib" "%PKG%\resources\runtime\compiler\" >nul || (echo MechAssault.lib missing from %OUT%\compiler & exit /b 1)
rem mechassault-recomp (from Breakdown): pipeline recipes recorded playing every mission and map
rem (tools\export_pipelines.py), built while one loads so a first visit does not freeze under Proton
rem (sdk\runtime\gpu\d3d12.cpp "pipeline recipes")
if exist config\pipelines.txt copy /y config\pipelines.txt "%PKG%\resources\runtime\pipelines.txt" >nul
rem mechassault-recomp: the original 2002 release's program, its import library and its configs, each in a 2002 folder
rem (sdk\runtime\app\game_code.cpp); the compiler, headers and pipeline recipes are shared
if defined OUT2002 (
    if not exist "%OUT2002%\%GAME_EXE%.exe" (echo %OUT2002%\%GAME_EXE%.exe missing & exit /b 1)
    mkdir "%PKG%\resources\runtime\2002" "%PKG%\resources\runtime\compiler\2002" "%PKG%\resources\runtime\compiler\config\2002"
    copy /y "%OUT2002%\%GAME_EXE%.exe" "%PKG%\resources\runtime\2002\" >nul || exit /b 1
    copy /y "%OUT2002%\compiler\%GAME_EXE%.lib" "%PKG%\resources\runtime\compiler\2002\" >nul || (echo %OUT2002%\compiler\%GAME_EXE%.lib missing & exit /b 1)
    copy /y config\2002\*.toml "%PKG%\resources\runtime\compiler\config\2002\" >nul || exit /b 1
)
rem xbe_recomp.exe is linked statically as well; older builds needed the VC runtime beside it
if not exist "%OUT%\compiler\xbe_recomp.exe" (echo compiler\xbe_recomp.exe missing & exit /b 1)
rem breakdown-recomp: the zip is written by tools\make_zip.ps1: entry names with "/" and Unix permissions, so Linux
rem unzip, Ark and bsdtar unpack it as Windows does (Steam Deck players run it under Proton). Compress-Archive in
rem Windows PowerShell 5.1 writes "\" in entry names, which unzip turns into folders nothing inside can be opened from.
powershell -NoProfile -ExecutionPolicy Bypass -File tools\make_zip.ps1 "%PKG%" "%OUT%\%GAME_EXE%.zip" || exit /b 1
