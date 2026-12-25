@echo off
cd /d "%~dp0"
python -B prepare.py %1 || exit /b 1
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cl /nologo /std:c++20 /O2 /EHsc /utf-8 /Iobj /Fe:obj\bench%1.exe lab.cpp /Fo:obj\ /link /STACK:16777216
