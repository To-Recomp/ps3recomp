# Input

The player supplies a decrypted `PS3_GAME` folder (plain ELF/PRX instead of SELF/SPRX, data files untouched), produced with a third-party tool from a disc the player owns. `ps3recomp` never opens SELF/SPRX/EBOOT.BIN or encrypted images, contains no decryption code and no key.

## Layout `ps3-gen` and `ps3-run` read

```
PS3_GAME/PARAM.SFO              the disc's (the title id, and so the region, is read from it)
PS3_GAME/ICON0.PNG ...          the rest of the disc's game folder (a game may read it)
PS3_GAME/USRDIR/EBOOT.elf       the plain executable
PS3_GAME/USRDIR/MODULE/*.prx    the plain modules, one folder level (a game without PRX has none)
PS3_GAME/USRDIR/<data folders>  as on the disc
```

`scripts/prepare-input.sh --disc <game folder of the disc contents> --plain <folder with the plain EBOOT.elf and *.prx> --out <dir>` assembles it from two folders the player already has (the data folders are linked, `--copy` copies them). The disc contents of the three regions below are plain files in the UDF image (any UDF reader lists them); only the executables are SELF/SPRX and need the third-party tool.

Then, the same for every region:

```
ps3-gen <dir>/PS3_GAME <gen dir>                                  # about 10 s, writes C++ (-O1 when compiled)
cmake -S tools/game-project -B <build> -DPS3GEN_DIR=<gen dir>     # builds ps3-game(.exe) with the translated game
scripts/build-windows.sh --gen <gen dir> ...                      # the Windows program (docs/WINDOWS.md)
ps3-game <dir>/PS3_GAME --headless --user-dir <saves dir>         # or with a window
```

A translated program is specific to one disc: a region (or a patch level) has its own `EBOOT.elf`/`*.prx`, so it needs its own `ps3-gen` run and build. The module layout (`config/modules.toml`) is shared: the six modules of the Chronicles that are byte for byte the same on the USA and Europe discs translate to the same C++.

## Regions

| Region | Disc | Title id | What to feed `--disc` | Plain files | Notes |
|---|---|---|---|---|---|
| USA | Tales of Symphonia Chronicles | BLUS31172 | `PS3_GAME` | `EBOOT.elf`, 10 PRX | launcher (Symphonia / Dawn of the New World), English |
| Europe | Tales of Symphonia Chronicles | BLES01864 | `PS3_GAME` | `EBOOT.elf`, 10 PRX (the disc keeps them in `MODULE/EU/{GAME,LIBRARY,SYSTEM}`; `prepare-input.sh` finds them there) | same game as USA, English text with the default language (`--lang 1`), the other languages with `--lang <CELL_SYSUTIL_LANG_*>` |
| Europe, bundle | Chronicles + Tales of Graces f | BLES01864 (`PS3_GM01`) | `PS3_GM01` (Symphonia); `PS3_GAME` of that disc is Graces f | as Europe | the bundle disc has two game folders: Symphonia is `PS3_GM01` |
| Japan | Tales of Symphonia Unisonant Pack | BLJS10231 | `PS3_GAME` (the pack's `PKGDIR` holds Dawn of the New World, out of scope) | `EBOOT.elf` only (one executable, 8 MB), no PRX | a different program from the Chronicles: no launcher, the game installs its data to the user folder on the first start, Japanese by default, confirms with circle |
| Europe | Tales of Xillia | BLES01815 | `PS3_GAME` (the data files `TLFILE.TLDAT`, `FILEHEADER.TOFHDB`, `MOVIE/` stay on the disc folder) | `EBOOT.elf` only (one executable, 14 MB), no PRX | two TOCs (`ps3-info` reports `distinct TOC values 2`); the game copies its data to `/dev_hdd0/game/BLES01815_INSTALL` on the first start (2.3 GB in the user folder) and answers DLC probes with the file system error of a missing file; it opens on its Options screen, then START starts the new game |

The route scripts that check each region are in `scripts/routes/` (`docs/WINDOWS.md` lists what was run).
