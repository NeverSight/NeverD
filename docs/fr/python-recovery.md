**Langues** : [English](../python-recovery.md) | [简体中文](../zh-CN/python-recovery.md) | [繁體中文](../zh-TW/python-recovery.md) | [日本語](../ja/python-recovery.md) | [한국어](../ko/python-recovery.md) | [Français](python-recovery.md) | [Deutsch](../de/python-recovery.md) | [Español](../es/python-recovery.md) | [Italiano](../it/python-recovery.md) | [Русский](../ru/python-recovery.md) | [العربية](../ar/python-recovery.md)

[← Index de la documentation](README.md)

# Récupération des artefacts Python

Déposez le fichier dans [l’atelier](gui.md) pour lire côte à côte le code source et les instructions d’origine.

> Cette page résume le [guide anglais](../python-recovery.md). Elle conserve les commandes, les entrées prises en charge, le tableau des versions de CPython, les champs et limites du rapport et les commandes de qualification ; le détail de la couverture par fixture reste dans le guide anglais.

Utilisez **Palette de commandes → Récupérer le code source Python…** ou `neverd python` pour examiner un fichier ou un répertoire PyInstaller. Les deux emploient le même lecteur C++ hors ligne et le même rapport `language-recovery-v1`. Le lecteur traite les objets code comme des données : la reconstruction n’exige ni interpréteur Python ni outil de packaging.

```sh
neverd python module.pyc
neverd python module.pyc --json -o report.json
neverd python module.pyc --function=1 -o function.py
neverd python dist/game --json -o components.json
neverd python dist/game --component=7 --json -o module-report.json
neverd python dist/game --component=7 --function=1 -o member-function.py
neverd python dist/game --native=12 -o extension.so
neverd python entry.marshal --profile=cpython-3.10
```

Les identifiants de composant se lisent dans l’inventaire ; les identifiants de fonction appartiennent au rapport du composant sélectionné ou des scripts d’entrée. La vue de paquet par défaut affiche les scripts d’entrée et sélectionne le dernier script dans l’ordre d’exécution. Sélectionnez un module pour demander ses propres fonctions, ou une instruction pour atteindre sa ligne reconstruite lorsqu’elle existe. **Éléments probants** expose les mêmes diagnostics et correspondances que le JSON. La copie et l’export du source portent sur la fonction sélectionnée, l’export du rapport inclut l’inventaire complet de la requête, et tout export vers un fichier exige un nouveau chemin. Ctrl+C ou **Annuler** arrête le travail.

Un export de code source Python réussit lorsque le corps demandé est disponible, et l’export JSON réussit pour les rapports complets de source, de désassemblage et d’inventaire. Un travail partiel ou en échec écrit aussi son JSON de diagnostic et renvoie un état non nul. La commande native exporte les octets sélectionnés après avoir revérifié leur SHA-256, ouvre une session d’analyse native ordinaire et affiche les fonctions découvertes ; **Ouvrir dans l’analyse native…** effectue la même vérification d’identité avant d’ouvrir le fichier dans l’atelier.

## Entrées

| Fichier | Indices et résultat |
| --- | --- |
| `.py` d’origine | `extracted_source`. Les exports préservent les octets exacts, y compris le BOM et les fins de ligne. UTF-8, ASCII et Latin-1 disposent d’une vue texte ; les autres encodages conservent des octets exportables et un diagnostic d’affichage. |
| `.pyc` | Le nombre magique détermine les dispositions des objets code, des opcodes et de la table des lignes, et les en-têtes d’horodatage ou d’empreinte gardent leurs propres champs. La fraîcheur du fichier source exige l’original correspondant. |
| Code marshal brut | Un fichier `.marshal` exige un profil CPython qualifié, indiqué explicitement. Le code empaqueté tire sa version du cookie qui l’englobe ou du nombre magique PYZ, et des indices contradictoires produisent un diagnostic. |
| PyInstaller onefile, onedir, CArchive et PYZ | Les noms, étendues et chevauchements des membres sont validés avant le dépliage des membres zlib. L’inventaire couvre les scripts d’entrée, modules, paquets, données et images natives ; les dépendances externes gardent leurs noms de paquet et de membre, avec `missing_member` pour les entrées non résolues. |
| Cython, Nuitka et autres images natives | Les objets Mach-O, ELF et PE valides sont routés vers le backend natif, et un symbole `PyInit_` identifie un indice d’extension. Une image dépouillée de ses symboles peut ne conserver que son format natif. |
| Ren’Py | Le profil `renpy` accepte les sources Python prises en charge, le bytecode sur disque et les membres PyInstaller accompagnés d’indices de version. Les conteneurs de scripts Ren’Py (`.rpyc`) ne sont pas pris en charge. |

## Tableau des versions de CPython

Chaque ligne utilise un fichier de bytecode produit par l’interpréteur CPython indiqué. La fixture contient un module, deux objets code imbriqués, de l’arithmétique et une condition ; le désassemblage du compilateur fournit des décalages d’octets et des mnémoniques indépendants, et l’exécution du module reconstruit sur le même interpréteur vérifie les deux branches et les résultats des fonctions. Un nombre magique identifie une disposition sur disque, et plusieurs versions correctives peuvent le partager.

| CPython | Générateur testé | Octets magiques, dans l’ordre du fichier |
| --- | --- | --- |
| 0.9.8 | 0.9.8 | 94 94 94 00 |
| 0.9.9 | 0.9.9 | 01 99 99 00 |
| 1.0 | 1.0.1 | 02 99 99 00 |
| 1.1 | 1.1.1 | 03 99 99 00 |
| 1.2 | 1.2 | 03 99 99 00 |
| 1.3 | 1.3 | 89 2e 0d 0a |
| 1.4 | 1.4 | 04 17 0d 0a |
| 1.5 | 1.5.2 | 99 4e 0d 0a |
| 1.6 | 1.6 | fc c4 0d 0a |
| 2.0 | 2.0.1 | 87 c6 0d 0a |
| 2.1 | 2.1.3 | 2a eb 0d 0a |
| 2.2 | 2.2.3 | 2d ed 0d 0a |
| 2.3 | 2.3.7 | 3b f2 0d 0a |
| 2.4 | 2.4.6 | 6d f2 0d 0a |
| 2.5 | 2.5.6 | b3 f2 0d 0a |
| 2.6 | 2.6.9 | d1 f2 0d 0a |
| 2.7 | 2.7.18 | 03 f3 0d 0a |
| 3.0 | 3.0.1 | 3b 0c 0d 0a |
| 3.1 | 3.1.5 | 4f 0c 0d 0a |
| 3.2 | 3.2.6 | 6c 0c 0d 0a |
| 3.3 | 3.3.7 | 9e 0c 0d 0a |
| 3.4 | 3.4.10 | ee 0c 0d 0a |
| 3.5 | 3.5.0, 3.5.10 | 16 0d 0d 0a, 17 0d 0d 0a |
| 3.6 | 3.6.15 | 33 0d 0d 0a |
| 3.7 | 3.7.17 | 42 0d 0d 0a |
| 3.8 | 3.8.20 | 55 0d 0d 0a |
| 3.9 | 3.9.6 | 61 0d 0d 0a |
| 3.10 | 3.10.16 | 6f 0d 0d 0a |
| 3.11 | 3.11.11 | a7 0d 0d 0a |
| 3.12 | 3.12.8 | cb 0d 0d 0a |
| 3.13 | 3.13.3 | f3 0d 0d 0a |
| 3.14 | 3.14.5 | 2b 0e 0d 0a |
| 3.15 | 3.15.0 | 52 0e 0d 0a |

- CPython 1.1 et 1.2 partagent la même signature sur disque et la même disposition des instructions : la détection automatique signale les deux candidats, et un profil explicite choisit le générateur enregistré. CPython 0.9.8 omet les noms de code, de sorte que les noms de fonction proviennent d’une affectation englobante démontrée.
- Les fonctions imbriquées se sélectionnent indépendamment, et leurs rapports indiquent si les valeurs par défaut des paramètres proviennent d’une liaison de la fonction englobante ou si seuls les noms de paramètres de l’objet code étaient disponibles. Un opérande manquant, une instruction non prise en charge ou une région de nettoyage non démontrée porte un diagnostic propre à la fonction, et les fonctions sœurs qualifiées restent accessibles.
- CPython 3.11 et les versions suivantes conservent les étendues de cache sur disque, les données de position et les régions de la table d’exceptions. Les fonctions qui sortent des règles de source vérifiées conservent leurs indices d’instructions décodés.

## Lire le rapport

- `components` stocke le nom logique du membre, son parent, son identifiant, sa taille, le SHA-256 de son contenu et son backend ; les membres compressés enregistrent aussi leur taille et leur empreinte stockées. `stored_offset` est relatif au conteneur immédiat, tandis que `stored_file_offset` et `data_file_offset` sont présents lorsque la position physique dans un fichier support est connue. La racine onedir hache les noms ordonnés et les identités de fichier.
- `functions` donne les décalages de l’objet code et du bytecode dans le composant déplié ; lorsque le décodage est terminé, chaque instruction a un PC en octets, un décalage dans le composant, une longueur encodée et des successeurs de flot de contrôle validés. `original_line` renvoie à la table des lignes du compilateur et `source_line` à la fonction affichée. Pour 3.11, `opcode_pc` identifie l’opcode après d’éventuels préfixes d’opérande, `cache_units` compte les cellules de deux octets qui suivent et `exception_regions` donne les plages d’octets protégées semi-ouvertes, les cibles des gestionnaires, la profondeur de déroulement et l’indicateur d’instruction sauvegardée.
- Une instruction dont l'opérande désigne une entrée de l'objet code porte `argument` : la constante écrite en Python, le nom, la variable locale, de cellule ou libre, la comparaison, ou l'opérateur de `BINARY_OP`, `IS_OP` et `CONTAINS_OP`. Une entrée de plus de 48 octets est désignée par sa place, par exemple `constants[6]`. Chaque fonction liste les tables que ses opérandes indexent : `constants` (chacune affichée jusqu'à 1 024 octets et marquée là où elle est coupée, `null` au-delà des 256 Kio de texte de constantes du travail, avec `constants_complete: false`), `names`, `locals` et, avant 3.11, `cells` et `free`.
- `reconstructed_source` et `extracted_source` publient du source de provenance distincte, et `disassembly_only` publie les indices décodés. `available` identifie un module empaqueté sélectionnable et `metadata_only` décrit l’inventaire ou une route native. Les issues partielles, mal formées, non prises en charge, manquantes, annulées, d’E/S et de budget conservent des états explicites. Pour une extraction qui préserve les octets, `source_base64` l’emporte sur le texte d’affichage facultatif.
- Un travail admet 256 Mio d’entrées, 32 Mio par membre décompressé et 128 Mio d’expansion cumulée. Les autres bornes sont 4 096 composants, une profondeur de 64, 131 072 objets et emplacements marshal, 1 024 objets code, 16 384 mots d’instruction, 1 Mio de budget de travail sur le source et 4 Mio de rapport sérialisé. Un diagnostic de budget identifie le travail qui n’a pas pu aboutir.

## Reproduire la qualification

- Les sources propres et les manifestes de `unittests/python/fixtures` enregistrent la version du générateur, la plateforme, l’architecture, les options de compilation, les empreintes, les octets et des observations indépendantes des instructions. Le CTest habituel utilise les artefacts stockés et n’a besoin d’aucun générateur ; la comparaison de comportement ne vaut que pour ces programmes contrôlés.
- Avec CPython 3.10.16, `python unittests/python/qualify.py --neverd /path/to/neverd` compare les observations issues de la recompilation de l’original propre et de son texte reconstruit, avec la même optimisation. Ajoutez `--check-producer` (avec PyInstaller 6.16.0 et Clang) pour régénérer les entrées du manifeste, et `--bundles` pour construire des distributions onefile et onedir complètes. Avec CPython 3.11.11, `python unittests/python/qualify311.py` reproduit la disposition sur disque et la référence de déroulement.
- Pour chaque entrée de `fixtures/releases.json`, exécutez `python3 unittests/python/qualify_releases.py /path/to/python EXACT_VERSION --cli /path/to/neverd`. La commande régénère le bytecode propre, compare les décalages et les noms d’instructions et n’exécute que le programme de test reconstruit.

Les dispositions du bytecode, des positions, des exceptions et du packaging dépendent de la version. Références : [désassemblage de CPython 3.10](https://docs.python.org/3.10/library/dis.html), [désassemblage de CPython 3.11](https://docs.python.org/3.11/library/dis.html), [encodage des positions de 3.11](https://github.com/python/cpython/blob/v3.11.11/Objects/locations.md), [tables d’exceptions de 3.11](https://github.com/python/cpython/blob/v3.11.11/Objects/exception_handling_notes.txt), [PEP 552](https://peps.python.org/pep-0552/), [PEP 626](https://peps.python.org/pep-0626/) et [formats d’archive PyInstaller](https://pyinstaller.org/en/stable/advanced-topics.html#inspecting-archives).
