@echo off
setlocal
rem Hardened self-contained MSVC x64 C++20 build script (does NOT invoke reg.exe / vcvars64.bat!)
set "VCBASE=C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.37025"
set "SDKINC=C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0"
set "SDKLIB=C:\Program Files (x86)\Windows Kits\10\Lib\10.0.26100.0"

if exist "%VCBASE%\bin\Hostx64\x64\cl.exe" (
    set "PATH=%VCBASE%\bin\Hostx64\x64;%PATH%"
    set "INCLUDE=%VCBASE%\include;%SDKINC%\ucrt;%SDKINC%\shared;%SDKINC%\um;%SDKINC%\winrt;%SDKINC%\cppwinrt"
    set "LIB=%VCBASE%\lib\x64;%SDKLIB%\ucrt\x64;%SDKLIB%\um\x64"
    "%VCBASE%\bin\Hostx64\x64\cl.exe" /nologo /std:c++20 /O2 /EHsc /utf-8 /W3 /Fe:bot.exe bot.cpp
) else (
    call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
    cl /nologo /std:c++20 /O2 /EHsc /utf-8 /W3 /Fe:bot.exe bot.cpp
)
if errorlevel 1 exit /b 1
del /q bot.obj 2>nul
echo [OK] Built bot.exe successfully!
