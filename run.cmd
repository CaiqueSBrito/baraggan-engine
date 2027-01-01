@echo off
rem Equivalente ao run, com MSYS2 UCRT64 e Slang.
setlocal DisableDelayedExpansion
set "ERRORLEVEL="
if not defined BARAGGAN_MSYS set "BARAGGAN_MSYS=C:\msys64"
set "UCRT=%BARAGGAN_MSYS%\ucrt64"
if not exist "%UCRT%\bin\python.exe" (
    echo MSYS2 UCRT64 nao encontrado em "%UCRT%". Aponte BARAGGAN_MSYS para a pasta do MSYS2. 1>&2
    exit /b 1
)
set "PATH=%UCRT%\bin;%PATH%"
if exist "%~dp0..\baraggan-sdk\slang\bin\slangc.exe" set "PATH=%~dp0..\baraggan-sdk\slang\bin;%PATH%"
rem O CMake nao acha o VMA sozinho e pode escolher outro Python.
if not defined CMAKE_INCLUDE_PATH set "CMAKE_INCLUDE_PATH=%UCRT%\include\vma"
if not defined Python3_ROOT_DIR set "Python3_ROOT_DIR=%UCRT%"
"%UCRT%\bin\python.exe" -X utf8 "%~dp0scene\launch.py" %*
exit /b %errorlevel%
