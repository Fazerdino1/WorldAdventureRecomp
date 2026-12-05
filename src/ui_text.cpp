#include "ui_text.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string_view>
#include <unordered_map>

namespace swa::ui {

namespace {

struct Entry {
    const char* t[kLangCount];  // ja, en, fr, de, es, it
};

// Labels and value names of gfx_config.cpp, menu texts. The game's own wording is followed where it has
// one (On / Off: the Rumble sub-window; "Settings" rows).
const Entry kTable[] = {
    {{"グラフィック設定", "Graphics Settings", "Paramètres graphiques", "Grafikeinstellungen", "Ajustes gráficos",
      "Impostazioni grafiche"}},
    {{"GX再現", "GX Fidelity", "Fidélité GX", "GX-Treue", "Fidelidad GX", "Fedeltà GX"}},
    {{"HD", "HD", "HD", "HD", "HD", "HD"}},
    {{"ポストエフェクト", "Post-Processing", "Post-traitement", "Nachbearbeitung", "Posprocesado", "Post-elaborazione"}},
    // values
    {{"オフ", "Off", "Non", "Aus", "No", "No"}},
    {{"オン", "On", "Oui", "An", "Sí", "Sì"}},
    {{"ゲーム", "Game", "Jeu", "Spiel", "Juego", "Gioco"}},
    {{"ゲーム+生成", "Game + Generated", "Jeu + générés", "Spiel + erzeugt", "Juego + generados", "Gioco + generati"}},
    {{"オン(反転)", "On (flipped)", "Oui (inversé)", "An (umgekehrt)", "Sí (invertido)", "Sì (invertito)"}},
    {{"深度クランプ", "Depth Clamp", "Limiter la profondeur", "Tiefe begrenzen", "Limitar profundidad",
      "Limita profondità"}},
    {{"クリップ", "Clip", "Couper", "Abschneiden", "Recortar", "Taglia"}},
    // GX fidelity
    {{"フォグ", "Fog", "Brouillard", "Nebel", "Niebla", "Nebbia"}},
    {{"ゲームが描画する距離フォグ。", "Distance fog drawn by the game.", "Brouillard de distance dessiné par le jeu.",
      "Entfernungsnebel des Spiels.", "Niebla de distancia dibujada por el juego.",
      "Nebbia di distanza disegnata dal gioco."}},
    {{"ライン・ポイント", "Lines & Points", "Lignes et points", "Linien und Punkte", "Líneas y puntos", "Linee e punti"}},
    {{"ラインとポイントのエフェクト(軌跡・火花)を描画します。", "Draws the game's line and point effects (trails, sparks).",
      "Affiche les effets en lignes et en points (traînées, étincelles).",
      "Zeichnet Linien- und Punkteffekte (Spuren, Funken).", "Dibuja los efectos de líneas y puntos (estelas, chispas).",
      "Disegna gli effetti di linee e punti (scie, scintille)."}},
    {{"ミップマップ", "Mipmaps", "Mipmaps", "Mipmaps", "Mipmaps", "Mipmap"}},
    {{"ゲーム:テクスチャ付属のミップマップ。生成:ないテクスチャにも作成します。",
      "Game: mip levels stored with the textures. Generated: also for textures without.",
      "Jeu : niveaux fournis avec les textures. Générés : aussi pour les textures qui n'en ont pas.",
      "Spiel: Mip-Stufen der Texturen. Erzeugt: auch für Texturen ohne.",
      "Juego: niveles incluidos en las texturas. Generados: también para las que no los tienen.",
      "Gioco: livelli inclusi nelle texture. Generati: anche per quelle che non li hanno."}},
    {{"インダイレクトテクスチャ", "Indirect Textures", "Textures indirectes", "Indirekte Texturen", "Texturas indirectas",
      "Texture indirette"}},
    {{"水面・陽炎・ガラスの歪み効果。", "Distortion of water, heat haze and glass.",
      "Distorsion de l'eau, de la brume de chaleur et du verre.", "Verzerrung von Wasser, Hitzeflimmern und Glas.",
      "Distorsión del agua, la calima y el cristal.", "Distorsione di acqua, foschia da calore e vetro."}},
    {{"カリング", "Face Culling", "Élimination des faces", "Flächen-Culling", "Descarte de caras", "Culling delle facce"}},
    {{"実験的:モデルの裏面を描画しません。", "Experimental: hides the back faces of models.",
      "Expérimental : masque les faces arrière des modèles.", "Experimentell: blendet Rückseiten von Modellen aus.",
      "Experimental: oculta las caras traseras de los modelos.",
      "Sperimentale: nasconde le facce posteriori dei modelli."}},
    {{"ニアクリップ", "Near Plane", "Plan proche", "Nahebene", "Plano cercano", "Piano vicino"}},
    {{"クリップ:Wiiと同じくカメラ手前の形状を切り取ります。",
      "Clip removes geometry in front of the camera's near plane, as the Wii does.",
      "Couper : retire la géométrie devant le plan proche de la caméra, comme la Wii.",
      "Abschneiden: entfernt Geometrie vor der Nahebene der Kamera, wie die Wii.",
      "Recortar: elimina la geometría delante del plano cercano, como la Wii.",
      "Taglia: rimuove la geometria davanti al piano vicino, come la Wii."}},
    // HD
    {{"内部解像度", "Internal Resolution", "Résolution interne", "Interne Auflösung", "Resolución interna",
      "Risoluzione interna"}},
    {{"Wii本来の640x528に対する描画解像度の倍率。", "Rendering resolution as a multiple of the Wii's 640x528.",
      "Résolution de rendu, en multiple des 640x528 de la Wii.", "Renderauflösung als Vielfaches der 640x528 der Wii.",
      "Resolución de renderizado, múltiplo de los 640x528 de Wii.",
      "Risoluzione di rendering, multiplo dei 640x528 della Wii."}},
    {{"MSAA", "MSAA", "MSAA", "MSAA", "MSAA", "MSAA"}},
    {{"描画ジオメトリのマルチサンプル・アンチエイリアス。", "Multisample anti-aliasing of the rendered geometry.",
      "Anticrénelage multi-échantillons de la géométrie.", "Multisample-Kantenglättung der Geometrie.",
      "Antialiasing multimuestra de la geometría.", "Antialiasing multicampione della geometria."}},
    {{"異方性フィルタリング", "Anisotropic Filtering", "Filtrage anisotrope", "Anisotrope Filterung",
      "Filtrado anisótropo", "Filtro anisotropico"}},
    {{"斜めから見たテクスチャを鮮明にします。", "Sharper textures at grazing angles.", "Textures plus nettes vues de biais.",
      "Schärfere Texturen bei flachen Blickwinkeln.", "Texturas más nítidas en ángulos oblicuos.",
      "Texture più nitide ad angoli radenti."}},
    {{"FXAA", "FXAA", "FXAA", "FXAA", "FXAA", "FXAA"}},
    {{"最終画像にかける高速アンチエイリアス。", "Fast anti-aliasing applied to the final image.",
      "Anticrénelage rapide appliqué à l'image finale.", "Schnelle Kantenglättung des fertigen Bildes.",
      "Antialiasing rápido sobre la imagen final.", "Antialiasing rapido sull'immagine finale."}},
    {{"HDテクスチャパック", "HD Texture Pack", "Pack de textures HD", "HD-Texturpaket", "Pack de texturas HD",
      "Pacchetto texture HD"}},
    {{"textures/<hash>.png があればゲームのテクスチャを置き換えます。",
      "Replaces game textures by textures/<hash>.png when present.",
      "Remplace les textures du jeu par textures/<hash>.png s'il existe.",
      "Ersetzt Spieltexturen durch textures/<hash>.png, falls vorhanden.",
      "Sustituye las texturas por textures/<hash>.png si existe.",
      "Sostituisce le texture con textures/<hash>.png se presente."}},
    {{"テクスチャ出力", "Dump Textures", "Extraire les textures", "Texturen exportieren", "Volcar texturas",
      "Esporta texture"}},
    {{"新しいテクスチャをすべて textures/dump/ に保存します(パック作成用)。",
      "Writes every new game texture to textures/dump/ (to make packs).",
      "Enregistre chaque nouvelle texture dans textures/dump/ (création de packs).",
      "Speichert jede neue Textur in textures/dump/ (für Pakete).",
      "Guarda cada textura nueva en textures/dump/ (para crear packs).",
      "Salva ogni nuova texture in textures/dump/ (per creare pacchetti)."}},
    // Post-processing
    {{"ブルーム", "Bloom", "Flou lumineux", "Bloom", "Resplandor", "Bloom"}},
    {{"明るい部分のまわりを光らせます。", "Glow around bright areas.", "Halo autour des zones lumineuses.",
      "Leuchten um helle Bereiche.", "Brillo alrededor de las zonas claras.", "Bagliore attorno alle zone luminose."}},
    {{"ブルームの強さ", "Bloom Strength", "Intensité du flou lumineux", "Bloom-Stärke", "Intensidad del resplandor",
      "Intensità bloom"}},
    {{"光の強さ。", "Intensity of the glow.", "Intensité du halo.", "Stärke des Leuchtens.", "Intensidad del brillo.",
      "Intensità del bagliore."}},
    {{"ブルームのしきい値", "Bloom Threshold", "Seuil du flou lumineux", "Bloom-Schwelle", "Umbral del resplandor",
      "Soglia bloom"}},
    {{"光り始める明るさ。", "Brightness from which an area glows.", "Luminosité à partir de laquelle une zone brille.",
      "Helligkeit, ab der ein Bereich leuchtet.", "Brillo a partir del cual una zona resplandece.",
      "Luminosità oltre la quale una zona risplende."}},
    {{"アンビエントオクルージョン", "Ambient Occlusion", "Occlusion ambiante", "Umgebungsverdeckung", "Oclusión ambiental",
      "Occlusione ambientale"}},
    {{"くぼみや接地部分にやわらかい影をつけます。", "Soft shadows in creases and contact areas.",
      "Ombres douces dans les creux et les zones de contact.", "Weiche Schatten in Ecken und Kontaktbereichen.",
      "Sombras suaves en huecos y zonas de contacto.", "Ombre morbide nelle pieghe e nelle zone di contatto."}},
    {{"オクルージョンの強さ", "Ambient Occlusion Strength", "Intensité de l'occlusion", "Stärke der Verdeckung",
      "Intensidad de la oclusión", "Intensità occlusione"}},
    {{"影の濃さ。", "Darkness of the ambient occlusion.", "Obscurité de l'occlusion ambiante.",
      "Dunkelheit der Umgebungsverdeckung.", "Oscuridad de la oclusión ambiental.",
      "Oscurità dell'occlusione ambientale."}},
    {{"放射ブラー", "Radial Blur", "Flou radial", "Radiale Unschärfe", "Desenfoque radial", "Sfocatura radiale"}},
    {{"画面の端に向かうスピード感のあるブラー。", "Speed blur towards the edges of the screen.",
      "Flou de vitesse vers les bords de l'écran.", "Geschwindigkeitsunschärfe zu den Bildrändern.",
      "Desenfoque de velocidad hacia los bordes.", "Sfocatura di velocità verso i bordi dello schermo."}},
    {{"放射ブラーの強さ", "Radial Blur Strength", "Intensité du flou radial", "Stärke der Unschärfe",
      "Intensidad del desenfoque", "Intensità sfocatura"}},
    {{"ブラーの長さ。", "Length of the speed blur.", "Longueur du flou de vitesse.", "Länge der Unschärfe.",
      "Longitud del desenfoque.", "Lunghezza della sfocatura."}},
    {{"トーンマッピング", "Tone Mapping", "Mappage des tons", "Tonemapping", "Mapeo de tonos", "Mappatura toni"}},
    {{"ACESフィルム調カーブ(コントラスト強め、ハイライト柔らかめ)。",
      "ACES filmic curve (more contrast, softer highlights).",
      "Courbe filmique ACES (plus de contraste, hautes lumières adoucies).",
      "Filmische ACES-Kurve (mehr Kontrast, weichere Lichter).", "Curva fílmica ACES (más contraste, luces más suaves).",
      "Curva filmica ACES (più contrasto, luci più morbide)."}},
    {{"露出", "Exposure", "Exposition", "Belichtung", "Exposición", "Esposizione"}},
    {{"トーンマッピング前の明るさ。", "Brightness before tone mapping.", "Luminosité avant le mappage des tons.",
      "Helligkeit vor dem Tonemapping.", "Brillo antes del mapeo de tonos.", "Luminosità prima della mappatura toni."}},
    {{"ガンマ", "Gamma", "Gamma", "Gamma", "Gamma", "Gamma"}},
    {{"表示ガンマ(100%=変更なし、高いほど明るい)。", "Display gamma (100% = unchanged, higher = brighter).",
      "Gamma de l'affichage (100 % = inchangé, plus = plus clair).",
      "Anzeige-Gamma (100 % = unverändert, höher = heller).",
      "Gamma de pantalla (100% = sin cambios, más = más claro).",
      "Gamma dello schermo (100% = invariato, più alto = più chiaro)."}},
    {{"彩度", "Saturation", "Saturation", "Sättigung", "Saturación", "Saturazione"}},
    {{"色の鮮やかさ。", "Color saturation.", "Saturation des couleurs.", "Farbsättigung.", "Saturación del color.",
      "Saturazione dei colori."}},
    // menu
    {{"初期設定に戻す", "Default Settings", "Réglages par défaut", "Standardeinstellungen", "Ajustes predeterminados",
      "Impostazioni predefinite"}},
    {{"すべてのグラフィック設定を初期状態に戻します。", "Restores every graphics setting to its default.",
      "Rétablit tous les réglages graphiques par défaut.", "Setzt alle Grafikeinstellungen zurück.",
      "Restablece todos los ajustes gráficos.", "Ripristina tutte le impostazioni grafiche."}},
    {{"もう一度押すと確定します。", "Press again to confirm.", "Appuyez à nouveau pour confirmer.",
      "Zum Bestätigen erneut drücken.", "Pulsa de nuevo para confirmar.", "Premi di nuovo per confermare."}},
    {{"SWA_環境変数で固定されています。", "Forced by an SWA_ environment variable.",
      "Imposé par une variable d'environnement SWA_.", "Durch eine SWA_-Umgebungsvariable festgelegt.",
      "Fijado por una variable de entorno SWA_.", "Imposto da una variabile d'ambiente SWA_."}},
    // help bar (the game's own words, used when its textures cannot be read)
    {{"選択", "Select", "Choisir", "Auswahl", "Elegir", "Seleziona"}},
    {{"決定", "Accept", "Accepter", "Akzept.", "Aceptar", "Accetta"}},
    {{"戻る", "Back", "Retour", "Zurück", "Atrás", "Indietro"}},
    {{"カテゴリー", "Category", "Catégorie", "Kategorie", "Categoría", "Categoria"}},
    {{"プレビュー", "Preview", "Aperçu", "Vorschau", "Vista previa", "Anteprima"}},
    // Gameplay tab & native PC display options
    {{"ゲームプレイ", "Gameplay", "Gameplay", "Gameplay", "Jugabilidad", "Gameplay"}},
    {{"画面比率", "Aspect Ratio", "Format d'image", "Seitenverhältnis", "Relación de aspecto", "Proporzioni"}},
    {{"ウィンドウに合わせる", "Fill Window", "Plein cadre", "Fenster füllen", "Llenar ventana", "Riempi finestra"}},
    {{"16:9 uses native Wii widescreen (restart after 4:3 <-> 16:9 for full 3D FOV).",
      "16:9 uses native Wii widescreen (restart after 4:3 <-> 16:9 for full 3D FOV).",
      "16:9 et Plein cadre utilisent le mode large natif Wii (sans barres noires).",
      "16:9 nutzt natives Wii-Breitbild (Neustart nach Wechsel 4:3 <-> 16:9).",
      "16:9 usa pantalla ancha nativa de Wii (sin barras laterales).",
      "16:9 usa il widescreen nativo Wii (senza bande laterali)."}},
    {{"表示モード", "Display Mode", "Mode d'affichage", "Anzeigemodus", "Modo de pantalla", "Modalità schermo"}},
    {{"ウィンドウ", "Windowed", "Fenêtré", "Fenstermodus", "Ventana", "Finestra"}},
    {{"フルスクリーン", "Fullscreen", "Plein écran", "Vollbild", "Pantalla completa", "Schermo intero"}},
    {{"Borderless fullscreen mode (shortcut: F11 or Alt+Enter).",
      "Borderless fullscreen mode (shortcut: F11 or Alt+Enter).",
      "Plein écran sans bordure (raccourci : F11 ou Alt+Entrée).",
      "Rahmenloser Vollbildmodus (Tastenkürzel: F11 oder Alt+Enter).",
      "Pantalla completa sin bordes (atajo: F11 o Alt+Enter).",
      "Schermo intero senza bordi (scorciatoia: F11 o Alt+Invio)."}},
    {{"ウェアホッグ戦闘BGM", "Werehog Battle Music", "Musique combat Werehog", "Werehog-Kampfmusik",
      "Música combate Werehog", "Musica battaglia Werehog"}},
    {{"Disable to keep the Night stage music during Werehog fights.",
      "Disable to keep the Night stage music during Werehog fights.",
      "Désactiver pour garder la musique du niveau de nuit pendant les combats.",
      "Deaktivieren, um die Nachtlevel-Musik in Kämpfen beizubehalten.",
      "Desactivar para mantener la música nocturna durante los combates.",
      "Disattiva per mantenere la musica del livello notturno nei combattimenti."}},
    {{"ムービースキップ", "Skip Cutscenes", "Passer cinématiques", "Zwischensequenzen", "Saltar escenas",
      "Salta filmati"}},
    {{"標準", "Default", "Par défaut", "Standard", "Predeterminado", "Predefinito"}},
    {{"常に許可", "Always Allow", "Toujours autoriser", "Immer erlauben", "Siempre permitir", "Consenti sempre"}},
    {{"自動スキップ", "Auto Skip", "Passage auto", "Auto-Skip", "Salto automático", "Salto automatico"}},
    {{"Always Allow lets you skip pre-rendered cutscenes anytime with Start, Enter or Space.",
      "Always Allow lets you skip pre-rendered cutscenes anytime with Start, Enter or Space.",
      "Toujours autoriser permet de passer les cinématiques à tout moment (Start, Entrée ou Espace).",
      "Immer erlauben lässt Zwischensequenzen jederzeit mit Start, Enter oder Leertaste überspringen.",
      "Siempre permitir deja saltar escenas en cualquier momento con Start, Enter o Espacio.",
      "Consenti sempre permette di saltare i filmati in qualsiasi momento con Start, Invio o Spazio."}},
};

std::atomic<int> g_lang{-1};

Lang env_language() {
    static const int forced = [] {
        const char* e = std::getenv("SWA_UI_LANG");  // ja / en / fr / de / es / it
        if (!e) return -1;
        static const char* const codes[kLangCount] = {"ja", "en", "fr", "de", "es", "it"};
        for (int i = 0; i < kLangCount; ++i)
            if (std::strncmp(e, codes[i], 2) == 0) return i;
        return -1;
    }();
    return Lang(forced);
}

}  // namespace

Lang language() {
    if (const Lang l = env_language(); l >= 0) return l;
    const int l = g_lang.load(std::memory_order_relaxed);
    return l >= 0 ? Lang(l) : kEn;
}

void note_game_language(int byte) {
    static const int map[7] = {kJa, kEn, kEn, kFr, kDe, kEs, kIt};
    if (byte >= 0 && byte < 7) g_lang.store(map[byte], std::memory_order_relaxed);
}

const char* tr(const char* english) {
    static const std::unordered_map<std::string_view, const Entry*> index = [] {
        std::unordered_map<std::string_view, const Entry*> m;
        for (const Entry& e : kTable) m.emplace(e.t[kEn], &e);
        return m;
    }();
    if (!english) return "";
    const auto it = index.find(english);
    return it == index.end() ? english : it->second->t[language()];
}

const std::vector<uint32_t>& text_codepoints() {
    static const std::vector<uint32_t> cps = [] {
        std::set<uint32_t> s;
        for (uint32_t c = 32; c < 127; ++c) s.insert(c);
        for (uint32_t c = 160; c < 256; ++c) s.insert(c);
        for (const Entry& e : kTable)
            for (const char* str : e.t)
                for (const unsigned char* p = reinterpret_cast<const unsigned char*>(str); *p;) {
                    uint32_t c = *p++;
                    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
                    c &= extra == 3 ? 0x07 : extra == 2 ? 0x0F : extra == 1 ? 0x1F : 0x7F;
                    for (; extra > 0 && (*p & 0xC0) == 0x80; --extra) c = c << 6 | (*p++ & 0x3F);
                    s.insert(c);
                }
        return std::vector<uint32_t>(s.begin(), s.end());
    }();
    return cps;
}

}  // namespace swa::ui
