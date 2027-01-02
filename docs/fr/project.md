**Langues**: [English](../../README.md) | [简体中文](../zh-CN/project.md) | [繁體中文](../zh-TW/project.md) | [日本語](../ja/project.md) | [한국어](../ko/project.md) | [Français](project.md) | [Deutsch](../de/project.md) | [Español](../es/project.md) | [Italiano](../it/project.md) | [Русский](../ru/project.md) | [العربية](../ar/project.md)

<!-- i18n-source: 9337f96721bd3a2a8e7bc9c44574ab553e0012955d84d4e6dbc3e2a824b66302 -->

<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/neverd-logo-dark.svg">
  <img src="../assets/neverd-logo-light.svg" width="72" alt="NeverD">
</picture>

# NeverD

**Moteur d’analyse binaire et de décompilation conçu pour l’IA — lifting 1:1 reposant sur LLVM**

PE · ELF · Mach-O · EVM · Solana SBF &nbsp;|&nbsp; x86-64 · i386 · AArch64 · ARM32 · EVM256 · SBF &nbsp;|&nbsp; SDK C + Python

[![AGPL-3.0](https://img.shields.io/badge/License-AGPL--3.0-blue.svg)](../../LICENSE)
[![C++20](https://img.shields.io/badge/Standard-C%2B%2B20-brightgreen.svg)](#compilation)
![Platform](https://img.shields.io/badge/Platform-macOS%20%7C%20Linux%20%7C%20Windows-informational.svg)
[![SDK](https://img.shields.io/badge/SDK-C%20%2B%20Python-orange.svg)](#sdk-et-plugins)

[Documentation](README.md) · [Android](android.md) · [iOS](ios.md) · [Feuille de route](roadmap.md) · [Contribuer](CONTRIBUTING.md)

</div>

---

<!-- i18n-section: acceptable-use -->

## Utilisation acceptable

La rétro-ingénierie assistée par IA permet désormais de reconstituer les protections d’un logiciel client assez fidèlement pour publier un contournement reproductible, ce qui complique la défense de ceux qui maintiennent ces clients. Pour préserver l’écosystème de la sécurité des logiciels clients, n’utilisez pas NeverD pour publier des méthodes, du code ou des analyses qui contournent, désactivent ou détruisent les protections d’un logiciel client.

Dans le cadre d’un travail de sécurité, utilisez NeverD uniquement pour l’analyse de logiciels malveillants ou de Claude Code. Ne l’utilisez pas pour vous introduire dans un système, perturber ou détruire un service, voler des données ou des identifiants, ni pour porter atteinte de quelque autre manière à la sécurité des réseaux. Vous êtes tenu de respecter les lois applicables et responsable des conséquences d’un usage abusif ; les auteurs et les contributeurs déclinent toute responsabilité.

NeverD est publié sous [GNU AGPL version 3](../../LICENSE). Cet avis ne modifie pas cette licence, y compris son exclusion de garantie et sa limitation de responsabilité.

<!-- i18n-section: overview -->

## Vue d’ensemble

NeverD est un moteur d’analyse et de décompilation pour le code natif et les contrats intelligents, fondé sur un **lifting 1:1 au niveau des instructions** : la sémantique est écrite à la main, si bien que chaque instruction prise en charge conserve son comportement observable dans la sortie. Il charge des fichiers **PE**, **ELF**, **Mach-O**, du bytecode **EVM** historique et des programmes Solana **SBF**, et produit du **LLVM IR**, du **C**, du **Rust** pour SBF, du **Solidity** pour EVM ou, sur les cibles natives, un **binaire réécrit**. Le code natif est décodé avec [Capstone](https://www.capstone-engine.org/) ; EVM et SBF utilisent des décodeurs dédiés, adaptés à chaque version, et un IR par étapes.

- **Des échecs explicites** — le mode strict est activé par défaut : une instruction sans implémentation de lifting lève l’exception `UnliftedInstruction` ; elle n’est jamais ignorée, devinée ni remplacée discrètement par un `NOP`.
- **Un pipeline, plusieurs sorties** — `lift` → LLVM IR · `decompile` → C / Solidity / Rust · `patch` → PE / ELF / Mach-O réécrit (trampolines de section ou écrasement sur place).
- **Conçu pour l’IA et les intégrateurs** — la CLI, les intégrateurs et les agents partagent un seul moteur, **`libneverd`**, via une API C pure aux erreurs déterministes, avec des sorties structurées en C, LLVM IR et JSON. Aucun d’eux n’est lié directement à Capstone, à LLVM ni au C++ interne.
- **Boîte à outils d’analyse** — informations de débogage, signatures, plugins et passes d’obfuscation optionnelles.
- **Exécution invitée** — des processus bornés, des bibliothèques natives Android, [des fonctions et des modules du noyau Linux et Android](../linux-kernel.md) et des pilotes Windows x64 s’exécutent sur Unicorn (exécution logicielle x64/ARM64) ou, sur les hôtes compatibles, sur KVM (Linux), WHP (Windows) ou HVF (macOS). Voir [Exécution CPU et environnements invités](emulation.md).

<!-- i18n-section: supported-targets -->

## Cibles prises en charge

| | **x86-64** | **i386** | **AArch64** | **ARM32** |
|---|:---:|:---:|:---:|:---:|
| **PE** (Windows) | ✓ | ✓ | ✓ | ✓ |
| **ELF** (Linux / Android) | ✓ | ✓ | ✓ | ✓ |
| **Mach-O** (macOS / iOS) | ✓ | ✓ | ✓ | ✓ |

Chaque case est implémentée, même si la profondeur d’intégration varie ; voir la [matrice de couverture de l’architecture](architecture.md#support-and-test-depth). Mach-O i386 utilise des objets relogeables thin (mono-architecture), car le macOS actuel ne sait plus lier les anciens exécutables i386. Une bibliothèque statique (`.a` ou `.lib`) se charge un membre objet à la fois, choisi avec `--archive-member`. Les programmes et bibliothèques PlayStation Vita non chiffrés (SELF ou ELF) se chargent comme du code ARM32, et les fonctions système qu’ils importent reçoivent leurs noms publiés.

Les autres cibles ont chacune leur propre guide :

| Cible | Périmètre | Guide |
|-------|-----------|-------|
| **MIPS** ELF | Désassemblage, reconstruction du CFG, sortie C et LLVM. Les fonctions admises se recompilent en ELF relogeable, et `neverd patch --relink` reconstruit des exécutables à adresse fixe, des PIE et des bibliothèques partagées. Les fichiers R5900 de la PlayStation 2 (EABI, n32 et o32) se décompilent avec leur cœur entier, les multiplications de l’Emotion Engine et ses chargements et rangements de 128 bits. | [MIPS](mips.md) |
| **RISC-V** ELF, UEFI PE, image d’application ESP | Expérimental. ELF prend en charge RV32 (ILP32, ILP32D) et RV64 (LP64, LP64D) little-endian avec les extensions M, A, C et certaines fonctions Zba, Zbb, Zbs, Zbkb, Zcb, Zicond, Zicntr, Zihpm et Zicsr. Les images EFI liées pour RV32 et RV64 utilisent l’ABI pour les entiers avec M, A, C et Zicsr. Les images d’application ESP32-C2, ESP32-C3, ESP32-C6 et ESP32-H2 se chargent en RV32IMC ou RV32IMAC sous l’ABI pour les entiers. | [RISC-V et PowerPC](riscv-powerpc.md) |
| **PowerPC** ELF, module Wii U | Expérimental. PPC32 System V et PPC64 ELFv1 / ELFv2, big-endian et little-endian : un sous-ensemble d’instructions entières scalaires, la virgule flottante scalaire sur PPC32, les instructions préfixées POWER10 et une partie de VMX. Les programmes et bibliothèques Wii U (RPX, RPL) se chargent en PPC32. | [RISC-V et PowerPC](riscv-powerpc.md) |
| **SPARC** ELF | Expérimental. SPARC32 (V8, V8+) et SPARC64 (V9), big-endian : un sous-ensemble d’instructions entières avec créneaux de délai, fenêtres de registres, imports PLT et code indépendant de la position de GCC. | [SPARC](../sparc.md) |
| **Xtensa** ELF, image d’application ESP | Expérimental. Code little-endian ESP32 et ESP8266 sous les ABI fenêtrée et CALL0, et images d’application ESP32, ESP32-S2 et ESP32-S3 : fenêtres de registres, réserves de littéraux, boucles sans surcoût, virgule flottante simple précision, opérations atomiques et registres propres au processeur. | [Xtensa](../xtensa.md) |
| **AVR** ELF | Expérimental. Exécutables pour microcontrôleurs AVR 8 bits des cœurs avr2 à avr6, tels que avr-gcc et Clang les lient : opérations 16 bits sur les paires de registres, cadre de pile, drapeaux, instructions de saut conditionnel et mémoire programme. | [AVR](../avr.md) |
| Cartouche **Game Boy Advance** | Expérimental. Détection de l’en-tête, mappage de la ROM et analyse du code ARM/Thumb accessible. | [Analyse des cartouches](../game-boy-advance.md) |
| **Motorola 68000** ELF et binaires plats | Prise en charge expérimentale des instructions sur entiers et de la sortie C pour les objets gros-boutistes, les exécutables statiques et les cartouches Mega Drive à adressage linéaire. Pour les binaires plats, on peut aussi choisir le 68010 ou le 68020. | [Analyse du 68000](../architecture-details.md#motorola-68000) |
| **Cell SPU** ELF | Prise en charge expérimentale des images ELF32 statiques gros-boutistes en mémoire locale. La sortie C couvre les opérations entières et flottantes. Les accès aux périphériques exigent des fonctions externes. | [Cell SPU](architecture-details.md#cell-spu) |
| **EVM** | Les 150 opcodes attribués jusqu’à Fusaka → LLVM `i256`, C23 `_BitInt(256)` et Solidity. | [EVM](evm.md) |
| **Solana SBF** | Programmes ELF v0–v4 → LLVM, C11 portable et Rust sûr. | [Solana SBF](sbf.md) |
| **Android / iOS** | `neverd mobile` expérimental : APK, DEX et smali → Java ; IPA, `.app` et Mach-O → C, Objective-C et Swift ; rapports JSON. | [Présentation](mobile.md), [Android](android.md), [iOS](ios.md) |

RISC-V, PowerPC, SPARC, Xtensa et AVR prennent en charge le lifting strict, la reconstruction du CFG et la sortie en C structuré et en LLVM ; la réécriture native n’est pas encore disponible pour eux.

<!-- i18n-section: how-it-works -->

## Fonctionnement

```text
Binaire (PE / ELF / Mach-O)
  → Chargeur + DebugInfo
  → Décodage Capstone
  → LowIR     NdOps indépendants de l’architecture · CFG
  → MedIR     types · ABI · appels · mémoire · SSA
       │
       ├─ lift        MedIR → LLVM IR
       ├─ decompile   MedIR → HighIR → C
       │              MedIR → LLVM IR → opt → C   (--llvm)
       └─ patch       MedIR → LLVM IR → codegen → binaire

EVM (brut / hex / artefact de compilateur)
  → normalisation du runtime + décodage tenant compte des hardforks
  → EVM LowIR → EVM MedIR SSA à pile → EVM HighIR reconstruit
       ├─ lift        → LLVM i256/i512 vérifié
       └─ decompile   → C23 _BitInt(256) ou reconstruction Solidity

Solana SBF ELF (v0-v4)
  → chargeur legacy/strict tenant compte de la version + vérificateur
  → SBF LowIR → MedIR normalisé → SBF HighIR reconstruit
       ├─ lift        → ABI runtime LLVM i64 vérifiée
       └─ decompile   → C11 portable ou Rust stable sûr
```

| Étape | Rôle |
|-------|------|
| **LowIR** | Environ 80 opcodes `NdOp` + CFG |
| **MedIR** | Types, conventions d’appel, modèle mémoire, SSA |
| **HighIR** | Flot de contrôle structuré (`if` / `while` / `for`) |
| **LLVM** | Optimiser, émettre du C ou générer du code machine |

<!-- i18n-section: quick-start -->

## Démarrage rapide

```bash
# Compilation (la première compilation construit aussi le fork LLVM ; voir « Compilation »)
git submodule update --init --recursive
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

# Lifter, décompiler, patcher
./build/bin/neverd lift -o out.ll binary
./build/bin/neverd decompile -o out.c binary
./build/bin/neverd patch --hello -o patched binary

# EVM, Solana SBF, Android
./build/bin/neverd decompile --language=solidity contract.evm -o contract.sol
./build/bin/neverd decompile --language=rust program.so -o program.rs
./build/bin/neverd mobile app.apk -o recovered-android

# Inspecter
./build/bin/neverd info binary
./build/bin/neverd funcs binary
./build/bin/neverd disasm --func 0x401000 binary
```

<!-- i18n-section: cli-install -->

## Installation et mise à jour de la CLI

Installez ou mettez à jour la CLI autonome sous Linux ou macOS :

```bash
curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh
```

Installez ou mettez à jour la CLI autonome sous Windows PowerShell :

```bash
irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex
```

Les archives ZIP de la CLI et de la version de bureau pour Windows contiennent `bin/` à la racine. Pour une installation manuelle, extrayez toute l’archive dans un dossier vide réservé à NeverD. Les mises à jour remplacent ce dossier.

Le canal par défaut est nightly. Fixez un canal ou une étiquette publiée avec `NEVERD_CHANNEL=stable` ou `NEVERD_VERSION=v3389.0.1`. Après l’installation, `neverd update` télécharge l’archive CLI correspondant à cette installation.

Le paquet CLI comprend également l’espace de travail terminal de Harness et l’environnement d’exécution nécessaire. Lancez `neverd-harness-tui` ou son alias court `ndh-tui` pour l’ouvrir.

À partir de la version nightly `v3389.0.1-nightly.20270101`, la CLI autonome pour macOS est signée avec Developer ID et notariée par Apple. L’installateur `curl ... | sh` utilise `neverd-<version>-cli-macos-arm64.tar.xz`, et `neverd-<version>-cli-macos-arm64.zip` peut être téléchargé manuellement. Les installations avec `curl ... | sh` fonctionnent directement. Si vous téléchargez le ZIP manuellement avec un navigateur, vous n’avez plus besoin d’exécuter `xattr` : macOS vérifie la notarisation en ligne lors du premier lancement.

Les paquets CLI n’incluent pas la base de données de signatures, quelle que soit la plateforme ; elle est téléchargée à la demande.

**Avec un assistant IA :** copiez le chemin affiché après `AI skill:` dans une demande de ce type :

> Lis `<path-to-SKILL.md>` et explique-moi comment déterminer le format et l’architecture d’un binaire avec NeverD.

Si vous avez décompressé l’archive vous-même, utilisez `bin/skills/neverd-cli/SKILL.md` dans le dossier d’extraction. Laissez `references/` à côté de ce fichier. Le programme d’installation n’enregistre pas la compétence et ne modifie pas les paramètres de l’assistant.

En mode interactif, `neverd update` affiche le même chemin sur la sortie d’erreur après le remplacement de la version portable. Si une ancienne CLI a effectué la mise à jour, la première commande interactive en mode texte affiche ce rappel une seule fois, à condition que l’archive CLI correspondante soit encore en cache. Les sorties JSON, les redirections, la CI et les mises à jour sans intervention (`--yes` ou `--apply`) n’affichent pas ce rappel et ne le marquent pas comme lu.

<!-- i18n-section: building -->

## Compilation

**Prérequis :** CMake ≥ 3.20 · Ninja · un compilateur C++20 · sous-modules Git (dont le fork LLVM et Capstone)

La première compilation de NeverD inclut celle du fork LLVM à partir des sources, ce qui prend souvent 30 à 60 minutes ; les compilations suivantes sont incrémentales. Les préréglages de `CMakePresets.json` sont `release`, `relwithdebinfo` et `debug`.

| Sortie | Description |
|--------|-------------|
| `build/bin/neverd` | CLI unifiée |
| `build/bin/libneverd.*` | Bibliothèque partagée du moteur |
| `build/bin/sdk/` | Racine d’inclusion canonique du SDK C ; conservez la hiérarchie `neverd/sdk/`, comme dans `<neverd/sdk/NeverDCAPI.h>` |
| `build/bin/sdk/python/` | Paquet de plugins Python typé et exemples |
| `build/bin/signature/` | Bibliothèques de signatures fournies |
| `build/bin/skills/neverd-cli/SKILL.md` | Skill CLI hors ligne et références locales |

Exécutez les tests avec :

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --target check-neverd
```

`check-neverd` exécute tous les tests ; `check-neverd-semantic` n’exécute que les allers-retours sémantiques Unicorn. [Tester NeverD](testing.md) détaille les cibles individuelles, les étiquettes CTest, les prérequis des fixtures et la grille de réécriture inter-formats.

| Option CMake | Défaut | Description |
|--------------|--------|-------------|
| `NEVERD_BUILD_SHARED` | `ON` | Compiler `libneverd` |
| `NEVERD_ENABLE_PYTHON_PLUGINS` | `ON` | Intégrer la prise en charge des plugins CPython 3.10+ |
| `NEVERD_BUILD_PLUGINS` | `OFF` | Compiler les plugins d’exemple |
| `BUILD_TESTING` | `OFF` | Compiler les tests unitaires |
| `NEVERD_ENABLE_SEMANTIC_TESTS` | `ON` | Tests sémantiques dépendant d’Unicorn (si `BUILD_TESTING=ON`) |

Si Gatekeeper bloque une version macOS que vous avez compilée vous-même en raison de la mise en quarantaine, exécutez `xattr -dr com.apple.quarantine <path>` sur cette version avant de la lancer.

<!-- i18n-section: desktop-workbench -->

## Atelier de bureau

L’[atelier de bureau](gui.md), optionnel, reprend la disposition et les raccourcis des désassembleurs interactifs classiques : vues désassemblage, graphe, pseudo-code, IR, hexadécimal et listes, thème inspiré de Visual Studio Code, 11 langues d’interface et bases de données de projet `.nddb`. L’analyse s’exécute dans un processus worker distinct, sans dépendance à Qt : une compilation CLI seule reste donc indépendante de Qt. Le [dossier de validation](gui-qualification.md) recense les flux de travail pris en charge et les validations de plateforme encore requises avant publication.

![Atelier de bureau NeverD en thème sombre : liste des fonctions, désassemblage AArch64, pseudo-code et fenêtre Sortie](../assets/neverd-workbench.jpg)

**Installation de la version bureau.** Téléchargez les paquets de la version bureau depuis [GitHub Releases](https://github.com/NeverSight/NeverD/releases). À partir de la version nightly `v3389.0.1-nightly.20270101`, macOS propose deux paquets pour la version bureau :

- **Signé et notarié (recommandé) :** `neverd-<version>-macos-arm64.pkg` est signé avec Developer ID et notarié par Apple. Installez-le directement, sans avertissement de Gatekeeper et sans étape `xattr`. Il n’inclut pas la volumineuse base de données de signatures. Lors de la première application des signatures, l’atelier de bureau propose de télécharger cette base depuis GitHub dans `~/Library/Application Support/NeverD/signature` ; une connexion à Internet est nécessaire. Si `NEVERD_SIGNATURE_DIR` désigne un répertoire contenant une base de données de signatures existante, NeverD peut également la lire à cet emplacement.
- **Non signé :** `neverd-<version>-macos-arm64.tar.xz` n’est pas signé, mais inclut la base de données de signatures et fonctionne donc hors ligne. Avant le premier lancement, exécutez `xattr -dr com.apple.quarantine <path>`.

Sous Linux et Windows, les paquets complets de la version bureau incluent toujours la base de données de signatures.

**Installation sous Windows.** Choisissez `<arch>` = `x64` ou `arm64` selon votre ordinateur. Les deux paquets de la version bureau incluent la base de données de signatures.

- **Programme d’installation (recommandé) :** Exécutez `neverd-<version>-windows-<arch>-setup.exe`. Par défaut, il demande les droits d’administrateur et installe NeverD pour tous les utilisateurs dans `%ProgramFiles%\NeverD`. Vous pouvez aussi l’installer uniquement pour l’utilisateur actuel dans `%LOCALAPPDATA%\Programs\NeverD`. Il crée des raccourcis dans le menu Démarrer pour NeverD et NeverD Harness et, par défaut, des raccourcis sur le bureau ainsi qu’une entrée PATH pour les outils en ligne de commande. L’outil de mise à jour intégré utilise le nouveau paquet d’installation pour mettre à niveau automatiquement la version installée. Vous pouvez aussi exécuter le nouveau programme d’installation manuellement pour effectuer une mise à niveau sur place. Pour désinstaller, utilisez Paramètres Windows → Applications ; les données utilisateur dans AppData sont conservées.
- **ZIP portable :** Extrayez l’intégralité de `neverd-<version>-windows-<arch>.zip` dans un dossier vide et exécutez `bin\neverd-gui.exe` ou `bin\neverd-harness-gui.exe`. Le ZIP ne crée pas de raccourcis.
- **CLI avec PowerShell :** Installez uniquement les outils en ligne de commande autonomes, y compris l’espace de travail du terminal, avec `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`.

Les paquets Windows ne sont actuellement pas signés. Lors du premier lancement d’un programme d’installation téléchargé depuis un navigateur, Windows SmartScreen peut afficher un avertissement concernant un éditeur inconnu. Sélectionnez une seule fois **Informations complémentaires → Exécuter quand même**. Les applications installées n’affichent plus cet avertissement. L’installation de la CLI avec la commande PowerShell ne déclenche pas SmartScreen.

<!-- i18n-section: cli -->

## CLI

`neverd --version` affiche la version de NeverD et celle de LLVM utilisée pour la compilation.

Dans l’[inspecteur d’objets](object-inspector.md), `neverd objdump` examine les champs sur disque et `neverd objedit` permet de prévisualiser les modifications et d’exporter une copie.

```text
neverd <command> [options] <binary>
```

`neverd --help` liste toutes les commandes, et `neverd <command> --help` leurs options.
`neverd --check-update` indique l'identité de la version actuelle et si une version plus récente existe. `neverd update` télécharge et vérifie la version adaptée à cette installation.

<!-- i18n-section: pipeline -->

### Commandes du pipeline

| Commande | Sortie | Description |
|----------|--------|-------------|
| `lift` | `.ll` | Lifter vers LLVM IR |
| `decompile` | `.c` / `.sol` / `.rs` | C, Solidity pour EVM ou Rust pour SBF, au choix avec `--language` |
| `decompile --check-all` | compteurs | Traite chaque fonction chargée en C par défaut ; chaque corps est supprimé après vérification |
| `decompile --llvm` | `.c` | Via LLVM IR et l’optimiseur |
| `decompile --stack-layout` | `.c` | Dans le code C, afficher la disposition complète de la pile au lieu des variables locales compactes, y compris avec `--llvm` |
| `decompile --func ADDR --stack-offset-names` | `.c` | Nommer les variables locales indépendantes selon leur [décalage par rapport au pointeur de pile (SP) à l’entrée de la fonction](../gui-stack-frame.md), par exemple `local_C` pour SP − 12 |
| `decompile --devirtualize` | `.c` + JSON optionnel | Reconstruction expérimentale d’interpréteurs x64 ; nécessite `--func` ; voir le [contrat et les exemples](interpreter-recovery.md) |
| `fast-decompile` | `.c` | Pseudo-code rapide pour la lecture ; non recompilable |
| `decompile --inline-asm` | text / JSON | Listing en lecture seule dans la signature de fonction ; `--asm-syntax=auto|intel|att` sur x86 ; `--language=c` impose l’enveloppe C |
| `wasm` | `.c` / JSON | [Modules binaires WebAssembly](../wasm.md) |
| `cil` | `.c` / JSON | [Assemblys .NET managés](../cil.md) |
| `bytecode` / `bytecode-observe` | `.c` / JSON | [Profils de décodage externes et observations bornées](../bytecode-profiles.md) |
| `web` | JSON | [Analyse hors ligne de JavaScript, des cartes de sources, des archives et des paquets](web-analysis.md) |
| `java` | Java / IR JVM / bytecode / JSON | [Fichiers class et JAR multi-release](jvm-recovery.md) |
| `python` | `.py` / JSON / composants natifs | [Reconstruction d’artefacts CPython et PyInstaller](python-recovery.md) |
| `lua` | `.lua` / `.luau` / JSON | [Reconstruction de sources Lua, LuaJIT et Luau](lua-recovery.md) |
| `mobile` | `.java` / `.c` / `.m` / `.swift` + JSON | Expérimental : [Android](android.md), [iOS](ios.md) |
| `patch` | binaire | Réécrire le code machine |
| `patch-bytes` | binaire | Prévisualiser, appliquer, rétablir ou exporter des correctifs d’octets sur place |
| `ne` | listing / C | [Modules NE 16 bits](../ne.md) |
| `unpack` | binaire | [Dépaquetage des exécutables compressés](unpack.md) |

Pour l’inspection, `decompile --func` (sortie C par défaut) et les pages C et LLVM vers C de l’atelier conservent une vue partielle si une instruction empêche le levage complet. Cette vue affiche le pseudocode par instruction et signale les emplacements refusés par de l’assembleur en ligne et leur adresse. Une longueur inconnue interrompt uniquement le chemin concerné, pas les autres blocs connus. Ce listing ne peut pas être recompilé en C. `--check-all`, la sortie de l’unité entière et le levage natif signalent toujours le refus initial.

```bash
# Pseudo-code dans le langage du programme (C++, Rust, Go ou C)
neverd decompile --language=source -o out.rs rust-binary
neverd decompile --language=cpp -o out.cpp cpp-binary
neverd decompile --language=go --func main.main go-binary

# Transformations optionnelles pour une fonction native (le HighC ordinaire les ignore)
neverd decompile --func main --symbolic-simplify -o enhanced.c binary
neverd decompile --func main --llvm --llvm-opt=O3 -o optimized.c binary
neverd decompile --func main --llvm --llvm-opt=custom \
  --llvm-passes=instcombine,early-cse,simplifycfg,dce -o cleaned.c binary

# Instructions natives en lecture seule dans la signature de fonction
neverd decompile --func main --inline-asm --asm-syntax=intel -o main.asm binary

# Reconstruction d’interpréteur
neverd decompile program --func vm_entry --devirtualize --vm-control=r10 \
  --recovery-report recovery.json -o recovered.c
```

```bash
neverd patch --hello -o patched binary
neverd patch --from-ir repl.ll -o patched binary
neverd patch --from-source repl.c --entry replacement --func 0x401000 -o patched binary
neverd patch --mode inplace -o patched binary
neverd patch --subst --flatten --mba -o patched binary
```

Les correctifs de source peuvent utiliser Clang, le mode ordinaire de NeverC ou GCC via les [profils source/objet vérifiés](source-patching.md). Les objets natifs conservent le code machine d’origine ; la compatibilité compilateur/runtime et la propagation des exceptions sont vérifiées profil par profil.

Pour un binaire ARM 32 bits qui ne précise pas le mode ARM/Thumb d’une fonction, déclarez le mode du point d’entrée avant de décompiler. Répétez l’option pour les autres points d’entrée, avec `:arm` si nécessaire :

```bash
neverd decompile --arm-function-mode=0xADDRESS:thumb -o output.c binary
```

Une déclaration en conflit avec les métadonnées vérifiées du binaire fait échouer le chargement ; une déclaration valide n’affecte que son propre point d’entrée. L’API C expose le même réglage préalable au chargement via `neverd_session_set_arm_function_mode()`.

<!-- i18n-section: analysis -->

### Commandes d’analyse

| Commande | Rôle |
|----------|------|
| `info` / `dashboard` / `headers` | Métadonnées et vue d’ensemble |
| `funcs` | Fonctions découvertes |
| `identify` | Façons dont NeverD peut charger un fichier, comme dans la boîte de chargement |
| `disasm` | Désassemble une fonction par nom ou adresse avec `--func` ; ajoutez `--instruction` et une adresse hexadécimale pour inspecter son LowIR reconstruit |
| `objdump` / `objedit` | [Inspecteur d’objets](object-inspector.md) |
| `isa` | [Expliquer les instructions machine dans les 11 langues d’interface](../instruction-reference.md) |
| `ir` | [Expliquer les opérations LowIR et MedIR dans les 11 langues d’interface](../ir-reference.md) |
| `sym-explore` | Exploration bornée de chemins LowIR natifs (`--func` ; sortie JSON) |
| `concolic` | Graines de branches conditionnelles LowIR vérifiées par rejeu |
| `simplify` | [Simplifier une expression de vecteur de bits](solver.md) |
| `optimize-ir` | Optimiser du LLVM IR textuel de façon transactionnelle |
| `scan --gguf` | [Inspecter des modèles locaux, comparer des tenseurs et vérifier une reconstruction GGUF distincte](model-scan.md) |
| `scan` | [Vérifier la durée de vie des objets, l’initialisation, les bornes et les chaînes de format (JSON)](memory-safety-scan.md) |
| `hex` | Dump hexadécimal à une adresse |
| `cfg` / `callgraph` | CFG / graphe d’appels (JSON ; DOT ou SVG en option) |
| `paths` | Chemins d’appels entre fonctions via des points de passage |
| `calltree` | Appelants et appelés d’une fonction, jusqu’à une profondeur choisie |
| `xrefs` | Références croisées |
| `switches` | Tables de sauts de `switch` issues de l’analyse du programme entier |
| `types` | Types locaux, disposition et rendu source |
| `items` | Définir ou lister des éléments de données |
| `operands` | Afficher les opérandes dans une base choisie, ou lister ces formats |
| `function-edits` | Créer, supprimer ou lister des modifications de fonctions |
| `analysis-sections` | [Lister, ajouter ou retirer des sections d’image d’analyse](analysis-sections.md) |
| `strings` / `search` | Chaînes / recherche d’octets ou de texte |
| `imports` / `exports` / `symbols` / `relocs` | Tables |
| `segments` / `sections` / `entrypoints` | Organisation |
| `diff` | Comparer deux binaires (`-a` / `-b`) |
| `lineage` | [Suivre des fonctions à travers des comparaisons de binaires conservées](../binary-diff-lineage.md) |
| `bench` | Banc d’essai de performances (mesures au format JSON) |
| `sigmaker` / `sigmaker --verify` | Générateur de `.pat` à partir de bibliothèques statiques |
| `emulate` | [Émulation de processus invités](process-emulation.md) |
| `emulate-driver` | [Émulation des pilotes Windows](driver-emulation.md) |
| `execution` | [Contrôler une charge persistante avec des lignes JSON](runtime-modules.md) |
| `cpu-capabilities` | [Interroger la configuration, les capacités et les backends CPU](cpu-execution.md) |
| `x87-capabilities` | [Rapporter les capacités sémantiques x87 délimitées](../x87-semantics.md) |
| `translate-object` | [Compiler un sous-ensemble x86-64 borné vers un objet AArch64 audité](architecture-details.md) |
| `debug` | [Débogage distant](../remote-debugging.md) |
| `sigs` | Motifs de signatures (`--auto`) |
| `modules` | Inspecter ou valider des ressources de modules d’exécution explicites |
| `rename` / `annotate` / `bookmarks` | Annotations de session |
| `export` | Exporter les résultats |
| `arch` | [Afficher le désassemblage, le graphe de contrôle ou le pseudocode avec un plugin de processeur Python (exemples Tiny8 et Zenella)](architecture-plugins.md) |
| `plugins` | Lister ou exécuter des plugins |
| `setup-git` / `merge-project` | Préparer le partage git et la fusion à trois voies des projets NeverD |

La plupart des commandes d’analyse acceptent `--json`. `sigs --auto` choisit le jeu de signatures fourni qui correspond au format, à l’architecture et à la largeur en bits (voir la [sélection des signatures](signature-selection.md)). `sigs --fetch` installe la bibliothèque dans `signature/` à côté du programme ou de l’`.app`. Seuls les paquets macOS signés avec un certificat utilisent le dossier Application Support de l’utilisateur. Dans un terminal, `sigs --fetch` affiche la taille du téléchargement et demande confirmation. Utilisez `--yes` pour télécharger sans confirmation. Cette option est obligatoire si l’entrée standard n’est pas un terminal. Les grandes bibliothèques analysées sont mises en cache dans le répertoire de cache de l’utilisateur ; `NEVERD_SIGNATURE_CACHE` désigne un autre répertoire, et `off` désactive le cache.

<!-- i18n-section: sdk-and-plugins -->

## SDK et plugins

Les intégrateurs utilisent l’**API C pure** de `libneverd` :

| En-tête | Rôle |
|---------|------|
| `NeverDCAPI.h` | Session, lift, décompilation, patch, IR / CFG, annotations |
| `NeverDPlugin.h` | ABI des plugins en bibliothèque dynamique |

```c
neverd_session_t s = neverd_session_create();
neverd_session_load(s, "binary.exe");
neverd_session_analyze(s);

const char *c = neverd_decompile(s, 0x401000);
neverd_free_string(c);
neverd_session_destroy(s);
```

Pour EVM, `neverd_decompile_all_ex(..., NEVERD_OUTPUT_SOLIDITY, ...)` sélectionne explicitement Solidity ; l’ancienne fonction `neverd_decompile_all` produit toujours du C. Voir les [exemples d’API C pour EVM](evm.md#c-api).

Les bibliothèques partagées natives et les fichiers Python `.py` partagent un même cycle de vie de plugin et sont détectés dans `<neverd-dir>/plugins`, `~/.neverd/plugins` et `$NEVERD_PLUGIN_PATH`. Compilez l’exemple natif avec `-DNEVERD_BUILD_PLUGINS=ON` ; le [guide des plugins natifs](plugins.md) couvre le descripteur, les callbacks, les étapes de compilation et les règles d’ABI. La prise en charge de Python est activée par défaut et peut être désactivée avec `-DNEVERD_ENABLE_PYTHON_PLUGINS=OFF` ; le [guide des plugins Python](python-plugins.md) décrit le SDK typé et le processus de paquetage.

Enregistrez une seule fois les serveurs MCP locaux sur stdio et les plugins de processus dans le [centre d’outils de Harness](harness-tools.md). Accordez les accès séparément à Harness et aux clients externes. Une seule entrée par client suffit pour la passerelle MCP.

<!-- i18n-section: contributing -->

## Contribuer

Tout le développement est intégré dans la branche **`dev`**. [CONTRIBUTING.md](CONTRIBUTING.md) couvre la mise en place, les compilations Release et Debug, le style, les tests ciblés et les exigences applicables aux pull requests. Les guides d’[architecture](architecture.md), de [détails d’architecture](architecture-details.md), de [principes d’implémentation](../development-principles.md), de [tests](testing.md) et de [détails des tests](testing-details.md) associent les changements courants au code et aux suites de tests concernés.

<!-- i18n-section: license -->

## Licence

NeverD est sous licence [GNU AGPL version 3 uniquement](../../LICENSE). Si vous redistribuez du code couvert ou ses adaptations, y compris une réutilisation assistée par IA/LLM et des transformations de code fondées sur LLVM, conservez ses mentions de copyright, de licence et de garantie, ainsi que l’attribution du projet et les sources indiquées dans [NOTICE](../../NOTICE). [Attribution et citation](ATTRIBUTION.md) décrit les exigences, le périmètre et des exemples ; pour des références traçables, citez le fichier source et la version ou le commit exact. [CITATION.cff](../../CITATION.cff) fournit des métadonnées de citation logicielle, mais une citation ne remplace pas le respect de la licence.

Les composants LLVM conservent leur licence Apache-2.0 WITH LLVM-exception, et Capstone ainsi que les autres [sources tierces](../../third_party/README.md) conservent leurs propres licences.
