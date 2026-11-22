@echo off
setlocal

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo vswhere.exe not found. Install Visual Studio with the C++ workload.
    exit /b 1
)

for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS_PATH=%%i"
if not defined VS_PATH (
    echo No Visual Studio installation with C++ tools found.
    exit /b 1
)

call "%VS_PATH%\Common7\Tools\VsDevCmd.bat" -arch=x64
if errorlevel 1 exit /b %errorlevel%

cd /d "%~dp0\..\.."

if not defined BUILD_TYPE set "BUILD_TYPE=Release"
if not defined BUILD_DIR (
    if /i "%BUILD_TYPE%"=="Debug" (
        set "BUILD_DIR=build"
    ) else (
        set "BUILD_DIR=build-%BUILD_TYPE%"
    )
)

if not exist "%BUILD_DIR%\build.ninja" (
    cmake -G Ninja -B "%BUILD_DIR%" -DCMAKE_BUILD_TYPE=%BUILD_TYPE% %BUILD_CMAKE_ARGS%
)
if %errorlevel% neq 0 exit /b %errorlevel%

if defined BUILD_VERIFY_SCCACHE (
    ninja -C "%BUILD_DIR%" -t commands | findstr /i /c:"sccache.exe" >nul
    if errorlevel 1 (
        echo Generated Ninja compile commands do not invoke sccache.
        exit /b 1
    )
)

cmake --build "%BUILD_DIR%" %*
if %errorlevel% neq 0 exit /b %errorlevel%
