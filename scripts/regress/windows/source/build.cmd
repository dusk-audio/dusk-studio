@echo off
rem usage: build.cmd <commit> [--clean-first]
rem CI's targets, DUSK_WIN_JOBS at once. "-k 0" only keeps ninja going past a
rem failure, so one pass collects every compile error; the verdict is the same.
rem A build that did work records <commit> in stamps\built-commit in this same
rem call, so no interruption can fall between the two. One that did no work
rem is first checked against the commit the tree last built (built-check.ps1).
setlocal
call "%~dp0env.cmd" toolchain || exit /b 1
cd /d "%ROOT%\src" || exit /b 1
set "DUSK_SCCACHE=%LOCALAPPDATA%\DuskStudio\regress\0.16.0\sccache.exe"
set "SCCACHE_DIR=%LOCALAPPDATA%\DuskStudio\regress\objects"
set "SCCACHE_CACHE_SIZE=2G"
powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%~dp0compiler-cache.ps1" || exit /b 1
set /p "SCCACHE_SERVER_PORT="<"%TEMP%\sccache.port" || exit /b 1
set CONFIGURE=0
if not exist build-tests\CMakeCache.txt set CONFIGURE=1
fc /b "%~dp0configure.cmd" "%ROOT%\stamps\configure.cmd" >nul 2>&1 || set CONFIGURE=1
if "%CONFIGURE%"=="1" (
  call "%~dp0configure.cmd" || exit /b 1
)
set "LOG=%ROOT%\tmp\build.log"
set "REBUILD="
if "%~2"=="--clean-first" set "REBUILD=--clean-first"
cmake --build "%ROOT%\src\build-tests" %REBUILD% --target DuskStudio dusk-studio-tests dusk-windows-software-opengl-probe -j%DUSK_WIN_JOBS% -- -k 0 >"%LOG%" 2>&1
set "RC=%ERRORLEVEL%"
type "%LOG%"
"%DUSK_SCCACHE%" --show-stats
"%DUSK_SCCACHE%" --stop-server >nul 2>&1
if not "%RC%"=="0" exit /b %RC%
findstr /x /c:"ninja: no work to do." "%LOG%" >nul
if errorlevel 1 (
  >"%ROOT%\stamps\built-commit" echo %~1
  echo built-commit: built %~1
  exit /b 0
)
powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%~dp0built-check.ps1" -Root "%ROOT%" -Head "%~1" -BuildLog "%LOG%"
exit /b %ERRORLEVEL%
