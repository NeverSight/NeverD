**Langues**: [English](../README.md) | [简体中文](../zh-CN/README.md) | [繁體中文](../zh-TW/README.md) | [日本語](../ja/README.md) | [한국어](../ko/README.md) | [Français](README.md) | [Deutsch](../de/README.md) | [Español](../es/README.md) | [Italiano](../it/README.md) | [Русский](../ru/README.md) | [العربية](../ar/README.md)

<!-- i18n-source: c0788a2ab798f04f35b63c42d39ab22e4bea54ed4c559e3e02df28c57c8ee8b7 -->

[← Projet NeverD](project.md)

# Documentation NeverD

L’aperçu du projet, la compilation et le CLI se trouvent dans le README du dépôt. Les références de conception et de test destinées aux contributeurs sont regroupées ici.

Installez ou mettez à jour la CLI autonome sous Linux ou macOS avec `curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh`. Sous Windows PowerShell, utilisez `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`. Fixez `NEVERD_CHANNEL=stable` ou `NEVERD_VERSION=v3389.0.1`, puis lancez `neverd update`. À partir de la version nightly `v3389.0.1-nightly.20270101`, la CLI autonome pour macOS est signée avec Developer ID et notariée par Apple. L’installateur `curl ... | sh` utilise `neverd-<version>-cli-macos-arm64.tar.xz`, et `neverd-<version>-cli-macos-arm64.zip` peut être téléchargé manuellement. Les installations avec `curl ... | sh` fonctionnent directement, et un ZIP téléchargé manuellement avec un navigateur ne nécessite plus `xattr`, car macOS vérifie la notarisation en ligne lors du premier lancement. Les paquets CLI n’incluent pas la base de données de signatures, quelle que soit la plateforme ; elle est téléchargée à la demande.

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
| [Inspecteur d’objets](object-inspector.md) | Champs sur disque, plages physiques et copies vérifiées dans la CLI, l’atelier et le SDK |
| [Correctifs de source et objets natifs](source-patching.md) | Compilateurs, objets natifs, liaisons, exceptions, transactions et profils vérifiés |
| [Analyse de sécurité des modèles hors ligne](model-scan.md) | GGUF, fragments Safetensors, gabarits associés, structure ONNX et modèles de référence locaux |
| [Analyse Web hors ligne](web-analysis.md) | Inspection C++ des artefacts, sources, liaisons et cartes, politique des métadonnées, SDK et validation actuelle |
| [Réécritures primitives JavaScript](web-source-rewrite-profile.md) | Passes explicites, contrôles de substitution locale, inverse exacte et export local lié à un justificatif |
| [Profil Bun autonome](web-bun-profile.md) | Extraction délimitée ELF, Mach-O monoarchitecture et PE pour x64/ARM64, plages originales et provenance des fixtures figées |
| [Profil d’extraction ASAR](web-asar-profile.md) | Association des captures internes et externes, états d’intégrité, consommateurs des membres et dépendance Unicode native |
| [Profil de preuves Electron](web-electron-profile.md) | Chemins d’entrée capturés, périmètre des manifestes et sources, preuves de fenêtres et ponts, canaux IPC candidats |
| [Profil source HTML](web-html-profile.md) | Inventaire C++ borné des scripts, références locales capturées et ancres des sources intégrées originales |
| [Analyse MIPS](mips.md) | Profils ELF MIPS32/64, delay slots, ABI entier, validation et exemple de firmware TP-Link |
| [Tests](testing.md) | Suites, fixtures générées, allers-retours Unicorn et commandes incrémentales |
| [Atelier de bureau](gui.md) | Disposition de désassembleur classique, worker séparé, bases de projet, localisation et connexions MCP |
| [NeverD Harness](../../tools/neverd-harness/README.md) | Conversations par projet, protocoles de modèles, analyse déléguée, mémoire portable et plugin de discussion graphique |
| [Centre d’outils et passerelle MCP de Harness](harness-tools.md) | Catalogue commun des serveurs MCP locaux et des plugins de processus, avec des autorisations distinctes pour Harness et les clients externes |
| [Architecture de Harness et de l’atelier](harness-architecture.md) | Investigation sur plusieurs objets, vérification des preuves et examen des modifications du projet actif |
| [Sections de l’image d’analyse](analysis-sections.md) | Ajout de code et de données matérialisés via l’ABI C, le worker, la CLI et l’atelier ; vues natives et persistance du projet |
| [Reconnaissance des bibliothèques](library-recognition.md) | Identités STL, ATL/MFC, COM et libc étayées, profils et repliage réversible du code C |
| [Validation du bureau](gui-qualification.md) | Mesures GUI, limites du packaging et validations de plateforme restantes |
| [Récupération de sources à partir d’un interpréteur](interpreter-recovery.md) | Spécialisation expérimentale `--devirtualize`, contrôles CLI, contrat d’exécution, preuves et limites; propositions de preuve pour boucles imbriquées; budgets de découverte explicites et API C versionnée; API de preuve exacte du natif vers LLVM |
| [Reconstruction des exceptions Windows](windows-exception-reconstruction.md) | Matrice de support SEH/C++, contrat IR, règles de patch natif et validation PE |
| [Exécution CPU et environnements invités](emulation.md) | Choix du moteur, environnements invités, validation native et limites actuelles |
| [Exécution CPU](cpu-execution.md) | Configuration, capacités, disponibilité des backends et résultats typés |
| [Preuves bitvector](solver.md) | Preuves Z3 facultatives, synthèse vérifiée, tests indépendants et export |
| [Images et modules du noyau Linux et Android](../linux-kernel.md) | Formats de démarrage, récupération des symboles, exports du noyau, édition de liens des modules et appels bornés sur x86-64 et arm64 |
| [Émulation de processus invités](process-emulation.md) | Profil Linux ELF, démarrage, services, limites et tests |
| [Environnements de processus macOS/iOS](darwin-emulation.md) | Démarrage Mach-O, plateformes appareil et simulateur, services Darwin et règles de pages |
| [macOS HVF](macos-hvf.md) | Exécution matérielle avec l’ISA de l’hôte, droits de signature, packaging et validation |
| [Émulation des pilotes Windows](driver-emulation.md) | Cycle WDM/KMDF x64 borné, requêtes, scénarios matériels, SEH, sous-ensembles PnP, choix du moteur et limites |
| [Analyse de sûreté mémoire](memory-safety.md) | Analyse de durée de vie du tas et de débordement de copie : contrat d’identité par format, catalogue puits/sources, verdicts, budgets et schéma JSON |
| [SDK de plugins de processus](process-plugin-sdk.md) | Assistant Python autonome, protocole et exemples indépendants |
| [Couche Tools](tools-layer.md) | Appels exacts, étapes figées des consommateurs et registres des opérations |
| [Plugins de processus GUI](gui-plugins.md) | Gestionnaire, menus, résultats et protocole des fournisseurs |
| [Hôte NPH de plugins de processus](plugin-host.md) | Propriétaires partagés, admission des tâches, protocole et durée de vie des processus |
| [Plugins natifs](plugins.md) | ABI de descripteur en C pur, callbacks et événements, procédure de compilation/liaison, découverte et règles de compatibilité |
| [Récupération des artefacts Java](jvm-recovery.md) | Versions des fichiers de classe, sélection dans les JAR, IR typée et reconstruction des méthodes Java |
| [Récupération des artefacts Python](python-recovery.md) | Versions de CPython, composants PyInstaller, analyse native et validation du code source |
| [Plugins Python](python-plugins.md) | Création, API de session et d’événements, isolation, tests et publication |
| [Plugins d’architecture](architecture-plugins.md) | Ouvrir un fichier avec Zenella fourni ou enregistrer Tiny8 : désassemblage, graphe de contrôle et pseudo-code avec F5 |
| [Vue d’ensemble mobile](mobile.md) | CLI expérimentale Android/iOS, entrées, sorties, rapports et limites |
| [Reconstruction Java pour Android](android.md) | APK (y compris multidex), DEX, fichiers/répertoires smali → Java ; CLI, rapport JSON, dépannage, limites et vérification |
| [Récupération des sources iOS](ios.md) | IPA/.app/Mach-O (arm64/x86_64) → C natif et sources Objective-C/Swift prises en charge ; dispositions, CLI/export, couverture JSON, limites et tests exécutés |
| [Décompilation EVM](evm.md) | Entrées, hardforks, IR par étapes, ABI host C/LLVM, reconstruction Solidity et limites |
| [Décompilation Solana SBF](sbf.md) | SBF v0-v4, LLVM IR, sorties C/Rust, vérification et limites connues |
| [Feuille de route](roadmap.md) | État : formats natifs, EVM et Solana SBF implémentés |
| Documentation traduite | Les liens de langue ci-dessus ouvrent l’index et la présentation de chaque langue |
| [Dépaquetage des exécutables compressés](unpack.md) | Récupération d'images PE32+ compressées par observation d'un processus invité borné : règles d'entrée, image reconstruite, identification et limites |

- [Modules explicites et exécution persistante](runtime-modules.md)
