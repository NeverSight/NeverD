**Langues**: [English](../README.md) | [简体中文](../zh-CN/README.md) | [繁體中文](../zh-TW/README.md) | [日本語](../ja/README.md) | [한국어](../ko/README.md) | [Français](README.md) | [Deutsch](../de/README.md) | [Español](../es/README.md) | [Italiano](../it/README.md) | [Русский](../ru/README.md) | [العربية](../ar/README.md)

<!-- i18n-source: fa8b1021d1267ce4066d9077b1f8311648a8824af25d3254295b93b9b1fec348 -->

[← Projet NeverD](project.md)

# Documentation NeverD

L’aperçu du projet, la compilation et le CLI se trouvent dans le README du dépôt. Les références de conception et de test destinées aux contributeurs sont regroupées ici.

Installez ou mettez à jour la CLI autonome sous Linux ou macOS avec `curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh`. Sous Windows PowerShell, utilisez `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`. Fixez `NEVERD_CHANNEL=stable` ou `NEVERD_VERSION=v3389.0.1`, puis lancez `neverd update`. À partir de la version nightly `v3389.0.1-nightly.20270101`, la CLI autonome pour macOS est signée avec Developer ID et notariée par Apple. L’installateur `curl ... | sh` utilise `neverd-<version>-cli-macos-arm64.tar.xz`, et `neverd-<version>-cli-macos-arm64.zip` peut être téléchargé manuellement. Les installations avec `curl ... | sh` fonctionnent directement, et un ZIP téléchargé manuellement avec un navigateur ne nécessite plus `xattr`, car macOS vérifie la notarisation en ligne lors du premier lancement. Les paquets CLI n’incluent pas la base de données de signatures, quelle que soit la plateforme ; elle est téléchargée à la demande. Le paquet CLI comprend également l’espace de travail terminal de Harness et l’environnement d’exécution nécessaire. Lancez `neverd-harness-tui` ou son alias court `ndh-tui` pour l’ouvrir.

**Installation de la version bureau.** Téléchargez les paquets de la version bureau depuis [GitHub Releases](https://github.com/NeverSight/NeverD/releases). À partir de la version nightly `v3389.0.1-nightly.20270101`, macOS propose deux paquets pour la version bureau :

- **Signé et notarié (recommandé) :** `neverd-<version>-macos-arm64.pkg` est signé avec Developer ID et notarié par Apple. Installez-le directement, sans avertissement de Gatekeeper et sans étape `xattr`. Il n’inclut pas la volumineuse base de données de signatures. Lors de la première application des signatures, l’atelier de bureau propose de télécharger cette base depuis GitHub dans `~/Library/Application Support/NeverD/signature` ; une connexion à Internet est nécessaire. Si `NEVERD_SIGNATURE_DIR` désigne un répertoire contenant une base de données de signatures existante, NeverD peut également la lire à cet emplacement.
- **Non signé :** `neverd-<version>-macos-arm64.tar.xz` n’est pas signé, mais inclut la base de données de signatures et fonctionne donc hors ligne. Avant le premier lancement, exécutez `xattr -dr com.apple.quarantine <path>`.

Sous Linux et Windows, les paquets complets de la version bureau incluent toujours la base de données de signatures.

**Installation sous Windows.** Choisissez `<arch>` = `x64` ou `arm64` selon votre ordinateur. Les deux paquets de la version bureau incluent la base de données de signatures.

- **Programme d’installation (recommandé) :** Exécutez `neverd-<version>-windows-<arch>-setup.exe`. Par défaut, il demande les droits d’administrateur et installe NeverD pour tous les utilisateurs dans `%ProgramFiles%\NeverD`. Vous pouvez aussi l’installer uniquement pour l’utilisateur actuel dans `%LOCALAPPDATA%\Programs\NeverD`. Il crée des raccourcis dans le menu Démarrer pour NeverD et NeverD Harness et, par défaut, des raccourcis sur le bureau ainsi qu’une entrée PATH pour les outils en ligne de commande. L’outil de mise à jour intégré utilise le nouveau paquet d’installation pour mettre à niveau automatiquement la version installée. Vous pouvez aussi exécuter le nouveau programme d’installation manuellement pour effectuer une mise à niveau sur place. Pour désinstaller, utilisez Paramètres Windows → Applications ; les données utilisateur dans AppData sont conservées.
- **ZIP portable :** Extrayez l’intégralité de `neverd-<version>-windows-<arch>.zip` dans un dossier vide et exécutez `bin\neverd-gui.exe` ou `bin\neverd-harness-gui.exe`. Le ZIP ne crée pas de raccourcis.
- **CLI avec PowerShell :** Installez uniquement les outils en ligne de commande autonomes, y compris l’espace de travail du terminal, avec `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`.

Les paquets Windows ne sont actuellement pas signés. Lors du premier lancement d’un programme d’installation téléchargé depuis un navigateur, Windows SmartScreen peut afficher un avertissement concernant un éditeur inconnu. Sélectionnez une seule fois **Informations complémentaires → Exécuter quand même**. Les applications installées n’affichent plus cet avertissement. L’installation de la CLI avec la commande PowerShell ne déclenche pas SmartScreen.

**Mobile (CLI expérimentale) :** `neverd mobile` récupère Java depuis les APK, DEX et smali [Android](android.md), et le C natif ainsi que les sources Objective-C/Swift prises en charge depuis les IPA, `.app` et Mach-O [iOS](ios.md). Les rapports JSON décrivent résultats et couverture. Commencez par la [vue d’ensemble mobile](mobile.md), puis consultez les commandes et limites des guides de plateforme.

Les guides anglais se trouvent directement dans `docs/`. Les traductions sont regroupées dans `ar/`, `de/`, `es/`, `fr/`, `it/`, `ja/`, `ko/`, `ru/`, `zh-CN/` et `zh-TW/`. Chaque répertoire contient l’index `README.md`, la présentation `project.md`, les guides thématiques, `CONTRIBUTING.md`, `ATTRIBUTION.md` et `roadmap.md`. Les images partagées restent dans `assets/`.

| Document | Description |
|----------|-------------|
| [README (français)](project.md) | Aperçu, démarrage rapide, compilation, SDK, CLI |
| [Contribution](CONTRIBUTING.md) | Environnement, profils de compilation, workflow, style et exigences de PR |
| [Architecture](architecture.md) | Parcours IR, frontières, lifting strict, profondeur de support et points de modification |
| [Détails d’architecture](architecture-details.md) | Contrats d’instructions, de formats et de backends derrière le guide d’architecture |
| [Principes d’implémentation](../development-principles.md) | Validation, propriété des erreurs et défenses spéculatives pour l’implémentation et la revue |
| [Référence des instructions](../instruction-reference.md) | Explications locales, sans modèle, des instructions machine dans les 11 langues d’interface |
| [Référence IR](../ir-reference.md) | Explications locales, sans modèle, des opérations LowIR et MedIR |
| [Arguments entiers larges sans prototype C](../neverd-highc-unprototyped-arguments.md) | Conserver le porteur entier complet lorsque HighC retombe sur un appel sans prototype |
| [Continuations terminales communes](../neverd-highir-common-terminal-continuations.md) | Partager des continuations terminales HighIR équivalentes après un préfixe facultatif |
| [Bases d’adresse gardées](../neverd-highir-guarded-address-bases.md) | Nommer une base d’adresse décodée lorsqu’une garde la compare déjà à zéro |
| [Cibles d’appel indirect partagées](../neverd-highir-shared-indirect-call-targets.md) | Conserver une cible d’appel indirect calculée encore utilisée par des gardes ou des arguments |
| [Égalité XOR littérale](../neverd-mba-literal-xor-equality.md) | Inverser un XOR littéral dans une égalité de largeur fixe, y compris avec des opérandes aplatis |
| [Consommateurs de drapeaux observés](../neverd-mba-observed-flag-consumers.md) | Projeter une seule fenêtre de drapeaux observée dans le simplificateur MBA partagé |
| [Sorties structurées dans HighC et LLVMC](../neverd-structured-exception-exits.md) | Lire les gardes, boucles et sorties de portée d’exception dans le C structuré |
| [Contrats sémantiques x87](../x87-semantics.md) | Reconnaissance des instructions, représentation, comportement numérique, requêtes de capacité et limites actuelles |
| [Inventaire des capacités x87](../x87-capabilities.md) | Inventaire généré des parcours x87 implémentés, de la précision numérique et de l’état architectural |
| [Inspecteur d’objets](object-inspector.md) | Champs sur disque, plages physiques et copies vérifiées dans la CLI, l’atelier et le SDK |
| [Comparaison de binaires](../binary-diff.md) | Comparaison structurelle des fonctions, blocs et instructions natives, et rapports enregistrés |
| [Graphes de comparaison de versions](../binary-diff-lineage.md) | Combiner des rapports `.nddiff` enregistrés en un graphe de versions sans les binaires d’origine |
| [Corpus de fonctions hors ligne](../function-corpus.md) | Paires de fonctions ELF à entrée connue, vues SDK en lecture seule et contrôles d’exécution indépendants |
| [Correctifs de source et objets natifs](source-patching.md) | Compilateurs, objets natifs, liaisons, exceptions, transactions et profils vérifiés |
| [Contrats des correctifs de source](../source-patching-details.md) | Historique du compilateur, des liaisons et de la validation derrière le guide des correctifs de source |
| [Analyse de sécurité des modèles hors ligne](model-scan.md) | GGUF, fragments Safetensors, gabarits associés, structure ONNX et modèles de référence locaux |
| [Analyse Web hors ligne](web-analysis.md) | Inspection C++ des artefacts, sources, liaisons et cartes, politique des métadonnées, SDK et validation actuelle |
| [Réécritures primitives JavaScript](web-source-rewrite-profile.md) | Passes explicites, contrôles de substitution locale, inverse exacte et export local lié à un justificatif |
| [Profil Bun autonome](web-bun-profile.md) | Extraction délimitée ELF, Mach-O monoarchitecture et PE pour x64/ARM64, plages originales et provenance des fixtures figées |
| [Profil d’extraction ASAR](web-asar-profile.md) | Association des captures internes et externes, états d’intégrité, consommateurs des membres et dépendance Unicode native |
| [Profil de preuves Electron](web-electron-profile.md) | Chemins d’entrée capturés, périmètre des manifestes et sources, preuves de fenêtres et ponts, canaux IPC candidats |
| [Profil source HTML](web-html-profile.md) | Inventaire C++ borné des scripts, références locales capturées et ancres des sources intégrées originales |
| [Analyse MIPS](mips.md) | Profils ELF MIPS32/64, delay slots, ABI entier, validation et exemple de firmware TP-Link |
| [RISC-V et PowerPC](riscv-powerpc.md) | Profils ELF, EFI et modules RISC-V et PowerPC, validation et limites actuelles |
| [SPARC](../sparc.md) | Sous-ensemble entier ELF SPARC32 et SPARC64, delay slots et fenêtres de registres |
| [Xtensa](../xtensa.md) | Images ELF Xtensa et applications ESP, fenêtres de registres, pools de littéraux et limites actuelles |
| [AVR](../avr.md) | Exécutables ELF AVR 8 bits, paires de registres, cadres de pile et mémoire programme |
| [Cartouches Game Boy Advance](../game-boy-advance.md) | Reconnaissance de cartouche linéaire et de multiboot explicite, E/S de cartouche qui gardent dynamiques les lectures GPIO, entrée ARM/Thumb, inspection d’en-tête et identifiants de bibliothèque de sauvegarde |
| [Motorola 68000](architecture-details.md#motorola-68000) | Lifting entier expérimental et sortie C pour des objets ELF 68000 gros-boutistes, des exécutables statiques et des cartouches Mega Drive linéaires. Les images plates permettent aussi de choisir explicitement 68010 ou 68020 |
| [Cell SPU](architecture-details.md#cell-spu) | Prise en charge expérimentale d’images ELF32 gros-boutistes statiques en stockage local. La sortie C couvre les opérations entières et à virgule flottante. L’accès au périphérique exige des aides externes |
| [Modules NE 16 bits](../ne.md) | Listings NE segmentés, sortie C des routines et limites actuelles |
| [Tests](testing.md) | Suites, fixtures générées, allers-retours Unicorn et commandes incrémentales |
| [Détails des tests](testing-details.md) | Couverture des suites, fixtures et preuves de validation derrière le guide des tests |
| [Atelier de bureau](gui.md) | Disposition de désassembleur classique, worker séparé, bases de projet, localisation et connexions MCP |
| [Corrections de cadre de pile](../gui-stack-frame.md) | Disposition compacte et complète de la pile, locaux pointeurs, alignement et corrections de cadre du projet |
| [Tableaux, alignement et opérandes d’énumération](../gui-data-presentation.md) | Éditions « créer un tableau », « créer un alignement » et opérande d’énumération dans l’atelier |
| [Navigation par instruction](../gui-instruction-navigation.md) | Recherche d’immédiats et de séquences d’instructions, inspection d’une instruction et navigation des registres physiques |
| [NeverD Harness](../../tools/neverd-harness/README.md) | Conversations par projet, protocoles de modèles, analyse déléguée, mémoire portable et plugin de discussion graphique |
| [Centre d’outils et passerelle MCP de Harness](harness-tools.md) | Catalogue commun des serveurs MCP locaux et des plugins de processus, avec des autorisations distinctes pour Harness et les clients externes |
| [Architecture de Harness et de l’atelier](harness-architecture.md) | Investigation sur plusieurs objets, vérification des preuves et examen des modifications du projet actif |
| [Sections de l’image d’analyse](analysis-sections.md) | Ajout de code et de données matérialisés via l’ABI C, le worker, la CLI et l’atelier ; vues natives et persistance du projet |
| [Reconnaissance des bibliothèques](library-recognition.md) | Identités STL, ATL/MFC, COM et libc étayées, profils et repliage réversible du code C |
| [Sélection automatique des signatures](signature-selection.md) | Choix des paquets FLIRT fournis pour `sigs --auto`, le SDK et l’atelier |
| [Bibliothèques de types Microsoft Windows](../microsoft-windows-types.md) | Générer les bibliothèques de types utilisateur et noyau Windows depuis le SDK/WDK en conservant la priorité des déclarations |
| [Dates reproductibles des bibliothèques de types](../type-generation-reproducibility.md) | `SOURCE_DATE_EPOCH` pour les dates d’avis des bibliothèques de types générées |
| [Validation du bureau](gui-qualification.md) | Mesures GUI, limites du packaging et validations de plateforme restantes |
| [Récupération de sources à partir d’un interpréteur](interpreter-recovery.md) | Spécialisation expérimentale `--devirtualize`, contrôles CLI, contrat d’exécution, preuves et limites; propositions de preuve pour boucles imbriquées; budgets de découverte explicites et API C versionnée; API de preuve exacte du natif vers LLVM |
| [Reconstruction des exceptions Windows](windows-exception-reconstruction.md) | Matrice de support SEH/C++, contrat IR, règles de patch natif et validation PE |
| [Exécution CPU et environnements invités](emulation.md) | Choix du moteur, environnements invités, validation native et limites actuelles |
| [Exécution CPU](cpu-execution.md) | Configuration, capacités, disponibilité des backends et résultats typés |
| [Débogage distant](../remote-debugging.md) | Piloter un programme sous un stub distant GDB tel que gdbserver, lldb-server ou QEMU |
| [Inspection hors ligne des sauvegardes QEMU](../qemu-save-snapshot.md) | Lire une sauvegarde libvirt terminée pour les champs CPU/APIC capturés, l’état de périphérique sélectionné et des lectures RAM bornées |
| [Preuves bitvector](solver.md) | Preuves Z3 facultatives, synthèse vérifiée, tests indépendants et export |
| [Images et modules du noyau Linux et Android](../linux-kernel.md) | Formats de démarrage, récupération des symboles, exports du noyau, édition de liens des modules, appels scalaires bornés sur i386 et appels bornés sur x86-64 et arm64 |
| [Noyaux Android GKI publiés](android-gki-kernels.md) | Contrats de processus, d’E/S et de modules des GKI Android 5.10–6.18 publiés |
| [Émulation de processus invités](process-emulation.md) | Profil Linux ELF, démarrage, services, limites et tests |
| [Contrats réseau Linux hors ligne](../linux-network-contracts.md) | Entrées explicites de résolveur, TCP/UDP, poll et epoll pour les charges de processus invités |
| [Observations de processus Linux en direct](../linux-live-proc.md) | Vues proc bornées du processus modélisé, y compris cartes, tâches et liens de descripteurs en direct |
| [Transactions de périphériques Linux explicites](../linux-device-contracts.md) | Transactions ioctl possédées par un descripteur et instantanés de cartographie en lecture seule fournis comme entrées d’analyse |
| [Émulation native Android](../android-native-emulation.md) | Profils bornés de bibliothèques natives API 28, entrées explicites et échecs observables |
| [Instantanés d’application Android](../android-application-runtime.md) | Entrées d’application, de chargeur de classes et d’exécution JNI pour les charges natives Android bornées |
| [Lecteurs de journaux Android](../android-log-reader.md) | Instantanés liblog explicites, écritures de texte et d’événements, et transcriptions d’abandon |
| [Création de répertoires Android](../android-directory-creation.md) | Fournisseur de répertoires tmpfs noatime borné pour des instantanés de parents explicites |
| [Environnements de processus macOS/iOS](darwin-emulation.md) | Démarrage Mach-O, plateformes appareil et simulateur, services Darwin et règles de pages |
| [macOS HVF](macos-hvf.md) | Exécution matérielle avec l’ISA de l’hôte, droits de signature, packaging et validation |
| [Émulation des pilotes Windows](driver-emulation.md) | Cycle WDM/KMDF x64 borné, requêtes, scénarios matériels, SEH, sous-ensembles PnP, choix du moteur et limites |
| [Ordonnancement préemptif des pilotes](driver-scheduling.md) | Préemption déterministe et temps virtuel optionnels pour les pilotes Windows x64 |
| [Analyse de sûreté mémoire](memory-safety.md) | Analyse de durée de vie du tas et de débordement de copie : contrat d’identité par format, catalogue puits/sources, verdicts, budgets et schéma JSON |
| [Analyse de sûreté mémoire native](memory-safety-scan.md) | Commandes CLI et atelier pour la durée de vie, l’initialisation, les bornes et les chaînes de format |
| [SDK de plugins de processus](process-plugin-sdk.md) | Assistant Python autonome, protocole et exemples indépendants |
| [Couche Tools](tools-layer.md) | Appels exacts, étapes figées des consommateurs et registres des opérations |
| [Plugins de processus GUI](gui-plugins.md) | Gestionnaire, menus, résultats et protocole des fournisseurs |
| [Hôte NPH de plugins de processus](plugin-host.md) | Propriétaires partagés, admission des tâches, protocole et durée de vie des processus |
| [Plugins natifs](plugins.md) | ABI de descripteur en C pur, callbacks et événements, procédure de compilation/liaison, découverte et règles de compatibilité |
| [Récupération des artefacts Java](jvm-recovery.md) | Versions des fichiers de classe, sélection dans les JAR, IR typée et reconstruction des méthodes Java |
| [Récupération des artefacts Python](python-recovery.md) | Versions de CPython, composants PyInstaller, analyse native et validation du code source |
| [Récupération des sources Lua](lua-recovery.md) | Reconstruction des sources Lua, LuaJIT et Luau, et limites actuelles |
| [WebAssembly](../wasm.md) | Décompiler les modules binaires WebAssembly vers C, avec les limites actuelles |
| [Assemblies .NET](../cil.md) | Décompiler les méthodes d’assembly CLI vers C, avec les limites actuelles |
| [Profils de bytecode externes](../bytecode-profiles.md) | Langages d’instructions fournis par l’appelant, profils d’encodage et observations bornées |
| [Plugins Python](python-plugins.md) | Création, API de session et d’événements, isolation, tests et publication |
| [Plugins d’architecture](architecture-plugins.md) | Ouvrir un fichier avec Zenella fourni ou enregistrer Tiny8 : désassemblage, graphe de contrôle et pseudo-code avec F5 |
| [Vue d’ensemble mobile](mobile.md) | CLI expérimentale Android/iOS, entrées, sorties, rapports et limites |
| [Reconstruction Java pour Android](android.md) | APK (y compris multidex), DEX, fichiers/répertoires smali → Java ; CLI, rapport JSON, dépannage, limites et vérification |
| [Récupération des sources iOS](ios.md) | IPA/.app/Mach-O (arm64/x86_64) → C natif et sources Objective-C/Swift prises en charge ; dispositions, CLI/export, couverture JSON, limites et tests exécutés |
| [Décompilation EVM](evm.md) | Entrées, hardforks, IR par étapes, ABI host C/LLVM, reconstruction Solidity et limites |
| [Décompilation Solana SBF](sbf.md) | SBF v0-v4, LLVM IR, sorties C/Rust, vérification et limites connues |
| [Qualification du corpus Solana SBF épinglé](../sbf-corpus.md) | Inventaire authentifié des programmes, registre de preuves CALLX et commandes de qualification |
| [Feuille de route](roadmap.md) | État : formats natifs, EVM et Solana SBF implémentés |
| Documentation traduite | Les liens de langue ci-dessus ouvrent l’index et la présentation de chaque langue |
| [Dépaquetage des exécutables compressés](unpack.md) | Récupération d'images PE32+ compressées par observation d'un processus invité borné : règles d'entrée, image reconstruite, identification et limites |
| [Modules explicites et exécution persistante](runtime-modules.md) | Fichiers binaires et de débogage fournis par l’appelant, cartographies invitées transactionnelles et exécution en lignes JSON |
