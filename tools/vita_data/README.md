# Project Zero EU · Kit de préparation Vita

[English instructions below](#project-zero-eu--vita-data-kit)

Le VPK `PZEROEU01` accepte uniquement **Project Zero Europe (SLES-50821)**. Si le kit affiche « Project Zero EU only », vérifie que le disque de base est bien l’édition européenne. Pour les voix japonaises, il faut aussi **Zero Japon (SLPS-25074)**. Le kit utilise tes propres images ISO non compressées ou les dossiers extraits de tes disques. Il travaille hors ligne et crée un nouveau dossier. Le PC n'a pas besoin d'accéder à la Vita.

## Avant de commencer

1. Décompresse tout le kit sur ton ordinateur. Utilise Python 3.10 ou plus récent. Sous Windows 64 bits, le programme de préparation des textures est inclus. Sous macOS ou Linux, installe CMake 3.20 ou plus récent et un compilateur C++17.
2. Prévois environ 5 Go libres pour la version européenne seule. Avec les voix JP, prévois 10 Go libres sur l'ordinateur pendant la préparation et 7 Go sur la carte de la Vita, hors images ISO.
3. Sauvegarde le dossier `ux0:data/MikuPan/` de ta Vita si tu as une ancienne version. Garde tes sauvegardes, ton album et ton fichier `mikupan.ini`.
4. Ouvre un terminal dans le dossier du kit. Remplace les noms d'ISO ci-dessous par leurs chemins réels. Sous macOS et Linux, remplace `py -3` par `python3`. Choisis une seule des deux commandes.

### Version européenne seule

```sh
py -3 prepare_data.py "Project Zero (Europe).iso" --out MikuPan
```

### Version européenne avec voix, vidéos et textes japonais

```sh
py -3 prepare_data.py "Project Zero (Europe).iso" --japanese "Zero (Japan).iso" --out MikuPan
```

La seconde commande prépare les voix, bruitages et cinématiques japonais, le modèle original de Miku et le fichier `JapaneseText.bin`. Pour conserver la préparation des voix sans les textes, ajoute `--voices-only` à cette commande. Les sous-titres utilisent la langue du jeu. Le VPK contient déjà les minutages japonais et les sous-titres anglais. Le disque européen fournit les textes français.

### Textes japonais en option

Si tu as déjà utilisé `--japanese`, le fichier est prêt. Pour ajouter les textes seuls à une installation européenne, lance cette commande avec le disque japonais complet.

```sh
py -3 make_japanese_text.py "Zero (Japan).iso" --out MikuPan
```

Le disque japonais complet **SLPS-25074** fournit les messages et les polices. Si le jeu EU est déjà installé, tu peux aussi lancer cette commande seule et copier uniquement `JapaneseText.bin` à côté de `IMG_HD.BIN` dans `ux0:data/MikuPan/`. Les ZIP de base et combiné incluent ce fichier dès qu’il est présent et validé. Le complément des voix reste indépendant.

Active **Options → Spécial → Textes japonais**, quitte les options, ferme le jeu et relance-le. Le pack inclut les messages, les polices et les images de menu compatibles. Le port affiche aussi huit indications de touches traduites avec la police du disque japonais. Les textes et les images sans équivalent, les sous-titres chronométrés et l’interface du port gardent la langue choisie. Les voix se règlent séparément. Pour revenir à la langue choisie, désactive l’option et relance le jeu.

Si tu as manqué les versions de transition, tu peux aussi créer un petit ZIP à extraire à la racine de `ux0:`. Le dossier source peut contenir uniquement le fichier japonais. Garde une copie de tout fichier différent avant extraction.

```sh
py -3 pack_data.py MikuPan --text-only --out Data-JP-Text.zip
```

### Textes chinois simplifié en option

Pour jouer avec la traduction chinoise simplifiée (**零zero[简][汉化测试版][非高汉化团]**, disque **SLPS-25074** patché par 非高汉化团), tu peux ajouter `--chinese` à `prepare_data.py` ou extraire uniquement `ChineseText.bin` :

```sh
py -3 make_chinese_text.py "Zero (CN).iso" --out MikuPan
```

Copie `ChineseText.bin` à côté de `IMG_HD.BIN` dans `ux0:data/MikuPan/`, puis active **Options → Spécial → Chinois simplifié** (les menus passent immédiatement en chinois simplifié ; redémarre le jeu pour les dialogues, notes, objets et menus PS2). Depuis la v2.4.1, les sous-titres des voix et des cinématiques passent aussi en chinois après redémarrage. Les voix restent inchangées. Pour créer un ZIP autonome :

```sh
py -3 pack_data.py MikuPan --chinese-text-only --out Data-CN-Text.zip
```

## Option compacte sans perte

Installe d’abord un VPK compatible avec le format compact. Sans option, le kit conserve le format v2.3.0. Pour créer un dossier compact, choisis une seule des commandes suivantes. La seconde convertit une installation v2.3.0 déjà préparée. Les deux commandes exigent un nouveau dossier de sortie.

```sh
py -3 prepare_data.py "Project Zero (Europe).iso" --japanese "Zero (Japan).iso" --compact --out MikuPan
py -3 compact.py MikuPan-v2.3.0 MikuPan
```

Pour l’Europe seule, retire `--japanese` et le chemin du disque japonais. La conversion reprend automatiquement les voix et les textes facultatifs présents. Python 3.14 inclut Zstandard. Avec une version antérieure, installe `zstandard`, libzstd ou la commande `zstd`. Prévois jusqu’à 5 Go de plus pendant la préparation.

Le dossier contient les BIN et `MOVIES.MPV` avec 45 films EU à 60 Hz. Ajoute `--keep-pal` à la commande choisie pour conserver aussi les 45 versions à 50 Hz. Les 40 films JP de `undub/MOVIES.MPV` dépendent du fichier EU de la même conversion. Pour ajouter les voix JP, copie ensemble `undub/` et `IMG_TEX_EU_UNDUB.BIN` à côté de cette base. Les fichiers PSS séparés sont prioritaires. Conserve une sauvegarde des anciens dossiers de films en dehors de l’installation pour libérer leur place.

Les commandes de vérification et de création des ZIP ci-dessous reconnaissent les deux formats. En mode compact, chaque fichier `MOVIES.MPV` remplace les dossiers de films correspondants. Les indications de taille et les nombres de fichiers indiqués pour les ZIP classiques concernent le format v2.3.0.

## Installation et mise à jour

- Le dossier de sortie doit être neuf et en dehors des dossiers des disques. Si `MikuPan` existe déjà, choisis par exemple `--out MikuPan-neuf`. Le kit vérifie les fichiers avant de publier le résultat.
- Installe le VPK européen avec VitaShell. Copie le **contenu** du dossier produit dans `ux0:data/MikuPan/`. Vérifie que le fichier `ux0:data/MikuPan/IMG_HD.BIN` est directement à cet emplacement. N'ajoute pas un second dossier `MikuPan`.
- Si les données du même disque EU sont déjà installées, ajouter le japonais demande seulement de copier le dossier `undub/` et `IMG_TEX_EU_UNDUB.BIN` ensemble, à côté de `IMG_TEX_EU.BIN`. Garde le pack EU. Ne mélange pas l'ancien dossier japonais avec un nouveau pack.
- Lance **Project Zero** et choisis le français. Pour les voix japonaises, ouvre **Options → Spécial → Disque japonais → Chercher**. Vérifie que **Undub japonais** est activé, quitte les options, ferme le jeu et relance-le. Pour revenir aux voix d'origine, désactive cette option puis relance.
- Dans **Options → Affichage → Images/s**, **30 FPS** est le réglage conseillé. Le mode **60 FPS (expérimental)** vise plus de fluidité et peut ralentir dans les scènes chargées. Le changement de cadence conserve le rendu natif 960 × 544.

Pour vérifier une copie sur l'ordinateur, utilise la commande suivante. Retire `--japanese` pour la version EU seule. Elle vérifie les index, les packs, des échantillons des archives ainsi que la présence des 45 ou 90 cinématiques EU et, le cas échéant, des 40 japonaises. Elle ne teste pas la synchronisation à l'oreille.

```sh
py -3 check_data.py MikuPan --japanese --require-movies
```

## Préparer un ZIP pour ta Vita

Si tu préfères un ZIP à la copie directe, exécute la première commande après la préparation. La seconde est facultative et demande le dossier créé avec les deux disques.

```sh
py -3 pack_data.py MikuPan --out Data-EU.zip
py -3 pack_data.py MikuPan --japanese-only --out Data-JP.zip
```

Extrais **Data-EU.zip à la racine de `ux0:`**, puis le complément japonais au même endroit si tu le souhaites. Les deux ZIP contiennent déjà `data/MikuPan/`. Au format v2.3.0, le premier inclut les trois BIN européens et les 90 cinématiques de `MOVIE` à `MOVIE5`. Le second ajoute le pack `IMG_TEX_EU_UNDUB.BIN` et les 42 fichiers de `undub/`. Garde les deux packs.

Les ZIP sont sans compression et leur contenu est vérifié après écriture. Prévois environ 4 Go supplémentaires pour le premier ZIP et 1,6 Go pour le deuxième. Tu peux extraire sur ordinateur avant le transfert pour économiser de la place sur la Vita. Tes sauvegardes, albums, réglages et ISO sont exclus. Garde ces archives de jeu pour ton usage personnel.

### Archive unique EU + japonais

Après avoir préparé tes deux disques, tu peux créer un seul ZIP compressé. Le format v2.3.0 compte 137 fichiers avec les textes japonais ou 136 sans eux. Le format compact en compte 9 ou 8. Le texte chinois ajoute un fichier.

```sh
py -3 pack_data.py MikuPan --combined --out data.zip
```

Extrais **ce ZIP dans `ux0:data/MikuPan`**. Au format v2.3.0, les trois BIN européens, les cinq dossiers de vidéos, `IMG_TEX_EU_UNDUB.BIN` et `undub/` sont directement à sa racine. Il dépasse 4 Gio et demande un extracteur ZIP64 et un support acceptant les fichiers de cette taille. Prévois environ 11 Go libres si le ZIP et le jeu décompressé coexistent sur la Vita. Sur FAT32, utilise les deux ZIP séparés ou copie le dossier décompressé depuis ton ordinateur.

---

# Project Zero EU · Vita data kit

The Vita port (`PZEROEU01`) supports only **Project Zero Europe (SLES-50821)**. Use your own uncompressed ISO or extracted disc folder. If the kit reports “Project Zero EU only”, check that you selected the European disc as the base game. Japanese audio also requires your own **Zero Japan (SLPS-25074)** dump. The tools work offline.

## Prepare the game

1. Extract the entire kit. Use Python 3.10 or later. A texture baker is included for 64-bit Windows. On macOS and Linux, install CMake 3.20 or later and a C++17 compiler.
2. Allow 5 GB of free space for the base game. With Japanese audio, allow 10 GB of free space on the computer during preparation and 7 GB on the Vita, in addition to the ISO files. Back up the entire `ux0:data/MikuPan/` folder before upgrading.
3. Open a terminal in the kit directory. Substitute your actual file paths. On macOS and Linux, use `python3` instead of `py -3`. Choose **one** of the commands below.

**EU base game**

```sh
py -3 prepare_data.py "Project Zero (Europe).iso" --out MikuPan
```

**EU game with Japanese voices, effects, movies, text and Miku's original model**

```sh
py -3 prepare_data.py "Project Zero (Europe).iso" --japanese "Zero (Japan).iso" --out MikuPan
```

Choose a new output directory outside both source folders. Use `--out MikuPan-new` if the original already exists. The kit verifies the output before moving it into place.

### Optional Japanese text

The `--japanese` command now includes `JapaneseText.bin`. Add `--voices-only` to skip the text pack. To add just the text to an existing EU install, run the following command using the complete Japanese disc.

```sh
py -3 make_japanese_text.py "Zero (Japan).iso" --out MikuPan
```

Use the full SLPS-25074 disc to supply the messages and fonts. For an existing EU installation, you can run this command on its own and copy just `JapaneseText.bin` beside `IMG_HD.BIN` in `ux0:data/MikuPan/`. The base and combined ZIPs include this file when present and verified. The voice add-on stays independent.

Enable **Settings → Special → Japanese Text**, leave Settings, close the game and restart. The pack includes messages, fonts and compatible menu images. The port also draws eight translated button prompts with the Japanese disc font. Unmatched text and images, timed subtitles and the port interface keep your selected language. Voice selection is independent. Disable the option and restart to switch back.

If you missed the transition builds, you can also make a small ZIP for extraction at the root of `ux0:`. Its input folder needs only the Japanese text file. Back up any different file before extraction.

```sh
py -3 pack_data.py MikuPan --text-only --out Data-JP-Text.zip
```

### Optional Simplified Chinese text

To play with the Simplified Chinese translation (**零zero[简][汉化测试版][非高汉化团]**, Feigao-patched **SLPS-25074** disc), pass `--chinese` to `prepare_data.py` or build `ChineseText.bin` standalone:

```sh
py -3 make_chinese_text.py "Zero (CN).iso" --out MikuPan
```

Copy `ChineseText.bin` beside `IMG_HD.BIN` in `ux0:data/MikuPan/` and enable **Settings → Special → Simplified Chinese** (port menus switch immediately; restart the game for Chinese in-game dialogue, notes, items and compatible menu textures). From v2.4.1, voice and cutscene subtitles also switch to Chinese after restart. Voices stay unchanged. To create a standalone ZIP:

```sh
py -3 pack_data.py MikuPan --chinese-text-only --out Data-CN-Text.zip
```

## Optional lossless compact installation

Install a compact-aware VPK first. The default commands still produce the v2.3.0 layout. Choose one command below to prepare a new compact folder from disc or convert an existing v2.3.0 installation. Use a new destination outside the source.

```sh
py -3 prepare_data.py "Project Zero (Europe).iso" --japanese "Zero (Japan).iso" --compact --out MikuPan
py -3 compact.py MikuPan-v2.3.0 MikuPan
```

For EU only, omit `--japanese` and the Japanese disc path. Conversion automatically includes existing voice and optional text packs. Python 3.14 includes Zstandard. Earlier versions need `zstandard`, libzstd or the `zstd` command. Allow up to 5 GB of additional staging space.

The output includes the BIN files and `MOVIES.MPV` with 45 EU 60 Hz movies. Add `--keep-pal` to either compact command to retain all 45 PAL copies too. The 40 JP movies in `undub/MOVIES.MPV` depend on the matching EU file from the same conversion. Add `undub/` and `IMG_TEX_EU_UNDUB.BIN` together beside that base. Loose PSS files take priority. Back up old movie directories outside the installation to reclaim their space.

The validation and ZIP commands below recognize both formats. Each compact `MOVIES.MPV` replaces its corresponding movie directories. The classic ZIP sizes and file counts below apply to the v2.3.0 layout.

## Install or upgrade

- Install the EU VPK with VitaShell. Copy the **contents** of the output directory to `ux0:data/MikuPan/`. Check that `ux0:data/MikuPan/IMG_HD.BIN` exists at that level. Preserve your settings, saves and album.
- If the same EU data is already installed, you can add just `undub/` and `IMG_TEX_EU_UNDUB.BIN` next to `IMG_TEX_EU.BIN`. Keep the two new items together. The original EU pack is still required.
- Start **Project Zero** and select your subtitle language. For Japanese voices choose **Settings → Special → Japanese Disc → Search**, check **Japanese Undub**, leave Settings, close the game and start again. Disable the toggle and restart to switch back. The VPK includes Japanese timings and the English text bank.
- Under **Settings → Display → Frame Rate**, **30 FPS** is recommended. **60 FPS (Experimental)** can slow down in demanding scenes. Both use a native 960 × 544 scene.

To verify a local folder again, run the command below. Omit `--japanese` for the base game. It checks pack metadata and archive samples, plus the presence of 45 or 90 EU and optional 40 JP movies. It cannot assess audiovisual synchronization.

```sh
py -3 check_data.py MikuPan --japanese --require-movies
```

## Optional ZIP transfer

After preparing the game, create the base archive. The optional second command requires the folder prepared from both discs.

```sh
py -3 pack_data.py MikuPan --out Data-EU.zip
py -3 pack_data.py MikuPan --japanese-only --out Data-JP.zip
```

Extract **Data-EU.zip at the root of `ux0:`**, then extract the optional add-on there. Both ZIPs already contain `data/MikuPan/`. In the v2.3.0 layout, the base includes the three EU BIN files and 90 movies in `MOVIE` through `MOVIE5`. The add-on includes `IMG_TEX_EU_UNDUB.BIN` and 42 files in `undub/`. Keep both texture packs.

The tool writes uncompressed ZIPs and checks each file's CRC. Allow about 4 GB of additional space for the base archive and 1.6 GB for the add-on. You can extract on your computer before copying to save space on the Vita. Saves, photos, settings and ISO images are excluded. Keep these game archives for personal use.

### Single EU + Japanese archive

After preparing both discs, you can make a single compressed ZIP. With Japanese text the v2.3.0 layout has 137 files and the compact layout has 9. Subtract one without Japanese text and add one with Chinese text.

```sh
py -3 pack_data.py MikuPan --combined --out data.zip
```

Extract **this ZIP into `ux0:data/MikuPan`**. In the v2.3.0 layout its root contains the three EU BIN files, five movie directories, `IMG_TEX_EU_UNDUB.BIN` and `undub/`. It exceeds 4 GiB and requires a ZIP64 extractor and storage supporting files of this size. Allow about 11 GB free if both the ZIP and the extracted files are on your Vita. For FAT32, use the two separate ZIPs or copy the extracted folder from your computer.

The texture baker is built from the included `source/tools/sgdstitch` and `source/src`. See `source/LICENSE` and the matching Vita source release. To rebuild with CMake, use `cmake -S source/tools/sgdstitch -B build -DCMAKE_BUILD_TYPE=Release` followed by `cmake --build build --config Release`. Pass the resulting executable with `--baker PATH`.
