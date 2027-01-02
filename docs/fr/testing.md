**Langues**: [English](../testing.md) | [简体中文](../zh-CN/testing.md) | [繁體中文](../zh-TW/testing.md) | [日本語](../ja/testing.md) | [한국어](../ko/testing.md) | [Français](testing.md) | [Deutsch](../de/testing.md) | [Español](../es/testing.md) | [Italiano](../it/testing.md) | [Русский](../ru/testing.md) | [العربية](../ar/testing.md)

<!-- i18n-source: 44928f21b9887eb593524e8fa85ff7d0c77dfff0a9845ae57e96400b7000283a -->

[← Index de la documentation](README.md)

# Tester NeverD

Les tests NeverD vérifient trois choses : qu’une représentation a la forme attendue, qu’une route du pipeline traite une fixture binaire, et que le code généré conserve un comportement observable. Commencez par la plus petite suite qui couvre votre changement, et utilisez les cibles agrégées pour les changements risqués. La couverture détaillée de chaque suite figure dans les [détails des tests](testing-details.md).

<a id="contents"></a>
<!-- i18n-section: contents -->
## Sommaire

- [Configurer une compilation de tests](#configure-a-test-build)
- [Flux CTest incrémental](#incremental-ctest-workflow)
- [Cibles tout-en-un](#one-shot-targets)
- [Quels tests doivent changer avec le code ?](#which-tests-should-change-with-code)
- [Organisation des tests](#test-layout)
- [Production des fixtures](#how-fixtures-are-produced)
- [Suites ciblées](#focused-suites)
- [Validation de l’allocateur](#allocator-validation)
- [Bibliothèques d’accélération](#acceleration-libraries)
- [Relation avec la CI](#ci-relationship)

<a id="configure-a-test-build"></a>
<!-- i18n-section: configure-a-test-build -->
## Configurer une compilation de tests

Les tests sont désactivés sauf si `BUILD_TESTING` est activé. Utilisez Release pour la suite complète. Debug conserve les assertions, mais est trop lent pour les benchmarks.

```bash
cmake -S . -B build-release -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON
python scripts/build.py build-release --parallel 4
```

`scripts/build.py` actualise les dépendances NeverSight à chaque exécution. Conservez `neverd-dependency-inputs.json` et `neverd-build-receipt.json` avec vos preuves de test. Un échec d’actualisation n’est pas une réussite.

Les fixtures ont besoin de ces outils sur `PATH` :

- `clang` pour la compilation croisée, plus `ld.lld` et `lld-link` pour les fixtures ELF et PE liées.
- `rustc` pour les tests de sources SBF, et `rustc` et `go` pour les tests de dialectes source.
- Sous Windows, les tests de lifting et de contrat d’appel téléchargent les en-têtes Linux x86_64. Définissez `NEVERD_TEST_LINUX_X64_SYSROOT` pour une compilation hors ligne.
- Sous macOS, définissez `SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"` si un Clang autonome ne trouve pas `libSystem`.

Un test ignoré est une couverture non exécutée. Lisez pourquoi il a été ignoré et ne le présentez pas comme réussi. Voir [CONTRIBUTING.md](CONTRIBUTING.md) pour les profils de compilation.

<a id="incremental-ctest-workflow"></a>
<!-- i18n-section: incremental-ctest-workflow -->
## Flux CTest incrémental

Compilez l’exécutable responsable, puis exécutez son label :

```bash
# Lifter, loader, and format tests
cmake --build build-release --target NeverDLiftTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDLiftTests$' --output-on-failure --parallel 4

# Main semantic binary
cmake --build build-release --target NeverDSemanticTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDSemanticTests$' --output-on-failure --parallel 4

# A label-only focused transform binary
cmake --build build-release --target NeverDIndCallXformTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDIndCallXformTests$' --output-on-failure --parallel 4

# Every EVM case, after building the NeverDEVM*Tests targets
ctest --test-dir build-release --build-config Release \
  -R 'EVM' --output-on-failure --parallel 4
```

Pour exécuter un seul cas, listez les noms puis sélectionnez-le :

```bash
ctest --test-dir build-release --build-config Release -N \
  -L '^NeverDLiftTests$'
ctest --test-dir build-release --build-config Release \
  -R '^COFFARMPipeline\.ARM32ThumbLiftAndDecompile$' \
  --output-on-failure
```

| Option | Rôle |
|--------|---------|
| `-N` | Lister les cas sans les exécuter |
| `-L '<regex>'` | Sélectionner par label du binaire de test |
| `-R '<regex>'` | Sélectionner par nom de cas |
| `--output-on-failure` | Afficher la sortie uniquement en cas d’échec |
| `--stop-on-failure` | Arrêter après le premier échec |
| `--parallel 4` | Exécuter jusqu’à quatre cas à la fois |

CTest découvre les cas avec `DISCOVERY_MODE PRE_TEST`, donc le binaire doit exister d’abord. Dans une arborescence de compilation réutilisée, un exécutable périmé peut enregistrer les mêmes cas. Vérifiez `ctest --show-only=json-v1`, puis utilisez `ctest -I` ou exécutez directement le binaire reconstruit. Les délais d’expiration résident dans `cmake/AddNeverD.cmake`.

<a id="one-shot-targets"></a>
<!-- i18n-section: one-shot-targets -->
## Cibles tout-en-un

Ces cibles compilent leurs dépendances et exécutent CTest, par exemple `cmake --build build-release --target check-neverd`.

| Cible CMake | Sélection |
|--------------|-----------|
| `check-neverd` | Chaque test enregistré |
| `check-neverd-semantic` | `NeverDSemanticTests` |
| `check-neverd-sbf` | Chaque cible `NeverDSBF*Tests` |
| `check-neverd-mobile` | `NeverDMobileTests` |
| `check-neverd-patch-full` | `NeverDPatchFullTests` |
| `check-neverd-switch-xform` | `NeverDSwitchXformTests` |
| `check-neverd-cfgloop-xform` | `NeverDCFGLoopXformTests` |
| `check-neverd-twotable-xform` | `NeverDTwoTableXformTests` |

`check-neverd-semantic` exclut les binaires distincts de transformation et de patch. `NeverDIndCallXformTests` et `NeverDAvxUpperXformTests` n’ont pas de cible de raccourci, donc sélectionnez-les par label.

<a id="which-tests-should-change-with-code"></a>
<!-- i18n-section: which-tests-should-change-with-code -->
## Quels tests doivent changer avec le code ?

| Changement | Commencer par | Puis envisager |
|--------|------------|---------------|
| Lifter ou décodeur | Un cas nommé dans `NeverDLiftTests` | L’aller-retour sémantique correspondant |
| CFG, détection de fonctions, tables de saut | Cas CFG et switch dans `NeverDLiftTests` | `NeverDSwitchXformTests`, `NeverDCFGLoopXformTests`, `NeverDTwoTableXformTests` |
| MedIR, ABI, drapeaux, types, SSA | Cas MedIR et de conventions d’appel | Cas `NeverDSemanticTests` inter-ISA |
| HighIR ou C structuré | `NeverDHighControlFlowTests` | `NeverDCFGLoopXformTests`, `NeverDCSourcePresentationTests` |
| Sortie LLVM vers C | `NeverDLLVMCPhiTests` | `NeverDCSourcePresentationTests` |
| Loader ou relocalisation d’entrée | La fixture de format correspondante dans `unittests/lift` | Un test complet de chargement et de décompilation pour ce format |
| Génération de code de réécriture | `RewriteCodegenRTTests` | `NeverDPatchFullTests` |
| Transformation LLVM utilisée par le patch | Le binaire de transformation ciblé | `NeverDPatchFullTests` |
| API C ou CLI | `NeverDSessionCAPITests`, `unittests/semantic/common/CLIEndToEndTests.cpp`, `tools/neverd/tests/unified_cli_test.py` | La suite de pipeline ou de format associée |
| EVM ou SBF | La plus petite cible propriétaire `NeverDEVM*Tests` ou `NeverDSBF*Tests` | Toutes les cibles de cette famille |
| Cell SPU | Les cas `SPUDecoder`, `SPUImage`, `SPUInstruction`, `SPUInstructionShape` et `FastSPU` | `NeverDELFIntegerTargetTests` et `NeverDFastDecompileTests` |
| Motorola 68000 | `NeverDELFIntegerTargetTests`, `NeverDMedStackAlignmentTests` et `FastM68K.*` | `NeverDObjectInspectorTests` et `NeverDSessionCAPITests` si la correspondance d’une image plate change |
| Game Boy Advance | `NeverDGameBoyAdvanceTests` et les cas `GameBoyAdvancePipeline` dans `NeverDLiftTests` | `NeverDObjectInspectorTests` si l’inspection de cartouche change |
| Reconnaissance libc | `NeverDLibCTests` | Cas sémantiques d’appel et d’ABI |
| Analyse de sûreté mémoire | `NeverDSafetyTests` | `NeverDSafetyIntegrationTests` |
| Exécution de processus | `NeverDTestProcessTests` | Un cas affecté sur chaque hôte pris en charge |
| Corpus de fonctions hors ligne | `scripts.tests.test_make_function_samples`, `scripts.tests.test_prepare_function_corpus`, `scripts.tests.test_export_function_views`, `scripts.tests.test_check_function_corpus`, `scripts.tests.test_fetch_open_function_sources`, `scripts.tests.test_make_open_function_samples`, `scripts.tests.test_function_corpus_source`, `scripts.tests.test_function_corpus_integer` | Le pipeline du [corpus de fonctions](../function-corpus.md) |

Testez à la frontière stable la plus basse. Utilisez un test de forme LowIR pour fixer un lifter, et un aller-retour lorsque deux formes plausibles pourraient se comporter différemment. Préférez une petite assertion à un dump de référence d’une fonction entière.

<a id="test-layout"></a>
<!-- i18n-section: test-layout -->
## Organisation des tests

`add_neverd_unittest` crée un exécutable GoogleTest et donne à chaque cas un label CTest égal au nom de la cible. La plupart des répertoires sous `unittests/` reflètent un composant de `lib/`.

| Source | Cible et label CTest | Couverture |
|--------|------------------------|----------|
| `unittests/lift` | `NeverDLiftTests` | Lifters, étapes IR, loaders, relocalisations, décompilation et patch |
| `unittests/semantic` | `NeverDSemanticTests` | Sémantique d’instructions, d’ABI, de flux de contrôle et d’expressions C |
| `unittests/semantic` | `NeverDPatchFullTests` | Équivalence de réécriture sur quatre ISA et trois formats |
| `unittests/semantic` | `NeverD*XformTests` | Petites sondes de transformation dont l’édition de liens est rapide |
| `unittests/loader` | `NeverDRawISATests` | Identification du jeu d’instructions à partir d’octets bruts |
| `unittests/libc` | `NeverDLibCTests` | Noms libc connus et classification |
| `unittests/safety` | `NeverDSafetyTests`, `NeverDSafetyIntegrationTests` | Audit de durée de vie du tas et recherche de débordement de copie |
| `unittests/evm` | `NeverDEVM*Tests` | Décodage, analyse, sémantique et backends EVM |
| `unittests/sbf` | `NeverDSBF*Tests` | Chargement, vérification, sémantique et backends SBF |
| `unittests/plugin` | `NeverDPluginTests`, `NeverDPythonPluginTests` | Plugins natifs et Python |
| `unittests/corpus` | `NeverD*EHCorpusTests` | Métadonnées d’exceptions issues de binaires réels |
| `unittests/TestProcessTests.cpp` | `NeverDTestProcessTests` | Processus enfants, mise entre guillemets, redirection et codes de sortie |

[`unittests/CMakeLists.txt`](../../unittests/CMakeLists.txt) et le `CMakeLists.txt` de chaque répertoire sont la source de vérité pour l’enregistrement.

<a id="pinned-binary-corpus"></a>
<!-- i18n-section: pinned-binary-corpus -->
### Corpus binaire épinglé

`unittests/corpus` est un sous-module de binaires compilés par de vraies chaînes d’outils, chacun épinglé par empreinte avec des attentes minimales de récupération. Activez-le à la configuration :

```bash
cmake -S . -B build-corpus -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON \
  -DNEVERD_ENABLE_BINARY_CORPUS_TESTS=ON
cmake --build build-corpus --target check-neverd-corpus --parallel 4
```

Chaque famille a aussi sa propre cible, par exemple `check-neverd-windows-eh-corpus`.

<a id="how-fixtures-are-produced"></a>
<!-- i18n-section: how-fixtures-are-produced -->
## Production des fixtures

<a id="generated-and-checked-in-fixtures"></a>
<!-- i18n-section: generated-and-checked-in-fixtures -->
### Fixtures générées et versionnées

`unittests/lift/CMakeLists.txt` compile en croisé des fixtures C et d’assemblage pendant la compilation. Compiler `NeverDLiftTests` les actualise via `lift-test-objects`. Définissez `NEVERD` pour pointer ces tests vers une autre CLI lors d’une expérience manuelle.

`unittests/safety/fixtures/binaries` contient des images PE, ELF et Mach-O versionnées pour x86-64 et AArch64. La configuration échoue s’il en manque une. Régénérez-les avec `make -C unittests/safety/fixtures matrix`.

<a id="unicorn-differential-roundtrips"></a>
<!-- i18n-section: unicorn-differential-roundtrips -->
### Allers-retours différentiels Unicorn

1. Écrivez un petit cas C ou d’assemblage, ou construisez du LLVM IR.
2. Compilez-le pour la cible avec Clang ou LLVM.
3. Exécutez le code machine d’origine dans Unicorn et enregistrez le résultat.
4. Levez-le avec NeverD et compilez le LLVM IR émis à nouveau en code machine.
5. Exécutez le nouveau code avec les mêmes ABI, entrées, disposition mémoire et modèle CPU.
6. Comparez les résultats.

Le pilote partagé est [`SemanticRoundTripFixture.cpp`](../../unittests/semantic/SemanticRoundTripFixture.cpp). Définissez `NEVERD_SEMANTIC_HIGHC=1` ou `NEVERD_SEMANTIC_LLVMC=1` pour tester à la place le C décompilé de cette route. Comparez les cas en échec de deux exécutions de ce type pour juger un changement. Un échec sémantique déterministe doit faire échouer le test ; réservez les skips aux outils externes manquants.

<a id="evm-and-sbf-differential-tests"></a>
<!-- i18n-section: evm-and-sbf-differential-tests -->
### Tests différentiels EVM et SBF

Les suites EVM et SBF comparent les backends générés à un interpréteur indépendant. Après avoir modifié l’une ou l’autre famille, exécutez toutes ses cibles. Pour EVM, exécutez aussi l’audit amont en direct :

```bash
python3 scripts/audit_evm_opcode_metadata.py
python3 -m unittest -v scripts.tests.test_audit_evm_opcode_metadata
```

Les cas SBF qui ont besoin de l’oracle ou du corpus officiel sont ignorés localement sauf si `NEVERD_SBPF_ORACLE` et `NEVERD_AGAVE_CONFORMANCE_ROOT` sont définis. Voir [EVM](evm.md) et [Solana SBF](sbf.md).

<a id="focused-suites"></a>
<!-- i18n-section: focused-suites -->
## Suites ciblées

<a id="adversarial-elf"></a>
<!-- i18n-section: adversarial-elf -->
### Entrées ELF atypiques

Les tests en mémoire combinent 50 000 sauts directs, une table des en-têtes de section endommagée et un segment creux de 4 GiB. Ils vérifient aussi la couverture des instructions et la valeur de retour.

Pour `ET_EXEC` et `ET_DYN`, l’analyse peut se rabattre sur les mappages `PT_LOAD` validés indépendamment. Elle signale `elf.section_table_invalid` sans modifier l’entrée. L’absence de table n’est pas en soi une erreur. `ELFLoader::validateBuffer` refuse toujours une table endommagée. Le chargeur vérifie toujours le jeu d’instructions et l’ABI de la cible.

La récupération exige au moins un segment `PT_LOAD` contenant des données du fichier. Elle ne remplace pas la table des sections d’un objet `ET_REL` et ne déduit pas le nombre d’en-têtes de programme enregistré dans l’en-tête de section zéro (`PN_XNUM`). Dans le test de 4 Gio, la plage virtuelle est conservée mais seul le préfixe présent dans le fichier est lisible.

```sh
python3 scripts/build.py build-release --target NeverDAdversarialELFTests NeverDSourceImageBytesTests --parallel 4
ctest --test-dir build-release -C Release -L '^NeverD(AdversarialELF|SourceImageBytes)Tests$' --no-tests=error --output-on-failure
```

<a id="fast-decompile-checks"></a>
<!-- i18n-section: fast-decompile-checks -->
### Vérifications de décompilation rapide

`NeverDFastDecompileTests` exécute la route rapide sur de petites images assemblées à la main pour chaque architecture. Comptez les fonctions omises à part, car une omission n’est pas une amélioration.

<a id="gui-function-lists-and-navigation"></a>
<!-- i18n-section: gui-function-lists-and-navigation -->
### Listes de fonctions GUI et navigation

Les tests de l’atelier couvrent la pagination, l’annulation, la reprise de filtre et la navigation. Voir l’[atelier de bureau](gui.md).

```sh
cmake --build build-gui --target neverd-qt-tests neverd-qt-query-tests
ctest --test-dir build-gui -R '^NeverDGui' --output-on-failure
```

<a id="structural-binary-comparison"></a>
<!-- i18n-section: structural-binary-comparison -->
### Comparaison binaire structurelle

```sh
ctest --test-dir build -L 'NeverDBinaryDiff' --output-on-failure
```

Ces régressions n’établissent aucun classement de performance. Voir la [comparaison binaire](../binary-diff.md).

<a id="library-recognition"></a>
<!-- i18n-section: library-recognition -->
### Reconnaissance de bibliothèques

```sh
cmake --build build-release --target NeverDLibraryRecognitionTests \
  NeverDSessionCAPITests NeverDSignatureTests --parallel 4
ctest --test-dir build-release \
  -L '^(NeverDLibraryRecognitionTests|NeverDSessionCAPITests|NeverDSignatureTests)$' \
  --output-on-failure
```

Voir la [reconnaissance des bibliothèques](library-recognition.md).

<a id="mips-elf-analysis-and-source-roundtrips"></a>
<!-- i18n-section: mips-elf-analysis-and-source-roundtrips -->
### Analyse ELF MIPS et allers-retours source

```sh
python3 scripts/build.py build-mips --target NeverDMIPSTests NeverDMIPSIntegerTests NeverDMIPSFlowTests NeverDMIPSSDKTests NeverDMIPSPipelineTests NeverDMIPSObjectTests neverd --parallel 4
ctest --test-dir build-mips --build-config Release -L '^NeverDMIPS.*Tests$' --output-on-failure --parallel 4
```

L’aller-retour natif `unittests/lift/mips/native-object-roundtrip.py` a besoin de `qemu-user` et de GNU binutils pour MIPS sous Linux. Voir l’[analyse MIPS](mips.md).

<a id="source-and-native-object-replacement-tests"></a>
<!-- i18n-section: source-and-native-object-replacement-tests -->
### Tests de remplacement de source et d’objets natifs

`NeverDSourcePatchTests` couvre l’API C, la CLI, la publication et les exceptions. `NeverDSourcePatchMatrixTests` couvre quatre architectures et trois formats, et `SourcePatchPE` vérifie les lignes de déroulement PE. Pointez `NEVERD_SOURCE_PATCH_TEST_CLANG_EXECUTABLE` vers un Clang compatible. `NEVERD_TEST_REQUIRE_WINDOWS_RUNTIME=1` transforme les entrées d’exécution Windows manquantes en échecs. Voir les [correctifs de source](source-patching.md).

```sh
cmake --build build-source --target NeverDSourcePatchTests \
  NeverDNativeExceptionRewriteContractTests NeverDCOFFExceptionPatchTests --parallel 4
ctest --test-dir build-source -L \
  '^(NeverDSourcePatchTests|NeverDNativeExceptionRewriteContractTests|NeverDCOFFExceptionPatchTests)$' \
  --output-on-failure --parallel 4
```

<a id="cpu-process-and-driver-checks"></a>
<!-- i18n-section: cpu-process-and-driver-checks -->
### Vérifications CPU, processus et pilotes

```bash
cmake -S . -B build-cpu -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON -DNEVERD_ENABLE_CPU_EMULATION=ON \
  -DNEVERD_ENABLE_DRIVER_EMULATION=OFF
cmake --build build-cpu --target NeverDCPUEmulationTests --parallel 4
ctest --test-dir build-cpu -L '^NeverDCPUEmulationTests$' --output-on-failure
```

`NeverDKvmCancellationTests` a besoin d’un hôte KVM x64 utilisable. `NeverDThreadPointerTests` vérifie l’accès au pointeur de thread sur x64 et ARM64. Pour les pilotes, configurez avec `NEVERD_ENABLE_DRIVER_EMULATION=ON` :

```bash
cmake --build build-release --target \
  NeverDDriverEmulationTests NeverDDriverEmulationPublicTests --parallel 4
ctest --test-dir build-release -L '^NeverDDriverEmulation' --output-on-failure
```

`DriverBackendParityTests.cpp` compare chaque backend vérifié à Unicorn. Voir [exécution CPU](../architecture.md#cpu-execution), [émulation de processus](process-emulation.md) et [émulation de pilotes](driver-emulation.md).

<a id="reproduce-checked-arm64-cpu-measurements"></a>
<!-- i18n-section: reproduce-checked-arm64-cpu-measurements -->
### Reproduire les mesures CPU ARM64 vérifiées

```bash
cmake --build build-cpu --target neverd-cpu-bench --parallel 4
build-cpu/bin/neverd-cpu-bench --backend hvf --samples 7 --warmup 1
build-cpu/bin/neverd-cpu-bench --backend unicorn --samples 7 --warmup 1
```

Enregistrez l’exécutable de référence avant de recompiler, puis comparez les deux :

```bash
python3 scripts/benchmark_cpu.py \
  --baseline /path/to/before --baseline-label BEFORE_COMMIT \
  --candidate /path/to/after --candidate-label AFTER_COMMIT \
  --pairs 15 --output /path/to/new-comparison.json
```

Ce sont des microbenchmarks et ils ne mesurent pas le débit d’un système d’exploitation complet. Voir [HVF macOS](macos-hvf.md).

<a id="runtime-module-resources-and-persistent-buffers"></a>
<!-- i18n-section: runtime-module-resources-and-persistent-buffers -->
### Ressources de modules d’exécution et tampons persistants

La [référence des modules d’exécution](../runtime-modules.md#verification) liste les suites. Testez aussi la compilation CPU seule ci-dessus et une compilation avec l’exécution désactivée, où `NeverDExecutionSDKDisabledTests` vérifie le SDK.

<a id="android-class-inventory-performance"></a>
<!-- i18n-section: android-class-inventory-performance -->
### Performance de l’inventaire de classes Android

Exécutez `check-neverd-mobile` avant de mesurer. Utilisez un nouveau répertoire de sortie pour chaque exécution.

```sh
python3 -m unittest scripts.tests.test_benchmark_mobile_inventory -v
python3 scripts/benchmark_mobile_inventory.py \
  --output-dir /tmp/neverd-inventory-benchmark \
  --class-count 6000 --dex-count 3 --code-units 64 \
  --extra-string-bytes 8388608 --resource-bytes 16777216 \
  --repetitions 7 --neverd build-release/bin/neverd
```

<a id="allocator-validation"></a>
<!-- i18n-section: allocator-validation -->
## Validation de l’allocateur

Les tests de l’allocateur peuvent s’exécuter sans LLVM :

```bash
cmake -S unittests/allocator -B build-allocator -G Ninja \
  -DCMAKE_BUILD_TYPE=Release
python scripts/build.py build-allocator
ctest --test-dir build-allocator --output-on-failure
```

Dans une compilation complète, `NeverDAllocatorTests` vérifie aussi les allocations du SDK :

```bash
python scripts/build.py build-release --target NeverDAllocatorTests
ctest --test-dir build-release/unittests/allocator --output-on-failure
```

Répétez l’exécution autonome avec `-DNEVERD_ENABLE_MIMALLOC=OFF` pour couvrir l’allocateur système. Pour comparer les performances, compilez la même révision avec l’option désactivée puis activée, alternez les exécutions de `neverd-bench` sur des entrées identiques, et confirmez que les deux compilations produisent les mêmes résultats.

<a id="acceleration-libraries"></a>
<!-- i18n-section: acceleration-libraries -->
## Bibliothèques d’accélération

```bash
cmake -S unittests/acceleration -B build-acceleration -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DNEVERD_TEST_EXPECT_ACCELERATION=ON
python scripts/build.py build-acceleration --parallel 4
ctest --test-dir build-acceleration --output-on-failure --no-tests=error
```

Répétez avec les quatre options `NEVERD_ENABLE_{TBB,HIGHWAY,SIMDUTF,SIMDJSON}` réglées sur `OFF` pour la référence. Vérifiez aussi `NEVERD_ENABLE_MIMALLOC=OFF`, Debug, et ASan/UBSan sous Unix. L’ordonnanceur oneTBB ne prend pas en charge le fork après la première utilisation ni le déchargement dynamique du SDK ; ces hôtes ont besoin de `NEVERD_ENABLE_TBB=OFF`. Mesurez avec `neverd-acceleration-bench` ou `neverd-sorted-search-bench` et comparez toute la sortie.

<a id="ci-relationship"></a>
<!-- i18n-section: ci-relationship -->
## Relation avec la CI

- `CI` compile Release avec les tests sous Linux, macOS et Windows. Le job `Repository and script checks` s’exécute en premier, et `Source provenance` s’exécute en parallèle.
- `scripts/audit_ci_test_inventory.py` vérifie les tests découverts, et `scripts/audit_ci_test_results.py` rapproche chaque test sélectionné de son résultat.
- `LLVM Style` exécute les vérifications de documentation. `EVM Upstream Audit` exécute l’audit EVM. `Desktop GUI` possède `tools/neverd-qt/`.
- Aucun shard CI unique n’exécute toutes les suites coûteuses, donc un `check-neverd` local avec tous les outils croisés est le signal le plus complet.
