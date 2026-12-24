# Windows

The Windows program is cross-built on Linux with Zig (clang + mingw-w64, SDL2 built from source and linked statically: no SDL2.dll, no Visual Studio).

```
scripts/fetch-zig.sh --host x86_64-linux --out /var/tmp/zig        # pinned in packaging/zig.pin
scripts/build-windows.sh --gen <ps3-gen output> --work /var/tmp/ps3rt-win --out pack   # pack/ps3-game.exe
scripts/deploy-windows.sh --pack pack --game <PS3_GAME> --host win --dest ps3win       # once: sends the exe and the game
scripts/deploy-windows.sh --no-send --script scripts/routes/<route>.txt --fresh-user -- --headless --pad-clock flips --time-scale 4 --user-dir '{USER}' --exit-after 300
scripts/fetch-windows-logs.sh --host win --dest ps3win --out <dir>
```

The CI job "Windows (MSVC)" still builds the same sources with MSVC. A run needs no logged-in desktop: the game runs headless inside the SSH session (OpenGL 4.3 from a hidden window works on the NVIDIA driver); a process started from SSH ends with the session, so `deploy-windows.sh` waits for the run.

Verified (GTX 980, i7-6700K, Windows 11): the program starts, creates the GL 4.3 context, runs the Chronicles launcher and the Symphonia title, `--watch` (vectored handler), `--audio-wav` (non-silent samples), screenshots.
Windows-only fix: `timeBeginPeriod(1)` (the 60 Hz vblank and the 5.3 ms audio blocks are paced with sleeps).

Not verified on Windows: the New Game -> save -> reload -> Load Game route (see the route files in `scripts/routes/`, written for Linux timings; a slower machine reaches screens later in flips).
