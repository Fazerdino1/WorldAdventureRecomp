# État du projet — Sonic Unleashed Wii (PAL `RSVP8P`) Recompiled

Dernière mise à jour : 2026-12-04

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
- Loup-garou : **animations réparées** (confirmé par l'utilisateur après le correctif dénormaux de `stfs`). Double saut horrible : le 2e appui A devenait une secousse = coup de poing. Le HUD chargé indique le personnage (`cockpit_evil.onz` → Werehog, `cockpit_sonic/ssonic.onz` → Sonic, détecté dans la lecture disque d'ios_hle, log `[Input] Werehog controls`) ; en Werehog, A reste un simple A. À confirmer en jeu.
- Werehog façon HD (demande utilisateur, « pas de course comme dans la version HD ») : RT maintenu = course (sur Wii : stick tapoté deux fois → RT joue neutre/poussée/neutre 50 ms puis stick à fond), LB = garde (Z), RB = attraper (B). À confirmer en jeu.
- Fermeture de fenêtre : `std::_Exit` (std::exit abortait sur les threads invités).
- Dépôt public : https://github.com/Fazerdino1/WorldAdventureRecomp (sans données du jeu ni code généré).

## 2. Point d'arrêt actuel

- Boot → titre → premier niveau jouable. Le chargement après le niveau 1 fonctionne (voir 1 nonies).

## 3. Suite

1. Vérifier 60 FPS constants en jeu (profil `SWA_PROFILE=1`) ; rendu (lignes/points 0xA8/0xB0, fog, textures indirectes).
2. Icônes Mii/sauvegarde invisibles ; horloge (RTC) non émulée (date 01/01/2000).
3. Pointeur Wiimote au stick droit pour les joueurs manette.
