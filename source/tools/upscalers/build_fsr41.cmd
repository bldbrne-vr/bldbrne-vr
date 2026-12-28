@echo off
rem The FSR 4.1 bridge (adapted/fsr41_bridge) against the fetched AMD FSR SDK 2.4.0, then its
rem runtime folder (package_fsr41.py): local\fsr41-bridge-build and local\runtimes\fsr41.
setlocal
set "HERE=%~dp0"
set "SDK=%HERE%local\dependencies\fsr-sdk-2.4.0"
set "BUILD_DIR=%HERE%local\fsr41-bridge-build"
set "PACKAGE_DIR=%HERE%local\runtimes\fsr41"
rem make_release.ps1 supplies a new, release-private directory. Never clean a caller's path.
if /i "%~1"=="--release" (
  if "%~2"=="" exit /b 1
  if exist "%~2" exit /b 1
  set "BUILD_DIR=%~2\build"
  set "PACKAGE_DIR=%~2\package"
) else if not "%~1"=="" (
  exit /b 1
)
if not exist "%SDK%\manifest.json" (
  echo Fetch AMD's SDK first: python tools\upscalers\fetch_temporal_dependencies.py --provider fsr41
  exit /b 1
)
call "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 >nul
if errorlevel 1 exit /b 1
cmake -S "%HERE%adapted\fsr41_bridge" -B "%BUILD_DIR%" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang-cl "-DFSR41_SDK=%SDK%"
if errorlevel 1 exit /b 1
cmake --build "%BUILD_DIR%" --parallel 6
if errorlevel 1 exit /b 1
if "%~1"=="" if exist "%HERE%local\runtimes\fsr41" rmdir /s /q "%HERE%local\runtimes\fsr41"
python -I "%HERE%package_fsr41.py" --sdk "%SDK%" --bridge "%BUILD_DIR%\vr_fsr41_stereo.dll" --destination "%PACKAGE_DIR%"
exit /b %errorlevel%
