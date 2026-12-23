@echo off
rem Eyes of Heaven at 60 FPS with diagnostics for Claude (SPARTAN_EOH_FRAME_INTERVAL=1: one vblank per
rem game frame instead of two; this overrides the in-game menu's 60 FPS setting, which play-eoh.bat
rem follows). Also lets Claude take pictures while you play (frame dump trigger).
set SPARTAN_EOH_FRAME_INTERVAL=1
set SPARTAN_FRAME_STATS=1
set SPARTAN_HANG_REPORT=60
set SPARTAN_FRAME_DUMP_TRIGGER=C:/eoh-pc/work/drive/trigger
set SPARTAN_DUMP_DIR=C:/eoh-pc/work/drive/dump
rem Diagnostics for Claude, written four times a second to port\out\eoh\last-run.txt: the battle time scale
rem (2237ab8) and how many UI animation steps used each clock (fixed, fixed inside a half-rate task,
rem time-scaled, time-scaled inside), then the last raw step (see eoh_frame_interval in src\probe.c),
rem then the battle clock and its extra part, and the battle value at +0x238 (see eoh_half_clock).
rem Then the sound manager (2237038): its three voice slots (playback ids +dc, +e0, +e4).
set SPARTAN_WATCH=2237ab8,1e1bfc0,1e1bfc4,1e1bfc8,1e1bfcc,1e1bfe0,2094a60^>28^>23c,2094a60^>28^>240,2094a60^>28^>238,2237038^>dc,2237038^>e0,2237038^>e4
set SPARTAN_WATCH_MS=250
rem Diagnostics for Claude: log every character voice/sound cue start and stop, cut-in voices and
rem subtitle line requests ("Voice:" lines, see eoh_voice_log_install in src\probe.c).
set SPARTAN_EOH_VOICE_LOG=1
"C:\Program Files\Git\bin\bash.exe" "%~dp0run-eoh.sh" %*
if errorlevel 1 pause
