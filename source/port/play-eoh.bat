@echo off
rem Double-click to start Eyes of Heaven on the native loader (see run-eoh.sh).
rem 30 or 60 FPS: the in-game menu (F1), Performance tab, "60 FPS (beta)"; applies on the next start.
rem SPARTAN_HANG_REPORT=60: if a game thread is stuck for a minute, the log names it (out\eoh\last-run.txt).
set SPARTAN_HANG_REPORT=60
"C:\Program Files\Git\bin\bash.exe" "%~dp0run-eoh.sh" %*
if errorlevel 1 pause
