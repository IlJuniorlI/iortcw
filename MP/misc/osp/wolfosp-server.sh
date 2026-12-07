#!/bin/sh
# Starts a wolfOSP dedicated server, with osp/wolfosp-server.cfg, from the
# folder this script is in (README-wolfOSP.txt, "Running a server").
# Arguments go to the server before the config runs, for example:
#   ./wolfosp-server.sh +set net_port 27961 +set com_hunkMegs 256
cd "$(dirname "$0")" || exit 1
exec ./wolfOSPded.x86 +set dedicated 2 +set net_port 27960 "$@" +exec wolfosp-server.cfg
