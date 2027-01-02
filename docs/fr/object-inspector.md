**Langues**: [English](../object-inspector.md) | [简体中文](../zh-CN/object-inspector.md) | [繁體中文](../zh-TW/object-inspector.md) | [日本語](../ja/object-inspector.md) | [한국어](../ko/object-inspector.md) | [Français](object-inspector.md) | [Deutsch](../de/object-inspector.md) | [Español](../es/object-inspector.md) | [Italiano](../it/object-inspector.md) | [Русский](../ru/object-inspector.md) | [العربية](../ar/object-inspector.md)

[← Index de la documentation](README.md)

# Inspecteur d’objets

> Ce guide couvre l’inspection et les modifications contrôlées. La matrice complète par profil, les références et le détail des mesures figurent dans le [guide anglais](../object-inspector.md).

L’inspecteur d’objets lit la structure enregistrée d’un artefact local avant l’analyse du programme. La CLI, l’API C version 1 et l’atelier Qt partagent les requêtes, identifiants de champs, coordonnées, diagnostics et règles de validation. (`neverd_object_inspector_json_v1`)

## Preuves de version Unreal Engine

Ouvrez un asset ou `Build.version` dans **Inspecteur d’objets → En-têtes**. Pour un module Windows, choisissez **Informations de version**. Les mêmes lignes sont disponibles dans la CLI et via l’API C de l’inspecteur d’objets.

```sh
neverd objdump example.uasset --headers --json
neverd objdump Build.version --headers
neverd objdump Example.dll --table=version --json
```

- `summary.unreal_file` identifie une correspondance exacte de fichier SHA-256 dans la [base d’empreintes](https://github.com/NeverSight/signatures/blob/439771a8a48f512bda1cd4870a57cb8a018dae40/engines/unreal/fingerprints.json). Les témoins UE1 et UE2 sont marqués `out_of_scope`. La correspondance d’un fichier n’identifie jamais les autres fichiers de son répertoire.
- `summary.unreal_serialization` liste les séries candidates pour un préfixe de version de paquet petit-boutiste. Une valeur partagée par plusieurs versions ou contestée par les tables sources reste ambiguë. Une balise seule ne peut pas établir l’identité UDK. Ce lecteur ne valide pas le reste de l’asset.
- `summary.unreal_build` enregistre une déclaration de manifeste, y compris un JSON compact qui commence par une clé d’objet. Une liste de changements nulle apparaît comme null. `summary.unreal_module` sur la page de version PE compare la version de fichier fixe avec la branche de publication dans une seule ressource de version. Un désaccord est un conflit. Les chaînes de produit numériques seules ne peuvent pas identifier Unreal.

- Les lignes d’import PE peuvent porter `evidence.unreal_symbol`, et les lignes d’export `evidence.unreal_symbols`, lorsqu’un nom décoré commence par un préfixe de classe ou de nom MSVC catalogué dans la table de symboles Unreal. Une correspondance `import_prefix` prouve seulement que ce module référence le symbole via sa table d’imports. Une correspondance `export_prefix` prouve seulement que le module publie ce nom. Ni l’un ni l’autre ne localise une implémentation dans un binaire dépouillé, ne choisit un ABI, ni ne crée un motif de code machine.

Initialisez le sous-module `signatures` épinglé avant de configurer CMake afin d’intégrer ses tables dans l’inspecteur. Reconfigurez après avoir initialisé un sous-module manquant. Sans elles, les rapports de paquet et de manifeste affichent `unreal_database: false` et conservent les champs stockés sans déduire de série. Ces résultats en lecture seule ne choisissent jamais un ABI et n’appliquent pas de noms de fonctions.

## Inspecter un artefact

```sh
neverd objdump program.exe --headers --sections --table=directories
neverd objdump universal --slice=1 --table=load_commands --json
neverd objdump library.a --member=0 --headers --json
neverd objdump program.elf --symbols --filter=entry --limit=50 --offset=0 --json
neverd objdump image.bin --raw-arch=x86_64 --raw-map=0x10000:0:0x1000 --segments
neverd objdump contract.json --input-kind=evm --profile=compiler-json --table=regions
neverd objdump weights.gguf --table=tensors --limit=20 --json
neverd objdump --capabilities
```

Le résumé recense les tables disponibles. Utilisez `--section` ou `--segment` pour sélectionner une structure, `--range=KIND:START:SIZE` pour rechercher des plages de stockage ou des cibles, et `--bytes=START:SIZE` pour lire une plage physique bornée. Le JSON encode les coordonnées en chaînes hexadécimales de pleine précision.

Sélectionnez **Affichage → Outils d’examen → Inspecteur d’objets**. Lors de la restauration de la disposition, l’inspecteur affiche le programme principal ou le script ouvert dans l’atelier. Il s’actualise quand vous changez de fichier et se vide à la fermeture du projet. Tant qu’un projet est ouvert, vous ne pouvez pas choisir un autre fichier ou dossier pour le seul inspecteur. L’onglet masqué conserve la table et les filtres. Restaurer la disposition n’ouvre pas automatiquement un fichier récent.

Si aucun projet n’est ouvert, déposez un fichier objet indépendant ou un dossier sur l’onglet. Vous pouvez aussi choisir **Inspecter un fichier objet…** ou **Inspecter un dossier d’artefacts…** dans la palette de commandes. L’onglet lui-même ne comporte pas de bouton de sélection de fichier ou de dossier.

Filtrez les tables, puis saisissez un filtre de champs et appuyez sur Entrée, ou cliquez sur un en-tête pour trier. À nom égal sans distinction de casse ou à valeur numérique égale, les lignes sont départagées par ordre lexicographique croissant des identifiants de champ, même si le tri principal est décroissant. **Octets du champ (hex)** affiche son encodage et **Octets de la cible (hex)** affiche les données référencées. La vue **Désassemblage** requiert un emplacement d’instruction associé sans ambiguïté à l’entrée chargée.

Dans un dossier ordinaire, l’onglet affiche uniquement le niveau courant. Filtrez par nom, puis double-cliquez ou appuyez sur Entrée pour ouvrir un élément. **Revenir au dossier** rétablit la liste filtrée. Un paquet d’application (`.app`) s’ouvre toujours comme un seul artefact.

**Chercher un champ modifiable** examine la page actuelle et la première page de chaque tableau visible. D’autres champs peuvent se trouver sur les pages suivantes.

Faites un clic droit sur la ligne voulue et choisissez **Modifier la valeur** pour modifier la valeur sur place. Vous pouvez aussi double-cliquer sur la ligne ou la sélectionner et appuyer sur F2 ou Entrée. Pour un texte de longueur fixe, conservez le même nombre de caractères ASCII imprimables. Avec **Modifier en hexadécimal**, chaque paire de chiffres représente un octet et le nombre total d’octets doit rester identique. Entrée valide la saisie, Échap l’annule. Vous pouvez annuler ou rétablir les modifications, ou choisir **Rétablir la valeur d’origine** dans le menu contextuel.

Dans les répertoires de données PE, chaque entrée de 8 octets contient deux valeurs de 4 octets : la RVA (un décalage dans le fichier pour la table des certificats) et la taille en octets. Par exemple, `00 50 00 00 b0 01 00 00` indique une RVA de `0x5000` et une taille de `0x1b0` (432 octets). Double-cliquez sur l’adresse ou la taille pour modifier uniquement cette valeur. Pour modifier toute l’entrée, faites un clic droit sur une ligne modifiable et choisissez **Modifier les 8 octets**. Les plages cibles restent celles du fichier d’origine tant que vous n’ouvrez pas la copie.

Dans les détails du champ, `−` indique les octets d’origine et `+` les octets modifiés. Vous pouvez sélectionner chaque valeur sans le signe. **Enregistrer sous…** enregistre une copie vérifiée dans un nouveau fichier sans écraser l’original. Même si l’onglet est masqué, une invite signale les modifications non enregistrées lorsque vous quittez l’application.

Filtrez l’arborescence par nom affiché, nom anglais ou identifiant de table. Dans un fichier Mach-O, « Bibliothèques dynamiques », `Dynamic Libraries` et `dylibs` désignent la même table.

Lorsque vous appliquez un filtre de champs, l’inspecteur efface les lignes et les détails précédents. Si vous lancez une autre recherche en cours de traitement, seuls les derniers résultats s’affichent. Le volet des détails présente le premier champ trouvé et reste vide si aucun champ ne correspond.

| Emplacement | Signification |
| --- | --- |
| Fichier | Octets physiques de l’entrée ou d’un membre nommé et stocké séparément |
| Tranche, membre | Décalage relatif à l’élément sélectionné dans le conteneur |
| Décodé | Décalage dans le membre décodé ou dans la représentation source |
| RVA, VA, VM | Adresse relative au PE, virtuelle ou virtuelle propre au profil |
| PC | Coordonnée d’instruction dans la région de bytecode sélectionnée |

Une plage ELF remplie de zéros possède une position virtuelle. L’encodage du répertoire de certificats PE et les octets du certificat ont des plages de fichier distinctes. Un membre compressé peut avoir une plage physique pour les octets compressés et des décalages décodés pour ses champs. Le même décalage dans deux tranches Mach-O désigne deux plages physiques différentes.

## Plans d’édition et exportation en ligne de commande

```sh
neverd objedit sample.o --new-plan > changes.json
neverd objedit sample.o --plan changes.json
neverd objedit sample.o --plan changes.json --apply -o sample.edited.o
neverd objdump library.a --member=0 --extract -o member.o --json
```

Un plan version 1 lie le SHA-256 original et le profil ainsi que la tranche, le contrat EVM ou le hard fork sélectionné, le cas échéant. Une opération à largeur constante contient le `field` stable et les valeurs hexadécimales `old_bytes` et `new_bytes`. Une opération `mapped_bytes` fournit `va` et passe les contrôles d’association et de relocation de la surcouche d’octets existante.

La CLI et le processus de travail conservent le protocole des plans d’édition. Dans l’atelier, vous modifiez les champs directement, sans étape de préparation ni commande d’importation, d’exportation ou d’aperçu des plans. L’exportateur relit la sortie temporaire et conserve l’entrée. `changes` indique les octets modifiés, y compris une somme de contrôle PE non nulle recalculée. Un plan vide qui préserve les octets copie aussi le remplissage et les données de fin.

Dans les fichiers PE non signés qui autorisent ces modifications, `MajorImageVersion` et `MinorImageVersion` de l’en-tête facultatif acceptent des entiers de 0 à 65535. Dans les ressources de version compatibles, modifiez les champs fixes `FileVersion` et `ProductVersion` au format `a.b.c.d`. Chaque composante accepte la même plage de valeurs. Les champs de texte de même nom restent intacts.

Les champs portant `copy_edit` sont modifiables à largeur constante. Saisissez les nombres en décimal ou avec le préfixe 0x. L’ordre des octets est respecté. Si le PE comporte une table de certificats, confirmez à chaque enregistrement que la signature de la copie risque de devenir invalide. L’original et les données du certificat restent intacts. **Comparer à l’original** ouvre les paires compatibles.

Les modifications natives structurées concernent les métadonnées non signées PE et Mach-O qualifiées, une section de métadonnées COFF supprimable par l’éditeur de liens et une note ELF non allouée. L’export d’une note SBF v0 vérifie l’image VM héritée, l’entrée, les fonctions et les relocations. Les annotations locales EVM bornées préservent le bytecode de création et d’exécution ainsi que l’état de l’engagement.

Pour un GGUF autonome, sélectionnez explicitement `gguf_reconstruction` avec `keep`, `remove` ou `replace`. L’audit décrit les décalages de départ et d’arrivée, le remplissage et les plages non référencées. L’export vérifie les métadonnées et les condensats des données de chaque tenseur. La liste ordinaire consulte les métadonnées. JavaScript réutilise la preuve de réécriture hors ligne et s’exporte dans un nouveau répertoire.

## Prise en charge et limites

`neverd objdump --capabilities` indique l’inspection, l’extraction, la prévisualisation et l’écriture par famille d’entrée, conteneur, profil, architecture et type de fichier. Les écritures structurées suivent le périmètre du profil. Les GGUF fractionnés et SBF v1–v4 restent en lecture seule pour ces modifications.

Une entrée brute demande une association explicite. Dans une archive, sélectionnez un membre embarqué sans ambiguïté. Une archive thin affiche ses références externes. Le DEX d’un APK et le Mach-O d’un `.app` ou d’un IPA admis sont inspectables. Un fichier Web empaqueté demande un profil de producteur exact et un nouveau répertoire pour les exports autorisés. Les tables de déroulement et de débogage, l’export autonome du cache dyld, les conteneurs de firmware et la réorganisation des sections natives ont des entrées distinctes.

[Matrice de prise en charge](../object-inspector.md#release-matrix-v1).

<a id="qualification"></a>

## Qualification

La qualification Release utilise le processus Qt réel et vérifie les coordonnées, l’export transactionnel et les régressions des chargeurs. Sur macOS ARM64, 125 tests ont réussi. Dix-huit plans ont été rejoués entre Qt et la CLI dans les deux sens et relus avec des lecteurs indépendants. Windows, Linux et macOS Intel restent à vérifier sur leurs hôtes natifs.

```sh
python3 scripts/build.py build-release --config Release --parallel 4 \
  --target NeverDObjectInspectorTests neverd-gui-object-inspector-tests \
  neverd-gui-model-scan-tests NeverDBytePatchTests NeverDNativeBufferTests \
  NeverDPEHeaderMappingTests NeverDSBFLoaderTests
ctest --test-dir build-release -C Release --no-tests=error --output-on-failure \
  -L '^(NeverDObjectInspectorTests|ObjectInspector|NeverDBytePatchTests|NeverDNativeBufferTests|NeverDPEHeaderMappingTests|NeverDSBFLoaderTests|Model)$'
```

## Mesurer le temps de réponse

Le corpus fixe comprend un PE, un ELF et un Mach-O de 24 000 symboles chacun. Qt hors écran utilise le processus réel pour mesurer la première table, la latence stable du filtrage et le pic de RSS. Les commandes suivantes reproduisent la mesure. Les empreintes d’entrée et les valeurs historiques figurent dans la référence anglaise. [Référence de temps de réponse](../object-inspector.md#responsiveness-baseline).

```sh
python3 tools/neverd-gui/benchmarks/object_inspector_bench.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --linker-directory /path/to/lld/bin \
  --corpus build-release/object-inspector-corpus \
  --output build-release/object-inspector-benchmark.json --revision "$(git rev-parse HEAD)"
python3 tools/neverd/tests/object_inspector_reference_test.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --llvm-directory /path/to/llvm/bin --corpus build-release/object-inspector-corpus
```
