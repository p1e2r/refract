@echo off
rem One-command release build for Windows (run from a VS Developer prompt or with CMake + MSVC installed).
setlocal
cd /d "%~dp0"
cmake -B build -DCMAKE_BUILD_TYPE=Release || exit /b 1
cmake --build build --config Release --parallel || exit /b 1
echo.
echo Built: %CD%\build\Release\refract.exe
endlocal
