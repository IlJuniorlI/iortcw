#!/bin/sh
# Starts an iortcwOSP dedicated server, with osp/iortcwosp-server.cfg, from the
# folder this script is in (README-iortcwOSP.txt, "Running a server").
# Arguments go to the server before the config runs, for example:
#   ./iortcwosp-server.sh +set net_port 27961 +set com_hunkMegs 256
cd "$(dirname "$0")" || exit 1
exec ./iortcwOSPded.x86 +set dedicated 2 +set net_port 27960 "$@" +exec iortcwosp-server.cfg
