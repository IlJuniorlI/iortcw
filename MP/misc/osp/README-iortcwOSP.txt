iortcwOSP @IORTCWOSP_VERSION@ (@IORTCWOSP_DATE@)
==========================

iortcwOSP is a Return to Castle Wolfenstein engine made to run OSP 0.9.3:
the iortcw engine with sv-fps-125's changes (servers above 20 ticks a
second, cvar rules in place of PunkBuster's, movement the same at any
frame rate), set up for OSP out of the box, with OSP's round stats
uploader for rtcwPro's stats site built into the server.

It plays RtCW multiplayer (protocol 61, as iortcw, and 60 for RtCW 1.41),
lists its servers on the RtCW master server, and needs RtCW 1.41's game
data. Its version is its own: an OSP release needs no new iortcwOSP, and
the OSP version a package carries keeps its own number and date.

Source: https://github.com/IlJuniorlI/iortcw (branch osp)


1. What is in the zip
---------------------

    iortcwOSP.x86 / .x86.exe        the game (client), Linux / Windows
    iortcwOSPded.x86 / .x86.exe     the dedicated server
    renderer_mp_*                   the client's renderers
    SDL2.dll, OpenAL32.dll          (Windows) the libraries the game uses
    main/                           empty: RtCW's pak files go here (2.)
    osp/                            OSP 0.9.3: its modules, pk3 files,
                                    sample configs and docs (osp/README.txt)
    osp/iortcwosp-server.cfg        the server config the start scripts run
    iortcwosp-server.sh / .bat      start a dedicated server
    README-iortcwOSP.txt            this file

There is no RtCW game data in it.


2. Installing
-------------

The zip holds no RtCW data: its main/ folder is empty, for RtCW 1.41's
multiplayer pak files (mp_pak0.pk3 to mp_pak5.pk3, mp_bin.pk3 and the
mp_pakmaps), which come from your own RtCW: an install patched to 1.41, or
the Steam or GOG version. Either unzip it into that RtCW folder, so its
main/ (Main/ on Windows) holds them already and osp/ and the iortcwOSP
files sit beside it, or unzip it into a folder of its own and copy the pk3
files from RtCW's main/ folder into the zip's main/.

iortcwOSP keeps its settings, downloads and logs in a home folder of its
own, so it can sit next to RtCW or iortcw without sharing theirs:

    Linux     ~/.iortcwOSP
    Windows   Documents\iortcwOSP

It starts in OSP (fs_game osp). On a server that runs no mod it plays
RtCW's own game, on one that runs OSP 0.9 or 0.9.1 it plays that OSP, and
on one that runs another mod it plays that mod when its client modules are
signed for iortcwOSP (3.; otherwise it can't join). It comes back to OSP
after it disconnects.

Linux: iortcwOSP is 32-bit (OSP's modules are), so a 64-bit system needs
the 32-bit libraries. On Debian or Ubuntu, for example:

    sudo dpkg --add-architecture i386
    sudo apt update
    sudo apt install libc6:i386                      (the server)
    sudo apt install libsdl2-2.0-0:i386 libopenal1:i386 libgl1:i386 libstdc++6:i386
                                                     (the game, too)
    sudo apt install libcurl4:i386                   (round stats, 5.; on
                                                     Ubuntu 24.04 libcurl4t64:i386)


3. Playing
----------

Start iortcwOSP.x86 (Linux) or iortcwOSP.x86.exe (Windows). The README.md
of the source tells the settings for fast servers: on a server above
sv_fps 20 set com_maxfps 125 and cl_maxpackets 125 (new installs start
with snaps 40, cl_maxpackets 125 and rate 90000).

A new install starts fullscreen at the desktop's resolution (r_mode -2,
r_fullscreen 1); a saved config keeps its own. For another size, set
r_mode (26 is 1920x1080, 18 is 1280x720), or r_mode -1 with r_customwidth
and r_customheight; for a window, also r_fullscreen 0 and a size smaller
than the desktop; then vid_restart. The menu's video settings offer only
RtCW's own modes, 4:3 from 640x480 to 2048x1536 and 856x480, and its
quality presets set 640x480 or 800x600.

OSP's client modules (cgame and ui) come in OSP's client pk3, from this
zip or from a server's downloads. iortcwOSP loads them only when the pk3
holds a valid iortcwOSP signature for them, or when they are exactly those
of a release it knows (RtCW 1.41's mp_bin.pk3, OSP 0.9's osp-bin07.pk3 and
OSP 0.9.1's osp-bin08.pk3, checked by their SHA-512), so a pk3 that was
changed, or a game module from anyone else, is not run. They are checked
each time they are loaded, and taken from their pk3: a cgame or ui file
lying loose in a game folder is not loaded. Joining a server whose cgame
isn't trusted then fails, and the game says why, for example:
    "cgame_mp_x86.dll in osp/osp-bin09.pk3 has an iortcwOSP signature that
    doesn't match it (it was changed after it was signed, or signed with
    another key), so iortcwOSP does not run it: this server can't be
    joined"
    "... is not signed for iortcwOSP (the pak has no iortcwosp.sig), ..."
The server runs an OSP that isn't OSP's release for iortcwOSP: tell its
admin. (When OSP's ui isn't trusted, the menus are RtCW's own, from main,
so the message can be shown.) On a server with sv_pure 0, and in demos,
your own pk3 files count: when the first one holding a cgame isn't
trusted, the game folder's other pk3 files are looked in for one that is.

A cgame or ui built as a QVM (vm/cgame.mp.qvm, vm/ui.mp.qvm) is never run,
loose or in a pk3. A server whose mod has its cgame in a pk3 only as a QVM,
or only for another system (a Windows dll and no Linux one, say), can't be
joined, unless another pk3 of that game folder holds a trusted cgame; the
game says why, for example:
    "vm/cgame.mp.qvm in <folder>/<file>.pk3 is a QVM, which iortcwOSP does
    not run: this server can't be joined"
    "cgame_mp_x86.dll in <folder>/<file>.pk3 is for another system, and the
    pk3 has no cgame.mp.i386.so: this server can't be joined"
Such a ui is passed over for the next trusted one: for a mod with no other
trusted ui, RtCW's own menus.


4. Running a server
-------------------

    ./iortcwosp-server.sh                 (Linux)
    iortcwosp-server.bat                  (Windows)

start the dedicated server on UDP port 27960, listed on the master server
(dedicated 2), with osp/iortcwosp-server.cfg, which runs OSP's sample
stopwatch-pub-server.cfg. Arguments go to the server before the config,
for example ./iortcwosp-server.sh +set net_port 27961.

The configs:

  - osp/iortcwosp-server.cfg: the stats uploader's settings (5.); they
    must be set before the first map loads.
  - OSP's sample configs (osp/stopwatch-pub-server.cfg,
    osp/stopwatch-comp-server.cfg): hostname, passwords, sv_fps 40, the
    cvar rules (sv_cvar), g_log, the map rotation and OSP's own settings.
    Edit the one iortcwosp-server.cfg runs, or copy it and change the exec
    line. OSP's settings are in osp/Docs/osp-wolf-ServerSettings.txt; the
    engine's (sv_fps, sv_snapsMin, sv_cvar and the rest) in the source's
    README.md.

A config you change goes in the server's home folder (~/.iortcwOSP/osp/ or
Documents\iortcwOSP\osp\), or next to the one it replaces.

Keep sv_pure 1 (OSP's configs set it): players then run OSP's client
modules from the server's pk3 files. With sv_allowDownload 1 they get the
pk3 files they lack from the server. The engine sends only the pk3 files
the server runs on, nothing else from its folders (RtCW 1.41 let players
download any file the server could read: CVE-2006-2082, fixed in iortcw).

The server runs at sv_fps 40 by default; OSP's configs set 40 too. Players
on RtCW 1.41 or an older iortcw can join; how far OSP 0.9.3 lets them play
is OSP's choice (osp/INSTALL.txt).

A Linux server runs well in screen or tmux, or as a systemd service (as the
user the game files belong to, never as root):

    [Unit]
    Description=iortcwOSP server
    After=network-online.target
    Wants=network-online.target

    [Service]
    User=wolf
    WorkingDirectory=/home/wolf/rtcw
    ExecStart=/home/wolf/rtcw/iortcwosp-server.sh
    Restart=on-failure

    [Install]
    WantedBy=multi-user.target


5. Round stats for rtcwPro's stats site
----------------------------------------

The server can send each OSP round's stats to rtcwPro's stats site, the way
rtcwPro servers do, with each player under their OSP id (5.5). This is
OSP 0.9.2's ospstats.py, built into the server: it makes the same files,
but for the player ids, and sends them the same way, so OSP's ospstats/
folder is not needed (and not in this zip).

It reads OSP's log lines as the game writes them; it doesn't read the log
file, so a log rotated or replaced while the server runs loses nothing.
The server never waits for the stats site: files are sent in the
background, one a second at most, as rounds end.

5.1 What is sent

For each round played to the end (not warmup, not a round cut short by a
map change or restart): the server's name, address and country, the map,
the round's times, the winner; for each player with a player id (5.5)
their kills, deaths, damage, accuracy, revives, objectives and the rest of
OSP's stats, per weapon too; and the round's events (kills, revives,
dynamite, objectives, players leaving). In stopwatch, the second round's
file holds both rounds, as on rtcwPro servers; a second round is sent
only when the server saw its first round (so don't turn sv_ospStats or
g_log off during a stopwatch match).

OSP doesn't record some things rtcwPro servers send, so they are left out:
where players stood and looked when killed, class changes, flags and
documents, poison kills.

5.2 What you need

  - An API key for rtcwPro's stats site. Ask rtcwPro's maintainers: the
    rounds go into their database, so it's their call. Tell them the exact
    server name you'll use (sv_ospStatsServerName) and ask them to add the
    server: the site keeps servers by name.
  - Linux: the 32-bit libcurl (2.). Without it the server says so, and keeps
    its rounds until it can send them. Windows: nothing (it is built in).
  - g_log set (OSP's sample configs set it), and sv_pure 1, so players run
    OSP 0.9.3's client, which gives them a player id.

5.3 Settings

In osp/iortcwosp-server.cfg (they are there, commented out), before the
first map loads:

    sv_ospStats              1 to save and send rounds (default 0)
    sv_ospStatsServerName    the server's name on the site; keep it the same
                             ("" uses sv_hostname)
    sv_ospStatsServerIp      ip:port players connect to (optional)
    sv_ospStatsCountry       two-letter country code (optional)
    sv_ospStatsGametypes     game types to send (default "5,6,7": 5 objective,
                             6 stopwatch, 7 checkpoint)
    sv_ospStatsMinPlayers    least players with an id for a round to be sent
                             (default 6; the site keeps no round under 5)
    sv_ospStatsMinRoundSecs  shorter rounds are not sent (default 60)
    sv_ospStatsDir           the data folder (default "ospstats", in the home
                             folder: ~/.iortcwOSP/ospstats or
                             Documents\iortcwOSP\ospstats);
                             a full path, or a path in the home folder
    sv_ospStatsKeyFile       the API key's file (default "api_key.txt", in the
                             data folder); a full path, or a path in it
    sv_ospStatsSend          0 to save rounds and send none (they wait in the
                             outbox and go once it is 1)
    sv_ospStatsRetryMinutes  how long to wait after the site didn't take a
                             file (default 10)
    sv_ospStatsKeepSentDays  how long to keep copies of sent rounds (default
                             30; 0 keeps them)
    sv_ospStatsTimeout       seconds a request may take (default 30)
    sv_ospStatsUrl           the site's address, filled in. Set it only to
                             test, in quotes: https://, or http:// to this
                             machine only

The server reads them at every map start, so a change takes effect at the
next map or map_restart. sv_ospStatsDir, sv_ospStatsKeyFile and
sv_ospStatsUrl are fixed when the server loads its first map, so no one
who changes cvars later (by rcon, say) can send the key elsewhere: change
them in the config, and start the server again. Set them with set, not
seta: one set with seta is kept in the server's wolfconfig_server.cfg and
would be used at every start, whoever set it, so the server then saves
no rounds until its seta line is taken out of that file. An invalid
setting is said in the console, and rounds are then not saved until it
is fixed.

5.4 The API key

Put the key, and nothing else, in the key file (default
<data folder>/api_key.txt). It is never a cvar, so rcon and the game can't
read it, and the server never prints it (an answer from the site that
holds it has it replaced by ***). The file is read each time a file is
sent: a new key takes effect without a restart. On Linux keep the file
readable by the server's user only:

    chmod 600 ~/.iortcwOSP/ospstats/api_key.txt

Don't put the data folder or the key file in a game folder (main, osp or
another mod's). Players can't download them from iortcwOSP (4.), but the
console's exec (rcon's too) can read a file there, and a game folder tends
to get copied, shared, or handed out by a web server for fast downloads
(sv_dlURL). So the server sends no round with a key file kept in a game
folder (it says so; move the file and start the server again), warns
about a data folder in one, and refuses a game_restart into a folder
that holds either (as "game_restart ospstats" would with the defaults).

5.5 Player ids

The site keeps each player's stats under a player id: their OSP id. OSP
0.9.3's client makes a random key the first time it loads a map and keeps
it in osp/ospkey.dat; the server logs only a hash of it (the public id, 32
hex digits starting with 05900590), and that is what is sent.

The cl_guid is not used: iortcwOSP and iortcw make it from the CD key, so
players who share a key send the same one, and their rounds would add up
under one id. So OSP rounds don't join the rounds a player has on the site
under their cl_guid (from rtcwPro servers, or sent by OSP 0.9.2's
ospstats.py, which used the cl_guid).

Limits: ids can be faked by someone who edits their files or their client
(they are good for stats, not for bans); a player who deletes
osp/ospkey.dat or moves to another computer gets a new OSP id, and one
whose osp folder can't be written to gets a new one each time the game
starts; two players with the same OSP id at the same time are both left
out that round; players without an OSP id (old OSP clients, bots) are left
out of the file. OSP
adds up a player's numbers over rounds it doesn't reset them in between;
the server takes off what the player had at the end of the round before,
and leaves out a player whose numbers also hold a round it didn't see.

5.6 The data folder

    outbox/        rounds waiting to be sent, and files set aside (below)
    sent/          sent rounds, kept sv_ospStatsKeepSentDays from when sent
    state.json     when to send again, after the site asked to wait or didn't
                   answer
    ospstats.lock  held by the server that sends from the folder
    replay/        ospstats_replay's files (5.7), never sent

When the site doesn't answer, answers with an error that isn't about the
file (a server error, HTTP 5xx; the key refused, HTTP 403; a wrong address;
a redirect) or says it couldn't store the file ("FAILED ..."), nothing is
sent for sv_ospStatsRetryMinutes; when it answers "too many requests" (HTTP
429), nothing for as long as it asks (30 s to an hour). An error about the
file itself (HTTP 400, 413, 422) holds back only that file. Rounds that end
meanwhile wait in outbox/. The waits are kept in state.json, so a restart
keeps them too (none longer than an hour, or sv_ospStatsRetryMinutes if
longer, in case the clock was wrong when they were set).

Files set aside, in outbox/, not sent again:

    NAME.rejected  the site put the file aside as malformed ("UPLOADED
                   intake_dlq/...")
    NAME.bad       the file can't be read
    NAME.unknown   three answers that weren't the site's (a proxy's or a
                   network's login page, a wrong address): the site may have
                   stored it, and sending it on would store it again each time

To send one again, rename it back to NAME (ending in .json).

Several servers may share one data folder (the same sv_ospStatsDir): each
saves its rounds in it, and the one that holds the lock sends them all;
when it quits, another takes over at its next map start. (Two rounds of
the same file name, from matches that started in the same second on the
same map, are both kept: the second as NAME.2.json.) The data folder
of OSP 0.9.2's ospstats.py can be used as it is (the same files and
formats; its links.json, of OSP ids and cl_guids, is not read): stop
ospstats.py first, or it keeps the lock and the server leaves the sending
to it.

A state.json that can't be read is moved aside, as state.json.damaged, and
started anew (the waits), where ospstats.py stops instead: a server
shouldn't stop saving rounds over its bookkeeping. It is written without
waiting for the disk, so a crash may leave it damaged; stats files are
written to the disk before they count as saved.

5.7 Commands

    ospstats_check
        What the server does with its rounds: the data folder and whether
        this server sends from it, the site, whether a key is there (its
        length only), the settings, libcurl, and how many files wait (and
        until when) or were set aside.

    ospstats_replay <log file>
        Reads a finished log (a name as g_log gives it, in the osp folder)
        as the server would have, and saves its rounds in the data folder's
        replay/outbox, never sent: to see what a log would give, or what
        the console says about its rounds. It changes nothing of the
        server's own.

The console says, for each round, whether it was saved (and with how many
players), or why not; and for each file, whether it was sent.

5.8 Troubleshooting

"no API key in ...: rounds are kept in ... and not sent"
    Put the key in that file (5.4). The rounds go once it is there.

"the stats site refused the API key (HTTP 403)"
    The key is wrong or was withdrawn. Fix the file; the waiting rounds go
    when the wait ends (sv_ospStatsRetryMinutes at most).

"libcurl.so.4 cannot be loaded: install libcurl (the 32-bit one, ...)"
    Linux: install the 32-bit libcurl (2.), then start the server again.

"could not reach ... (SSL certificate problem ...)"
    The machine's certificates are missing or out of date (Linux: the
    ca-certificates package), or something between the server and the site
    answers for it. Windows: the server may need to reach the certificate
    authorities' revocation lists (outgoing HTTP, port 80).

"another server (or an ospstats.py) sends from the data folder ..."
    Another server, or ospstats.py, holds the folder's lock (5.6). This
    server saves its rounds there and leaves the sending to it.

"... not sent: N players with a player id (sv_ospStatsMinPlayers ...)"
    Too few players with an id. Lower sv_ospStatsMinPlayers only if the site
    keeps such rounds (rtcwPro's doesn't below 5).

"N player(s) without a player id left out"
    Bots, or players on an OSP client older than 0.9.2, which sends no OSP
    key: with sv_pure 1 players need OSP 0.9.3's client.

"... the second round of a stopwatch match whose first round was not seen"
(or "... wasn't sent")
    The server started, or sv_ospStats was turned on, during the match, or
    the first round wasn't saved (see its line before). The second round's
    file would hold both rounds, so it isn't sent alone.

"N player(s) left out: their OSP stats also hold a round not seen ..."
    See 5.5.

"... put the file aside as malformed ..."
    The site couldn't read the file (5.6). Please report it, with the file,
    where you got iortcwOSP.

"sv_ospStats is 1 but g_log is not set"
    Set g_log (OSP's log file name) in the config.

"a new sv_ospStats... takes effect when the server starts again"
    See 5.3.


6. Building
-----------

See the source's README.md and HOWTO-Build.txt: make builds Linux i386,
./cross-make-mingw.sh win32 (from Linux, with MinGW). OSP's client pk3 is
signed for iortcwOSP with MP/misc/osp/iortcwosp-sign.py and the iortcwOSP
signing key, which only iortcwOSP's maintainers hold. A release is made
with MP/misc/osp/make-release.sh from an OSP release zip;
MP/iortcwosp-version.mk holds the version and date, and lists what to
change for a new version.
