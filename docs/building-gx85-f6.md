# Building the GX85 Open Gate 4:3 patch (fork notes)

These notes describe the two commits this fork adds on top of upstream v1.0.0 and
how to rebuild them. They are fork-local, not part of the pull request.

## What the commits change

1. `fw.c` — `p_psave_poke()`: reset the firmware power-save timer while a NOVA
   key is consumed, so the NOVA panel no longer blanks on idle.
2. `feat.c` — `og_suspended` / `og_resume_cnt`: take Open Gate down when the mode
   dial leaves the supported state and bring it back when it returns.
3. `opengate.c` / `tramp.S` — Open Gate 4:3 on the GX85 (region GK, firmware 1.3):
   - the aspect-fallback entry (v1.2 `0x002639b6`, v1.3 `0x00263a3a`) becomes a
     trampoline returning `0x123` only in standby, not recording, and
     `[0x02070870+0x12c]==0`; otherwise the original chain runs. An
     unconditional `0x123` freezes live view on the record key.
   - the display-size helper (`0x000f97d4`) becomes a trampoline that writes
     `r1=4128`, `r0=3096` in the same standby state (else `r0=fp`) and
     continues at `0x000f97da`, so preview and the recorded 4:3 readout agree.

## Rebuilding

The tracked source is `developer/src/` (v1.2 address literals). The official
`FW=13 ./build.sh` pipeline relocates it with `tools/port13/mkv13.py` +
`tools/port13/fwreloc.py` and needs the decrypted firmware images that those
tools verify against:

- `decrypted_v13/{program,postboot1,postboot2,postboot5}.plaintext.bin`
  — can be regenerated in-process from the official `GX80_V13.bin` with
  `gx80inst.rebuild.records()` + `rebuild._decrypt_cached()`;
- `decrypted_v12/{program,postboot1,postboot2,postboot5}` and
  `decrypted_v12loader/program.plaintext.bin`
  — these come from the official `GX80_V12.bin`. Panasonic has withdrawn
  version 1.2 from its download page, so this fork could not run the full
  selftest locally.

Toolchain: clang/lld/llvm-objcopy from LLVM (tested with clang 23.1.7). Put the
`bin` directory on `PATH` before running `build.sh`.

A tree-direct rebuild (used for testing this fork) compiles the already-relocated
`developer/out/v13/tree/src` with `NOVA_GEN13=1 FW=13 SDK=sdk13 sh build.sh`.
The resulting `GX80LDR_nova.BIN` payload is 638,476 bytes with SHA-256:

```
71decff01388407c692f80ce721b393b53a52a3657e2607563133180001a270d
```

That is the payload tested on a retail GX85 (region GK 0x107, firmware 1.3,
Windows 11): standby preview true 4:3, recorded video true 4:3, 4K photo follows
the camera's aspect-ratio setting, no freeze on the record key.

## Rollback

The payload only lives in camera RAM. To roll back, replace `NOVA13.BIN` on the
SD card with the previous release build (`NOVA-1.0.0.zip`) or your own backup;
no body flash is touched by this patch.