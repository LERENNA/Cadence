@echo off
rem Full benchmark (needs admin for PresentMon). Pass -NoPresentMon for application-side only.
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0bench\bench.ps1" %*
