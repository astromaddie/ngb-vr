Ninja Gaiden Black VR @VERSION@ for Steam Frame
===============================================

Ninja Gaiden Black on the Steam Frame, flat and in VR. It's my port of
ngbrecomp, the native PC build of the Xbox game made by recompiling the
game's own code.

You need your own disc image of Ninja Gaiden Black: the USA Xbox release
(title 5443000D). No game data is in here.

Install on the Frame from a Desktop Mode terminal or over SSH:

    bash install-ngb-vr.sh --disc /path/to/your.iso

or from a computer that can SSH to the Frame:

    bash install-ngb-vr.sh --frame steamos@frame.local --disc /path/to/your.iso

Steam restarts once while it adds Ninja Gaiden Black and Ninja Gaiden Black VR
to the library. Start Ninja Gaiden Black (the flat one) once first: it
installs the game files from your disc image, and the VR one uses them too.
After that you can delete the disc image. If you leave --disc out, put the
image at ~/Downloads/NinjaGaidenBlack.iso on the Frame before that first start.

Saves, settings and logs live in ~/.local/share/NGBFrame (flat) and
~/.local/share/NGBFrameVR (VR). Running the installer again upgrades both and
keeps them. bash install-ngb-vr.sh --uninstall takes both entries back out
(saves and game files stay).

In VR, hold Left View for a second to recentre. The controls are in the
README on GitHub.

Source: https://github.com/astromaddie/ngb-vr (built from @REVISION@)
GPL-3.0-or-later. The licenses are in NGBFrame/licenses and NGBFrameVR/licenses.
