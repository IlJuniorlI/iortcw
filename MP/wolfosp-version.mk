# wolfOSP's version and release date. They are set here and nowhere else:
# change both on every version bump.
#
# The build compiles them into the engine: the "version" cvar (in
# serverinfo), the console and "wolfOSP -v" show
#   wolfOSP <WOLFOSP_VERSION> <platform> <WOLFOSP_DATE>
# and every binary of a release says the same date, whatever day it was
# compiled. A build from a git checkout adds the commit to the version
# (1.0_GIT_<commit>-<commit date>) unless it is made with GIT_REV= (the
# release script does that). The release script names and dates the
# release zips and their files from these two lines too.
#
# The OSP release a package carries keeps its own version and date (OSP's
# gamedate, set by OSP's build): an OSP update needs no change here.
WOLFOSP_VERSION = 1.0
WOLFOSP_DATE = 2026-12-07
