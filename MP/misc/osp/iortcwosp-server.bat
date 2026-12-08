@echo off
rem Starts an iortcwOSP dedicated server, with osp\iortcwosp-server.cfg, from the
rem folder this file is in (README-iortcwOSP.txt, "Running a server").
rem Arguments go to the server before the config runs, for example:
rem   iortcwosp-server.bat +set net_port 27961 +set com_hunkMegs 256
cd /d "%~dp0"
iortcwOSPded.x86.exe +set dedicated 2 +set net_port 27960 %* +exec iortcwosp-server.cfg
