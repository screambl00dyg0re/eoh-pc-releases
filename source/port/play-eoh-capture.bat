@echo off
rem Same as play-eoh.bat, plus the switches Claude uses to take pictures while you play
rem (SPARTAN_FRAME_DUMP_TRIGGER) and to turn optimizations off and on live (SPARTAN_TOGGLE_FILE).
set SPARTAN_HANG_REPORT=60
set SPARTAN_FRAME_DUMP_TRIGGER=C:/eoh-pc/work/drive/trigger
set SPARTAN_DUMP_DIR=C:/eoh-pc/work/drive/dump
set SPARTAN_TOGGLE_FILE=C:/eoh-pc/work/drive/toggles.txt
"C:\Program Files\Git\bin\bash.exe" "%~dp0run-eoh.sh" %*
if errorlevel 1 pause
