# Sonic Unleashed (Wii, PAL `RSVP8P`) – Recompilation Progress

## État actuel (en pause propre)
- **Binaire cible** : `main.dol` (1 676 760 instructions, ~30 931 fonctions estimées) + `moduleA.rso` (chargé et relocalisé en `MEM2` à `0x90000000`, 118 314 relocs internes, 30 108 relocs externes).
- **Lifter (`tools/ppc_lifter.py`)** :
  - **8 865 fonctions** lifted dans `src/generated/` (**89 shards**, 0 `TODO unimplemented PPC`).
  - Support complet FP (simple/double), *paired-singles* + `GQR0..7` (quantification), `mftb`, atomiques (`lwarx`/`stwcx.`), tables de saut `bctr` (`switch (ctx.ctr)`), écriture incrémentale des shards.
- **Runtime (`src/`)** :
  - `WiiMemory` (`MEM1`/`MEM2`/`MMIO`), `dol_loader`, `rso_loader`, `dvd_hle` (5 480 entrées `fst.bin`), `video_sdl` (`dlopen` `libSDL2-2.0.so.0`), `sdk_hle` (`_savegpr`/`_restgpr`/`_savefpr`/`_restfpr`, `OSInit`, `IntTable`, `__OSCurrentThread`, `VIInit`, `VIWaitForRetrace`, `GXInit`, `GXGetYScaleFactor`, `WPADInit`, `WPADGetStatus`, `SWA_TRACE`, `SWA_MAX_CALLS`).
  - `make test` (`--test`) validé.

## Journal des phases
- [x] **Phase 1 – Boot stable** : `_savegpr`/`_restgpr`, `IntTable`, `ArenaLo=0x80890000` (sans collision avec la pile de boot `0x80884368`), `SWA_TRACE=1`, `make test`.
- [~] **Phase 2 – Lifter complet** : 0 TODO sur 8 865 fonctions (89 shards), `GQR0..7` et tables de saut `bctr` ajoutés ; reste à lifter le reste de `main.dol` + `moduleA.rso`.
- [~] **Phase 3 – HLE du SDK Wii** : `OSInit`, `VIInit`, `VIWaitForRetrace`, `GXInit`, `WPADInit`/`WPADGetStatus`, `DvdFst` prêts ; reste à relier `DVD*` dans `sdk_hle.cpp`, `OSCreateThread`/mutex et poursuivre l'exécution après `sub_803BA84C`.
- [ ] **Phase 4 – Graphismes (GX)**
- [ ] **Phase 5 – Audio & Entrées**
- [ ] **Phase 6 – Jouabilité & Qualité**
