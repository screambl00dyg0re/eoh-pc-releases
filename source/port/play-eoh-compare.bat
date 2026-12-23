@echo off
rem Same as play-eoh.bat with GPU readbacks off (SPARTAN_READBACKS=0, as in plain shadPS4), for comparing
rem voice lines: the port's default (relaxed readbacks) was chosen for God of War III.
set SPARTAN_READBACKS=0
set SPARTAN_HANG_REPORT=60
"C:\Program Files\Git\bin\bash.exe" "%~dp0run-eoh.sh" %*
if errorlevel 1 pause
