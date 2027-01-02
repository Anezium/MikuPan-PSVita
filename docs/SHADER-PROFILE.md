# FF1 sur PS Vita — profil statique des shaders

Les 80 GXP de [vita/shaders](../vita/shaders) (26 vertex, 54 fragment)
contiennent 5080 instructions USSE, soit 5102 cycles d’émission estimés
sur un parcours de chaque programme. On compte 39 lectures explicites et 44
lectures préchargées. Ce total décrit le corpus, sans pondération par scène.

**Release EU.** Les quatre variantes de skinning GPU sont désactivées dans le
[préréglage](../tools/build-vita-release.sh). Le fragment général `postprocess_f`
arrive en tête des programmes restants. Il contient des branches conditionnelles
et [SelectPrograms](../vita/gpu_gxm/mikupan_gpu_gxm.cpp) choisit déjà `fast`,
`grade` ou `negative` pour certains effets. Son rang ne donne donc ni le coût
d’une image ni la fréquence des passages par ce chemin.

## Les 15 programmes les plus coûteux

Ordre décroissant des cycles estimés, puis nom ASCII en cas d’égalité.
P+S donne les mots primaires et secondaires, USSE leur somme. T/B/PA/SA indique
les temporaires, les temporaires de mélange, les attributs primaires et secondaires.
**Internes** pour toutes les lignes, indisponibles dans cet en-tête (`null` en JSON).
Tex additionne les lectures explicites et préchargées. Param./U compte les paramètres
et, parmi eux, les uniformes nommés. La taille inclut le remplissage du fichier.

| Rang | Shader | Stage | P+S | USSE | Cycles est. | T/B/PA/SA | Tex | Param./U | Octets | Usage |
|---:|---|---|---:|---:|---:|---:|---:|---:|---:|---|
| 1 | `mesh_0x2_skin_v` | vertex | 316+0 | 316 | 316 | 11/0/20/121 | 0 | 20/15 | 3364 | skinning GPU à deux os, éclairage complet |
| 2 | `mesh_0xA_skin_v` | vertex | 316+0 | 316 | 316 | 11/0/20/121 | 0 | 20/15 | 3364 | skinning GPU à deux os, éclairage complet |
| 3 | `mesh_0x2_skin_par_v` | vertex | 208+3 | 211 | 211 | 9/0/20/109 | 0 | 16/11 | 2408 | skinning GPU à deux os, directionnel |
| 4 | `mesh_0xA_skin_par_v` | vertex | 208+3 | 211 | 211 | 9/0/20/109 | 0 | 16/11 | 2408 | skinning GPU à deux os, directionnel |
| 5 | `postprocess_f` | fragment | 169+34 | 203 | 203 | 4/0/10/71 | 3 | 11/9 | 2348 | post-traitement général |
| 6 | `mesh_0x2_v` | vertex | 192+0 | 192 | 192 | 0/0/12/123 | 0 | 17/14 | 2272 | espace local, éclairage complet |
| 7 | `mesh_0x12_v` | vertex | 191+0 | 191 | 191 | 0/0/16/123 | 0 | 18/14 | 2288 | couleur par sommet, éclairage complet |
| 8 | `mesh_0xA_v` | vertex | 182+0 | 182 | 182 | 0/0/12/123 | 0 | 16/13 | 2160 | espace monde, éclairage complet |
| 9 | `mesh_cutout_f` | fragment | 146+6 | 152 | 153 | 6/0/12/94 | 1 | 16/15 | 2000 | découpe, général |
| 10 | `mesh_opaque_f` | fragment | 123+6 | 129 | 130 | 6/0/12/92 | 1 | 16/15 | 1796 | opaque, général |
| 11 | `mesh_cutout_spot2_f` | fragment | 87+8 | 95 | 95 | 11/0/10/51 | 1 | 9/8 | 1328 | découpe, 2 spots |
| 12 | `mesh_cutout_spot_f` | fragment | 75+14 | 89 | 92 | 9/0/10/78 | 1 | 13/12 | 1388 | découpe, 2–3 spots |
| 13 | `heat_haze_f` | fragment | 85+4 | 89 | 89 | 5/0/8/33 | 2 | 6/5 | 1288 | distorsion thermique |
| 14 | `mesh_opaque_spot2_f` | fragment | 80+8 | 88 | 88 | 10/0/10/49 | 1 | 9/8 | 1252 | opaque, 2 spots |
| 15 | `finder_blur_f` | fragment | 77+10 | 87 | 87 | 32/0/6/34 | 9 | 2/1 | 1200 | flou pleine taille |

## Éclairage et maillages

Les fonctions d’éclairage sont intégrées aux `mesh_*`. Il n’y a pas de GXP
`light*` autonome. Les vertex généraux traitent les lumières directionnelles
et ponctuelles. Les spots restent dans le fragment. À texture identique
(1 lecture), `mesh_cutout_f` et `mesh_opaque_f`
occupent respectivement 153 et 130
cycles estimés. Les versions sans spot `fast` descendent à
29 et 22.
Le sélecteur les utilise déjà sous conditions. Conserver la découpe alpha,
le brouillard et les traitements spéciaux quand ils sont requis.

## Ombres

La silhouette utilise `shadow_sil_v` et `shadow_sil_f`
(13 et 2 cycles, sans texture).
L’émetteur texturé `mesh_shadow_caster_f` coûte 13
cycles et teste l’alpha après 1 lecture.
Le récepteur `shadow_recv_v` contient 20 mots primaires
et 28 secondaires. Son fragment coûte
23 cycles avec 1 lecture.
Le masque UV et profondeur annule l’alpha hors projection. Retirer ce masque
modifierait les bords. La surface couverte reste inconnue.

## Viseur

`finder_blur_f` utilise 87 cycles et
9 lectures par fragment sur le chemin complet.
`MikuPan_VitaGpuPrefilterFinderBlur` peut déjà produire une cible de demi-largeur
et demi-hauteur. Le préfiltre coûte 37 cycles
(8 SMP + 1 préchargement),
la composition 21 cycles
(1 lecture).
À dimensions paires et couverture intégrale, cela donne **3.25 lectures
par pixel final** en moyenne, hors écritures et reprises de cible.
`finder_dither_boost_f` reste distinct avec 2
cycles et 1 lecture. Garder le repli pleine
taille si la cible ou la passe intermédiaire est indisponible.

## Sélection des vertex en EU

Le préréglage EU active `MIKUPAN_VITA_SHORT_MESH_VS`. `FastMeshVertex` garde le programme complet en présence de lumières
ponctuelles, d’un programme forcé, d’un miroir ou d’une ombre. Il refuse aussi
les nombres de directionnelles hors de l’intervalle 0–3. Les cas sont exclusifs.

1. **Ambiant seul sur 0x12**. Sans directionnelle, `amb` conserve la couleur
   de sommet, la normale et le brouillard. Les autres formats gardent leur vertex complet.
2. **Diffus seul**. Pour deux ou trois directionnelles, `diff` exige que
   `NoParallelSpecular` confirme un RGB spéculaire nul pour chaque source active.
3. **Source unique ou spéculaire actif**. Avec une à trois directionnelles,
   `par` calcule la première sans branche et garde l’ordre des contributions.
   La recompilation fait passer les trois `par` de 90, 89 et 89 instructions
   à 82, 84 et 81
   (0x2, 0x12, 0xA), à registres constants.

Le tableau compare le vertex complet à la variante qui fournit toutes les
entrées du fragment. T/B/PA restent identiques dans chaque paire. Les gains
estimés ne s’additionnent pas entre variantes.

| Base | Variante | USSE | Cycles estimés | Gain en cycles | SA |
|---|---|---:|---:|---:|---:|
| `mesh_0x12_v` | `mesh_0x12_amb_v` | 191 → 45 | 191 → 45 | 146 | 123 → 60 |
| `mesh_0x2_v` | `mesh_0x2_diff_v` | 192 → 63 | 192 → 63 | 129 | 123 → 89 |
| `mesh_0x12_v` | `mesh_0x12_diff_v` | 191 → 64 | 191 → 64 | 127 | 123 → 89 |
| `mesh_0xA_v` | `mesh_0xA_diff_v` | 182 → 62 | 182 → 62 | 120 | 123 → 77 |
| `mesh_0x2_v` | `mesh_0x2_par_v` | 192 → 82 | 192 → 82 | 110 | 123 → 114 |
| `mesh_0x12_v` | `mesh_0x12_par_v` | 191 → 84 | 191 → 84 | 107 | 123 → 114 |
| `mesh_0xA_v` | `mesh_0xA_par_v` | 182 → 81 | 182 → 81 | 101 | 123 → 102 |

Seuls les fragments `mesh_opaque_fast_f` et `mesh_cutout_fast_f` acceptent
les variantes `diffflat` et `parflat` qui omettent normale et position de vue.
La sélection conserve le fragment, la découpe alpha et les spots. Un uniforme
requis absent désactive les variantes courtes. Si la création du vertex ou du
fragment associé échoue, le moteur réessaie avec le vertex complet.

`MIKUPAN_SANITIZE=address,undefined python3 -B tools/test_vita_mesh_shaders.py`
exécute les corps Cg adaptés au C++ avec les uniformes liés par le moteur.
Le test compare bit à bit position et profondeur, UV, RGB éclairé, brouillard
et, quand le fragment les utilise, normale et position de vue. Il vérifie aussi
les replis et les préréglages. Cette parité hôte ne mesure ni les arrondis du
GPU ni le temps par scène.

## Deuxième vague de shaders

La base `76ce5733` de la v2.4.1 contient les 70 noms du corpus source et
`heat_ghost_f` (68 instructions, 6 lectures).
Les GXP de ce dernier, de `heat_pair_f` et de `heat_particle_color_f` restent
inchangés. Sur les 4 890 instructions de la base, les trois vertex `par`
économisent 21 mots et les sept programmes ci-dessous en économisent 78.
Le nombre de lectures de texture et les interfaces GXM restent identiques.

| Shader | USSE | Cycles estimés |
|---|---:|---:|
| `postprocess_f` | 211 → 203 | 211 → 203 |
| `mesh_cutout_f` | 169 → 152 | 170 → 153 |
| `mesh_opaque_f` | 142 → 129 | 143 → 130 |
| `heat_haze_f` | 108 → 89 | 108 → 89 |
| `mesh_0x2_parflat_v` | 88 → 80 | 88 → 80 |
| `mesh_0xA_parflat_v` | 88 → 80 | 88 → 80 |
| `mesh_0x12_parflat_v` | 87 → 82 | 87 → 82 |

- Le post-traitement regroupe chaque drapeau de feedback avec le seuil strict
  de son intensité. La lecture auxiliaire reste conditionnelle.
- `PackActiveSpots` fournit un entier de 0 à 3. Les fragments généraux le
  comparent directement à l’indice de boucle, borné à trois sources. L’ordre
  des contributions, la découpe alpha et le brouillard sont conservés.
- La distorsion thermique partage les coordonnées des modes 1 et 4, puis 2
  et 5. Les modes 3, 4 et 5 modulent la couleur avec une seule lecture.
  Seul le mode 2 force l’alpha à 1.
- `FastMeshVertex` réserve `parflat` aux maillages avec une à trois
  directionnelles. Comme pour `par`, la première est évaluée sans branche.

Le test de profil plafonne les coûts des sept GXP. Avec Clang et les
sanitizers, la suite suivante compare les corps Cg adaptés au C++ sur trois
graines fixes. Les fragments utilisent les anciens blocs de contrôle comme
référence et des texels synthétiques. Le test vérifie les bits RGBA, les
rejets, les unités de texture et les UV demandés. Le test des vertex compare
`parflat` au programme complet avec les deux modes de liaison des uniformes.

```sh
MIKUPAN_SANITIZE=address,undefined python3 -B tools/test_vita_shaders_wave2.py
MIKUPAN_SANITIZE=address,undefined python3 -B tools/test_vita_mesh_shaders.py
```

### Reproduire le GXP thermique

Le GXP thermique du port source (`8d7fc17`, 105 → 86 instructions) convertissait
le mode en entier et utilisait une deuxième lecture pour le mode 5. La v2.4.1
compare des flottants exacts. Son GXP sert de base à `reassemble_heat` dans
[le test de parité](../tools/test_vita_shaders_wave2.py). La fonction vérifie
le SHA-256 de l’entrée avant de réassembler le programme avec `gxptool`.
Les tests flottants des modes 2 à 5 pilotent directement les branches.
Aucun prédicat du programme ne porte le modificateur `onceonly`. Le test
`test_heat_reassembly` vérifie les 85 + 4 instructions et compare le GXP
réassemblé au fichier livré, octet par octet, avec `GXPTOOL` disponible.
Les modes 3 à 5 partagent la modulation. Les modes à lecture unique évitent
de préparer des coordonnées de destination inutilisées. Le bloc de rejet,
les offsets des uniformes et les cinq registres temporaires sont conservés.

Une compilation Cg seule ne reproduit pas cette optimisation USSE. Depuis
la racine, avec le `gxptool` décrit plus bas, vérifier le binaire livré ainsi.

```sh
git show 76ce5733:vita/shaders/heat_haze_f.gxp > build/heat-base.gxp
GXPTOOL="$PWD/build/gxp/gxptool" PYTHONPATH=tools python3 -B - <<'PY'
from pathlib import Path
from test_vita_shaders_wave2 import reassemble_heat
reassemble_heat(Path("build/heat-base.gxp"), Path("build/heat.gxp"))
PY
cmp build/heat.gxp vita/shaders/heat_haze_f.gxp
```

## Reproduction et limites du modèle SGX543

Depuis la racine, Python 3.10+ suffit. Pour contrôler aussi le réassemblage avec
[VitaGX, révision 44a10c8](https://github.com/Code-Grub/VitaGX/tree/44a10c847cbc2d04a3c518852f4972e636547d25/tools/gxptool),
construire une fois l’exécutable hôte dans le répertoire ignoré.

```sh
git clone https://github.com/Code-Grub/VitaGX.git build/VitaGX
git -C build/VitaGX checkout --detach 44a10c847cbc2d04a3c518852f4972e636547d25
cmake -S build/VitaGX/tools/gxptool -B build/gxp
cmake --build build/gxp
python3 -B tools/profile_vita_shaders.py --json
python3 -B tools/profile_vita_shaders.py --check
python3 -B tools/test_vita_shader_profile.py
```

Le script cherche `GXPTOOL`, puis `gxptool` dans le PATH et dans `build/gxp`.
En sa présence, `textcheck` doit retrouver chaque binaire octet pour octet et
confirmer tailles et nombres d’instructions. Le JSON détaille aussi les noms
des attributs, uniformes et samplers et la taille du tampon uniforme en mots.
Le mode `--check` vérifie le rapport et les empreintes des GXP du manifeste.
Utiliser `--write` pour régénérer le rapport depuis [le modèle](../tools/vita_shader_profile.md.in).

- Le lecteur autonome suit `gxp.c` de VitaGX pour GXP 1.5. Les offsets sont
  relatifs à leur champ. Les deux flux sont comptés séparément, sans la table
  de phases. Les lectures préchargées viennent de `texture_count` des entrées
  fragment, les lectures dépendantes du groupe USSE 28 (SMP).
- Estimation locale d’émission, **un cycle par mot de 64 bits plus le champ
  de répétition** `rpt` décrit dans `usse.c` (bits 45–44 pour les groupes
  3, 7, 9, 15 et 47–44 pour 6, 8, 10–13). Un mot double émission compte une
  fois. Les mots bruts, de contrôle et d’attente comptent chacun une fois.
  Les tailles de transfert LDR et les masques SMP ne sont pas des répétitions.
- Chaque flux est parcouru une fois, y compris les branches alternatives.
  Le secondaire peut être amorti sur plusieurs invocations. Le modèle ignore
  itérations dynamiques, prédication, latences mémoire, caches et parallélisme.
  Les cycles sont une estimation du script, sans chronométrage GPU.

## Suite du classement

| Rang | Shader | Stage | P+S | USSE | Cycles est. | T/B/PA/SA | Tex | Param./U | Octets | Usage |
|---:|---|---|---:|---:|---:|---:|---:|---:|---:|---|
| 16 | `mesh_0x12_par_v` | vertex | 83+1 | 84 | 84 | 0/0/16/114 | 0 | 14/10 | 1308 | couleur par sommet, directionnel |
| 17 | `mesh_opaque_spot_f` | fragment | 66+14 | 80 | 83 | 8/0/10/76 | 1 | 13/12 | 1296 | opaque, 2–3 spots |
| 18 | `mesh_0x12_parflat_v` | vertex | 81+1 | 82 | 82 | 0/0/16/114 | 0 | 14/10 | 1292 | couleur par sommet, directionnel plat |
| 19 | `mesh_0x2_par_v` | vertex | 81+1 | 82 | 82 | 0/0/12/114 | 0 | 13/10 | 1268 | espace local, directionnel |
| 20 | `mesh_0xA_par_v` | vertex | 80+1 | 81 | 81 | 0/0/12/102 | 0 | 12/9 | 1228 | espace monde, directionnel |
| 21 | `mesh_0x2_parflat_v` | vertex | 79+1 | 80 | 80 | 0/0/12/114 | 0 | 13/10 | 1252 | espace local, directionnel plat |
| 22 | `mesh_0xA_parflat_v` | vertex | 79+1 | 80 | 80 | 1/0/12/102 | 0 | 12/9 | 1220 | espace monde, directionnel plat |
| 23 | `mesh_cutout_spot3su_f` | fragment | 64+14 | 78 | 80 | 11/0/10/59 | 1 | 9/8 | 1184 | découpe, spot3su |
| 24 | `mesh_cutout_spot1_f` | fragment | 71+4 | 75 | 75 | 6/0/10/36 | 1 | 10/9 | 1200 | découpe, 1 spot |
| 25 | `mesh_cutout_spot3du_f` | fragment | 58+14 | 72 | 74 | 9/0/10/53 | 1 | 8/7 | 1112 | découpe, spot3du |
| 26 | `mesh_opaque_spot3su_f` | fragment | 57+14 | 71 | 73 | 11/0/10/55 | 1 | 9/8 | 1092 | opaque, spot3su |
| 27 | `heat_ghost_f` | fragment | 61+7 | 68 | 68 | 12/0/8/27 | 6 | 4/3 | 1060 | rémanence et halo du champ précédent |
| 28 | `mesh_opaque_spot1_f` | fragment | 64+4 | 68 | 68 | 6/0/10/34 | 1 | 10/9 | 1124 | opaque, 1 spot |
| 29 | `mesh_opaque_spot3du_f` | fragment | 51+14 | 65 | 67 | 9/0/10/49 | 1 | 8/7 | 1020 | opaque, spot3du |
| 30 | `mesh_0x12_diff_v` | vertex | 63+1 | 64 | 64 | 0/0/16/89 | 0 | 12/8 | 1084 | couleur par sommet, diffus |
| 31 | `mesh_0x2_diff_v` | vertex | 62+1 | 63 | 63 | 0/0/12/89 | 0 | 11/8 | 1052 | espace local, diffus |
| 32 | `mesh_0x12_diffflat_v` | vertex | 61+1 | 62 | 62 | 0/0/16/89 | 0 | 12/8 | 1068 | couleur par sommet, diffus plat |
| 33 | `mesh_0xA_diff_v` | vertex | 61+1 | 62 | 62 | 0/0/12/77 | 0 | 10/7 | 1012 | espace monde, diffus |
| 34 | `mesh_cutout_spot2su_f` | fragment | 51+11 | 62 | 62 | 5/0/10/43 | 1 | 9/8 | 1056 | découpe, spot2su |
| 35 | `mesh_0x2_diffflat_v` | vertex | 60+1 | 61 | 61 | 0/0/12/89 | 0 | 11/8 | 1036 | espace local, diffus plat |
| 36 | `mesh_0xA_diffflat_v` | vertex | 60+1 | 61 | 61 | 0/0/12/77 | 0 | 10/7 | 1004 | espace monde, diffus plat |
| 37 | `bbox_v` | vertex | 13+46 | 59 | 60 | 0/0/4/53 | 0 | 5/4 | 808 | bbox |
| 38 | `mesh_cutout_spot2du_f` | fragment | 46+11 | 57 | 57 | 3/0/10/39 | 1 | 8/7 | 992 | découpe, spot2du |
| 39 | `mesh_cutout_spot2du_f_t1` | fragment | 46+11 | 57 | 57 | 1/0/10/39 | 1 | 8/7 | 992 | découpe, 2 spots diffus, Temp 1 |
| 40 | `mesh_opaque_spot2su_f` | fragment | 44+11 | 55 | 55 | 5/0/10/39 | 1 | 9/8 | 964 | opaque, spot2su |
| 41 | `sprite_f` | fragment | 46+6 | 52 | 52 | 8/0/6/23 | 5 | 5/4 | 904 | sprite |
| 42 | `mesh_opaque_spot2du_f` | fragment | 39+11 | 50 | 50 | 3/0/10/35 | 1 | 8/7 | 900 | opaque, spot2du |
| 43 | `mesh_opaque_spot2du_f_t1` | fragment | 39+11 | 50 | 50 | 1/0/10/35 | 1 | 8/7 | 900 | opaque, 2 spots diffus, Temp 1 |
| 44 | `shadow_recv_v` | vertex | 20+28 | 48 | 48 | 0/0/4/58 | 0 | 4/3 | 736 | projection de l’ombre |
| 45 | `mesh_0x12_amb_v` | vertex | 44+1 | 45 | 45 | 0/0/16/60 | 0 | 9/5 | 844 | couleur par sommet, ambiant |
| 46 | `mesh_cutout_spot1du_f` | fragment | 37+6 | 43 | 43 | 1/0/10/31 | 1 | 8/7 | 880 | découpe, spot1du |
| 47 | `finder_blur_prefilter_f` | fragment | 28+9 | 37 | 37 | 16/0/4/14 | 9 | 2/1 | 644 | préfiltre 3×3 |
| 48 | `mesh_opaque_spot1du_f` | fragment | 30+6 | 36 | 36 | 1/0/10/27 | 1 | 8/7 | 788 | opaque, spot1du |
| 49 | `heat_deform_color_f` | fragment | 26+3 | 29 | 29 | 1/0/6/13 | 2 | 2/1 | 624 | heat deform color |
| 50 | `mesh_cutout_fast_f` | fragment | 25+4 | 29 | 29 | 3/0/4/17 | 1 | 4/3 | 636 | découpe, sans spot |
| 51 | `mesh_cutout_fast_f_t2` | fragment | 25+4 | 29 | 29 | 2/0/4/17 | 1 | 4/3 | 636 | découpe, sans spot, Temp 2 |
| 52 | `mesh_cutout_fast_tex0_f` | fragment | 22+4 | 26 | 26 | 2/0/4/17 | 1 | 4/3 | 612 | découpe, sans spot, texture UNORM sans désaturation |
| 53 | `shadow_recv_f` | fragment | 21+2 | 23 | 23 | 6/0/4/13 | 1 | 2/1 | 540 | masque du récepteur |
| 54 | `mesh_opaque_fast_f` | fragment | 18+4 | 22 | 22 | 3/0/4/13 | 1 | 4/3 | 544 | opaque, sans spot |
| 55 | `mesh_opaque_fast_f_t2` | fragment | 18+4 | 22 | 22 | 2/0/4/13 | 1 | 4/3 | 544 | opaque, sans spot, Temp 2 |
| 56 | `finder_blur_composite_f` | fragment | 19+2 | 21 | 21 | 4/0/2/20 | 1 | 2/1 | 580 | vignettage |
| 57 | `mesh_mirror_f` | fragment | 15+5 | 20 | 20 | 0/0/6/17 | 2 | 4/2 | 576 | mesh mirror |
| 58 | `mesh_opaque_fast_tex0_f` | fragment | 15+4 | 19 | 19 | 2/0/4/13 | 1 | 4/3 | 520 | opaque, sans spot, texture UNORM sans désaturation |
| 59 | `heat_particle_color_f` | fragment | 17+0 | 17 | 17 | 3/0/4/21 | 1 | 4/3 | 596 | heat particle color |
| 60 | `postprocess_band_f` | fragment | 13+4 | 17 | 17 | 4/0/6/10 | 1 | 2/1 | 496 | postprocess band |
| 61 | `postprocess_negative_f` | fragment | 13+4 | 17 | 17 | 0/0/8/7 | 1 | 2/1 | 448 | postprocess negative |
| 62 | `postprocess_grade_f` | fragment | 16+0 | 16 | 16 | 0/0/8/4 | 1 | 2/1 | 412 | postprocess grade |
| 63 | `movie_yuv_f` | fragment | 13+2 | 15 | 15 | 1/0/8/7 | 3 | 5/2 | 528 | movie yuv |
| 64 | `untex_f` | fragment | 14+0 | 14 | 14 | 1/0/4/7 | 0 | 1/1 | 380 | untex |
| 65 | `mesh_shadow_caster_f` | fragment | 10+3 | 13 | 13 | 0/0/4/9 | 1 | 2/1 | 448 | émetteur texturé |
| 66 | `shadow_sil_v` | vertex | 13+0 | 13 | 13 | 0/0/4/17 | 0 | 2/1 | 364 | projection silhouette |
| 67 | `sprite_v` | vertex | 9+0 | 9 | 12 | 0/0/12/1 | 0 | 3/0 | 344 | sprite |
| 68 | `sprite_alpha_f` | fragment | 10+0 | 10 | 10 | 0/0/4/3 | 1 | 1/0 | 372 | sprite alpha |
| 69 | `untex_v` | vertex | 8+0 | 8 | 10 | 0/0/8/1 | 0 | 2/0 | 316 | untex |
| 70 | `sprite_cutout_f` | fragment | 9+0 | 9 | 9 | 0/0/4/3 | 1 | 1/0 | 364 | sprite cutout |
| 71 | `hall_blur_pair_f` | fragment | 7+0 | 7 | 7 | 0/0/12/1 | 2 | 2/0 | 372 | flou temporel, deux images |
| 72 | `postprocess_invert128_f` | fragment | 7+0 | 7 | 7 | 0/0/4/1 | 1 | 1/0 | 328 | postprocess invert128 |
| 73 | `clear_v` | vertex | 4+2 | 6 | 6 | 0/0/4/4 | 0 | 2/1 | 296 | clear |
| 74 | `heat_pair_f` | fragment | 6+0 | 6 | 6 | 0/0/2/4 | 1 | 1/0 | 328 | heat pair |
| 75 | `postprocess_fast_f` | fragment | 5+0 | 5 | 5 | 0/0/8/0 | 1 | 1/0 | 296 | postprocess fast |
| 76 | `clear_f` | fragment | 2+0 | 2 | 2 | 0/0/2/4 | 0 | 1/1 | 232 | clear |
| 77 | `finder_dither_boost_f` | fragment | 2+0 | 2 | 2 | 0/0/4/0 | 1 | 1/0 | 272 | tramage du viseur |
| 78 | `shadow_sil_f` | fragment | 2+0 | 2 | 2 | 0/0/2/0 | 0 | 0/0 | 196 | silhouette |
| 79 | `sprite_fast_f` | fragment | 2+0 | 2 | 2 | 0/0/4/0 | 1 | 1/0 | 272 | sprite fast |
| 80 | `untex_positive_f` | fragment | 2+0 | 2 | 2 | 0/0/4/0 | 0 | 0/0 | 212 | untex positive |
