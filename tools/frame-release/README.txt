Takedawn VR for the Steam Frame
===============================

Burnout 3: Takedown in VR on the Steam Frame, as a native Linux ARM64 program. It's
Takedawn (a static recompilation of the game) with an OpenXR output that draws every race
picture for each eye. Source: https://github.com/astromaddie/takedawn (branch steam-frame-vr)
and https://github.com/astromaddie/xboxrecomp (branch steam-frame-vr).

You need your own copy of the North America (NTSC-U) retail Burnout 3: Takedown disc for
the original Xbox, unpacked to a folder with default.xbe directly inside. Nothing from the
game is in this download.

Install, on the Frame (a terminal in Desktop Mode, or SSH):

    ./install-takedawn.sh --disc "/path/to/Burnout 3 Takedown"

or from a computer that can SSH to the Frame:

    ./install-takedawn.sh --frame steamos@<frame-name>.local --disc "/path on the Frame"

The disc folder is read on the Frame. Without --disc, put the folder at
~/.local/share/TakedawnVR/Burnout 3 Takedown and run the installer again.

It adds "Takedawn VR" to your Steam library as a normal entry, set to 120 Hz and 2160 per
eye. Steam restarts once. Start it from the library. Saves and settings stay in
~/.local/share/takedawn, so running the installer again to update keeps them.

./install-takedawn.sh --uninstall removes the entry and the install folder. Your disc files,
saves and settings stay.

The log of the last run is run-stdout.txt in the install folder. Settings for the headset
are in docs/steam-frame.md in the source.
