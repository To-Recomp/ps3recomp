# Windows

The Windows program is cross-built on Linux with Zig (clang + mingw-w64, SDL2 built from source and linked statically: no SDL2.dll, no Visual Studio).

```
scripts/fetch-zig.sh --host x86_64-linux --out /var/tmp/zig        # pinned in packaging/zig.pin
scripts/build-windows.sh --gen <ps3-gen output> --work /var/tmp/ps3rt-win --out pack   # pack/ps3-game.exe
scripts/deploy-windows.sh --pack pack --game <PS3_GAME> --host win --dest ps3win       # once: sends the exe and the game
scripts/deploy-windows.sh --no-send --script scripts/routes/<route>.txt -- --headless --pad-clock flips --time-scale 1 --user-dir '{USER}' --exit-after 2400   # --fresh-user starts from empty saves
scripts/fetch-windows-logs.sh --host win --dest ps3win --out <dir>
```

The CI job "Windows (MSVC)" still builds the same sources with MSVC. A run needs no logged-in desktop: the game runs headless inside the SSH session (OpenGL 4.3 from a hidden window works on the NVIDIA driver); a process started from SSH ends with the session, so `deploy-windows.sh` waits for the run.

Verified (GTX 980, i7-6700K, Windows 11): the program starts, creates the GL 4.3 context, runs the Chronicles launcher and the Symphonia title, `--watch` (vectored handler), `--audio-wav` (non-silent samples), screenshots.
Windows-only fix: `timeBeginPeriod(1)` (the 60 Hz vblank and the 5.3 ms audio blocks are paced with sleeps).

## Window, keyboard, controller

From the desktop (not from SSH): `.\ps3-game.exe game\PS3_GAME --user-dir user`. Closing the window asks the game to quit.

A game controller SDL knows (Xbox, DualShock, DualSense, Switch Pro...) is used as soon as it is plugged in: A/B/X/Y are cross, circle, square,
triangle; its vibration follows the game. Keyboard: arrows (directions), Z cross, X circle, A square, S triangle, Enter START,
Backspace SELECT, Q/W L1/R1, 1/2 L2/R2, I/J/K/L left stick.

Testing the controller path without one: `--virtual-pad` (a window, no `--headless`) plays a `--script` route on an SDL virtual controller
and logs the vibration the game asks for. With `--audio-stats` a window run logs `[audio] window device: ... gaps (... ms of silence)`, every 30 s and at the end.

## Route check on Windows (what was run)

The two routes of `scripts/routes/` that start from a save (`symphonia-chronicles-load-battle-save.txt`, then `symphonia-chronicles-reload-check.txt`) were run on the Windows machine below, headless, `--pad-clock flips --time-scale 1`, on a copy of the save a Linux run made at the Memory Circle in Iselia (`user-linux` copied to `user`):

1. Launcher -> title -> Load Game: the Linux save loads and Lloyd stands on the Memory Circle (Linux -> Windows save compatibility).
2. Out of the village to the field, a patrol until the first field battle starts, the battle, then System > Save from the field menu: `cellSaveData` rewrote `NPEB01389_000` (`ICON0.PNG` 123389 bytes, `PARAM.SFO` 2705, `SAVEDATA.BIN` 10240) in `user\hdd0\home\00000001\savedata`.
3. A new process: title -> Load Game: the game comes back as saved (field, same party HP, gald 576, play time, encounters 3).
4. The save the Windows run wrote also loads on Linux (same route, Linux).

The routes follow the screen (see the header of `runtime/include/ps3rt/route_script.hpp`): a slower machine only waits longer. Two things differ per machine and are in the route as signatures: the village camera after a load (`circle` is the Linux picture, `circlew` the Windows one) and the title animation (seven title signatures). Where the field battle happens depends on the game's own random numbers; read the screenshots in `shots\` of the run, the script does not assert the outcome.

Speed (frames presented per wall-clock second between two `mark` lines of the route, `--time-scale 1`; the guest asks for 60 per second, the PS3 game draws at 30 and the runtime presents 60 flips per game second): see the table in the README.

Machine: Windows 11 Pro build 26300, i7-6700K (8 threads), GTX 980 (driver 32.0.15.8278), 32 GB. Linux comparison: Ryzen 7 9800X3D, RX 7800 XT (Mesa).

Not checked on Windows: Memory Circle save (the route saves from the field menu, which writes the same files), a long play session, the audio device (only `--audio-wav` captures were taken), the SDL window path on a logged-in desktop.

## Regions (route checks)

Run with `scripts/run-routes.sh` (Linux) and `scripts/deploy-windows.sh --dest ps3win-<region>` (Windows, one folder per region: the exe holds the translated game of that disc).

- Europe (BLES01864): the Windows route check above was repeated on the Europe build, starting from a Memory Circle save made on the USA build (`NPEB01389_000` is the save folder of both regions): battle won, System > Save, a new process loaded the save again with the same party HP and gald (563). The Europe/bundle (`PS3_GM01`) executables are byte-identical to the plain Europe disc, so one build serves both.
- Japan (BLJS10231): not run on Windows (the Linux route reaches the classroom and the school corridor only).
- Not run on Windows: USA with the region-default runtime.
