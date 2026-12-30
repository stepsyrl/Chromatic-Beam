@echo off
title Send over Bluetooth
set "GAME=%~1"
if "%GAME%"=="" (echo Drag a .gbc or .gb file onto this file. & pause & exit /b)
echo On the Chromatic: SYSTEM ^> BLUETOOTH, press A so it says ON, and stay on that page.
echo This REPLACES the game on the cartridge, without asking again.
pause
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0send_bluetooth.ps1" send "%GAME%"
pause
