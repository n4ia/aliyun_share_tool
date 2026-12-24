@echo off
setlocal EnableExtensions
set "ROOT=%~dp0"

if defined CXX (
    set "COMPILER=%CXX%"
) else (
    set "COMPILER=g++"
)

if not exist "%COMPILER%" (
    where "%COMPILER%" >nul 2>nul
    if errorlevel 1 (
        echo error: C++ compiler not found: "%COMPILER%"
        echo Install MinGW-w64 and add its bin directory to PATH, or set CXX to the compiler path.
        exit /b 1
    )
)

if not exist "%ROOT%bin" mkdir "%ROOT%bin"

set "CXXFLAGS=-std=c++17 -O2 -s -DNDEBUG -Wall -Wextra -Wpedantic"
set "LDFLAGS=-static -municode"

echo Building bin\jpgpack.exe ...
"%COMPILER%" %CXXFLAGS% -I"%ROOT%src" "%ROOT%src\common.cpp" "%ROOT%src\fileio.cpp" "%ROOT%src\batch.cpp" "%ROOT%src\jpgpack.cpp" -o "%ROOT%bin\jpgpack.exe" %LDFLAGS%
if errorlevel 1 exit /b 1

echo Building bin\jpgrestore.exe ...
"%COMPILER%" %CXXFLAGS% -I"%ROOT%src" "%ROOT%src\common.cpp" "%ROOT%src\fileio.cpp" "%ROOT%src\batch.cpp" "%ROOT%src\jpgrestore.cpp" -o "%ROOT%bin\jpgrestore.exe" %LDFLAGS%
if errorlevel 1 exit /b 1

echo Done.
exit /b 0
