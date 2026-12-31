**Langues** : [English](../architecture-plugins.md) | [简体中文](../zh-CN/architecture-plugins.md) | [繁體中文](../zh-TW/architecture-plugins.md) | [日本語](../ja/architecture-plugins.md) | [한국어](../ko/architecture-plugins.md) | [Français](architecture-plugins.md) | [Deutsch](../de/architecture-plugins.md) | [Español](../es/architecture-plugins.md) | [Italiano](../it/architecture-plugins.md) | [Русский](../ru/architecture-plugins.md) | [العربية](../ar/architecture-plugins.md)

[← Index de la documentation](README.md) · [Python SDK](python-plugins.md)

# Écrire un plugin d’architecture

Un plugin de processeur peut définir le format du fichier, les registres, la longueur des
instructions, le désassemblage et la sémantique LowIR. Inutile d’ajouter un processeur au
cœur de NeverD. Enregistrez le plugin une fois, puis ouvrez vos fichiers dans l’atelier
habituel. Passez du désassemblage au graphe avec Espace et au pseudo-code avec F5.

En ligne de commande, `neverd arch` ne charge que le fichier Python désigné par `--plugin`.
Il ne parcourt pas le répertoire des plugins et n’ouvre pas les données comme un exécutable
natif. **Vérifiez le code avant de lui faire confiance** : même `--list` importe le module
avec vos droits.

<!-- i18n-section: examples -->
## Essayer les deux exemples

Préparez une [compilation Release](../../CONTRIBUTING.md#choose-a-build-profile) avec
`NEVERD_BUILD_SHARED=ON`, `NEVERD_ENABLE_PYTHON_PLUGINS=ON` et les fichiers de développement
de CPython 3.10 ou ultérieur. Activez `NEVERD_BUILD_GUI=ON` pour l’atelier. Pour la ligne de
commande seule, omettez les cibles `neverd-gui` et `neverd-worker`. Lancez les commandes à la
racine du dépôt avec des noms de sortie libres. Avec un paquet installé, sautez la compilation
et adaptez `nd` et `sdk` à l’exécutable et au SDK Python de la même distribution.

```sh
python3 scripts/build.py build-release --target neverd neverd-gui neverd-worker --parallel 4
nd=build-release/bin/neverd
sdk=build-release/bin/sdk/python

python3 -c 'open("tiny8.bin", "xb").write(bytes.fromhex("10 29 20 01 ff"))'
"$nd" arch --plugin "$sdk/examples/tiny_arch.py" tiny8.bin

python3 "$sdk/fixtures/architecture_demo.py" zen2-demo.bin
zen="$sdk/examples/zenella.py"
"$nd" arch --plugin "$zen" --list
"$nd" arch --plugin "$zen" --view disasm zen2-demo.bin
"$nd" arch --plugin "$zen" --view lowir zen2-demo.bin
"$nd" arch --plugin "$zen" --view cfg zen2-demo.bin
"$nd" arch --plugin "$zen" zen2-demo.bin
"$nd" arch --plugin "$zen" --view report --json -o report.json zen2-demo.bin
```

[Tiny8](../../pluginsdk/python/examples/tiny_arch.py) place 41 dans `acc`, ajoute 1 puis revient.
[Le second exemple](../../pluginsdk/python/fixtures/architecture_demo.py) est **un jeu de données
synthétique pour l’analyseur, pas une mise à jour du processeur**. Dans `uc_1fc0`, l’opération
`rdx = rax - 42` met à jour `uc_zf` selon que le résultat est nul ou non. S’il est nul,
`rcx = rax ^ 0x55` ; sinon, `rcx = rax + 1`. Les opérations se font modulo 2⁶⁴. La fonction
renvoie l’état d’achèvement défini par l’ABI, pas `rcx`.

La liste linéaire compte 320 enregistrements, emplacements inutilisés compris. Sur les
2304 octets mappés, 72 sont accessibles : 3 blocs, 10 instructions dont 2 mots de séquence.

```text
[0x380, 0x398) -> 0x3a4, 0x398
[0x398, 0x3a4) -> exit
[0x3a4, 0x3c8) -> exit
```

<!-- i18n-section: workbench -->
## Ouvrir l’exemple dans l’atelier

1. Dans la même version de NeverD, choisissez **Plugins → Gestionnaire de plugins… →
   Enregistrer un processeur…**. Sélectionnez `sdk/python/examples/zenella.py`, vérifiez le
   chemin et confirmez votre confiance. Il ne s’agit pas d’un manifeste de processus pour
   l’interface graphique. Le fichier généré suffit, sans rapport CLI ni visionneuse distincte.
2. Ouvrez `zen2-demo.bin` avec **Fichier → Ouvrir**. L’en-tête sélectionne
   **Zenella — amd_zen2_ucode**. Gardez le décalage et le point d’entrée par défaut. Dans
   « Fonctions », ouvrez `uc_1fc0` et repérez `mov.q rcx, rax` à l’adresse `0x380`.
3. Appuyez sur **Espace** dans le désassemblage. Le bloc contenant `0x390` mène à `0x398` et
   `0x3a4`. Appuyez sur **F5** pour la fonction courante. Cherchez une incrémentation sur une
   branche et un XOR avec `0x55` sur l’autre. Le graphe et le pseudo-code reposent sur les
   opérations validées, pas sur le texte du désassemblage. Placez le curseur sur le XOR et
   appuyez sur **Tab** pour revenir à l’instruction située à `0x3a4`.
4. Enregistrez aussi `examples/tiny_arch.py`. À l’ouverture de `tiny8.bin`, choisissez
   **Tiny8 — tiny8** manuellement. Le PC `0x0` est valide. F5 montre que `state->acc` vaut `0x2A`.

L’enregistrement mémorise un **chemin local**. Un script activé peut s’exécuter dès
l’identification du fichier dans le processus d’analyse, sans bac à sable. La désactivation ou
la suppression de l’enregistrement ne supprime pas le fichier. Rouvrez l’entrée après toute
modification. Le fichier `load.json` du projet conserve le nom du plugin, l’identifiant de
l’ISA, le décalage du conteneur et l’éventuelle entrée logique, jamais un chemin Python.
Sur une autre machine, enregistrez d’abord une copie de confiance. L’entrée est un PC logique,
par exemple `0x3a4` pour le second paquet, sans ajouter le décalage du conteneur.

L’atelier propose le désassemblage, le CFG accessible, LowIR et le code source. Il ne suppose
aucune ABI native et n’active ni la décompilation rapide native ni les correctifs en assembleur.
Un plugin limité au désassemblage ne fournit ni CFG ni pseudo-code. Si le décodage s’arrête,
la liste conserve le début décodé et affiche la raison. NeverD ne devine pas la sémantique
manquante. Pour porter une architecture, adaptez le mappage, le décodeur et la sémantique,
pas les imports de Binary Ninja. Les deux exemples utilisent uniquement le SDK NeverD et la
bibliothèque standard Python.

<!-- i18n-section: authoring -->
## Créer son propre processeur

Copiez [Tiny8](../../pluginsdk/python/examples/tiny_arch.py) dans `mine.py` à la racine du dépôt.
Remplacez le nom `Tiny8` par `TinySub` et l’identifiant `tiny8` par `tiny_sub`. Pour ajouter
la soustraction, ajoutez `0x21` au tuple qui suit `if opcode not in` dans `decode`, puis
insérez ces deux lignes juste après `n = data[1]` en conservant les quatre espaces de retrait.

```python
    if opcode == 0x21:
        return Instruction(2, f"sub acc, {n}", (op("INT_SUB", ACC, const(n, 1), out=ACC),))
```

```sh
python3 -c 'open("tiny-sub.bin", "xb").write(bytes.fromhex("10 29 21 01 ff"))'
"$nd" arch --plugin ./mine.py tiny-sub.bin
```

Ces octets représentent `41 - 1`. Enregistrez `mine.py` et ouvrez `tiny-sub.bin` avec
**TinySub — tiny_sub**. La CLI et F5 doivent toutes deux donner `0x28` dans `state->acc`.
Adaptez ensuite `load` et `decode` à votre format et à votre jeu d’instructions.
Aucune recompilation ni installation de Binary Ninja n’est nécessaire.

1. Décorez une sous-classe de `ArchitecturePlugin` avec
   `@Plugin(name=..., version=..., type=PluginType.PROCESSOR)`. Définissez `architectures`
   comme un tuple de descripteurs `Architecture` aux identifiants distincts. Un fichier peut
   proposer plusieurs ISA. Omettez les registres pour le désassemblage seul. N’implémentez
   `probe(data)` que si le contenu permet une identification fiable. Renvoyez l’identifiant
   enregistré ou `None`. Sans détection, la sélection manuelle reste possible.
2. Déclarez les champs `Register(name, offset, size)` par décalage croissant en octets, sans
   chevauchement. Utilisez des identifiants C distincts non réservés et des tailles de 1, 2, 4
   ou 8 octets. Le dernier champ fixe la fin du banc. `reg.view(2, 1)` ne touche que les octets
   1 et 2. Si l’ISA efface les octets supérieurs, émettez une extension explicite.
3. `load(data, architecture)` reçoit les octets à partir du décalage choisi et un identifiant
   facultatif. Validez le conteneur, refusez les choix ambigus et renvoyez
   `ArchitectureImage(isa, code, decode, base=..., labels=..., metadata=...)`.
   `base` est le PC logique de `code[0]`. Les étiquettes désignent aussi des PC logiques.
   Si le code est une tranche exacte de `data`, donnez sa position relative avec `file_offset=...`.
   Le SDK vérifie les octets et déduit zéro pour l’entrée entière inchangée. Omettez ce champ
   pour le code transformé. Les métadonnées doivent être compatibles JSON. Décrivez les plages
   ordonnées et disjointes par rapport à `data` avec `regions=(FileRegion(name, offset, size, kind), ...)`.
   La vue `info` ajoute le décalage du conteneur pour indiquer les positions absolues.
4. `decode(window, pc)` reçoit jusqu’à 4096 octets de la plage courante et renvoie
   `Instruction(size, text, (op(...), ...))`. Les appels ne suivent pas forcément l’ordre
   des adresses. Consultez les octets mappés et le PC, pas le dernier appel, pour connaître
   les encodages voisins. Respectez l’ordre des octets de l’ISA ; le banc reste petit-boutiste.
5. `const(value, size)` décrit un motif de bits non signé ; `temp(byte_offset, size)` est
   temporaire et propre à l’instruction. Un `COND_BR` direct attend une cible de huit octets
   et une condition d’un octet. `RETURN` termine le chemin. Voir le
   [contrat des opérations](../bytecode-profiles.md#semantic-contract). Si seule la taille
   est connue, renvoyez `Instruction(size, text, unsupported=reason)`. Sinon, si la taille
   elle-même est inconnue, levez `ValueError`. N’inventez jamais de NOP.
6. Par défaut, une fonction va de l’entrée à la fin du mappage. Pour plusieurs fonctions,
   déclarez des intervalles disjoints à borne supérieure exclue avec
   `functions=(FunctionRange(entry, end, name), ...)` et nommez les appels directs externes
   avec `bindings={pc: name}`. Si vous choisissez une entrée, les autres fonctions déclarées
   sont des cibles d’appel nommées.

Le SDK partage son décodeur avec les [profils de bytecode externes](../bytecode-profiles.md).
NeverD vérifie les largeurs, les flux de données temporaires, les cibles, les chevauchements
et les liaisons d’appel. Il construit les blocs LowIR accessibles avant de convertir les accès
aux registres selon l’ABI d’état. Le résultat reflète le plugin, sans prouver sa conformité au matériel.

<!-- i18n-section: interfaces -->
## Vues et interfaces

| Option | Résultat |
| --- | --- |
| `--list` | Identifiants, ordre des octets, capacités de désassemblage et de traduction, sans entrée |
| `--view info` | Régions, mappage, champs, étiquettes, plages déclarées et métadonnées |
| `--view disasm` | Liste linéaire et motifs de refus des enregistrements de longueur connue |
| `--view check` | Validation native et décompte des instructions accessibles, sans exécution |
| `--view lowir` | Instructions accessibles validées et opérations scalaires du plugin |
| `--view cfg` | Blocs semi-ouverts et PC logiques successeurs avant conversion vers l’ABI |
| `--view xrefs` | Sauts et appels directs par PC source, hors passage implicite à la suite |
| `--view pseudocode` (par défaut) | HighC avec champs de registres, à lire et non à compiler |
| `--view report --json` | Pseudo-code, CFG, références directes et désassemblage accessible en un parcours |
| `--view highc` / `--view llvmc` | C avec banc d’octets fourni par l’appelant ; `--optimize` uniquement avec `llvmc` |

`--arch ID` sélectionne l’ISA, `--offset N` la position du conteneur et `--entry PC` l’entrée logique
(en décimal ou avec `0x`). `--entry 0x3a4` sélectionne seulement le second paquet. `--json` produit
des champs structurés ; `-o PATH` crée un fichier neuf. Une opération accessible non prise en
charge fait échouer toute la récupération sans code partiel. L’entrée est limitée à 64 Mio.
L’outil n’exécute ni les instructions ni le C généré. Dans le C, `LOAD` et `STORE` utilisent des
**adresses hôtes** fournies par l’appelant, pas de la mémoire invitée mappée. Voir la
[sémantique de l’état](../bytecode-profiles.md#semantic-contract).

En Python, `plugin.analyze(data, view="report", ...)` renvoie un dictionnaire. Le SDK suffit pour
`list`, `probe`, `info` et `disasm`. Pour la récupération, utilisez l’hôte intégré ou importez
`HostAPI` de `neverd_plugin.ffi` et passez `api=HostAPI(ctypes.CDLL(path_to_matching_libneverd))`.
Avec l’[API C](../../include/neverd/sdk/NeverDCAPIPlugin.h), appelez
`neverd_plugins_architecture_json_v1` après `neverd_plugins_load_file` et `neverd_plugins_init`.
Envoyez `{"schemaVersion":1,"view":"report"}` avec, au besoin, `architecture`, `entry`, `offset`
et `optimize`. Un pointeur nul signale une erreur de l’hôte (`neverd_last_error`). Sinon, lisez
`ok` et `text` ou `error` dans le JSON. Libérez la chaîne avec `neverd_free_string` et arrêtez les plugins.

Pour la **session de fichier** de l’atelier, chargez et initialisez le plugin sur cette session.
Passez `{"loader":"plugin","plugin":"Zenella","processor":"amd_zen2_ucode"}` à
`neverd_session_set_load_options`, puis appelez `neverd_session_load`. Utilisez les PC logiques avec
`neverd_function_disasm_json`, `neverd_cfg_json` et `neverd_decompile`. Gardez le plugin initialisé
jusqu’à la fin des requêtes.

<!-- i18n-section: zenella -->
## Exemple Zenella et limites

L’adaptateur [zenella.py](../../pluginsdk/python/examples/zenella.py) utilise le décodeur [Kaya Ercihan · Zenella v2.2.0](https://github.com/amd-zenith/zenella/tree/687d821f7670761a7512ee3bbe2d5e51b849a8d5) fourni (GPL-3.0-only). Conservez le répertoire [neverd_zenella](../../pluginsdk/python/neverd_zenella/NOTICE) à côté de `examples` dans le SDK Python. Seul l’adaptateur doit être enregistré. Binary Ninja n’est pas nécessaire.

Ouvrez les exemples par **Fichier → Ouvrir**. Pour une mise à jour intégrée, indiquez le décalage de son en-tête. **Extensions → Zenella** affiche les rapports en lecture seule de la session. Les tables sont des données. Changer de fichier efface le rapport.

- `amd_zen1_ucode`, `amd_zen2_ucode` : sélectionnez un des 64 paquets dans les fonctions. Espace et F5 suivent aussi les sauts vers les paquets précédents. `listing` affiche les directives ZenUtils et 44 registres de correspondance logiques. Les 392 octets d’état contiennent 32 registres, 16 bases de segments et deux groupes de drapeaux. MOVXY conditionnel, décalages et rotations variables passent en LowIR. La récupération s’arrête pour les effets inconnus, SCL/SCR et les transferts vers la ROM externe.
- `amd_prezen_ucode` : sur K8/K10, comparez les triades stockées à `0x40` au miroir décodé à `0x15000`. Espace affiche les branches et chemins des gestionnaires. Les effets sur les données sont inconnus : pas de F5.
- `amd_zen5_ucode` : `layout` et `structure` montrent le CPUID, les tables de correspondance et de masques, les opérandes supposés, les suites NOP et la finalisation. `flow` et `flow-detail` sont des rapports expérimentaux d’ordre des séquences, pas un CFG ni du pseudo-code. Le contenu chiffré reste opaque.

Laissez les options du processeur vides pour suivre le chargeur (0x8015 : 31+31 mots, corps à 0x420 ; 0x8010 : recherche de deux parts égales). Rouvrez avec une option ci-dessous pour comparer. En ligne de commande, ajoutez la même chaîne après l’identifiant et le deux-points. Les exemples synthétiques n’installent et n’exécutent aucune mise à jour.

`layout=auto|loader|exact|scan|tail|sample-420|zentool|raw` ·
`layout=manual,split=31:31` · `base=auto|none|0x1f00` · `diagnostics=off`

```sh
python3 "$sdk/fixtures/architecture_demo.py" --profile zen1 zen1-demo.bin
python3 "$sdk/fixtures/architecture_demo.py" --profile prezen prezen-demo.bin
python3 "$sdk/fixtures/architecture_demo.py" --profile zen5 zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:listing zen1-demo.bin
"$nd" arch --plugin "$zen" --view cfg prezen-demo.bin
"$nd" arch --plugin "$zen" --view plugin:structure --json -o zen5.json zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:scan-boundary zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:flow zen5-demo.bin
"$nd" arch --plugin "$zen" --arch amd_zen5_ucode:layout=manual,split=31:31,base=none --view plugin:flow-detail zen5-demo.bin
```

Dans votre extension, `roots` indique les entrées nommées d’une plage partagée, `data_base` les données stockées et `reports` les textes nommés. Avec `graph_only=True`, une entrée absente de `transfers` continue, `()` arrête, une paire donne la cible puis la suite. L’indication `configuration` active `load_configured`.
