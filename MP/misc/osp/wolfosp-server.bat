@echo off
rem Starts a wolfOSP dedicated server, with osp\wolfosp-server.cfg, from the
rem folder this file is in (README-wolfOSP.txt, "Running a server").
rem Arguments go to the server before the config runs, for example:
rem   wolfosp-server.bat +set net_port 27961 +set com_hunkMegs 256
cd /d "%~dp0"
wolfOSPded.x86.exe +set dedicated 2 +set net_port 27960 %* +exec wolfosp-server.cfg
