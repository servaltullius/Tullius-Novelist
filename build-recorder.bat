@echo off
rem Build, test and package the recorder and autotest for MO2.
setlocal
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if "%VCPKG_ROOT%"=="" set "VCPKG_ROOT=%USERPROFILE%\vcpkg"
cd /d "%~dp0"
cmake --preset vs2022-release || exit /b 1
cmake --build --preset vs2022-release --target package_recorder package_autotest || exit /b 1
