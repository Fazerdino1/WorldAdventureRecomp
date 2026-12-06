#include "installer.hpp"

#include "dynlib.hpp"
#include "ui_text.hpp"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SYNTHESIS_H

#include <GL/glcorearb.h>
#include <png.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commdlg.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace swa::installer {

bool is_game_installed(const std::string& target_data_dir) {
    std::error_code ec;
    const fs::path base(target_data_dir);
    return fs::is_regular_file(base / "sys" / "main.dol", ec) &&
           fs::is_regular_file(base / "files" / "moduleA.rso", ec);
}

namespace {

constexpr const char* kExpectedDolSha256 = "27cfc0db4d31972ef921b297d5ff253c4d7255f46f94ced611f1ba22d1a1d845";
constexpr const char* kExpectedRsoSha256 = "e95eba0b435f3934c309cc7e1c5f2308c9f85f2de5b1d5bbc27ef8f344e06da0";

// SDL2 constants (loaded dynamically via DynLib)
constexpr uint32_t kSdlInitVideo = 0x20u;
constexpr int kSdlWindowPosCentered = 0x2FFF0000;
constexpr uint32_t kSdlWindowOpengl = 0x2u;
constexpr uint32_t kSdlWindowShown = 0x4u;
constexpr uint32_t kSdlWindowHidden = 0x8u;
constexpr uint32_t kSdlWindowResizable = 0x20u;
constexpr int kSdlGlMajor = 17, kSdlGlMinor = 18, kSdlGlProfile = 21, kSdlGlDoubleBuf = 5;
constexpr int kSdlGlProfileCore = 1;
constexpr uint32_t kSdlQuit = 0x100u;
constexpr uint32_t kSdlKeyDown = 0x300u;
constexpr uint32_t kSdlMouseMotion = 0x400u;
constexpr uint32_t kSdlMouseDown = 0x401u;
constexpr uint32_t kSdlDropFile = 0x1000u;

constexpr int kScanReturn = 40;
constexpr int kScanEscape = 41;
constexpr int kScanRight = 79;
constexpr int kScanLeft = 80;
constexpr int kScanDown = 81;
constexpr int kScanUp = 82;

// -----------------------------------------------------------------------------
// 6-Language Localization Table (0=EN, 1=JA, 2=DE, 3=IT, 4=FR, 5=ES)
// -----------------------------------------------------------------------------
enum LangId { kLangEn = 0, kLangJa, kLangDe, kLangIt, kLangFr, kLangEs, kLangTotal };

int to_game_lang_byte(int lang) {
    switch (lang) {
        case kLangJa: return 0;
        case kLangEn: return 1;
        case kLangFr: return 3;
        case kLangDe: return 4;
        case kLangEs: return 5;
        case kLangIt: return 6;
        default: return 1;
    }
}

struct L10n {
    const char* header_installer;
    const char* header_installing;
    const char* beta_badge;
    const char* attention_tab;
    const char* beta_l1;
    const char* beta_l2;
    const char* beta_l3;
    const char* btn_continue;
    const char* btn_quit;
    const char* lang_prompt;
    const char* btn_next;
    const char* btn_back;
    const char* src_prompt;
    const char* src_sub;
    const char* src_none;
    const char* src_valid_iso;
    const char* src_valid_rvz;
    const char* btn_pick_disc;
    const char* btn_help;
    const char* help_tab;
    const char* help_l1;
    const char* help_l2;
    const char* help_l3;
    const char* help_close;
    const char* confirm_l1;
    const char* confirm_l2;
    const char* confirm_req;
    const char* confirm_avail;
    const char* confirm_rvz_note;
    const char* btn_install;
    const char* install_wait;
    const char* phase_prep;
    const char* phase_rvz;
    const char* phase_extract;
    const char* phase_verify;
    const char* phase_final;
    const char* btn_cancel;
    const char* done_title;
    const char* done_sub;
    const char* done_credits;
    const char* done_controls;
    const char* btn_launch;
    const char* hint_choose;
    const char* hint_accept;
    const char* hint_back;
    const char* hint_quit;
    const char* hint_cancel;
    const char* err_missing;
    const char* err_ext;
    const char* err_open;
    const char* err_small;
    const char* err_bad_iso;
    const char* err_bad_rvz;
    const char* err_nodtool;
    const char* err_cancelled;
    const char* err_rvz_fail;
    const char* err_extract_fail;
    const char* err_no_data;
    const char* err_sha;
    const char* err_copy;
};

const L10n kL10n[kLangTotal] = {
    // 0: EN
    {"INSTALLER", "INSTALLING", "BETA • DEBUG", "ATTENTION",
     "This is an early BETA release of Sonic Unleashed Wii Recompiled.",
     "Some features, effects, or scenes may not work properly yet.",
     "Debug tools (F1 Graphics, F2 Freecam, log.txt) remain enabled.",
     "Continue", "Quit",
     "Select a language", "Next", "Back",
     "Select your Sonic Unleashed Wii disc image (PAL - RSVP8P).",
     "Accepted formats: .iso or .rvz (auto-converted to .iso)",
     "No disc image selected — click below or drag & drop a file",
     "Valid PAL disc (.iso): Sonic Unleashed (RSVP8P)",
     "Valid PAL disc (.rvz): Sonic Unleashed (RSVP8P) — auto-convert",
     "Select .ISO / .RVZ", "?",
     "HELP",
     "Only the exact Sonic Unleashed Wii PAL disc (ID: RSVP8P) is accepted.",
     "Supported formats are uncompressed .iso or compressed .rvz.",
     "An .rvz file is automatically converted to .iso before extraction.",
     "Click anywhere or press Esc to close.",
     "The game files will be installed in the program folder.",
     "Target directory:", "Required space:", "Available space:",
     "Note: .rvz requires temporary space for .iso conversion.",
     "Install",
     "Please wait while the game content is being installed...",
     "Preparing installation...", "Converting RVZ to ISO (nodtool)...",
     "Extracting game partition (ISO -> DATA)...", "Verifying SHA-256 integrity...",
     "Finalizing installation...", "Cancel",
     "Installation complete!", "This project is brought to you by:",
     "Sonic Unleashed Wii Recompiled • Based on Sonic Unleashed (Wii PAL)",
     "F1 / L3+R3: Graphics Settings   •   F2: Freecam",
     "Launch Game",
     "Select", "Accept", "Back", "Quit", "Cancel",
     "Selected file does not exist.",
     "Unsupported format. Only .iso or .rvz (Sonic Unleashed Wii PAL) is accepted.",
     "Cannot open the selected file.", "File is too small or corrupted.",
     "Invalid ISO! Only Sonic Unleashed Wii PAL (ID: RSVP8P) is accepted.",
     "Invalid RVZ! Only Sonic Unleashed Wii PAL (ID: RSVP8P) is accepted.",
     "tools/nodtool not found!", "Installation cancelled.",
     "Failed to convert .rvz to .iso.", "Failed to extract ISO.",
     "DATA partition not found inside ISO.",
     "SHA-256 mismatch! Disc image does not match Sonic Unleashed Wii PAL.",
     "Failed to copy extracted files to DATA."},

    // 1: JA
    {"インストーラー", "インストール中", "BETA • DEBUG", "注意",
     "これは Sonic Unleashed Wii Recompiled のベータ版です。",
     "一部の機能や演出が正常に動作しない場合があります。",
     "デバッグ機能（F1設定、F2フリーカメラ、log.txt）が有効です。",
     "続ける", "終了",
     "言語設定", "次へ", "戻る",
     "Sonic Unleashed Wii（PAL版・RSVP8P）のディスクを選択してください。",
     "対応形式：.iso または .rvz（.rvz は自動的に .iso へ変換されます）",
     "ファイル未選択 — 下のボタンまたはドラッグ＆ドロップで選択",
     "有効な PAL ディスク (.iso)：Sonic Unleashed (RSVP8P)",
     "有効な PAL ディスク (.rvz)：Sonic Unleashed (RSVP8P) — 自動変換",
     ".ISO / .RVZ を選択", "?",
     "ヘルプ",
     "Sonic Unleashed Wii PAL版（ID: RSVP8P）のみ対応しています。",
     "対応形式は .iso または .rvz のみです。",
     ".rvz ファイルは展開前に自動的に .iso へ変換されます。",
     "クリックまたは Esc キーで閉じます。",
     "ゲームデータはプログラムと同じフォルダにインストールされます。",
     "インストール先：", "必要な空き容量：", "利用可能な空き容量：",
     "注意：.rvz の変換には一時的な空き容量が必要です。",
     "インストール",
     "コンテンツをインストールしています。しばらくお待ちください...",
     "インストールを準備中...", "RVZ を ISO に変換中 (nodtool)...",
     "ゲームデータを展開中 (ISO -> DATA)...", "SHA-256 を検証中...",
     "インストールを完了中...", "キャンセル",
     "インストールが完了しました！", "制作・提供：",
     "Sonic Unleashed Wii Recompiled • Sonic Unleashed (Wii PAL)",
     "F1 / L3+R3: グラフィック設定   •   F2: フリーカメラ",
     "ゲームを起動",
     "選択", "決定", "戻る", "終了", "キャンセル",
     "選択されたファイルが見つかりません。",
     "非対応の形式です。.iso または .rvz のみ対応しています。",
     "ファイルを開けません。", "ファイルが小さすぎるか破損しています。",
     "無効な ISO です。Sonic Unleashed Wii PAL (RSVP8P) のみ対応しています。",
     "無効な RVZ です。Sonic Unleashed Wii PAL (RSVP8P) のみ対応しています。",
     "tools/nodtool が見つかりません。", "インストールがキャンセルされました。",
     "RVZ から ISO への変換に失敗しました。", "ISO の展開に失敗しました。",
     "ISO 内に DATA パーティションが見つかりません。",
     "SHA-256 が一致しません。正規の PAL 版ディスクではありません。",
     "DATA フォルダへのコピーに失敗しました。"},

    // 2: DE
    {"INSTALLER", "INSTALLATION", "BETA • DEBUG", "ACHTUNG",
     "Dies ist eine frühe BETA-Version von Sonic Unleashed Wii Recompiled.",
     "Einige Funktionen oder Szenen funktionieren möglicherweise noch nicht.",
     "Debug-Werkzeuge (F1 Grafik, F2 Freecam, log.txt) sind noch aktiv.",
     "Weiter", "Beenden",
     "Spracheinstellungen", "Weiter", "Zurück",
     "Wählen Sie Ihr Sonic Unleashed Wii-Abbild (PAL - RSVP8P).",
     "Unterstützte Formate: .iso oder .rvz (automatische Konvertierung)",
     "Keine Datei gewählt — unten klicken oder per Drag & Drop einfügen",
     "Gültiges PAL-Abbild (.iso): Sonic Unleashed (RSVP8P)",
     "Gültiges PAL-Abbild (.rvz): Sonic Unleashed (RSVP8P) — Auto-Konvert.",
     ".ISO / .RVZ wählen", "?",
     "HILFE",
     "Nur die exakte Sonic Unleashed Wii PAL-Disc (ID: RSVP8P) wird akzeptiert.",
     "Unterstützte Formate sind .iso oder komprimiertes .rvz.",
     "Eine .rvz-Datei wird vor dem Entpacken automatisch in .iso konvertiert.",
     "Zum Schließen klicken oder Esc drücken.",
     "Der Inhalt wird im selben Ordner wie das Programm installiert.",
     "Zielordner:", "Benötigter Speicher:", "Verfügbarer Speicher:",
     "Hinweis: .rvz benötigt temporären Speicher für die .iso-Konvertierung.",
     "Installieren",
     "Bitte warten Sie, während die Spieldateien installiert werden...",
     "Installation wird vorbereitet...", "Konvertiere RVZ -> ISO (nodtool)...",
     "Entpacke Spieldaten (ISO -> DATA)...", "Prüfe SHA-256-Prüfsumme...",
     "Installation wird abgeschlossen...", "Abbrechen",
     "Installation abgeschlossen!", "Dieses Projekt wird präsentiert von:",
     "Sonic Unleashed Wii Recompiled • Sonic Unleashed (Wii PAL)",
     "F1 / L3+R3: Grafikeinstellungen   •   F2: Freecam",
     "Spiel starten",
     "Wählen", "Akzeptieren", "Zurück", "Beenden", "Abbrechen",
     "Die ausgewählte Datei existiert nicht.",
     "Nicht unterstütztes Format. Nur .iso oder .rvz (PAL) wird akzeptiert.",
     "Datei konnte nicht geöffnet werden.", "Datei zu klein oder beschädigt.",
     "Ungültige ISO! Nur Sonic Unleashed Wii PAL (RSVP8P) wird akzeptiert.",
     "Ungültige RVZ! Nur Sonic Unleashed Wii PAL (RSVP8P) wird akzeptiert.",
     "tools/nodtool nicht gefunden!", "Installation abgebrochen.",
     "Konvertierung von RVZ zu ISO fehlgeschlagen.", "ISO-Entpacken fehlgeschlagen.",
     "DATA-Partition nicht in der ISO gefunden.",
     "SHA-256 ungültig! Abbild stimmt nicht mit Sonic Unleashed Wii PAL überein.",
     "Fehler beim Kopieren in den DATA-Ordner."},

    // 3: IT
    {"INSTALLER", "INSTALLAZIONE", "BETA • DEBUG", "ATTENZIONE",
     "Questa è una versione BETA preliminare di Sonic Unleashed Wii Recompiled.",
     "Alcuni elementi o scene potrebbero non funzionare correttamente.",
     "Gli strumenti di debug (F1 Grafica, F2 Freecam, log.txt) sono attivi.",
     "Continua", "Esci",
     "Impostazioni lingua", "Avanti", "Indietro",
     "Seleziona l'immagine disco di Sonic Unleashed Wii (PAL - RSVP8P).",
     "Formati accettati: .iso o .rvz (conversione automatica in .iso)",
     "Nessun file selezionato — clicca sotto o trascina qui il file",
     "Disco PAL valido (.iso): Sonic Unleashed (RSVP8P)",
     "Disco PAL valido (.rvz): Sonic Unleashed (RSVP8P) — conv. auto",
     "Seleziona .ISO / .RVZ", "?",
     "AIUTO",
     "È accettato solo il disco esatto di Sonic Unleashed Wii PAL (ID: RSVP8P).",
     "I formati supportati sono .iso oppure .rvz.",
     "Se selezioni un file .rvz, verrà convertito automaticamente in .iso.",
     "Clicca o premi Esc per chiudere.",
     "Il contenuto verrà installato nella stessa cartella del programma.",
     "Cartella di destinazione:", "Spazio necessario:", "Spazio disponibile:",
     "Nota: .rvz richiede spazio temporaneo per la conversione in .iso.",
     "Installa",
     "Attendere durante l'installazione dei file di gioco...",
     "Preparazione dell'installazione...", "Conversione RVZ -> ISO (nodtool)...",
     "Estrazione dei file (ISO -> DATA)...", "Verifica integrità SHA-256...",
     "Completamento dell'installazione...", "Annulla",
     "Installazione completata!", "Questo progetto è realizzato da:",
     "Sonic Unleashed Wii Recompiled • Sonic Unleashed (Wii PAL)",
     "F1 / L3+R3: Impostazioni grafiche   •   F2: Freecam",
     "Avvia gioco",
     "Scegli", "Accetta", "Indietro", "Esci", "Annulla",
     "Il file selezionato non esiste.",
     "Formato non supportato. Solo .iso o .rvz (PAL) è accettato.",
     "Impossibile aprire il file.", "File troppo piccolo o danneggiato.",
     "ISO non valida! È accettato solo Sonic Unleashed Wii PAL (RSVP8P).",
     "RVZ non valido! È accettato solo Sonic Unleashed Wii PAL (RSVP8P).",
     "tools/nodtool non trovato!", "Installazione annullata.",
     "Conversione RVZ -> ISO non riuscita.", "Estrazione ISO non riuscita.",
     "Partizione DATA non trovata nell'ISO.",
     "Checksum SHA-256 non valido! Non corrisponde a Sonic Unleashed Wii PAL.",
     "Errore durante la copia finale in DATA."},

    // 4: FR
    {"INSTALLATEUR", "INSTALLATION", "BÊTA • DEBUG", "ATTENTION",
     "Ceci est une version BÊTA de Sonic Unleashed Wii Recompiled.",
     "Certains éléments peuvent ne pas fonctionner correctement.",
     "Des outils de debug (F1 Graphismes, F2 Freecam, log.txt) sont encore actifs.",
     "Continuer", "Quitter",
     "Paramètres Langue", "Suivant", "Retour",
     "Sélectionnez votre image disque Sonic Unleashed Wii (PAL - RSVP8P).",
     "Formats acceptés : .iso ou .rvz (conversion automatique en .iso)",
     "Aucun fichier sélectionné — cliquez ci-dessous ou glissez-déposez ici",
     "Disque PAL valide (.iso) : Sonic Unleashed (RSVP8P)",
     "Disque PAL valide (.rvz) : Sonic Unleashed (RSVP8P) — conversion auto",
     "Choisir .ISO / .RVZ", "?",
     "AIDE",
     "Seul le disque exact Sonic Unleashed Wii PAL (ID : RSVP8P) est accepté.",
     "Les formats supportés sont .iso ou .rvz uniquement.",
     "Un fichier .rvz est automatiquement converti en .iso avant l'extraction.",
     "Cliquez n'importe où ou appuyez sur Échap pour fermer.",
     "Le contenu sera installé dans le même dossier que le programme.",
     "Dossier cible :", "Espace nécessaire :", "Espace disponible :",
     "Note : .rvz nécessite un espace temporaire pour la conversion en .iso.",
     "Installer",
     "Veuillez patienter pendant l'installation du contenu...",
     "Préparation de l'installation...", "Conversion RVZ -> ISO en cours (nodtool)...",
     "Extraction des fichiers du jeu (ISO -> DATA)...", "Vérification SHA-256...",
     "Finalisation de l'installation...", "Annuler",
     "Installation terminée !", "Ce projet vous est présenté par :",
     "Équipe Sonic Unleashed Wii Recompiled • Sonic Unleashed (Wii PAL)",
     "F1 / L3+R3 : Paramètres graphiques   •   F2 : Freecam",
     "Lancer le jeu",
     "Choisir", "Accepter", "Retour", "Quitter", "Annuler",
     "Le fichier sélectionné est introuvable.",
     "Format non supporté. Seuls .iso ou .rvz (Wii PAL) sont acceptés.",
     "Impossible d'ouvrir le fichier sélectionné.", "Fichier trop petit ou corrompu.",
     "ISO invalide ! Seul Sonic Unleashed Wii PAL (RSVP8P) est accepté.",
     "RVZ invalide ! Seul Sonic Unleashed Wii PAL (RSVP8P) est accepté.",
     "Outil tools/nodtool introuvable !", "Installation annulée.",
     "Échec de la conversion RVZ -> ISO.", "Échec de l'extraction de l'ISO.",
     "Partition DATA introuvable dans l'ISO.",
     "Checksum SHA-256 invalide ! Ce disque ne correspond pas à la version PAL.",
     "Erreur lors de la copie finale vers DATA."},

    // 5: ES
    {"INSTALADOR", "INSTALANDO", "BETA • DEBUG", "ATENCIÓN",
     "Esta es una versión BETA de Sonic Unleashed Wii Recompiled.",
     "Algunos elementos pueden no funcionar correctamente todavía.",
     "Herramientas de debug (F1 Gráficos, F2 Freecam, log.txt) siguen activas.",
     "Continuar", "Salir",
     "Ajustes de idioma", "Siguiente", "Atrás",
     "Selecciona tu imagen de disco de Sonic Unleashed Wii (PAL - RSVP8P).",
     "Formatos aceptados: .iso o .rvz (conversión automática a .iso)",
     "Ningún archivo seleccionado — haz clic abajo o arrastra el archivo aquí",
     "Disco PAL válido (.iso): Sonic Unleashed (RSVP8P)",
     "Disco PAL válido (.rvz): Sonic Unleashed (RSVP8P) — conversión auto",
     "Seleccionar .ISO / .RVZ", "?",
     "AYUDA",
     "Solo se acepta el disco exacto de Sonic Unleashed Wii PAL (ID: RSVP8P).",
     "Los formatos compatibles son .iso o .rvz.",
     "Si eliges un archivo .rvz, se convertirá automáticamente a .iso.",
     "Haz clic o pulsa Esc para cerrar.",
     "El contenido se instalará en la misma carpeta que el programa.",
     "Carpeta de destino:", "Espacio necesario:", "Espacio disponible:",
     "Nota: .rvz requiere espacio temporal para la conversión a .iso.",
     "Instalar",
     "Por favor, espera mientras se instala el contenido...",
     "Preparando instalación...", "Convirtiendo RVZ -> ISO (nodtool)...",
     "Extrayendo archivos del juego (ISO -> DATA)...", "Verificando SHA-256...",
     "Finalizando instalación...", "Cancelar",
     "¡Instalación completada!", "Este proyecto te lo presenta:",
     "Equipo Sonic Unleashed Wii Recompiled • Sonic Unleashed (Wii PAL)",
     "F1 / L3+R3: Ajustes gráficos   •   F2: Freecam",
     "Iniciar juego",
     "Elegir", "Aceptar", "Atrás", "Salir", "Cancelar",
     "El archivo seleccionado no existe.",
     "Formato no compatible. Solo se acepta .iso o .rvz (PAL).",
     "No se puede abrir el archivo.", "Archivo demasiado pequeño o dañado.",
     "¡ISO no válida! Solo se acepta Sonic Unleashed Wii PAL (RSVP8P).",
     "¡RVZ no válido! Solo se acepta Sonic Unleashed Wii PAL (RSVP8P).",
     "¡No se encontró tools/nodtool!", "Instalación cancelada.",
     "Error al convertir RVZ a ISO.", "Error al extraer la ISO.",
     "No se encontró la partición DATA en la ISO.",
     "¡Checksum SHA-256 no válido! No coincide con Sonic Unleashed Wii PAL.",
     "Error al copiar los archivos finales a DATA."},
};

// -----------------------------------------------------------------------------
// Compact SHA-256
// -----------------------------------------------------------------------------
struct Sha256 {
    uint32_t state[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                         0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    uint64_t total_len = 0;
    uint8_t buf[64]{};
    size_t buf_len = 0;

    static inline uint32_t rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

    void transform(const uint8_t block[64]) {
        static constexpr uint32_t k[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (uint32_t(block[i * 4]) << 24) | (uint32_t(block[i * 4 + 1]) << 16) |
                   (uint32_t(block[i * 4 + 2]) << 8) | uint32_t(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
        uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t temp1 = h + S1 + ch + k[i] + w[i];
            uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t temp2 = S0 + maj;
            h = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        state[0] += a; state[1] += b; state[2] += c; state[3] += d;
        state[4] += e; state[5] += f; state[6] += g; state[7] += h;
    }

    void update(const uint8_t* data, size_t len) {
        total_len += len;
        size_t i = 0;
        if (buf_len > 0) {
            while (i < len && buf_len < 64) buf[buf_len++] = data[i++];
            if (buf_len == 64) { transform(buf); buf_len = 0; }
        }
        while (i + 64 <= len) { transform(data + i); i += 64; }
        while (i < len) buf[buf_len++] = data[i++];
    }

    std::string hex_digest() {
        uint64_t bit_len = total_len * 8ULL;
        uint8_t pad = 0x80;
        update(&pad, 1);
        uint8_t zero = 0x00;
        while (buf_len != 56) update(&zero, 1);
        uint8_t len_be[8];
        for (int i = 0; i < 8; ++i) len_be[i] = uint8_t((bit_len >> ((7 - i) * 8)) & 0xFFu);
        update(len_be, 8);
        char out[65];
        for (int i = 0; i < 8; ++i) std::snprintf(out + i * 8, 9, "%08x", state[i]);
        out[64] = '\0';
        return std::string(out);
    }
};

std::string sha256_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    Sha256 sha;
    uint8_t buf[65536];
    while (f) {
        f.read(reinterpret_cast<char*>(buf), sizeof(buf));
        std::streamsize n = f.gcount();
        if (n > 0) sha.update(buf, static_cast<size_t>(n));
    }
    return sha.hex_digest();
}

// -----------------------------------------------------------------------------
// Disc Validation & Native Tools
// -----------------------------------------------------------------------------
enum class DiscKind { Invalid, Iso, Rvz };

struct DiscCheck {
    DiscKind kind = DiscKind::Invalid;
    uint64_t size_bytes = 0;
    std::string error;
};

std::string to_lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

DiscCheck validate_disc_file(const fs::path& p, const L10n& t) {
    DiscCheck res;
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) { res.error = t.err_missing; return res; }
    res.size_bytes = fs::file_size(p, ec);
    const std::string ext = to_lower(p.extension().string());
    if (ext != ".iso" && ext != ".rvz") { res.error = t.err_ext; return res; }
    std::ifstream f(p, std::ios::binary);
    if (!f) { res.error = t.err_open; return res; }
    uint8_t hdr[128]{};
    f.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
    if (f.gcount() < 128) { res.error = t.err_small; return res; }
    if (ext == ".iso") {
        const bool id_ok = (std::memcmp(hdr + 0x00, "RSVP8P", 6) == 0);
        const uint32_t magic =
            (uint32_t(hdr[0x18]) << 24) | (uint32_t(hdr[0x19]) << 16) | (uint32_t(hdr[0x1A]) << 8) | hdr[0x1B];
        if (!id_ok || magic != 0x5D1C9EA3u) { res.error = t.err_bad_iso; return res; }
        res.kind = DiscKind::Iso;
        return res;
    }
    const bool rvz_magic = (hdr[0] == 'R' && hdr[1] == 'V' && hdr[2] == 'Z' && hdr[3] == 0x01);
    const bool id_ok = (std::memcmp(hdr + 0x58, "RSVP8P", 6) == 0);
    if (!rvz_magic || !id_ok) { res.error = t.err_bad_rvz; return res; }
    res.kind = DiscKind::Rvz;
    return res;
}

std::string open_file_dialog() {
#ifdef _WIN32
    wchar_t file_buf[MAX_PATH * 2]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = L"Wii Disc Image (*.iso;*.rvz)\0*.iso;*.rvz\0ISO (*.iso)\0*.iso\0RVZ (*.rvz)\0*.rvz\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = static_cast<DWORD>(sizeof(file_buf) / sizeof(wchar_t));
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (!::GetOpenFileNameW(&ofn)) return {};
    int need = ::WideCharToMultiByte(CP_UTF8, 0, file_buf, -1, nullptr, 0, nullptr, nullptr);
    if (need <= 1) return {};
    std::string utf8(static_cast<size_t>(need - 1), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, file_buf, -1, utf8.data(), need, nullptr, nullptr);
    return utf8;
#else
    auto run_pipe = [](const char* cmd) -> std::string {
        FILE* p = ::popen(cmd, "r");
        if (!p) return {};
        char buf[4096]{};
        std::string out;
        while (std::fgets(buf, sizeof(buf), p)) out += buf;
        if (::pclose(p) != 0) return {};
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
        return out;
    };
    std::string r = run_pipe(
        "zenity --file-selection --title='Sonic Unleashed Wii (RSVP8P)' "
        "--file-filter='Wii Disc (*.iso *.rvz) | *.iso *.ISO *.rvz *.RVZ' 2>/dev/null");
    if (!r.empty()) return r;
    return run_pipe("kdialog --getopenfilename . '*.iso *.rvz|Wii Disc (*.iso, *.rvz)' 2>/dev/null");
#endif
}

fs::path find_nodtool() {
    std::error_code ec;
#ifdef _WIN32
    const char* names[] = {"tools/nodtool.exe", "nodtool.exe", "../tools/nodtool.exe"};
#else
    const char* names[] = {"tools/nodtool", "nodtool", "../tools/nodtool",
                           "/opt/sonic-unleashed-wii-recompiled/tools/nodtool"};
#endif
    for (const char* n : names) {
        fs::path p(n);
        if (fs::is_regular_file(p, ec)) return fs::absolute(p, ec);
    }
    return {};
}

fs::path find_asset(const char* filename) {
    std::error_code ec;
    const std::string sub = std::string("assets/installer/") + filename;
    const std::string parent = std::string("../assets/installer/") + filename;
    const std::string opt = std::string("/opt/sonic-unleashed-wii-recompiled/assets/installer/") + filename;
    for (const std::string& cand : {sub, parent, opt}) {
        fs::path p(cand);
        if (fs::is_regular_file(p, ec)) return p;
    }
    return {};
}

int run_tool_monitored(const std::vector<std::string>& args, const std::atomic<bool>& cancel_flag,
                       const std::function<void()>& on_tick) {
#ifdef _WIN32
    std::string cmd = "\"" + args[0] + "\"";
    for (size_t i = 1; i < args.size(); ++i) cmd += " \"" + args[i] + "\"";
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::vector<char> mutable_cmd(cmd.begin(), cmd.end());
    mutable_cmd.push_back('\0');
    if (!::CreateProcessA(nullptr, mutable_cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return -1;
    }
    while (::WaitForSingleObject(pi.hProcess, 120) == WAIT_TIMEOUT) {
        if (on_tick) on_tick();
        if (cancel_flag.load()) {
            ::TerminateProcess(pi.hProcess, 1);
            ::CloseHandle(pi.hThread);
            ::CloseHandle(pi.hProcess);
            return -2;
        }
    }
    DWORD code = 1;
    ::GetExitCodeProcess(pi.hProcess, &code);
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    return static_cast<int>(code);
#else
    pid_t pid = ::fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        ::execvp(argv[0], argv.data());
        _exit(127);
    }
    int status = 0;
    for (;;) {
        pid_t r = ::waitpid(pid, &status, WNOHANG);
        if (r == pid) return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        if (r < 0) return -1;
        if (on_tick) on_tick();
        if (cancel_flag.load()) {
            ::kill(pid, SIGTERM);
            ::waitpid(pid, &status, 0);
            return -2;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
#endif
}

// -----------------------------------------------------------------------------
// Sonic Unleashed Wii Authentic GL 4.30 UI Renderer
// -----------------------------------------------------------------------------
struct Tex2D {
    GLuint id = 0;
    int w = 0, h = 0;
};

struct GlCtx {
    swa::DynLib sdl;
    void* window = nullptr;
    void* gl_ctx = nullptr;

    int (*Init)(uint32_t) = nullptr;
    void (*Quit)() = nullptr;
    void* (*CreateWindow)(const char*, int, int, int, int, uint32_t) = nullptr;
    void (*DestroyWindow)(void*) = nullptr;
    int (*GL_SetAttribute)(int, int) = nullptr;
    void* (*GL_CreateContext)(void*) = nullptr;
    void (*GL_DeleteContext)(void*) = nullptr;
    int (*GL_MakeCurrent)(void*, void*) = nullptr;
    void (*GL_SwapWindow)(void*) = nullptr;
    int (*GL_SetSwapInterval)(int) = nullptr;
    void* (*GL_GetProcAddress)(const char*) = nullptr;
    void (*GL_GetDrawableSize)(void*, int*, int*) = nullptr;
    int (*PollEvent)(void*) = nullptr;
    uint32_t (*EventState)(uint32_t, int) = nullptr;
    void (*Free)(void*) = nullptr;

    PFNGLCLEARCOLORPROC ClearColor = nullptr;
    PFNGLCLEARPROC Clear = nullptr;
    PFNGLVIEWPORTPROC Viewport = nullptr;
    PFNGLENABLEPROC Enable = nullptr;
    PFNGLDISABLEPROC Disable = nullptr;
    PFNGLBLENDFUNCPROC BlendFunc = nullptr;
    PFNGLCREATESHADERPROC CreateShader = nullptr;
    PFNGLSHADERSOURCEPROC ShaderSource = nullptr;
    PFNGLCOMPILESHADERPROC CompileShader = nullptr;
    PFNGLCREATEPROGRAMPROC CreateProgram = nullptr;
    PFNGLATTACHSHADERPROC AttachShader = nullptr;
    PFNGLLINKPROGRAMPROC LinkProgram = nullptr;
    PFNGLUSEPROGRAMPROC UseProgram = nullptr;
    PFNGLGETUNIFORMLOCATIONPROC GetUniformLocation = nullptr;
    PFNGLUNIFORM1FPROC Uniform1f = nullptr;
    PFNGLUNIFORM2FPROC Uniform2f = nullptr;
    PFNGLUNIFORM4FPROC Uniform4f = nullptr;
    PFNGLUNIFORM1IPROC Uniform1i = nullptr;
    PFNGLGENVERTEXARRAYSPROC GenVertexArrays = nullptr;
    PFNGLBINDVERTEXARRAYPROC BindVertexArray = nullptr;
    PFNGLGENBUFFERSPROC GenBuffers = nullptr;
    PFNGLBINDBUFFERPROC BindBuffer = nullptr;
    PFNGLBUFFERDATAPROC BufferData = nullptr;
    PFNGLBUFFERSUBDATAPROC BufferSubData = nullptr;
    PFNGLENABLEVERTEXATTRIBARRAYPROC EnableVertexAttribArray = nullptr;
    PFNGLVERTEXATTRIBPOINTERPROC VertexAttribPointer = nullptr;
    PFNGLDRAWARRAYSPROC DrawArrays = nullptr;
    PFNGLGENTEXTURESPROC GenTextures = nullptr;
    PFNGLBINDTEXTUREPROC BindTexture = nullptr;
    PFNGLTEXIMAGE2DPROC TexImage2D = nullptr;
    PFNGLTEXPARAMETERIPROC TexParameteri = nullptr;
    PFNGLGENERATEMIPMAPPROC GenerateMipmap = nullptr;
    PFNGLPIXELSTOREIPROC PixelStorei = nullptr;
    PFNGLACTIVETEXTUREPROC ActiveTexture = nullptr;
    PFNGLDELETETEXTURESPROC DeleteTextures = nullptr;
    PFNGLDELETEBUFFERSPROC DeleteBuffers = nullptr;
    PFNGLDELETEVERTEXARRAYSPROC DeleteVertexArrays = nullptr;
    PFNGLDELETEPROGRAMPROC DeleteProgram = nullptr;
    PFNGLREADPIXELSPROC ReadPixels = nullptr;

    GLuint prog_tex = 0;
    GLuint prog_wii_bg = 0;
    GLuint prog_wii_panel = 0;
    GLuint prog_wii_btn = 0;
    GLuint prog_wii_bar = 0;
    GLuint prog_wii_circle = 0;
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint white_tex = 0;

    GLuint compile_prog(const char* vs_src, const char* fs_src) {
        GLuint vs = CreateShader(GL_VERTEX_SHADER);
        ShaderSource(vs, 1, &vs_src, nullptr);
        CompileShader(vs);
        GLuint fs = CreateShader(GL_FRAGMENT_SHADER);
        ShaderSource(fs, 1, &fs_src, nullptr);
        CompileShader(fs);
        GLuint p = CreateProgram();
        AttachShader(p, vs);
        AttachShader(p, fs);
        LinkProgram(p);
        return p;
    }

    bool init(bool hidden) {
        if (!sdl.open_sdl2()) return false;
        auto sym = [&](auto& fn, const char* name) {
            fn = sdl.sym<std::decay_t<decltype(fn)>>(name);
            return fn != nullptr;
        };
        if (!sym(Init, "SDL_Init") || !sym(Quit, "SDL_Quit") || !sym(CreateWindow, "SDL_CreateWindow") ||
            !sym(DestroyWindow, "SDL_DestroyWindow") || !sym(GL_SetAttribute, "SDL_GL_SetAttribute") ||
            !sym(GL_CreateContext, "SDL_GL_CreateContext") || !sym(GL_DeleteContext, "SDL_GL_DeleteContext") ||
            !sym(GL_MakeCurrent, "SDL_GL_MakeCurrent") || !sym(GL_SwapWindow, "SDL_GL_SwapWindow") ||
            !sym(GL_SetSwapInterval, "SDL_GL_SetSwapInterval") || !sym(GL_GetProcAddress, "SDL_GL_GetProcAddress") ||
            !sym(GL_GetDrawableSize, "SDL_GL_GetDrawableSize") || !sym(PollEvent, "SDL_PollEvent")) {
            return false;
        }
        sym(EventState, "SDL_EventState");
        sym(Free, "SDL_free");

        if (Init(kSdlInitVideo) != 0) return false;
        GL_SetAttribute(kSdlGlMajor, 4);
        GL_SetAttribute(kSdlGlMinor, 3);
        GL_SetAttribute(kSdlGlProfile, kSdlGlProfileCore);
        GL_SetAttribute(kSdlGlDoubleBuf, 1);

        const uint32_t flags = kSdlWindowOpengl | (hidden ? kSdlWindowHidden : (kSdlWindowShown | kSdlWindowResizable));
        window = CreateWindow("Sonic Unleashed Wii Recompiled - Installer [BETA]", kSdlWindowPosCentered,
                              kSdlWindowPosCentered, 1280, 720, flags);
        if (!window) return false;
        gl_ctx = GL_CreateContext(window);
        if (!gl_ctx) return false;
        GL_MakeCurrent(window, gl_ctx);
        GL_SetSwapInterval(hidden ? 0 : 1);
        if (EventState) EventState(kSdlDropFile, 1);

        auto glsym = [&](auto& fn, const char* name) {
            fn = reinterpret_cast<std::decay_t<decltype(fn)>>(GL_GetProcAddress(name));
            return fn != nullptr;
        };
        if (!glsym(ClearColor, "glClearColor") || !glsym(Clear, "glClear") || !glsym(Viewport, "glViewport") ||
            !glsym(Enable, "glEnable") || !glsym(Disable, "glDisable") || !glsym(BlendFunc, "glBlendFunc") ||
            !glsym(CreateShader, "glCreateShader") || !glsym(ShaderSource, "glShaderSource") ||
            !glsym(CompileShader, "glCompileShader") || !glsym(CreateProgram, "glCreateProgram") ||
            !glsym(AttachShader, "glAttachShader") || !glsym(LinkProgram, "glLinkProgram") ||
            !glsym(UseProgram, "glUseProgram") || !glsym(GetUniformLocation, "glGetUniformLocation") ||
            !glsym(Uniform1f, "glUniform1f") || !glsym(Uniform2f, "glUniform2f") || !glsym(Uniform4f, "glUniform4f") ||
            !glsym(Uniform1i, "glUniform1i") || !glsym(GenVertexArrays, "glGenVertexArrays") ||
            !glsym(BindVertexArray, "glBindVertexArray") || !glsym(GenBuffers, "glGenBuffers") ||
            !glsym(BindBuffer, "glBindBuffer") || !glsym(BufferData, "glBufferData") ||
            !glsym(BufferSubData, "glBufferSubData") || !glsym(EnableVertexAttribArray, "glEnableVertexAttribArray") ||
            !glsym(VertexAttribPointer, "glVertexAttribPointer") || !glsym(DrawArrays, "glDrawArrays") ||
            !glsym(GenTextures, "glGenTextures") || !glsym(BindTexture, "glBindTexture") ||
            !glsym(TexImage2D, "glTexImage2D") || !glsym(TexParameteri, "glTexParameteri") ||
            !glsym(GenerateMipmap, "glGenerateMipmap") ||
            !glsym(PixelStorei, "glPixelStorei") || !glsym(ActiveTexture, "glActiveTexture") ||
            !glsym(DeleteTextures, "glDeleteTextures") || !glsym(DeleteBuffers, "glDeleteBuffers") ||
            !glsym(DeleteVertexArrays, "glDeleteVertexArrays") || !glsym(DeleteProgram, "glDeleteProgram") ||
            !glsym(ReadPixels, "glReadPixels")) {
            return false;
        }

        const char* vs_common = R"(#version 430 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUv;
layout(location = 2) in vec4 aCol;
uniform vec2 uRes;
out vec2 vUv;
out vec4 vCol;
void main() {
    vec2 ndc = (aPos / uRes) * 2.0 - 1.0;
    gl_Position = vec4(ndc.x, -ndc.y, 0.0, 1.0);
    vUv = aUv;
    vCol = aCol;
})";

        const char* fs_tex = R"(#version 430 core
in vec2 vUv;
in vec4 vCol;
uniform sampler2D uTex;
out vec4 FragColor;
void main() {
    FragColor = texture(uTex, vUv) * vCol;
})";

        const char* fs_wii_bg = R"(#version 430 core
in vec2 vUv;
uniform float uTime;
uniform vec2 uRes;
out vec4 FragColor;
void main() {
    vec2 uv = vUv;
    float cx = uv.x - 0.5;
    vec3 col = mix(vec3(0.002, 0.006, 0.018), vec3(0.006, 0.025, 0.068), smoothstep(0.35, 0.95, uv.y));
    float aspect = uRes.x / max(1.0, uRes.y);
    float d_char = length((uv - vec2(0.24, 0.52)) * vec2(aspect, 1.0));
    col += vec3(0.01, 0.075, 0.16) * exp(-d_char * 2.5);

    // TOP SWEEPING ARC (smoothstep anti-aliased)
    float top_y1 = 0.135 - 0.24 * cx * cx;
    float top_y2 = 0.115 - 0.36 * cx * cx;
    float top_y3 = 0.085 - 0.18 * (cx - 0.08) * (cx - 0.08);
    float aa_t1 = max(fwidth(uv.y - top_y1), 0.0022);
    float aa_t2 = max(fwidth(uv.y - top_y2), 0.0022);
    float aa_t3 = max(fwidth(uv.y - top_y3), 0.0022);
    float m_t1 = smoothstep(top_y1 + aa_t1, top_y1 - aa_t1, uv.y);
    float m_t2 = smoothstep(top_y2 + aa_t2, top_y2 - aa_t2, uv.y);
    float m_t3 = smoothstep(top_y3 + aa_t3, top_y3 - aa_t3, uv.y);
    float t_top = clamp(uv.y / max(0.001, top_y1), 0.0, 1.0);
    vec3 arc_col = mix(vec3(0.01, 0.18, 0.42), vec3(0.04, 0.54, 0.86), pow(t_top, 1.6));
    arc_col += vec3(0.04, 0.22, 0.38) * (1.0 - clamp(uv.y / max(0.001, top_y2), 0.0, 1.0)) * m_t2;
    arc_col += vec3(0.05, 0.18, 0.30) * 0.65 * m_t3;
    col = mix(col, arc_col, m_t1);
    float top_rim = exp(-abs(uv.y - top_y1) * 260.0);
    float top_rim2 = exp(-abs(uv.y - top_y2) * 300.0) * 0.45;
    col += vec3(0.38, 0.90, 1.0) * (top_rim + top_rim2);

    // BOTTOM SWEEPING ARC (smoothstep anti-aliased)
    float bot_y1 = 0.805 + 0.52 * cx * cx;
    float bot_y2 = 0.855 + 0.30 * cx * cx;
    float aa_b1 = max(fwidth(uv.y - bot_y1), 0.0022);
    float aa_b2 = max(fwidth(uv.y - bot_y2), 0.0022);
    float m_b1 = smoothstep(bot_y1 - aa_b1, bot_y1 + aa_b1, uv.y);
    float m_b2 = smoothstep(bot_y2 - aa_b2, bot_y2 + aa_b2, uv.y);
    float t_bot = clamp((uv.y - bot_y1) / max(0.001, 1.0 - bot_y1), 0.0, 1.0);
    vec3 barc = mix(vec3(0.04, 0.48, 0.80), vec3(0.008, 0.055, 0.14), pow(t_bot, 0.7));
    barc = mix(barc, vec3(0.006, 0.04, 0.11), 0.65 * m_b2);
    col = mix(col, barc, m_b1);
    float bot_rim = exp(-abs(uv.y - bot_y1) * 240.0);
    float bot_rim2 = exp(-abs(uv.y - bot_y2) * 280.0) * 0.55;
    col += vec3(0.32, 0.86, 1.0) * (bot_rim + bot_rim2);

    float footer_line = exp(-abs(uv.y - 0.892) * 520.0) * smoothstep(0.42, 0.28, abs(cx));
    col += vec3(0.22, 0.72, 0.96) * footer_line * 0.65;

    FragColor = vec4(col, 1.0);
})";

        const char* fs_wii_panel = R"(#version 430 core
in vec2 vUv;
uniform vec2 uSize;
uniform float uStyle;
out vec4 FragColor;

float sdRoundBox(vec2 p, vec2 b, float r) {
    vec2 q = abs(p) - b + vec2(r);
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

void main() {
    vec2 px = vUv * uSize;
    vec2 center = uSize * 0.5;
    float d = sdRoundBox(px - center, center - vec2(4.0), 14.0);

    if (uStyle > 0.5) {
        float tab_h = 34.0;
        float main_top = tab_h;
        float d_main = sdRoundBox(px - vec2(uSize.x * 0.5, (uSize.y + main_top) * 0.5),
                                  vec2(uSize.x * 0.5 - 4.0, (uSize.y - main_top) * 0.5 - 4.0), 12.0);
        float tab_w = min(255.0, uSize.x * 0.42);
        float slope = clamp(px.y / tab_h, 0.0, 1.0) * 26.0;
        float d_tab = sdRoundBox(px - vec2((tab_w + slope) * 0.5, tab_h * 0.72),
                                 vec2((tab_w + slope) * 0.5 - 4.0, tab_h * 0.72 - 4.0), 10.0);
        d = min(d_main, d_tab);
    }

    if (d > 4.5) discard;
    float inside = smoothstep(0.75, -0.75, d);
    float stripe = smoothstep(0.35, 0.65, sin((px.x + px.y) * 0.85) * 0.5 + 0.5);

    vec3 col;
    float alpha;
    if (uStyle > 0.5) {
        vec3 top_c = vec3(0.03, 0.24, 0.68);
        vec3 bot_c = vec3(0.28, 0.46, 0.84);
        col = mix(top_c, bot_c, pow(vUv.y, 1.15));
        col += vec3(0.05, 0.14, 0.30) * stripe * 0.35;
        float inset_top = 46.0, inset_pad = 16.0;
        vec2 in_sz = vec2(uSize.x - inset_pad * 2.0, uSize.y - inset_top - inset_pad);
        float d_in = sdRoundBox(px - vec2(uSize.x * 0.5, inset_top + in_sz.y * 0.5), in_sz * 0.5, 8.0);
        float m_in = smoothstep(0.8, -0.8, d_in);
        float it = clamp((px.y - inset_top) / max(1.0, in_sz.y), 0.0, 1.0);
        vec3 in_col = mix(vec3(0.04, 0.18, 0.54), vec3(0.30, 0.48, 0.82), pow(it, 1.1));
        col = mix(col, in_col + vec3(0.03, 0.08, 0.20) * stripe * 0.22, 0.78 * m_in);
        float rim = smoothstep(2.6, 0.0, abs(d));
        float glow = exp(-max(0.0, d) * 0.65) * 0.55;
        col = mix(col, vec3(0.55, 0.92, 1.0), rim * 0.95);
        alpha = mix(glow, 0.96, inside);
    } else {
        vec3 top_c = vec3(0.015, 0.085, 0.165);
        vec3 bot_c = vec3(0.008, 0.048, 0.105);
        col = mix(top_c, bot_c, vUv.y);
        col += vec3(0.02, 0.12, 0.22) * stripe * 0.16;
        col += vec3(0.06, 0.32, 0.48) * exp(-px.y * 0.06) * 0.30;
        float rim = smoothstep(2.2, 0.0, abs(d));
        float glow = exp(-max(0.0, d) * 0.75) * 0.45;
        col = mix(col, vec3(0.24, 0.84, 1.0), rim * 0.95);
        alpha = mix(glow, 0.90, inside);
    }

    FragColor = vec4(col, clamp(alpha, 0.0, 0.98));
})";

        const char* fs_wii_btn = R"(#version 430 core
in vec2 vUv;
uniform vec2 uSize;
uniform float uState;
out vec4 FragColor;

float sdRoundBox(vec2 p, vec2 b, float r) {
    vec2 q = abs(p) - b + vec2(r);
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

void main() {
    vec2 px = vUv * uSize;
    vec2 center = uSize * 0.5;
    float d = sdRoundBox(px - center, center - vec2(2.5), 9.0);
    if (d > 3.5) discard;
    float inside = smoothstep(0.75, -0.75, d);

    vec3 col;
    float alpha;
    if (uState > 1.5) {
        col = mix(vec3(0.02, 0.06, 0.10), vec3(0.01, 0.04, 0.07), vUv.y);
        float rim = smoothstep(2.0, 0.0, abs(d));
        col = mix(col, vec3(0.14, 0.32, 0.42), rim * 0.55);
        alpha = 0.50 * inside;
    } else if (uState > 0.5) {
        vec3 top_c = vec3(0.92, 0.99, 1.0);
        vec3 mid_c = vec3(0.32, 0.88, 1.0);
        vec3 bot_c = vec3(0.10, 0.72, 0.94);
        col = (vUv.y < 0.48) ? mix(top_c, mid_c, vUv.y / 0.48) : mix(mid_c, bot_c, (vUv.y - 0.48) / 0.52);
        float rim = smoothstep(2.4, 0.0, abs(d));
        float glow = exp(-max(0.0, d) * 0.7) * 0.65;
        col = mix(col, vec3(1.0, 1.0, 1.0), rim * 0.90);
        alpha = mix(glow, 0.98, inside);
    } else {
        vec3 top_c = vec3(0.02, 0.13, 0.21);
        vec3 bot_c = vec3(0.01, 0.08, 0.14);
        col = mix(top_c, bot_c, vUv.y);
        col += vec3(0.05, 0.28, 0.42) * exp(-px.y * 0.12) * 0.35;
        float rim = smoothstep(2.2, 0.0, abs(d));
        float glow = exp(-max(0.0, d) * 1.1) * 0.25;
        col = mix(col, vec3(0.22, 0.80, 0.96), rim * 0.92);
        alpha = mix(glow, 0.88, inside);
    }
    FragColor = vec4(col, clamp(alpha, 0.0, 0.98));
})";

        const char* fs_wii_bar = R"(#version 430 core
in vec2 vUv;
uniform float uProg;
uniform float uTime;
uniform vec2 uSize;
out vec4 FragColor;

float sdRoundBox(vec2 p, vec2 b, float r) {
    vec2 q = abs(p) - b + vec2(r);
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

void main() {
    vec2 px = vUv * uSize;
    vec2 center = uSize * 0.5;
    float d = sdRoundBox(px - center, center - vec2(1.5), uSize.y * 0.45);
    if (d > 2.5) discard;
    float inside = smoothstep(0.75, -0.75, d);
    vec3 bg = vec3(0.01, 0.05, 0.11);
    float fill = smoothstep(uProg + 0.002, uProg - 0.002, vUv.x);
    float shim = 0.88 + 0.18 * sin(vUv.x * 16.0 - uTime * 4.0);
    vec3 bar_col = mix(vec3(0.82, 0.98, 1.0), vec3(0.08, 0.72, 0.98), smoothstep(0.0, 0.65, vUv.y)) * shim;
    float head = exp(-abs(vUv.x - uProg) * 75.0) * step(0.01, uProg) * step(uProg, 0.995);
    vec3 col = mix(bg, bar_col, fill) + vec3(0.85, 0.98, 1.0) * head * 0.85;
    float rim = smoothstep(2.0, 0.0, abs(d));
    float glow = exp(-max(0.0, d) * 1.0) * 0.35;
    col = mix(col, vec3(0.35, 0.88, 1.0), rim * 0.95);
    FragColor = vec4(col, mix(glow, 0.96, inside));
})";

        const char* fs_wii_circle = R"(#version 430 core
in vec2 vUv;
in vec4 vCol;
out vec4 FragColor;
void main() {
    float d = length(vUv - vec2(0.5)) * 2.0;
    float a = 1.0 - smoothstep(0.88, 1.0, d);
    if (a <= 0.001) discard;
    FragColor = vec4(vCol.rgb, vCol.a * a);
})";

        prog_tex = compile_prog(vs_common, fs_tex);
        prog_wii_bg = compile_prog(vs_common, fs_wii_bg);
        prog_wii_panel = compile_prog(vs_common, fs_wii_panel);
        prog_wii_btn = compile_prog(vs_common, fs_wii_btn);
        prog_wii_bar = compile_prog(vs_common, fs_wii_bar);
        prog_wii_circle = compile_prog(vs_common, fs_wii_circle);

        GenVertexArrays(1, &vao);
        BindVertexArray(vao);
        GenBuffers(1, &vbo);
        BindBuffer(GL_ARRAY_BUFFER, vbo);
        BufferData(GL_ARRAY_BUFFER, 6 * 8 * sizeof(float), nullptr, GL_DYNAMIC_DRAW);
        EnableVertexAttribArray(0);
        VertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 8 * sizeof(float), reinterpret_cast<void*>(0));
        EnableVertexAttribArray(1);
        VertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 8 * sizeof(float), reinterpret_cast<void*>(2 * sizeof(float)));
        EnableVertexAttribArray(2);
        VertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, 8 * sizeof(float), reinterpret_cast<void*>(4 * sizeof(float)));

        GenTextures(1, &white_tex);
        BindTexture(GL_TEXTURE_2D, white_tex);
        const uint32_t white = 0xFFFFFFFFu;
        TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);
        TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        return true;
    }

    void shutdown() {
        if (white_tex && DeleteTextures) DeleteTextures(1, &white_tex);
        if (vbo && DeleteBuffers) DeleteBuffers(1, &vbo);
        if (vao && DeleteVertexArrays) DeleteVertexArrays(1, &vao);
        for (GLuint p : {prog_tex, prog_wii_bg, prog_wii_panel, prog_wii_btn, prog_wii_bar, prog_wii_circle}) {
            if (p && DeleteProgram) DeleteProgram(p);
        }
        if (gl_ctx && GL_DeleteContext) GL_DeleteContext(gl_ctx);
        if (window && DestroyWindow) DestroyWindow(window);
        if (Quit) Quit();
        sdl.close();
    }

    void submit_quad(GLuint prog, float x, float y, float w, float h, float r, float g, float b, float a, int dw,
                     int dh) {
        const float v[] = {
            x,     y,     0, 0, r, g, b, a,
            x + w, y,     1, 0, r, g, b, a,
            x + w, y + h, 1, 1, r, g, b, a,
            x,     y,     0, 0, r, g, b, a,
            x + w, y + h, 1, 1, r, g, b, a,
            x,     y + h, 0, 1, r, g, b, a,
        };
        UseProgram(prog);
        Uniform2f(GetUniformLocation(prog, "uRes"), float(dw), float(dh));
        BindVertexArray(vao);
        BindBuffer(GL_ARRAY_BUFFER, vbo);
        BufferSubData(GL_ARRAY_BUFFER, 0, sizeof(v), v);
        DrawArrays(GL_TRIANGLES, 0, 6);
    }

    void draw_quad(float x, float y, float w, float h, GLuint tex, float r, float g, float b, float a, int dw, int dh) {
        UseProgram(prog_tex);
        Uniform1i(GetUniformLocation(prog_tex, "uTex"), 0);
        ActiveTexture(GL_TEXTURE0);
        BindTexture(GL_TEXTURE_2D, tex ? tex : white_tex);
        submit_quad(prog_tex, x, y, w, h, r, g, b, a, dw, dh);
    }

    void draw_wii_panel(float x, float y, float w, float h, float style, int dw, int dh) {
        UseProgram(prog_wii_panel);
        Uniform2f(GetUniformLocation(prog_wii_panel, "uSize"), w, h);
        Uniform1f(GetUniformLocation(prog_wii_panel, "uStyle"), style);
        submit_quad(prog_wii_panel, x, y, w, h, 1, 1, 1, 1, dw, dh);
    }

    void draw_circle(float cx, float cy, float r, float cr, float cg, float cb, float ca, int dw, int dh) {
        submit_quad(prog_wii_circle, cx - r, cy - r, r * 2.0f, r * 2.0f, cr, cg, cb, ca, dw, dh);
    }

    Tex2D load_png(const fs::path& p) {
        Tex2D out{};
        if (p.empty()) return out;
        FILE* fp = std::fopen(p.string().c_str(), "rb");
        if (!fp) return out;
        png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
        png_infop info = png ? png_create_info_struct(png) : nullptr;
        if (!png || !info || setjmp(png_jmpbuf(png))) {
            if (png) png_destroy_read_struct(&png, &info, nullptr);
            std::fclose(fp);
            return out;
        }
        png_init_io(png, fp);
        png_read_info(png, info);
        int w = int(png_get_image_width(png, info));
        int h = int(png_get_image_height(png, info));
        png_byte ct = png_get_color_type(png, info);
        png_byte bd = png_get_bit_depth(png, info);
        if (bd == 16) png_set_strip_16(png);
        if (ct == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
        if (ct == PNG_COLOR_TYPE_GRAY && bd < 8) png_set_expand_gray_1_2_4_to_8(png);
        if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(png);
        if (ct == PNG_COLOR_TYPE_RGB || ct == PNG_COLOR_TYPE_GRAY || ct == PNG_COLOR_TYPE_PALETTE)
            png_set_filler(png, 0xFF, PNG_FILLER_AFTER);
        if (ct == PNG_COLOR_TYPE_GRAY || ct == PNG_COLOR_TYPE_GRAY_ALPHA) png_set_gray_to_rgb(png);
        png_read_update_info(png, info);
        std::vector<uint8_t> rgba(size_t(w) * size_t(h) * 4);
        std::vector<png_bytep> rows(static_cast<size_t>(h));
        for (int y = 0; y < h; ++y) rows[static_cast<size_t>(y)] = rgba.data() + size_t(y) * size_t(w) * 4;
        png_read_image(png, rows.data());
        png_destroy_read_struct(&png, &info, nullptr);
        std::fclose(fp);

        GenTextures(1, &out.id);
        BindTexture(GL_TEXTURE_2D, out.id);
        PixelStorei(GL_UNPACK_ALIGNMENT, 1);
        TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        GenerateMipmap(GL_TEXTURE_2D);
        TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        out.w = w;
        out.h = h;
        return out;
    }

    void save_screenshot_png(const fs::path& p, int dw, int dh) {
        std::vector<uint8_t> rgba(size_t(dw) * size_t(dh) * 4);
        ReadPixels(0, 0, dw, dh, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        FILE* fp = std::fopen(p.string().c_str(), "wb");
        if (!fp) return;
        png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
        png_infop info = png ? png_create_info_struct(png) : nullptr;
        if (!png || !info || setjmp(png_jmpbuf(png))) {
            if (png) png_destroy_write_struct(&png, &info);
            std::fclose(fp);
            return;
        }
        png_init_io(png, fp);
        png_set_IHDR(png, info, png_uint_32(dw), png_uint_32(dh), 8, PNG_COLOR_TYPE_RGBA, PNG_INTERLACE_NONE,
                     PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
        png_write_info(png, info);
        std::vector<png_bytep> rows(static_cast<size_t>(dh));
        for (int y = 0; y < dh; ++y) {
            rows[static_cast<size_t>(y)] = rgba.data() + size_t(dh - 1 - y) * size_t(dw) * 4;
        }
        png_write_image(png, rows.data());
        png_write_end(png, nullptr);
        png_destroy_write_struct(&png, &info);
        std::fclose(fp);
    }
};

// -----------------------------------------------------------------------------
// Dual-Font FreeType Renderer (Latin Bold + Emboldened CJK Fallback)
// -----------------------------------------------------------------------------
struct Glyph {
    GLuint tex = 0;
    int w = 0, h = 0;
    int bx = 0, by = 0;
    int adv = 0;
};

struct FontRenderer {
    FT_Library ft = nullptr;
    FT_Face face_latin = nullptr;
    FT_Face face_cjk = nullptr;
    std::unordered_map<uint64_t, Glyph> cache;

    bool init() {
        if (FT_Init_FreeType(&ft) != 0) return false;
        const char* latin_paths[] = {
#ifdef _WIN32
            "C:\\Windows\\Fonts\\segoeuib.ttf",
            "C:\\Windows\\Fonts\\segoeui.ttf",
            "C:\\Windows\\Fonts\\arialbd.ttf",
            "C:\\Windows\\Fonts\\arial.ttf",
#else
            "/usr/share/fonts/google-noto/NotoSans-Bold.ttf",
            "/usr/share/fonts/noto/NotoSans-Bold.ttf",
            "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
            "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans-Bold.ttf",
            "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
            "/usr/share/fonts/liberation-sans-fonts/LiberationSans-Bold.ttf",
            "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
#endif
        };
        for (const char* p : latin_paths) {
            if (FT_New_Face(ft, p, 0, &face_latin) == 0) break;
        }
        const char* cjk_paths[] = {
#ifdef _WIN32
            "C:\\Windows\\Fonts\\YuGothB.ttc",
            "C:\\Windows\\Fonts\\meiryob.ttc",
            "C:\\Windows\\Fonts\\msgothic.ttc",
#else
            "/usr/share/fonts/google-noto-sans-cjk-vf-fonts/NotoSansCJK-VF.ttc",
            "/usr/share/fonts/noto-cjk/NotoSansCJK-Bold.ttc",
            "/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc",
            "/usr/share/fonts/google-droid-sans-fonts/DroidSansJapanese.ttf",
            "/usr/share/fonts/google-droid-sans-fonts/DroidSansFallbackFull.ttf",
#endif
        };
        for (const char* p : cjk_paths) {
            if (FT_New_Face(ft, p, 0, &face_cjk) == 0) break;
        }
        return face_latin != nullptr || face_cjk != nullptr;
    }

    void shutdown(GlCtx& gl) {
        for (auto& [k, g] : cache) {
            if (g.tex && gl.DeleteTextures) gl.DeleteTextures(1, &g.tex);
        }
        cache.clear();
        if (face_latin) FT_Done_Face(face_latin);
        if (face_cjk) FT_Done_Face(face_cjk);
        if (ft) FT_Done_FreeType(ft);
    }

    const Glyph& get(GlCtx& gl, uint32_t cp, int px) {
        const uint64_t key = (uint64_t(px) << 32) | cp;
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;

        Glyph g{};
        bool use_cjk = false;
        FT_Face f = face_latin;
        if (!f || (cp > 0x2FFFu && face_cjk) || (FT_Get_Char_Index(f, cp) == 0 && face_cjk)) {
            f = face_cjk ? face_cjk : face_latin;
            use_cjk = (f == face_cjk);
        }
        if (f) {
            FT_Set_Pixel_Sizes(f, 0, static_cast<FT_UInt>(px));
            if (FT_Load_Char(f, cp, FT_LOAD_DEFAULT) == 0) {
                if (use_cjk) FT_GlyphSlot_Embolden(f->glyph);
                if (FT_Render_Glyph(f->glyph, FT_RENDER_MODE_NORMAL) == 0) {
                    const FT_Bitmap& bm = f->glyph->bitmap;
                    g.w = static_cast<int>(bm.width);
                    g.h = static_cast<int>(bm.rows);
                    g.bx = f->glyph->bitmap_left;
                    g.by = f->glyph->bitmap_top;
                    g.adv = static_cast<int>(f->glyph->advance.x >> 6);
                    if (g.w > 0 && g.h > 0) {
                        std::vector<uint8_t> rgba(static_cast<size_t>(g.w) * g.h * 4, 255);
                        for (int y = 0; y < g.h; ++y) {
                            for (int x = 0; x < g.w; ++x) {
                                rgba[(y * g.w + x) * 4 + 3] = bm.buffer[y * bm.pitch + x];
                            }
                        }
                        gl.GenTextures(1, &g.tex);
                        gl.BindTexture(GL_TEXTURE_2D, g.tex);
                        gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
                        gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, g.w, g.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
                        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                    }
                }
            }
        }
        return cache.emplace(key, g).first->second;
    }

    float measure(GlCtx& gl, const std::string& s, int px) {
        float w = 0.0f;
        for (size_t i = 0; i < s.size();) {
            uint32_t cp = static_cast<uint8_t>(s[i]);
            if ((cp & 0x80u) == 0) ++i;
            else if ((cp & 0xE0u) == 0xC0u && i + 1 < s.size()) {
                cp = ((cp & 0x1Fu) << 6) | (static_cast<uint8_t>(s[i + 1]) & 0x3Fu);
                i += 2;
            } else if ((cp & 0xF0u) == 0xE0u && i + 2 < s.size()) {
                cp = ((cp & 0x0Fu) << 12) | ((static_cast<uint8_t>(s[i + 1]) & 0x3Fu) << 6) |
                     (static_cast<uint8_t>(s[i + 2]) & 0x3Fu);
                i += 3;
            } else ++i;
            const Glyph& glp = get(gl, cp, px);
            w += float(glp.adv > 0 ? glp.adv : px / 2);
        }
        return w;
    }

    void draw_text_ex(GlCtx& gl, const std::string& s, float x, float y, int px, float r, float g, float b, float a,
                      int dw, int dh, bool outline, float or_, float og, float ob) {
        float cx = x;
        for (size_t i = 0; i < s.size();) {
            uint32_t cp = static_cast<uint8_t>(s[i]);
            if ((cp & 0x80u) == 0) ++i;
            else if ((cp & 0xE0u) == 0xC0u && i + 1 < s.size()) {
                cp = ((cp & 0x1Fu) << 6) | (static_cast<uint8_t>(s[i + 1]) & 0x3Fu);
                i += 2;
            } else if ((cp & 0xF0u) == 0xE0u && i + 2 < s.size()) {
                cp = ((cp & 0x0Fu) << 12) | ((static_cast<uint8_t>(s[i + 1]) & 0x3Fu) << 6) |
                     (static_cast<uint8_t>(s[i + 2]) & 0x3Fu);
                i += 3;
            } else ++i;
            const Glyph& glp = get(gl, cp, px);
            if (glp.tex && glp.w > 0 && glp.h > 0) {
                const float gx = std::floor(cx) + float(glp.bx);
                const float gy = std::floor(y) + float(px - glp.by);
                if (outline) {
                    const float o = std::max(1.5f, px * 0.075f);
                    for (int dy = -1; dy <= 1; ++dy) {
                        for (int dx = -1; dx <= 1; ++dx) {
                            if (dx == 0 && dy == 0) continue;
                            const float sc = (dx != 0 && dy != 0) ? 0.707f : 1.0f;
                            gl.draw_quad(gx + dx * o * sc, gy + dy * o * sc, float(glp.w), float(glp.h), glp.tex,
                                         or_, og, ob, a * 0.82f, dw, dh);
                        }
                    }
                } else {
                    gl.draw_quad(gx + 1.5f, gy + 1.5f, float(glp.w), float(glp.h), glp.tex, 0, 0.04f, 0.12f, a * 0.65f, dw, dh);
                }
                gl.draw_quad(gx, gy, float(glp.w), float(glp.h), glp.tex, r, g, b, a, dw, dh);
            }
            cx += float(glp.adv > 0 ? glp.adv : px / 2);
        }
    }

    void draw_text(GlCtx& gl, const std::string& s, float x, float y, int px, float r, float g, float b, float a, int dw,
                   int dh, bool outline = false) {
        draw_text_ex(gl, s, x, y, px, r, g, b, a, dw, dh, outline, 0.0f, 0.12f, 0.28f);
    }

    void draw_wrapped(GlCtx& gl, const std::string& s, float x, float y, float max_w, int px, float line_h, float r,
                      float g, float b, float a, int dw, int dh, bool centered = false, bool outline = false) {
        std::vector<std::string> lines;
        std::string cur;
        size_t pos = 0;
        while (pos < s.size()) {
            size_t sp = s.find(' ', pos);
            std::string word = (sp == std::string::npos) ? s.substr(pos) : s.substr(pos, sp - pos);
            std::string cand = cur.empty() ? word : (cur + " " + word);
            if (!cur.empty() && measure(gl, cand, px) > max_w) {
                lines.push_back(cur);
                cur = word;
            } else {
                cur = cand;
            }
            if (sp == std::string::npos) break;
            pos = sp + 1;
        }
        if (!cur.empty()) lines.push_back(cur);
        float cy = y;
        for (const auto& ln : lines) {
            float lx = centered ? (x + (max_w - measure(gl, ln, px)) * 0.5f) : x;
            draw_text(gl, ln, lx, cy, px, r, g, b, a, dw, dh, outline);
            cy += line_h;
        }
    }
};

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    bool contains(float px, float py) const { return px >= x && px <= x + w && py >= y && py <= y + h; }
};

void draw_wii_btn(GlCtx& gl, FontRenderer& font, const Rect& rc, const std::string& label, bool selected, bool enabled,
                  int dw, int dh, bool centered = false) {
    gl.UseProgram(gl.prog_wii_btn);
    gl.Uniform2f(gl.GetUniformLocation(gl.prog_wii_btn, "uSize"), rc.w, rc.h);
    gl.Uniform1f(gl.GetUniformLocation(gl.prog_wii_btn, "uState"), !enabled ? 2.0f : (selected ? 1.0f : 0.0f));
    gl.submit_quad(gl.prog_wii_btn, rc.x, rc.y, rc.w, rc.h, 1, 1, 1, 1, dw, dh);

    const int px = 19;
    if (centered) {
        const float tw = font.measure(gl, label, px);
        const float tx = rc.x + (rc.w - tw) * 0.5f;
        const float ty = rc.y + (rc.h - px) * 0.42f;
        if (selected && enabled) {
            font.draw_text_ex(gl, label, tx, ty, px, 1.0f, 1.0f, 1.0f, 1.0f, dw, dh, true, 0.04f, 0.48f, 0.72f);
        } else {
            const float a = enabled ? 0.96f : 0.45f;
            font.draw_text(gl, label, tx, ty, px, 0.78f, 0.95f, 1.0f, a, dw, dh, false);
        }
    } else {
        const float bar_h = rc.h * 0.52f;
        const float bx = rc.x + 18.0f;
        const float by = rc.y + (rc.h - bar_h) * 0.5f;
        if (selected && enabled) {
            gl.draw_quad(bx, by, 4.0f, bar_h, 0, 1.0f, 1.0f, 1.0f, 1.0f, dw, dh);
            font.draw_text_ex(gl, label, bx + 14.0f, rc.y + (rc.h - px) * 0.42f, px, 1.0f, 1.0f, 1.0f, 1.0f, dw, dh,
                              true, 0.04f, 0.48f, 0.72f);
        } else {
            const float a = enabled ? 0.92f : 0.40f;
            gl.draw_quad(bx, by, 4.0f, bar_h, 0, 0.42f, 0.88f, 1.0f, a, dw, dh);
            font.draw_text(gl, label, bx + 14.0f, rc.y + (rc.h - px) * 0.42f, px, 0.80f, 0.96f, 1.0f, a, dw, dh, false);
        }
    }
}

void draw_wii_prompt(GlCtx& gl, FontRenderer& font, float x, float y, const std::string& glyph, const std::string& txt,
                     int dw, int dh) {
    const float gw = font.measure(gl, glyph, 13);
    if (glyph.size() > 1) {
        const float pw = std::max(34.0f, gw + 14.0f);
        gl.UseProgram(gl.prog_wii_btn);
        gl.Uniform2f(gl.GetUniformLocation(gl.prog_wii_btn, "uSize"), pw, 24.0f);
        gl.Uniform1f(gl.GetUniformLocation(gl.prog_wii_btn, "uState"), 0.0f);
        gl.submit_quad(gl.prog_wii_btn, x, y, pw, 24.0f, 1, 1, 1, 1, dw, dh);
        font.draw_text(gl, glyph, x + (pw - gw) * 0.5f, y + 5.0f, 13, 0.96f, 0.99f, 1.0f, 1.0f, dw, dh);
        font.draw_text(gl, txt, x + pw + 8.0f, y + 2.0f, 18, 0.96f, 0.99f, 1.0f, 1.0f, dw, dh);
    } else {
        gl.draw_circle(x + 13.0f, y + 12.0f, 12.0f, 0.95f, 0.98f, 1.0f, 0.95f, dw, dh);
        gl.draw_circle(x + 13.0f, y + 12.0f, 9.5f, 0.05f, 0.16f, 0.30f, 0.96f, dw, dh);
        font.draw_text(gl, glyph, x + 13.0f - gw * 0.5f, y + 5.0f, 13, 0.96f, 0.99f, 1.0f, 1.0f, dw, dh);
        font.draw_text(gl, txt, x + 32.0f, y + 2.0f, 18, 0.96f, 0.99f, 1.0f, 1.0f, dw, dh);
    }
}

}  // namespace

bool run(const std::string& target_data_dir) {
    const char* snap_dir = std::getenv("SWA_INSTALLER_SNAPSHOT");
    const bool snapshot_mode = (snap_dir && snap_dir[0] != '\0');

    GlCtx gl;
    if (!gl.init(snapshot_mode)) {
        std::cerr << "[Installer] SDL2/OpenGL init failed\n";
        return false;
    }
    FontRenderer font;
    font.init();

    Tex2D tex_sonic = gl.load_png(find_asset("sonic.png"));
    Tex2D tex_werehog = gl.load_png(find_asset("werehog.png"));
    Tex2D tex_tails = gl.load_png(find_asset("tails.png"));
    Tex2D tex_chip = gl.load_png(find_asset("chip.png"));

    int step = 0;
    int lang = kLangFr;
    int cursor = 0;
    bool show_help = false;
    fs::path selected_disc;
    DiscCheck disc_info;
    std::string status_error;

    std::atomic<bool> worker_running{false};
    std::atomic<bool> worker_cancel{false};
    std::atomic<bool> worker_done{false};
    std::atomic<bool> worker_ok{false};
    std::atomic<float> worker_progress{0.0f};
    std::mutex msg_mtx;
    std::string worker_phase;
    std::string worker_err;
    std::thread worker_thread;

    const fs::path nodtool_path = find_nodtool();

    auto start_install = [&]() {
        if (worker_running.load()) return;
        const L10n& t = kL10n[lang];
        worker_cancel.store(false);
        worker_done.store(false);
        worker_ok.store(false);
        worker_progress.store(0.03f);
        {
            std::lock_guard lk(msg_mtx);
            worker_phase = t.phase_prep;
            worker_err.clear();
        }
        worker_running.store(true);
        step = 4;

        worker_thread = std::thread([&, t]() {
            auto set_phase = [&](const std::string& s, float p) {
                std::lock_guard lk(msg_mtx);
                worker_phase = s;
                worker_progress.store(p);
            };
            auto fail = [&](const std::string& err) {
                std::lock_guard lk(msg_mtx);
                worker_err = err;
                worker_ok.store(false);
                worker_done.store(true);
                worker_running.store(false);
            };

            if (nodtool_path.empty()) { fail(t.err_nodtool); return; }

            std::error_code ec;
            const fs::path target_dir = fs::absolute(fs::path(target_data_dir), ec);
            const fs::path parent_dir = target_dir.parent_path();
            fs::create_directories(parent_dir, ec);

            fs::path iso_to_extract = selected_disc;
            fs::path temp_iso;
            const fs::path temp_extract = parent_dir / "_swa_extract_tmp";
            fs::remove_all(temp_extract, ec);

            if (disc_info.kind == DiscKind::Rvz) {
                temp_iso = parent_dir / "_swa_temp_convert.iso";
                fs::remove(temp_iso, ec);
                set_phase(t.phase_rvz, 0.06f);
                int rc = run_tool_monitored(
                    {nodtool_path.string(), "convert", selected_disc.string(), temp_iso.string()},
                    worker_cancel, [&]() {
                        std::error_code sz_ec;
                        uint64_t sz = fs::file_size(temp_iso, sz_ec);
                        if (!sz_ec) {
                            float frac = std::min(1.0f, float(sz) / 4699979776.0f);
                            worker_progress.store(0.06f + frac * 0.39f);
                        }
                    });
                if (rc == -2) { fs::remove(temp_iso, ec); fail(t.err_cancelled); return; }
                if (rc != 0 || !fs::is_regular_file(temp_iso, ec)) {
                    fs::remove(temp_iso, ec);
                    fail(t.err_rvz_fail);
                    return;
                }
                iso_to_extract = temp_iso;
            }

            const float extract_base = (disc_info.kind == DiscKind::Rvz) ? 0.46f : 0.08f;
            const float extract_span = (disc_info.kind == DiscKind::Rvz) ? 0.38f : 0.76f;
            set_phase(t.phase_extract, extract_base);
            int rc = run_tool_monitored(
                {nodtool_path.string(), "extract", iso_to_extract.string(), temp_extract.string()},
                worker_cancel, [&]() {
                    float cur = worker_progress.load();
                    float cap = extract_base + extract_span * 0.94f;
                    if (cur < cap) worker_progress.store(std::min(cap, cur + 0.004f));
                });
            if (!temp_iso.empty()) fs::remove(temp_iso, ec);
            if (rc == -2) { fs::remove_all(temp_extract, ec); fail(t.err_cancelled); return; }
            if (rc != 0) { fs::remove_all(temp_extract, ec); fail(t.err_extract_fail); return; }

            fs::path src_data = temp_extract / "DATA";
            if (!fs::is_directory(src_data, ec)) {
                if (fs::is_regular_file(temp_extract / "sys" / "main.dol", ec)) src_data = temp_extract;
                else { fs::remove_all(temp_extract, ec); fail(t.err_no_data); return; }
            }

            set_phase(t.phase_verify, 0.88f);
            if (sha256_file(src_data / "sys" / "main.dol") != kExpectedDolSha256 ||
                sha256_file(src_data / "files" / "moduleA.rso") != kExpectedRsoSha256) {
                fs::remove_all(temp_extract, ec);
                fail(t.err_sha);
                return;
            }

            set_phase(t.phase_final, 0.96f);
            fs::remove_all(target_dir, ec);
            fs::rename(src_data, target_dir, ec);
            if (ec) fs::copy(src_data, target_dir, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
            fs::remove_all(temp_extract, ec);
            if (!is_game_installed(target_dir.string())) { fail(t.err_copy); return; }

            set_phase(t.done_title, 1.0f);
            worker_ok.store(true);
            worker_done.store(true);
            worker_running.store(false);
        });
    };

    auto make_buttons = [&](int dw, int dh, int s) -> std::vector<std::pair<Rect, int>> {
        const float px = dw * 0.38f, py = dh * 0.21f, pw = dw * 0.56f, ph = dh * 0.53f;
        const float tx = px + 28.0f;
        std::vector<std::pair<Rect, int>> b;
        if (s == 0) {
            const float mw = dw * 0.62f, my = dh * 0.22f, mh = dh * 0.54f;
            const float mx = (dw - mw) * 0.5f;
            b.push_back({{mx + mw - 420, my + mh - 64, 190, 42}, 0});
            b.push_back({{mx + mw - 214, my + mh - 64, 180, 42}, 1});
        } else if (s == 1) {
            const float bw = (pw - 76.0f) * 0.5f, bh = 44.0f, gx = 20.0f, gy = 12.0f;
            const float sy = py + 84.0f;
            b.push_back({{tx, sy, bw, bh}, kLangEn});
            b.push_back({{tx + bw + gx, sy, bw, bh}, kLangJa});
            b.push_back({{tx, sy + bh + gy, bw, bh}, kLangDe});
            b.push_back({{tx + bw + gx, sy + bh + gy, bw, bh}, kLangIt});
            b.push_back({{tx, sy + (bh + gy) * 2, bw, bh}, kLangFr});
            b.push_back({{tx + bw + gx, sy + (bh + gy) * 2, bw, bh}, kLangEs});
            b.push_back({{px + pw - 210, py + ph - 58, 182, 42}, 99});
        } else if (s == 2) {
            const float by = py + ph - 60.0f;
            b.push_back({{tx, by, 230, 42}, 0});
            b.push_back({{tx + 242, by, 50, 42}, 1});
            b.push_back({{px + pw - 344, by, 150, 42}, 2});
            b.push_back({{px + pw - 182, by, 154, 42}, 3});
        } else if (s == 3) {
            const float by = py + ph - 60.0f;
            b.push_back({{px + pw - 388, by, 164, 44}, 0});
            b.push_back({{px + pw - 212, by, 184, 44}, 1});
        } else if (s == 5) {
            b.push_back({{px + pw - 278, py + ph - 62, 250, 46}, 0});
        }
        return b;
    };

    auto render_frame = [&](int dw, int dh, float t_sec, float disp_prog,
                            const std::vector<std::pair<Rect, int>>& buttons, int cur_idx) {
        const L10n& tr = kL10n[lang];

        gl.Viewport(0, 0, dw, dh);
        gl.Enable(GL_BLEND);
        gl.BlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        gl.ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        gl.Clear(GL_COLOR_BUFFER_BIT);

        gl.UseProgram(gl.prog_wii_bg);
        gl.Uniform1f(gl.GetUniformLocation(gl.prog_wii_bg, "uTime"), t_sec);
        gl.submit_quad(gl.prog_wii_bg, 0, 0, float(dw), float(dh), 1, 1, 1, 1, dw, dh);

        const std::string hdr = (step == 4) ? tr.header_installing : tr.header_installer;
        const int hpx = 30;
        const float hw = font.measure(gl, hdr, hpx);
        const float hx = (dw - hw) * 0.5f;
        const float hy = dh * 0.036f;
        gl.draw_quad(hx - 20, hy + 4, 6, 26, 0, 0.92f, 0.99f, 1.0f, 1.0f, dw, dh);
        gl.draw_quad(hx - 18, hy + 6, 2, 22, 0, 0.12f, 0.68f, 0.96f, 1.0f, dw, dh);
        gl.draw_quad(hx + hw + 14, hy + 4, 6, 26, 0, 0.92f, 0.99f, 1.0f, 1.0f, dw, dh);
        gl.draw_quad(hx + hw + 16, hy + 6, 2, 22, 0, 0.12f, 0.68f, 0.96f, 1.0f, dw, dh);
        font.draw_text_ex(gl, hdr, hx, hy, hpx, 1.0f, 1.0f, 1.0f, 1.0f, dw, dh, true, 0.04f, 0.44f, 0.78f);

        const float bbw = 166.0f, bbh = 28.0f, bbx = dw - bbw - 20.0f, bby = 18.0f;
        gl.UseProgram(gl.prog_wii_btn);
        gl.Uniform2f(gl.GetUniformLocation(gl.prog_wii_btn, "uSize"), bbw, bbh);
        gl.Uniform1f(gl.GetUniformLocation(gl.prog_wii_btn, "uState"), 0.0f);
        gl.submit_quad(gl.prog_wii_btn, bbx, bby, bbw, bbh, 1, 1, 1, 1, dw, dh);
        float dot_a = 0.60f + 0.40f * std::sin(t_sec * 4.0f);
        gl.draw_circle(bbx + 16, bby + bbh * 0.5f, 4.5f, 1.0f, 0.72f, 0.16f, dot_a, dw, dh);
        font.draw_text(gl, tr.beta_badge, bbx + 28, bby + 5, 14, 1.0f, 0.88f, 0.45f, 1.0f, dw, dh);

        if (step == 0) {
            const float mw = dw * 0.62f, mh = dh * 0.54f;
            const float mx = (dw - mw) * 0.5f, my = dh * 0.22f;
            gl.draw_wii_panel(mx, my, mw, mh, 1.0f, dw, dh);
            gl.draw_circle(mx + 28, my + 24, 13.0f, 0.96f, 0.98f, 1.0f, 1.0f, dw, dh);
            gl.draw_circle(mx + 28, my + 24, 10.5f, 0.88f, 0.12f, 0.14f, 1.0f, dw, dh);
            font.draw_text(gl, "!", mx + 24.5f, my + 14.0f, 18, 1, 1, 1, 1, dw, dh);
            font.draw_text_ex(gl, tr.attention_tab, mx + 48, my + 12, 22, 1.0f, 0.18f, 0.18f, 1.0f, dw, dh, true, 1.0f,
                              1.0f, 1.0f);

            font.draw_wrapped(gl, tr.beta_l1, mx + 44, my + 86, mw - 88, 21, 30.0f, 1.0f, 1.0f, 1.0f, 1.0f, dw, dh,
                              true);
            font.draw_wrapped(gl, tr.beta_l2, mx + 44, my + 158, mw - 88, 20, 28.0f, 0.92f, 0.97f, 1.0f, 1.0f, dw, dh,
                              true);
            font.draw_wrapped(gl, tr.beta_l3, mx + 44, my + 226, mw - 88, 18, 26.0f, 0.68f, 0.95f, 1.0f, 1.0f, dw, dh,
                              true);
        } else {
            const Tex2D* ch = &tex_sonic;
            if (step == 1) ch = &tex_sonic;
            else if (step == 2 || step == 5) ch = &tex_werehog;
            else if (step == 3) ch = &tex_tails;
            else if (step == 4) ch = &tex_chip;

            if (ch->id && ch->h > 0) {
                const float target_h = dh * 0.63f;
                const float target_w = target_h * (float(ch->w) / float(ch->h));
                const float cx = dw * 0.21f - target_w * 0.5f;
                const float bob = (step == 4) ? std::sin(t_sec * 2.5f) * 5.0f : 0.0f;
                const float cy = dh * 0.49f - target_h * 0.49f + bob;
                gl.draw_quad(cx, cy, target_w, target_h, ch->id, 1, 1, 1, 1.0f, dw, dh);
            }

            const float px = dw * 0.38f, py = dh * 0.21f, pw = dw * 0.56f, ph = dh * 0.53f;
            gl.draw_wii_panel(px, py, pw, ph, 0.0f, dw, dh);

            const float tx = px + 28.0f;
            const float tw = pw - 56.0f;
            std::string sub_title;
            if (step == 1) sub_title = tr.lang_prompt;
            else if (step == 2) sub_title = "Sonic Unleashed Wii (PAL - RSVP8P)";
            else if (step == 3) sub_title = tr.btn_install;
            else if (step == 4) sub_title = tr.header_installing;
            else if (step == 5) sub_title = tr.done_title;

            gl.draw_quad(tx, py + 24, 6, 22, 0, 0.45f, 0.88f, 1.0f, 0.95f, dw, dh);
            font.draw_text(gl, sub_title, tx + 16, py + 22, 22, 0.96f, 0.99f, 1.0f, 1.0f, dw, dh);
            gl.draw_quad(tx, py + 56, tw, 1.8f, 0, 0.24f, 0.82f, 1.0f, 0.85f, dw, dh);

            if (step == 2) {
                font.draw_wrapped(gl, tr.src_prompt, tx, py + 74, tw, 19, 26.0f, 0.95f, 0.98f, 1.0f, 1.0f, dw, dh);
                font.draw_wrapped(gl, tr.src_sub, tx, py + 130, tw, 16, 22.0f, 0.55f, 0.90f, 1.0f, 1.0f, dw, dh);
                gl.UseProgram(gl.prog_wii_btn);
                gl.Uniform2f(gl.GetUniformLocation(gl.prog_wii_btn, "uSize"), tw, 44.0f);
                gl.Uniform1f(gl.GetUniformLocation(gl.prog_wii_btn, "uState"), 0.0f);
                gl.submit_quad(gl.prog_wii_btn, tx, py + 168, tw, 44.0f, 1, 1, 1, 1, dw, dh);
                const std::string file_txt = selected_disc.empty() ? tr.src_none : selected_disc.filename().string();
                font.draw_text(gl, file_txt, tx + 16, py + 179, 16, 0.94f, 0.98f, 1.0f, 1.0f, dw, dh);
                if (!status_error.empty()) {
                    font.draw_wrapped(gl, status_error, tx, py + 224, tw, 16, 22.0f, 1.0f, 0.38f, 0.38f, 1.0f, dw, dh);
                } else if (disc_info.kind == DiscKind::Iso) {
                    font.draw_text(gl, tr.src_valid_iso, tx, py + 228, 16, 0.38f, 0.98f, 0.62f, 1.0f, dw, dh);
                } else if (disc_info.kind == DiscKind::Rvz) {
                    font.draw_text(gl, tr.src_valid_rvz, tx, py + 228, 16, 0.38f, 0.98f, 0.62f, 1.0f, dw, dh);
                }
            } else if (step == 3) {
                std::error_code ec;
                auto sp = fs::space(fs::current_path(), ec);
                const double free_gb = double(sp.available) / (1024.0 * 1024.0 * 1024.0);
                const double req_gb = (disc_info.kind == DiscKind::Rvz) ? 9.0 : 4.5;
                font.draw_wrapped(gl, tr.confirm_l1, tx, py + 78, tw, 19, 26.0f, 0.96f, 0.99f, 1.0f, 1.0f, dw, dh);
                font.draw_text(gl, std::string(tr.confirm_l2) + " " + target_data_dir, tx, py + 138, 17, 0.58f, 0.92f,
                               1.0f, 1.0f, dw, dh);
                char b1[96], b2[96];
                std::snprintf(b1, sizeof(b1), "%s %.2f GiB", tr.confirm_req, req_gb);
                std::snprintf(b2, sizeof(b2), "%s %.2f GiB", tr.confirm_avail, free_gb);
                font.draw_text(gl, b1, tx, py + 180, 19, 1.0f, 0.94f, 0.70f, 1.0f, dw, dh);
                font.draw_text(gl, b2, tx, py + 214, 19, 0.42f, 0.98f, 0.68f, 1.0f, dw, dh);
                if (disc_info.kind == DiscKind::Rvz) {
                    font.draw_wrapped(gl, tr.confirm_rvz_note, tx, py + 252, tw, 15, 20.0f, 1.0f, 0.84f, 0.36f, 1.0f,
                                      dw, dh);
                }
            } else if (step == 4) {
                std::string phase;
                {
                    std::lock_guard lk(msg_mtx);
                    phase = worker_phase;
                }
                font.draw_wrapped(gl, tr.install_wait, tx, py + 84, tw, 20, 28.0f, 0.96f, 0.99f, 1.0f, 1.0f, dw, dh);
                font.draw_text(gl, phase, tx, py + 170, 17, 0.58f, 0.92f, 1.0f, 1.0f, dw, dh);
                const float bx = tx, by = py + ph - 66.0f, bw = tw, bh = 24.0f;
                gl.UseProgram(gl.prog_wii_bar);
                gl.Uniform1f(gl.GetUniformLocation(gl.prog_wii_bar, "uProg"), disp_prog);
                gl.Uniform1f(gl.GetUniformLocation(gl.prog_wii_bar, "uTime"), t_sec);
                gl.Uniform2f(gl.GetUniformLocation(gl.prog_wii_bar, "uSize"), bw, bh);
                gl.submit_quad(gl.prog_wii_bar, bx, by, bw, bh, 1, 1, 1, 1, dw, dh);
                char pct[16];
                std::snprintf(pct, sizeof(pct), "%d%%", int(std::round(disp_prog * 100.0f)));
                font.draw_text(gl, pct, bx + bw - 50, by - 28, 18, 0.92f, 0.99f, 1.0f, 1.0f, dw, dh);
            } else if (step == 5) {
                font.draw_text(gl, tr.done_sub, tx, py + 84, 20, 0.96f, 0.99f, 1.0f, 1.0f, dw, dh);
                font.draw_wrapped(gl, tr.done_credits, tx, py + 132, tw, 18, 26.0f, 0.60f, 0.94f, 1.0f, 1.0f, dw, dh);
                font.draw_wrapped(gl, tr.done_controls, tx, py + 206, tw, 17, 24.0f, 0.86f, 0.96f, 1.0f, 1.0f, dw, dh);
            }
        }

        for (size_t i = 0; i < buttons.size(); ++i) {
            const auto& [rc, id] = buttons[i];
            std::string label;
            bool enabled = true;
            bool centered = true;
            if (step == 0) {
                label = (id == 0) ? tr.btn_continue : tr.btn_quit;
            } else if (step == 1) {
                static const char* kLangNames[kLangTotal] = {"English", "日本語", "Deutsch",
                                                             "Italiano", "Français", "Español"};
                if (id < kLangTotal) { label = kLangNames[id]; centered = false; }
                else label = tr.btn_next;
            } else if (step == 2) {
                if (id == 0) label = tr.btn_pick_disc;
                else if (id == 1) label = tr.btn_help;
                else if (id == 2) label = tr.btn_back;
                else { label = tr.btn_next; enabled = (disc_info.kind != DiscKind::Invalid); }
            } else if (step == 3) {
                label = (id == 0) ? tr.btn_back : tr.btn_install;
            } else if (step == 5) {
                label = tr.btn_launch;
            }
            draw_wii_btn(gl, font, rc, label, int(i) == cur_idx, enabled, dw, dh, centered);
        }

        const float fy = dh * 0.905f;
        if (step == 4) {
            draw_wii_prompt(gl, font, dw * 0.44f, fy, "Esc", tr.hint_cancel, dw, dh);
        } else if (step == 5) {
            draw_wii_prompt(gl, font, dw * 0.36f, fy, "A", tr.hint_accept, dw, dh);
            draw_wii_prompt(gl, font, dw * 0.54f, fy, "Esc", tr.hint_quit, dw, dh);
        } else {
            draw_wii_prompt(gl, font, dw * 0.30f, fy, "+", tr.hint_choose, dw, dh);
            draw_wii_prompt(gl, font, dw * 0.45f, fy, "A", tr.hint_accept, dw, dh);
            draw_wii_prompt(gl, font, dw * 0.61f, fy, "Esc", (step == 0 || step == 1) ? tr.hint_quit : tr.hint_back,
                            dw, dh);
        }
        font.draw_text(gl, "v0.1.0-beta", float(dw) - 108, float(dh) - 24, 13, 0.55f, 0.78f, 0.94f, 0.85f, dw, dh);

        if (show_help) {
            gl.draw_quad(0, 0, float(dw), float(dh), 0, 0, 0, 0, 0.68f, dw, dh);
            const float mw = dw * 0.56f, mh = dh * 0.52f;
            const float mx = (dw - mw) * 0.5f, my = (dh - mh) * 0.5f;
            gl.draw_wii_panel(mx, my, mw, mh, 1.0f, dw, dh);
            gl.draw_circle(mx + 28, my + 24, 13.0f, 0.96f, 0.98f, 1.0f, 1.0f, dw, dh);
            gl.draw_circle(mx + 28, my + 24, 10.5f, 0.08f, 0.54f, 0.92f, 1.0f, dw, dh);
            font.draw_text(gl, "?", mx + 23.0f, my + 14.0f, 18, 1, 1, 1, 1, dw, dh);
            font.draw_text_ex(gl, tr.help_tab, mx + 48, my + 12, 22, 0.98f, 0.99f, 1.0f, 1.0f, dw, dh, true, 0.04f,
                              0.32f, 0.72f);

            font.draw_wrapped(gl, tr.help_l1, mx + 40, my + 82, mw - 80, 19, 27.0f, 1, 1, 1, 1, dw, dh, true);
            font.draw_wrapped(gl, tr.help_l2, mx + 40, my + 158, mw - 80, 19, 27.0f, 0.92f, 0.97f, 1, 1, dw, dh, true);
            font.draw_wrapped(gl, tr.help_l3, mx + 40, my + 226, mw - 80, 19, 27.0f, 0.92f, 0.97f, 1, 1, dw, dh, true);
            font.draw_wrapped(gl, tr.help_close, mx + 40, my + mh - 50, mw - 80, 16, 22.0f, 0.72f, 0.95f, 1, 1, dw, dh,
                              true);
        }
    };

    if (snapshot_mode) {
        std::error_code ec;
        fs::create_directories(snap_dir, ec);
        const int dw = 1280, dh = 720;
        const std::pair<int, const char*> shots[] = {
            {0, "step0_beta.png"}, {1, "step1_lang.png"}, {2, "step2_source.png"},
            {3, "step3_confirm.png"}, {4, "step4_progress.png"}, {5, "step5_done.png"},
        };
        for (auto [s, fname] : shots) {
            step = s;
            show_help = false;
            if (s == 4) {
                std::lock_guard lk(msg_mtx);
                worker_phase = kL10n[lang].phase_rvz;
            }
            auto btns = make_buttons(dw, dh, s);
            render_frame(dw, dh, 1.5f, 0.42f, btns, 0);
            gl.save_screenshot_png(fs::path(snap_dir) / fname, dw, dh);
        }
        step = 2;
        show_help = true;
        render_frame(dw, dh, 1.5f, 0.0f, make_buttons(dw, dh, 2), 0);
        gl.save_screenshot_png(fs::path(snap_dir) / "step2_help.png", dw, dh);
        font.shutdown(gl);
        gl.shutdown();
        return false;
    }

    bool running = true;
    bool launch_game = false;
    float mx = 0, my = 0;
    float smooth_prog = 0.0f;
    const auto t0 = std::chrono::steady_clock::now();

    while (running) {
        if (worker_done.load() && step == 4) {
            if (worker_thread.joinable()) worker_thread.join();
            if (worker_ok.load()) {
                step = 5;
                cursor = 0;
            } else {
                std::lock_guard lk(msg_mtx);
                status_error = worker_err;
                step = 2;
                cursor = 0;
            }
        }

        int dw = 1280, dh = 720;
        gl.GL_GetDrawableSize(gl.window, &dw, &dh);
        if (dw < 640) dw = 640;
        if (dh < 480) dh = 480;

        auto buttons = make_buttons(dw, dh, step);

        auto trigger_btn = [&](int id) {
            if (show_help) { show_help = false; return; }
            if (step == 0) {
                if (id == 0) { step = 1; cursor = lang; }
                else running = false;
            } else if (step == 1) {
                if (id < kLangTotal) {
                    lang = id;
                    swa::ui::note_game_language(to_game_lang_byte(lang));
                } else {
                    step = 2;
                    cursor = 0;
                }
            } else if (step == 2) {
                if (id == 0) {
                    std::string p = open_file_dialog();
                    if (!p.empty()) {
                        selected_disc = fs::path(p);
                        disc_info = validate_disc_file(selected_disc, kL10n[lang]);
                        status_error = disc_info.error;
                    }
                } else if (id == 1) {
                    show_help = true;
                } else if (id == 2) {
                    step = 1;
                    cursor = 0;
                } else if (id == 3 && disc_info.kind != DiscKind::Invalid) {
                    step = 3;
                    cursor = 1;
                }
            } else if (step == 3) {
                if (id == 0) { step = 2; cursor = 0; }
                else if (id == 1) start_install();
            } else if (step == 5) {
                launch_game = true;
                running = false;
            }
        };

        alignas(16) uint8_t ev[64]{};
        while (gl.PollEvent(ev)) {
            uint32_t type = *reinterpret_cast<const uint32_t*>(ev);
            if (type == kSdlQuit) {
                worker_cancel.store(true);
                running = false;
            } else if (type == kSdlMouseMotion) {
                mx = float(*reinterpret_cast<const int32_t*>(ev + 20));
                my = float(*reinterpret_cast<const int32_t*>(ev + 24));
                for (size_t i = 0; i < buttons.size(); ++i) {
                    if (buttons[i].first.contains(mx, my)) cursor = int(i);
                }
            } else if (type == kSdlMouseDown) {
                mx = float(*reinterpret_cast<const int32_t*>(ev + 20));
                my = float(*reinterpret_cast<const int32_t*>(ev + 24));
                if (show_help) show_help = false;
                else {
                    for (const auto& b : buttons) {
                        if (b.first.contains(mx, my)) { trigger_btn(b.second); break; }
                    }
                }
            } else if (type == kSdlKeyDown) {
                int sc = *reinterpret_cast<const int32_t*>(ev + 16);
                if (sc == kScanEscape) {
                    if (show_help) show_help = false;
                    else if (step == 4) worker_cancel.store(true);
                    else if (step > 0 && step < 4) { --step; cursor = 0; }
                    else running = false;
                } else if (sc == kScanDown || sc == kScanRight) {
                    if (!buttons.empty()) cursor = (cursor + 1) % int(buttons.size());
                } else if (sc == kScanUp || sc == kScanLeft) {
                    if (!buttons.empty()) cursor = (cursor + int(buttons.size()) - 1) % int(buttons.size());
                } else if (sc == kScanReturn) {
                    if (!buttons.empty()) trigger_btn(buttons[cursor].second);
                }
            } else if (type == kSdlDropFile && step == 2) {
                char* dropped = *reinterpret_cast<char**>(ev + 16);
                if (dropped) {
                    selected_disc = fs::path(dropped);
                    disc_info = validate_disc_file(selected_disc, kL10n[lang]);
                    status_error = disc_info.error;
                    if (gl.Free) gl.Free(dropped);
                }
            }
        }

        const float t_sec = std::chrono::duration<float>(std::chrono::steady_clock::now() - t0).count();
        smooth_prog += (worker_progress.load() - smooth_prog) * 0.12f;
        render_frame(dw, dh, t_sec, smooth_prog, buttons, cursor);
        gl.GL_SwapWindow(gl.window);
    }

    worker_cancel.store(true);
    if (worker_thread.joinable()) worker_thread.join();
    for (Tex2D* t : {&tex_sonic, &tex_werehog, &tex_tails, &tex_chip}) {
        if (t->id && gl.DeleteTextures) gl.DeleteTextures(1, &t->id);
    }
    font.shutdown(gl);
    gl.shutdown();
    return launch_game;
}

}  // namespace swa::installer
