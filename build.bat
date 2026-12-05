@echo off
rem Build webdl.exe with MinGW-w64 g++
g++ -std=c++17 -O2 -Wall -Wextra src\*.cpp -o webdl.exe -municode -static -lws2_32
if %errorlevel%==0 echo Build OK: webdl.exe
