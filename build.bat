@echo off
setlocal
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if not exist build mkdir build

echo [BUILD] Compiling public elemwar_engine.exe (C++20 /O2)...
cl /nologo /std:c++20 /O2 /EHsc /utf-8 /W3 /Fe:build\elemwar_engine.exe src\main.cpp /Fo:build\
if errorlevel 1 exit /b 1

echo [BUILD] Compiling sample_bot.exe (C++20 /O2)...
cl /nologo /std:c++20 /O2 /EHsc /utf-8 /W3 /Fe:build\sample_bot.exe bots\sample_bot.cpp /Fo:build\
if errorlevel 1 exit /b 1

echo [BUILD] Compiling 3-tier sparring bots (weak / medium / strong)...
cl /nologo /std:c++20 /O2 /EHsc /utf-8 /W3 /Fe:build\sparring_weak.exe sparring\sparring_weak.cpp /Fo:build\
if errorlevel 1 exit /b 1
cl /nologo /std:c++20 /O2 /EHsc /utf-8 /W3 /Fe:build\sparring_medium.exe sparring\sparring_medium.cpp /Fo:build\
if errorlevel 1 exit /b 1
cl /nologo /std:c++20 /O2 /EHsc /utf-8 /W3 /Fe:build\sparring_strong.exe sparring\sparring_strong.cpp /Fo:build\
if errorlevel 1 exit /b 1

echo [BUILD] Compiling organizer-only host\elemwar_host_engine.exe (with 6 hidden maps)...
cl /nologo /std:c++20 /O2 /EHsc /utf-8 /W3 /Fe:host\elemwar_host_engine.exe host\host_main.cpp /Fo:build\
if errorlevel 1 exit /b 1

echo [OK] All binaries built cleanly!
