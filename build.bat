@echo off
setlocal
rem Yeria build script. Usage: build.bat [Release|Debug] [deploy]
set CFG=%1
if "%CFG%"=="" set CFG=Release
set "VSDIR="
for %%v in (18 2022 2019) do for %%e in (Enterprise Professional Community BuildTools) do if not defined VSDIR if exist "%ProgramFiles%\Microsoft Visual Studio\%%v\%%e\VC\Auxiliary\Build\vcvars64.bat" set "VSDIR=%ProgramFiles%\Microsoft Visual Studio\%%v\%%e"
if "%VSDIR%"=="" (echo Visual Studio with C++ tools not found & exit /b 1)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set "PATH=%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%"
if "%QTDIR%"=="" set "QTDIR=%~dp0third_party\Qt\6.12.1\msvc2022_64"
cmake -S "%~dp0." -B "%~dp0build\%CFG%" -G Ninja -DCMAKE_BUILD_TYPE=%CFG% -DCMAKE_PREFIX_PATH="%QTDIR%" || exit /b 1
cmake --build "%~dp0build\%CFG%" || exit /b 1
rem 32-bit Word add-in (for 32-bit Office): a single file, built with the x86 compiler when present
if exist "%VSDIR%\VC\Auxiliary\Build\vcvars32.bat" call :addin32
if "%2"=="deploy" cmake --install "%~dp0build\%CFG%" --prefix "%~dp0dist\Yeria" || exit /b 1
endlocal
exit /b 0

:addin32
setlocal
set "OUT=%~dp0build\%CFG%"
call "%VSDIR%\VC\Auxiliary\Build\vcvars32.bat" >nul || exit /b 0
cl /nologo /O2 /MT /LD /EHsc /utf-8 /std:c++20 /DUNICODE /D_UNICODE /Fo"%OUT%\addin32.obj" "%~dp0addins\word\YeriaWordAddin.cpp" /link /DEF:"%~dp0addins\word\YeriaWordAddin.def" ole32.lib oleaut32.lib shell32.lib user32.lib advapi32.lib /OUT:"%OUT%\YeriaWordAddin32.dll" >"%OUT%\addin32.log" 2>&1 || (echo 32-bit Word add-in: build failed, see addin32.log)
endlocal
exit /b 0
