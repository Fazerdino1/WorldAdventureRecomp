# État du projet — Sonic Unleashed Wii (PAL `RSVP8P`) Recompiled

Dernière mise à jour : 2026-12-05

---

## 1. Ce qui est fait et validé

### Phase 1 – Boot stable (Terminée)
- Dépôt git initialisé (dernier commit : `19db8f2` ; des modifications récentes non commitées sont dans `tools/ppc_lifter.py`, `src/sdk_hle.cpp`, `Makefile` et `src/generated/`).
- Mode test et non-régression `make test` (`./build/swa_recomp --test extracted/DATA`) : **PASS** (DOL, SEL 932 symboles, `moduleA.rso` 118 314 relocs internes + 30 108 externes + 930/930 imports, DVD FST 5 480 entrées, tests `memset`, `memcpy`, `cosf`).
- Mode trace runtime via `SWA_TRACE=1` et limite d'appels `SWA_MAX_CALLS`.
- Fast-path `_savefpr_14..31` / `_restfpr_14..31` / `_savegpr_14..31` / `_restgpr_14..31`.

### Phase 2 – Lifter PowerPC (`tools/ppc_lifter.py`)
- **0 instruction `TODO unimplemented PPC`** : support FP simple/double, paired-single (`psq_l`/`psq_st` avec `GQR0..7`), atomiques, `mftb`, `cntlzw`, `sraw`/`srawi`, jump tables locales `bctr`.
- **100 % des fonctions de `main.dol` connues** dans `analysis/functions.csv` + `ProjectSWA_R.sel` + BFS + vtables ont été lifted : **33 665 fonctions** réparties en **85 shards** (`src/generated/recomp_00..84.cpp`, `shard_size = 400`), compilées et linkées dans `build/swa_recomp`.
- Optimisation du `Makefile` et des shards : retrait de `#include "recomp_funcs.hpp"` dans `recomp_NN.cpp` pour que l'ajout de nouvelles fonctions ne recompile que les nouveaux shards et `recomp_funcs.cpp`.
- Ajout récent (non encore exécuté/compilé) dans `tools/ppc_lifter.py` : étape 4 (BFS à point fixe sur tous les appels/tail-calls directs des 33 665 fonctions) afin de capturer les petites fonctions absentes de `functions.csv` (ex. `0x80024C54`, `0x80025164`, `0x80025118`).

### Phase 3 – SDK Wii HLE (`src/sdk_hle.cpp`)
- **OS / Mémoire / Temps** : `OSInit`, arènes `MEM1`/`MEM2`, table d'interruptions, `OSReport` formaté, `OSSleepThread`, `__construct_array`, `mftbl`/`mftbu`.
- **Math** (`libm`) : `cosf`, `sinf`, `tanf`, `acosf`, `atan2f`, `fabsf`, `sqrtf`, `hypotf`, `powf`, `rand`.
- **VI / GX / DVD / WPAD / AI / DSP** :
  - `VIInit`, `VIGetTvFormat` (PAL=1), `VIConfigure`, `VISetNextFrameBuffer`, `VISetBlack`, `VIFlush`, `VIWaitForRetrace`.
  - `GXInit` (`0x8040E208`, `__GXData`), `GXGetYScaleFactor` (retrait de l'override erroné sur `0x80432EBC` qui est en fait un allocateur `MEMCreateExpHeapEx`).
  - `DVDGetDriveStatus`.
  - `WPADInit` (initialisation de `__wpadCB[0..3]` à `0x8080F050`), `WPADGetStatus`, `WPADProbe`, `WPADGetInfoAsync`.
  - `__AI_SRC_INIT` (`0x80402B18`), `DSPCheckMailToDSP`, `DSPCheckMailFromDSP`, `DSPReadMailFromDSP`, `DSPSendMailToDSP`, `DSPAddTask` (`0x8040D404`, appelle `init_cb`).

---

## 1 bis. Session du 2026-12-04

- **Lifter** : étape 3b = scan des pointeurs de fonctions (paires `lis`+`addi`/`ori` sur tout TEXT, mots alignés des sections DATA, adresses de `analysis/runtime_missing.txt`), filtré par « l'instruction précédente termine une fonction » et « tout le code est liftable ». **43 802 fonctions / 110 shards**. Nouvelles instructions : `stbux`, `lwbrx`, `sthbrx`, `dcbt`/`dcbtst`, `rlwnm`, `ps_neg`/`ps_abs`/`ps_nabs`, `ps_cmpu0/1`/`ps_cmpo0/1`, `dcbz_l`. Les ~38 TODO restants sont des faux positifs (données dans TEXT).
- **Runtime** : tout appel vers une adresse non liftée est ajouté à `analysis/runtime_missing.txt` (repris au lift suivant ; `SWA_MISSING_LOG` pour changer le chemin).
- **Bug corrigé `dol_loader.cpp`** : la BSS du DOL (`0x80760280..0x80874364`) recouvre `.sdata`/`.sdata2` (DATA6/7) ; elle était mise à zéro *après* le chargement des sections, ce qui effaçait toutes les variables SDA et constantes `r2`. Désormais mise à zéro avant.
- **HLE / low-memory** :
  - Buffer IPC `0x933E0000..0x93400000` (`0x80003130/34`, `__OSIPCBufferLo/Hi` = `r13-9480`/`r13-4800`), MEM2 ArenaHi = `0x933E0000`.
  - `fst.bin` chargé à `0x816C0000` (`0x80000038/3C`, ArenaHi MEM1 abaissé), lu par `__DVDFSInit` (`0x803F36C0`) : `DVDConvertPathToEntrynum` (`0x803F36F0`) / `DVDOpen` (`0x803F39F8`) fonctionnent sur la vraie FST.
  - `WPADControl*` (`0x8046F9DC`) : succès immédiat + callback.
  - `GXDrawDone` (`0x80410AB4`) : retour immédiat (pas de GPU).
  - `VIGetRetraceCount` (`0x803FE678`) + `VIWaitForRetrace` : compteur VBlank à 60 Hz sur l'horloge hôte (`__VIRetraceCount` = `0x8086FA0C`).
  - MMIO : hook post-écriture dans `WiiMemory::write32` ; les transferts EXI (`0xCD00680C + n*0x14`) se terminent instantanément (TSTART remis à 0).
- **Debug** : `SWA_TRACE_LO`/`SWA_TRACE_HI` (plage de trace des appels), appelant affiché pour `OSReport`, journal `[OSCreateThread]` en mode trace. Pour localiser une boucle : `eu-stack -p <pid>` (les frames natives portent les noms `sub_XXXXXXXX`).

---

## 1 ter. Session du 2026-12-04 (suite) — le jeu tourne et affiche ses premiers écrans

- **Threads OS** (`src/os_sched.cpp`) : un thread hôte par `OSThread`, un seul actif à la fois ; bascule dans `SelectThread` (`0x803ED588`, HLE) — toutes les files/priorités du SDK restent liftées. Interruptions livrées aux appels quand `MSR[EE]`=1 ou pendant l'idle : VI (24) à 60 Hz via la table `__OSInterruptHandlerTable`, et file générique (`sched_post_interrupt`) pour IOS / GX.
- **IOS** (`src/ios_hle.cpp`) : HLE de `__ios_Ipc2` (`0x80435794`). `/dev/di` (lectures disque reconstruites depuis `extracted/DATA` + FST, `OpenPartition` avec `tmd.bin`), `/dev/es`, `/dev/fs` + fichiers NAND dans `nand/` (sauvegardes du jeu créées), `/dev/stm/*`. `SWA_TRACE_IOS=1`.
- **Vrai `OSInit`** exécuté (plus d'HLE) ; seul `__OSInitAudioSystem` (`0x803E6004`) est neutralisé. Vrai `GXInit`, vrai `VIInit`. Miroirs non-cachés `0xC0000000`/`0xD0000000`.
- **moduleA.rso recompilé** (`tools/rso_lifter.py`, `src/generated_rso/`, `src/rso_runtime.cpp`) : lift « à base 0 » avec relocations réécrites à l'exécution (`g_rso_base`, `g_rso_delta[section]`), appels vers le DOL résolus via la SEL ; 17 751 fonctions, 0 TODO. Le jeu charge le module lui-même ; son `prolog` révèle l'adresse (`0x80B48D40`) et enregistre les fonctions.
- **Bugs lifter corrigés** : (1) fonctions dont le code commence sous l'entrée (1 524 fonctions démarraient au mauvais endroit, ex. `OSInitContext`) ; (2) opérations FP simple précision calculées en `float` avant l'opération (cassait la conversion int→float CodeWarrior : écran 0×0) — désormais calcul en double puis arrondi, et écriture ps0+ps1 (sémantique Broadway) ; (3) `lfs` écrit aussi ps1.
- **Rendu GX** (`src/gx.cpp`, `src/gx_gl.cpp`) : capture du write-gather pipe (fenêtre `0xCC008000..+31`), CP/XF/BP, display lists, décodage des sommets (VCD/VAT, direct/indexé), matrices/projection/viewport, éclairage simple, texgen, uber-shader TEV GLSL (16 étages, konst, swap, comparaisons, alpha test), textures (I4/I8/IA4/IA8/565/5A3/RGBA8/C4/C8/C14/CMPR + TLUT), EFB en FBO (`SWA_EFB_SCALE`, défaut 2), copies EFB→texture et EFB→XFB (présentation), interruptions PE token/finish (GXDrawDone natif). Contexte GL relâché à chaque changement de thread.
- **Entrées** : `KPADRead` (`0x8048084C`) HLE depuis le clavier (Wiimote+Nunchuk). Touches : flèches/WASD = stick, X/Espace = A, C/Maj = B, Entrée = +, Retour = −, 1/2, Z/V = Z/C nunchuk, H = Home, IJKL = croix, M = secouer. (`0x80480F88` est en fait `KPADInit`, pas `WPADInit`.)
- **Debug** : `SWA_DUMP_FRAMES=n,...` (frame_n.ppm), `SWA_TRACE_GX=1`, `SWA_TRACE_DRAW_FRAME=n`, `SWA_TRACE_FUNCS=0x...` (args + chaîne en r3), `SWA_INPUT_SCRIPT=a-b:hex,...`, `SWA_GX_FLAT=1`, `SWA_GX_SELFTEST=1`, `SWA_NO_VIDEO=1`.

---

## 1 quater. Audio, performance, manette

- **AX** (`src/ax_hle.cpp`) : HLE du DSP — enveloppe `__AXOutNewFrame` (`0x8040456C`), traite les 96 PB (`0x807B86C0`, 0x140 o) : PCM16/PCM8/ADPCM, boucles, fin de voix, rééchantillonnage, volume ; mixage vers SDL audio 32 kHz ; fin de frame via le callback de reprise (`0x80404888`). Interruption AI DMA (5) toutes les 3 ms. `SWA_NO_AUDIO=1`.
- **TLUT** : adresse source sur 24 bits (palettes en MEM2) — corrigeait l'écran titre noir.
- **Performance** : code généré en `-O2` (build complet ≈ 4,5 min en `-j8`), dispatch direct par tableau pour MEM1 (au lieu d'une table de hachage). Résultat : 60 FPS sur les menus, 50–55 pendant les vidéos. FPS affichés dans le titre de la fenêtre (`SWA_SHOW_FPS=1` en console).
- **Manettes** : API GameController de SDL (branchement à chaud). A = A (saut), B/X/RT = B, Y = 1, Start = +, Select = −, Guide = Home, LB/LT = Z, RB = C, croix = croix, stick gauche = Nunchuk, stick droit (ou R3) = secouer.

---

## 1 quinquies. Corrections suivantes

- Display lists : le write-gather pipe écrit en mémoire au pointeur PI (`0xCC003014`) et ne va au GPU que si le FIFO CPU est celui du GP (corrige le plantage SELECT FILE / Mii).
- `psq_st` quantifiés saturés ; `psq_lx/stx/lux/stux` passent par les GQR (corrige les points parasites des vidéos).
- KPAD : fronts (trig/release) calculés une fois par frame VI ; pointeur invalide (`dpd_valid_fg`=0) sauf souris dans la fenêtre → menus à la croix.
- Lifter : tables de saut (adresse `lis/addi` la plus récente, borne `cmplwi`, 1024 entrées) ; plafond d'exploration 4096 → 65536 instructions (la fonction `0x80108D6C`, >4096 instr., était tronquée : plantage au chargement du premier niveau).
- Debug : `SWA_CHECK_ABI=1` (fonctions qui modifient r1/r14–r31), `SWA_INPUT_FILE`, `dump_request`, `SWA_HIDDEN_WINDOW=1`.

## 1 sexies. Mapping des sections du .sel (corrigé)

- Le `.sel` n'a pas de table de sections : `tools/extract_symbols.py` mappait les index ELF comme « TEXT puis DATA puis BSS », faux pour les données. Mapping vérifié par contenu : 1 `.init`, 2 `.text`, 6 `.data` (DATA5), 7 `.bss`, 8 `.sdata` (DATA6), 9 `.sdata2` (DATA7), 11 `.sbss` (après `.sdata`). Les imports de données du module recompilé pointaient au mauvais endroit (ex. `Singleton<CGameDocument>::instance` : `0x807605A8` → `0x8086ED68`), d'où le plantage au chargement du niveau.
- Debug ajouté : `SWA_WATCH=0xADDR` (signale la fonction après laquelle un mot mémoire change).

## 1 septies. Avance rapide

- Horloge émulée (`sched_clock()` dans `os_sched.cpp`) : VI, AI et time base suivent l'horloge hôte × vitesse. Maintenir **Tab** (clavier) ou **Back/View** (manette) = ×4 (son coupé). Back n'est donc plus mappé sur −  (Retour arrière reste −).

## 1 octies. Niveau vide (stage011) — diagnostic

- Le niveau charge (HUD, ciel, eau, musique) mais terrain et Sonic invisibles, mort en boucle.
- Outils de trace : fichier `trace_request` (dans le dossier courant) → l'image suivante écrit une ligne par draw (`[d..]`), les matrices (`[mtx ..]`) et chaque commande CP/XF/CALL_DL (`[cmd ..]`) ; `dump_request` → `live.ppm`. `SWA_TRACE_FIFO=1` journalise les changements de FIFO (une seule FIFO utilisée par le jeu : piste écartée). Lancer avec `stdbuf -oL ... | tee crash_log.txt` sinon le journal est tronqué.
- Constat : ~400 draws du terrain lisent des positions saturées (0x7FFF/0x8000) dans un tableau en MEM1 rempli par le CPU.
- Champ d'échelle des GQR (psq_l/psq_st) : **signé sur 6 bits**, il était lu non signé. Corrigé dans `memory.hpp` (`gqr_scale`), vrai bug mais **pas la cause** du niveau vide.
- Les ~400 draws « saturés » (posarr 0x808D4BE0, matrice 27 identité, projection ortho, viewport 256) sont une passe de rendu vers texture d'un modèle nw4r g3d (appel via 0x80093ED4 → 0x8049D8F8/0x8049DA2C) ; leurs sommets viennent tels quels du disque (écrits avant DCInvalidateRange 0x803E6364). Ce n'est pas le terrain.
- Conclusion actuelle : **le terrain principal n'est jamais soumis au GPU** (image = passe RTT + 3 quads plein écran + ~690 quads d'eau + HUD). Hypothèses : culling/caméra/position du joueur faussés par un calcul flottant, ou données de terrain (areaA/B.onz) mal décompressées → pas de géométrie ni de collision (Sonic tombe, « Mission Failed »).
- Outils ajoutés : `SWA_PIPE_WATCH=valeur` (chaîne d'appels du code qui écrit ce mot dans la FIFO GX), `SWA_WATCH=adresse` (fonction après laquelle un mot change), `g_current_ctx` (contexte invité courant).

- **Cause trouvée (2026-12-04 soir)** : le terrain et Sonic sont des modèles Ninja (.gno) dessinés par `nnDrawObjectExt` (0x8049D8F8). La matrice de vue de `nnMakeTargetUpVectorCameraViewMatrix` (0x804A2DE0) avait des lignes de norme 2/4/2 → `PSVECNormalize` (0x803F3568) renvoyait −2× le résultat. Le lifter avait **inversé fnmsub (xo 30) et fnmadd (xo 31)** pour les trois familles (fnmsubs/fnmadds op 59, fnmsub/fnmadd op 63, ps_nmsub/ps_nmadd op 4). Corrigé dans `tools/ppc_lifter.py`, code régénéré (DOL + RSO), test unitaire `PSVECNormalize(3,0,4)` ajouté dans `main.cpp`. **À vérifier en jeu** (affichage du terrain, collisions).
- `SWA_TRACE_LIVE=1` + `SWA_TRACE_FUNCS=...` : trace arguments/retours (et floats pointés) des fonctions choisies, uniquement pendant l'image `trace_request`.

## 1 nonies. Blocage au chargement après le niveau 1 (2026-12-04/05)

- Le premier niveau est jouable (validé par l'utilisateur), ~30 FPS.
- Paired-singles : `ps_add/sub/mul/madd/...` calculés en double puis arrondis une fois (fusionné comme Broadway).
- Symptôme : après la sauvegarde de fin de niveau, au chargement de la zone suivante, la vitesse du joueur (CPlayer+272 local / +368, matrices +400/+448) devient NaN → `CCharacterProxy::IntegrateMove` → broadphase Havok 0x805CCF7C boucle à l'infini (gel, pas un crash).
- Détecteur NaN intégré au lifter : `SWA_FCHK(pc, rd)` après chaque op FP → `swa_nan_hit` (sdk_hle.cpp). Les sites chroniques (vus dans > 8 images : fog 0/0 0x80414524, nnTranslateMatrix 0x804ABC00, getAreaPosiMatrix 0x8003BC2C, quaternion non initialisé du chargeur d'objets 0x80214698 — tous bénins / comportement d'origine) sont ignorés ; `[NaN-detail]` donne chaîne d'appels invitée, r3..r12, f0..f13 et floats pointés (3 par site). `SWA_TRACE_LIVE=3` : trace les fonctions de `SWA_TRACE_FUNCS` dont les floats pointés contiennent NaN/inf.
- Audit lifter/HLE (sous-agents) : aucun opcode réellement utilisé manquant ; dcbz, ps1, psq, carry OK. Corrigés : copies flottantes **bit-exactes** (lfs/stfs/psq/ps_merge ne transforment plus les SNaN en QNaN — helpers `f32_to_f64`/`f64_to_f32` dans memory.hpp), `fctiwz` saturant, `divw` INT_MIN/-1 et /0 sans SIGFPE, `-fwrapv`.
- **Cause trouvée et corrigée (2026-12-05)** : OSInit active `PPCSetFpNonIEEEMode` (`mtfsb1 29`, FPSCR.NI) : sur Wii les dénormaux valent 0. Non émulé → vitesse de Sonic à l'arrêt ~1e-20, `|v|²` dénormal non nul, la normalisation sûre 0x804AD758 ne voit pas 0 → frsqrte énorme → inf → NaN → boucle Havok. Correctif : MXCSR FTZ|DAZ (`swa_enable_non_ieee_mode()` dans ppc_context.hpp, appelé dans `main()` et `guest_thread_main`), élargissement exact des dénormaux dans `f32_to_f64`. Test de non-régression `SafeNormalize(3e-20,...) = 0` dans main.cpp. **Validé en jeu** : la zone suivante charge.
- Détecteur `SWA_FCHK` : signale aussi les inf.
- Garde-fous (désactivables par `SWA_NO_NAN_GUARD=1`, messages `[GUARD]`) : castRay Havok 0x805CCF7C ignore un rayon non fini (sa boucle DDA ne sort jamais sur NaN, même sur Wii), vitesse joueur 0x800B00A0 et `CCharacterProxy::SetVelocity` 0x8015569C remplacent un vecteur non fini par zéro, coefficients AirDrag 0x800AFAC8/0x800AFA60 (division sans test de zéro) → 0 si non fini. Non déclenchés lors du test validé. Piste : boucle sœur `castAabb` 0x805CDD74.
- Analyse multi-agents (5 Claude + 5 Gemini 4 Neon via `agy -p` dans une copie isolée) : timing/dt écarté (pas d'horloge dans la logique, dt fixe). Constat annexe : le jeu croit être en PAL 50 Hz (`hle_vi_get_tv_format` = VI_PAL, `CONF_GetEuRGB60` = 0) → logique à 25 Hz (dt 0,04) alors que les retraces sont cadencés à 60 Hz → piste pour les 60 FPS.
- Proposé non appliqué : `SWA_BACKEDGE()` (scheduler sur branches arrière, pour boucles d'attente sans appel).

## 1 decies. Performance et manette (2026-12-05)

- Profileur intégré `SWA_PROFILE=1` (SIGPROF 1 kHz → `swa_profile.txt`, lu par `tools/prof_report.py`).
- Gains : parseur GX sans snprintf par commande ; regroupement des draws GL à état identique (`flush_batch` avant TLUT, copie EFB, release) ; plus de `glGetError` par draw ; chemin rapide dans `swa_call` (table plate directe si aucune variable de debug) ; accès mémoire `read/write8..64` inline (MEM1/MEM2 en une comparaison + bswap, reste en `*_slow`) ; table de puissances pour les échelles GQR ; logs NaN désactivés par défaut (`SWA_NAN_LOG=1`) ; `-fwrapv` aussi sur le code généré. Mesuré par l'utilisateur : 10 → 30 FPS en jeu (avant les accès mémoire inline).
- Rythme : le jeu attend `retraces ≥ 60/cible` (0x80026938) ; en jeu il demande 30 FPS via `sub_80013A8C(this, 30)` (= rafraîchissement/2) et le PAL est à 50 Hz. Forcé à 60 : `CONF_GetEuRGB60` (0x8043C99C) → 1 et 30 → 60 dans 0x80013A8C (`SWA_FPS30=1` pour l'original).
- Manette : homing attack Wii = secouer la Wiimote en l'air (boost au sol) → X et R3 = secousse ; stick droit libre (sa détection de secousse déclenchait des actions involontaires).
- Mesure utilisateur ensuite : 30–48 FPS en jeu. Profil : ~70 % dans GX logiciel (draw/decode_vertex/attr_fmt/light_channel/pipe_write, 3 copies de chaque Vertex de 160 o) + pilote NVIDIA (MakeCurrent à chaque changement de thread invité) ; code du jeu ~15 %.
- **Thread GX dédié** (comme le GPU réel) : `pipe_write` empile dans `g_stage`, remis au thread GX au hook de synchro (`kick`, file max 4 Mo = FIFO pleine qui bloque le CPU) ; le contexte GL appartient au thread GX (`gxgl::acquire_context`) ; `g_pending` (interruptions) protégé par mutex et la boucle idle se réveille dès qu'une interruption est postée (PE finish/token du thread GX). `SWA_GX_SYNC=1` = ancien mode. `pipe_write` lit PI/CP directement dans le bloc MMIO ; buffers de draw réutilisés.
- Secousse : `KPADRead` renvoie maintenant tous les échantillons à 200 Hz écoulés depuis l'appel précédent (le jeu demande 16 et analyse le flux, 0x801AE4A8 → 0x801B0B94), onde de ~6 Hz à ±3,5 g. Avant : boost seulement en l'air.
- Manette façon Sonic Unleashed HD (demande utilisateur, boost sur LT) : A saut, 2e appui A < 1,1 s = secousse 120 ms (homing), LT/X secousse (boost / poing), B → Z (glissade, drift, écrasement), LB/RB → B + stick Nunchuk ±1 pendant 150 ms (pas de côté), Y → secousse Nunchuk (acc 0x68–0x78), RT → B, R3 → C, L3 → 1 (`gxgl::wpad_buttons`). Mesure après thread GX : ~60 FPS en jeu, creux 45–55 ; 140 FPS sur un écran de chargement ; nom de voix corrompu `V_:?.ADX` à corriger.
- Loup-garou en boule (membres repliés, Sonic/Chip OK, indépendant du thread GX et des 60 FPS) : la matrice par défaut des sommets venait des registres CP 0x30/0x40 ; elle vient maintenant des registres XF 0x1018/0x1019 (ce qu'utilise l'unité de transformation et Dolphin ; les display lists peuvent ne charger que la copie XF). À confirmer en jeu. Aussi : `mtcrf` respecte son masque CRM (lifter).
- Loup-garou (suite) : sonde `SWA_ANIM_PROBE=1` (nnScaleMatrix/nnMakeScaleMatrix/nnMakeQuaternionMatrix) → quaternions unitaires, échelles plausibles (−1 = membres miroir, jusqu'à ~20 = bras étirés) : les animations sont bien calculées. Le rendu n'avait **aucun culling** : GENMODE bits 14-15 (0 aucun, 1 arrière, 2 avant, 3 tout) maintenant appliqué (`DrawState::cull`), faces avant = CW (`SWA_CULL_FLIP=1` inverse). Résultat en jeu : tout le décor cassé dans les deux sens → culling **désactivé par défaut** (`SWA_CULL=1` pour l'activer). Piste (agent) : CW est correct ; la casse viendrait de l'absence de clipping near (depth clamp) qui retourne les triangles traversant le plan proche → faire le culling côté CPU (déterminant homogène).
- Loup-garou (suite 2, 5 agents) : écartés = entrée manette, skinning GX, sémantique ps/psq, maths HLE, relocation RSO. **Bug trouvé** : `stfs` aplatissait les dénormaux simples (`float(d)` sous FTZ) → les petits entiers copiés via lfs/stfs (index, compteurs d'animation) devenaient 0. `f64_to_f32` (memory.hpp) convertit maintenant exactement la plage dénormale (+ test de non-régression). Aussi : sommets dont l'index de position vaut tout-à-1 ignorés (comme Dolphin) ; `SWA_GX_EAGER=1` remet chaque écriture FIFO au thread GX immédiatement. À confirmer en jeu. Gravité au repos de la Wiimote : (0,−1,0), un agent suggère (0,0,+1).
- Loup-garou : **animations réparées** (confirmé par l'utilisateur après le correctif dénormaux de `stfs`). Double saut horrible : le 2e appui A devenait une secousse = coup de poing. Le personnage est déduit du dossier de niveau lu sur le disque (ios_hle) : `load_main_game/stage0xx` jour = Sonic, `stage1xx` nuit = Werehog, log `[Input] Werehog controls` (les HUD `cockpit_evil/sonic` sont chargés tous les deux, inutilisables) ; en Werehog, A reste un simple A. À confirmer en jeu.
- Werehog façon HD (demande utilisateur, « pas de course comme dans la version HD ») : RT maintenu = course (sur Wii : stick tapoté deux fois → RT joue neutre/poussée/neutre 50 ms puis stick à fond), LB = garde (Z), RB = attraper (B). À confirmer en jeu.
- Escalade (Werehog : secouer Wiimote et Nunchuk à tour de rôle) et course simulées jugées injouables par l'utilisateur → **la manette est présentée comme Classic Controller**, que le jeu gère nativement (0x801AE9B4 accepte dev_type 2 avec data_format 6/7 si le masque d'appareils autorisés a le bit 2 ; 0x80189xxx lit `ex_status.cl` : hold à 0x60, stick gauche à 0x6C ; 0x80188A08 = croix → curseur). KPAD : dev_type 2, format 7, `cl` (hold/trig/release 0x60–0x68, sticks 0x6C–0x78, gâchettes 0x7C/0x80) ; WPADProbe type 2 ; devType du bloc WPAD (cb+2241) = 2. Confirmé en jeu par l'utilisateur (« tout marche ») ; boutons par lettre à sa demande (A/B/X/Y → a/b/x/y, LB/RB → L/R, LT/RT → ZL/ZR). Course du Werehog introuvable en Classic → RT maintenu (niveaux de nuit) rejoue le double appui du stick gauche (`werehog_dash`, partagé avec le mode Nunchuk), sinon RT = ZR. Course annulée sans arrêt (retour utilisateur) ; tourner lentement ou rejouer l'appui n'a rien réglé. Analyse statique (agent) : table de paramètres `sub_803150F8` (noms en 0x806B8ABC+off), DoubleClickAngle 40°, DoubleClickLen 0.6, DoubleClickFrame 6, DashToBrakeAngle 30 (±15°), DashToBrakeJudgeTime 0.1, RotSpeed_Dash 6 ; pas de durée de course (« DashTime » = fin de « WalkToDashTime »). Détection du double appui `sub_801BC78C` (stick > 0.6, 1–6 images neutres, ±40°, ~25 images max) ; fin `sub_801BDAC8` : stick ≤ 0.6 plus de 5 images (0x801BE0C4) ou retournement 165–195° (0x801BE224). Tourner progressivement ne freine jamais. → RT : direction du stick transmise telle quelle à longueur 1. Sonde `SWA_DASH_PROBE=1` (enrobe 0x80199390, bloc joueur+2800 : +4 état, +8 sous-état 10 = frein, +0x4F mode) pour voir pourquoi la course s'arrête. Résultat de la sonde : état 2 (course) → sous-état 10 (frein) dès l'image suivante, stick à fond : avec le stick au centre, RT poussait « vers l'avant caméra », souvent à l'opposé du Werehog (frein demi-tour 180±15°). → RT attend que le stick soit incliné, pousse 250 ms (le Werehog se tourne), neutre 50 ms, puis maintient. À confirmer. Sonde « 12 dernières images » (enrobe 0x801BDAC8) : en course (mode 1) le stick restait vu incliné (compteur neutre 0) mais un virage de ~14° en 2 images a laissé le cap du Werehog 18° derrière le stick → frein (DashToBrakeAngle 15°). → en course, la direction envoyée tourne au plus à `SWA_DASH_TURN` rad/s (4,5 par défaut, sous la vitesse de rotation du Werehog). À confirmer. `SWA_NUNCHUK=1` = ancien mode Wiimote+Nunchuk (X+Y = escalade alternée, RT = course Werehog). À confirmer en jeu : il faudra peut-être choisir la Classic Controller dans les options du jeu.
- Fermeture de fenêtre : `std::_Exit` (std::exit abortait sur les threads invités).
- Dépôt public : https://github.com/Fazerdino1/WorldAdventureRecomp (sans données du jeu ni code généré).

## 1 undecies. Refonte graphique — étape 1 (2026-12-05)

- **Nouveaux modules** : `src/gfx_config.*` (structure `GfxConfig` protégée par mutex, une table `OptionDesc` sert au chargement, à la sauvegarde et au menu ; fichier `swa_graphics.cfg` dans le dossier courant, ignoré par git ; `SWA_<CLÉ>` — par ex. `SWA_EFB_SCALE`, `SWA_FOG`, `SWA_CULL` — force une option, affichée « (env) » et verrouillée dans le menu), `src/gx_post.*` (post-traitement), `src/ui_graphics_menu.*` (menu), `src/gl_api.hpp` (table des fonctions GL partagée, `glapi::build_program`).
- **Menu « Graphics Settings »** : F1 ou L3+R3, style du menu Options (fond #03101E, rubans cyan, pilules, dégradé #8BE9FF→#2B9FC4, `< valeur >`, barre d'aide). Onglets GX Fidelity / HD / Post-Processing (LB/RB, Q/E), A/Entrée change, ←/→ règle, Y/R ×2 = valeurs par défaut, X/P = **aperçu** (seule la ligne sélectionnée reste, le jeu est visible), B/Échap ferme. Police : FreeType (`fc-match sans-serif:bold`, `SWA_UI_FONT` pour forcer). Rendu sur le thread GX juste avant le swap ; touches lues dans `pump_events` (SDL_KEYDOWN).
- **Entrées bloquées** pendant le menu : `gxgl::input_captured()` testé dans `hle_kpad_read` (boutons, stick, secousses, Classic, pointeur à zéro), et jusqu'au relâchement des boutons après fermeture. Fonctions `wpad_*` non modifiées.
- **Options actives à chaud** : fog GX (BP 0xEE–0xF2, formule Dolphin, dans le shader TEV après le test alpha) ; lignes/points 0xA8/0xB0/0xB8 (quads écran, largeur SU_LPSIZE 0x22) ; mipmaps du jeu (TX_SETMODE1, niveaux lus en mémoire, LOD bias/min/max) ou + générés ; culling GENMODE côté CPU (expérimental, « On » / « On (flipped) », triangles traversant w=0 conservés) ; plan proche Depth Clamp / Clip ; résolution interne 1×–6× (EFB recréé et recopié à l'image suivante) ; anisotrope 2×–16× ; FXAA ; bloom (+ force, seuil) ; flou radial ; ACES, exposition, gamma, saturation. Sans post-traitement actif : simple blit comme avant (coût nul).
- **Correction** : filtre de minification GX mal décodé (bit 7 = linéaire, bits 5-6 = mode mip ; `minf == 1` donnait LINEAR au lieu de NEAREST).
- Vérifié : `make`, `make test`, compilation de tous les shaders par le pilote (programme jetable, fenêtre cachée), rendu du menu hors écran. **À confirmer en jeu** : effet de chaque option, 60 FPS.
- Étapes suivantes prévues : MSAA (résolution avant les copies EFB), textures indirectes, packs de textures HD (`textures/<hash>.png`, libpng dispo), SSAO, entrée sous « Rumble Settings ».

## 1 duodecies. Refonte graphique — étape 2 (2026-12-05)

- **MSAA** 2×/4×/8× (onglet HD) : l'EFB rend dans des renderbuffers multiéchantillonnés (`g_efb_fbo`), résolus vers les textures `g_efb_color/g_efb_depth` (`g_resolve_fbo`) par `efb_read_fbo()` avant chaque lecture (copies EFB→texture, XFB, capture, SSAO). `create_efb(scale, samples)` remplace `set_efb_scale` (contenu conservé en simple échantillon, EFB vidé en MSAA).
- **Textures indirectes** (onglet GX, activées par défaut) : BP 0x06–0x0E (matrices 2×3, éléments signés 11 bits /1024, exposant 6 bits − 17), 0x10–0x1F (IND_CMD par étage : format, biais, matrice statique ou dynamique S/T, wrap, add-prev), 0x25–0x26 (échelles), 0x27 (IREF), GENMODE bits 16-18. Calcul façon Dolphin dans le shader TEV, offsets en texels de la taille GX (`u_texsize`, donc juste aussi pour les copies EFB agrandies). Non géré : alpha bump, `lb_utclod`.
- **Packs de textures HD** : `textures/<hash>.png` (16 chiffres hexa ; hash du niveau de base + taille/format + palette, stable d'une session à l'autre) remplace la texture du jeu, avec mipmaps générés ; « Dump Textures » écrit les originaux dans `textures/dump/<hash>.png` (encodage PNG sur un thread à part). libpng (API simplifiée) liée via pkg-config. `textures/` est ignoré par git.
- **SSAO** (onglet Post) : demi-résolution, 12 échantillons en spirale, profondeur GX linéarisée avec la projection perspective la plus utilisée de l'image (`gxgl::note_projection`, cumul des triangles par projection, draws avec écriture z), flou gaussien puis multiplication avant le bloom. Limite connue : le HUD (dessiné dans l'EFB après la 3D) est assombri là où la scène dessous est occluse.
- Vérifié : `make`, `make test`, tous les shaders compilés par le pilote, menu rendu hors écran. **À confirmer en jeu.**
- Reste : entrée sous « Rumble Settings » dans le menu du jeu (demande de rétro-ingénierie du menu Options).

## 1 terdecies. Entrée « Graphics Settings » sous le menu Options du jeu (2026-12-05)

- Menu Options du jeu = scène `ui_option_wii` (code `0x803559AC`–`0x80359554`), 7 lignes `index_01..07` dont les textes sont des textures : impossible d'y ajouter une vraie ligne sans nouvelles ressources. Objet menu : curseur manette `this+452`, curseur pointeur `this+448`, mode `this+464`. `0x8035778C` = navigation haut/bas (appelée à chaque image tant que la liste est active) ; en PAL seules les lignes 0, 2, 5, 6 sont accessibles ; la validation `0x803581C4` (switch sur +452) envoie la ligne 6 (et 3) vers `0x80358D58`, qui appelle les fonctions `vibration_%02d` → ligne 6 = Rumble, la dernière.
- `src/ui_option_entry.cpp` enveloppe `0x8035778C` (enregistré à la fin de `swa_register_sdk_hle`) et transmet le curseur à `ui::note_option_list`. Le menu dessine alors une ligne « Graphics Settings » sous Rumble, au pas de la grille du jeu, avec les couleurs mesurées sur ses lignes : panneau collé au bord gauche (droite à 0,574 H, sélectionné 0,637 H avec texte décalé), moitié haute/basse « glossy », bordure #009EA0, libellé #94C6DE→#5792AB contour #002131 précédé d'un trait (police `SWA_UI_ENTRY_FONT`, défaut Red Hat Display Black, largeur ajustée sur « Language Settings »). `SWA_OPTION_ENTRY="haut,droite"` (fractions de la hauteur H de l'image, défaut `0.6024,0.574`). Pendant le focus, le curseur du jeu est mis à -1 (sa propre valeur « aucune ligne ») et ses animations `0x803588C0` + retour curseur `0x80355948` sont rejoués : Rumble redevient normal, puis est restauré. Bas sur la ligne 6 → focus sur cette ligne (l'appui est retenu dans `captures_input()`, le jeu ne le voit pas) ; A / Espace / X / Entrée ouvre le menu ; Haut / B / Échap rend la main au jeu (relâchement attendu). 
- Position et ligne Rumble à confirmer en jeu (ajuster `SWA_OPTION_ENTRY` puis la valeur par défaut).
- **Refonte au style du jeu + traductions (2026-12-05, même session)** :
  - Ligne qui disparaissait (captures avec le pointeur Wii) : `0x8035778C` ne tourne qu'en mode liste manette. `ui_option_entry.cpp` enveloppe maintenant aussi `0x80358144` (mise à jour par image de l'écran Options, tous états : liste, sous-fenêtre, info, pointeur) → `ui::note_option_screen(curseur, état this+464, animation)` ; la ligne reste affichée tant que l'écran vit, masquée seulement pendant l'animation d'ouverture/fermeture (`0x803571E0`). Le focus n'est pris qu'en état 0.
  - Langue : octet `0x8086F408` (0 JP, 1/2 EN, 3 FR, 4 DE, 5 ES, 6 IT), lu à chaque KPADRead (enveloppe de l'HLE `0x8048084C`). `src/ui_text.{hpp,cpp}` : table de traduction 6 langues (libellés, aides, valeurs, onglets, textes du menu), `tr()`, `SWA_UI_LANG` pour forcer.
  - `src/ui_game_assets.{hpp,cpp}` : lecture des `.onz` du jeu (LZ11 → archive « one.8 », entrées 64 octets → GVR CI4/CI8, palettes IA8/RGB565/RGB5A3). `main.cpp` appelle `ui::set_game_data_dir`. Utilisé pour `ui_option_key.gvr` / `ui_option_key02.gvr` (mots Choisir/Accepter/Retour dans les 6 langues + icônes croix, A, B). Les textes techno du jeu sont pré-rendus (txt0100…), pas de police réutilisable ; `font/option.onz` n'a que les glyphes des titres existants.
  - Polices Unicode : atlas FreeType construit pour tous les points de code des traductions, repli CJK (Noto Sans CJK JP). Titres : Noto Sans SemiBold ; boutons : Red Hat Display Black en dégradé chromé + contour (mesuré sur le jeu).
  - Mode A (depuis la ligne injectée) : sous-fenêtre à droite comme celle du jeu (cadre #00A5BB, fond #00090F→#002737, bloc gris + titre blanc + double soulignement cyan, boutons bord #00B5B5, sélection barre teal + crochets #07EDD3), aperçu quand la ligne est survolée, contrôles après A ; B revient à la ligne. Rangée -1 = onglets (Gauche/Droite ou LB/RB), dernière ligne « Réglages par défaut » (A deux fois). Mode B (F1 / L3+R3) : même fenêtre centrée, jeu assombri, barre d'aide du jeu en bas.
  - Validé : compilation, `make test`, rendus hors écran composés sur les captures (EN/FR/JA/DE). À valider en jeu : position, langues, pointeur.

## 2. Point d'arrêt actuel

- Boot → titre → premier niveau jouable. Le chargement après le niveau 1 fonctionne (voir 1 nonies).

## 3. Suite

1. Vérifier 60 FPS constants en jeu (profil `SWA_PROFILE=1`) ; valider en jeu les options du menu Graphics Settings (étape 1, voir 1 undecies), puis étape 2 (1 duodecies : MSAA, textures indirectes, packs HD, SSAO) ; entrée sous « Rumble Settings » (1 terdecies) à valider.
2. Icônes Mii/sauvegarde invisibles ; horloge (RTC) non émulée (date 01/01/2000).
3. Pointeur Wiimote au stick droit pour les joueurs manette.
