# ps3recomp

PlayStation 3 (Cell PPU/SPU, RSX) static recompilation toolkit

Front end (SELF-derived ELF/PRX loader, PPC64 + VMX recompiler, SPU), run-time (lv2 kernel, cell* library HLE, RSX to host GPU).

Bring your own game: nothing derived from a game is stored in this repository, and no decryption code or key is either. The player supplies an already decrypted game (see `docs/INPUT.md`).

Status: scaffolding. See `CONTEXT.md` for the vocabulary and rules.
