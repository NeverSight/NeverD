**Langues**: [English](../architecture.md) | [简体中文](../zh-CN/architecture.md) | [繁體中文](../zh-TW/architecture.md) | [日本語](../ja/architecture.md) | [한국어](../ko/architecture.md) | [Français](architecture.md) | [Deutsch](../de/architecture.md) | [Español](../es/architecture.md) | [Italiano](../it/architecture.md) | [Русский](../ru/architecture.md) | [العربية](../ar/architecture.md)

<!-- i18n-source: b3d2add07fb9650a7085a7d2cb75c6fb48b40734914d71ec4ed89ae64c0caf3f -->

[← Index de la documentation](README.md)

# Architecture NeverD

Ce guide dresse la carte du code dont NeverD est responsable : comment un binaire traverse le moteur, quel composant possède chaque décision, et où apporter un changement. LLVM, Capstone et Unicorn conservent leur propre architecture. Les contrats détaillés des instructions, des formats et des backends figurent dans les [détails d’architecture](architecture-details.md).

<a id="contents"></a>
<!-- i18n-section: contents -->
## Sommaire

- [Frontière du système](#system-boundary)
- [Représentations IR et routes](#ir-representations-and-routes)
- [Carte des composants](#component-map)
- [Contrat de lifting strict](#strict-lifting-contract)
- [Propriété des formats et de l’ISA](#format-and-isa-ownership)
- [Prise en charge et profondeur des tests](#support-and-test-depth)
- [Où modifier](#where-to-edit)
- [Organisation des répertoires](#directory-layout)
- [Remplacement de source et d’objet](#source-and-object-replacement)
- [Exécution CPU](#cpu-execution)

<a id="system-boundary"></a>
<!-- i18n-section: system-boundary -->
## Frontière du système

```mermaid
flowchart LR
  CLI["tools/neverd CLI"] --> CAPI["libneverd C API"]
  SDKUser["SDK user or plugin"] --> CAPI
  CAPI --> Session["sdk::Session"]
  Session --> Loader["format loader"]
  Loader --> Image["BinaryImage"]
  Image --> Pipeline["Pipeline"]
  Pipeline --> Low["LowIR"]
  Low --> Med["MedIR"]
  Med --> High["HighIR"]
  High --> HighC["structured C"]
  Med --> LLVM["LLVM IR"]
  LLVM --> LLVMOut["LLVM IR or LLVM-derived C"]
  LLVM --> Codegen["target codegen"]
  Codegen --> Rewriter["PE / ELF / Mach-O rewriter"]
  Rewriter --> Patched["patched binary"]
```

Chaque client accède au moteur par l’API C publique de `include/neverd/sdk/NeverDCAPI.h`. La CLI de `tools/neverd` analyse les commandes et crée un `neverd_session_t`. L’état du moteur réside dans `lib/sdk/capi/SessionImpl.h`. `neverd_session_load` choisit un loader et construit un `BinaryImage`, et les opérations IR exécutent `lib/pipeline/Pipeline.cpp` à la demande. L’exécutable `neverd` lie `neverd_shared`, qui garde privées les archives de composants et leurs dépendances LLVM et Capstone.

L’atelier Qt envoie les écritures de projet et la navigation à un seul `neverd-worker` et exécute les lectures de source, d’IR et de graphe dans au plus deux workers jetables en lecture seule. Tous les workers utilisent la même API C, de sorte que cette séparation n’ajoute aucune sémantique moteur distincte. Voir l’[atelier de bureau](gui.md).

La politique de compilation se situe à la frontière de l’exécutable :

- `cmake/NeverDMimalloc.cmake` choisit l’allocateur du processus. `libneverd`, les plugins et les archives de composants utilisent l’allocateur de l’hôte, et les applications qui intègrent le SDK conservent le leur.
- `cmake/NeverDPerformance.cmake` possède les fournisseurs d’accélération. Les composants atteignent l’ordonnanceur oneTBB partagé via `neverd_task_scheduler`.
- `cmake/NeverDForks.cmake` résout les branches de dépendances NeverSight via `scripts/build.py` avant chaque compilation et fige un instantané des sources pour la compilation.

<a id="ir-representations-and-routes"></a>
<!-- i18n-section: ir-representations-and-routes -->
## Représentations IR et routes

| Étape | Rôle | Propriétaire |
|-------|---------|-------|
| **LowIR** | Opérations `NdOp` indépendantes de l’architecture, blocs de base, CFG et tables de saut | `lib/ir/low` |
| **MedIR** | Types, conventions d’appel, modèle de mémoire et de pile, drapeaux et flux de données de type SSA | `lib/ir/med` |
| **HighIR** | Expressions structurées et flux de contrôle pour un C lisible | `lib/ir/high` |
| **LLVM IR** | Optimisation, C dérivé de LLVM, génération de code et réécriture binaire | `lib/backend/llvm` |

`LowIR -> MedIR` est partagé. Ensuite, la route dépend de la commande :

- La décompilation par défaut utilise `MedIR -> HighIR -> C`, imprimée par `lib/backend/c/HighC`.
- `lift`, `decompile --llvm` et `patch` utilisent `MedIR -> LLVM IR` et omettent HighIR. `lib/backend/c/LLVMC` imprime du C à partir de LLVM IR.
- `neverd fast-decompile` est une route distincte dans `lib/fast`. Elle réutilise le loader, le décodeur et les lifters, mais ne construit ni MedIR ni HighIR. Sa sortie sert uniquement à la lecture.
- L’étape expérimentale de [récupération de source d’interpréteur](interpreter-recovery.md) spécialise un LowIR levé strictement avant MedIR. Ses preuves restent séparées des instructions natives et des certificats de patch.

Une recherche de traduction peut transmettre une chaîne reçue comme chaîne de format à un appel variadique. La récupération des paramètres du code source attribue à cette chaîne le rôle de message défini par la fonction importée. Elle ne déduit un type distinct pour l’argument de substitution qu’au point d’appel correspondant, si les appelants directs fournissent des formats en lecture seule concordants et qu’aucun usage ne les contredit. Lorsqu’une valeur est temporairement placée dans un emplacement privé de la pile, ses usages sont rattachés au paramètre d’origine, sans transfert de propriété du stockage. Ces observations ne valident pas l’ABI native et ne modifient pas la déclaration variadique.

Si l’appelant a pu omettre d’étendre l’octet de poids faible, HighIR conserve en général l’entier promu à l’entrée. Pour une fonction ELF x86-64 non exportée, un test d’égalité limité à cet octet et des arguments distincts étendus de manière uniforme lors des appels directs permettent de préciser le type du paramètre dans le code source. Une variable locale d’un octet peut aussi reproduire la valeur chargée puis étendue par le signe ou par des zéros. Seule une vérification complète de la vivacité autorise les comparaisons à lire à sa place la variable locale plus large. La lecture mémoire initiale est conservée, sans lecture supplémentaire.

`PipelineOptions::allowsAnalysisRecovery` sépare la récupération d’affichage de la sortie binaire. Les routes d’affichage peuvent conserver des corps provisoires, que LowIR, MedIR et HighIR marquent `AnalysisOnly`. Le patch, le lifting LLVM et la spécialisation d’interpréteur restent stricts : un affichage réussi ne qualifie donc pas une fonction pour le patch ou le traitement natif des exceptions.

<a id="component-map"></a>
<!-- i18n-section: component-map -->
## Carte des composants

Chaque composant est une archive statique créée par `add_neverd_component_library`. Les en-têtes publics reflètent ces répertoires sous `include/neverd`.

<a id="core-pipeline"></a>
<!-- i18n-section: core-pipeline -->
### Pipeline principal

| Répertoire | Responsabilité |
|-----------|----------------|
| `lib/loader` | Détection de format, chargement PE/COFF, ELF et Mach-O, `BinaryImage` et découverte de fonctions |
| `lib/decode` | Décodage Capstone et natif, répartition vers les lifters |
| `lib/lift` | Sémantique d’instruction écrite à la main pour chaque ISA |
| `lib/ir` | Types communs, LowIR, MedIR, HighIR et intrinsèques |
| `lib/pipeline` | Détection de fonctions et orchestration de chaque route IR |
| `lib/backend/c` | Rendu HighC et LLVMC, plus les orthographes C++, Rust et Go |
| `lib/backend/llvm` | Abaissement de MedIR vers LLVM |
| `lib/backend/codegen` | Génération de code, patch PE/ELF/Mach-O et réécriture sur place |
| `lib/pass` | Passes de transformation, de simplification et d’obfuscation de LLVM IR |
| `lib/fast` | Modèle de valeurs et impression de la décompilation rapide |
| `lib/sdk` | ABI C publique, sessions, requêtes, persistance et plugins ; agrège le moteur dans `libneverd` |
| `lib/support` | Aides partagées et SHA-256 |

<a id="types-symbols-and-libraries"></a>
<!-- i18n-section: types-symbols-and-libraries -->
### Types, symboles et bibliothèques

| Répertoire | Responsabilité |
|-----------|----------------|
| `lib/debug` | Informations de débogage DWARF, PDB et cartes d’édition de liens |
| `lib/types` | Bibliothèque de types locale, import de types PDB et rendu des types |
| `lib/sigs` | Analyse, bases de données et appariement de signatures |
| `lib/libc` | Modèles d’appel des routines de la bibliothèque C |

Voir la [limite des types locaux](../architecture-details.md#local-types-boundary), les [bibliothèques de types Microsoft Windows](../microsoft-windows-types.md) et les [dates reproductibles des bibliothèques de types](../type-generation-reproducibility.md).

<a id="analysis-and-proofs"></a>
<!-- i18n-section: analysis-and-proofs -->
### Analyse et preuves

| Répertoire | Responsabilité |
|-----------|----------------|
| `lib/analysis/core` | Analyse partagée, domaines finis et orchestration des preuves |
| `lib/analysis/llvm` | Import LLVM, équivalence scalaire et récupération de boucles |
| `lib/analysis/arch` | Adaptateurs de récupération propres à l’ISA ; la récupération native d’interpréteur n’est implémentée que pour x64 |
| `lib/analysis/bytecode` | Validation et abaissement de bytecode externe, y compris JVM, Lua et Python |
| `lib/symbolic` | Exécution symbolique, exploration bornée des chemins et simplification MBA |
| `lib/solver` | Encodage de vecteurs de bits et résolution SAT, y compris le backend Z3 optionnel |
| `lib/concolic` | Inversions de branches concoliques avec rejeu |
| `lib/safety` | Audit de durée de vie du tas et recherche de débordement de copie |
| `lib/diff` | Comparaison binaire structurelle |

Un résultat de solveur non concluant n’autorise jamais une réécriture. Voir les [moteurs de preuve de vecteurs de bits](solver.md).

<a id="execution-and-other-inputs"></a>
<!-- i18n-section: execution-and-other-inputs -->
### Exécution et autres entrées

| Répertoire | Responsabilité |
|-----------|----------------|
| `lib/emulation` | Exécution CPU optionnelle et modèles de système d’exploitation invité |
| `lib/translate` | Traduction expérimentale de x86-64 vers AArch64 |
| `lib/modules` | Modules d’exécution déclarés par l’appelant |
| `lib/unpack` | Récupération d’exécutables packés |
| `lib/patch` | Patchs d’octets interactifs, assemblage et export |
| `lib/evm` | Analyse et émission EVM |
| `lib/sbf` | Analyse et émission Solana SBF |
| `lib/dalvik` | Décodage DEX partagé et exécution bornée |
| `lib/model` | Analyse hors ligne de modèles |
| `lib/web` | Analyse hors ligne d’artefacts web |
| `lib/plugin` | Hôte de plugins processus |
| `lib/tools` | Appels d’outils au-dessus de l’hôte de plugins |

<a id="strict-lifting-contract"></a>
<!-- i18n-section: strict-lifting-contract -->
## Contrat de lifting strict

Les décodeurs et les lifters démarrent en mode strict. Si une instruction se décode sans lifter, le lifter lève `UnliftedInstruction` avec son adresse, son mnémonique et ses opérandes. N’ignorez jamais une telle instruction, ne la devinez pas et ne la remplacez pas par un `NOP`, et n’attrapez jamais l’exception uniquement pour continuer. Les encodages illégaux font échouer le décodage même si le lifting strict est désactivé.

Pour l’inspection, `decompile --func` et l’atelier conservent une vue C partielle autour d’une instruction refusée et marquent son adresse. Une longueur inconnue n’arrête que ce chemin. Cette vue n’est pas recompilable, et `--check-all`, la sortie de l’unité entière et le lifting natif signalent toujours le refus.

L’admission d’une fonction exige des preuves d’instruction décodée et de flux de contrôle. L’absence de métadonnées de déroulement n’exclut pas une entrée, et admettre du code n’accorde aucune autorité pour réécrire les exceptions.

Pour corriger un refus :

1. Reproduisez-le avec la plus petite fixture pour cette architecture.
2. Ajoutez la sémantique dans `lib/lift/<ISA>`.
3. Vérifiez la forme LowIR dans `unittests/lift`.
4. Ajoutez un aller-retour Unicorn dans `unittests/semantic` lorsque l’instruction a un comportement observable.

<a id="format-and-isa-ownership"></a>
<!-- i18n-section: format-and-isa-ownership -->
## Propriété des formats et de l’ISA

Le chargement et la réécriture vivent séparément :

| Format | Chargement et relocalisations d’entrée | Patch et relocalisations de sortie |
|--------|-------------------------------|---------------------------------|
| PE/COFF | `lib/loader/COFF` | `lib/backend/codegen/COFF` |
| ELF | `lib/loader/ELF` | `lib/backend/codegen/ELF` |
| Mach-O | `lib/loader/MachO` | `lib/backend/codegen/MachO` |

Les lifters vivent dans `lib/lift/<ISA>` pour X86, AArch64, ARM, MIPS, RISCV, PowerPC, SPARC, Xtensa, AVR, M68K et SPU, avec les déclarations dans `include/neverd/lift`. L’émission LLVM propre à la cible est dans `lib/backend/llvm/<ISA>` et la génération de code dans `lib/backend/codegen/<ISA>`.

Placez les nouvelles règles propres à une cible pour les passes partagées dans des tables par cible, plutôt que dans des contrôles d’architecture insérés dans le code :

- Les faits d’ISA sont les traits `TargetRegInfo` dans `lib/ir/<ISA>/TargetRegInfo<ISA>.cpp`.
- Les règles de convention d’appel sont les entrées `CallArgumentConvention` dans `lib/ir/med/abi/<ISA>/MedCallConvention<Name>.cpp`, enregistrées dans `MedCallConvention.cpp`.
- Les fonctions qui ne retournent jamais sont listées par runtime sous `include/neverd/libc`.

Les autres cibles ont leurs propres guides : [MIPS](mips.md), [RISC-V et PowerPC](riscv-powerpc.md), [SPARC](../sparc.md), [Xtensa](../xtensa.md), [AVR](../avr.md), [Game Boy Advance](../game-boy-advance.md), [NE 16 bits](../ne.md), [EVM](evm.md) et [Solana SBF](sbf.md). Les entrées managées et bytecode ont aussi leurs propres guides : [récupération des artefacts Java](jvm-recovery.md), [récupération des artefacts Python](python-recovery.md), [récupération des sources Lua](lua-recovery.md), [WebAssembly](../wasm.md) et [assemblies .NET](../cil.md). Les contrats Motorola 68000 et les autres règles d’instruction sont dans les [détails d’architecture](architecture-details.md#motorola-68000). Voir aussi [Cell SPU](architecture-details.md#cell-spu). Les explications destinées aux utilisateurs, pour les instructions et les opérations IR, sont dans la [référence des instructions](../instruction-reference.md) et la [référence IR](../ir-reference.md). Voir les [contrats sémantiques x87](../x87-semantics.md) pour la propriété des requêtes et les limites actuelles.

<a id="support-and-test-depth"></a>
<!-- i18n-section: support-and-test-depth -->
## Prise en charge et profondeur des tests

Chaque cellule de la matrice de prise en charge du README est implémentée, mais aucune cellule n’a une couverture exhaustive de chaque opcode, cas limite d’ABI ou chaîne d’outils. `unittests/semantic/probe/patchfull/PatchFullSubstRTTests.cpp` couvre le backend de réécriture pour les 12 cellules. La profondeur d’intégration varie :

| Format | x86-64 | i386 | AArch64 | ARM32 |
|--------|--------|------|---------|-------|
| PE/COFF | Fixture liée | Grille backend | Fixture liée | Fixture Thumb liée |
| ELF | Fixture liée + aller-retour | Pipeline objet + aller-retour | Fixture liée + aller-retour | Fixture liée + aller-retour |
| Mach-O | Fixture liée\* | Pipeline objet PIC/sans PIC\* | Fixture liée\* | Grille backend |

- **Fixture liée** : un exécutable lié traverse le loader, le pipeline et le patch.
- **Pipeline objet** : un objet relogeable traverse le chargement, chaque étape IR et la décompilation, sans édition de liens ni exécution d’un binaire patché.
- **Grille backend** : une IR représentative traverse le générateur de code de réécriture et est comparée dans Unicorn, sans le loader de ce format.
- `*` : les fixtures Mach-O exigent une chaîne d’outils hôte pour la cible. macOS moderne ne peut pas lier d’exécutables i386, donc i386 utilise des objets thin.

Voir le [guide des tests](testing.md) pour les commandes.

<a id="where-to-edit"></a>
<!-- i18n-section: where-to-edit -->
## Où modifier

| Changement | Commencer ici | Vérifier avec |
|--------|------------|-------------|
| Ajouter ou corriger une instruction | `lib/lift/<ISA>` ; l’en-tête public du lifter si la répartition change | `unittests/lift` et un aller-retour dans `unittests/semantic` |
| Ajouter un `NdOp` | `include/neverd/ir/NdOps.h`, puis chaque consommateur de l’opération | `NeverDLiftTests` et les cas `NeverDSemanticTests` concernés |
| Modifier le CFG ou la découverte de fonctions | `lib/ir/low`, `lib/loader/discovery`, `lib/pipeline/PipelineFuncDetect.cpp` | Tests de lifting CFG et de tables de saut, suites de transformation ciblées |
| Ajouter une relocalisation d’entrée PE ou une règle de déroulement | `lib/loader/COFF` | `COFFARMFormatTests` ou une nouvelle fixture de loader |
| Ajouter une relocalisation de sortie PE ou une règle de patch | `lib/backend/codegen/COFF` | `PatchFormatTests`, `RewriteCodegenRTTests` et la grille backend PE |
| Modifier le comportement ELF ou Mach-O | `lib/loader/<Format>` ou `lib/backend/codegen/<Format>` | Tests de format correspondants et grille de réécriture |
| Modifier la récupération MedIR ou ABI | `lib/ir/med` | Tests de lifting des conventions d’appel et allers-retours inter-ISA |
| Modifier le flux de contrôle structuré | `lib/ir/high` | `NeverDCFGLoopXformTests` et tests de C structuré |
| Ajouter une transformation LLVM | `lib/pass/ir` et `include/neverd/pass/ir` | Suite de transformation ciblée, plus `NeverDPatchFullTests` si la sortie de patch change |
| Ajouter une opération d’API C | `include/neverd/sdk/NeverDCAPI.h` et `lib/sdk/capi/NeverDCAPI*.cpp` ; `SessionImpl.h` seulement pour l’état | Tests SDK et CLI ; conserver `neverd_last_error` et les conventions d’allocation |
| Ajouter une commande CLI | `tools/neverd/NeverDCLIOptions.cpp`, `NeverDCLI.h`, `tools/neverd/cmd/NeverDCmd*.cpp` et la répartition dans `neverd.cpp` | `unittests/semantic/common/CLIEndToEndTests.cpp`, `tools/neverd/tests/unified_cli_test.py` |
| Modifier l’analyse de sûreté mémoire | `lib/safety`, `include/neverd/safety`, `include/neverd/sdk/NeverDCAPISafety.h` | `NeverDSafetyTests` et `NeverDSafetyIntegrationTests` |
| Ajouter une régression sémantique | Un fichier ciblé dans `unittests/semantic`, enregistré dans `unittests/semantic/CMakeLists.txt` | Compiler son binaire de test, puis exécuter `ctest -R` |

Gardez les modifications ciblées. Ne touchez pas à des loaders, lifters ou backends sans rapport uniquement par souci d’uniformité.

<a id="directory-layout"></a>
<!-- i18n-section: directory-layout -->
## Organisation des répertoires

- Placez l’implémentation propre à l’architecture sous son composant dans `X86/`, `ARM/` ou `AArch64/`. `X86/` couvre i386, x64 et x87. Gardez les répartiteurs et interfaces partagés au niveau du composant.
- Le rendu C conserve les aides d’architecture dans `render/<architecture>/` et les interfaces partagées dans `render/HighC/` et `render/LLVMC/`.
- Le code d’exécution, d’analyse et de dépaquetage utilise `arch/<target>/`.
- Groupez le code de format par ELF, COFF et Mach-O, y compris les encodages et les enregistrements de déroulement propres au format.
- Placez les tests propres à l’architecture dans `x86/`, `x86_64/`, `x86_32/`, `arm32/` ou `aarch64/`.

Déplacer des fichiers ne change ni les cibles de composants, ni les symboles exportés, ni la sémantique des instructions.

<a id="source-and-object-replacement"></a>
<!-- i18n-section: source-and-object-replacement -->
## Remplacement de source et d’objet

`SourcePatchCompiler` possède l’identité du compilateur et la sélection d’artefacts. `validateSourcePatchTarget` admet la source et l’IR fournie, et `bindSourcePatch` authentifie les correspondances d’entrées IR. `PatchObject` possède les sections natives, les relocalisations et les plages FDE. `COFFSourceImage` installe la sortie PE produite par le compilateur. Les deux chemins publient via la transaction `publishSourcePatch`. Voir les [correctifs de source et objets natifs](source-patching.md) et, pour SEH et le déroulement C++, la [reconstruction des exceptions Windows](windows-exception-reconstruction.md).

<a id="cpu-execution"></a>
<!-- i18n-section: cpu-execution -->
## Exécution CPU

`lib/emulation` exécute le code invité indépendamment de tout système d’exploitation invité. Compilez-le seul avec `NEVERD_ENABLE_CPU_EMULATION`, ou avec `NEVERD_ENABLE_DRIVER_EMULATION` pour ajouter l’environnement de pilotes Windows x64.

| Répertoire | Responsabilité |
|-----------|----------------|
| `core/` | Mémoire, fautes, registres et règles d’exécution partagées |
| `arch/` | État x64 et ARM64, admission d’instructions et tables de pages |
| `backends/` | Unicorn, KVM (Linux), WHP (Windows) et HVF (macOS) |
| `abi/` | Conventions d’appel invitées |
| `runtime/` | Sessions CPU et budgets de charge |
| `os/` | Modèles Windows, Linux, Android et Darwin |

Pour les contrats vérifiés, `auto` choisit le backend matériel de l’hôte lorsque l’ISA correspond, et Unicorn sinon. Un matériel indisponible est une erreur, et l’exécution ne change jamais de backend après un effet. KVM Linux ARM64 et WHP Windows ARM64 ont encore des lacunes de validation.

Voir [exécution CPU](cpu-execution.md), [émulation](emulation.md), [émulation de processus](process-emulation.md), [émulation Darwin](darwin-emulation.md), [HVF macOS](macos-hvf.md) et [émulation de pilotes](driver-emulation.md). Voir aussi le [débogage distant](../remote-debugging.md), l’[émulation native Android](../android-native-emulation.md), les [noyaux GKI Android publiés](android-gki-kernels.md), les [images et modules du noyau Linux et Android](../linux-kernel.md), les [modules d’exécution](runtime-modules.md), le [dépaquetage](unpack.md), l’[ordonnancement des pilotes](driver-scheduling.md) et l’[inspection hors ligne des sauvegardes QEMU](../qemu-save-snapshot.md).
