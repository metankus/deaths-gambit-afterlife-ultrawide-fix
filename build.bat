@echo off
setlocal
set VCVARS="C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars32.bat"
call %VCVARS% >nul || exit /b 1
cd /d "%~dp0"
if not exist build mkdir build
cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /GS- /D_CRT_SECURE_NO_WARNINGS /DWIN32_LEAN_AND_MEAN /DNOMINMAX ^
   /Fobuild\ /Fdbuild\ ^
   src\main.cpp src\hooks.cpp src\log.cpp src\proxy.cpp src\ultrawide.cpp src\timing.cpp src\audit.cpp ^
   /LD /Febuild\version.dll ^
   /link /DEF:src\version.def /SAFESEH:NO user32.lib kernel32.lib
exit /b %ERRORLEVEL%
