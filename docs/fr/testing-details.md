**Langues**: [English](../testing-details.md) | [简体中文](../zh-CN/testing-details.md) | [繁體中文](../zh-TW/testing-details.md) | [日本語](../ja/testing-details.md) | [한국어](../ko/testing-details.md) | [Français](testing-details.md) | [Deutsch](../de/testing-details.md) | [Español](../es/testing-details.md) | [Italiano](../it/testing-details.md) | [Русский](../ru/testing-details.md) | [العربية](../ar/testing-details.md)

# Détails des tests

Cette référence conserve la couverture détaillée des suites, les fixtures et les relevés de validation derrière le [guide de test](testing.md). Cherchez un test, une cible ou une option. La version anglaise complète est dans la [référence anglaise](../testing-details.md).

**Sommaire**

- [Notes complémentaires](#notes-complémentaires)
- [Cell SPU](#cell-spu)
- [Motorola 68000](#motorola-68000)
- [Récupération des valeurs de pile à l’entrée](#récupération-des-valeurs-de-pile-à-lentrée)
- [Tests de récupération de GS legacy](#tests-de-récupération-de-gs-legacy)
- [Tests de récupération MXCSR](#tests-de-récupération-mxcsr)
- [Tests de restauration des écritures segmentées](#tests-de-restauration-des-écritures-segmentées)
- [Graines concrètes de mémoire initiale](#graines-concrètes-de-mémoire-initiale)
- [Configurer une compilation de test](#configurer-une-compilation-de-test)
- [Vérifications de la récupération d’interpréteur](#vérifications-de-la-récupération-dinterpréteur)
- [Contexte x87 détenu par les fonctions x64](#contexte-x87-détenu-par-les-fonctions-x64)
- [Vérification du contrôle et des appels en C structuré](#vérification-du-contrôle-et-des-appels-en-c-structuré)
- [Stockage des objets en LLVM C](#stockage-des-objets-en-llvm-c)
- [Tests d’exécution CPU](#tests-dexécution-cpu)
- [Tests du profil de processus Linux](#tests-du-profil-de-processus-linux)
- [Vérifications de l’émulation des pilotes](#vérifications-de-lémulation-des-pilotes)
- [Organisation des tests](#organisation-des-tests)
- [Production des fixtures](#production-des-fixtures)
- [Cibles en une commande](#cibles-en-une-commande)
- [Flux CTest incrémental](#flux-ctest-incrémental)
- [Quels tests changent avec le code ?](#quels-tests-changent-avec-le-code-)
- [Relation avec la CI](#relation-avec-la-ci)
- [Profil actuel de conformité et de sanitizers Solana SBF](#profil-actuel-de-conformité-et-de-sanitizers-solana-sbf)
- [Performances de l’inventaire des classes Android](#performances-de-linventaire-des-classes-android)
- [Performances des références de code Android](#performances-des-références-de-code-android)
- [Preuves des exports des SDK mobiles](#preuves-des-exports-des-sdk-mobiles)
- [Preuves d’ABI des chaînes Swift mobiles](#preuves-dabi-des-chaînes-swift-mobiles)
- [Simplification MBA modulaire](#simplification-mba-modulaire)
- [Matrice de tests ARM32 et propagation de pile](#matrice-de-tests-arm32-et-propagation-de-pile)
- [Exceptions synchrones natives x64](#exceptions-synchrones-natives-x64)
- [Effets RAM préparés](#effets-ram-préparés)
- [État x87 complet](#état-x87-complet)
- [Mesures CPU ARM64](#mesures-cpu-arm64)
- [Contrats des noyaux Android GKI publiés](#contrats-des-noyaux-android-gki-publiés)
- [Attributs de répertoire groupés bornés](#attributs-de-répertoire-groupés-bornés)
- [Liens physiques Darwin bornés](#liens-physiques-darwin-bornés)
- [Tests de l’état opaque](#tests-de-létat-opaque)
- [Correctifs de source et objets natifs](#correctifs-de-source-et-objets-natifs)
- [Qualification native de Lift](#qualification-native-de-lift)
- [Décalages des imports dylib Darwin](#décalages-des-imports-dylib-darwin)
- [Couverture des verrous de fichier entier Darwin ordinaires](#couverture-des-verrous-de-fichier-entier-darwin-ordinaires)
- [Couverture de la synchronisation des fichiers Darwin ordinaires](#couverture-de-la-synchronisation-des-fichiers-darwin-ordinaires)
- [Couverture de la synchronisation des données Darwin ordinaires](#couverture-de-la-synchronisation-des-données-darwin-ordinaires)
- [Couverture de l’achèvement des fichiers Darwin ordinaires créés](#couverture-de-lachèvement-des-fichiers-darwin-ordinaires-créés)
- [Couverture des verrous consultatifs des fichiers Darwin ordinaires créés](#couverture-des-verrous-consultatifs-des-fichiers-darwin-ordinaires-créés)
- [Couverture des attributs des fichiers Darwin ordinaires créés](#couverture-des-attributs-des-fichiers-darwin-ordinaires-créés)
- [Couverture de l’achèvement complet et de barrière Darwin ordinaire](#couverture-de-lachèvement-complet-et-de-barrière-darwin-ordinaire)
- [Modifications explicites des dates des fichiers ordinaires](#modifications-explicites-des-dates-des-fichiers-ordinaires)
- [Observations explicites du système de fichiers](#observations-explicites-du-système-de-fichiers)
- [Énumération déclarée des montages](#énumération-déclarée-des-montages)
- [Complétion des instructions scalaires Swift](#complétion-des-instructions-scalaires-swift)
- [Modes explicites des répertoires ordinaires](#modes-explicites-des-répertoires-ordinaires)
- [Dates explicites des répertoires ordinaires](#dates-explicites-des-répertoires-ordinaires)
- [Propriété explicite des répertoires ordinaires](#propriété-explicite-des-répertoires-ordinaires)
- [Régression de la propriété symbolique](#régression-de-la-propriété-symbolique)
- [Instantanés du système de fichiers pour les répertoires créés](#instantanés-du-système-de-fichiers-pour-les-répertoires-créés)
- [Instantanés du système de fichiers pour les vnodes symboliques](#instantanés-du-système-de-fichiers-pour-les-vnodes-symboliques)
- [Qualification des correctifs source après intégration](#qualification-des-correctifs-source-après-intégration)
- [Transferts vectoriels alignés classiques](#transferts-vectoriels-alignés-classiques)
- [Régressions des lectures finies en RAM ordinaire](#régressions-des-lectures-finies-en-ram-ordinaire)
- [Régressions des requêtes scalaires natives](#régressions-des-requêtes-scalaires-natives)
- [Vérification du bureau sous Windows, Linux et macOS](#vérification-du-bureau-sous-windows-linux-et-macos)
- [Responsabilité des correctifs interactifs](#responsabilité-des-correctifs-interactifs)
- [Vérification des déclarations sélectionnées](#vérification-des-déclarations-sélectionnées)
- [Validation des branches scalaires](#validation-des-branches-scalaires)
- [Transactions neutres dans le slot de retour](#transactions-neutres-dans-le-slot-de-retour)
- [Audits des lectures superviseur canoniques](#audits-des-lectures-superviseur-canoniques)
- [Couverture constante des expressions OR/XOR](#couverture-constante-des-expressions-orxor)
- [Stockage image parcouru par un curseur](#stockage-image-parcouru-par-un-curseur)

## Notes complémentaires

`PEFixedImageTest.MachineExitDiscoversBoundedCopyDestination` vérifie le raffinement automatique des pointeurs et compteurs lors d’appels internes et de copies bornées. Les oracles indépendants couvrent comptes nuls, terminaisons anticipées, chevauchements et cadres élevés. La corruption totale ou partielle du retour reste refusée ; les budgets exacts et inférieurs d’une unité vérifient opérations et requêtes.
`InterpreterMachineRegionSourceTest.BoundedCopyDiscoversPointerAndCountContexts` exécute les deux sorties C à O0/O2 avec ASan/UBSan et vérifie tout l’état et la mémoire. Ces tests ne certifient pas la récupération d’une ABI ordinaire.

Les tests de source à état machine pour `REP MOVS/STOS` borné couvrent les profils utilisateur et noyau, quatre largeurs, les deux directions, les chevauchements et les pointeurs invalides avec un compte nul. `X86NativeStateAudit.RepTransfers*` vérifie les deux ordres de préfixes de mot, les encodages et opérandes exacts, tout l’état et chaque octet. Préfixes supplémentaires, taille d’adresse modifiée, segments, REPNE et comptes non prouvés restent refusés, sans nouvelles hypothèses de mémoire, d’absence de faute, de préservation des autres états ou d’ABI ordinaire.

`HighSwiftEmitter.StackScalarBindingsDoNotInventPhysicalStackWrites` vérifie les arguments de pile entiers, flottants et mixtes des Mach-O x64/ARM64 dans le pipeline source. `IncomingHomeSource.StackInitializationRequiresAbsenceOfAllObservers` conserve le stockage initial pour les lectures mémoire, appels, adresses de pile échappées et intrinsèques opaques ou mémoire. Les chemins de valeurs utilisent les paramètres déclarés sans inventer des écritures dans le SP physique et conservent les effets d’état flottant des registres. La matrice mobile macOS compile et exécute indépendamment le Swift reconstruit ; une émission réussie ne prouve pas son exécution.

`NeverDLLVMCValueTests` compile et exécute un appel variadique converti avec une fonction Windows x64 ABI séparée, à O0/O2 et avec les deux réglages de conservation des types. Le lecteur va_arg vérifie la valeur sur x64 natif ; les autres architectures ignorent explicitement cette exécution.

[← Index de la documentation](README.md)

## Cell SPU

Vérifier le point d’entrée à zéro, les segments mal formés, les codages réservés et l’ordre des quatre mots. Vérifier qu’une fonction appelée capable de lire la pile empêche la transmission directe de la valeur sauvegardée et que Fast signale les entrées non prises en charge.

Vérifiez que les déplacements de mémoire locale, y compris zéro, restent sur le périphérique et ne sont pas des pointeurs hôte (`SPUImage.LocalStoreOffsetsAreNotHostPointers`). Une lecture d’en-tête a besoin du déplacement de pile d’entrée (`SPUImage.HeaderReadNeedsTheEntryStackOffset`) ; Fast ne doit pas l’imprimer comme un déréférencement hôte (`FastSPU.AHeaderReadIsNotAHostDereference`). Une lecture de mémoire locale qui accompagne une sauvegarde d’entrée conserve la zone physique de sauvegarde des registres (`FastSPU.LocalStoreReadKeepsThePhysicalRegisterSaveArea`). Un opérande indisponible doit laisser le transfert refusé inchangé.

Vérifiez que les emplacements appartenant à l’appelant et les chaînes de retour conservent chaque mot (`SPUImage.CallerSlotsAndBackChainsKeepEveryWord`). Une lecture de registre d’entrée a besoin des mots connus dans l’ordre architectural (`SPUInstruction.EntryRegisterNeedsKnownWordsInArchitecturalOrder`).

La fonction appelée voit la pile ajustée et l’appelant récupère la sienne (`SPUImage.TheCalleeSeesTheAdjustedStackAndTheCallerRecoversItsOwn`). Une sauvegarde de lien transmise peut encore servir de donnée (`SPUImage.AForwardedLinkSaveCanStillBeUsedAsData`). Le contexte d’appel exige un PC de périphérique et quatre mots de pile (`SPUInstructionShape.CallContextRequiresADevicePCAndFourStackWords`). Fast ne doit pas masquer un cadre que la fonction appelée peut lire (`FastSPU.DoesNotHideAFrameThatCanBeReadByTheCallee`). Une lecture de lien est observable même sans accès mémoire (`FastSPU.ALinkReadIsObservableEvenWithoutMemoryAccesses`). Un appel gardé utilise le lien de l’instruction entière (`FastSPU.AGuardedCallUsesTheLinkOfTheWholeInstruction`). Un lien privé et une chaîne de retour ne deviennent pas des variables libres (`FastSPU.PrivateLinkAndBackChainDoNotBecomeFreeVariables`).

La vérification d’un événement conserve la cible d’appel échantillonnée (`SPUImage.TestingAnEventPreservesTheSampledCallTarget`). Un lien local utilisé comme donnée reste un déplacement de mémoire locale (`SPUImage.ALocalLinkUsedAsDataIsAnOffset`). Sauter un appel d’événement conserve le mot de résultat entrant (`SPUImage.SkippingAnEventCallKeepsTheIncomingResultWord`). Les mots entrants et préparés atteignent une fonction appelée qui lit le cadre (`SPUImage.IncomingAndPreparedWordsReachAFrameReadingCallee`). Une mise à jour valide du mode d’interruption conserve la cible d’appel échantillonnée (`SPUInstruction.InterruptModeChangeKeepsTheSampledCallTarget`).

Une sauvegarde observable d’un registre préservé est une entrée du périphérique et non un paramètre d’appel (`SPUImage.PreservedWordsAreDeviceInputsAndNotCallParameters`). Les appels indirects transmettent le PC local et les mots de registre au périphérique (`SPUImage.IndirectCallsPassLocalPCAndRegisterWordsToTheDevice`). Un front arrière de boucle n’invente pas d’argument de rappel entrant (`SPUImage.LoopBackEdgeDoesNotInventAnIncomingCallbackArgument`). Les mots de rappel exigent des emplacements d’argument et un PC local (`SPUInstructionShape.CallbackWordsRequireArgumentSlotsAndALocalPC`).

Un rappel conditionnel conserve l’argument scalaire antérieur (`SPUImage.ConditionalCallbackKeepsTheEarlierScalarArgument`). Fast prépare les mots de rappel et imprime un appel indirect local au périphérique (`FastSPU.IndirectCallbacksUseADevicePCAndPreparedArgumentWords`). Un rappel d’événement transmet l’entrée préférée inchangée (`FastSPU.EventCallbacksForwardTheUnchangedPreferredInput`). Un rappel de boucle lit son premier argument une seule fois dans le fichier d’entrée (`FastSPU.LoopCallbackReadsItsFirstArgumentFromTheEntryFileOnce`). Des rappels consécutifs ne transmettent que le retour scalaire (`FastSPU.ConsecutiveCallbacksForwardOnlyTheScalarReturn`). Une copie de rappel ne lit que les voies d’entrée observables (`FastSPU.CallbackCopyReadsOnlyObservableEntryLanes`).

Vérifiez les modes d’arrondi, les indicateurs d’exception et la largeur des boîtes aux lettres. Testez les deux chemins du branchement conditionnel. Si le lien et la cible utilisent le même registre, l’écriture du lien doit préserver la cible initiale. Vérifiez que `iret` reprend l’exécution à partir de l’état du périphérique.

```sh
cmake --build build-release --target NeverDELFIntegerTargetTests NeverDFastDecompileTests
ctest --test-dir build-release -R '^(SPUDecoder|SPUImage|SPUInstruction|SPUInstructionShape|FastSPU)\.' --output-on-failure
```

## Motorola 68000

Exécutez `NeverDELFIntegerTargetTests` et `NeverDMedStackAlignmentTests`. Si vous changez la correspondance d’une image plate, exécutez aussi `NeverDObjectInspectorTests` et `NeverDSessionCAPITests`. Lancez ensuite `FastM68K.*` dans `NeverDFastDecompileTests`. Décodez les mêmes octets avec `m68k`, `m68010` et `m68020`, puis vérifiez les vecteurs système, les champs de bits mémoire du 68020, TAS, CAS et l’arithmétique décimale compactée.

## Récupération des valeurs de pile à l’entrée

`NeverDSourceEntryBindingTests` compile et exécute la matrice x64/ARM64, PE/ELF, HighC/LLVMC : modules complets, appelants sélectionnés, transport explicite des bits flottants, réutilisation et remise à zéro du cache. Les contrôles négatifs refusent les écritures partielles, paramètres non alignés, adresses de cadre échappées et entrées indéfinies. Des définitions indépendantes des appelés vérifient les déclarations fixes. Ces exécutions sur l’hôte ne qualifient pas les pilotes Windows ARM64 natifs. La matrice couvre les cadres RBP et x29/x30 équilibrés. Elle refuse les sauvegardes écrasées, RBP modifié malgré SP restauré et l’adresse de retour utilisée comme paramètre, et distingue les registres préservés d’ELF et de Windows.

La nouvelle matrice exécute les lectures signées et non signées de 1/2/4 octets par les deux voies C à O0/O2 avec UBSan, pour la sortie complète ou le seul appelant. Les appelants écrivent uniquement les octets lus ; les lectures dépassant la largeur déclarée sont refusées.

La matrice de largeurs mixtes exécute les lectures de préfixe et de case complète à O0/O2 avec UBSan. Les contrôles du cadre natif couvrent les deux ordres et refusent les seules lectures étroites ou une lecture complète appartenant à une autre case.

Les appels par registre connus sont exécutés dans les deux sorties C pour x64/ARM64 PE/ELF, en module complet et avec appelant seul. Le LowIR original reste indirect. Les contrôles refusent les écritures partielles périmées, effets opaques, temporaires réutilisés, cellules mémoire et budgets épuisés.

`PEFunctionAddresses.*` vérifie les feuilles PE x64 sans cadre, la propriété et les limites des instructions, les préfixes et opérandes étroits refusés, les sorties, l’annulation et la parité avec 1/2/4/16 workers. Les tests de signatures couvrent les 16 conditions rel32 dans les deux sens, les entrées explicites et les contraintes de relocation source. Les tests Python préservent les alternatives et les sites conjointement nécessaires, vérifient chaque contre-exemple brut et évitent les doublons.

`DriverKernelSEH.V2*`, `COFFExceptionParser.*V2*` et `DriverSEHV2Execution.*` couvrent les tables V2 normalisées, la restauration partielle, les métadonnées mal formées et les exceptions de pilote liées à l’original. Exécuter `NeverDNativeDriverTests`, `NeverDDriverEmulationTests`, `NeverDWindowsProcessTests` et `NeverDCOFFExceptionV2Tests` ; les backends hôtes indisponibles restent des sauts explicites.

`DriverMSRExecution.*` et `DriverMSRDeclaration.*` vérifient les valeurs MSR explicites, leur séparation complète, l’état préservé, les lectures répétées, les limites exactes, les entrées absentes/invalides et l’absence de droits mémoire sur les backends disponibles. `KernelMSRRead.*` conserve les dépendances inutilisées. Exécuter les suites pilote natif, émulation du pilote et instantané noyau ; WHP/HVF indisponibles sont ignorés, sans qualification native.

Les tests de NeverD répondent à trois questions distinctes : la représentation
a-t-elle la forme attendue, un parcours complet fonctionne-t-il avec une
fixture binaire et le code généré préserve-t-il le comportement ? Choisissez la
plus petite suite qui répond à la question du changement, puis exécutez
l’agrégat plus large avant une pull request à haut risque.

`PipelineOutcome.ResolvedCalls*` vérifie les groupes de registres, l’identité call/invoke, le regroupement et la division des octets de pile, les valeurs étroites dans leurs propres emplacements, ainsi que le refus d’octets manquants. `MedCallABI.AnIndirectCallRecordsTheSlotOfEachNarrowStackValue` vérifie les décalages enregistrés. `MedCallABI.CallbackTableAddressDoesNotReplaceTheActualFirstArgument` couvre x64, ARM32 et AArch64 en ELF, PE et Mach-O. `LowInstructionBoundary.AArch64ImportedCopyNeedsExactLengthSourceOwnerAndAllPaths` couvre ces trois formats et rejette les longueurs écrasées, les plages modifiables ou débordantes, les fonctions locales homonymes, les mauvais registres source, les entrées alternatives et les images relogeables. Les tests différentiels C compilent la référence séparément à O0 et le C généré à O2, afin qu’une erreur d’optimisation d’une récurrence sur l’hôte ne corrompe pas l’oracle. Le test FMA AArch64 ne demande `-mfma` que sur les hôtes x86.

## Tests de récupération de GS legacy

`NeverDX86LegacyGSRecoveryTests` vérifie les postconditions universelles d’échange/double échange, les adresses segmentées complètes, les alias, la conservation de FS/mémoire/drapeaux, la coexistence avec MXCSR, les états et temporaires malformés, le refus atomique, les effets conservés et les budgets. `PEFixedImageTest.RawLegacyGS*` vérifie l’admission native et les attestations. Les tests d’état machine et de raffinement natif/LLVM refusent les contrats source non pris en charge, même inutilisés. `LegacyGSExecutionPolicy.RemainsUnmodeled` maintient le refus concret. Ces tests symboliques et de politique ne constituent pas une exécution native privilégiée.

## Tests de récupération MXCSR

`InterpreterSpecialization.MXCSR*` couvre l’état initial arbitraire, les valeurs mémoire exactes, les bits réservés, DAZ, les alias, les formes invalides, la projection et les limites de budget. `PEFixedImageTest.RawMXCSR*` vérifie les octets legacy/VEX et les attestations liées au masque. Les tests d’état machine et de raffinement natif/LLVM refusent toute extension implicite des interfaces, même pour une capacité inutilisée.

`InterpreterSpecialization.ProducerHintProvesFiniteFrameWordAtJoin` vérifie l’union de deux domaines entrants et la conservation d’un pointeur de cadre malgré une écriture prouvée disjointe. Les indices partiels, les limites insuffisantes et les entrées non bornées ne publient pas de graphe partiel.

## Tests de restauration des écritures segmentées

`InterpreterSpecialization.SegmentedWrite*` vérifie les résultats mémoire octet par octet indépendants, toutes les largeurs scalaires, le rebouclage des adresses, les alias de pile, les origines de pointeurs écrasées, l’invalidation entre nœuds et les budgets exacts ou insuffisants. `SegmentedWritesAndReadsShareLinearMemory` couvre les bases identiques ou distinctes. `PEFixedImageTest.RawSegmented*` vérifie les octets natifs, le refus des alias de retour et les justificatifs modifiés. Les valeurs de compatibilité existantes restent stables. Construire les tests de spécialisation, d’image PE fixe, d’état machine et de raffinement natif/LLVM ; les refus couvrent aussi une capacité d’écriture inutilisée.

## Graines concrètes de mémoire initiale

Exécuter `NeverDSymbolicTests`, `NeverDConcolicTests` et `NeverDConcolicIntegrationTests`. `LowIRConcolicMemory.*` et les tests symboliques couvrent les deux ordres d’octets, alias d’écriture, banques séparées, plages absentes/invalides, réinitialisation et graines tardives, budgets limites, époques, largeurs du modèle, rejeu et déduplication. La matrice native des formats et architectures est conservée.

## Configurer une compilation de test

Les tests sont désactivés sans `BUILD_TESTING`. Une compilation Release est le
choix normal pour la suite complète ; Debug conserve les assertions et le pas à
pas, mais n’est volontairement pas optimisé ni représentatif des benchmarks de
décodage.

```bash
cmake -S . -B build-release -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON
cmake --build build-release --parallel 4
```

L’ensemble complet de fixtures nécessite `clang` pour compiler vers plusieurs
cibles et les linkers LLVM (`ld.lld` et `lld-link`) sur le `PATH`. CMake produit
sans condition de nombreux objets relogeables et les fixtures ELF/PE liées
lorsque le linker correspondant existe. Un test ignoré parce que l’hôte ne peut
pas compiler ou lier sa fixture est une couverture non exécutée, pas une
réussite de la cible.

Consultez [CONTRIBUTING.md](CONTRIBUTING.md) pour le clone, les profils
de compilation et LLVM précompilé sur macOS.

## Vérifications de la récupération d’interpréteur

```sh
cmake --build build-release --target NeverDInterpreterSpecializationTests \
  NeverDDevirtualizationSourceTests --parallel 4
ctest --test-dir build-release -L '^NeverD(InterpreterSpecialization|DevirtualizationSource)Tests$' \
  --output-on-failure
```

```sh
cmake --build build-release --target NeverDLowIRUndefinedIndependenceTests \
  NeverDOriginalBinaryUndefinedIndependenceTests \
  NeverDX86UndefinedEffectsTests NeverDX86CarryArithmeticFlagTests \
  NeverDX86LogicIdentityTests NeverDX86NoIndexAddressTests --parallel 4
build-release/bin/NeverDLowIRUndefinedIndependenceTests
build-release/bin/NeverDOriginalBinaryUndefinedIndependenceTests \
  --gtest_filter='OriginalBinaryUndefinedIndependence.*'
build-release/bin/NeverDX86UndefinedEffectsTests
build-release/bin/NeverDX86CarryArithmeticFlagTests
build-release/bin/NeverDX86LogicIdentityTests
build-release/bin/NeverDX86NoIndexAddressTests
```

Les tests de récupération couvrent les valeurs par défaut v1/v2/v3, les budgets explicites, les structures tronquées, tous les champs reserved et les extensions futures. Les tests CLI vérifient l’épuisement et la réussite avec les deux ABI et moteurs source, rejettent les limites décimales invalides et exigent `--devirtualize`. Un budget épuisé ne doit publier ni source ni graphe résiduel partiel.

Les tests v4 figent les tailles et le remplissage des préfixes, refusent les structures tronquées et drapeaux inconnus, préservent les anciens/futurs formats et conservent les bornes dans le C sans rapport. Des exemples CLI indépendants exigent le chaînage pour les corrélations et les bornes pour une comparaison non signée de pile ; les deux backends C exécutent O0/O2 avec pièges de comportement indéfini. Désactiver la découverte doit changer un résultat qui en dépend. L’analyse vérifie zéro, valeurs extrêmes, dépassements, plages mal formées et prérequis absents. Python vérifie disposition, drapeaux, signatures et propriété des rapports d’échec.

`NeverDByteMemoryForwardingTests` couvre les dernières écritures qui se chevauchent, les deux ordres des octets, les largeurs multiples de huit jusqu’à i128, les valeurs définies, les instantanés undef/poison corrélés et les écrasements partiels. Les cas négatifs conservent les lectures face aux alias inconnus, conversions d’espace d’adressage, appels, accès ordonnés, changements de durée de vie, octets absents, offsets dynamiques ou invalides, branches et boucles. Les PHI à nombreuses entrées, budgets nuls/exacts/épuisés et refus des instantanés par défaut sont testés. Les LLVM original et réécrit sont exécutés à O0/O2 contre une référence arithmétique indépendante ; les suites MBA, LLVMC et de sources d’interpréteurs protègent la compatibilité.

Les régressions supplémentaires conservent les intrinsics de calcul sur les bits dans les deux modes mémoire et ordres des octets. Les appels ordinaires, operand bundles, contrats convergents, durées de vie, effets mémoire et traps restent des barrières. Le code original et transformé est exécuté à O0/O2 avec traps de comportement indéfini, contre un oracle indépendant vérifiant l’adresse numérique dans le résultat et chaque octet du tampon.

Les régressions de vivacité par octet couvrent lectures disjointes, écritures partiellement observées et couverture par plusieurs écritures. Les adresses gardées couvrent AND/OR/XOR, 32/64 bits, les deux ordres des octets, racines incorrectes, masques incomplets, jonctions contournant le test et toutes les limites de budget. Les oracles indépendants O0/O2 vérifient les deux branches, les seize résidus d’adresse et chaque octet du tampon.

Les régressions des relations d’adresse couvrent PHI/select entiers et pointeurs, les deux ordres des octets et largeurs de pointeur, les retours de boucle stables ou variables, undef/freeze, les cycles sans ancrage, les budgets adjacents et l’invalidation pour un seul changement d’adresse. À O0/O2, les boucles comparent chaque résultat et chaque octet du tampon à une référence indépendante par itération, avec une adresse mobile qu’il ne faut pas considérer constante.

Les tests numériques couvrent le transfert entier ou partiel depuis un écrivain, undef/poison sans nouvel instantané, les deux ordres d’octets, 32/64 bits, les offsets négatifs modulaires, les chevauchements partiels, les alias entre racines et allocas, les exceptions, les boucles, les limites de budget adjacentes et l’invalidation après seule suppression de stores. À O0/O2, original et transformation sont comparés à un oracle indépendant pour le résultat et chaque octet du tampon aliasé.

`NeverDMedMutableSourceTests` et `NeverDLLVMCValueTests` exécutent à O0/O2 des boucles indépendantes, blocs réordonnés, retours vers l’entrée, calculs de pile à l’exécution, lectures antérieures, jonctions, alias partiels, valeurs logiques et comptages de bits incluant zéro. Les cas négatifs refusent avant émission les entrées mal formées, cibles tronquées, supports ambigus et budgets épuisés. Un cas CLI dépassant la limite SSA exécute HighC et LLVMC. De grands graphes à peu de variables dépassent l’ancien plafond de blocs ; les budgets de stockage exacts et dépassés sont vérifiés séparément. Les mises à jour répétées et les chaînes d’expressions stockées entre blocs vérifient aussi la taille et l’exécution du C généré.

Des régressions supplémentaires bornent les lectures et écritures privées avant promotion LLVM et la taille du C. Elles exécutent à O0/O2 de longues chaînes arithmétiques mixtes, des blocs SSA réordonnés, des écritures mémoire qui se chevauchent et des retours zéro. Les cas clés passent aussi par le véritable pipeline d’optimisation LLVM ; la réutilisation de l’émetteur après un refus de génération est vérifiée.

Les régressions de conditions composées exécutent à O0/O2 les conjonctions et disjonctions avec égalité à une constante non nulle, comparaisons non signées, comparaisons signées dans les deux ordres, booléens élargis et toutes les combinaisons de négation. Le C doit conserver toute la table de vérité sans déréférencer un opérande absent de comparaison à zéro. Les écritures d’adresses entières couvrent les valeurs alignées et non alignées sur 32/64/128 bits. Les tableaux d’octets conservent leur alignement explicite et les accès exacts à la base et partiels, sans affectation scalaire au tableau ni alias par des types incompatibles.

`NeverDLowIRRefinementTests` couvre les graphes réellement reconstruits, les boucles finies de structures différentes et leurs cas sans itération, les producteurs dynamiques, les choix conditionnels, les vues d’entrée superposées, les copies et sauvegardes corrélées, les preuves de lecture immuable des deux côtés, les drapeaux système et la préservation du retour. Candidats erronés, écritures supplémentaires, chemins incomplets ou infinis, preuves périmées, collisions temporaires et budgets partagés épuisés doivent refuser le certificat. Les tests d’indépendance existants refusent toujours les valeurs arbitraires observables.

Les cas `CompleteModel`, `CompletedTargetFacts`, `ConditionalImplication` et `PartitionedCoverage` de `NeverDLowIRRefinementTests` utilisent des oracles exhaustifs indépendants sur de petits domaines et vérifient les entrées malformées, les caches périmés, les énumérations incomplètes et les budgets exacts/insuffisants. Les tests réels LowIR et binaires vérifient les produits conditionnels et toutes les branches terminales originales/reconstruites sous un plafond fixe de portes, en rejetant les observations finales modifiées, les domaines sans rapport et les cibles absentes. `FiniteValues` distingue l’échec d’encodage des refus liés à la recherche, au nombre de valeurs et au budget global.

Dans la même cible, `LowIRLoopRefinement.*` et `BinaryLowIRLoopRefinement.*` couvrent les compteurs arbitraires sur 64 bits, les rangs lexicographiques imbriqués, les résidus natifs réels, les préfixes d’entrée, les vues superposées et les sauvegardes corrélées. Les contrôles négatifs rejettent corps incorrects, domaines d’entrée réduits, rangs non décroissants, rebouclages non signés, écritures antérieures oubliées, coupures absentes, modèles malformés et budgets partagés épuisés. Un chemin frère fini réussi ne valide jamais une induction incomplète.

`LowIRLoopInference.*` et `BinaryLowIRLoopInference.*` utilisent des compteurs, sauvegardes sur pile, retours anticipés, appels natifs et drapeaux compactés écrits indépendamment. Ils couvrent l’élargissement arithmétique étroit et les drapeaux égaux malgré des expressions différentes. Graphes malformés, origines absentes ou falsifiées, boucles infinies ou avec rebouclage et budgets épuisés ne doivent produire aucun certificat.

Les régressions de préfixe zéro couvrent le regroupement, les largeurs inhabituelles et toutes les paires d’octets, en conservant les bits inconnus et non nuls. Des boucles de cadre indépendantes vérifient les écritures séparées de valeur basse et de zéros hauts dans les deux ordres d’octets, les erreurs de calcul et de remplissage, les budgets exacts ou insuffisants et le budget distinct de la preuve complète.

Les régressions à en-tête et retour partagés couvrent les compteurs 32 bits étendus par zéros et 64 bits complets, les rangs scalaires à pas non unitaire, les résultats erronés, les chemins sans progrès ou avec rebouclage modulaire, et les budgets exacts ou épuisés entre recherches scalaire et par tuples. `LowIRLoopInference.SharedHeaderAndLatchNeedLexicographicRanks`. Des régressions supplémentaires d’incrémentation et de remise à zéro exigent une convergence sans dérouler un bit de compteur par tour et rejettent l’absence de progrès et le rebouclage non signé. Les régressions d’ordonnancement couvrent les accumulateurs à pas non unitaire, le bruit de compteurs unitaires pouvant reboucler près d’un rang scalaire valide à pas non unitaire, et trois compteurs dont le tuple valide dépasse la fenêtre initiale. Des budgets de rang exacts et réduits d’un essai vérifient une reprise déterministe sans répétition.

`LowIRLoopPlanPairing.*`, dans la même cible, vérifie le renommage des registres, des corps arithmétiques différents, les préfixes propres à chaque côté, les prédicats conservés, les entrées mémoire partagées, les coupures imbriquées et les budgets de preuve indépendants. Relations manquantes, écritures incorrectes, temporaires mal liés, appariements incomplets et limites de métadonnées épuisées ne doivent produire aucun certificat.

`LowIRLoopAlignment.*` vérifie des boucles à compteur en frame ordinaires et tournées, écrites indépendamment : chaque plan par défaut se prouve séparément, le premier appariement échoue, puis une autre coupure candidate établit la relation. Les régressions couvrent permutations de plusieurs coupures, résultats et écritures erronés, relevés originaux manquants ou périmés, witnesses explicites de valeurs indéfinies, compteurs non décroissants ou avec rebouclage, graphes malformés, cumul des requêtes après échec, budget total exact et limites épuisées. Aucun refus ne doit contenir de certificat. Les nouveaux cas vérifient les phases distinctes de remise à zéro et de progression, le déplacement équivalent des gardes de sortie nécessitant un appariement entre familles, le cache sans répétition et le dépassement cumulé des métadonnées. Un cycle indépendant ultérieur vérifie la couverture complète avec une limite explicite de 16384 requêtes d’inférence. Les familles vides ou redondantes ne font aucune requête symbolique ; des coupures insuffisantes sont refusées. Budgets globaux exacts ou réduits d’une tentative, résultats erronés, absence de progression, preuves originales et witness indéfinis restent contrôlés. Les régressions du filtre couvrent les losanges arithmétiques neutres, les convergences locales ou limitées à la frontière et un point de jonction accessible mais contournable vers une sortie ou une frontière de boucle. Elles vérifient la recherche du candidat filtré malgré une famille originale redondante, la réutilisation d’un plan filtré avant une tentative complète ultérieure, les limites exacte, réduite d’une unité ou nulle de `MaxCutSelectionWork`, le cumul des échecs dans `CutSelectionWork` et l’arrêt avant toute inférence symbolique lorsque le travail global est épuisé. La couverture complète des cycles est vérifiée pour les deux familles de branches ; le losange utilise des limites explicites de requêtes d’inférence et de preuve.

`LowIRLoopAlignment.DirectRanks*` doit vérifier les changements de registres ou d’emplacements de frame, les unions compatibles, les conflits aux deux extrémités et le refus prudent des rangs constants ou calculés ainsi que d’entrées de frame réelles de 8 contre 4 octets. L’oracle doit déduire indépendamment des plans publics de relation à soi les coûts optionnels de parcours, comparaison et métadonnées avant de vérifier les plafonds exacts et réduits d’une unité ; il ne doit pas recopier le total d’une recherche réussie. Les doublons doivent consommer tentatives et travail sans nouvelles requêtes du vérificateur ; après épuisement du plafond optionnel, un appariement ordinaire ultérieur doit encore pouvoir prouver. Résultats erronés, modifications de frame ou d’état préservé, absence de progression et preuves originales périmées doivent rester refusés avec les observations complètes et le witness choisi. `InterpreterLLVMRefinement.PreservationRestoresEntryAcrossLoopCutpoints` doit découvrir le plan source par recherche publique sans adresses de coupure ni liaisons de rang manuelles, puis préparer de nouveaux modèles et revérifier les deux prémisses native et LLVM dans le vérificateur composé. Ces exigences ne déclarent ni résultat d’exécution des tests ni certification ABI ordinaire.

`LowIRLoopAlignment.PlanCutCap*` vérifie les limites nulles, insuffisantes et exactes, l’absence de requêtes symboliques pour les familles trop grandes, la couverture des cycles, les graphes malformés et les preuves filtrées ultérieures dans les deux sens. L’inférence autonome reste compatible. `LLVMModel.RejectedBodyTemplateDoesNotHideAValidGuardedHeader` vérifie aussi qu’une limite d’une coupure autorise plusieurs essais d’inférence. Les résultats erronés doivent toujours être refusés sans certificat.

Les régressions couvrent tranches de frame et de registre, deux directions, positions basses/intermédiaires/hautes, largeurs inhabituelles, deux ordres des octets et mots de frame de trois octets. Elles vérifient découverte tardive, mutations des bits préservés, absence de progrès, rebouclage sans garde, entrées supplémentaires invalides, budgets exacts/insuffisants et recherche à coupure unique.

Les régressions de phase initiale couvrent deux ou trois boucles successives réutilisant un mot de compte à rebours, leur combinaison avec des phases de boucles imbriquées, les budgets de rang et de requêtes exacts ou réduits d’une tentative, les boucles sans progression et les remises à zéro revenant à une phase antérieure. Des constantes de phase erronées de même largeur, des résultats incorrects ou des écritures de frame incorrectes doivent être refusés sans certificat par le vérificateur complet ; les preuves originales manquantes restent non prises en charge.

`InterpreterMachineStateModel.*` dans `NeverDLowIRRefinementTests` utilise des exemples LowIR indépendants : drapeaux d’entrée bruts, statut distinct de RAX invité, 17 mots d’état, sous-registres, drapeaux empaquetés, rejet dynamique persistant, écritures du cadre invité, deux branches et inférence cyclique suivie d’une nouvelle preuve. Sorties erronées, statut perdu, mémoire modifiée, enregistrements périmés, entrées malformées et budgets épuisés doivent échouer. Les tests source existants exercent aussi les deux voies C à O0/O2 ; les tests du modèle seuls ne certifient pas le C compilé.

`NeverDLLVMInterpreterModelTests` compare du LLVM indépendant à des oracles LowIR de tout l’état : largeurs, PHI parallèles, switch, mémoire invitée, statut distinct, gardes poison, plages intrinsèques, contrats refusés et quatre budgets. Il vérifie une preuve complète de décompte sur un mot arbitraire et rejette un statut modifié. Du C indépendant compilé à O1/O2 doit respecter les mêmes observations. Ces tests valident le modèle admis ; découverte automatique d’invariants et correction du compilateur restent séparées. Les cas de décalage variable couvrent les quatre largeurs, les comptes bornés par masque ou branchement, les valeurs limites et excessives, les indicateurs sans débordement et exacts, le refus strict du poison et du C compilé en O1/O2.

`LLVMGuestAlignment.*` compare chargements et écritures à des oracles indépendants de mémoire par octets : domaines alignés ou non, bits hauts d’adresse libres, alignement par défaut analysé, largeurs partielles, accès inutilisés ou écrasés, branches inaccessibles et budgets de construction exacts ou insuffisants d’une unité. `InterpreterLLVMRefinement.GuestAlignmentRequiresBothFreshPremises` vérifie les écritures natives sur pile, les congruences d’entrée correspondantes et les effets source modifiés par deux nouvelles vérifications de relation.

`LLVMByteSwap*`, `LLVMScalarByteSwap.*` et `InterpreterLLVMRefinement.ByteSwapRequiresBothFreshPremises` utilisent des références indépendantes par copie d’octets et décalage/masque pour vérifier les octets supérieurs, les valeurs entre blocs, le poison, les contrats d’appel et les budgets exacts ou réduits d’une unité, calculés indépendamment. Les cas Clang O1/O2 exigent des intrinsics réels ; les petits cas natifs d’échange/BSWAP vérifient deux prémisses nouvelles et refusent les valeurs erronées ou l’absence de remise à zéro de la moitié supérieure.

`NeverDLLVMScalarEquivalenceTests` vérifie les domaines complets des boucles, zéro itération, les échanges PHI simultanés, switch, les bits hauts d’entrée, les contre-exemples de dernière partition, les mises à jour supplémentaires produisant poison, les plages de retour, les contrats non pris en charge et les budgets exacts, insuffisants d’une unité ou nuls. Des oracles indépendants de largeur double et de débordement couvrent les extrémités funnel et les produits contraints à chaque largeur admise ; du C indépendant à boucles imbriquées en O1/O2 vérifie le profil d’entrée compilateur. La suite du modèle d’état vérifie aussi les extrémités. `SymExpr.ConstantWindowSharesActualWorkWithoutRelaxingQueryCeilings` vérifie la comptabilité cumulée et les plafonds locaux inchangés.

`LLVMScalarDecision.*` couvre les obligations profondes de décalage exact et d’extension, les branches constantes, les deux arêtes de retour, les bits de données hauts conservés, les opérations indéfinies tardives, la non-terminaison, les modifications après vérification et les budgets exacts, courts ou locaux. `LLVMScalarDecisionCompiled.DeepOneAndTwoBackedgeOracles` compare des récurrences indépendantes à une ou deux arêtes de retour avec un oracle C non signé à O0/O2 sur 32 768 appels. Il s’agit de tests du modèle scalaire, pas d’une couverture de l’ABI native ou de la récupération d’un binaire entier.

`LLVMScalarDemand.*` prouve deux corps de boucle non linéaires sous budget fixe, conserve les seize partitions et les bits hauts libres, refuse les erreurs de sortie ou de définition dans la dernière partition et vérifie les budgets exacts/insuffisants ainsi que les limites de nœuds. `LLVMScalarDemandCompiled.*` les compare à un oracle arithmétique non signé indépendant à O0/O2 sur 262 144 appels. Aucun retrait d’opération source ni restriction du domaine d’entrée ne justifie ces résultats.

`SymKnownBitsTests` vérifie les faits sur toutes les paires d’octets et sur des valeurs limites en précision arbitraire : extensions, sommes sans rebouclage, racines distinctes et décalages totalement définis. Il couvre les budgets exacts ou inférieurs d’une unité, le coût du cache, sa capacité, les contextes distincts, la profondeur, le nombre d’opérandes et les largeurs non prises en charge. `SymExprExtensionTests` vérifie les constantes hautes et les décalages de pleine largeur. Les tests d’équivalence conservent les données symboliques en prouvant les contraintes de plage, rejettent les différences dans la dernière partition et le poison exécuté, et vérifient le budget de la preuve entière. `SymMBAExtensionTests` exige une dérivation sans vérification par échantillons, contrôle toutes les paires d’octets et conserve les limites de signe, de retenue étroite, de complément et d’épuisement du travail.

`NeverDLLVMScalarLoopRecoveryTests` couvre préfixes, états des prédécesseurs, chemins à zéro itération, boucles sur elles-mêmes, états affines, égalité après bouclage arithmétique, poison d'une mise à jour supplémentaire, bits de données hauts et contrats refusés. Des budgets exacts ou réduits d'une unité vérifient le refus atomique. Des oracles arithmétiques indépendants exécutent les LLVM original et reconstruit à O0/O2 pour toutes les entrées de contrôle sur un octet. Cela ne prouve ni récupération de l'ABI native ni sortie C par défaut.

Les régressions couvrent les PHI de 8/16/32/64 bits, comparaisons et polarités inversées, extensions signées ou non, constantes d’entrée distinctes, observations incompatibles, plusieurs retours, contre-exemples symboliques, troncature refusée, poison/non-terminaison et refus atomique aux limites de construction, preuve, candidats et transformations. Des oracles non signés indépendants comparent LLVM original et récupéré à O0/O2 sur 458 752 appels avec pièges de comportement indéfini. Source et module parent restent intacts.

Les tests couvrent gardes modulaires de 8/16/32/64 bits, pas décroissants, polarités, zéro tour, sorties partagées, faux voisins équivalents seulement sur données nulles, bornes inaccessibles, tranches trop grandes, poison, feuilles indisponibles et budgets atomiques. Quarante arguments inutilisés ne doivent pas évincer l’initialisation utile du préfixe. Les oracles non signés indépendants exécutent LLVM original et récupéré à O0/O2 sur 458 752 appels avec pièges de comportement indéfini.

La même cible vérifie aussi `recoverLLVMScalarSource` : préparation avant recherche, nettoyage seul, état inutilisé de pleine largeur, obligations mortes de débordement, décalage exact, division et assume, effets refusés, budgets cumulés exacts ou réduits d’une unité et continuation bornée. Des oracles arithmétiques indépendants exécutent les LLVM original et préparé à O0/O2 pour tous les contrôles d’un octet et des états déterministes de pleine largeur. Source et module parent restent intacts en cas de succès comme de refus.

Les tests de garde couvrent les identités modulaires annotées, les expressions équivalentes de prédécesseurs distincts, les valeurs de branches différentes, les refus de débordement/décalage exact/troncature/extension d’origine et les budgets cumulés exacts ou insuffisants. Des oracles non signés indépendants comparent les corps originaux et préparés à O0/O2 sur 131 072 appels avec pièges de comportement indéfini. Les tests existants conservent les refus de la passe autonome.

Les régressions des masques couvrent les opérandes permutés, les champs nuls, les bits hauts d’entrée conservés, une alternative après échec sur les données complètes, tous les arcs de retour, le refus des rebouclages/débordements, plus de 32 propositions et les budgets exacts ou inférieurs d’une unité. Des oracles arithmétiques LLVM et C indépendants à O0/O2 vérifient la composition avec la réduction de largeur. Les requêtes réflexives conservent les domaines complets, le refus de poison/undef et des contrats non pris en charge, la non-terminaison, les plafonds locaux et la comptabilité exacte ; modifier la même fonction invalide le résultat antérieur. Cette couverture LLVM scalaire ne certifie pas l’ABI native.

Les tests de confinement des masques épuisent toutes les paires d’octets, couvrent les masques non contigus et les largeurs jusqu’à 128 bits, préservent les bits inconnus/hauts et bornent la croissance des nœuds au-delà des plafonds. Une boucle symbolique à deux arcs de retour doit prouver sa récurrence XOR masquée contre une forme fermée indépendante. La découverte des dépendances facture le stockage normalisé des décalages tout en gardant les budgets exacts/courts et le repli conservateur pour les valeurs larges.

Les régressions de largeur couvrent les constantes non nulles, signatures inchangées, entrées et intrinsèques plus larges, bits hauts observables, ordre signé, nouveaux débordements et budgets exacts/insuffisants. Les mêmes candidats scalaires sont testés sous les triples x86-64, AArch64, AArch64 big-endian et ARM32 ; cette couverture LLVM ne certifie pas l’ABI native. Des oracles arithmétiques indépendants exécutent LLVM original/reconstruit et C émis en O0/O2, avec pièges de comportement indéfini pour C.

Les régressions couvrent toutes les entrées, plusieurs retours de boucle, les données hautes cachées, poison, échanges simultanés, division des lots, plus de 32 variables et budgets atomiques. Les preuves scalaires distinguent une requête inconnue terminée de l’épuisement global et prouvent les décalages sûrs sans énumérer les bits de données. Les tests symboliques énumèrent valeurs d’octet, masques et comptes tout en conservant bits observables, identité des sources et grands comptes. Les vues de largeurs différentes partagent la valeur numérique complète du compte. Ces contrôles ne certifient pas l’ABI native.

Les régressions supplémentaires couvrent les derniers indices étroits avec rebouclage, les blocs body/latch séparés, les deux polarités des gardes, les opérandes d’égalité inversés, les récurrences unitaires réordonnées ou décroissantes, les différences dans les bits hauts sur le chemin vide, le poison nouvellement exécuté et les mauvaises bornes. Les budgets exacts ou réduits d’une unité et l’épuisement des candidats conservent le refus atomique. Le LLVM original et le C produit sont exécutés à O0/O2 face à des oracles arithmétiques indépendants.

`NeverDLLVMCScalarLoopRecoveryTests` vérifie les sorties par défaut complètes et ciblées, la reprise après nettoyage des retours, identité et attributs, appelants, intrinsèques existants ou nouveaux et collisions, budgets partagés, appels à effets, entrées sans garantie de définition, métadonnées, images, adresses de blocs externes et sélections étrangères. Des oracles indépendants d’arithmétique et de rotation exécutent le C à O0/O2 avec pièges de comportement indéfini. L’arithmétique compare aussi le LLVM original compilé séparément sur tous les contrôles d’un octet, valeurs limites et données déterministes de pleine largeur.

`SymSimplifyPredicates.*` compare aussi les politiques de la phase autonome et de la passe complète, le travail rapporté, les budgets exacts ou insuffisants d’une unité, la phase désactivée et les fonctions marquées comme obfusquées. Les régressions du source scalaire couvrent les conditions d’arrêt de boucle encodées arithmétiquement sur 8/32/64 bits, le refus des débordements signés et les limites de construction partagées entre itérations et fonctions. Un échec de publication conserve l’IR original ; le C émis est exécuté à O0/O2 face au LLVM original compilé indépendamment et à un oracle arithmétique.

`SymKnownBits.*` vérifie les masques sans perte et les décalages signés aller-retour par une arithmétique exhaustive sur les paires d’octets : valeurs négatives, sources différentes, bits inconnus supprimés, facteurs/comptes incompatibles et décalages excessifs larges. Jusqu’à 128 bits, les budgets exacts ou insuffisants d’une unité et l’absence de croissance du DAG restent vérifiés. Les tests de décision scalaire ajoutent des mises à jour positives et négatives sur deux arêtes de retour, les refus de faits périmés et de débordements, des bits hauts symboliques et 16 384 appels à O0/O2 comparés à un oracle non signé indépendant.

`SymKnownBits.*` vérifie aussi exhaustivement les paires d’octets pour l’ordre des multiples et les produits entre largeurs, refusant débordements, coefficients ou multiplicités incorrects et déplacement d’un débordement étroit vers un mot plus large. Jusqu’à 128 bits, les requêtes gardent les budgets exacts ou insuffisants d’une unité et un DAG inchangé. Les tests scalaires prouvent additions répétées et multiplications sans énumérer les bits de données, conservent chaque obligation de débordement des boucles et exécutent 16 384 appels O0/O2 contre un oracle indépendant.

`LLVMScalarAssume*` vérifie les domaines complets de boucle, les échecs de la dernière partition, les conditions fausses inaccessibles ou atteintes, la définissabilité cumulative pour toutes les entrées d’un octet, les budgets exacts ou réduits d’une unité, les modifications d’IR et les contrats d’appel non pris en charge. Quatre triples cibles exercent le modèle partagé ; 8 192 appels O0/O2 sont comparés à un oracle non signé indépendant. La suite du modèle d’état vérifie séparément la même obligation et le refus des bundles d’opérandes.

`LLVMScalarProjection.*` couvre champs imbriqués, fenêtres, arguments inutilisés conservés, retours multiples, arêtes arrière, obligations overflow/shift/assume non sélectionnées, échec de dernière partition, non-terminaison, contrats inconnus, entrée modifiée et budgets exacts/insuffisants d’une unité. Quatre triplets testent la sémantique partagée. `LLVMScalarProjectionCompiled.*` compare l’agrégat original via un pont tableau LLVM et les projections à une arithmétique non signée indépendante en O0/O2. `SymExpr.RightShift*` épuise les paires d’octets et vérifie extension signée, retenues, bits hauts conservés, comptes complets et limites de recherche.

`LLVMScalarInputs.*` vérifie les correspondances ordonnées de largeurs mixtes, les interfaces sans argument ou sans nom, les besoins de l’arithmétique morte et d’assume, les sorties modifiées, contrats inconnus, refus d’agrégats et budgets cumulés exacts ou insuffisants. Les preuves restaurent la signature complète sans fixer les entrées omises. `LLVMScalarInputsCompiled.*` compare les boucles originales et réduites à un oracle non signé indépendant à O0/O2 en variant tous les arguments omis.

`NeverDLLVMScalarStateProjectionTests` couvre fenêtres superposées/non alignées, cellules 8/16/32/64 bits, boucles, masques, modifications de source, plages de statut, poison conservé, mémoire externe et budgets exacts/insuffisants. Les corps mémoire et ponts agrégés LLVM effectuent 172 032 comparaisons O0/O2 avec des oracles indépendants ; les preuves scalaires restent distinctes. `SymKnownBits.*` épuise les paires d’octets et vérifie 128 bits, facteurs différents, masques élargis, sommes débordantes et budgets. `LLVMCIntrinsicSemantics.AssumeEvaluatesItsConditionAndRefusesBundles` vérifie l’évaluation unique à O0/O2 et le refus des bundles.

Les régressions de métadonnées de boucle comparent des boucles comptées à une formule indépendante sur toutes les partitions de contrôle et avec des budgets exacts ou réduits d’une unité. Un historique de peeling grand ou nul ne masque ni résultat erroné, ni non-terminaison, ni poison. Des métadonnées mal formées construites par API vérifient le refus de l’importateur séparément de l’analyse d’assemblage LLVM ; les tests d’état machine préservent les effets d’état et les limites d’entrée.

Les régressions couvrent les plages partielles et séparées, les alias fixes, les deux branches, chaque retour, les lectures à la première itération et les écritures précédant les lectures dans une boucle. Lecture avant écriture, écriture manquante, écriture invitée, alias inconnu, accès spécial, plage hors objet et épuisement des budgets doivent échouer. Un exemple C indépendant qui écrit un mot d’état sans le lire est compilé à O1/O2 ; il conserve les attributs LLVM exacts et passe une nouvelle preuve composée du natif vers LLVM.

Les tests de décompte gardé couvrent la reprise après rejet du modèle du corps, une preuve complète sur un mot arbitraire à l’en-tête, les budgets partagés et le refus immédiat d’une violation réelle du contrat d’entrée.

`NeverDInterpreterLLVMRefinementTests` vérifie la composition nouvelle, la liaison texte/fonction exacte, les budgets indépendants, toutes les observations et le domaine source élargi. Des octets, résidus, résultats, drapeaux, statuts, écritures, poison ou plans faux/périmés doivent empêcher l’attestation composée. Le décompte sur un mot arbitraire exige les deux prémisses inductives ; des exemples C indépendants compilés en O1/O2 vérifient le LLVM sérialisé réel. Les régressions refusent les retours d’entrée cachés et bornent les racines sans copier la provenance accessoire.

`InterpreterLLVMRefinement.Preservation*` couvre plages partielles ou superposées, requêtes invalides, coût de préparation calculé indépendamment, altérations finales identiques, sauvegarde/restauration des valeurs d’entrée à travers les boucles, preuves opaques nouvelles et refus tardifs. Reconstruire aussi le consommateur d’API `NeverDPEFixedImageTests`. Comparer séparément résultats, compteurs et résumés sans requête à la référence.

`InterpreterLLVMRefinement.Collection*` vérifie rétention et report nécessaires aux preuves finies et inductives, branches invalides accessibles, refus source tardif, préservation à l’entrée et les quatre identités des options natives. Compiler des fautes omettant leur transmission dans le module de composition pour vérifier chaque option nécessaire.

```sh
cmake --build build-release --target NeverDLLVMCScalarLoopRecoveryTests --parallel 4
build-release/bin/NeverDLLVMCScalarLoopRecoveryTests
cmake --build build-release --target NeverDLLVMScalarLoopRecoveryTests --parallel 4
build-release/bin/NeverDLLVMScalarLoopRecoveryTests
cmake --build build-release --target NeverDLLVMScalarEquivalenceTests --parallel 4
build-release/bin/NeverDLLVMScalarEquivalenceTests
cmake --build build-release --target NeverDLLVMScalarResultProjectionTests --parallel 4
build-release/bin/NeverDLLVMScalarResultProjectionTests
cmake --build build-release --target NeverDLLVMScalarStateProjectionTests --parallel 4
build-release/bin/NeverDLLVMScalarStateProjectionTests
cmake --build build-release --target NeverDLLVMScalarInputProjectionTests --parallel 4
build-release/bin/NeverDLLVMScalarInputProjectionTests
cmake --build build-release --target NeverDLLVMInterpreterModelTests --parallel 4
build-release/bin/NeverDLLVMInterpreterModelTests
cmake --build build-release --target NeverDInterpreterLLVMRefinementTests --parallel 4
build-release/bin/NeverDInterpreterLLVMRefinementTests
```

Les sorties par égalité mises en cache dans des boucles à deux et trois niveaux couvrent les opérandes corrélés, les bornes mobiles, les compteurs réinitialisés et les copies altérées.

Les régressions des comparaisons en cache couvrent égalité et inégalité, gardes et initialisations constantes, champs découverts après élargissement et bits 7/31/63 des caches de 1/4/8 octets. Modifier seulement un bit voisin tout en conservant le bit testé doit échouer à la comparaison de tout l’état. Pas nul, bornes mobiles, remises à zéro et budgets épuisés doivent être refusés.

Les régressions de généralisation couvrent les entrées jointes, le premier témoin sans itération, les différences cachées de registres/cadre, les prédicats booléens non canoniques, les conditions de trap natives, les sauvegardes corrélées et les plans invalides ou hors budget. Des compteurs indépendants à deux/trois niveaux et des octets natifs vérifient les bornes non signées, les domaines zéro/maximal, les pas non unitaires et les instructions originales incorrectes. Inférence et preuve finale doivent refuser tout résultat incomplet.

Des régressions indépendantes avec des boucles alternatives couvrent les deux orientations de branchement, les corps incorrects, une branche sœur non terminante et l’épuisement des budgets partagés de recherche/preuve. `LowIRLoopInference.AlternativeLoopsReachBothPrefixesWithinSharedBudgets`.

Les régressions couvrent deux et trois niveaux imbriqués, les compteurs croissants et décroissants, les phases inférées et les coupures dans des corps natifs réels. Les domaines de préfixe inaccessibles ou disjoints, les corps incorrects, les transitions infinies ou avec rebouclage arithmétique et les budgets partagés épuisés doivent être refusés. Un témoin de préfixe ne remplace jamais la couverture complète des segments.

```sh
cmake --build build-release --target NeverDLowIRRefinementTests --parallel 4
build-release/bin/NeverDLowIRRefinementTests
```

`NeverDLowIRUndefinedIndependenceTests` vérifie l’indépendance de deux exécutions sur des graphes LowIR complets et acycliques. Les entrées ordinaires sont partagées ; chaque nouvelle valeur indéfinie par l’architecture conserve ses corrélations dans les copies, écritures superposées, sauvegardes en pile et rechargements. Les prédicats de contrôle sont vérifiés avant les hypothèses de chemin. Un certificat exige des métadonnées d’effets `Complete`, liées exactement aux limites complètes de chaque instruction et à l’empreinte de ses opérations. Preuves manquantes, boucles accessibles, appels, alias inconnus et budgets épuisés entraînent un refus. Le résultat dépend des observations explicites et du contrat de frame sans faute mémoire ; ce n’est pas une preuve complète d’équivalence du code natif vers C.

`FreshChoiceProjection.*` appartient à `NeverDInterpreterSpecializationTests`. Des contextes symboliques indépendants comparent l’ordre exact des nœuds à la substitution ordinaire ; des oracles sur des entrées d’un octet vérifient les valeurs projetées et les choix conservés. Les régressions couvrent l’admission des contextes et des feuilles, les capacités nulle et exacte, le repli et le travail total de parcours des chaînes incrémentales partagées, sans seuil de durée.

Le comportement suivant applique le contrat d’audit strict par défaut. `NeverDOriginalBinaryUndefinedIndependenceTests` utilise des octets x64 indépendants à mappages fixes pour vérifier les CALL/RET physiques, les retours modifiés, les ensembles finis exhaustifs de cibles indirectes et les lectures immuables. La même cible vérifie la collecte complète des branches directes, la liaison exacte des octets/effets/mappages/témoins de lecture, la préservation du RSP et de la case de retour d’entrée au retour externe, et la séparation cadre/image. Instructions absentes ou chevauchantes, branches non auditées hors des règles exactes de piège et de projection sous profil explicite, boucles non terminantes ou hors budget, énumération incomplète, profils/contrats incompatibles et budgets épuisés doivent être refusés sans certificat ni code résiduel. Tous les chemins natifs réalisables doivent terminer. Ce contrôle facultatif ne certifie ni invariants de boucle, ni exceptions, ni exécution avec CET, ni équivalence du natif à C ; la récupération ordinaire reste distincte. La cible vérifie aussi les limites terminales de `INT3`/`UD2` liftés strictement et la liaison de tous leurs octets et empreintes d’opérations. Un sidecar de sorties indéfinies `Missing` doit rester `Missing` ; seuls les traps prouvés inaccessibles par exécution symbolique peuvent figurer dans un certificat, tandis que tout chemin réalisable vers un trap doit renvoyer `ContractViolation` sans certificat ni code résiduel. La continuation après les traps et la reprise après exception ne sont pas modélisées, `codeFollowsTrap` n’est pas utilisé et le support de l’API LowIR statique reste inchangé.

Les régressions de retour physique couvrent les appels directs et indirects sautant des octets invalides, les mauvaises continuations atteignables, l’énumération complète et les budgets exacts ou insuffisants. Le raffinement de l’état complet refuse les résultats modifiés. Le C indépendant compilé à O1/O2 doit préserver toute l’écriture du cadre ; un résultat identique ne masque pas un octet modifié dans la case de retour.

Les tests explicites de chevauchement natif couvrent de vrais branchements x64 dans des opérandes immédiats, les résultats des deux chemins possibles et les entrées de retour indirectes dans des instructions précédentes. Les fournisseurs synthétiques vérifient les chevauchements inclus dans les deux ordres de collecte, les octets contradictoires sur une branche directe non prise, la cohérence code/lecture dans les deux ordres et les lectures du candidat. Les budgets exacts et insuffisants comptent aussi les octets répétés après des transferts indirects. Une modification des résultats, un usage statique ou en boucle et des preuves contradictoires doivent refuser le certificat ; modifier l’option ou la limite change les condensats.

Les tests de frontières explicites couvrent RCL, XADD mémoire LOCK et REP MOVS inaccessibles, les contradictions symboliques de chemins, les branches dépendant de valeurs arbitraires et les refus exacts depuis l’entrée, un saut indirect, CALL ou RET. Ils vérifient l’accès indépendant à un suffixe accessible, les collisions d’adresses candidat/natif, les preuves mal formées ou partielles, les budgets épuisés, le refus des API statiques/de boucles et les trois couches d’empreintes du raffinement. Modifier une instruction inaccessible ou activer l’option sans frontière retenue change les empreintes. Ces tests valident la portée finie déclarée, pas la sémantique des instructions non auditées.

Les tests de drapeaux regroupés couvrent toutes les combinaisons d’entrée scalaires, les masques de privilège, TF/AC dans les deux exécutions, les producteurs indéfinis distincts, les copies corrélées, les appels natifs, l’état des branches sœurs, l’observation finale obligatoire, les preuves malformées et les budgets. Toutes les entrées réalisables des boucles finies doivent terminer ; une branche sûre ne masque pas un chemin infini ou tronqué. RDSSPD/RDSSPQ couvre les 16 registres généraux, les deux largeurs, les bits hauts conservés, les preuves `Missing` préservées et les projections falsifiées. Les tests d’état machine comparent les deux sorties C à O0/O2 avec pièges de comportement indéfini à un oracle indépendant des drapeaux utilisateur, et vérifient la persistance des violations du profil. Les tests INCSSPD/INCSSPQ couvrent les deux largeurs et tous les registres généraux, les limites inaccessibles conservées, les pièges réalisables après une branche sœur terminée, les opérandes nuls et les preuves de piège falsifiées.

`NeverDX86DecodeDetailTests` couvre les trois voies de décodage, les deux largeurs d’adresse x64, les bornes signées, les préfixes obligatoires, disp16 i386, moffs, les entrées tronquées et la réutilisation sans détails. Seules les occurrences exactes de relocalisation sont liées ; largeur, position ou valeur incorrectes sont refusées. Les tests natifs d’indépendance et de raffinement conservent toutes les écritures du cadre et refusent les drapeaux arbitraires observés ainsi qu’un candidat de décalage modifié.

`NeverDLowUndefinedDigestTests` vérifie des vecteurs SHA-256 indépendants, chaque champ stocké, les bits de séquence signée, l’ordre, l’exclusion du remplissage et l’absence de modification des entrées. Les cas couvrent l’agrandissement du tampon intégré, la frontière 199/200 opérations et les séquences incrémentales plus longues. `LowIRRefinement.StaleUnusedInputRefusesAcrossDigestStorageBoundaries` vérifie le rejet réel de preuves périmées et leur réassociation sur les deux chemins. Conserver `InputDigest.*` dans `NeverDLiftTests` et reconstruire les appelants concernés après modification de l’implémentation séparée. Indiquer la couverture réelle des sanitizers, du chemin portable et des hôtes ; ces microbenchmarks ne certifient pas l’équivalence native.

```bash
cmake --build build-release --target NeverDLowUndefinedDigestTests --parallel 4
build-release/bin/NeverDLowUndefinedDigestTests
```

`NeverDX86UndefinedEffectsTests` vérifie les métadonnées des bits indéfinis, les drapeaux définis ou conservés et le refus des certificats périmés. `NeverDX86CarryArithmeticFlagTests` compare la retenue auxiliaire d’ADC/SBB, pour les formes registre et mémoire, à un oracle arithmétique. `NeverDX86LogicIdentityTests` vérifie qu’AND avec deux opérandes identiques efface encore les bits 63:32 du registre de 64 bits correspondant lors de l’écriture d’une destination de 32 bits en mode 64 bits, tout en préservant les bits non écrits des destinations plus étroites.

`X86RotateUndefinedEffects.*` compare tous les comptes bruts, largeurs, chevauchements de CL, alias d’octet haut et destinations mémoire à un oracle arithmétique scalaire. `X86BitTestUndefinedEffects.*` couvre les index registre/immédiat, le chevauchement source/destination, les registres étendus, les indicateurs définis et les écritures des parties hautes. Les contrôles refusent les opérandes, encodages et formes non pris en charge modifiés. Les preuves natives distinguent lectures corrélées et nouveaux bits indépendants, vérifient les budgets exacts/insuffisants et refusent un débordement indéfini observable. Le raffinement de l’état complet accepte le témoin sélectionné et refuse les témoins zéro ou les candidats altérés.

`X86XaddAudit.*` vérifie les 65,536 paires d’opérandes octet, les limites des indicateurs aux largeurs supérieures, les recouvrements de registres/octets hauts, les deux écritures, les limites de largeur octet sous REX et la préservation des registres complets face à un oracle arithmétique non signé. Les contrôles natifs exigent zéro nouveau bit arbitraire sans perdre les dépendances antérieures. Les deux témoins acceptent XADD inchangé et refusent une somme, une source échangée ou un indicateur défini modifié. L’alias `/6` utilise la matrice complète des compteurs de décalage ; les groupes/ID décodés modifiés doivent être refusés. Les tests mémoire couvrent aussi toutes les paires d’octets, les changements de taille d’adresse, extensions, adresses relatives à IP et i386 16 bits, déplacements signés, octets voisins et détails périmés. Les preuves natives du cadre complet conservent les dépendances arbitraires antérieures et les limites exactes/insuffisantes ; modifier l’adresse du stockage viole le contrat du retour.

`X86DoubleShiftUndefinedEffects.*` vérifie chaque compteur octet aux largeurs 16/32/64 par des transferts indépendants bit à bit, avec alias source/destination/CL et gardes exactes. Les preuves natives isolent les indicateurs après suppression de RAX, distinguent 16 de 17 et conservent dépendances antérieures et budgets exacts/insuffisants. Les relations complètes refusent les tranches définies modifiées et un témoin nul ; un mot bas arbitraire ne permet pas d’effacer les bits hauts définis. Les formes malformées ne publient aucune preuve partielle.

`*Deferred*` couvre branches et continuations mortes, code absent ou malformé, gardes symboliques contradictoires, contrôle arbitraire, témoins et mutations de l’état complet. Les fournisseurs synthétiques ne chargent pas les successeurs morts et refusent les métadonnées atteintes malformées. Les budgets exacts/insuffisants d’instructions, opérations, visites et requêtes, les alternatives invalides faisables et les boucles infinies ne certifient aucun préfixe. La politique modifie les empreintes ; les API statiques/de boucles refusent l’option.

`NeverDPEFixedImageTests` utilise des fichiers PE construits indépendamment pour vérifier les instructions relocalisées, les données immuables, les écritures des imports, les en-têtes/tables malformés, les alias et la provenance modifiée. Les preuves natives vers LowIR et LLVM exact acceptent les candidats conformes et refusent les résultats, statuts ou octets natifs modifiés. L’épuisement du budget de préparation reste distinct et permet un nouvel essai avec des limites explicitement relevées ; le chargement ordinaire accepte aussi 40000 relocations valides au-delà du budget d’analyse par défaut.

`FrameOffsets.*`, `NativeStackSpecialization.*` et `OriginalBinaryUndefinedIndependence.*` vérifient tous les résidus des alignements 2/4/8/16/32, les bits hauts libres, les sauvegardes entre appels, les boucles de décompte, les corruptions par alias, les sélections erronées, les grands masques inutiles, les élargissements nécessaires et les budgets exacts ou réduits d’une unité. Des contrôles natifs distincts couvrent l’alignement conditionnel, le nettoyage interne non signé, le nettoyage erroné et les retours préfixés. Ces tests ne prouvent pas la couverture automatique natif-vers-LLVM des boucles partitionnées.

Les régressions natives couvrent 64 lectures alignées avec le budget d’une lecture, un budget inférieur de un, des adresses modifiées hors cadre et une même adresse sous des prédicats différents après le retour d’un chemin. Les tests de mutation d’état, de clés et de capacité restent requis.

Les régressions de faisabilité répétée conservent les 130 instructions natives avec le budget de requêtes de deux instructions linéaires. Elles refusent les budgets de requêtes/instructions inférieurs de un, les pièges accessibles après changement de branche ou de domaine d’entrée, les portes du solveur épuisées et les états candidats modifiés.

Les régressions vérifient 558 combinaisons de largeur, alignement, résidu et biais sous un budget de portes insuffisant pour soustraire les racines complètes. Elles couvrent tranches de sources/biais différents, masques clairsemés non contraints, retenues et débordements modulaires, masques imbriqués et épuisement des nœuds/requêtes. Les tests natifs vérifient les stores via pointeurs partiellement alignés et refusent alignement absent, accès hors trame et valeurs stockées modifiées dans le raffinement complet.

Les tests couvrent tous les restes pour 1/2/4/16, deux racines, bits supérieurs libres, domaines invalides, constantes contradictoires, bornes, trous d’exclusion, préservation et budgets exacts/moins un. Les modèles inductifs conservent le prédicat initial. Les preuves natives et LLVM fraîches refusent domaines divergents et statuts modifiés ; les condensats lient les deux domaines. Les cas sont indépendants, sans déduction depuis une ABI ou une exécution. Un C indépendant avec garde est compilé sans modification à O1/O2 et prouvé face aux instructions natives réelles pour deux restes ; les mêmes artefacts doivent être refusés pour un autre reste.

Les régressions couvrent les deux ordres d’octets, les bases de cadre hautes, les champs écrasés ou superposés, les arêtes tardives, les prédécesseurs élargis, CALL/RET natifs et les budgets exacts ou insuffisants d’une unité. Les deux voies C exécutent les quatre cas mémoire à O0/O2. Les contrôles natifs fixent séparément deux valeurs du sélecteur ; ce n’est pas une preuve sans contrainte d’entrée. Un exemple LLVM indépendant vérifie qu’un bras faux déplacé avant la jonction commune ne s’exécute pas après le bras vrai, copies PHI et écritures comprises.

Les régressions couvrent les partitions plus fines, tous les résidus admis, différents bits hauts, un dernier cas défaillant et les budgets exacts ou insuffisants d’une unité. Les deux sorties C sont exécutées en O0/O2 avec des adresses invitées rejetées inaccessibles et des drapeaux invalides : le statut 2 doit préserver chaque octet d’état. Les tests du modèle et C/Python vérifient aussi la disposition v5, la propriété des chaînes et les extensions anciennes ou futures. Les preuves natives refusent les domaines non liés.

`StringTransfer.*` et les régressions de copie répétée vérifient recouvrement, compteur nul, isolation des temporaires, limites de capacité et de budget, et invalidation des pointeurs. `MachineStringSourceTests.cpp` compare l’exécution native et les deux voies C à O0/O2 à un oracle indépendant couvrant tous les registres, indicateurs et octets de pile, pour les quatre tailles et les deux sens.

`ControlDiscovery.*` et `NativeStackSpecialization.*` couvrent les conditions sur les bits bas de la racine, les dépendances aux bits hauts et à la racine entière, les parcours incomplets, les budgets de parcours exacts et insuffisants, ainsi que la conservation des preuves d’adresses immuables finies.

Les tests des gardes devant une cible non résolue couvrent une phase invalide inaccessible, une cible inconnue accessible dès l’entrée ou après une arête de retour, les limites exactes de raffinement et des budgets de découverte adjacents réussis ou épuisés. Un refus ne publie ni code résiduel, ni origines, ni témoins de lecture. Le travail facultatif après récupération complète ne définit pas un budget minimal requis.

Les régressions de projection de cadre à la demande couvrent les registres automatiques ou existants, les racines élevées et le rebouclage modulaire, les gardes limitées à l’octet bas, les faits contradictoires ou absents sur les arêtes sœurs, les budgets de requêtes adjacents et le résultat unknown du solveur. Une demande étroite ne transforme pas une preuve partielle de pointeur en preuve complète ; un refus ne publie ni code résiduel ni témoins.

Les régressions des sous-champs finis couvrent un sélecteur dans chaque moitié, des données arbitraires observables, les registres et la trame, les deux ordres d’octets, les champs étroits, l’extension ultérieure du domaine, les masques disjoints et les faits manquants. Une cible accessible absente, un sélecteur libre, un budget partagé épuisé ou un résultat unknown du solveur ne doivent publier ni code résiduel ni témoin. Les tests couvrent aussi la découverte automatique avec une demande sur le mot entier, les indications manuelles inutilisées, les données dérivées de la racine et les fenêtres constantes de tête.

Les tests des budgets publics couvrent les limites par défaut et maximales sur 32 bits, l’épuisement indépendant des évaluations et de la découverte, les deux ABI source et moteurs C, ainsi que les valeurs CLI mal formées. Les contrôles de disposition C/Python couvrent v7, la validation héritée et les extensions futures ignorées par v1–v6. Un refus de budget ne publie ni source ni témoins ; le compteur d’évaluations ne doit pas boucler à sa valeur maximale.

Les tests de coupure optionnelle comparent boucles simples et imbriquées avec un même budget d’opérations, exécutent les boucles résiduelles, distinguent les modes de décodage et vérifient que le chaînage nul reste inchangé. Un contre-exemple de corrélation doit réussir par défaut et refuser la publication avec l’option. Appels natifs répétés, cases de retour, rejeu des dépendances et prédécesseurs tardifs utilisent les deux réglages. Les tests publics couvrent les deux ABI et backends, les indicateurs par défaut ou inconnus, les anciennes API ignorant l’extension et le booléen rapporté.

`NativeStackSpecialization.NarrowAddressDemandRetainsCompletePointer` vérifie les jonctions conditionnelles de pointeurs en registres et dans les emplacements du cadre, les deux ordres des octets, le rebouclage modulaire et les adresses racines hautes, la restauration de la pile et 120 octets du cadre. Les contre-exemples associés refusent les pointeurs corrompus et vérifient les budgets exacts ou réduits d’une unité pour les requêtes, opérations, évaluations et raffinements, ainsi que l’épuisement de la découverte et des contextes.

Les tests de l’observateur couvrent le refus anticipé, les constantes, les projections vides et la dernière requête UNSAT. Les régressions de lecture immuable conservent les lectures à l’exécution après un contre-exemple, revalident les domaines en cache pour une autre étendue de lecture et refusent les certificats mal formés sans publier de preuves partielles.

Les tests de contrôle affine couvrent les conditions sur les bits bas avec un budget de huit requêtes, les registres et emplacements de cadre dans les deux ordres d’octets, le bouclage modulaire, les octets observés du cadre et la restauration de la pile. Une condition contradictoire non littérale doit éliminer une branche non prise en charge ; deux racines ayant les mêmes 32 bits bas mais des bits hauts différents doivent conserver leurs deux destinations indirectes.

`FiniteQueryCache.*` vérifie les limites de stockage exactes et inférieures d’une unité, la récence actualisée par les accès réussis, l’éviction de plusieurs enregistrements de tailles différentes, les évictions répétées et les requêtes avec variables renommées. Les doublons, absences, résultats mal formés et candidats trop volumineux préservent la récence. Les copies de preuves déjà renvoyées restent valides après l’éviction de leurs entrées.

`ControlStateRecovery.*Marginal*` couvre des domaines indépendants de cibles et de données métier dont le produit dépasse la limite conjointe, les résultats concrets du programme résiduel, un prédécesseur tardif ajoutant une cible après élargissement, les cibles accessibles manquantes et l’abandon intégral des domaines trop grands ou incomplètement énumérés. Ces fixtures originales vérifient la reprise de l’analyse après modification d’un domaine et l’absence de publication de graphes partiels en cas d’échec. Une variante sur un emplacement de pile vérifie l’invalidation par alias après élargissement, dans les deux ordres d’octets.

`InterpreterTransferChain.*` vérifie les valeurs corrélées, les branches uniques ou dynamiques, les prédécesseurs tardifs, les bornes de pile, le refus des alias et les budgets. Les tests CALL/RET natifs supplémentaires vérifient les occurrences répétées, les octets de retour et la restauration de pile. Le rejeu des producteurs et les contrôles natif-vers-LLVM couvrent les contrats incompatibles, les justificatifs modifiés, les résultats erronés et les écritures de pile manquantes.

`NeverDX86NoIndexAddressTests` vérifie l’adressage SIB x86 sans index sur 32 et 64 bits : bits d’échelle ignorés, largeur de destination, lectures/écritures, métadonnées complètes des sorties indéfinies, offsets de segment et provenance des adresses. Il refuse les pseudo-registres comme base ou index de largeur incorrecte et conserve les vrais index R12 sélectionnés par REX.X. Les tests EVEX de diffusion et de déplacement masqué couvrent aussi ces formes, la suppression des accès mémoire inactifs et les métadonnées SIB incohérentes.

Les régressions de décalage couvrent tous les comptes bruts de huit bits, les combinaisons de flags à compte nul, les deux modes x86, toutes les largeurs, les alias CL, AH/CH/DH/BH, les registres étendus et la mémoire. L’exécution symbolique par octet est comparée à une arithmétique répétée bit par bit. Les tests relationnels vérifient copies et nouveaux flags, sauvegardes, boucles, comptes issus de valeurs indéfinies, branches, formes invalides, empreintes et budgets. Les lectures finies couvrent 1/2/4/8 octets, sélection selon l’entrée, ensembles unitaires par chemin, témoins complets et limites, et refusent les candidats dépendants, absents, modifiables, non adossés au fichier, relocalisés ou non bornés.

Les tests du cœur vérifient la séparation des contextes, les jonctions au point fixe, les boucles dynamiques, les registres superposés, l’invalidation des alias, la distribution finie et le refus sans remplacement partiel. Les tests de source assemblent des machines x64 originales à registres, à pile et à adresses finies ; ils incluent des champs de contrôle liés et un oracle natif indépendant SysV/Win64. Les deux parcours C sont compilés en O0/O2 avec pièges de comportement indéfini et comparés à un oracle non signé pour les calculs, écritures mémoire et sentinelles de sortie. Les cas négatifs vérifient les certificats manquants et les budgets insuffisants. La CLI publique et ses rapports vérifient les contrôles, budgets, compteurs et refus. Clang multicible et LLD sont requis ; l’exécution de l’ELF original exige aussi un hôte Linux x64. Un outil absent ou un hôte incompatible signifie une couverture ignorée, et non un succès.

`ControlStateRecovery.LongTransparentLoop*` couvre une boucle indépendante de 20 phases, des oracles arithmétiques dynamiques, le refus des sélecteurs inconnus et l’épuisement des budgets. `LongTransparentPhasesKeepExactBitDemands` vérifie que les bits sans rapport dans l’octet du sélecteur restent des données d’exécution observables sans devenir des demandes de contrôle. `ProducerClosureChargesWorkBeforeAnotherRestart` vérifie que la découverte arrière et la réexécution consomment les budgets communs avant le démarrage d’un nouveau graphe, sans publication partielle.

`X86ShiftCarry.*` compare la retenue des décalages arithmétiques à droite étroits,
les comptes masqués et les destinations et suppressions de drapeaux APX à des
décalages successifs d’un bit. `NarrowArithmeticShiftCarrySurvivesBothSourceBackends`
exécute les deux sorties C à O0/O2 avec détection des comportements indéfinis,
pour toutes les valeurs d’octet et tous les comptes bruts.
`NeverDLLVMCIntrinsicSemanticTests` exécute aussi les min/max entiers signés et
non signés i1/8/16/32/64/128 à O0/O2 : résultats affectés ou intégrés, ordre des
producteurs et évaluation unique. Les largeurs scalaires non prises en charge
et les opérandes mal formés doivent échouer explicitement.

## Contexte x87 détenu par les fonctions x64

`NeverDX86X87ConvertStateTests` compare les octets originaux à LLVM natif, HighC et LLVMC avec default/NoOpt et C O0/O2. Ses fixtures imposent le contexte possédé sur chaque hôte via `BinaryImage::X87ContextOverride` ; les suites de chargement entier, de signe et FPU x87 couvrent aussi la projection typée System V. Il couvre les conversions, huit formes arithmétiques, flags, MMX/EMMS, piles pleines/vides, appels, wrappers, boucles et entrées indépendantes. Quatre formats FLDENV/FRSTOR vérifient exceptions en attente, tags et données conservées. Selon le cas : quatre RC, trois PC définis et 64 masques. Les contrats Low/Med/High refusent les formes incorrectes, handles forgés et sélecteurs tronqués. Les retours étroits conservent les effets d’appel et refusent les bits inconnus demandés. L’oracle exige x64 et Clang ; il ne certifie pas toutes les instructions, plateformes, CPU, priorités de faute ou ABI des imports flottants typés.

## Vérification du contrôle et des appels en C structuré

`HighControlFlowSemantics.*` vérifie que déplacer une sortie ou une fin de boucle conserve les étiquettes visées par d’autres sauts. Les entrées directes dans les sorties en tête ou en fin de boucle et le remplacement de break sont exécutés en C généré à O0/O2, avec des valeurs de retour attendues indépendantes.

`HighCPointerAddresses.Required*` / `UnknownConditionsFailOnlyWhenRead` vérifie que les arguments de registre requis conservent leurs positions inconnues finales. Évaluer un argument requis ou une condition inconnue doit provoquer un piège explicite ; les opérandes omis, nuls ou imbriqués ne doivent pas devenir silencieusement zéro. Les valeurs connues et les opérandes supplémentaires dont l’absence de lecture est prouvée restent exécutables. Un piège marque une limite de diagnostic, pas une preuve d’équivalence du comportement reconstruit.

## Stockage des objets en LLVM C

`NeverDLLVMCAllocaTests` exécute LLVM original et C généré à O0/O2 avec pièges de comportement indéfini. Il observe l’étendue complète, le pas avec padding, l’alignement 16/32/64 octets, l’indépendance des allocations simultanées/en boucle et une seule évaluation du producteur de quantité. Les routes C ordinaires et à types conservés gardent le stockage ; contrats non pris en charge, débordements et stack save/restore sont refusés avant DCE. Les adresses de pile initiales et l’identité des cadres d’exception ne sont pas certifiées.

La même cible compare l’alignement des scalaires, pointeurs, tableaux et structures compactées statiques jusqu’à 128 octets, l’alignement global, le stockage complet des chaînes complétées par des zéros et l’identité des adresses globales dans les initialisations, retours, appels, sélections et conversions pointeur-entier. Elle couvre, selon le cas, les sorties ordinaires/à types préservés et complètes/par fonction sélectionnée.

## Tests d’exécution CPU

`NeverDIntegerABITests` compile des fixtures Clang originales pour Windows x64, Linux x64 et Linux ARM64. Des fonctions réelles à dix arguments vérifient registres, pile et frames d’appel. La matrice Unicorn/KVM/WHP marque explicitement les couples hôte/ISA indisponibles comme ignorés ; un skip n’est pas un succès. `NeverDExecutionBudgetTests` contrôle budgets partagés de continuation, réservations et échéance absolue sans attente dépendante du temps.

`NeverDCPUEmulationTests` couvre instructions ARM64, contrôle, chargements, contextes, alias, invalidation de cache et boucles bornées ; le profil logiciel exécute aussi FP/SIMD et TLS. `NeverDUserExecutionTests` vérifie droits CPL3/EL0, alias, défauts de protection, contextes et changement d’espace. `NeverDServiceRequestTests` prouve que SYSCALL/SVC est intercepté avant le transport et que l’état reste intact jusqu’à consommation unique ; cela établit un protocole de transfert, pas un modèle complet de services OS. `NeverDExecutionConfigurationTests` contrôle la résolution partagée, distingue support du build et sonde live, et rejette les options non prises en charge. Les tests publics SDK/CLI ne requièrent pas le modèle Windows. `NeverDThreadPointerTests` vérifie FS-base, `TPIDR_EL0`, restauration de contexte et permissions. `NeverDKvmCancellationTests` utilise un guest x64 non terminant pour vérifier l’interruption KVM active, la reprise et l’état inchangé des signaux ; il est explicitement ignoré sans KVM.

```bash
cmake --build build-cpu --target NeverDKvmRunTests NeverDKvmCancellationTests --parallel 4
ctest --test-dir build-cpu -L '^NeverDKvm(Run|Cancellation)Tests$' --output-on-failure
```

```bash
cmake --build build-cpu --target NeverDIntegerABITests NeverDExecutionBudgetTests NeverDCPUEmulationTests NeverDUserExecutionTests NeverDServiceRequestTests NeverDExecutionConfigurationTests --parallel 4
ctest --test-dir build-cpu -L '^NeverD(IntegerABI|ExecutionBudget|CPUEmulation|UserExecution|ServiceRequest|ExecutionConfiguration)Tests$' --output-on-failure
```

L’absence de matériel ARM64 ou d’hyperviseur est une couverture native omise, pas une réussite. Unicorn et la compilation croisée ne prouvent pas l’exécution native KVM/WHP.

`NeverDParallelExecutionTests` force le chevauchement des appels, l’annulation d’un écrivain en attente, les états CPU indépendants, la concurrence par alias et la préparation privée. `NeverDRunControlTests` vérifie deux baux WHP indépendants simultanés et la sérialisation du cache commun. `NeverDMMIOAtomicTests` compare RAM/périphérique pour les instructions x64 atomiques/de mise à jour et tous les cas ARM64 LSE, les deux observations larges, les aperçus périmés, les erreurs et la course commit/stop. `KernelMMIOFailure` couvre alias, écritures identiques, double commit, alimentation, unmap et propriétaire détruit. Les plateformes absentes sont explicitement ignorées. Le rendez-vous du wrapper prouve des appels concurrents, pas un retrait matériel simultané. KVM/WHP ARM64 exige l’hôte correspondant.

```bash
cmake --build build-cpu --target NeverDParallelExecutionTests NeverDMMIOAtomicTests NeverDRunControlTests --parallel 4
ctest --test-dir build-cpu/unittests/emulation -L '^NeverD(ParallelExecution|MMIOAtomic|RunControl)Tests$' --output-on-failure
```

## Tests du profil de processus Linux

Les [suites indépendantes de processus](process-emulation.md) compilent de vraies fixtures ELF x64/AArch64. `NeverDLinuxProcessTests` vérifie démarrage, politique des en-têtes, requêtes de service, sortie binaire, défauts et limites. `NeverDProcessPublicTests` contrôle l’API C/CLI sans modifier l’image d’analyse. `NeverDExecutionSessionTests` couvre deux CPU partageant mémoire/budget et la consommation exactement unique des requêtes/défauts. `NeverDX64MemoryUpdateTests` contrôle arithmétique mémoire, SETcc, BT, XMM/MXCSR, observateurs d’écriture, frontières REP et lectures préparées de périphériques. `DriverBackendParityTests.cpp` exécute les fixtures WDK originales et relocalisées puis compare le rapport observable complet à Unicorn ; images/backends absents sont ignorés.

`LinuxStartupTests.cpp` exécute le démarrage de la bibliothèque C de fixtures x64/AArch64 compilés sur chaque transport configuré : tubes d’entrée standard déclarés et leur état, limites de ressources, octets aléatoires, liste robuste, rseq déclaré absent et un fabricant CPUID qui suit le modèle de branchement mesuré. Son cas de projection de fichier lit un fichier du catalogue avec `pread64`, le projette en privé avec une queue au-delà de la fin du fichier, remplace une page avec `MAP_FIXED` et vérifie les erreurs pour un tube, un flux de sortie, un descripteur invalide, un décalage non aligné, des adresses fixes sous le minimum et au-delà de la plage utilisateur et un décalage au-delà du plus grand décalage de fichier ; un accès au-delà de la fin du fichier doit fauter. Si l’hôte dispose d’une glibc x86-64, un programme à liaison différée compilé contre elle s’exécute via le `ld.so` et le `libc.so.6` propres à l’hôte, fournis comme fichiers du catalogue avec leur état ; il lit l’entrée standard et reçoit de `ptrace(PTRACE_TRACEME)` la réponse d’un programme non tracé. `LinuxMemory.Fixed*` vérifie l’ordre des erreurs d’adresse fixe et qu’un remplacement décompte du budget les pages qu’il remplace et les conserve en cas de refus. Les fixtures d’interpréteur associent un interpréteur `ET_DYN` autonome à un programme qui le nomme, lié à la fois indépendant de la position et fixe : l’interpréteur vérifie que `AT_BASE` est sa propre base et que `AT_PHDR` et `AT_ENTRY` décrivent le programme, signale sa base et entre dans le programme, qui revérifie son vecteur auxiliaire ; un interpréteur absent, celui d’une autre architecture, un interpréteur ayant son propre `PT_INTERP` et un exécutable fixe sont refusés. Les modes `ptrace` bruts vérifient que `PTRACE_TRACEME` réussit une fois, qu’une autre requête s’arrête, qu’un signal d’une tâche tracée s’arrête et que SIGKILL la termine toujours. Un mode `futex` brut vérifie les erreurs de réveil et d’attente qu’un noyau hôte renvoie avant qu’une attente que rien ne peut réveiller s’arrête. Un mode `uname` brut lit une identité déclarée, complétée par le nom du système et la machine, et s’arrête sans elle. Un mode de noms relatifs ouvre des noms depuis un répertoire de travail déclaré, via `.` et `..`, y lit l’état et les liens de noms simples et s’arrête sans lui. Un mode de minuteries vérifie `clock_nanosleep`, `getitimer`, `setitimer` et `alarm` x64 bruts face à une horloge monotonic déclarée ; des modes d’arrêt couvrent une minuterie qui expirerait, une minuterie de temps CPU et une attente absolue.

Le x64 vérifié admet aussi les formes masquées historiques `SS`, `SD`, `PS`, `PD` de `ADD`, `SUB`, `MUL`, `DIV`, `SQRT`, `MIN`, `MAX`. `X64SSEInstructions.def` centralise les largeurs, alignements et règles d’admission. `MaskedSSEArithmeticMatchesIndependentHostExecution` compare les formes registre/RAM à un oracle CPU hôte indépendant : quatre arrondis, FTZ, zéros signés, subnormaux et NaN. `SSEMemoryObserverStopsBeforeResultAndStatusChanges` vérifie l’arrêt avant les effets. Les exceptions non masquées, x87 et AVX restent exclus.

`X64PackedIntegerTests.cpp` utilise les encodages originaux et 180 résultats fixes de `X64PackedIntegerCases.def`, comparés indépendamment aux intrinsics du compilateur x64 natif. Les cas registres et RAM aliasée en fin de page préservent les autres XMM, sentinelles entières, FLAGS, MXCSR et octets sources. Arrêts/erreurs des observateurs et défauts de lecture récupérables préservent l’état ; une réparation permet une reprise. Un mauvais alignement déclenche `#GP(0)` ; MMX, LOCK et MMIO restent rejetés avant les rappels. Les deux privilèges WHP sont obligatoires en CI native.

`X64PackedShiftTests.cpp` et les cas originaux de `X64PackedShiftCases.def` comparent dix décalages à des calculs scalaires indépendants et aux intrinsics SSE2 natifs, avec 16 compteurs immédiats et 21 variables. Ils couvrent les alias compteur/destination, les bits hauts ignorés, l’alignement, les observateurs, les défauts récupérables et le rejet des périphériques. `X64VectorTestSupport.h` partage les assertions de registres et de RAM avec les tests arithmétiques empaquetés. Les deux modes de privilège WHP sont obligatoires en CI native.

`X64VectorMaskTests.cpp` compare des encodages bruts indépendants à une extraction scalaire et aux intrinsics SSE natifs : chaque bit source et les 16 GPR × 16 XMM sont vérifiés avec les deux valeurs de REX.W. Les instantanés de tous les registres publics, la RAM et les observateurs vérifient l’extension par zéro et la conservation d’état. Arrêts, échecs de rappel et formes non prises en charge ne publient aucun effet. La validation native KVM/WHP exige les deux modes de privilège.

`X64ShuffleTests.cpp` utilise les encodages indépendants de `X64ShuffleCases.def` et une sélection scalaire des voies comparée aux intrinsèques natifs. Il couvre les 256 contrôles avec registres, source identique et alias en fin de page, toutes les paires XMM, l’état public complet du CPU et la RAM, les arrêts et exceptions des observateurs, les permissions, les défauts d’alignement et les reprises. MMX, VEX/EVEX, LOCK et les opérandes périphériques doivent être refusés sans effet. La validation native KVM/WHP exige ces cas aux deux niveaux de privilège ; les couples hôte/ISA indisponibles restent explicitement ignorés. Les cas `UNPCKLPS`, `UNPCKHPS`, `UNPCKLPD` et `UNPCKHPD` réutilisent la même matrice d’état et de défauts ainsi que les oracles scalaires et natifs indépendants. Chaque destination XMM est également vérifiée avec une source mémoire.

`X64PartialMoveTests.cpp` et `X64PartialMoveCases.def` comparent des références scalaires/natives indépendantes de chargement et d’écriture, les 16 registres XMM et les bits bruts des NaN/subnormaux. L’état CPU complet et deux pages RAM sont vérifiés pour les accès non alignés, alias, fautes interpages, droits réparés, arrêts/échecs des observateurs et reprises. En fin de page, huit octets suffisent ; écrire ne demande pas de droit de lecture. Alias registre, formes refusées et callbacks de périphérique sont vérifiés séparément ; les cas natifs KVM/WHP sont obligatoires aux deux privilèges.

`X64IntegerFloatTests.cpp` utilise les encodages indépendants de `X64IntegerFloatCases.def`, les attentes `APFloat` et des instructions natives avec sauvegarde/restauration FP. Il vérifie les deux largeurs entières, quatre arrondis, l’état de précision persistant, FTZ, chaque paire GPR/XMM et tout l’état CPU/RAM. Sources non alignées, interpages ou en fin de page, droits réparés, arrêts/échecs et reprises gardent des plages exactes. Les cas natifs KVM/WHP sont requis aux deux privilèges.

`X64FloatIntegerTests.cpp` vérifie arrondi et troncature avec les encodages indépendants de `X64FloatIntegerCases.def`, `APFloat` et des instructions natives sur registre/mémoire. Limites signées, valeurs à mi-chemin, NaN, infinis, subnormaux, tous les arrondis, états persistants et FTZ couvrent les deux largeurs entières. Chaque paire GPR/XMM, tout l’état CPU/RAM, les lectures exactes en fin de page, les fautes interpages récupérables et l’annulation/reprise des observateurs sont vérifiés. Les résultats natifs KVM/WHP aux deux privilèges sont obligatoires.

`X64SSEComparisonTests.cpp` utilise les encodages indépendants de `X64SSEComparisonCases.def`, l’ordre `APFloat` et des instructions natives sauvegardant/restaurant FLAGS et l’état FP de l’hôte. Toutes les paires de 21 entrées brutes couvrent priorité NaN/dénormal, zéros, infinis et valeurs adjacentes. Il vérifie chaque paire XMM et alias, MXCSR persistant, indépendance de l’arrondi, conservation de DF, état CPU/RAM complet, lectures exactes de fin de page/interpages et annulation/reprise. Les résultats natifs KVM/WHP aux deux privilèges sont obligatoires.

`X64SSEPredicateTests.cpp` utilise les prédicats indépendants de `X64SSEPredicateCases.def`, les entrées brutes partagées de `X64SSEComparisonCases.def`, l’ordre `APFloat` et les instructions natives originales. Il couvre toutes les paires, la priorité des exceptions entre voies, les voies scalaires hautes, les alias XMM, l’état CPU/RAM complet, les lectures de fin de page/interpages, la priorité d’alignement et les reprises après observation/faute. Les contrôles Capstone directs couvrent tous les octets de contrôle, deux syntaxes, deux API et les modes 32/64 bits. KVM/WHP natifs sont obligatoires aux deux privilèges ; contrôles réservés, VEX/EVEX et opérandes périphériques restent exclus. Les matrices de valeurs sont réparties par instruction et prédicat, celles des arrondis et contrôles par instruction. `NativeCPUTests.def` exige toutes les combinaisons originales, sans modifier les délais invités ni les 15 secondes de CTest. La compilation vérifie que chaque paire instruction/prédicat apparaît exactement une fois.

`X64SSEPrecisionTests.cpp` associe les encodages indépendants de `X64SSEPrecisionCases.def`, l’arrondi `APFloat` et les instructions natives originales. Les limites utilisent un exposant non borné, y compris débordement dirigé vers une valeur finie et petits résultats arrondis en nombres normaux. Sont couverts les deux signes, charges NaN, arrondis/FTZ/états persistants, agrégation vectorielle, alias XMM, CPU/RAM complets, largeurs exactes, priorité d’alignement, défauts de page et annulation/reprise des observateurs. KVM/WHP sont obligatoires aux deux privilèges.

`X64PackedFloatTests.cpp` utilise les encodages indépendants de `X64PackedFloatCases.def`, les attentes signées `APFloat` et les instructions natives originales. Toutes les paires d’entrées, limites entières, valeurs à mi-chemin, arrondis, états persistants et FTZ sont vérifiés. Alias, paires XMM, CPU/RAM complets, toutes les coupures m64, fins de page, priorité d’alignement et reprises après observation/défaut couvrent les deux privilèges. Tous les cas KVM/WHP sont obligatoires.

`X64PackedFloatIntegerTests.cpp` combine les encodages indépendants de `X64PackedFloatIntegerCases.def`, les entrées partagées de `X64FloatIntegerCases.def`, `APFloat`/`APSInt` et les instructions natives. Toutes les paires de 43 entrées couvrent limites signed32, voisins des points moyens, NaN, infinis et dénormaux. Des matrices distinctes varient indépendamment chaque voie exacte, inexacte, invalide ou dénormale. Tous les arrondis/FTZ/états persistants, alias XMM, CPU/RAM complets, fins de page alignées, priorités et reprises sont vérifiés. KVM/WHP sont obligatoires aux deux privilèges.

`DAZBackends` étend avec DAZ les matrices de comparaisons, de prédicats et de conversions scalaires ou vectorielles entre entiers, flottants et précisions. `X64DAZTestSupport.h` fournit une normalisation indépendante des entrées avec `APFloat` et vérifie le `MXCSR_MASK` de l’hôte avant les instructions natives de référence. Les tests couvrent zéros signés, sous-normaux, NaN, voies mixtes, tous les arrondis, FTZ et états persistants, tout en vérifiant les octets sources, les autres registres, FLAGS et toute la RAM. Les opérandes en registre, par alias et en limite de page conservent leurs observations d’accès. KVM/WHP exigent tous les cas DAZ aux deux niveaux de privilège et les 17 cas de référence sur l’hôte ; les exécutions portables ignorent explicitement les hôtes incompatibles. Les cas sans DAZ et les délais existants sont conservés.

`X64AlignmentTests.cpp` vérifie que les opérandes non alignés des instructions aligned SSE admises signalent un `#GP(0)` récupérable ou terminal avant les observateurs, les permissions ou les callbacks de périphérique. Le contexte public x64 complet, PC et RAM restent intacts. Le rebouclage à la largeur d’adresse précède l’ajout de FS/GS ; réparer l’adresse permet de réessayer l’instruction. Des tests directs KVM/WHP vérifient indépendamment cette frontière matérielle. Windows ring3 distribue les fautes classées `operand_alignment` ; les autres causes de `#GP` restent non prises en charge.

`X64SIMDExceptionTests.cpp` contourne l’admission checked pour vérifier le transport natif de `#XM` sur KVM/WHP aux deux privilèges. Les huit cas originaux de `X64SIMDExceptionCases.def` couvrent six types d’exception, dont les résultats minuscules exacts et les dépassements exacts avec exposant non borné. Les formes registre et RAM préservent tout l’état GPR, XMM, x87, FLAGS, FS/GS et mémoire invitée lors du défaut, hormis le statut MXCSR prescrit. Masquer l’exception permet de réessayer l’instruction ; réparer les opérandes en conservant les états persistants vérifie que les anciens drapeaux ne la redéclenchent pas. Les contrats publics checked et pilote exécutent aussi ces cas originaux de défaut et reprise. `WindowsSIMDExecutionTests.cpp` exécute un défaut natif réel, les instructions VEH/VCH invitées et les continuations par saut, masquage ou réparation des opérandes. Les contrôles actifs et le contexte sauvegardé sont vérifiés séparément. Les tests négatifs de démarrage refusent les défauts absents, vecteurs erronés et destinations modifiées sans publier de capacité.

`check_windows_simd.py` construit un programme Windows x64 original indépendant à partir de `WindowsSIMDCases.def` et des cas scalaires. Ses 6 144 observations couvrent les opérandes registre/RAM, tous les masques, les indicateurs persistants nuls ou tous actifs et trois suites : sauter, masquer puis réessayer, ou réparer les opérandes et réessayer sans changer les masques. Les entrées assembleur enregistrent les états MXCSR et x87 réels de VEH/VCH séparément du `CONTEXT` sauvegardé. Le programme vérifie le PC exact, la préservation de l’état, le contexte réparé et le résultat avant de restaurer l’hôte. La CI conserve les données brutes et les empreintes des sources. `--build-only` prouve seulement la compilation. Ces observations n’activent pas le SIMD non masqué checked et ne prouvent pas une exécution native ARM64.

`WindowsSIMDStatusCases.def` fige les 63 combinaisons non vides d’états actifs observées sous Windows natif. `WindowsSIMDMappingTests.cpp` vérifie les codes et paramètres exacts, rejette les défauts incohérents et contrôles invalides, puis injecte la frontière du défaut pour vérifier les enregistrements, les deux contrôles de CONTEXT et une continuation masquée. L’exécutable original de la CI Windows vérifie indépendamment ces résultats. Ce test injecté ne prouve pas la livraison des exceptions par Unicorn et n’active pas le SIMD non masqué en exécution checked.

```bash
cmake --build build-cpu --target NeverDLinuxProcessTests NeverDExecutionSessionTests NeverDX64MemoryUpdateTests NeverDThreadPointerTests --parallel 4
ctest --test-dir build-cpu -L '^NeverD(LinuxProcess|ExecutionSession|X64MemoryUpdate|ThreadPointer)Tests$' --output-on-failure
```

Les backends indisponibles sont explicitement ignorés. Compilation croisée et Unicorn ARM64 ne prouvent pas KVM/WHP ARM64 natif.

## Vérifications de l’émulation des pilotes

Activez `NEVERD_ENABLE_DRIVER_EMULATION=ON` avec `BUILD_TESTING=ON` pour compiler
la suite d’exécution ciblée et les vérifications de l’API C/CLI via la
bibliothèque partagée :

```bash
cmake --build build-release --target \
  NeverDDriverEmulationTests NeverDDriverEmulationPublicTests --parallel 4
ctest --test-dir build-release -L '^NeverDDriverEmulation' --output-on-failure
```

Les fixtures couvrent l’initialisation invitée, les retours de réussite et
d’échec, les comportements non pris en charge, les fautes mémoire, l’analyse
stricte des scénarios, l’exécution bornée, les E/S synchrones bufferisées et
directes, READ/WRITE, les durées de vie indépendantes des fichiers, les permissions
MDL, les exports dynamiques, les arguments variables invités et les défauts CPU
structurés via create, transferts, cleanup, close et unload. Utilisez la
[CLI `emulate-driver`](driver-emulation.md) pour vérifier le JSON et les codes
de sortie des processus. Les builds de production peuvent activer cette
fonctionnalité avec `BUILD_TESTING=OFF` ; `libneverd` ne doit pas exiger une
configuration Unicorn réservée aux tests.

Les tests supplémentaires couvrent les MDL de pool non paginé appartenant au pilote, les durées de vie indépendantes du descripteur et du tampon, les structures de requête du registre et les tampons courts, les droits des handles, les suppressions et les fuites, ainsi que les 64 bits de `information_hex` pour les IOCTL sans sortie. La validation externe couvre aussi les lectures/écritures directes synchrones et les statistiques de Zero.

Les tests vérifient les contextes CPU complets (registres, flags, SIMD, FPU, CR8), la mémoire partagée et le rejet des contextes étrangers ou en faute. Les fixtures compilées `driver_dispatcher.c` exécutent de vrais DPC et callbacks de travail, les échéances, les événements/timers de notification et synchronisation, les attentes non alertables `KernelMode` de raison `Executive`, délais, piles bloquées multiples, réveils conservés après set/reset, arguments et erreurs IRQL/durée de vie. Les tests de travail conservent la couverture pending/achèvement, files, blocages et budgets communs. Ils prouvent le sous-ensemble décrit, pas tout l’asynchronisme Windows.

`DriverThreadPriorityTests.cpp` exécute le pilote original compilé `driver_thread_priority.c` sur Unicorn/KVM/WHP explicites, en contrats driver et checked. Les cas vérifient les changements de priorité en file et en attente, les réveils événement/timer avant la fin du quantum, la rotation à priorité égale, le masquage DISPATCH_LEVEL et les timers malgré la famine des threads inférieurs. Deux boucles de comptage comparées prouvent la conservation exacte du quantum restant. Les tests du modèle couvrent l’ABI signée, l’atomicité des refus, les références terminées, l’identité imbriquée et le réemploi des piles indépendantes. Les cas natifs sont obligatoires dans `NativeDriverTests.def` ; les transports indisponibles restent des skips locaux explicites.

`DriverMutexThreadTests.cpp` exécute quatre modes WDK originaux de `driver_seh_mutex.def` : récursion dans un filtre SEH, propriété acquise par un filtre ou un finally exceptionnel, et reprise d’un filtre bloqué après libération du mutex par un autre thread système. Les contrats driver et checked d’Unicorn/KVM/WHP couvrent les images normales/CFG actif, les adresses préférées/rebasées et les quanta coopératifs/de 1/17 instructions. Les tests du modèle vérifient aussi la désactivation des APC après retrait de la pile imbriquée, le refus d’une libération par un autre thread et le contrôle au retour externe ; les cas KVM/WHP sont obligatoires dans `NativeDriverTests.def`.

`KernelWaitSetTests.cpp` exécute seize cas de modèle sans Unicorn : `WaitAll` partiel, premier `WaitAny` prêt, indices capturés, nettoyage au délai, objets/stockages ultérieurs invalides, limite de 64, IRQL, threads terminés conservés et deux temporisateurs synchrones. `DriverMultipleWaitTests.cpp` exécute sept modes WDK originaux de `driver_wdm_multiple_wait.c` et `DriverMultipleWaitCases.def` sur Unicorn/KVM/WHP, les deux contrats de pilote, images normales/CFG, relocalisation et quanta coopératifs/1/17 instructions. Ces 30 résultats modèle/natifs sont obligatoires dans `NativeDriverTests.def`. Les régressions couvrent aussi la double complétion après succès ou expiration, la modification de l’état capturé et la double complétion d’un délai.

`KernelMultipleWait.DispatcherScalarParametersIgnoreUpperRegisterBits` vérifie les bits hauts contaminés, les limites signées, les dépassements et la préservation de l’état des objets. Les wrappers de saut terminal sans prologue de `DriverMultipleWaitCases.def` exécutent les mêmes appels ABI valides via les véritables imports WDK de `driver_wdm_multiple_wait.c`, avec CFG actif, relocalisation et préemption par instruction.

`driver_context_limits.c`: Les plafonds IRQL proviennent de `KernelAPIIRQL.def` ; le modèle propriétaire vérifie les restrictions dépendant des arguments. Un DPC ne peut ni appeler le registre ni allouer, libérer ou accéder au pool paginé. Les conversions Unicode de `DbgPrint` exigent `PASSIVE_LEVEL`, tandis que l’ANSI et les opérations non paginées pris en charge restent utilisables à `DISPATCH_LEVEL`. Les piles sont bornées : un pointeur de pile sortant ne peut atteindre celle d’un autre worker bloqué. Un timer armé dans l’extension empêche la destruction prématurée du périphérique. Cela n’expose pas les changements généraux d’IRQL.

`KernelDeviceStackTests.cpp` vérifie les graphes distincts de propriété/attachement, le sommet, l’atomicité des échecs, la capacité, les champs opaques, les handles, la rétention des travaux/requêtes lors du détachement ou de la suppression et les identités fichier/dispatch. Le fixture original `driver_wdm_stack.c` utilise les vrais en-têtes WDK et les aides inline Copy/Skip/SetCompletion ; les chemins facultatifs `NEVERD_WDM_STACK_FIXTURE`/`NEVERD_WDM_STACK_CFG_FIXTURE` sélectionnent les images normales/CFG actif. `DriverWDMStackTests.cpp` couvre relocalisation, statut inférieur, ordre/indicateurs de fin, propagation pending différée, workers/DPC, attentes, `STATUS_MORE_PROCESSING_REQUIRED`, rétention des MDL directs, fin imbriquée et curseurs/contrôles malformés. `DriverScenarioPublicTests.cpp` couvre le transfert C API/CLI et les fins retenues/imbriquées en C API, avec les images CFG configurées. Les artefacts absents sont ignorés explicitement. Ces preuves Linux concernent seulement la pile d’un même pilote, pas PDO/PnP/alimentation. `KernelIRPStackTests.cpp` vérifie les curseurs comptés, les préfixes Copy inline complets, les emplacements effacés, la propagation statut/pending, MPR et fin imbriquée, les propriétaires de continuation et les routes retenues. Les véritables READ/WRITE et cycles de fichiers utilisent aussi Copy inline.

`DriverPnpScenarioTests.cpp` vérifie la concordance stricte JSON/validation native, les données initiales explicites, les limites d’identifiants et de nombre, les combinaisons de champs interdites, les statuts finaux du bus et les rapports observés acceptant null. `KernelPnpDeviceTests.cpp`, `KernelPnpRequestTests.cpp` et `KernelPnpCompletionTests.cpp` couvrent la propriété du fournisseur, les succès/échecs/fuites d’AddDevice, les IRP initiaux, l’admission des fichiers, le retour arrière du cycle de vie, la fin différée, les continuations MPR/imbriquées/en attente et l’atomicité des échecs. Le fixture original `driver_wdm_pnp.c`, compilé avec le véritable WDK, utilise les chemins facultatifs `NEVERD_WDM_PNP_FIXTURE` / `NEVERD_WDM_PNP_CFG_FIXTURE`. `DriverWDMPnpTests.cpp` exécute des images normales et avec CFG actif après relocalisation : AddDevice, E/S de fichier, suppression ordonnée, démarrage/suppression différés, échecs de démarrage/query et échecs d’AddDevice nettoyés ou avec fuite. `DriverScenarioPublicTests.cpp` couvre aussi un scénario PnP différé de sept requêtes via C API et CLI, avec les images CFG configurées. Les artefacts manquants sont explicitement ignorés. Les preuves d’exécution proviennent uniquement de Linux et établissent seulement le sous-ensemble PnP sans ressources documenté.

Les tests du schéma V9 vérifient la lecture et la restitution des huit noms de fonctions mineures et partagent la validation du statut final avec la fin du cycle de vie ; QueryStop 0x119 est rejeté avant le chargement de l’image. Les vérifications étendues du modèle et du fixture authentique couvrent le retour arrière après query-stop, cancel-stop, l’arrêt/redémarrage, la suppression inattendue, les violations des contrats de succès exact, les E/S logicielles à l’arrêt ou en attente de suppression, le rejet par l’invité après suppression inattendue, l’identité des périphériques et les résultats mixtes d’AddDevice. `DriverScenarioPublicTests.cpp` exécute une séquence de 16 requêtes d’arrêt/redémarrage/suppression inattendue via C API et CLI avec des fixtures normales/CFG actif, en conservant les octets de l’IOCTL logiciel réussi, l’IOCTL en échec renvoyé par l’invité après suppression inattendue et les opérations finales cleanup/close/remove. L’exécution publique est séquentielle : un IRP retenu sans source de fin actuellement disponible ne peut attendre une requête ultérieure du scénario qui démarre ou nettoie le périphérique. Les contraintes de vidage avant Remove sont des limites du profil, pas une politique générale d’admission des E/S sous Windows. Les preuves restent limitées à Linux.

`DriverPowerScenarioTests.cpp` vérifie les données strictes des paquets d’alimentation, la concordance JSON/native, le contexte opaque de 32 bits, les limites des FIFO de réponses et les rapports indépendants des enfants. `KernelPowerRequestTests.cpp` et `KernelPowerCompletionTests.cpp` contrôlent la disposition réelle des paquets, les indicateurs de route, la distinction entre cycle de vie et notification par objet, la correspondance FIFO, la propriété du callback terminal, MPR, les attentes et les limites de libération. Le fixture original `driver_wdm_power.c`, compilé avec le véritable WDK, utilise les chemins facultatifs `NEVERD_WDM_POWER_FIXTURE` / `NEVERD_WDM_POWER_CFG_FIXTURE`. `DriverWDMPowerTests.cpp` couvre la relocalisation normale/avec CFG actif, Query/Set directs et imbriqués, les fins indépendantes différées, l’ordre S0 avant D0, les instantanés des callbacks à cinq arguments conservés pendant les attentes, les enfants issus de workers, les callbacks null, le refus de query, les valeurs initiales/FIFO indépendantes par PDO et les échecs explicites dus aux données manquantes. `DriverScenarioPublicTests.cpp` ajoute la validation préalable des paquets d’alimentation malformés et une séquence de veille/reprise avec six requêtes de scénario et trois enfants via C API et CLI. Les véritables artefacts manquants sont explicitement ignorés ; les preuves d’exécution restent limitées à Linux et établissent uniquement le sous-ensemble d’alimentation paginable sans ressources documenté.

`KernelUsbIdleTests.cpp` vérifie propriété, D2, emprunt et première cause ; `KernelUsbIdleBridgeTests.cpp` / `KernelUsbIdleReceiptTests.cpp` les IRP réels, annulations, capacité composite et ordre réception/fin ; `DriverUsbIdleScenarioTests.cpp` les entrées/rapports. `DriverWdmUsbIdleTests.cpp` utilise le vrai `driver_wdm_usb_idle.c` via `NEVERD_WDM_USB_IDLE_FIXTURE` / `NEVERD_WDM_USB_IDLE_CFG_FIXTURE` pour idle, D0/D3, annulation, réveil, réarmement/redémarrage, fonctions indépendantes/composites et routes PDO/FDO. `DriverWdmUsbIdlePublicTests.cpp` exécute le [scénario USB](../examples/driver-wdm-usb-idle-scenario.json) en C API/CLI, normal/active-CFG et bases préférées/relocalisées. Absence explicitement ignorée ; preuves Linux uniquement, sans preuve de support USB KMDF.

`KernelFrameworkUsbIdleTests.cpp`, `KernelFrameworkUsbIdleStorageTests.cpp` et `KernelFrameworkUsbIdleBridgeTests.cpp` vérifient stratégie, stockage et ordonnanceur typé. Le vrai `driver_kmdf_usb_idle.c` n’émet aucun IRP idle lui-même. `DriverKMDFUsbIdleTests.cpp` couvre absence de permission, E/S gérées avec D2/D0 différés, StopIdle avant/pendant callback, échec arm, Maximum explicite, réveil et composite. `DriverKMDFUsbIdlePublicTests.cpp` exécute le [scénario KMDF USB](../examples/driver-kmdf-usb-idle-scenario.json) avec `NEVERD_KMDF_USB_IDLE_FIXTURE` / `NEVERD_KMDF_USB_IDLE_CFG_FIXTURE`, C API/CLI, normal/active-CFG et bases préférées/relocalisées. Absence explicitement ignorée ; preuves Linux uniquement. Les tests du modèle vérifient qu’un épuisement des allocations après un armement réussi exécute le vrai rappel de désarmement et annule WAIT_WAKE sans consommer de réponse D2.

`DriverKMDFUsbPoFxTests.cpp` couvre SystemManaged/WithHint initial, deux autorisations, annulation en D0, D2/D0 retardés et acquittement F0 par vrai worker, StopIdle, réveil avant READ, échec arm, retrait et redémarrage. `DriverKMDFUsbPoFxPublicTests.cpp` exécute le [scénario USB PoFx](../examples/driver-kmdf-usb-pofx-scenario.json) via C API/CLI, deux modes, normal/active-CFG et adresses préférée/rebasée. `DriverKMDFUsbIdleTests.cpp` conserve les régressions de transfert et vérifie READ direct après D0Entry. `KernelFrameworkRequestTests.cpp` couvre associations, propriété caller-context, files manuelles/arrêtées et IRQL. L’épuisement mémoire et les deux barrières sont testés dans le pont modèle, pas dans le pilote réel. Artefacts absents ignorés explicitement ; preuves d’exécution Linux seulement. `KernelFrameworkUsbPoFxBridge.RemovalPowerUpFailureAcknowledgesRequiredWithoutReleasingIdleWait` couvre aussi l’échec D0Entry réel en RemovePending : acquittement Required exact et quiescence permettent le nettoyage sans F0/ActiveCondition, sans prétendre gérer tout échec SET_POWER ni la suppression surprise autonome.

`KernelPowerCompletionTests.cpp`, `KernelProviderWaitWakeTests.cpp`, `KernelWdmWakeEventTests.cpp`, `DriverWdmWaitWakeTests.cpp`: Le [scénario WAIT_WAKE natif](../examples/driver-wdm-wait-wake-scenario.json) exécute le vrai fixture WDK `driver_wdm_wait_wake.c` via `NEVERD_WDM_WAIT_WAKE_FIXTURE` / `NEVERD_WDM_WAIT_WAKE_CFG_FIXTURE`. Il couvre émission dans START, arguments, réveil sans D0 implicite, réarmement, annulation, MPR, annulation DPC puis D0 par worker, captures exactes et fournisseurs indépendants. Les preuves normales/active-CFG aux bases préférées/relocalisées restent Linux uniquement ; les fichiers absents sont explicitement ignorés.

`KernelPowerCompletionTests.cpp` couvre APC/DPC, refus atomique de capacité puis reprise, fournisseur seul synchrone/différé avec/sans callback, route retenue et MPR. Le vrai `DriverWdmWaitWakeTests.cpp` vérifie D0 direct depuis l’annulation DPC, Query/Set APC/DPC, IRQL/CR8 inchangés, retour avant exécution PASSIVE et refus de WAIT_WAKE élevé. Le [scénario élevé](../examples/driver-wdm-elevated-power-scenario.json) passe par `DriverWdmWaitWakePublicTests.cpp`, C API/CLI, images normales/active-CFG et bases préférées/relocalisées ; preuves Linux uniquement.

`KernelRemoveLocksTests.cpp` vérifie l’indépendance des identités de verrou et de périphérique, les Tags NULL ou répétés, les tailles retail/DBG exactes, le vidage immédiat et différé, les obligations après un acquire échoué, l’atomicité des erreurs, la capacité et le retrait du stockage. `KernelRemoveLockBridgeTests.cpp` et `DriverWDMRemoveLockTests.cpp` couvrent l’initialisation avant attachement, le stockage opaque dans l’extension, les limites IRQL, la libération après retrait du paquet, la fin du fournisseur après le vidage du verrou, la disponibilité dès la dernière libération avant le retour du callback, les workers en attente et le nettoyage d’un échec AddDevice. Le fixture original `driver_wdm_remove_lock.c`, compilé avec le véritable WDK, existe en variantes retail/DBG et normale/avec CFG actif via les chemins facultatifs `NEVERD_WDM_REMOVE_LOCK_FIXTURE`, `NEVERD_WDM_REMOVE_LOCK_CFG_FIXTURE`, `NEVERD_WDM_REMOVE_LOCK_DBG_FIXTURE` et `NEVERD_WDM_REMOVE_LOCK_DBG_CFG_FIXTURE`. Les tests publics C API/CLI utilisent le schéma PnP existant et conservent des observations distinctes de réception du bus, de fin du bus et de démontage final. Les artefacts absents sont explicitement ignorés ; les preuves d’exécution restent limitées à Linux et n’établissent ni Driver Verifier complet ni le vidage général de requêtes simultanées.

`DriverResourceScenarioTests.cpp` vérifie les faits JSON/natifs explicites, largeurs entières, nombres, chevauchements physiques/de registres, alignement, ID, banques vides et sérialisation. `KernelMMIOTests.cpp`, `KernelMMIOFailureTests.cpp`, `KernelResourceBridgeTests.cpp` et `UnicornMMIOTests.cpp` couvrent propriété des banques/mappages, alias, générations, durée des listes compactes, chronologie du fournisseur, persistance au redémarrage, accès après surprise/alimentation, transactions CPU/API exactes et atomicité des échecs. Le fixture WDK original `driver_wdm_resources.c` utilise `NEVERD_WDM_RESOURCE_FIXTURE`／`NEVERD_WDM_RESOURCE_CFG_FIXTURE`. `DriverWDMResourceTests.cpp` exécute les vrais accesseurs scalaires et REP, le rebasage normal/CFG actif, les alias de sous-plages, les mappages de fin de page, STOP/redémarrage et les accès invalides. C API/CLI refusent les faits invalides avant chargement et exécutent le même scénario de 14 requêtes avec sorties IOCTL persistantes et nombres exacts de map/unmap. Le fichier partagé [driver-register-bank-scenario.json](../examples/driver-register-bank-scenario.json) exige le protocole registres/IOCTL de ce fixture. Les artefacts absents sont explicitement ignorés et les preuves se limitent à Linux ; aucune mémoire physique hôte ni backend général de périphérique n’est exercé.

`DriverDMAScenarioTests.cpp` valide capacités explicites, domaines logiques, limites d’octets/nombre/temps, directions strictes et séparation configuration/observations. `KernelPhysicalMemoryTests.cpp` et `BackendBackingTests.cpp` vérifient les frontières d’allocations partageant une page, les références de maintien, les permissions CPU inchangées, l’exclusion MMIO/réentrance et l’atomicité des échecs de validation sur toute une plage. `KernelRequestMDLTests.cpp` vérifie les alias de descripteurs construits contre les mêmes identités physiques. `KernelDMATests.cpp`, `KernelDMABridgeTests.cpp` et `SchedulerDMATests.cpp` exercent les octets RAM réels, appels de table liés à l’adaptateur, propriété immédiate/FIFO, durées de vie séparées des callbacks/mappages, fragments de pages, directions erronées, contrôle préalable de libération, domaines PDO indépendants et échecs d’époque/alimentation. Le pilote WDK original `driver_wdm_dma.c` utilise `NEVERD_WDM_DMA_FIXTURE` / `NEVERD_WDM_DMA_CFG_FIXTURE`. `DriverWDMDMATests.cpp` et les tests C API/CLI exécutent les vrais pointeurs d’adaptateur, le stockage commun/SG et les événements DMA/interruption configurés séparément. Le fichier partagé [driver-dma-scenario.json](../examples/driver-dma-scenario.json) exige le protocole de cette fixture. Les artefacts absents entraînent un saut explicite ; les preuves Linux ne démontrent ni DMA hôte réel, ni PCI, ni moteur général de périphérique. `pluginsdk/python/tests/test_driver_dma_integration.py` exerce la liaison JSON existante avec gestion de propriété via `NEVERD_TEST_LIBNEVERD`, `NEVERD_TEST_WDM_DMA_FIXTURE` et `NEVERD_TEST_WDM_DMA_CFG_FIXTURE`, notamment les octets, l’ordre des callbacks et les échecs rapportés.

`KernelSEHTests.cpp` vérifie les plans purs de déroulement, l’ordre des portées, la restauration des GPR non volatils, les piles bornées et les métadonnées explicitement non prises en charge. `KernelExceptionTests.cpp` vérifie l’arité API exacte, les statuts sur 32 bits bas, les exceptions typées, les limites IRQL et l’absence de modification de l’état modèle/CPU. Le véritable WDK `/GS-` `driver_wdm_seh.c` utilise les options `NEVERD_WDM_SEH_FIXTURE` / `NEVERD_WDM_SEH_CFG_FIXTURE`. `DriverWDMSEHTests.cpp` exécute des images normales, CFG actif et rebasées avec levées directes ou depuis une fonction auxiliaire, handlers imbriqués, nouvelles levées, filtres réels, finally pendant le déroulement, ordre de recherche, enregistrements stables, continuation des défauts CPU pris en charge et restauration complète du CPU. Les filtres imbriqués et les finally en collision utilisent des piles logiques liées ; les autres défauts CPU restent explicitement rejetés. L’API C/CLI exécute [driver-seh-scenario.json](../examples/driver-seh-scenario.json) et vérifie les résultats API null avec les véritables messages du handler invité. `pluginsdk/python/tests/test_driver_seh_integration.py` utilise `NEVERD_TEST_LIBNEVERD`, `NEVERD_TEST_WDM_SEH_FIXTURE` et `NEVERD_TEST_WDM_SEH_CFG_FIXTURE`. Les images externes absentes sont explicitement ignorées ; les preuves restent limitées à Linux et n’établissent pas la prise en charge des tampons utilisateur ni du SEH général.

`KernelDMAChannelTests.cpp`, `KernelDMAChannelBridgeTests.cpp` et les tests partagés `SchedulerDMATests.cpp` vérifient la FIFO d’allocations mixtes, les largeurs de retour des callbacks, les prévalidations pures d’admission/libération, la réutilisation des registres, les fragments de pages contigus, le vidage de l’opération entière, les captures CurrentIrp et les durées de vie paquet/MDL/périphérique. Le code original `driver_wdm_dma_channel.c`, compilé avec le véritable WDK, utilise les options `NEVERD_WDM_DMA_CHANNEL_FIXTURE` / `NEVERD_WDM_DMA_CHANNEL_CFG_FIXTURE`. `DriverWDMDMAChannelTests.cpp` exécute des pilotes normaux, avec CFG actif et rebasés, avec de vrais appels MapTransfer et FlushAdapterBuffers, un quota commun tampons/SG/canaux, des transactions explicites, un achèvement IRQ/DPC, des opérations successives, deux PDO et des cas d’échec. L’API C/CLI exécute les sept requêtes de [driver-dma-channel-scenario.json](../examples/driver-dma-channel-scenario.json), dont une transaction unique couvrant les deux fragments mappés. `pluginsdk/python/tests/test_driver_dma_channel_integration.py` utilise `NEVERD_TEST_LIBNEVERD`, `NEVERD_TEST_WDM_DMA_CHANNEL_FIXTURE` et `NEVERD_TEST_WDM_DMA_CHANNEL_CFG_FIXTURE` pour la même interface JSON publique. Les artefacts absents sont explicitement ignorés ; les preuves Linux n’établissent pas la prise en charge des contrôleurs DMA système ni de formes arbitraires de mappage/vidage HAL.

`DriverInterruptScenarioTests.cpp` couvre les descripteurs bruts/traduits explicites, les affectations mixtes ou uniquement d’interruptions, la validation stricte des champs/nombres d’événements, l’identité source et les observations BOOLEAN indépendantes. `KernelInterruptsTests.cpp`, `KernelInterruptBridgeTests.cpp` et `SchedulerInterruptTests.cpp` couvrent la correspondance exacte des tuples exclusifs, les jetons opaques, la capture de génération/connexion, la durée des événements, les seuls champs Ex sélectionnés, le verrou commun et la restauration IRQL, la propriété des callbacks, la priorité ISR à échéance identique et les échecs de capacité sans mutation. `KernelFrameworkRequestTests.cpp` vérifie les prévisions pures d’annulation et la capacité des jetons par lot, sans publier d’appels ni consommer de références. Le fixture original compilé avec le vrai WDK `driver_wdm_interrupts.c` utilise `NEVERD_WDM_INTERRUPT_FIXTURE` / `NEVERD_WDM_INTERRUPT_CFG_FIXTURE`. `DriverWDMInterruptTests.cpp` teste le rebasage normal/CFG actif, l’ancienne ABI à onze arguments, les versions Ex 1/2/4, l’achèvement réel ISR→DPC, FALSE dans AL, synchronisation/verrous manuels, PDO indépendants, générations au redémarrage et faits matériels invalides. Les tests C API/CLI refusent les déclarations invalides avant chargement et exécutent les sept requêtes de [driver-interrupt-scenario.json](../examples/driver-interrupt-scenario.json), en vérifiant les octets de l’IOCTL en attente et les observations distinctes de livraison. Les images absentes sont explicitement ignorées ; les preuves restent limitées à Linux et n’établissent ni interruptions partagées/de niveau/MSI ni préemption d’instruction.

`DriverGuardTests.cpp` et quatre variantes originales de `driver_guard.c` couvrent CFG actif/inactif, le changement de base de chargement, l’ABI check/dispatch et les cibles malformées. `KernelFrameworkTests.cpp`, `KernelFrameworkControlTests.cpp`, `KernelFrameworkQueueTests.cpp` et `KernelFrameworkRequestTests.cpp` couvrent les liaisons, la création transactionnelle des périphériques, le routage des files, les longueurs logiques des tampons ainsi que l’ordre de nettoyage et les durées de vie des IRP et des contextes. Les fichiers originaux `driver_kmdf_lifecycle.c` et `driver_kmdf_control.c` se compilent facultativement avec les véritables en-têtes WDK 1.33 et se lient via la bibliothèque réelle `FxDriverEntry`. Définissez les chemins du cache CMake `NEVERD_KMDF_FIXTURE` / `NEVERD_KMDF_CFG_FIXTURE` pour les images de cycle de vie et `NEVERD_KMDF_CONTROL_FIXTURE` / `NEVERD_KMDF_CONTROL_CFG_FIXTURE` pour les images de périphérique de contrôle normales et avec CFG actif. Les artefacts externes manquants sont explicitement ignorés. `DriverKMDFLifecycleTests.cpp`, `DriverKMDFControlTests.cpp` et les cas C API/CLI de `DriverScenarioPublicTests.cpp` couvrent les callbacks réels, les E/S tamponnées et directes, l’achèvement différé par éléments de travail, les statuts d’échec, le déchargement et l’exécution CFG après changement de base. Les preuves restent limitées à Linux et n’établissent pas une prise en charge complète de KMDF ni de PnP ou de la gestion de l’alimentation.

Les tests de l’ancienne API d’annulation maintiennent la continuation de l’API pendant annulation, nettoyage imbriqué et destruction finale ; Ex conserve son retour d’annulation sans callback pour une requête déjà annulée. `KernelFrameworkRequestAccessorTests.cpp` et `KernelRequestMDLTests.cpp` vérifient Information partagé sur 64 bits, validation de longueur à l’achèvement, identité file/IRP d’origine, handles fichier WDF NULL, résultats sur handle conservé, cache MDL tamponné et ByteCount de première direction, identité directe et mappage différé, invalidation finale et refus de contournement WDM. Les modes L, M, D et C du fixture de contrôle réel exécutent ces chemins dans les images normales/CFG actif : ancienne API d’annulation, MDL/informations tamponnés, MDL READ/WRITE directs et accès après achèvement.

Les tests d’annulation couvrent les échéances virtuelles réservées aux transferts et les champs de rapport, l’achèvement prioritaire, les requêtes déjà annulées, les résultats du marquage/retrait, le droit d’achever selon la mise en file ou la livraison, les attentes et les références internes. Les tests du scheduler vérifient séparément l’ordre DPC/annulation/travail, la capacité, la séparation des identités et la suspension/reprise. L’annulation WDM reste une erreur explicite du modèle.


## Organisation des tests

Les [tests de l’inspecteur d’objets](object-inspector.md#qualification) vérifient les coordonnées sur disque, l’exportation de copies vérifiées et la concordance entre la CLI, l’API C, le processus de travail et Qt.

`findAndEditInWorkbench` vérifie la recherche d’un champ, sa modification sur place et l’annulation de la saisie. `rightClickEditsThePointedRow` vérifie que la modification porte sur la ligne visée par le clic droit. `objectInspectorRestoresTheCurrentProject` vérifie la restauration de l’inspecteur avant et pendant l’ouverture d’un fichier. `objectInspectorFollowsScriptReplacement` vérifie que la vue s’actualise au changement de script et se vide à sa fermeture.

`add_neverd_unittest` crée un exécutable GoogleTest et attribue à chaque cas
découvert un label CTest identique au nom de cette cible.

| Zone source | Cible et label CTest | Couverture |
|-------------|----------------------|------------|
| `unittests/TestProcessTests.cpp` | `NeverDTestProcessTests` | Invocation de sous-processus multiplateforme, quoting, redirections et codes de sortie |
| `unittests/libc` | `NeverDLibCTests` | Noms libc connus et classification |
| `unittests/safety` | `NeverDSafetyTests`, `NeverDSafetyIntegrationTests` | Catalogue de puits, priorité d’identité, préfiltre d’arguments, chasse de débordement de copie, audit de durée de vie du tas et matrice obligatoire de six cellules PE/ELF/Mach-O × x86-64/AArch64 |
| `unittests/loader` | `NeverDRawISATests` | Fichiers binaires : identification du jeu d'instructions à partir des octets (données, code propre du test, code décalé de deux octets, encodages 32 et 64 bits par famille, fichiers commençant par des zéros) et table de vecteurs Cortex-M. `scripts/validate_isa_model.py --engine build/bin/libneverd.so` vérifie le modèle sur 180 programmes et bibliothèques réels qu'il n'a jamais vus, téléchargés par hachage ; il demande le réseau et ne fait pas partie de CTest |
| `unittests/loader/CortexMLoadTests.cpp` | `NeverDCortexMLoadTests` | Images Cortex-M : les attributs de construction d'une image ELF de profil M rendent chaque instruction Thumb ; un fichier binaire qui commence par une table de vecteurs se charge sans option, placé là où tombent les chaînes et les cibles d'appel que nomment ses propres adresses, chaque gestionnaire nommé et les adresses de code de ses littéraux et tables proposées à la découverte de fonctions |
| `unittests/loader/PEDispatchTableTests.cpp` | `NeverDPEDispatchTableTests` | Tables par lesquelles saute le code i386 non optimisé : un chargement du cas dans un registre par lequel l'instruction suivante saute, indexé ou à travers une base de table ajoutée, marque les entrées comme cas d'un aiguillage, si bien qu'aucune ne devient une fonction |
| `unittests/lift` | `NeverDLiftTests` | Formes LowIR decoder/lifter, étapes IR, loaders, relocations, fixtures de format, décompilation et patch représentatif |
| `unittests/lift/core/MedConstantDivisionTests.cpp` | `NeverDMedConstantDivisionTests` | Divisions par des constantes : la preuve qu'une multiplication par un inverse, avec ses décalages et ses corrections de signe, est le quotient ou le reste de C pour tout dividende, vérifiée sur les séquences de LLVM pour chaque diviseur de 8 et 16 bits et par recherche exhaustive sur les constantes presque justes, ainsi que les formes MedIR du code x86-64 et RISC-V qu'elle réécrit ou doit laisser telles quelles |
| La plupart de `unittests/semantic` | `NeverDSemanticTests` | Sémantique différentielle des instructions, ABI, contrôle, expressions C et lift/recompile |
| `unittests/evm` | `NeverDEVMOpcodeTests`, `NeverDEVMBytecodeTests`, `NeverDEVMLoaderTests`, `NeverDEVMABITests`, `NeverDEVMAnalyzerTests`, `NeverDEVMDecoderPropertyTests`, `NeverDEVMProxyTests`, `NeverDEVMCallTests`, `NeverDEVMSemanticTests`, `NeverDEVMEmitterTests`, `NeverDEVMIntegrationTests` | Metadata hardfork, normalisation, ambiguïtés ABI/signature, CFG/SSA/récupération, frontières decoder exhaustives et inputs hostiles, faits proxy/call, sémantique interpréteur, différentiels LLVM/C/Solidity et API publique |
| `unittests/sbf` | `NeverDSBFMetadataTests`, `NeverDSBFProgramImageTests`, `NeverDSBFLoaderTests`, `NeverDSBFAnalyzerTests`, `NeverDSBFVerifierTests`, `NeverDSBFISAConformanceTests`, `NeverDSBFAgaveConformanceTests`, `NeverDSBFSemanticTests`, `NeverDSBFEmitterTests`, `NeverDSBFLLVMEmitterTests`, `NeverDSBFLLVMDifferentialTests`, `NeverDSBFSourceDifferentialTests`, `NeverDSBFMalformedCorpusTests`, `NeverDSBFUpstreamConformanceTests`, `NeverDSBFExternalOracleTests`, `NeverDSBFSolanaModelTests`, `NeverDSBFIntegrationTests` | Métadonnées v0-v4 et dispositions ELF, comportement strict du verifier/loader, 23 artefacts ELF épinglés, oracle officiel indépendant, disponibilité exhaustive des opcodes, entrées hostiles, CFG/récupération et différences exécutées LLVM/C/Rust |
| `PatchFullSubstRTTests.cpp` | `NeverDPatchFullTests` | Équivalence réécriture/obfuscation sur quatre ISA et trois formats objet |
| Fichiers de transformation ciblés dans `unittests/semantic` | `NeverDSwitchXformTests`, `NeverDIndCallXformTests`, `NeverDCFGLoopXformTests`, `NeverDTwoTableXformTests`, `NeverDAvxUpperXformTests` | Sondes rapides à relier séparées du gros binaire sémantique |
| `unittests/corpus` (sous-module) | `NeverDWindowsEHCorpusTests`, `NeverDRustEHCorpusTests`, `NeverDGoEHCorpusTests`, `NeverDCxxItaniumEHCorpusTests`, `NeverDObjCEHCorpusTests`, `NeverDAdaDEHCorpusTests` | Métadonnées d’exceptions et d’exécution lues dans 545 binaires réels épinglés, chacun accompagné d’un manifeste énonçant les planchers que sa récupération doit franchir |

Les références d’enregistrement sont
[`unittests/CMakeLists.txt`](../../unittests/CMakeLists.txt),
[`unittests/lift/CMakeLists.txt`](../../unittests/lift/CMakeLists.txt) et
[`unittests/semantic/CMakeLists.txt`](../../unittests/semantic/CMakeLists.txt),
[`unittests/evm/CMakeLists.txt`](../../unittests/evm/CMakeLists.txt) et
[`unittests/sbf/CMakeLists.txt`](../../unittests/sbf/CMakeLists.txt) et
[`unittests/safety/CMakeLists.txt`](../../unittests/safety/CMakeLists.txt).

### Le corpus binaire épinglé

Chaque autre suite construit ce qu’elle teste ; le corpus, non : c’est un
sous-module de binaires produits par de vraies chaînes d’outils, sur des hôtes
et pour des cibles que ce dépôt ne peut pas atteindre. Chacun est épinglé par
empreinte, et le manifeste voisin énonce les planchers que sa récupération doit
franchir. C’est le seul endroit où une affirmation sur ce que NeverD lit dans,
disons, un objet partagé `armv7` compilé en `-O2` et dépouillé trouve une
réponse plutôt qu’un débat.

Les suites ne sont construites que si l’étape de configuration a reçu l’ordre
de les chercher : ce drapeau est donc tout ce qui les maintient sous test.

```bash
cmake -S . -B build-corpus -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON \
  -DNEVERD_ENABLE_BINARY_CORPUS_TESTS=ON
cmake --build build-corpus --target check-neverd-corpus --parallel 4
```

`check-neverd-corpus` exécute toutes les lignes ;
`check-neverd-windows-eh-corpus`, `check-neverd-rust-eh-corpus`,
`check-neverd-go-eh-corpus`, `check-neverd-cxx-itanium-eh-corpus`,
`check-neverd-objc-eh-corpus` et `check-neverd-ada-d-eh-corpus` en exécutent une chacune. Les trois hôtes de CI
configurent avec le drapeau et passent les six lignes : les octets sont
identiques partout, mais ce qui les lit ne l’est pas, et un passage du corpus
sur un hôte ne prouve rien sur les deux autres.
`scripts/audit_ci_test_inventory.py` refuse un inventaire auquel manque l’un des
six labels, car une compilation qui a cessé sans bruit de lire le corpus est
une régression qu’aucun test ne peut attraper — le test est justement ce qui a
disparu.

L’audit live des opcodes EVM s’exécute ainsi :

```bash
python3 scripts/audit_evm_opcode_metadata.py
```

En local comme en CI, le chemin standard impose
`git fetch --depth=1 --force` sur l’URL officielle
`https://github.com/ethereum/go-ethereum.git` et ne teste que le SHA exact
fraîchement obtenu depuis le `HEAD` distant de la branche par défaut, dans un
worktree detached. Chaque exécution emploie un dépôt bare privé, temporaire et au nom imprévisible,
conserve l’authority ref du fetch et son SHA exact pendant la vie du worktree
detached, puis détruit les deux. Il n’existe ni dépôt Git persistant partagé ni
cache. `local_docs`, un checkout existant et un submodule ne sont jamais des
chemins d’audit, car un pin de submodule serait précisément périmé au moment de
détecter une dérive live.

Chaque commande Git efface d’abord tous les `GIT_*` hérités, dont
`GIT_CONFIG_*`, puis n’installe que les valeurs auditées. `GIT_CONFIG_NOSYSTEM`
et `GIT_CONFIG_GLOBAL` désactivent les configurations système/globale ;
`GIT_ATTR_NOSYSTEM` et `core.attributesFile` au niveau commande désactivent les
attributs système/globaux, tandis que `core.hooksPath` désactive les hooks. Une
configuration inattendue du dépôt privé, des grafts,
`objects/info/alternates` ou `refs/replace` font échouer la validation ;
`GIT_NO_REPLACE_OBJECTS` désactive le replacement lookup.

La sonde reflète tous
les booléens exportés de `params.Rules`, appelle
`LookupInstructionSet(params.Rules)` et parcourt les 256 slots.
`EVMUpstreamOpcodePolicy.def` possède alias et exclusions typées historiques/EOF
non planifiées ; `EVMUpstreamSemanticsPolicy.def` possède l’inventaire Rules
fermé, les mappings de forks, les exceptions base-stack et les familles
dynamic-immediate.

CI n’exécute cet audit live que pour les push vers `dev`, les pull requests, le
déclenchement manuel et le planning quotidien. La sonde Go appelle l’API publique
`LookupInstructionSet(params.Rules)` pour chaque fork mappé.
La CLI publique n’expose que `--manifest-output` ; le manifest fermé utilise
`schema 3` et ne permet pas de choisir source, ref, checkout ou toolchain.
`EVMUpstreamOpcodePolicy.def` porte les alias de noms et exclusions historiques/
EOF non planifiées revues ; l’orthogonal `EVMUpstreamSemanticsPolicy.def` porte
les règles de fork et exceptions de sémantique de pile. Le manifest fermé vérifie
la révision exacte, l’activation, byte/name, `base_min_stack` et
`net_stack_delta`, et rejette les champs, forks, noms ou bytes inconnus ou
dupliqués. L’allocation dépend uniquement de `operation.undefined` ; `HasCost`
n’est qu’un contrôle croisé du coût puisqu’il vaut aussi false pour une opération
définie de coût nul. Chaque slot `defined && !HasCost` doit correspondre
exactement à `EVM_GETH_ACTIVE_WITHOUT_COST` depuis son fork déclaré. Un slot
undefined avec coût, un slot defined non revu ou la perte du marqueur provoquent
un échec fermé. Les déclarations manquantes, hors plage ou non consommées
syntaxiquement échouent aussi : chaque `.def parser` rejette une policy
`partial`. Un échec CI publie révision exacte, manifest et journal comme
artifact. Le parser et les diagnostics ont une couverture unitaire Python indépendante :

`EVMUpstreamSemanticsPolicy.def` attribue chaque champ booléen exporté de
`params.Rules` à un unique `EVM_GETH_RULE_FIELD` : `MappedForkSelector`,
`NoOpcodeAllocation` ou `ExcludedSelectorExpectedError`. Le probe active chaque
champ isolément via `LookupInstructionSet` : les deux premières catégories
exigent nil error, la troisième error, et toute empreinte opcode/stack complète
des 256 slots doit égaler `ExpectedFork`. `IsEIP155`, `IsEIP2929`, `IsEIP4762`
et `IsPetersburg` sont les champs sans allocation donnant Frontier ; `IsUBT`
doit échouer et donner Cancun.

`EVMUpstreamSemanticsPolicy.def` déclare les familles dynamiques EIP-8024, les
types d’opération et les deltas de pile valides ;
`EVMEIP8024Immediates.def` possède séparément le decode des immediates et classe
les 256 bytes single/pair. Avec `go -overlay`, l’audit obtient les vrais handlers
privés `operation.execute` et parcourt les `canonical fork jump tables` ainsi
que les `mainnet active/scheduled jump tables`, table par table. Une famille
`inactive` est consignée, une famille `partial` est rejetée. Chaque table active
teste `DUPN`, `SWAPN` et `EXCHANGE` sur tous les immediates (`3x256`) et les
`3 missing-operand cases`, face aux mêmes sources déclaratives.

`EVM_HARDFORK_LATEST` a une seule cible canonique. Le
`EVMUpstreamForkAliases.def` fermé mappe Prague→Pectra, Osaka et BPO1–BPO5→Fusaka,
et Paris/Shanghai/Cancun/Amsterdam/Bogota vers eux-mêmes ; tout nom inconnu
échoue fermé. Un `audit_unix_time` consigné pilote
`MainnetChainConfig.LatestFork(time)` (doit égaler NeverD latest) et le contrôle
alias/probe de `LatestFork(max uint64)` ; les deux instruction sets sont
intégralement comparés. Le manifest fixe `authority=official-fresh-fetch`, URL
officielle, `HEAD` demandé et SHA. Le probe emploie `GOTOOLCHAIN=local`.

La sonde Go et le contrôleur Python imposent des
`input/collection/string hard limits` ; toute entrée, collection ou chaîne
surdimensionnée échoue de façon fermée. Pour `bounded diagnostic output`, un
affichage trop long inclut le `digest` complet et un
`explicit truncated marker`. Sortie bornée et échéance commune s’appliquent à
chaque enfant ; un dépassement tue tout le `process group`/process tree et draine
les pipes.

Le reçu schema 3 actuel consigne `schema_version=3`,
`audit_unix_time=1787534659`, `authority=official-fresh-fetch`,
`remote=https://github.com/ethereum/go-ethereum.git`, `ref=HEAD`, la révision
`02b73d4ea7181464175e0a6cbecc0a3a2655a562`, `Go 1.24.0` local,
`stack_limit=1024` et `diagnostics=[]`. Il couvre `21 fork tables` et
`20 Rules probes` avec `15 mapped/4 no-op/1 expected-error`. Les deux entrées
`mainnet active/scheduled` indiquent `upstream BPO2`, mappé de façon fermée vers
`NeverD Fusaka`. Sur `23 table targets`, seuls `Amsterdam/Bogota` sont actifs :
`1536 candidate executions` et `6 missing-operand cases`. Les
`three handler symbols` concordent sur les deux cibles actives. L’audit Python
passe `67/67`, tout comme `C++ Opcode 10/10`. Le run macOS réel a réussi sous
`sandbox-exec`, le `go run` final hors ligne ; Linux exige `bubblewrap`.

Toutes les étapes Go — `go env`, `go mod init`, `go mod edit`, `go mod tidy`,
`go mod download` et `go run` — passent par le sandbox filesystem
`capability-root`. Il ne lit que le probe privé, geth fraîchement récupéré, le
`resolved GOROOT` validé et les racines runtime système exactes nécessaires, et
n’écrit que dans les racines d’environnement isolées. Le réseau n’est accordé
qu’aux étapes de dépendances nécessaires ; le run final reste hors ligne. Les
tests exigent le refus des sentinels du `host HOME/workspace` et l’absence de
leur contenu dans les sorties. Linux teste la même politique `bubblewrap` sans
`/` broad bind.

```bash
python3 -m unittest -v scripts.tests.test_audit_evm_opcode_metadata
```

Les onze cibles de test EVM actuellement enregistrées par CMake sont :

```text
NeverDEVMOpcodeTests
NeverDEVMBytecodeTests
NeverDEVMLoaderTests
NeverDEVMABITests
NeverDEVMAnalyzerTests
NeverDEVMDecoderPropertyTests
NeverDEVMProxyTests
NeverDEVMCallTests
NeverDEVMSemanticTests
NeverDEVMEmitterTests
NeverDEVMIntegrationTests
```

`NeverDEVMDecoderPropertyTests` épuise tous les inputs de deux octets à chaque
fork modifiant le decoder, compare le décodage complet et les frontières
`JUMPDEST` exactes, puis soumet à tous les forks des inputs hostiles déterministes
de longueur bornée.

Pour une modification du contrôle de flux EVM, exécutez d’abord le contrat de
point fixe et de domaine des hauteurs :

```bash
cmake --build build --target NeverDEVMAnalyzerTests --parallel 4
build/bin/NeverDEVMAnalyzerTests \
  --gtest_filter='EVMAnalyzer.StackHeightDomain*:EVMAnalyzer.WholeProgram*'
```

Ces cas couvrent les retours internes entre blocs, les fusions finies à plusieurs
cibles, la convergence, l’ordre déterministe des arêtes, les lanes de pile
complète sensibles au chemin, la conservation des corrélations, les sauts
inconnus, les cibles exactement invalides, les budgets fail-loud et les fautes
strictes/relâchées. `MayReachable` ne garde qu’un candidat de CFG et ne produit
pas de fait certain. Exécutez ensuite les onze cibles EVM et l’audit live upstream.

Pour les modifications de dataflow MedIR/HighIR, exécutez aussi les contrats de
phi constant, selector, opérande typé, graphe mal formé et chaîne profonde :

```bash
build/bin/NeverDEVMAnalyzerTests \
  --gtest_filter='EVMAnalyzer.MediumIR*:EVMAnalyzer.HighIR*:EVMAnalyzer.*Selector*:EVMAnalyzer.*MedIR*:EVMAnalyzer.RecoversStorageAndEventFactsFromTypedOperands:EVMAnalyzer.RecoversComputedCalldataArgumentOffset:EVMAnalyzer.*Return*:EVMAnalyzer.*Receive*'
```

Ces cas prouvent les phi cycliques égaux et contradictoires, les expressions de
selector non adjacentes et inter-blocs, les deux ordres d’opérandes d’égalité,
les contrôles exacts de largeur ABI, les opérandes typés storage/event/calldata,
le traitement déterministe d’un MedIR mal formé et un parcours itératif de
16 384 valeurs productrices.

## Production des fixtures

### Fixtures de lift et de format

`unittests/lift/CMakeLists.txt` compile les sources C et assembleur vers
plusieurs cibles pendant le build. Les triples Clang produisent des objets ELF
x86-64, i386, AArch64 et ARM32, des objets et images liées PE/COFF, ainsi que des
objets Mach-O i386 PIC/non-PIC. Avec LLD, certains objets sont aussi liés en
exécutables pour les tests de patch. `NeverDLiftTests` dépend de la cible
`lift-test-objects` ; une compilation normale de ce binaire rafraîchit donc les
fixtures générées.

La plupart des tests lift utilisent `NeverDLiftFixture.h` pour invoquer le CLI
`neverd` construit et inspecter LowIR, MedIR, HighIR, LLVM IR, le C généré ou un
binaire réécrit. La variable d’environnement `NEVERD` peut remplacer le chemin
du CLI lors d’une expérience manuelle ciblée ; les exécutions CTest ordinaires
utilisent l’exécutable intégré par CMake.

### Fixtures de sûreté mémoire

`unittests/safety/fixtures/binaries` contient des images PE, ELF et Mach-O
versionnées pour x86-64 et AArch64, accompagnées du PDB ou du dSYM que fournit
chaque format et d’un MAP d’éditeur de liens pour chaque image. Le MAP est ce
qu’une compilation dépouillée livre encore, aussi chaque cellule est-elle
également analysée en nommant le MAP explicitement, ce qui fige ce qu’un
résultat a le droit d’affirmer lorsqu’il ne reste ni types ni lignes source.
`NeverDSafetyIntegrationTests` exécute les six cellules sur chaque hôte ; la
configuration échoue si une image ou un fichier compagnon requis manque, et la
suite n’a aucun chemin de contournement lié à la chaîne d’outils de l’hôte.

Les binaires équivalents proviennent d’un seul fichier source. Reconstruisez la
fixture smoke native de l’hôte avec `make`, ou régénérez la matrice complète
versionnée avec :

```bash
make -C unittests/safety/fixtures matrix
```

La recette de la matrice exige les cibles croisées Linux et Windows de Clang,
les outils COFF de LLD, les deux architectures Darwin et `dsymutil`. Ses chemins
de débogage sont remappés et l’enregistrement de la ligne de commande CodeView
est désactivé, afin que les compagnons versionnés ne capturent pas le chemin
absolu de l’espace de travail d’un développeur.

### Reconstruction des exceptions Windows

Les modifications des exceptions Windows fondées sur des tables exigent à la
fois des tests de représentation et un test de patch sur un PE lié. Le filtre
de lift ciblé couvre le modèle normalisé unwind/SEH/C++, les entrées corrompues,
les arêtes exceptionnelles du CFG, HighIR, la génération LLVM WinEH, le
remplacement du répertoire d’exceptions et la reconstruction Guard CF/EH
continuation :

```bash
cmake --build build --target NeverDLiftTests --parallel 4
build/bin/NeverDLiftTests \
  --gtest_filter='COFFException*:*PatchCOFF_X64.ReconstructsGuardedSEHAndContinuationTable:*PatchCOFF_X64.ReconstructsNativeFH3StateGraph:*PatchCOFF_X64.RejectsInteriorExceptionDirectoryPadding:*PatchCOFF_X64.RebuildsSortedExceptionDirectoryInAppendedSection'
```

La fixture assembleur x64 protégée nécessite la cible Windows de Clang et
`lld-link` ; son édition de liens CMake utilise `/guard:cf` et `/guard:ehcont`.
Un skip dû à l’absence du cross-linker ne prouve pas le chemin final-image. Un
test d’intégration réussi démontre que le PE réécrit peut être rechargé et que
ses tables runtime-function, unwind, load-config, Guard CF et Guard EH
continuation restent triées, présentes dans le fichier et limitées à des cibles
exécutables.

La fixture FH3 liée couvre séparément la fermeture C++ native : tables d’état
fixes, annotations HighC, conservation de la personality, cibles catch générées
et graphe IP-to-state rechargé.

Voir [Reconstruction des exceptions Windows](windows-exception-reconstruction.md)
pour la matrice de support analyse/native et le contrat de patch fail-closed.

### Modèles d'exceptions par langage

Tout ce qui n'est pas le modèle tabulaire Windows tient dans une cible ciblée.
`NeverDLanguageEHTests` couvre la chaîne de frames DWARF, la zone de données
spécifique au langage d'Itanium, ARM EHABI, le compact unwind de Darwin, les
métadonnées de frame du runtime Go, la machinerie de panique de Rust et les
trois runtimes Objective-C :

```bash
cmake --build build --target NeverDLanguageEHTests --parallel 4
build/bin/NeverDLanguageEHTests --gtest_filter='ObjC*'
```

Les tables de cette suite sont assemblées octet par octet plutôt que compilées,
car la plupart des combinaisons visées ne sont émises conjointement par aucune
chaîne d'outils. Objective-C en est le cas le plus net : les trois runtimes
émettent une LSDA Itanium et ne diffèrent que par le contenu d'un emplacement de
la table de types — et cette différence est totale, non graduelle. L'emplacement
d'Apple adresse un `objc_typeinfo` dont les deux premiers champs imitent
délibérément `std::type_info` ; celui d'Objective-C++ de GNUstep adresse une
véritable sous-classe de `std::type_info` ; et celui du runtime GNU n'est même
pas un pointeur, mais la chaîne du nom de classe elle-même. Appliquer la
convention d'un runtime à la table d'un autre n'échoue pas : cela rapporte un
nom de classe lu au milieu d'autre chose. C'est pourquoi le runtime est établi à
partir de la personality de la frame avant qu'un seul emplacement ne soit lu.

La même suite fige deux distinctions faciles à confondre et fausses une fois
confondues. `@catch(id)` et `@catch(...)` sont des gestionnaires différents — le
premier prend n'importe quel objet Objective-C et laisse une exception étrangère
poursuivre sa route — et chaque runtime les écrit différemment ; un décodeur qui
rapporte les deux comme un catch-all pose un gestionnaire sur des exceptions qui
seraient en fait passées à côté. Et une table de sites d'appel setjmp/longjmp
indexe des sites d'appel et non des adresses : un lecteur qui ne reconnaît pas
l'une des personalities SJLJ n'échoue pas, il invente des plages protégées et
des landing pads que le programme n'a jamais nommés.

Reconnaître cette forme n'est pas la refuser. Une entrée SJLJ est une paire de
valeurs ULEB128 — un sélecteur de dispatch et un décalage d'action — et ce
décalage y signifie exactement ce qu'il signifie dans la forme adressée : la
chaîne d'actions, les types rattrapés et les spécifications d'exception se
lisent donc tous dans une table qui ne nomme aucun code. Seule la région que
garde chaque entrée reste inconnue, car ce sont les écritures que la fonction
fait elle-même dans son emplacement de call-site qui l'énoncent, et non quoi
que ce soit dans la table. La suite fixe aussi l'octet auquel il ne faut pas se
fier ici : GCC écrit `DW_EH_PE_uleb128` comme encodage de call-site et LLVM
écrit `DW_EH_PE_udata4`, tous deux émettent ensuite de l'ULEB128 quoi qu'il
arrive, et aucune personality ne le lit jamais — un décodeur ne le doit donc
pas non plus.

L'identité de la personality est fixée en même temps, car c'est elle qui décide
comment se lit chacune des tables ci-dessus. GNAT nomme sa routine des trois
façons dont GCC nomme celle de chaque frontal — `_v0`, `_sj0`, `_seh0` — et,
sous Windows, enregistre un symbole tout en renvoyant vers un autre : les
quatre graphies doivent donc aboutir à Ada. D en est l'image inversée : trois
compilateurs, trois noms pour une seule routine, un seul jeu de tables derrière
eux.

### Allers-retours différentiels Unicorn

La fixture sémantique teste le comportement plutôt que la forme textuelle :

1. Écrire un petit cas C/assembleur ou construire du LLVM IR.
2. Le compiler avec Clang/LLVM pour la cible demandée.
3. Exécuter le code machine original dans Unicorn et capturer le retour attendu ou un autre état défini par la fixture.
4. Le charger et le lifter dans NeverD, émettre LLVM IR puis recompiler le résultat en code machine.
5. Exécuter le code régénéré avec les mêmes ABI, entrées, disposition mémoire et modèle CPU.
6. Comparer les résultats observables.

L’implémentation principale est
[`SemanticRoundTripFixture.h`](../../unittests/semantic/SemanticRoundTripFixture.h).
La fixture patch-full utilise `Codegen::compileForRewrite`, le même backend de
réécriture que les opérations patch, puis compare le code de référence et
transformé sur toute la grille ISA/format 4×3.

Un échec sémantique déterministe de NeverD doit faire échouer le test. Réservez
les skips aux frontières explicites de capacité externe et lisez leur raison :
un résumé vert sans cross-linker ne prouve pas que le parcours du format a été
exécuté.

### Backends différentiels EVM

Les tests interpréteur fournissent un oracle déterministe 256 bits. La suite
emitter compile et exécute LLVM, abaisse C23 avec Clang vers le même host harness
et, si `solc`, `anvil`, `cast` et `jq` sont présents, déploie le Solidity généré
localement. Elle compare status, storage et compteurs de trace. Un corpus raw
séparé exécute ALU pré-Fusaka, copies calldata/memory, `MCOPY` superposé, Keccak
et return data dans l’EVM native d’Anvil.

Les tests Low/Med préservent les execution lanes whole-stack sensibles au chemin
et l’identité de lane des phi ; l’épuisement d’un budget, notamment
`MaxAbstractInstructionTransfers`, est une erreur dure. Strict ne rejette un
opcode inconnu ou inactif que sur une lane prouvée `Reachable`, tandis que
`MayReachable` ne produit aucun fait certain. Les parcours selector, receive et
fallback de HighIR sont contraints à la racine et à un terminal réussi. Un
selector partagé n’est pas une preuve indépendante de standard : une
`KnownFunctionVariantInfo` propre au standard et une forme de retour exacte
commune à tous les terminaux réussis sont nécessaires pour choisir variante et
liste de retours.

L’interpréteur effectue le preflight typé de la pile avant tout effet propre à
l’opcode. `EVMForkSemantics.def` définit l’octet `0x44` comme `DIFFICULTY` avant
Paris et `PREVRANDAO` à partir de Paris. `REVERT`, faults, step limit et
épuisement des ressources restaurent l’état transactionnel. Un échec d’allocation
est `ExecutionFaultKind::ResourceExhausted` ; si le snapshot d’entrée lui-même
ne peut être créé, `HasPersistentStateSnapshot` vaut false et aucun commit n’est
possible.

### Régressions des frontières publiques et budgets EVM

Les tests d’API publique altèrent séparément les
`Code`/`Fork`/`Instructions`/`JumpDestinations` canoniques et chaque table,
range, ID, lane ou référence d’arête LowIR. `execute` doit renvoyer
`llvm::Error` avant le lookup d’instruction ; `lowerToMedIR` doit rejeter tout
LowIR mal formé ou hors budget avant indexation ou allocation proportionnelle à
l’entrée. Pour `lowerToMedIR`, les tests imposent validation des options,
ressources et structure avant un `canonical decode replay` champ par champ et
avant `lowerCanonicalLowToMedIR`. La récupération HighIR publique replay-vérifie
les LowIR/MedIR externes ; seul `analyze` utilise `lowerCanonicalLowToMedIR` et
`recoverCanonicalHighIR` sur son IR canonique sans replay récursif ou dupliqué,
mais avec tous les HighIR option/resource budgets. L’interpréteur teste ensuite la frontière exacte et +1 de toutes les
limites de `EVMInterpreterLimits.def` : `MaxSteps` garde son `StepLimit` dédié ;
l’épuisement de `MaxMemoryBytes`, `MaxTraceEntries`, `MaxLogEntries`, de
l’agrégat `MaxLogDataBytes` ou de `MaxPersistentStateEntries` au runtime renvoie
`ResourceExhausted` et restaure les effets transactionnels. Un agrégat initial
`MaxHostReturnDataBytes` ou un état persistant trop grand est une erreur d’API.
`MaxCalldataBytes`, l’agrégat `MaxHostEnvironmentEntries` sur `BlockHashes`,
`Balances`, `CodeHashes`, `ExternalCode`, `BlobHashes` et l’agrégat
`MaxExternalCodeBytes` sont aussi des erreurs d’API. Le
`const execute preflight` les rejette avant copie d’environment, snapshot ou
result. Les vues return-data `ArrayRef` et le lookup `lower_bound` sur table triée sont
aussi couverts sans copie de buffer ni map de PC.

Des tests LowIR séparés couvrent les limites agrégées de diagnostic
`MaxLowDiagnostics` et `MaxLowDiagnosticBytes` : decode linéaire et construction
CFG préfacturent nombre/octets finaux exacts et rejettent zéro.
Les tests de sûreté HighIR couvrent le domaine trié par lane
`Any/Exact/Excluded`, le match/l’exclusion d’égalité, le match de l’arête false
et le mismatch de l’arête true d’un `XOR(selector, constant)` brut, le
raffinement de word nul/calldata size/call value et les conditions unknown
fail-closed. Leurs tests frontière exacte et -1 couvrent, depuis
`EVMAnalysisLimits.def`, `MaxHighDispatchCandidates`, l’agrégat
`MaxHighRecoveredArguments`, `MaxHighDiagnostics`, `MaxHighDiagnosticBytes`,
`MaxHighReferenceVisits`, `MaxHighMemoryTransferCells` et
`MaxHighMemoryValueVisits`. Tout diagnostic émis, y compris le diagnostic fixe
de malformation, doit facturer nombre et octets finaux avant allocation.
Les budgets de diagnostic LowIR et HighIR sont testés séparément ; la région CFG
racine par défaut doit facturer `MaxHighRegionBlockReferences` avant reserve ou
copie des PC de blocs.
Les régressions de scope de fonction couvrent les back-jumps `EQ` et `raw XOR`
vers le dispatcher partagé. Elles vérifient qu’une autre fonction ne contamine
ni `arguments`, ni `mutability`, ni `return shape`, ni `region`, tout en gardant
les bodies partagés et tail calls atteignables.
Les résultats externes CALL/CREATE sont testés comme outcomes hôte non
déterministes sur les deux arêtes CFG précises, ce qui préserve la récupération
du fallback ERC-1167. Une condition selector illisible reste Unknown et ne peut
inventer de faits fallback ou function.

Les tests CFG dérivent `InvalidJumpDestination` de `EVMLowFaultKinds.def` pour
un `end-of-code JUMPI` : true certain vers une cible invalide n’a aucune fin
réussie et donne un fault certain ; false certain réussit ; unknown garde le
chemin false potentiellement réussi sans marquer toute la lane en fault certain.

Les tests ABI appliquent à la limite exacte et +1 les frontières grammaticales
de `EVMABIParserLimits.def` et les frontières cardinalité/texte des tables
publiques de `EVMABITableLimits.def`. Ils rejettent aussi les enums
kind/standard/evidence invalides, metadata incohérente, signatures/returns non
canoniques, selectors partagés marqués independent par erreur, variantes
pendantes ou dupliquées, et un event-topic `APInt` de mauvaise largeur avant le
lookup selector indexé ou le lookup topic trié.

`NeverDEVMOpcodeTests` impose aussi l’architecture metadata : chaque opcode assigné
fait un roundtrip encoding/valeur typée ; limites de familles, alias hardfork et
maxima stack/host dérivés sont vérifiés.

### Backends différentiels Solana SBF

Les tests de métadonnées SBF valident chaque fonctionnalité de version, les frontières de collision d’opcodes, les hash syscall Murmur3, les relocations et les constantes de machine ELF, de registre et d’adresse VM. Les fixtures du loader génèrent, sans binaire incorporé, les dispositions historiques à sections v0-v2 et les dispositions strictes v3/v4 sans section, fondées sur les program headers.

`NeverDSBFISAConformanceTests` vérifie chaque encodage d’octet pour chaque
version v0-v4 face à un manifeste typé audité indépendamment.
`NeverDSBFExternalOracleTests` compare ensuite les décisions d’activation et
de frontière avec un processus Anza officiel construit séparément.
`NeverDSBFUpstreamConformanceTests` attribue un résultat explicite aux 23 ELF
à la révision Anza épinglée.

`NeverDSBFSemanticTests` exécute directement les octets d’instruction vérifiés et ne consomme pas le MedIR : modifier ou corrompre l’IR normalisé ne peut donc pas faire coïncider accidentellement l’oracle source avec un backend. Il couvre la sémantique v2 non monotone, la mémoire, les syscalls, les frames d’appels internes, les fautes, les traces et les limites de ressources. Les modules LLVM sont vérifiés ; le C généré est compilé avec les avertissements traités comme erreurs, et Rust avec `-D warnings`. Les tests de l’API publique parcourent tous les niveaux IR, le désassemblage, le CFG, les métadonnées, LLVM, C et Rust depuis un ELF SBF strict généré.

## Cibles en une commande

Les cibles personnalisées construisent leurs dépendances puis exécutent CTest
avec un parallélisme dérivé des CPU de l’hôte :

| Cible CMake | Sélection |
|-------------|-----------|
| `check-neverd` | Tous les tests enregistrés |
| `check-neverd-semantic` | `NeverDSemanticTests` uniquement |
| `check-neverd-sbf` | Toutes les cibles/tous les cas `NeverDSBF*Tests` |
| `check-neverd-patch-full` | `NeverDPatchFullTests` uniquement |
| `check-neverd-switch-xform` | `NeverDSwitchXformTests` uniquement |
| `check-neverd-cfgloop-xform` | `NeverDCFGLoopXformTests` uniquement |
| `check-neverd-twotable-xform` | `NeverDTwoTableXformTests` uniquement |

```bash
cmake --build build-release --target check-neverd
cmake --build build-release --target check-neverd-semantic
cmake --build build-release --target check-neverd-sbf
```

`NeverDIndCallXformTests` et `NeverDAvxUpperXformTests` n’ont actuellement pas
de cible pratique `check-neverd-*`. Construisez-les et sélectionnez leur label
comme ci-dessous. `check-neverd-semantic` n’inclut pas non plus les binaires de
transformation ou patch-full séparés ; utilisez `check-neverd` pour l’agrégat
complet.

## Flux CTest incrémental

Construisez d’abord l’exécutable propriétaire, puis sélectionnez son label. Vous
évitez ainsi de relier de grandes cibles sémantiques sans rapport.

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

# Toutes les cibles/tous les cas EVM ciblés
cmake --build build-release --target \
  NeverDEVMOpcodeTests NeverDEVMBytecodeTests NeverDEVMLoaderTests \
  NeverDEVMABITests NeverDEVMAnalyzerTests NeverDEVMDecoderPropertyTests \
  NeverDEVMProxyTests NeverDEVMCallTests NeverDEVMSemanticTests \
  NeverDEVMEmitterTests \
  NeverDEVMIntegrationTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -R 'EVM' --output-on-failure --parallel 4

# Toutes les cibles/tous les cas Solana SBF ciblés
cmake --build build-release --target check-neverd-sbf --parallel 4
```

Utilisez un nom CTest dérivé de GoogleTest pour une seule régression :

```bash
ctest --test-dir build-release --build-config Release -N \
  -L '^NeverDLiftTests$'
ctest --test-dir build-release --build-config Release \
  -R '^COFFARMPipeline\.ARM32ThumbLiftAndDecompile$' \
  --output-on-failure
```

Sélecteurs utiles :

| Commande | Rôle |
|----------|------|
| `ctest --test-dir build-release -N` | Lister les cas découverts sans les exécuter |
| `ctest --test-dir build-release -L '<regex>'` | Sélectionner un label de binaire de test |
| `ctest --test-dir build-release -R '<regex>'` | Sélectionner des noms de cas |
| `ctest --test-dir build-release --output-on-failure` | Afficher les diagnostics uniquement en cas d’échec |
| `ctest --test-dir build-release --stop-on-failure` | Arrêter au premier échec |
| `ctest --test-dir build-release --parallel 4` | Exécuter jusqu’à quatre cas en parallèle |

La découverte GoogleTest utilise `DISCOVERY_MODE PRE_TEST` ; le binaire
correspondant doit donc exister avant l’énumération par CTest. Les timeouts par
cas et de découverte séparés sont définis dans `cmake/AddNeverD.cmake` et ne
doivent être élargis que pour des suites dont les cas lourds ont été mesurés.

## Quels tests changent avec le code ?

| Zone modifiée | Commencer par | Puis envisager |
|---------------|---------------|----------------|
| Lifter d’architecture ou decode | Cas nommé dans `NeverDLiftTests` | Aller-retour sémantique de l’ISA correspondant |
| CFG LowIR, découverte de fonctions, tables de saut | Cas lift CFG/switch | `NeverDSwitchXformTests`, `NeverDCFGLoopXformTests` ou `NeverDTwoTableXformTests` |
| MedIR, ABI, flags, types, SSA | Cas lift MedIR/convention d’appel | Cas `NeverDSemanticTests` multi-ISA |
| HighIR ou C structuré | Cas HighIR/decompile | `NeverDCFGLoopXformTests` et compilation du C généré |
| Loader PE/ELF/Mach-O ou relocation d’entrée | Fixture de format correspondante dans `unittests/lift` | Test de chargement/décompilation toutes étapes de la cellule |
| Codegen de réécriture ou relocation de sortie | Cas `RewriteCodegenRTTests` | `NeverDPatchFullTests` et fixture patch liée si disponible |
| Transformation LLVM IR utilisée par patch | Binaire de transformation ciblé | Grille de passes composées `NeverDPatchFullTests` |
| C API ou CLI | Test SDK/query direct et `unittests/semantic/CLIEndToEndTests.cpp` | Suite pipeline/format pertinente |
| Loader, opcode, IR ou backend EVM | Plus petite cible propriétaire `NeverDEVM*Tests` | Toutes les cibles EVM et compilation du C/Solidity généré |
| Loader, ISA, IR ou backend SBF | Plus petite cible propriétaire `NeverDSBF*Tests` | Toutes les cibles SBF et compilation du C/Rust généré |
| Reconnaissance libc | `NeverDLibCTests` | Cas sémantiques call/ABI si le comportement change |
| Audit de durée de vie du tas ou chasse de débordement de copie | `NeverDSafetyTests` | Les six cellules de `NeverDSafetyIntegrationTests` |
| Exécution ou quoting de processus | `NeverDTestProcessTests` | Un cas CLI/sémantique affecté sur chaque hôte pris en charge |

Les tests doivent exprimer le contrat à la frontière stable la plus basse. Un
test de forme LowIR est utile pour attribuer le lifter ; un aller-retour
sémantique est nécessaire si deux formes IR plausibles peuvent se comporter
différemment. Évitez les dumps de fonction complets quand une petite assertion
opcode, CFG ou d’état observable suffit.

## Relation avec la CI

La CI construit en Release avec les tests activés sur Linux, macOS et Windows,
puis audite l’inventaire découvert avant d’appliquer les exclusions de labels
propres à la plateforme. Les profils sont définis dans
`.github/workflows/ci.yml` et `scripts/audit_ci_test_inventory.py`.
`NeverDSafetyTests` et `NeverDSafetyIntegrationTests` sont exigés sur chaque
hôte de la matrice ; chaque exécution lit les mêmes fixtures PE, ELF et Mach-O
versionnées pour x86-64 et AArch64. Comme aucun shard de la matrice ne représente
toutes les suites coûteuses, un `check-neverd` local reste le signal pré-fusion
complet le plus clair si la machine possède tous les outils croisés nécessaires.

## Profil actuel de conformité et de sanitizers Solana SBF

Cette liste actuelle remplace la liste SBF abrégée ci-dessus. La suite source
differentielle exige `rustc` en plus de clang ; un compiler skip signifie une
couverture absente. L’agrégat complet comprend `NeverDSBFProgramImageTests`,
`NeverDSBFMalformedCorpusTests`, `NeverDSBFISAConformanceTests`,
`NeverDSBFUpstreamConformanceTests`, `NeverDSBFLLVMDifferentialTests` et
`NeverDSBFSourceDifferentialTests`, ainsi que les targets metadata, loader,
analyzer, semantic, emitter et integration. Le profil intégré enregistre les
targets nommées et leurs résultats, pas un total rapidement variable.

Le profil sanitizer se construit séparément dans `build-sbf-asan-ubsan`. Le
package prebuilt épinglé par révision contient le header fork-only requis ;
l’integration tourne donc dans le même profil ASan/UBSan fail-fast.

```bash
cmake --build build-sbf-asan-ubsan --parallel 4 --target \
  NeverDSBFMetadataTests NeverDSBFProgramImageTests NeverDSBFLoaderTests \
  NeverDSBFAnalyzerTests NeverDSBFISAConformanceTests \
  NeverDSBFVerifierTests NeverDSBFAgaveConformanceTests \
  NeverDSBFSemanticTests NeverDSBFEmitterTests NeverDSBFLLVMEmitterTests \
  NeverDSBFLLVMDifferentialTests NeverDSBFSourceDifferentialTests \
  NeverDSBFMalformedCorpusTests NeverDSBFUpstreamConformanceTests \
  NeverDSBFSolanaModelTests NeverDSBFIntegrationTests

ASAN_OPTIONS=abort_on_error=1:detect_leaks=0:strict_string_checks=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
NEVERD_SBPF_ROOT=/path/to/sbpf \
NEVERD_AGAVE_CONFORMANCE_ROOT=/path/to/firedancer-test-vectors \
NEVERD_AGAVE_CONFORMANCE_REVISION=68bb4af40235562e8852fa23d5727e49c2a0b862 \
ctest --test-dir build-sbf-asan-ubsan --output-on-failure --parallel 4 \
  -L '^NeverDSBF'
```

### Snapshot de preuve SBF épinglé (2026-08-24)

La gate épingle Anza `sbpf` sur
`2510663bb8d894e8e3094be351e4bb4b604f1f84`, Agave sur
`ef210d67f2fabeee1730498188fa78854260c679` et le SDK Solana sur
`122f32e571ce39face4beffaccea733e37c207fd`. Le manifest ELF officiel réussit
23/23 ; `NeverDSBFExternalOracleTests` confronte 1,411 cas opcode/boundary via
`SBFOfficialOracleProtocol.def`, `SBFOfficialVerifierCases.def` et
`SBFOfficialExecutionConstants.def`.
`SBFOfficialELFMutations.def` est le contrat tabulé des ELF malformés ; son
total variable n’est pas figé.
Séparément, le `41-case strict ELF differential` exécute toute la matrice
strict-v3 via `verify-elf-batch` officiel et NeverD ; ses 41 cas ne font pas
partie du total 1,411.

La matrice d’exécution officielle supplémentaire reste séparée : exactement 508
cas actifs `(Version,Opcode)` plus 58 cas de frontière donnent 566 cas
d’exécution exacte. Elle ne remplace pas les 1,411 probes du verifier ni le
`41-case strict ELF differential`, et n’entre dans aucun de ces totaux.
`NeverDSBFAgaveConformanceTests` authentifie Firedancer test-vectors
`68bb4af40235562e8852fa23d5727e49c2a0b862` et confronte les 1,955 `sol_compat_elf_loader_v1` fixtures du
loader (1,399 acceptées, 556 rejetées). Pour chaque ELF accepté, elle compare
`entry_pc`, `text_off`, `text_cnt`, `rodata_hash` et `calldests_hash`. Cette gate n’exécute pas le verifier
d’instructions ultérieur.
La Linux Release CI utilise `--print-pinned-revision`,
`--print-test-vectors-revision` et `--print-toolchain`, puis exporte
`NEVERD_SBPF_ORACLE` et `NEVERD_AGAVE_CONFORMANCE_ROOT`, rendant les deux gates
externes obligatoires. Localement, sans environnement oracle/corpus explicite,
les cas sont découverts mais peuvent skip.

`SBF_RUNTIME_VERSION` rend `RuntimeVersionPolicy::ChainProfile` dépendant du
cluster/slot historique : les feature accounts officielles font progresser
l’ISA maximal de V0 à V1, V2 puis V3 ; il reste aujourd’hui V3. v4 explicite
utilise `RuntimeVersionPolicy::UpstreamToolchain` pour
l’analyse offline. La limite actuelle de 10 MiB vaut exactement `10'485'760`
octets ; 65,536 n’est qu’une provenance/test historique. `SBFFaultCodes.def`
stabilise les valeurs de fault d’exécution et `SBFSourceStatuses.def` possède
séparément l’ABI du source généré.

Les fixtures à l’échelle 10,000 protègent worklist, function ownership et
multi-latch sans figer un temps machine. Les lignes cluster/account/slot
permettent un `RPC activation audit`, les tests ordinaires restant déterministes
et offline.

## Performances de l’inventaire des classes Android

Compilez `NeverDMobileTests` en Release et exécutez son label avant de mesurer
`neverd mobile INPUT --list-classes`. Les tests du lecteur couvrent les
métadonnées éparses, Unicode, les références invalides, les corps de méthodes
non pris en charge, les sommes de contrôle et les budgets ; les tests d’archive
distinguent l’extraction complète des requêtes sur charges utiles sélectionnées.
Les tests CLI vérifient le filtrage par préfixe, le périmètre JSON, la préservation
des sorties et l’atomicité des échecs multidex.

Le générateur et banc de mesure indépendants valident l’inventaire complet des
descripteurs de chaque processus avant d’accepter une mesure de temps :

```sh
python3 -m unittest scripts.tests.test_benchmark_mobile_inventory -v
python3 scripts/benchmark_mobile_inventory.py \
  --output-dir /tmp/neverd-inventory-benchmark \
  --class-count 6000 --dex-count 3 --code-units 64 \
  --extra-string-bytes 8388608 --resource-bytes 16777216 \
  --repetitions 7 --neverd build-release/bin/neverd
```

Utilisez un nouveau répertoire de sortie à chaque exécution. `--generate-only`
écrit les jeux d’essai et leur manifeste sans chronométrage. `--workload`
sélectionne des types d’entrée communs pour une éventuelle commande
`--peer-command 'tool {input} {prefix}'` ; la préparation des entrées est hors
chronométrage. Les rapports conservent les empreintes, les commandes, tous les
échantillons issus de nouveaux processus, les hypothèses de cache chaud et,
sous Linux avec GNU time, le RSS maximal des processus enfants. Ce RSS n’est
pas le pic cumulé d’un outil multiprocessus. Les APK synthétiques sont des
conteneurs de requête, pas des applications installables. La vitesse de
l’inventaire ne prouve ni celle des recherches de références ni la qualité de
la reconstruction Java.

Sur les processeurs hybrides, fixez le banc et ses enfants à un même CPU autorisé
(par exemple `taskset -c 4 python3 ...` sous Linux) pour éviter de mélanger les
cœurs de performance et d’efficacité. Le rapport consigne l’affinité CPU héritée.

## Performances des références de code Android

Les requêtes de références partagent les frontières d’instructions et la
validation du code du lecteur de reconstruction. Exécutez la suite mobile
après toute modification de cette frontière. Les tests du lecteur couvrent les
types de pools d’opérandes, les modes de recherche, l’appartenance des méthodes
et le code partagé, les faux semblants dans les charges utiles/valeurs
immédiates, les entrées malformées et les limites de ressources. Les flux de
débogage partagés sont vérifiés avec le cadre, l’étendue et les paramètres de
chaque corps propriétaire. Conservez les grands inventaires de membres et les
corps riches en branchements dans la couverture des limites de stockage ; les
index persistants et la croissance temporaire des conteneurs ont des durées de
vie différentes.
Vérifiez aussi les éléments réordonnés ou se chevauchant, le code partagé entre
prototypes incompatibles de même largeur, le stockage d’entrée non aligné et
les sous-chaînes traversant les frontières des blocs de recherche. Les
optimisations des données privées du décodeur doivent préserver les modèles
complets de reconstruction possédant leurs données et les multiensembles
d’occurrences de références, y compris les échecs sur les métadonnées de
reconstruction non prises en charge. Distinguez les résultats attendus produits
indépendamment de la concordance entre outils sur des entrées réelles.

Le banc de références indépendant enregistre les occurrences attendues pendant
l’émission des instructions. Il vérifie à chaque mesure les identités complètes
de méthodes, les PC en unités de code, les opcodes, les identités cibles, les
unités UTF-16 et les multiplicités. Il vérifie aussi les compteurs de couverture
attendus indépendamment pour NeverD et `code_scan_complete` :

```sh
NEVERD_REFERENCE_TEST_BINARY="$PWD/build-release/bin/neverd" \
  python3 -m unittest scripts.tests.test_benchmark_mobile_references -v
python3 scripts/benchmark_mobile_references.py \
  --output-dir /tmp/neverd-reference-benchmark \
  --class-count 500 --methods-per-class 64 --matching-methods 2 \
  --dex-count 3 --resource-bytes 16777216 \
  --repetitions 7 --neverd build-release/bin/neverd
```

Utilisez `--kind` et `--workload` pour sélectionner les cas. `--extra-strings 65536`
exerce de véritables indices de chaînes sur 32 bits. Les leurres de charges
utiles sont activés par défaut ; `--no-payload-lookalikes` conserve la disposition
et les vraies références tout en remplaçant les valeurs des leurres, pour des
comparaisons sur entrées communes. Conservez les résultats de correction et de
temps. Une requête produisant de fausses références dans les charges utiles ou
omettant des références réelles échoue à la validation ; aucune mesure n’est
alors acceptée.

L’option `--peer-command` accepte un modèle argv contenant `{input}`, `{kind}`
et `{query}`. Adaptez explicitement la syntaxe si un autre outil utilise une
sémantique différente et comparez les multiensembles complets d’occurrences.
Son périmètre de validation déclaré est conservé sans lui attribuer un balayage
complet du code. Les mêmes réserves sur le nouveau répertoire, l’affinité CPU,
les nouveaux processus, le cache chaud et le RSS que pour l’inventaire
s’appliquent. Le test unitaire CLI facultatif est ignoré sauf si
`NEVERD_REFERENCE_TEST_BINARY` désigne l’exécutable compilé ; signalez ce saut.

## Preuves des exports des SDK mobiles

Le workflow manuel `Mobile SDK Export Evidence` exécute `collect_mobile_ios_sdk_declarations.py --exports-only` avec les SDK Xcode épinglés. Il conserve sans modification les tables du linker de Foundation, CoreFoundation et UIKit des SDK iOS pour appareil et simulateur, avec la cible, la version du SDK, le hachage des paramètres du SDK, la taille et le SHA-256. Le collecteur de déclarations habituel les conserve aussi. Un fichier absent, vide, trop volumineux ou situé hors du SDK fait échouer la collecte tout en préservant les preuves déjà recueillies. Ces tables attestent les exports de symboles, sans prouver une ABI d’appel ni la récupération d’une méthode.

## Preuves d’ABI des chaînes Swift mobiles

Le workflow manuel `Mobile Swift String ABI Evidence` compile des sondes Swift fixes d’égalité et d’ordre, ainsi qu’une sonde C utilisant `swiftcall`, avec Xcode 26.5 pour les appareils iOS et simulateurs arm64. `collect_mobile_swift_string_abi.py` conserve les sources, LLVM IR, l’assembleur, l’identité des compilateurs, les paramètres SDK et `libswiftCore.tbd`, avec leurs empreintes. Les deux langages doivent montrer l’import exact de comparaison à cinq arguments retournant `i1` ; C doit explicitement étendre ce résultat sur un octet. Une cible ou signature incorrecte, un échec de commande ou un délai dépassé conserve les preuves partielles et fait échouer la collecte. Ces preuves n’installent aucune déclaration d’exécution et ne démontrent aucune récupération de méthode. Test sans SDK : `python3 -m unittest scripts.tests.test_mobile_swift_string_abi`.

## Simplification MBA modulaire

`SymSimplifyFinite.*` couvre les domaines complets à deux valeurs de 8 à 512 bits, le coût des usages partagés, toutes les annotations prises en charge pouvant produire poison, les lectures volatile et freeze indépendants, undef/poison explicites, les parcours itératifs profonds, les budgets et la marque d’obfuscation. Les IR original et simplifié sont exécutés à O0/O2 face à un oracle indépendant pour tous les octets et des entrées aléatoires de pleine largeur. Les tests d’objets traduits exigent des identités de cache distinctes pour des budgets de valeurs finies distincts.

Les tests de domaines fusionnés couvrent selects imbriqués, PHI en losange et cycles de copie sur 8–512 bits ; retours conflictuels, conditions indéfinies, composantes sans origine, observations PHI/freeze indépendantes et producteurs annotés conservés ; ainsi que les limites exactes de nœuds, arêtes et travail. Les oracles O0/O2 parcourent toutes les paires d’octets et varient les opérandes pleine largeur pour les sélections, jonctions et boucles d’état bornées.

Les tests à deux valeurs couvrent aussi les masques de conjonctions imbriquées sur 8–512 bits, les opérandes permutés, le refus OR/undef, la profondeur bornée, le comptage autonome, le marquage d’obfuscation et le budget exact de la première réécriture. Les oracles exécutent toutes les paires d’octets et font varier les autres données sur 64 bits, en comparant IR original et simplifié à O0/O2.

`SymSimplifyPredicates.*` énumère exhaustivement décalages, signes et entrées sur quatre bits, vérifie les compositions booléennes et ensembles disjoints, puis exécute des oracles indépendants sur un octet et pleine largeur à O0/O2. Il couvre annotations poison, entrées indéfinies cachées aux jointures, lectures/freezes indépendants, PHI de boucle conservés, rentabilité des usages partagés, travail cumulé, nombreux usages, limites de récursion et marque d’obfuscation. Les deux clés de cache distinguent les budgets d’analyse des prédicats.

`SymExpr.*` vérifie les tranches constantes au-dessus du bit inférieur avec tous les masques et entrées sur quatre bits, des valeurs larges, des structures imbriquées, la recomposition de bits connus et inconnus et des contre-exemples de retenue. Les régressions de budget placent un nœud large à la limite de récursion et refusent la copie de constantes trop grandes. Les tranches inconnues doivent rester symboliques sans agrandir le DAG. `SymState.*` distingue aussi les constantes scalaires déduites des constantes littérales des régions, dans les deux ordres des octets, sans agrandir le DAG ni modifier les mots stockés.

`SymMBAWitness.*` vérifie les produits de degré 96/128 à entrées complémentées sans changer le budget, énumère les entrées de retenue sur les six bits faibles et couvre les mots jusqu’à 257 bits, les variations de parité et les refus de budget. Un témoin concret non nul arrête seulement une recherche de zéro inutile ; il n’autorise aucune réécriture. `--family complemented-carry-product --count 108` génère 432 cas de degré 48–256 avec entrées complémentées, facteurs inversés et variantes de parité. Conserver tous les corpus antérieurs comme contrôles de performance et de coût. Les tests de source CLI et GUI worker exécutent les deux fixtures de degré 96 par les six chemins à O0/O2.

`SymMBAResiduePowers.*` vérifie les périodes des puissances modulaires, les entrées paires, les petits exposants, la parité indépendante du multiplicateur et les budgets exacts ou insuffisants d’une unité. Il compare des produits sur des mots complets jusqu’à 257 bits et utilise des preuves indépendantes du solveur aux largeurs natives. `--family residue-power --count 81` ajoute 324 cas de degré 16–512, avec des voisins immédiats des périodes et la perturbation d’un seul facteur. Les refus liés aux limites restent dans les résultats. La CLI et le worker réel exécutent des groupes de degré 16/64 avec un multiplicateur indépendant par les six chemins de code source en O0/O2.

`SymReadability.*` couvre l’écriture des soustractions et compléments, le coût des opérateurs associatifs, les littéraux sur un bit ou larges, la saturation des arbres partagés, la sélection bornée des candidats et l’équivalence exhaustive sur trois bits sans échantillonnage. `SymMBASample.*` compare les vérifications étroites et à précision arbitraire à l’évaluateur AP, pour tous les opérateurs, les affectations déterministes et les entrées larges inutilisées. Pour comparer des versions du score, recomptez les deux sorties avec la même mesure ; les compteurs de taille de l’API SDK sont seulement diagnostiques.

## Matrice de tests ARM32 et propagation de pile

```sh
cmake --build build-release --target NeverDSymbolicTests \
  NeverDSymSimplifyGuardTests NeverDLiftTests NeverDMBASourceTests \
  NeverDHighCStoreForwardingTests NeverDMetadataJSONTests --parallel 4
build-release/bin/NeverDSymbolicTests
build-release/bin/NeverDSymSimplifyGuardTests
build-release/bin/NeverDLiftTests \
  --gtest_filter='HighSymSimplify.*:HighFrameStoreForwarding.*:ELFARM32ModeTest.*'
build-release/bin/NeverDHighCStoreForwardingTests
build-release/bin/NeverDMBASourceTests
build-release/bin/NeverDMetadataJSONTests --gtest_filter='ELFARM32ModeCAPITest.*'
```

La matrice des spills couvre aussi x86-32 (ELF/COFF/Mach-O), ARM32 (ARM et Thumb en ELF) et AArch64 (ELF/COFF/Mach-O) avec les deux backends C. Les rechargements répétés de pile privée doivent se réduire à des additions ou soustractions et s’exécuter correctement sur les paires d’octets, les frontières de mots et des mots pseudo-aléatoires déterministes aux deux niveaux d’optimisation. Les contrôles AST de Clang examinent les fonctions entières pour trouver les opérateurs MBA restants sans confondre les adresses valides. HighFrameStoreForwarding vérifie les largeurs, mutations locales, écritures mémoire, alias, chevauchements, accès ordonnés, graphes malformés et limites d’expansion. HighCStoreForwarding garde les définitions des valeurs mises en cache vivantes sur quatre architectures, y compris les réinterprétations flottantes ; SymSimplifyGuard vérifie identité et ordre des chargements, volatile/atomic et limites de poison. ELFARM32ModeTest vérifie la sélection ARM/Thumb, la normalisation des adresses, les métadonnées mixtes et les preuves contradictoires. ELFARM32ModeCAPITest vérifie les erreurs SDK explicites puis la récupération du décodeur après rechargement Thumb ; InstructionMode couvre décodeur, pointeurs de code, branches et génération. L’absence d’un Clang multi-cible est un skip, pas une preuve de compatibilité.

`HighBoundPrivateFrameCopies.*`, dans `NeverDHighControlFlowTests`, vérifie les copies passant par des emplacements de pile privés sans échappement après la liaison des ABI d’appel, notamment les branches, la réutilisation des emplacements et l’accord entre contextes de garde. Le C produit pour x64 et AArch64 est exécuté avec `-O0` et `-O2`, avec arrêt sur comportement indéfini et comparaison à des calculs indépendants. Les contre-exemples exigent de conserver la fonction originale en cas d’échappement, d’ABI inconnue, d’alias de pile absent ou incohérent, de réaffectation des paramètres d’entrée, d’accès superposés, de mémoire ordonnée ou atomique, d’instructions mal formées, de cycles ou de budget épuisé. Une conversion ordinaire ne doit pas devenir une copie PHI.

`HighIntegerSignedness.*` dans `NeverDHighControlFlowTests` vérifie la passe tardive qui déclare chaque variable locale de registre ou temporaire signée ou non signée selon ce que lisent la plupart de ses usages. L'arithmétique modulaire, les décalages logiques et les comparaisons non signées favorisent le non signé ; les comparaisons, divisions et décalages arithmétiques signés et l'extension de signe favorisent le signé ; une locale ayant un usage non entier garde ses types. Le C émis s'exécute en `-O0` et `-O2` avec des pièges de comportement indéfini face à une arithmétique de référence indépendante, y compris une comparaison signée d'une locale devenue non signée.

`HighValueForward.*` dans `NeverDHighControlFlowTests` vérifie quand le rédacteur HighC peut replier une valeur à usage unique dans son usage. Une condition de boucle garde une valeur dont la boucle affecte les variables, car un même nom peut désigner plusieurs valeurs SSA ; un emplacement de pile relu garde sa valeur à travers une écriture dans cet emplacement et se replie au-delà d'une écriture dans un autre. Une copie garde sa valeur quand sa source est réaffectée avant l'usage. Chaque cas s'exécute en `-O0` et `-O2` avec des pièges de comportement indéfini.

`HighCIntegerConversion.*` dans `NeverDHighControlFlowTests` vérifie les conversions entières que le rédacteur HighC laisse au C. Une conversion à l'intérieur d'un opérande qui garde les octets qu'une conversion extérieure garde n'imprime pas de cast propre ; une affectation à une variable locale entière déclarée et un return convertissent implicitement, et un littéral s'écrit comme la valeur vers laquelle il se convertit, tandis qu'un pointeur garde sa conversion explicite. Les écritures en mémoire convertissent comme les affectations, et un argument étendu par des zéros pour un paramètre typé plus large garde son extension. Chaque cas s'exécute en `-O0` et `-O2` avec des pièges de comportement indéfini face à une arithmétique de référence.

La projection source revalide aussi les listes d’objets variadiques après ce nettoyage : les ancres d’instruction vides sont admises, les effets cachés et transferts de contrôle sont refusés. Le nettoyage synchronisé admet une seule vue `int64_t` ou `uint64_t` du même récepteur sauvegardé ; les réductions de largeur, conversions flottantes, calculs d’adresse et réaffectations restent refusés. Les ensembles Foundation et les traces de déverrouillage normal ou exceptionnel sont exécutés à `-O0` et `-O2`.

## Exceptions synchrones natives x64

Les `DIV`/`IDIV` checked x64 utilisent le résultat du processeur et `#DE`. KVM emploie une IDT/IST supervisor privée, WHP un bitmap explicite ; le contexte original et les codes disponibles restent distincts des erreurs de transport. L’OS consomme l’événement récupérable avant d’installer une continuation. Le modèle de pilote Windows traduit la division par zéro et le débordement du quotient en `STATUS_INTEGER_DIVIDE_BY_ZERO`, avec de vrais filtres SEH, `__finally` et reprises. `NeverDX64ExceptionTests` se construit sans Unicorn ; `DriverWDMCPUException` valide les cas WDK originaux. Les hôtes ARM64 indisponibles sont explicitement ignorés.

## Effets RAM préparés

`RAMTransaction` conserve uniquement l’union physique des écritures déclarées d’une instruction, sous le verrou d’exécution. La RAM initiale est restaurée avant les observateurs de résultats ; annulation, erreur de transport ou exception de l’observateur ne publient aucun état partiel de RAM ou de registres. Après restauration de la RAM, les fautes CPU conservent leur état architectural d’exception. Les écritures simples et doubles ARM64 utilisent la même autorité. x64 exécute `XCHG`, `XADD` et `CMPXCHG` sur 8/16/32/64 bits, avec alignement naturel pour les formes verrouillées ou implicitement verrouillées. `NeverDRAMTransactionTests` compare les résultats à la CPU hôte et vérifie restauration, alias et permissions ; les plateformes indisponibles sont explicitement ignorées. Périphériques et SMP parallèle restent exclus ; les instantanés CPU ne restaurent pas la RAM déjà validée.

`CMPXCHG8B` et `CMPXCHG16B` exécutent leurs instructions originales avec KVM, WHP et checked Unicorn dans les profils pilote et utilisateur. Une comparaison réussie ou échouée exige les droits de lecture et d’écriture ; les défauts sont classés comme écritures. `CMPXCHG16B` vérifie l’alignement sur 16 octets avant tout accès mémoire et signale `#GP(0)` en cas de violation. Ses deux observations partagent une transaction RAM : un arrêt ou une exception dans l’une annule toute publication des registres et de la RAM. `CMPXCHG8B` sans verrou peut traverser une page ; les opérations verrouillées exigent toujours l’alignement naturel. `X64WideAtomicTests.cpp` compare les résultats originaux de l’hôte et les défauts natifs directs, puis vérifie alias, préfixes, adressage, réparation et annulation. Les fixtures originales de pilote Windows et de PE ring3 couvrent les deux largeurs ; la fixture WDK exécute aussi `_InterlockedCompareExchange128`. Le modèle CPU doit prendre en charge `CMPXCHG16B`.

## État x87 complet

`NeverDEmulationArch` possède les contrats ISA, les tables de pages et le format FP partagé par les transports natifs et Unicorn. Les contextes x64 conservent contrôle, état, TOP, tags physiques, opcode, pointeurs instruction/données et huit registres de 80 bits. `FP0`–`FP7` utilisent `RegisterValue` ; les accès scalaires refusent la troncature. `FPTag` est le masque physique des registres non vides. `NeverDX64FPTests` vérifie tous les TOP, les opérations exactes contre FXSAVE/FXRSTOR du processeur hôte et la restauration. Cela ne rend pas les instructions x87 admissibles en mode checked et ne prouve pas tous les arrondis. Les hôtes natifs indisponibles sont explicitement ignorés.

`driver-strict` accepte KVM sur un hôte Linux x64 compatible et WHP sur un hôte Windows x64 compatible ; `auto` sélectionne ce transport natif, et les ISA différentes utilisent Unicorn. Unicorn explicite et l’API V1 conservent le profil logiciel portable. L’exécution native vérifie les adresses canoniques et les effets avant l’entrée ; le matériel indisponible provoque un échec sans repli. Instructions et comportements OS non pris en charge échouent explicitement. La CI native Windows x64 avec Unicorn désactivé réussit les 359 contrôles obligatoires : 131 contrôles CPU, 224 résultats de pilotes issus de 26 images intégrées, 46 images WDK et 40 cas de scénarios aux adresses préférées et relocalisées, ainsi que quatre contrôles de limites SEH ([`9d4c130c`](https://github.com/NeverSight/NeverD/actions/runs/36981864458)). Les preuves natives ARM64 restent manquantes ; aucune compatibilité universelle des pilotes ou Android/Darwin n’est établie.

La validation native ci-dessus couvre les points d’entrée déclarés des pilotes et les scénarios publiés. Les régressions détaillées par fonctionnalité et les contrôles C API/CLI/Python décrits ci-dessous conservent des preuves limitées à Linux, sauf mention explicite d’une exécution Windows ; la réussite du corpus natif ne valide pas chaque variante de test sous Windows.

Interrogez le profil sélectionné avec `executionCapabilities(Contract, ISA, Backend)`. `NativeLegacyX64` décrit l’exécution native des pilotes x64. `NeverDNativeDriverTests` valide le corpus existant et peut fonctionner dans une compilation sans Unicorn.

Le workflow CI existant exécute tous les tests d’émulation avant les profils généraux et conserve l’inventaire, les résultats JUnit et le journal CTest dans `emulation-focused`. Une défaillance ailleurs ne bloque pas cette exécution. Le matériel indisponible et les pilotes optionnels absents restent des tests explicitement ignorés ; une réussite logicielle ou de compilation ne prouve pas l’exécution native.

Sur Linux, `NeverDUnicornDeadlineTests` fait terminer le véritable thread du minuteur avant l’entrée dans l’invité en contrôlant l’ordonnancement pthread. Il couvre x64, ARM32 et ARM64, exige l’absence d’effets après une annulation préalable et vérifie le budget indépendant de l’exécution suivante. Il utilise les API publiques sans modifier l’état privé du moteur.

`X64StateTransition` dans `NeverDX64ExceptionTests` effectue des lectures RAM indépendantes et des lectures CR8 sur le CPU natif. Il alterne les bases TLS et le privilège, reprend après des fautes de division répétées et change TLS après une entrée annulée. Après une modification du transfert d’état natif, exécutez ce label CTest ainsi que la couverture des alias remappés, contextes CPU, états FP et résultats des pilotes originaux. Un transport KVM/WHP indisponible reste un saut explicite.


`NeverDKvmRunTests` vérifie les transferts empruntés de `KvmRunControl` sans nécessiter `/dev/kvm`. `StateTransfersUseTheEntryThreadAndPrepareOnceAcrossRetries` vérifie que préparation, collecte et entrée hôte interceptée utilisent le même thread, avec une seule préparation malgré les reprises après interruption. Les autres cas couvrent l’échec de préparation sans entrée, l’échec de collecte, l’arrêt pendant la préparation et l’annulation d’une entrée active, puis une nouvelle exécution sans réutilisation des anciens callbacks. Conservez les suites de véritable annulation, de restauration RAM, d’exceptions et de pilotes originaux dans la validation. `SequentialEntriesReuseWorkerWithoutRetainingPriorTransfers` vérifie que plusieurs entrées sous une même échéance réutilisent le thread, exécutent chaque transfert une seule fois et ne modifient pas les paquets précédents.

`KvmHandoffPolicy` limite chaque attente active à 8 μs, passe à une attente bloquante après deux échecs consécutifs et réessaie après 256 échanges. L’appelant et le worker s’adaptent indépendamment ; l’appelant respecte aussi l’échéance et le jeton d’arrêt initiaux. Les indicateurs atomiques ne sont que des indices d’ordonnancement : le mutex protège toujours les paquets, la durée de vie des callbacks et l’acquittement de l’annulation. `NeverDKvmRunTests` vérifie la limitation des attentes improductives, la reprise, les variations de latence du pair et l’annulation avant réutilisation des paquets.

KVM x64/ARM64 utilise `KvmRunControl` pour préparer, entrer dans `KVM_RUN` et capturer l’état sur un même worker vCPU privé. La préparation n’a lieu qu’une fois malgré `EINTR` ; annulation et capture échouée interdisent la publication. `KvmAArch64Machine.cpp` exécute aussi la maintenance des traductions et les transferts scalaires/vectoriels complets sous une échéance commune. L’appelant publie après confirmation et conserve décodage ISA, transactions RAM, politique OS et observateurs. Les preuves natives ARM64 restent manquantes.

`ReusesCapturedStateAndInstallsHostChangesAcrossFaultsAndStops` vérifie la continuation et les écritures du CPU après modification hôte des registres généraux, des XMM aux deux extrémités, de MXCSR et du contrôle x87. Les octets réels de `FXSAVE64` vérifient tous les registres physiques de 80 bits, TOP, tags, opcode et pointeurs après une entrée arrêtée ; les fautes de division répétées invalident aussi la réutilisation. Ces tests machine n’admettent aucune instruction x87 supplémentaire dans les profils checked.

`NeverDKvmStateTransferTests` injecte un échec de lecture des registres ou de XSAVE après une véritable exécution KVM, puis reprend avec l’entrée inchangée. Les résultats indépendants entiers et d’octets empaquetés prouvent qu’une collecte échouée ne réutilise pas l’état natif déjà avancé. Seul cet exécutable enveloppe `ioctl` ; les hôtes natifs indisponibles sont explicitement ignorés.

`NeverDKvmStateTransferTests` couvre sur KVM réel les ensembles `KVM_CAP_SYNC_REGS` absents, individuels ou combinés et les échecs de requête. `SynchronizedCapturesRemoveOnlySupportedReadIoctls` compte les lectures réelles et vérifie tout l’état CPU après des pas consécutifs. `CancelledWarmEntryRequiresFreshSpecialStateOnRetry` exige une nouvelle lecture des registres spéciaux après annulation. Échecs de capture, reprises entier/SIMD, restauration de RAM spéculative et priorité des exceptions utilisent la même matrice ; la couverture native indisponible est explicitement ignorée.

ARM64 vérifié possède une frontière commune pour l’état complet. `Registers.def` définit 39 champs scalaires et 32 vecteurs de 128 bits ; `captureAArch64State` prépare toutes les lectures, applique les largeurs et normalise NZCV avant une publication unique. Unicorn, KVM, WHP et HVF transfèrent le même inventaire, dont TPIDR_EL0, TPIDRRO_EL0, TPIDR_EL1, FPCR et FPSR. Les adaptateurs natifs activent FP/SIMD via CPACR_EL1. Toute lecture échouée ou entrée annulée préserve l’état complet de l’appelant.

Le démarrage ARM64 KVM/WHP/HVF exécute le programme privé `AArch64MachineProbe.def` : NOP, addition FP32 arrondie vers l’infini positif et addition SIMD à deux voies. Chaque étape compare les 39 champs scalaires et 32 vecteurs, dont TLS, NZCV, l’effacement des bits supérieurs du résultat et la conservation/accumulation de FPCR/FPSR. La sonde utilise uniquement la mémoire de supervision et une échéance globale. Les sondes attestent uniquement cette initialisation bornée. La validation des charges Linux ARM64 KVM et Windows ARM64 WHP reste à établir ; les résultats natifs macOS figurent dans le [guide HVF](macos-hvf.md). Le programme comprend également la signature et l’authentification des adresses de retour A/B avec les clés désactivées, ainsi que les quatre formes BTI sur des pages non protégées.

La sonde exécute aussi deux fois `MRS CTR_EL0`, puis `DC CVAU`, `DSB ISH`, `IC IVAU` et `ISB`, en vérifiant la stabilité de la géométrie du cache et tout l’état. Checked EL0/EL1 admet les instructions originales, les options DSB de base nommées et seulement ISB SY. CTR provient du CPU virtuel choisi et peut varier selon le transport. Les cibles doivent désigner de la RAM ordinaire lisible avec les droits courants, y compris les adresses non alignées et les alias ; les autres sont refusées comme non prises en charge. La maintenance ne produit aucun événement de lecture/écriture de données. La projection assure la cohérence de l’exécution, sans modéliser les caches privés ni le SMP matériel parallèle. `NeverDAArch64CacheTests` vérifie l’état, les fins de pages en lecture seule, les refus, les arrêts, les contextes, les budgets et les mises à jour de code invité via des alias RW/RX traversant deux pages. Les hôtes KVM/WHP indisponibles sont explicitement ignorés.

L'initialisation native x64 KVM/WHP/HVF exécute `X64MachineProbe.def` dans des pages supervisor privées. Une échéance unique couvre NOP, l'addition FP32 arrondie vers l'infini positif, l'addition SIMD à deux voies, les lectures FS/GS et CS/SS/CR8 ; chaque pas compare tous les états scalaires, XMM, x87 physiques et de contrôle. Les sondes x64 et ARM64 exigent le bail exclusif d'exécution de la mémoire physique. `MemoryProjection` possède l'identité du cache (ISA, espace d'adresses, génération des mappings, privilège et variante du moniteur) et l'historique des racines validées par ISA. Les constructeurs invalident le cache avant toute réécriture : un remplacement échoué ne réutilise pas de tables partielles et les appelants ne fournissent pas de racines périmées. Les sondes attestent uniquement cette initialisation bornée. La validation des charges Linux ARM64 KVM et Windows ARM64 WHP reste à établir ; les résultats natifs macOS figurent dans le [guide HVF](macos-hvf.md).

Le décodeur XSAVE commun distingue l’état SSE initial standard et compacté. Si XSTATE_BV[1] est nul, les deux formats initialisent XMM ; le format standard lit et valide encore MXCSR, tandis que le format compacté l’initialise. `X64XsaveCases.def` fournit des dispositions indépendantes et des programmes XRSTOR hôtes originaux. `X64XsaveTests.cpp` vérifie l’atomicité des refus et compare les deux formats à l’exécution réelle, en préservant l’état FP/SSE de l’appelant. L’oracle est explicitement ignoré si l’architecture hôte ou la fonction d’instruction requise est indisponible.

`X64FPState.def` déclare les dispositions compactées AVX, AVX-512, CET_U/CET_S et AMX, avec alignement des composants sur 64 octets. Les données présentes doivent correspondre à l’état initial nul ; les composants absents et le remplissage ne définissent aucun état. Les bits de disposition fixent les décalages ; disposition inconnue, données non initiales ou longueur incorrecte échouent avant publication. `CompactedOffsetsFollowLayoutRatherThanPresentBits`, `WideLayoutIgnoresAbsentComponentsAndAlignmentPadding`, `InitialCETComponentsDoNotHideFPState` et `InitialWideComponentsDoNotHideFPState` couvrent les paquets WHP de 872 et 10752 octets. Ce transport n’autorise pas les instructions de ces extensions.

`WhpXsaveRegisters.def` complète les paquets XSAVE avec les registres de contrôle x87/SSE nommés. Le dernier opcode et les pointeurs d’instruction/données sont écrits explicitement puis relus sur l’hôte. Les champs nuls peuvent être complétés ; les conflits non nuls ou les contrôles communs incohérents échouent avant publication. `NamedMetadataRestoresOmittedPacketFields` vérifie ce cas en conservant toute la charge FP.

Les champs natifs `FOP/FIP/FDP` suivent les règles x87 de l’hôte. AMD peut les effacer sans exception non masquée en attente ; les instantanés conservent les valeurs observées. `X64MachineProbe.def` et les tests exacts NOP/contexte initialisent une exception cohérente en attente afin de comparer chaque champ valide sans masquer les écarts. La référence FXRSTOR64/FXSAVE64 du processus hôte vérifie les deux états ; les backends ne remplacent jamais les résultats hôte par les métadonnées d’entrée.

`NativeGuestRAMDistinguishesEntryFromCaptureLoss` compare FP/SSE complet sauvegardé en RAM par le FXSAVE64 invité et la capture XSAVE hôte. Les deux API vérifient l’installation directe et FXRSTOR64 invité, avec le réglage de sauvegarde des pointeurs par défaut puis celui pris en charge par l’hôte explicitement sélectionné. Le test distingue entrée, exécution et capture sans corriger les valeurs ; toute divergence échoue. La matrice couvre aussi une exception x87 non masquée en attente et consigne une référence FXRSTOR64/FXSAVE64 exécutée dans le processus hôte ainsi que le fournisseur du processeur, pour distinguer sauvegarde conditionnelle des pointeurs et transport WHP.

Le codec partagé `encodeX64XsaveState` / `decodeX64XsaveState` possède les paquets FP/SSE standard ou compactés, la rotation TOP physique, l'état initial des composants absents et la validation atomique. WHP utilise les API XSAVE complètes, préférant `WHvGetVirtualProcessorState` / `WHvSetVirtualProcessorState`, avec les anciennes API XSAVE comme voie de compatibilité. Les anciens registres x87 individuels ne remplacent pas les paquets complets. Les composants étendus non initiaux, en-têtes malformés, contrôles invalides et captures tronquées échouent explicitement. Les erreurs de mapping WHP conservent HRESULT, GPA et taille pour le diagnostic.

`CheckedX64Instructions.def` admet `MUL` non signé sur 8/16/32/64 bits et `CBW/CWDE/CDQE/CWD/CDQ/CQO` via le transport CPU existant. `NeverDX64IntegerTests` utilise les encodages et valeurs attendues indépendants de `X64IntegerCases.def` aux deux niveaux de privilège : préservation partielle des registres, extension par zéro sur 32 bits, deux moitiés du produit, résultats CF/OF définis et indicateurs inchangés après extension de signe. La multiplication en RAM ordinaire conserve les contrôles de droits sur toute la plage et les observateurs de lecture ; un défaut ou un arrêt demandé par un observateur préserve les registres de sortie implicites et PC. Les opérandes de périphérique restent non pris en charge. Ces cas exécutent aussi checked Unicorn ; les transports natifs indisponibles sont explicitement ignorés.

Les sept cas `X64Integer.BitScan*` vérifient, avec des encodages indépendants, les largeurs, sources nulles, alias de registres, drapeaux définis, lectures interpages, arrêts, fautes et rejets LOCK/périphériques. Aucune valeur portable n’est imposée aux sorties indéfinies. Ils couvrent les deux niveaux de privilège ; la validation native KVM/WHP exige les quatorze résultats du matériel correspondant. Les plateformes indisponibles sont explicitement ignorées.

`X64BitInstructions.def` autorise `BT/BTS/BTR/BTC` sur registres et RAM ordinaire à 16/32/64 bits. L’index de registre est signé à la largeur de l’opérande et sélectionne un mot entier ; l’immédiat reste dans le mot de base. La troncature à la largeur d’adresse précède l’ajout de la base FS/GS. Le processeur fournit CF et les valeurs écrites ; `RAMTransaction` garde le résultat privé jusqu’à son acceptation par les observateurs. Les permissions sont vérifiées sur toute l’étendue, y compris les allocations de pages distinctes et les alias. Arrêts, échecs de callbacks et accès refusés préservent CPU et RAM. LOCK est limité aux modifications mémoire naturellement alignées ; MMIO et SMP matériel parallèle restent exclus. `X64BitStringTests.cpp` compare des encodages indépendants à l’exécution x64 réelle et vérifie indices négatifs, troncature, franchissements de pages, annulation et formes LOCK invalides. Voir la [référence Intel](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html).

`X64StringInstructions.def` définit `MOVS/STOS/LODS` sur la RAM ordinaire en 8/16/32/64 bits ; `CLD/STD` ne modifie que la direction. Chaque élément REP valide tout son opérande avant observation et se valide à une frontière de reprise. Un défaut ultérieur conserve les éléments terminés ; un arrêt ou une exception de rappel laisse l’élément courant intact. FS/GS ne s’ajoute qu’à la source, après réduction de la largeur d’adresse. AL/AX préserve les bits supérieurs et EAX les met à zéro. Un REP de compte nul en adressage 32 bits exige des bits supérieurs de compte nuls, ainsi que ceux des adresses utilisées pour MOVS/STOS : les processeurs réels divergent autrement. REPNE sur MOVS/STOS/LODS et les opérandes de périphérique STOS/LODS restent exclus. `X64StringTransferTests.cpp` compare aux instructions natives indépendantes les largeurs, directions, chevauchements et comptes nuls ; il vérifie aussi permissions, alias, bouclage d’adresse, défauts et reprise. Le pilote WDK de ressources original exécute les quatre largeurs STOS/LODS via `driver_resource_strings.def`.

`X64StringInstructions.def` définit aussi `CMPS/SCAS` sur RAM ordinaire en 8/16/32/64 bits avec `REPE/REPNE`. Chaque élément valide toutes les lectures avant observation, actualise les six indicateurs arithmétiques et s’arrête à la première condition de fin. Un défaut de données restaure les indicateurs à l’entrée de ce REP ininterrompu, tout en conservant les pointeurs et le compteur des éléments terminés ; une reprise publique repart de l’état CPU publié. Arrêts et exceptions des observateurs ne modifient pas l’élément courant. Une fin anticipée ne lit jamais l’élément suivant. FS/GS ne concerne que la source CMPS ; SCAS conserve l’accumulateur et le registre source inutilisé. Périphériques et bits hauts ambigus à compteur nul en 32 bits restent exclus. `X64StringComparisonTests.cpp` compare instructions hôtes indépendantes, indicateurs, direction, alias, bouclage, permissions et reprise ; son oracle Linux x64 capture les registres au défaut réel. Le pilote WDK original exécute les deux répétitions conditionnelles aux quatre largeurs via `driver_resource_strings.def`. Voir la [référence Intel](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html). L’oracle natif Linux vérifie les fautes avant et après le premier élément. Il distingue la restauration des flags initiaux sur Intel des flags de la dernière comparaison observés sur AMD EPYC 7763 sous Hyper-V ([observations natives](https://github.com/NeverSight/NeverD/actions/runs/37202522130)) ; un fournisseur CPU inconnu provoque un échec explicite. Les invités checked restaurent les flags initiaux sur tous les backends.

Les CPU WHP vivants partagent une partition native ; sa fermeture finale et sa recréation utilisent le même verrou de registre. `WhpResourceCache.h` réutilise le VP 0 coopératif ; changer de CPU logique détruit d’abord ce VP et ses mappings. Les CPU parallèles conservent des VP et des plages GPA distincts. Chaque transfert de registres, opération XSAVE et annulation vise son propre VP. x64 conserve les fonctions XSAVE par défaut de l’hôte et vérifie la configuration effective avec `WHvGetPartitionProperty`. L’ordonnancement reste coopératif par défaut.

`NeverDX64FPTests` vérifie les 79 positions de corruption et exécute les instructions indépendamment assemblées de `X64ProbeCases.def` sur les transports natifs, avec une échéance unique et RAM invitée inchangée. `NeverDProjectionCacheTests` couvre appelants, ordre ISA, historique des racines, variantes privilège/moniteur, générations, identité des espaces et remplacement échoué. `NeverDRunControlTests` inclut `WhpXsaveTests.cpp` pour les paquets des API anciennes et modernes, chaque TOP, les tailles et l’état inchangé après erreur ; ces tests de protocole en mémoire ne constituent pas une preuve WHP native. Les transports natifs indisponibles sont explicitement ignorés.

Les diagnostics XSAVE distinguent requête de taille, préparation locale et décodage du paquet capturé. Ils conservent le nom API, les tailles retournée et allouée ainsi que des métadonnées limitées d’en-tête et de contrôle, avec des attentes indépendantes dans `WhpHostFailureCases.def`, sans afficher les données des registres invités. `InvalidInputReportsPreparationWithoutHostMutation` vérifie aussi qu’une entrée refusée ne provoque aucun appel hôte ni modification de son paquet. Le codec ISA commun reste l’unique autorité de validation.

Les erreurs hôte WHP lors des requêtes de capacités, de la configuration des partitions/CPU virtuels, du transfert des registres/XSAVE et de l’exécution conservent le HRESULT et le nom d’API déclaré dans `WhpProtocol.def` ; les échecs de requête de capacités conservent le résultat typé d’indisponibilité. `WhpHostFailureCases.def` définit des attentes indépendantes pour les erreurs hôte simultanées à une annulation et les échecs de requête, d’installation et de capture XSAVE modernes ou anciens. Le CI Windows ciblé exige 210 succès natifs : 16 cas de mappage, deux de démarrage, dix FP/contexte, sept CPU partagés, huit entiers et les deux variantes API de `NativeInstallRetainsFPStateBeforeAnyGuestExecution`. Ces dernières comparent FP/SSE complet et métadonnées lues séparément avant toute exécution invitée. Toute inscription manquante, tout test ignoré, désactivé ou non exécuté fait échouer l’audit des preuves natives. Les 26 contrôles supplémentaires couvrent tous les cas de `X64BitStringTests.cpp` aux deux niveaux de privilège. Windows PE64 exige 67 cas de processus WHP et onze cas indépendants avec Windows natif.

`NeverDMemoryLifecycleTests` se construit indépendamment d’Unicorn, y compris dans les configurations natives seules. Les cas de projection et de périphériques propres au logiciel sont explicitement ignorés si Unicorn est désactivé ; les cas de CPU partageant la RAM sur l’hôte correspondant restent enregistrés. `WhpMemoryTests.cpp` isole l’API mémoire native avec 16 cas de `WhpMemoryCases.def` : taille d’une page ou de la projection, allocations partagées ou indépendantes, octets non touchés ou résidents, présence ou absence du premier processeur virtuel. Chaque cas conserve deux propriétaires logiques, alterne plusieurs fois leur partition mappée, détruit le propriétaire inactif et vérifie que le mapping restant fonctionne sans recréation. Une erreur réelle conserve son HRESULT et fait échouer le test ; cette preuve de l’API mémoire ne prouve pas l’exécution d’instructions.

`X64MachineProbe.def` identifie l’instruction de démarrage en échec et toutes les différences de scalaires, TLS, privilège, contrôles x87, voies FP physiques et mots XMM, avec valeurs attendues et observées. `DiagnosticIdentifiesStepFieldAndBothValues` vérifie des messages attendus indépendants. La comparaison reste exacte : le diagnostic distingue une perte de transfert d’un problème d’exécution sans valider une sonde native ayant échoué.

`WhpResourceTests.cpp` couvre la réutilisation, la destruction avant remplacement, la reprise après échec et les courses entre échéance et arrêt. `LogicalCPUSwitchingRestoresPhysicalFPAndTLS` alterne deux machines dans les deux modes de privilège, vérifie leurs états physiques x87/XMM et FS/GS indépendants, puis reprend la survivante après destruction de sa paire. La CI Windows exige les deux cas WHP.

`NEVERD_ENABLE_SEMANTIC_TESTS`, activé par défaut (`ON`), contrôle le groupe de tests de `unittests/semantic` et ses cibles agrégées. Pour construire les tests CPU natifs sans Unicorn, conserver `BUILD_TESTING=ON` et définir `NEVERD_ENABLE_SEMANTIC_TESTS=OFF` ainsi que `NEVERD_EMULATION_BACKEND_UNICORN=OFF`. Les tests natifs KVM/WHP restent disponibles, y compris avec Windows ARM64/MSVC et les en-têtes SDK appropriés. Activer Unicorn sous Windows ARM64 exige toujours une chaîne ARM64 LLVM-MinGW. Cette séparation de construction ne constitue pas une validation native ARM64.

Le CI CPU natif initialise les sources Capstone à la révision fixée et utilise le paquet LLVM précompilé vérifié. Avec `NEVERD_ENABLE_SEMANTIC_TESTS=OFF` et l’adaptateur Unicorn désactivé, la configuration, la compilation et l’édition de liens des tests CPU ne nécessitent aucune source Unicorn. Les signatures et le corpus externe ne sont pas requis. Le CI par défaut conserve le groupe complet de tests sémantiques.

Le profil manuel `native_cpu_only` de `ci.yml` sélectionne Windows x64 avec `native_cpu_backend=whp` (par défaut), ou Ubuntu x64 avec `native_cpu_backend=kvm`. `NativeCPUTests.def` partage les exigences CPU/processus et déclare séparément les cibles et cas propres aux transports. `run_native_cpu_ci.py --require-whp` ou `--require-kvm` vérifie l’hôte, construit toutes les cibles avant CTest et conserve inventaire, JUnit, journaux et décompte des résultats. Tout cas obligatoire absent ou ignoré échoue même si CTest réussit. La CI désactive Unicorn ; `--with-drivers` exige le même corpus aux adresses originales et relocalisées sur le transport choisi. Compilation et sondes d’initialisation ne prouvent ni l’exécution invitée ni la validation ARM64. Le profil Ubuntu utilise les paquets amont signés Clang/LLD 21 ; les déclarations CR8 de Clang 18/19 sont incompatibles avec les en-têtes WDK épinglés. La validation native Linux utilise CMake 4.2.3. `NeverDNativeDriverTests` sélectionne `NO_PRETTY_VALUES` pour conserver dans CTest les noms de cas déclarés, indépendamment du rendu diagnostique des paramètres.

Avant la construction, la CI native exécute `sccache --zero-stats`. Si la sonde échoue, les lanceurs des compilateurs C et C++ sont désactivés, en conservant la configuration des compilateurs et tous les tests obligatoires. Les échecs de configuration ou de compilation restent fatals.

La validation KVM exige l’annulation d’un véritable vCPU sans sortie spontanée et 48 résultats de transfert d’état issus de `KvmStateTransferCases.def`, dont la capture par ioctl et l’échec des requêtes de capacités facultatives. Les autres modes de registres synchronisés s’exécutent si l’hôte les prend en charge, sinon leur omission est explicite. Les noms stables des paramètres ne dépendent ni des numéros ioctl ni du format des tuples. Les tests de protocole complètent l’exécution native sans la remplacer.

`native-host-probe.yml` exécute le programme autonome `probe_native_host.py` sur les runners hébergés Linux et Windows x64/ARM64. `NativeHostProbe.def` déclare l’ordre des preuves de capacités, de création VM/vCPU et de libération. Les rapports conservent les empreintes des sources/binaires, l’ISA native et chaque code d’état. `setup_ready` atteste uniquement la préparation ; aucune instruction invitée ne s’exécute. Les capacités API/périphérique absentes donnent `unavailable` ; les erreurs de compilation, préparation, libération, délai ou format des preuves font échouer le job. La disponibilité ARM64 doit être observée à chaque exécution ; ce test ne valide pas les charges ARM64. Les deux workflows Linux utilisent `prepare_kvm_ci.py` pour donner au seul compte du runner hébergé l’accès au périphérique caractère KVM existant, en conservant son identité et ses permissions. Les machines locales ou autohébergées sont refusées et aucun périphérique absent n’est créé.

`windows-alignment-oracle.yml` utilise `check_windows_alignment.py` et `WindowsAlignmentCases.def` pour recueillir 72 observations originales d’exceptions Windows x64 : neuf formes SSE alignées, chacune dans sept cas d’adresse/droits non alignés et un cas témoin aligné sur une page inaccessible. Les codes, paramètres, PC fautifs, contextes sauvegardés, sorties brutes et empreintes des sources/binaires sont conservés ; les entrées et la RAM doivent rester inchangées. Ces observations établissent uniquement le comportement du système ; elles ne valident pas l’exécution KVM/WHP et n’ajoutent pas de prise en charge SEH.

Avec `native_cpu_only=true`, `native_driver_tests=true` active `NeverDNativeDriverTests` sans Unicorn. Avant la configuration, `build_wdk_driver_fixtures.py` vérifie le SHA-256 intégral des paquets Microsoft officiels WDK/SDK 10.0.26100.6584 et reconstruit 68 images de pilotes normales/CFG/DBG depuis les sources originales. `WDKDriverFixtures.def` déclare les paquets, les arguments de compilation et d’édition de liens et les associations des fixtures. Les fichiers Microsoft non modifiés et leurs licences restent dans les répertoires locaux de compilation/cache ; la CI ne publie que les métadonnées et journaux de compilation. Le manifeste conserve versions des outils, commandes, empreintes des sources/en-têtes et empreintes des images produites.

`NativeDriverTests.def` exige 270 résultats WHP pour les 135 charges de `DriverBuiltinImages.def` et `DriverBackendParityCases.def` : 27 images intégrées, 68 images WDK et 40 scénarios de requêtes, aux adresses initiales et relocalisées. L’inventaire obligatoire complet est `5085 CPU + 270 WHP + 32 SEH + 77 scheduling + 30 wait sets + 29 driver UNPACK + 6 clock reads + 4 image memory checks + 6 CPUID + 7 kernel snapshots + 10 pool captures + 4 DriverEntry caller checks + 126 driver environment checks + 116 driver API checks = 5802`. Les 30 contrôles d’ensembles d’attente comprennent seize cas de modèle portables et quatorze cas de pilotes natifs originaux. `run_native_cpu_ci.py --with-drivers` conserve les identités exactes et preuves JUnit avec Unicorn désactivé. Tout fixture requis absent ou ignoré fait échouer cette validation facultative ; les builds ordinaires gardent les fixtures externes facultatifs. Les images fixes conservent leur rejet de relocalisation attendu. L’exécution native de guests ARM64 reste non vérifiée.

L’inventaire WDK compile aussi `driver_device_queries.c`, `driver_file_objects.c` et `driver_file_handles.c` en versions normale et CFG. `DriverDeviceQueryTests.cpp` et `DriverFileObjectTests.cpp` réutilisent les assertions des appelants portables pour les références retenues, CREATE en échec, identité du processus, dernier handle CLEANUP et CLOSE différé, sur les deux contrats, bases et ordonnancements. Les trois familles sont obligatoires en natif ; l’inventaire découvre indépendamment les sources `NEVERD_WDK_FIXTURE` pour détecter une compilation WDK omise.

`InterruptionRetainsPhaseCauseDeadlineAndLease` injecte expiration, arrêt et combinaison des deux avant deux instructions initiales distinctes. Le test vérifie la phase exacte, la durée de vie du message possédé, le type et les causes de l’erreur, une échéance inchangée et la libération de la mémoire. Les vrais échecs de transport et les divergences d’état restent distincts. Le budget de validation initiale x64 native est `5 s` ; les échéances invitées et marges de pas unique restent inchangées.

`WhpResourcePolicy.def` accorde à la création des ressources WHP x64 et ARM64 un délai distinct de `30 s` avant la validation ISA. La configuration synchrone de l’hôte est contrôlée par rapport à cette échéance avant publication de la ressource. Les sondes d’instructions et les délais invités ordinaires gardent leurs limites. `WhpResourceTests.cpp` vérifie le type et les causes des interruptions d’initialisation, la destruction après annulation, la priorité des erreurs hôte et les délais d’exécution ordinaires inchangés.

`X64PopFlagsTests.cpp` vérifie les deux privilèges et `driver-strict` : 256 images autorisées et deux états initiaux, neuf encodages, 64 bits d’entrée, alias en lecture seule ou exécutables, fautes entre pages et réparation, arrêt/échec des observateurs, rejet des piles de périphériques et limites des instructions natives suivantes. `X64PopFlagsOracle` exécute indépendamment les instructions originales sur x64 et vérifie CPL3/IOPL0 et la consommation exacte de pile. `driver_resource_flags.def` fait définir, effacer puis restaurer les indicateurs au pilote WDK original avec les deux largeurs. Les états entier/contrôle/x87/SSE restent complets ; ces tests ne prennent pas en charge TF/NT/AC/ID invités et ne prouvent pas l’exécution ARM64 native.

`X64StatusFlagsTests.cpp` couvre `CLC/STC/CMC`, `LAHF/SAHF`, les 256 entrées AH et combinaisons de flags admises, tous les REX, l’état CPU complet, la mémoire inchangée, les arrêts/erreurs d’observation, les contextes et la reprise ADC/stockage native. LOCK invalide est refusé sans effet. Un oracle natif indépendant vérifie 24 préfixes après contrôle CPUID. Les pilotes WDK de ressources exécutent les cinq instructions, ajoutant 22 résultats natifs obligatoires. Les hôtes/ISA indisponibles restent explicitement ignorés. Le profil Unicorn portable exécute les sept mêmes cas ; les tests directs de la dépendance couvrent AH et LOCK en 16/32/64 bits, les registres REX explicites et le refus en mode long sans la fonctionnalité requise.

`X64UserProcessorTests.cpp` vérifie le processeur que `checked-user-x64-v1` présente sur KVM, WHP et checked Unicorn par rapport à une lecture indépendante de `X64UserProcessor.def` : dix feuilles CPUID avec des bits hauts d'EAX et ECX initialisés, l'état complet des registres sans accès mémoire, CPUID avec REX, RDTSC après un nombre connu de pas retirés, éléments REP et instruction de service prise en charge compris, et RDSSPD/RDSSPQ comme NOP. Les préfixes REP, de taille d'opérande et de segment sur CPUID sont rejetés avant tout effet, et le profil superviseur ainsi que `driver-strict` natif rejettent toujours CPUID. Chaque fonctionnalité signalée au-delà de la base x86-64 doit nommer des instructions que l'inventaire publié de `checked-user-x64-v1` admet, et les instructions x87 et MMX de la base doivent toujours s'arrêter. Les transports natifs indisponibles sont ignorés explicitement.

`X64UserStateTests.cpp` vérifie FXSAVE et FXRSTOR sous `checked-user-x64-v1` sur KVM, WHP et Unicorn vérifié. Une sauvegarde écrit la disposition des pointeurs 32 bits d’un état qu’aucune instruction x87 n’a touché, avec opcode et pointeurs nuls, et laisse les octets 416–511 inchangés ; une restauration charge une image qu’une sauvegarde ultérieure reproduit. Une zone non alignée lève #GP et une zone qui déborde sur une page non projetée provoque une faute de page, toutes deux avant tout effet. Une restauration refuse un opcode, un pointeur d’instruction ou un sélecteur de données non nuls et une exception SIMD non masquée que le transport ne peut pas livrer précisément, et lève #GP pour un bit réservé de MXCSR. Les préfixes REP et de taille d’opérande, FXSAVE64 et le contrat superviseur restent refusés.

`X64DoubleShiftTests.cpp` couvre tous les comptes imm8/CL admis, les registres partagés/étendus, les flags définis, les observations RAM entre pages, l’annulation, les défauts de permission/mappage/périphérique, le refus de LOCK/comptes indéfinis, les contextes et la reprise ADC native. Un oracle indépendant vérifie 5 184 exécutions originales ; douze sondes WDK couvrent les registres et RAM. Le contrôle natif ajoute 145 résultats obligatoires.

`X64ScalarShiftTests.cpp` vérifie tous les comptes sur un octet, les deux retenues entrantes, les opérandes nuls, entièrement à un et signés, les formes implicites à un, les alias AH/SPL et du registre compteur, l’état CPU complet, les plages RAM exactes, l’annulation des observateurs, les fautes et la reprise de contexte. Un oracle natif indépendant vérifie 65,536 exécutions. Le pilote de ressources WDK ajoute 72 sondes originales. Le contrôle KVM/WHP exige 769 résultats pour cette famille. Seul un compte masqué nul garantit la préservation de tous les drapeaux. Une rotation complète non nulle de l’anneau de retenue `RCL/RCR` préserve l’opérande et CF mais laisse OF indéfini ; l’oracle exclut uniquement ce bit indéfini.

`X64LoopTests.cpp` couvre 21 encodages originaux, le débordement circulaire des compteurs, les cibles relatives signées au-delà de 4 GiB, la préservation de l’état CPU/RAM complet, l’annulation des observateurs, les instructions réparties entre pages indépendantes, les fautes de lecture de cible et la restauration du contexte. Une instruction incomplète est rejetée avant exécution ; une faute sur sa cible conserve le compteur et le PC de la branche exécutée. Le pilote WDK ajoute 12 sondes originales. KVM/WHP exigent 379 résultats pour cette famille dans les contrats superviseur, utilisateur et pilote. L’oracle des instructions hôtes originales exécute jusqu’à 1,008 cas et en rapporte le nombre. Les branches AMD prises avec `66H` visent la mémoire basse réservée par le système hôte ; ces formes sont donc exécutées dans la matrice invitée avec des cibles basses explicitement mappées. Les largeurs Intel/AMD et la priorité de REX.W sont vérifiées séparément.

`X64BranchTests.cpp` vérifie les 16 conditions Jcc et JMP relatif, neuf séquences de préfixes, les formes courtes/proches, les cibles relatives signées au-delà de 4 GiB, l’état CPU/RAM complet, les arrêts/erreurs des observateurs, le décodage entre pages, les fautes de lecture à la cible et la restauration du contexte. La référence indépendante Intel exécute 9,792 instructions originales ; les formes AMD à cible basse restent dans les tests invités. Les deux modèles testent les octets complets/tronqués et les sondes natives vérifient l’échec de publication. Quatre sondes WDK originales couvrent la politique des pilotes. Chaque porte KVM/WHP ajoute 274 résultats obligatoires. Le modèle logiciel AMD ne prouve pas l’exécution native AMD ou ARM64.

`X64StackTests.cpp` couvre 42 encodages dans neuf familles : largeurs, adresses, état complet, ordre des observateurs, annulation, permissions, frontières de pages, alias physiques, réparation des fautes, rejet des périphériques et restauration du contexte. Un oracle hôte indépendant exécute les instructions originales ; six sondes WDK vérifient le chemin pilote. Chaque porte native KVM/WHP ajoute 1135 résultats obligatoires. Les transports indisponibles restent explicitement ignorés hors de leur porte native obligatoire.

`X64FrameExitTests.cpp` couvre 14 encodages de `LEAVE`, l’ordre effectif des préfixes, l’adressage RBP complet, tous les registres, les alias en lecture seule, les fautes et réparations de cadres traversant une page, les privilèges, les observateurs, les adresses invalides, le refus des périphériques et la reprise du contexte. Un oracle hôte indépendant exécute 42 instructions originales ; cinq sondes WDK vérifient l’exécution des pilotes. Chaque validation native ajoute 379 résultats obligatoires.

`X64FrameEntryTests.cpp` couvre 14 encodages, imbrication, recouvrement, alias physiques, vérifications en écriture seule, fautes interpages et réparation, annulation, privilèges, préfixes refusés et reprise de contexte. Des oracles hôtes indépendants comparent les octets de pile et les registres sur 882 exécutions réussies et 84 fautes sous Linux x64. Deux tests de transport injecté distinguent abandon sur annulation/erreur et publication sur faute architecturale. Six sondes WDK exécutent les instructions originales dans le pilote. Les contrôles natifs ajoutent 508 résultats obligatoires KVM et 507 WHP.

`DriverSIMDSEHTests.cpp` exécute huit défauts SSE originaux avec quatre dispositions prises en charge et un rejet de modification x87, deux contrats natifs, les images WDK normales/CFG et deux adresses. Dix résultats par backend et trois contrôles purs des enregistrements SSE noyau sont obligatoires. `driver_seh_simd.def` définit cas et modes ; les tables de déroulement asynchrone couvrent la fonction fautive. Le noyau Microsoft 10.0.26100.9549 fournit une référence indépendante : 107,744 classifications et 8,192 restaurations par exécution isolée des chemins d’instructions. Cela ne constitue pas une exécution de pilote dans un noyau Windows complet ; KVM/WHP ARM64 natifs restent non vérifiés.

Les plages C SEH restent semi-ouvertes. Une cible valide de `__C_specific_handler` peut se trouver dans sa plage protégée : [LLVM 20.1.8](https://github.com/llvm/llvm-project/blob/llvmorg-20.1.8/llvm/lib/CodeGen/AsmPrinter/WinException.cpp#L600-L608) émet `EndLabel + 1` comme borne de fin. Le modèle Windows conserve ces bornes et vérifie séparément que la cible est exécutable, appartient à la fonction et correspond à la continuation, y compris après relocalisation. `KernelSEHContinuationCases.def` conserve la disposition de la fixture originale ; `ScopeEndLabelMayOverlapTheHandlerLandingPad` couvre les gestionnaires constants et les filtres. Les tests associés vérifient la borne exclusive et le rejet des cibles invalides sans consommer l’état de dispatch. Ces contrôles purs s’exécutent dans `NeverDNativeDriverTests` avec Unicorn désactivé.

Le déroulement vers une cible utilise aussi la borne brute : un `finally` dont la plage contient encore la cible du gestionnaire n’est pas quitté. `FinallyRespectsRawScopeEndAtHandlerTarget` vérifie les deux côtés de cette limite et les compare directement à `ntdll.dll!__C_specific_handler` sous Windows x64. NeverD ne répare pas les plages produites par le compilateur. Les builds Clang 20/21 de la fixture originale renvoient un échec invité dans les modes `T` et `J`, car la borne décalée inclut la cible choisie ; Clang 23 exécute les deux nettoyages. Le [changement LLVM #144745](https://github.com/llvm/llvm-project/pull/144745) supprime l’ancien biais `+1`. Ces résultats propres au compilateur sont distincts des pannes du backend.

L’inventaire couvre tous les programmes C WDM/KMDF originaux et tous les chemins WDK optionnels de CMake. Chaque `driver-*-scenario.json` publié possède des cas normal et CFG dans `DriverBackendParityCases.def` ; une liaison source, compilation ou scénario manquante fait échouer les tests d’inventaire. `Original` efface l’adresse imposée par le scénario et vérifie la base préférée de l’image ; `Rebased` vérifie la base relocalisée déclarée. Le scénario IRP appartenant au pilote annule volontairement une requête enfant : `DriverNativeOutcomes.def` conserve donc son échec global attendu après un nettoyage réussi.

```bash
python3 scripts/build_wdk_driver_fixtures.py \
  --output build-driver-fixtures --cache build-driver-packages
cmake -S . -B build-native -G Ninja \
  -C build-driver-fixtures/fixtures.cmake \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
  -DNEVERD_ENABLE_DRIVER_EMULATION=ON \
  -DNEVERD_ENABLE_SEMANTIC_TESTS=OFF \
  -DNEVERD_EMULATION_BACKEND_UNICORN=OFF
```

`NeverDAArch64StateTests` vérifie la corruption de chaque champ scalaire et des deux mots de chaque vecteur, les changements de privilège, l’absence d’exécution flottante et la conservation des diagnostics de transport. `NeverDAArch64FPTests` exécute `OriginalProgramChecksCompleteStateAndOneDeadline` aux deux privilèges sur les transports réels avec les instructions assemblées indépendamment dans `AArch64ProbeCases.def`. Le test déplace ces mots indépendants du PC vers le code invité sans ouvrir les pages de supervision à l’utilisateur. Unicorn et les omissions natives explicites ne remplacent pas la preuve de démarrage ARM64 natif.

`CheckedAArch64Instructions.def` et `AArch64InstructionEffects` admettent à EL0/EL1 un sous-ensemble borné FP32/FP64, comparaisons, déplacements et SIMD à largeur fixe. FPCR conserve quatre modes d’arrondi, FZ et DN ; FPSR conserve les statuts cumulés et QC. Les bits non pris en charge sont rejetés avant mutation. FP16 arithmétique, SVE/SME, exceptions non masquées, extensions optionnelles et formes absentes échouent explicitement. Cela n’ajoute ni chargement des pilotes Windows ARM64 ni nouvel environnement OS.

`AArch64InstructionEffects` possède les empreintes RAM scalaires et FP/SIMD simples ou par paires, jusqu’à 128 bits par opérande. L’espace partagé vérifie chaque page avant l’entrée ; `RAMTransaction` ne valide que les écritures physiques déclarées complètes. Un observateur de 128 bits reçoit deux mots ordonnés de 64 bits avant les effets. Arrêts et fautes préservent RAM, vecteurs et mise à jour d’adresse. Le même numéro Xn/Vn est permis ; les paires dont l’adresse boucle sont rejetées. `NeverDAArch64MemoryTests` utilise `AArch64CrossPageCases.def` et `AArch64VectorMemoryCases.def` indépendants.

`NeverDAArch64StateTests` vérifie les 71 lectures de l’état complet aux deux privilèges, normalisation, lecteurs absents et reprise. `NeverDAArch64FPTests` exécute les instructions originales de `AArch64FPCases.def` : tous les éléments vectoriels, arithmétique empaquetée, FP scalaire/vectoriel, quatre arrondis, FZ/DN, FPSR cumulé, contextes et rejets. `NeverDAArch64MemoryTests` vérifie chaque décalage interpage, ordre/arrêt des observateurs, permissions, alias et entrées vectorielles restaurées. `NeverDUnicornStateTransferTests` (`UnicornStateTransferCases.def`, `CapturesDeclaredWidthsWithoutStaleUpperBits`) injecte chaque échec de lecture scalaire/vectorielle après exécution réelle. Les transports natifs absents sont explicitement ignorés ; ces preuves ne remplacent pas une exécution ARM64 KVM/WHP native.

`NeverDAArch64MemoryTests` couvre 18 formes scalaires/par paires avec Unicorn, KVM et WHP aux deux niveaux de privilège : chaque décalage entre pages, signe et largeur, ordre des observateurs, seconde page interdite ou absente, consommation explicite du défaut et nouvel essai, alias physiques répétés et restauration du contexte après remplacement des alias. L’ancien rejet d’un chargement valide entre pages a été reproduit avant modification. Les transports indisponibles sont explicitement ignorés ; Unicorn et la compilation croisée ne remplacent pas une preuve native ARM64 KVM/WHP.

`NeverDDriverGuardMetadataTests` (`DriverGuardCases.def`) vérifie les métadonnées CFG inactives sans indicateur, les pointeurs de repli inchangés aux deux adresses de chargement, les emplacements/cibles invalides et les relocalisations manquantes. Ses cas utilisent explicitement Unicorn/KVM/WHP avec `driver-strict` et `checked-x64-v1` ; chaque moteur indisponible est ignoré séparément. `DriverPublicCLICases.def` sélectionne `--backend unicorn` pour comparer la CLI à l’API C v1 compatible. Les choix natifs et `auto` conservent leurs tests publics distincts, sans repli silencieux lorsque l’API hôte est indisponible.

Unicorn vérifié utilise `MachineRunControl` : une seule allocation couvre maintenance ARM64, exécution invitée et capture complète de l’état. `UC_HOOK_CODE` contrôle le jeton d’arrêt emprunté et l’échéance à l’entrée de l’instruction. L’appel synchrone libère l’emprunt du hook avant son retour, mais le pas machine conserve le contrôle jusqu’à la publication. Unicorn et WHP préparent tout l’état CPU et vérifient le même contrôle avant de publier un pas réussi. WHP crée son allocation une fois avant la préparation. Une exception CPU x64 authentifiée prime sur un arrêt reçu pendant la capture. La transaction RAM vérifiée abandonne les écritures spéculatives si la capture est annulée ; le contrat logiciel non restreint reste inchangé. `MachineInterruptedError` distingue une annulation confirmée d’un échec hôte ou de capture. Le CPU vérifié commun renvoie `Stopped` ou `Deadline`, conserve CPU/RAM et permet la reprise ; les vrais échecs restent `BackendFailure` même avec un arrêt simultané.

Régressions de capture : `NeverDUnicornStateTransferTests`, `NeverDUnicornMachineControlTests`: `StopDuringCaptureCannotPublishAndAllowsRetry`, `ExpiredCaptureCannotPublishAndAllowsRetry`, `CompletedStoreCannotPublishCancelledCapture`, `StopDuringCaptureCannotHideRealGuestException`. `UnicornPublicCapture.CancellationKeepsTypedExitStateAndRAMConsistent`; `NeverDKvmStateTransferTests`: `PublicCancellationRetainsStateRAMAndFailurePriority`.

`NeverDUnicornMachineControlTests` utilise les instructions de stockage originales de `UnicornMachineControlCases.def` sur de vrais moteurs x64 et ARM64 aux deux privilèges. `RejectedEntryPreservesStateAndRAMAndAllowsRetry` vérifie l’annulation avant le pas, l’arrêt ou l’expiration à l’entrée invitée réelle, la conservation de l’état d’entrée complet et de la RAM, puis un stockage réussi. Son wrapper d’entrée réservé aux tests ne nécessite pas d’hyperviseur et ne prouve pas l’exécution native ARM64/WHP.

`RunDeadline::invoke` refuse une entrée WHP déjà arrêtée ou expirée avant l'appel hôte, conserve le résultat hôte réel pendant l'annulation et attend la fin des rappels d'interruption avant de libérer le jeton emprunté. KVM et WHP valident l'état privé entièrement capturé sur le thread appelant détenteur du bail d'exécution, avant de classer un arrêt ou une échéance simultanés. Les erreurs réelles d'hôte ou de capture et les exceptions CPU x64 authentifiées restent prioritaires. Un état ordinaire réussi reste privé jusqu'à la fin des contrôles d'annulation ; une interruption acquittée abandonne les effets CPU/RAM spéculatifs et autorise une nouvelle tentative. Préparation, exécution native et capture partagent un seul délai de grâce par pas. Ce contrôle est coopératif et ne garantit aucune limite stricte en temps réel.

`NeverDRunControlTests` comprend les tests portables `NativeEntryTests.cpp` et, sous Windows avec WHP, `WhpEntryControlTests.cpp`. Des rappels hôtes en mémoire vérifient refus d'entrée, nouvelle tentative, annulation tardive, conservation des erreurs, priorité du résultat et durée de vie acquittée, sans Hyper-V. `NeverDKvmRunTests` contrôle la finalisation sur le thread appelant, la priorité des erreurs et le refus de réentrée. Les tests réels `NeverDKvmStateTransferTests` exécutent les instructions originales de `KvmStateTransferCases.def` ; `ActualCPUExceptionOutranksStopDuringCapture` et `PublicCPUExceptionOutranksStopDuringCapture` arrêtent après lecture réelle des registres/XSAVE et préservent l'exception de division, le contexte initial, la RAM et la reprise explicite. Les tests portables sous ABI Windows avec Wine prouvent seulement le contrôle et les threads, pas l'exécution WHP native. Les transports natifs indisponibles restent explicitement ignorés.

`NeverDInstructionFetchTests` exécute des programmes checked x64/ARM64 via Unicorn, KVM et WHP en modes superviseur et utilisateur. `InstructionFetchCases.def` couvre les formes d’opérandes, les branches relatives, les écritures invité/hôte par alias de code, la restauration du contexte, le retrait des permissions, les pages à stockage distinct, la lecture anticipée en fin de page, les encodages invalides ou tronqués et le rejet des appels récursifs. La CI Windows native exige la réussite de tous les cas WHP x64. Les couples hôte/ISA indisponibles sont explicitement ignorés ; l’exécution ARM64 portable ne prouve pas le support ARM64 natif.

`RepeatedOperandsSurviveCodeWorkingSetEviction` répète les vérifications des opérandes, des hooks mémoire et des branches relatives avant et après un ensemble de code plus grand. L’exécution vérifiée ne réutilise les métadonnées Capstone possédées et bornées que si les octets actuels correspondent. Chaque étape relit les octets et vérifie les droits d’exécution ; les détails complets des opérandes et les alias du décodeur sont conservés.

`WhpStateTransferTests.cpp` injecte des transferts pour les deux générations XSAVE : groupes modifiés, capture complète, remplissage ignoré, échecs partiels, annulation, priorité des exceptions et remplacement de partition. `ContinuedStepsReuseCapturedRegistersAndFP` compte les installations évitées ; `PartialTransferFailuresPreserveStateAndForceFullRetry` exige une restauration complète. Ce sont des contrôles de protocole ; les suites natives FP, transitions, pilotes et ring3 restent nécessaires.

`CancelledDirectRunPublishesACompleteBoundary` vérifie un état complet lors de l’annulation confirmée d’une exécution directe. `FailedDirectCapturePreservesStateAndForcesFullRetry` exige de préserver l’état de l’appelant si la capture des registres, de XSAVE ou des métadonnées échoue pendant l’annulation, puis de tout réinstaller au nouvel essai. Aucune génération de l’API ne doit publier un préfixe partiel de registres.

`WhpStateTransferCases.def` couvre aussi chaque préfixe partiel de la capture combinée de 32 registres et les conflits des sept champs de métadonnées. Les deux générations XSAVE doivent préserver l’état appelant et imposer une restauration complète au nouvel essai. La suite vérifie une seule lecture de registres par pas et la récupération des métadonnées omises par XSAVE à partir de cette lecture.

`windows-pe64-v1` prend en charge des processus console Windows x64/ARM64 bornés avec PEB/TEB, TLS statique et dynamique, `DllMain`, API Win32 nommées et graphes DLL explicites sans cycle. Les modules invités acceptent les imports de code/données par nom ou ordinal, DIR64, les exports redirigés et les véritables listes du chargeur. `LoadLibraryA` / `LoadLibraryW`, `FreeLibrary` et `GetProcAddress` utilisent le catalogue configuré. CRT/GUI, SEH utilisateur ARM64 fondé sur les cadres de pile, threads et compatibilité Windows générale restent inachevés ; les preuves natives ARM64 KVM/WHP manquent encore.

Les octets d’entrée et les étendues cumulées des images partagent chacun `memory_limit` ; le runtime compte aussi dans le budget image. La préparation partage 65,536 enregistrements, 64 MiB de lectures de métadonnées, des noms bornés et l’échéance du travail, sans garantie stricte pour les E/S hôtes. Le fixture original EXE→DLL→DLL vérifie rebasage, ordinaux, données partagées, identité API, `MEM_IMAGE`, listes et attach/detach TLS de l’EXE. `NeverDWindowsProcessTests` inclut l’oracle Windows natif, `NeverDPEProgramExportsTests` les métadonnées invalides et budgets, `NeverDProcessPublicTests` la parité C ABI/CLI. Les transports indisponibles sont explicitement ignorés.

`WindowsProcess.ClockServicesUseConsistentUnitsAndPreserveLastError` exécute les appels PE x64/ARM64 originaux à `QueryPerformanceFrequency`, au compteur monotone, à FILETIME, aux ticks cycliques et au délai relatif. `WindowsProcess.UnmodeledDelaysStopWithoutClaimingCompletion` vérifie le refus avant achèvement des attentes alertables, des dates absolues positives et de l’intervalle INT64_MIN. `NativeWindowsOracleRunsTheSameExecutable` exécute aussi le scénario temporel réussi directement sous Windows ; les deux régressions invitées sont obligatoires pour KVM/WHP sans Unicorn. Le programme original pollue explicitement les bits inutilisés du registre `BOOLEAN` et emploie des constantes de type 64 bits, préservant l’époque et INT64_MIN dans l’ABI Windows.

`ARM64 native backend build` compile `NeverDEmulationNative` avec Unicorn désactivé sur `ubuntu-24.04-arm` (KVM) et `windows-11-arm` (WHP), à partir des sources LLVM épinglées. `audit_native_backend_build.py` contrôle chaque source native déclarée, la définition active du backend, la commande de compilation, l’objet ARM64 ELF/COFF et ses empreintes. `probe_native_host.py` consigne la disponibilité de l’initialisation de l’hôte et la libération des ressources ; les fonctions indisponibles sont explicites et les erreurs d’initialisation font échouer le travail. Cela vérifie la compilation et l’initialisation de l’hôte ; l’exécution de l’invité reste non vérifiée. `NeverDCapstoneCompilerOptions.inc` réserve l’option de diagnostic des qualificateurs aux compilations C avec Clang ; GCC et MSVC conservent leurs propres règles d’avertissement. `arm64-native-build.yml` sélectionne ces compilations de composants ARM64 et sondes d’initialisation sans le profil complet de validation CPU x64. Les audits normalisent les racines des sources et de compilation avant de comparer les chemins, y compris les alias Windows 8.3. Le travail de composants ARM64 active explicitement le backend KVM ou WHP choisi avant l’audit de compilation.

`WindowsTestExecution.def` sélectionne la comparaison Unicorn ARM64 `WindowsExclusive` pour `RUN_SERIAL`. Cette politique CTest évite la concurrence avec les autres charges invitées tout en conservant le délai invité initial de 60 s et tous les contrôles des résultats, registres, permissions et empreintes natives.

`run_native_cpu_methods.py` valide la propriété booléenne `RUN_SERIAL` de `NativeMethodExecution.def` et la conserve dans les groupes de méthodes et les contrats comparés entre exécutions. Les méthodes s’exécutent une à une ; un processus enfant non terminé empêche la suivante. Les propriétés inconnues et les contrats de fragments modifiés font toujours échouer la validation.

`WindowsProcessLifetime` exécute les callbacks TLS puis `DllMain` des DLL en ordre de dépendance, puis le TLS et l’entrée EXE, sur un CPU avec un budget commun. Chaque module possède un index TLS et un bloc aligné indépendant, copié depuis l’image relocalisée et liée dans une arène de 64 KiB. L’argument réservé TLS vaut zéro ; celui de `DllMain` au démarrage/détachement du processus est opaque et non nul. Une sortie explicite détache les DLL initialisées en ordre inverse de la liste du chargeur puis le TLS EXE, même avant l’initialisation EXE. `DllMain(FALSE)` au démarrage termine avec `0xc0000142` sans détachement. Fautes et budgets épuisés n’inventent aucun nettoyage. Le retour de l’entrée PE avec DLL invitées exige une terminaison de thread non prise en charge et s’arrête explicitement. `SizeOfZeroFill` non nul reste exclu ; les octets initialisés à zéro du modèle TLS réel sont admis. Les DLL sans entrée reçoivent TLS attach, mais aucune notification de détachement du processus.

`WindowsProcessExports` partage la résolution nom/ordinal entre imports statiques et `GetProcAddress`, avec code, données, alias et redirections en chaîne. Seules les redirections initiales utilisées ajoutent des modules du catalogue et des dépendances d’initialisation ; les autres ne chargent aucun fichier. Les noms respectent la casse ; un nom absent renvoie NULL/erreur 127, un ordinal directement recherché absent (y compris un trou) NULL/erreur 182, et un argument de requête NULL l’erreur 87, un succès conserve LastError. Les handles inconnus restent non pris en charge. Les entrées API exactes fournisseur/nom sont réservées une fois depuis le registre borné. La résolution vérifie les en-têtes PE et métadonnées d’export actuels de chaque image, refuse toute modification ou lecture impossible, limite la chaîne à 64 entrées et partage les crédits de métadonnées restants et l’échéance du processus. Une redirection vers un trou renvoie la base de l’image cible et conserve LastError ; vers l’ordinal zéro, elle renvoie l’erreur 87. Cette base est une adresse de données et n’autorise pas l’exécution des en-têtes. Les redirections à l’exécution peuvent charger les modules configurés et terminer leur initialisation avant de renvoyer le résultat. La modification active de la table des exports reste non prise en charge.

`WindowsProcessLoader` charge les noms de base DLL ASCII de `windows.modules` et gère références explicites, dépendances partagées et maintien des modules de démarrage. Répéter une résolution redirigée ne rajoute pas de référence. Chaque rechargement attribue une nouvelle génération résidente au même emplacement du catalogue. TLS et `DllMain` utilisent le même CPU, sous les cadres API suspendus ; restaurer les registres conserve les écritures invitées et utilise le retour actuel. Les pointeurs réservés attach/detach dynamiques valent zéro. Un attach échoué lors d’un chargement explicite renvoie 1114 après nettoyage, sans annuler les chargements imbriqués indépendants réussis. Le déchargement libère images et TLS ; le rechargement restaure les octets originaux. Toute modification externe des listes du chargeur ou pointeurs TLS est refusée. Les budgets de fichiers, images et métadonnées restent cumulatifs, même après échec. Les fournisseurs système utilisent la base de leur PE mappé comme handle. Recherche de fichiers, chemins non ASCII, options `LoadLibraryEx`, cycles et transitions réentrantes du même module en initialisation/déchargement restent non pris en charge.

`GetEnvironmentVariableW`, `SetEnvironmentVariableW`, `GetEnvironmentStringsW`, `FreeEnvironmentStringsW`, `ExpandEnvironmentStringsW` partagent le bloc invité courant des paramètres de processus du PEB. Les noms ASCII ignorent la casse ; les valeurs sont en UTF-16. Les modifications valident les entrées, la capacité et les droits d’écriture avant publication. Les instantanés restent indépendants des modifications et libèrent leur mémoire invitée. Le modèle limite le bloc à 64 KiB ; chaînes et expansions sont bornées et vérifient l’échéance. La propriété inconnue des pointeurs, les blocs mal formés, les pages de codes ANSI et le chevauchement des tampons d’expansion restent non pris en charge. `WindowsEnvironmentTests.cpp` compare des fixtures originales x64/ARM64 sur les backends disponibles ; la CI exige un oracle Windows natif indépendant.

`WindowsProcessHeap` centralise allocation, `HeapReAlloc`, libération et taille du tas du processus. Le redimensionnement conserve les octets retenus ; `HEAP_ZERO_MEMORY` initialise les octets ajoutés et `HEAP_REALLOC_IN_PLACE_ONLY` interdit le déplacement. Un redimensionnement échoué conserve le bloc et renvoie NULL avec `ERROR_NOT_ENOUGH_MEMORY` (8), conformément aux observations natives. Les pages indépendantes restituent leur capacité lors des réductions et libérations ; croissance préparée et copies bornées vérifient l’échéance. Tas personnalisés, indicateurs générant des exceptions, propriété inconnue et plages inaccessibles arrêtent explicitement l’exécution. `WindowsHeapTests.cpp` couvre les deux ISA, déplacement imposé, réutilisation du budget et atomicité des échecs ; CI exécute aussi le même EXE original sur Windows natif. Les cas PE par lots utilisent le délai CTest commun de 120 secondes ; chaque invité conserve son budget fini. La fixture du tas permet 20 secondes par processus pour vérifier toutes les données avec WHP.

`WindowsSystemModules` construit des images modèles PE64 bornées pour `ntdll.dll`, `kernelbase.dll` et `kernel32.dll` sur les deux ISA. Les recherches ASCII `GetModuleHandleA` / `GetModuleHandleW`, `LoadLibraryA` / `LoadLibraryW` et `GetProcAddress` partagent leurs bases mappées ; PEB/LDR et `MEM_IMAGE` décrivent les mêmes images. Imports statiques, recherches nommées et redirections invitées partagent les portes API et le résolveur. Les fournisseurs restent résidents, sans rappel invité d’initialisation, et ne bloquent pas le retour du point d’entrée après déchargement des DLL invitées ordinaires. Toute modification des en-têtes ou métadonnées d’export arrête la recherche. Noms système non modélisés et ordinaux non nuls arrêtent explicitement l’exécution ; une différence de casse d’un nom modélisé ou un nom vide renvoie 127, une requête NULL renvoie 87. Octets et adresses générés relèvent du modèle ; dispositions propres aux versions Windows, ordinaux natifs et alias entre fournisseurs ne sont pas reconstruits. `WindowsSystemTests.cpp` compare des EXE originaux x64/ARM64 à Windows natif, avec huit observations indépendantes du retour du thread initial.

`WindowsSectionFixture.inc` vérifie deux vues indépendantes, la réutilisation des handles, la lecture après fermeture, l’isolation après écriture, le démappage et le fournisseur résident. Les cas négatifs couvrent espaces, droits, adresses fixes et décalages. `WindowsThreadFixture.inc` distingue affinité et masquage, longueurs exactes et bits hauts parasites. Les exécutables originaux font aussi partie de l’oracle Windows natif ; Wine sans `KnownDlls` ne valide pas le scénario de section.

`WindowsProcessExceptions` implémente `AddVectoredExceptionHandler`, `RemoveVectoredExceptionHandler` et `RaiseException` sur le même CPU et budget de processus. Les gestionnaires ordonnés peuvent modifier les inscriptions, lever des exceptions imbriquées, appeler les API modélisées, charger des DLL et terminer le processus. Les violations de données x64/ARM64 et divisions entières x64 reprennent après validation des modifications de `CONTEXT`, en conservant registres généraux, SIMD et état FP pris en charge. Les exceptions logicielles reprennent via une véritable instruction de retour du fournisseur modélisé. Limites : 128 inscriptions conservées et 16 cadres imbriqués. Dispositions invalides, pointeurs modifiés, champs non pris en charge et dépassements échouent explicitement. SEH ARM64 et déroulement fondés sur la pile, débogage et fautes d’exécution/de garde restent non pris en charge. `WindowsExceptionTests.cpp` compare des EXE/DLL originaux à Windows natif ; les preuves ARM64 KVM/WHP natives restent à obtenir. Les enregistrements des exceptions logicielles portent `EXCEPTION_SOFTWARE_ORIGINATE` (`0x80`), indépendamment du drapeau de non-continuation fourni par l’appelant ; l’exécutable Windows original vérifie les valeurs exactes des drapeaux des exceptions logicielles et matérielles.

`WindowsProcessContext` conserve l’origine de chaque cadre de distribution. Les fautes x64 prises en charge d’accès aux données et de division exposent RF (`0x10000`) dans `CONTEXT.EFlags` ; `RaiseException`, même avec un code logiciel de violation d’accès, conserve le contexte courant. L’origine survit à VEH/VCH et à la recherche au déroulement SEH. Une continuation valide restaure les indicateurs CPU logiques sans RF ; les modifications invitées de RF sont rejetées avant publication de l’état. Ce profil limité ne modélise ni points d’arrêt d’instruction ni contrôle invité de RF. `WindowsExceptionTests.cpp` vérifie les enregistrements, la restauration et l’absence de modification CPU/RAM en cas de rejet.

Selon des observations natives indépendantes, Windows ring3 traduit les fautes checked x64 `operand_alignment` en `STATUS_ACCESS_VIOLATION` avec les paramètres `[read, UINT64_MAX]`, y compris pour les écritures. La couche CPU fournit la cause ; Windows ne la déduit pas du vecteur 13 et ne redécode pas l’instruction. `WindowsAlignmentProcessTests.cpp` exécute les instructions PE originales dans 72 scénarios de faute et 9 reprises après correction d’adresse (`72 + 9`), en vérifiant PC, RF, XMM et RAM. Les fautes non classées ou incohérentes restent rejetées. Les rapports de processus et de pilotes préservent `cause` et `error_code` hexadécimal, tous deux nullables, en distinguant absence et zéro. Cette distribution concerne le profil utilisateur checked x64. Après chaque faute ou reprise après correction, le programme exporte la page complète de 4096 octets ; l’hôte vérifie les 81 instantanés et les compteurs réels sans modifier le délai de l’invité. Les observations des processus et threads initiaux natifs utilisent `CREATE_DEFAULT_ERROR_MODE` : GoogleTest active le drapeau hérité `SEM_NOALIGNMENTFAULTEXCEPT`, qui peut amener Windows à corriger les fautes mesurées. L’oracle observe ainsi le comportement système par défaut, indépendamment de la politique du banc de test.

`AddVectoredContinueHandler` et `RemoveVectoredContinueHandler` gèrent une liste ordonnée distincte, avec une limite commune de 128 inscriptions conservées avec les gestionnaires d’exception. Après acceptation de la reprise par un gestionnaire d’exception vectorisé, les callbacks de continuation voient le même enregistrement modifiable et le même `CONTEXT`. La validation finale suit ces callbacks, y compris les exceptions imbriquées et les notifications DLL. Un handle ne peut pas être retiré par l’autre famille de gestionnaires. `WindowsContinuationTests.cpp` compare des EXE originaux à Windows natif pour l’ordre, l’arrêt anticipé, les modifications de liste, la réparation du contexte, les appels imbriqués, le chargement et la sortie du processus. Le chemin vectorisé Windows x64 testé autorise la reprise avec `EXCEPTION_NONCONTINUABLE` ; cela ne prouve pas le comportement SEH fondé sur la pile. L’exécution ARM64 native reste non vérifiée.

`RtlCaptureContext` est disponible via `kernel32.dll` et `ntdll.dll` pour x64 et ARM64. `WindowsProcessContext` et `IntegerABI` partagés enregistrent PC/SP de l’appelant sans modifier le CPU ni LastError. Les observations Windows natives établissent les indicateurs x64 `0x10000f`, la conservation des zones home/débogage/vecteurs non écrites et les adresses x87 historiques sur 32 bits ; ARM64 copie LR vers PC et met X0/LR à zéro dans le résultat. Registres, SIMD et contrôles flottants proviennent de l’invité ; sélecteurs x64 et masque de capacités MXCSR suivent le CPU invité configuré. Les destinations invalides, non alignées ou partiellement inaccessibles échouent avant publication. `WindowsContextTests.cpp` couvre imports directs, recherche par fournisseur, rappels VEH, sorties traversant une page et atomicité des échecs. `scripts/check_windows_context.py` exécute le programme original sous Windows x64/ARM64, avec un oracle natif distinct pour un état x87 non vide. Ces observations ARM64 ne prouvent pas l’exécution native KVM/WHP. Restauration du contexte, parcours de pile et tables de fonctions dynamiques restent à implémenter séparément. `WindowsProcessServices.def` déclare les restrictions exactes par module : la recherche dans `kernelbase.dll` renvoie `ERROR_PROC_NOT_FOUND` (127), conformément aux observations natives, sans inventer un export. [RtlCaptureContext](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlcapturecontext).

`WindowsProcessSEH` utilise le `X64SEH` partagé dans `os/windows/exception/` (`NeverDEmulationWindowsException`, disponible sans pilotes) pour x64 `__C_specific_handler` et UNWIND_INFO V1. Après VEH, il gère filtres, finally, transfert non local, exceptions imbriquées, collisions de déroulement et cadres EXE/DLL relocalisés, avec conservation des GPR/XMM non volatils. Une continuation par filtre exécute VCH avec le même `CONTEXT`. `WindowsSEHTests.cpp` compare 23 scénarios originaux à Windows natif ; KVM/WHP/Unicorn partagent cette sémantique. Le budget du processus couvre la revalidation des générations, en-têtes, octets de déroulement/portées, régions du gestionnaire de langage et liaisons IAT. Métadonnées modifiées ou images retenues déchargées provoquent un échec explicite. SEH ARM64 par cadres, C++ EH, tables de fonctions dynamiques, RtlUnwind/NtContinue généraux et déroulement traversant des callbacks du chargeur/VEH/VCH restent exclus.

Pour `EXCEPTION_NONCONTINUABLE`, un filtre x64 renvoyant `EXCEPTION_CONTINUE_EXECUTION` déclenche `STATUS_NONCONTINUABLE_EXCEPTION` (`0xc0000025`, indicateurs `0x81`, enregistrement lié nul) avec un nouveau contexte. VEH est relancé avant la recherche dans la pile logique conservée, avec le même ordre finally, les mêmes identités de cadres EXE/DLL et les mêmes budgets de profondeur et d’exécution. Les 23 scénarios natifs comprennent 21 exécutions réussies et deux terminaisons : accepter la continuation de cette exception secondaire dans VEH/VCH laisse l’exception non traitée, même après restauration du `CONTEXT` initial. Le modèle signale un échec d’exécution. L’adresse d’une exception logicielle égale le PC sauvegardé ; les adresses du répartiteur interne et la disposition des registres relèvent du modèle. [Windows x64 CI](https://github.com/NeverSight/NeverD/actions/runs/37141166235).

`WindowsDynamicTests.cpp` compare des DLL/EXE x64/ARM64 originaux aux observations Windows natives indépendantes : références, dépendances partagées, chargements imbriqués, nettoyage après échec, redirections, sortie, DLL sans entrée et TLS neuf au rechargement. Les régressions refusent les métadonnées modifiées et pointeurs de code périmés, conservent les budgets cumulatifs et les résultats API interrompus non terminés. La CI Windows impose oracle natif et cas WHP ; compilation croisée et Unicorn ARM64 ne prouvent pas l’exécution native ARM64.

Une bibliothèque absente dans la chaîne de transfert de `GetProcAddress` renvoie 127 ; un `LoadLibrary` explicite pour un module absent du catalogue renvoie 126. L’oracle natif et chaque backend disponible vérifient les 41 scénarios déclarés. Sous Windows, le retour après déchargement de toutes les DLL est observé 16 fois par variante de DLL. Un échec d’initialisation lors d’un transfert de `GetProcAddress` renvoie également 127 après nettoyage. Les rappels de détachement du processus préservent le contenu de la pile de l’appelant qui termine.

`WindowsExportTests.cpp` utilise des DLL et EXE x64/ARM64 originaux pour vérifier code/données/ordinaux redirigés, alias, requêtes d’initialisation, rebasage, casse, absences, LastError, cycles, cibles non résidentes, pointeurs invalides et modifications après une requête réussie. Le même EXE dispose d’un oracle Windows natif indépendant ; les cas WHP sont obligatoires en CI native. Les tests C ABI/CLI comparent les rapports complets. Les preuves matérielles ARM64 natives restent à obtenir. Des variantes EXE avec et sans table d’exports couvrent les deux graphes, l’ordre PEB, le détachement et les erreurs nom/ordinal/NULL.

`WindowsLifetimeTests.cpp` compare des traces figées aux processus Windows natifs indépendants et à KVM/WHP/Unicorn : sortie normale, retour d’entrée, deux échecs DLL, quatre sorties précoces et DLL sans entrée. Il vérifie aussi fautes des callbacks, budgets communs, champs TLS relocalisés et capacité TLS cumulée. La sonde native de retour conserve le handle du thread initial et vérifie 64 fois son code de sortie et la séquence exacte de notifications thread/processus. Les threads enfants restants sont terminés après observation ; la sortie du processus ne représente pas le retour de l’entrée.

`NeverDUnpackTests`, `NeverDUnpackExecutionTests` et `NeverDUnpackPublicTests` couvrent la récupération des images compressées ; voir [dépaquetage](unpack.md). `UnpackGeneratedTests.cpp` vérifie les règles d'entrée sur x86-64 et ARM64 avec un programme que le test compresse lui-même. `X64ReturnPrefixTests.cpp` vérifie le retour proche sur deux octets sur chaque transport et que tout autre retour préfixé reste rejeté. `WindowsDeferredTests.cpp` vérifie les entrées opaques et l'observation d'un processus arrêté ; `ExecutionSessionTests.cpp` vérifie les surveillances d'exécution. `DirectX64Tests.cpp` vérifie aussi les surveillances partielles, les instructions à cheval sur deux pages, la reprise unique, les services, les instructions invalides et l’état à l’expiration.

`DirectX64.UnobservedStoresInvalidatePhysicalWriteWitnesses` vérifie les écritures modifiées, identiques et restaurées sans surveillance des écritures. L’exécution directe invalide conservativement les anciens historiques physiques, y compris lors d’une instruction invalide ou d’un délai dépassé. Un nouvel historique peut être créé à l’arrêt ; les points d’exécution et les notifications d’écriture conservent leur comportement.

`LiveHeapReferencesCannotPublishAnOrdinaryRecoveredImage`, `ExplicitSnapshotsKeepExternalHeapDependenciesVisible` et `ReleasedHeapStateDoesNotBlockRecovery` comparent un démarrage et une entrée compilés indépendamment sur les backends contrôlés et directs disponibles. `HeapReferencesInCapturedTLSCannotBeDiscarded` couvre les dépendances TLS seules. Les tests publics exigent la préservation des fichiers existants lors du refus et des snapshots identiques entre API C et CLI. Les correspondances restent une preuve conservatrice, pas un certificat d’exécution native.

`DirectServiceBindingsRequireAnExplicitSnapshot` couvre les liaisons directes utilisées pour la première fois avant et après le point d’entrée capturé. Les contrôles C API et CLI préservent aussi la sortie existante en cas de refus.

`PrivateHeapDestructionReleasesOnlyOwnedBlocks` vérifie le propriétaire après déplacement, le refus inter-tas, les handles périmés et la réutilisation de la capacité des tas vivants.

`UnpackLibraryTests.cpp` compacte des DLL x64/ARM64 indépendantes et vérifie l’ordre des dépendances, les callbacks TLS ordinaires/générés, le nettoyage après échec, les identités entrée/hôte, l’accès au propre fichier, les exports nommés/ordinaux/données/redirections et l’absence d’auto-imports. Windows natif charge les DLL originales et reconstruites avec un EXE distinct et appelle les exports déclarés ; les cas WHP contrôlés et directs sont obligatoires. `CompletedGeneratedTLSCallsRequireTheAttachABI` refuse les entrées/arguments modifiés ; `GeneratedCallsNeedTheirReturnedStackAtTheContinuation` refuse une mauvaise pile de retour. Ces tests concernent le dépaquetage, sans dévirtualisation.

`ExportObserver` observe aussi les exports exécutables des dépendances invitées résidentes ; les fournisseurs modélisés restent observés à la distribution des services. Les exports de l’entrée sont exclus. Les changements de modules actualisent les arrêts et chaque réparation exige l’identité courante. Les enregistrements respectent la limite d’imports déclarée. Les DLL exigent la réparation d’un helper API et d’un helper de dépendance ; le chargement natif vérifie l’absence d’adresse émulée résiduelle.

`WrappedEntriesRequireExplicitTransferEvidence` couvre un wrapper DLL appelant son entrée restaurée avec une pile plus profonde. Le défaut reste `no_entry` ; choisir l’appel observé avec `transfer` reconstruit une DLL chargeable. Un appel profond seul ne distingue pas entrée et initialiseur.

`WindowsDeferred.EarlierTLSCallbackMayGenerateALaterCallback` exige une section `.gentls` isolée marquée `IMAGE_SCN_CNT_UNINITIALIZED_DATA`, de taille exactement égale aux tampons déclarés, avec taille et pointeur de données brutes nuls. `WindowsDeferredCases.def` définit le stockage et l’assembleur ; la section `.data` ordinaire reste séparée. Les cas de callback et de point d’entrée générés conservent les contrôles de rejet strict et d’exécution différée sur x64/ARM64.

`ExtendedRegistersLoadOrdinaryImportsAgain` exécute les chargements R8-R15 compacts et avec remplissage en x64 vérifié et direct. Les registres bas couvrent un octet précédent ressemblant à REX et les routines d’adresse avec CALL seul ; les appels avec remplissage sautent des octets arbitraires après CALL. `ImportCallHelpersCannotDiscardPersistentEffects` exige la conservation des effets persistants. `PERebuildTests.cpp` refuse les preuves de début/résultat manquantes et les débuts chevauchants, et préserve le retour API exact sur six à huit octets.

`OpaqueExportCallsAreRepairedBeforeTheExplicitStop` restaure un appel pur sans contourner une API inconnue. `ExportObservationIncludesTheOpaqueBoundary` couvre les exports statiques, dynamiques et par ordinal sans modifier l’exécution ni les journaux de services. `OpaqueExportObservationPreservesAnUnreadableReturn` exige que le retour manquant reste absent.

`ExportIdentitySurvivesRebindingAndLateResolution` modifie l’ordre de liaison d’exports opaques et résout un export après l’entrée. Les cas checked/direct x64 exigent la bonne identité API et conservent l’arrêt explicite unsupported-service.

La mémoire virtuelle Windows ajoute `VirtualAlloc`, `VirtualFree`, `VirtualProtect`, `VirtualQuery` et `FlushInstructionCache` pour le processus courant. La couche OS possède les réservations ; `AddressSpace` reste la référence pour les pages validées, les permissions et leur stockage. Les tests couvrent la réécriture de code, les défauts d’accès et la réutilisation du budget mémoire.

`WriteProcessMemory` suit le comportement des pages engagées observé sur x64/ARM64 pour les écritures de 4 Kio au maximum dans le processus courant. Il conserve la protection de chaque région, les préfixes copiés, les nombres d'octets et LastError, y compris `ERROR_NOACCESS`, `ERROR_PARTIAL_COPY` et le succès après un préfixe RX. `WindowsMemoryWriteTests.cpp` contrôle les 25 paires de protections ; `check_windows_memory_write.py` vérifie le même exécutable original dans la CI Windows native. Les destinations non engagées restent explicitement non prises en charge.

`NeverDEmulationWindowsProcess` → `os/windows/process/`; `NeverDWindowsProcessTests` + `NeverDProcessPublicTests`: [windows-pe64-v1](process-emulation.md#windows-pe64-profile).

Les régressions couvrent budgets exacts ou insuffisants, mots partiels, deux ordres d’octets, identité de mémoire intacte, bornes des sauvegardes affines, écrasements par prédécesseurs tardifs et invalidation par défaut. C API/CLI vérifient la compatibilité v6 et les domaines invalides. HighC et LLVMC exécutés en O0/O2 contrôlent retour, mémoire, pile et état préservé, sans constituer un certificat d’équivalence native.

Les régressions couvrent phases en registre et en pile, deux boutismes, branches invalides accessibles, prédécesseurs tardifs, gardes internes épuisées et limites de découverte adjacentes. Les tests de visites couvrent corrélations arithmétiques, boucles imbriquées, modes, passages séquentiels, budget total et priorité historique. Le CLI exécute les deux chemins C et ABI source à O0/O2 ; C/Python v8 vérifient dispositions, champs invalides et extensions futures ignorées. Les régressions vérifient aussi que de grands sélecteurs finis sans rapport laissent du budget aux gardes natives et que le dernier raffinement autorisé revient à un producteur déjà proposé.

`NeverDLLVMCPhiTests` exécute les mises à jour de boucle indépendantes et interdépendantes à O0/O2, avec zéro itération, des bornes de boucle et des valeurs initiales aléatoires sur toute la largeur. Les assertions de lisibilité exigent aucune copie locale pour les mises à jour indépendantes et uniquement la copie nécessaire aux échanges composés. Les cas existants de branchement, switch, déplacement de branche et permutation continuent de vérifier l’arête choisie et les affectations simultanées.

Les cinq tests indépendants de `LLVMCInternalExitRegions` couvrent polarités, zéro tour, échanges PHI parallèles, les quatre imbrications tête/interne et l’ordre des observations. Destinations communes et continuations précoces vérifient un repli exécutable ; une région refusée après une boucle valide ne doit publier aucune structure partielle. Module entier et fonction sélectionnée donnent le même résultat sans modifier LLVM. LLVM original et C émis sont comparés aux oracles non signés à O0/O2 sur 294 912 appels, avec pièges de comportement indéfini pour C.

`NeverDLLVMCPhiTests` vérifie aussi les sorties de boucle communes : paires PHI distinctes des successeurs, ordre des appels d’observation, mémoire de sortie et IR appelant inchangé. Le C du module entier et d’une fonction sélectionnée est comparé à des références indépendantes en O0/O2. Les comparaisons différentes et les prédécesseurs supplémentaires vérifient le traitement conservateur.

`NeverDLLVMCPhiTests` vérifie ce regroupement avec plusieurs arêtes de retour, des oracles O0/O2 indépendants, l’ordre des observateurs, les instantanés précédant des appels modifiant la mémoire, le débordement modulaire étroit et l’extension de signe. Les sorties du module et d’une fonction conservent l’IR initial. Les tests couvrent les arêtes contradictoires, racines partagées, annotations poison, opérandes indéfinis, décalages variables, intrinsèques contraints, exceptions et refus complet faute de budget. Les rotations ne sont regroupées que si toutes les opérations entrantes concordent.

`NeverDLLVMCPhiTests` exécute aussi les régions scalaires structurées à O0/O2 : boucles imbriquées aux blocs réordonnés, losanges, zéro itération, débordement modulaire étroit, observateurs en tête, échanges PHI, valeurs externes vivantes, pas partagés et limites des décalages entonnoir. Les tests vérifient l’IR inchangé, la fusion vers trois variables locales et le repli exécutable des graphes à plusieurs sorties, irréductibles ou trop grands. Ces exemples synthétiques sont indépendants ; le rendu source ne certifie pas la récupération native.

`NeverDLLVMCValueTests` compare le C des boucles scalaires typées au LLVM compilé directement et indépendamment en O0/O2, avec des traps de comportement indéfini pour le C généré. Les valeurs limites et les entrées déterministes sur toute la largeur couvrent multiplication étroite, débordement avant décalage, multiplication et décalage élargis, troncature en booléen, comparaison et extension signées, priorité, expressions conditionnelles, arithmétique booléenne, repli des opérations non prises en charge et matérialisation des expressions profondes. Les tests vérifient aussi la préservation de l’IR appelant et la suppression des conversions redondantes.

`NeverDLLVMCPhiTests` et `NeverDLLVMCValueTests` couvrent les compteurs sur un octet avec incrément/décrément et débordement, les valeurs de sortie fusionnées, les usages intégrés après la boucle, les valeurs externes vivantes et les instantanés PHI. Des comparaisons indépendantes O0/O2 avec traps de comportement indéfini vérifient addition composée, refus de soustraction inversée, multiplication étroite et masques booléens. Les régions imbriquées exigent des compteurs locaux aux boucles, un résultat distinct et un LLVM source inchangé. Une régression exécutable fait coïncider les noms des fonctions externes avec ceux du résultat et du compteur initialement produits, puis vérifie les appels et leurs effets observables.

`NeverDLLVMCValueTests` vérifie les deux positions de la branche neutre pour les mises à jour arithmétiques et bit à bit, les bases inchangées, les dépendances en ligne à l’ancienne valeur, les instantanés de condition, les tests étroits, les branches non neutres et les sélections partagées. Le C généré est exécuté à O0/O2 face au LLVM compilé indépendamment, avec pièges de comportement indéfini. `NeverDLLVMCPhiTests` vérifie aussi les instantanés parallèles et les initialisations conditionnelles qui doivent conserver une portée commune. L’IR appelant reste inchangé.

`NeverDUnicornDecodeTests` vérifie les bits EVEX réservés des formes registre sur les modèles CPU AVX-512/APX, ainsi que la priorité des fautes mémoire ROUND, la conservation de l’état et la reprise. Une sonde Linux x64 indépendante confirme les fautes d’alignement du codage classique et les fautes de page des formes scalaires/VEX. Ces tests du moteur n’étendent pas les instructions admises en mode checked et ne prouvent pas une exécution APX native.

## Mesures CPU ARM64

Utilisez une compilation CPU Release. HVF explicite exige macOS ARM64 natif ; activez Unicorn pour la comparaison logicielle. Chaque résultat est vérifié. L’initialisation est mesurée séparément ; les changements de CPU incluent les appels API et contrôles intermédiaires, les autres charges excluent préparation et vérification.

```bash
cmake --build build-cpu --target neverd-cpu-bench --parallel 4
build-cpu/bin/neverd-cpu-bench --backend hvf --samples 7 --warmup 1
build-cpu/bin/neverd-cpu-bench --backend unicorn --samples 7 --warmup 1
```

Conservez l’exécutable de référence avant de recompiler. Python 3.11+ alterne l’ordre des mesures. Gardez configuration, étiquettes des sources, empreintes binaires et échantillons complets ; ne lancez pas de compilation ou de tests en parallèle.

```bash
python3 scripts/benchmark_cpu.py \
  --baseline /path/to/before --baseline-label BEFORE_COMMIT \
  --candidate /path/to/after --candidate-label AFTER_COMMIT \
  --pairs 15 --output /path/to/new-comparison.json
```

Le comptage des entrées est un diagnostic séparé incluant les sondes initiales et un surcoût ; ses durées sont exclues des mesures de performance. Ces charges ne représentent ni un OS complet ni une comparaison entre ISA.

[Reproduction](../testing.md#reproduce-checked-arm64-cpu-measurements) · [HVF](macos-hvf.md)

`NeverDLLVMPrivateFrameTests` couvre les écritures chevauchantes, toutes les entrées et arêtes de boucle, les adresses conservées, les sorties aliasées, la mémoire non initialisée/ordonnée/inconnue, les métadonnées et le refus atomique aux budgets exact et insuffisant d’une unité. Des oracles indépendants O0/O2 avec pièges de comportement indéfini comparent retours complets, objets externes et octets du cadre. Les compilations x86-64, AArch64, AArch64 gros-boutiste et ARM32 ne prouvent pas leur récupération native. Relancer `NeverDByteMemoryForwardingTests` après toute modification des helpers communs.

```sh
cmake --build build-release --target NeverDLLVMPrivateFrameTests NeverDByteMemoryForwardingTests --parallel 4
build-release/bin/NeverDLLVMPrivateFrameTests
build-release/bin/NeverDByteMemoryForwardingTests
```

`NeverDByteCellScalarizationTests` couvre les mots chevauchants, deux entrées et deux retours de boucle, les accès larges et de largeur non puissance de deux, les deux ordres d’octets, les choix de valeurs stockées et obligations poison, les écrasements partiels de poison, le rejet des usages et les budgets exacts/insuffisants entre objets. Le pipeline Thin/Deep normal doit éliminer les tableaux résiduels. Des oracles O0/O2 indépendants comparent les 24 octets de sortie, les gardes voisins et le retour pour 8 192 entrées et trois versions, soit 49 152 appels avec pièges de comportement indéfini. Les compilations x86-64, AArch64, AArch64 gros-boutiste et ARM32 ne constituent pas une couverture d’exécution native. Exécuter cette cible avec celles du transfert par octets et des cadres privés lors d’un changement des contrats mémoire partagés.

```sh
cmake --build build-release --target NeverDByteCellScalarizationTests --parallel 4
build-release/bin/NeverDByteCellScalarizationTests
```

`AndroidMutexTests.cpp` utilise des programmes indépendants O0/O2, ordinaires/APS2/RELR, pour les trois types de mutex, plusieurs attentes, la reprise de contention, la libération récursive finale, errno, les événements, la mémoire invalidée, les interblocages et le budget cumulé. Les cas tournent sur Unicorn et les KVM/WHP/HVF disponibles ; les autres sont explicitement ignorés. Cela ne prouve pas l’équivalence avec un appareil Android ou un SMP parallèle.

`HighControlFlowSemantics.DeepStableContainersPreserveEveryReturnPath` vérifie 48 niveaux de blocs, boucles, switch et exceptions avec un interpréteur indépendant, sur les chemins empruntés et contournés. Une limite de durée généreuse détecte les parcours récursifs répétés. Cette couverture concerne le HighIR structuré ; la restauration des méthodes de l’image entière exige toujours ses propres contrôles complets d’inventaire et de dépendances.

`SwiftOnceSources.EarlyReturnsKeepExactObjCOnceThunkProofs` couvre les thunks ARM64/x64 avec des appels retain combinés ou séparés. `EarlyOnceCopyReturnsRequireTheSameCompleteTail` refuse les écritures modifiées, les retain absents ou réordonnés, les lectures ordonnées, les résultats modifiés et les entrées externes. `IgnoredNestedReturnCopiesDoNotObserveOnceContext` vérifie les deux sorties réalisables d'un callback void et le flot source après projection.

`HighControlFlowSemantics.ReturnTailCopyKeepsTheOuterLabelOwner` compare les chemins d'entrée et de contournement avec un interpréteur indépendant lorsqu'une adresse réapparaît dans un bloc imbriqué. `ReturnTailCopyIncludesTheFirstChildOfItsLabel` préserve le cas valide du parent et du premier enfant, ainsi que son affectation. Ces contrôles ciblés ne remplacent pas les comparaisons complètes des méthodes et dépendances natives.

`JumpTailCopyKeepsTheOuterLabelOwner` vérifie la même règle d'appartenance pour les fins de saut.

`EarlyStringGetterReturnsKeepOnlyInertOnceAnchors` vérifie les ancres d'instruction vides entre le retour anticipé et l'appel once, et refuse les appels ou écritures intermédiaires.

`SwiftOnceSources.ObjCThunkRootsShareTheNestedCallbackProof` vérifie la preuve commune de la racine et le refus lorsqu’une feuille commence à observer son contexte.

`SourceABI.SwiftPointActionRequiresTwoDoublesAndContext` / `ObjCCallHints.CoreGraphicsPointActionsKeepSwiftFloatingCarriers` vérifie les deux architectures et rejette les fournisseurs modifiés, les imports faibles, le stockage conflictuel et les porteurs ABI périmés. `HighCSourceCalls.SwiftCoreGraphicsPointActionsKeepCoordinatesContextAndOrder` exécute le C généré à O0/O2 avec des vérificateurs indépendants de porteurs Swift et contrôle les bits des coordonnées, y compris zéro signé, sous-normaux et NaN, l’identité du récepteur, l’ordre des appels et les valeurs de garde. Ces vérifications prouvent l’ABI d’appel, pas la restauration complète des méthodes supérieures.

`NativeSourceHints.CGContextCGRectMethodKeepsOrdinaryAndSwiftContextInputs` vérifie l’arbre complet et les porteurs exacts, y compris les membres privés et les signatures refusées. `SwiftFieldReceiver.CGRectMethodSelfKeepsItsLogicalParameterIdentity` et `CGRectMethodRejectsChangedEntryAndReceiverParameter` testent le pipeline et la relecture de publication, refusant tout changement d’indice self, d’entrée ou de type d’argument. Les traces du compilateur couvrent quatre cibles macOS/Mac Catalyst ; cette déclaration d’entrée reste limitée à arm64. `HighCSourceCalls.SwiftCGRectMethodKeepsContextReceiverAndAllCoordinateBits` exécute le C produit à O0/O2 avec un oracle indépendant de porteurs scalaires Swift, vérifiant les bits des quatre coordonnées, les pointeurs context/self distincts, un seul appel et les gardes de stockage.

`NeverDLowInstructionBoundaryTests` exécute les tests de provenance LowIR sans construire tous les fixtures de levée. `BackwardSharedReturnEpilogueKeepsReturnAndCallerFrame` vérifie la libération alignée par ADD et par LDP post-indexé, y compris la restauration du registre de lien dans l’appelant ; le RET X30 original et l’entrée partagée restent représentés indépendamment. `BackwardSharedReturnEpilogueRejectsChangedReturnAndOwnership` refuse un autre registre de retour, BR X30, une libération absente ou non alignée, les restaurations étroites, entrées intérieures, corrections, mappages modifiables ou ambigus, entrées relogeables et autres formats. Décoder une fin partagée ne prouve pas une ABI native : des sauvegardes ou une allocation manquantes dans l’appelant font toujours échouer la preuve de cadre existante.

`NeverDOwnInteriorCallTests` couvre les appels x86 et x86-64 directs vers une étiquette située dans la plage de déroulement de la fonction elle-même, sous une entrée `.pdata` Microsoft x64, une FDE DWARF System V x86-64 et une FDE DWARF i386. Un appel fait uniquement pour l'adresse de retour qu'il empile est élevé en un empilement suivi d'un saut, et le C émis pour les cas x86-64 linéaire et en boucle s'exécute en `-O0` et `-O2` sous AddressSanitizer et les pièges de comportement indéfini. Une cible dont les retours dépilent l'adresse de retour de cet appel reste un appel ordinaire ; un retour après un changement de pile ou sous le pointeur de pile d'entrée est refusé. Une plage reconstituée à partir d'une chaîne d'enregistrement i386 ne délimite pas le corps, si bien que son appel reste un appel.

Avant de reconnaître une sous-routine ordinaire, la vérification de son adresse de retour rejette les écritures chevauchantes, inconnues ou atomiques, ainsi que les appels dont les effets mémoire ne sont pas prouvés. Les cas PE, ELF et Mach-O couvrent la corruption partielle de cette adresse et les adresses mémoire élargies i386. Les écritures privées, les adresses de retour abandonnées et les branches terminales restent admises.

Les sorties mixtes d’un site d’appel interne unique conservent les deux comportements : un RET proche sans opérande, vérifié, dépile son propre PC de retour intact et rejoint la continuation exacte ; une sortie qui abandonne ce PC garde son flot initial. `MixedExitsResumeOnlyTheMatchingInvocation` couvre PE/ELF/Mach-O x64 et ELF i386, vérifie LLVM avec et sans optimisation et exécute le C x64 avec les sanitizers. Les tests associés couvrent les invocations répétées et refusent plusieurs sites partageant un RET, les entrées indépendantes ou exceptionnelles, les nouveaux prédécesseurs révélés par la continuation, les sorties indirectes non résolues, les PC corrompus, les retours avec nettoyage immédiat et les métadonnées de runtime de langage. Chaque CFG reconstruit doit revalider l’invocation ; cela n’autorise pas les retours partagés de callbacks SEH. Les sorties non locales prouvent aussi séparément le slot de retour parent : le RET externe doit lire le PC d’entrée original au SP exact d’entrée. Une libération excessive de pile et les écritures qui corrompent ou peuvent aliaser ce PC sont refusées ; les écritures privées disjointes restent valides.

`NeverDSysVCallContractTests` couvre les contrats d'appel x86-64 System V sur les formes de `QDomNode::save` et `QDomNode::isDocument` de QtXml. Un appelé direct dont le résumé lit un registre d'argument reçoit la valeur de l'appelant, y compris un `this` entrant transmis sans modification ; un appel virtuel prend l'objet qu'un bloc dominant a chargé dans `RDI` ; une méthode qui retourne sans écrire `RAX` sur un chemin et ne fait que transmettre des résultats d'appelés sur les autres est void ; et un octet écrit dans `AL` avant une chaîne de comparaisons est la valeur retournée sur chaque chemin. Les programmes émis s'exécutent en `-O0` et `-O2` sous AddressSanitizer avec des pièges de comportement indéfini.

`ObjCCallHints.CIImageAffineValueKeepsProviderAndPhysicalCopyCarrier` vérifie le fournisseur CoreImage, la fabrique CIImage, le record logique complet de 48 octets et le pointeur x2 ; fournisseurs absents ou incorrects, x86_64 et déclarations contradictoires sont refusés. `ObjCImageValueCopy.OriginalFrameAndCompleteBodyAuthorizePublication` distingue l’appel original des affectations du résultat à la même adresse machine. `RejectsChangedCopyCallBodyAndCurrentImage` refuse 24 modifications de preuves, arguments, écritures, cadres, métadonnées, imports, appels dupliqués et IR sauvegardé, y compris des modifications cohérentes dans MedIR et HighIR. `GeneratedCExecutesAgainstIndependentPhysicalCopyABI` exécute le C généré inchangé à O0/O2 sur ARM64 face à une fonction recevant le pointeur x2 observé indépendamment dans le compilateur ; il vérifie les six motifs de bits flottants, l’identité du sélecteur et du receveur, une seule évaluation, l’objet retourné, les écritures légales sur la copie, les entrées inchangées et les gardes mémoire. Les autres hôtes ignorent ce test d’exécution de l’ABI physique.

`ObjCCallHints.CurrentMethodEncodingMustAgreeWithCachedDeclaration` refuse une ABI en cache incompatible avec l’encodage actuel non vide ou le sélecteur de la méthode ; les clients fournissant uniquement une déclaration gardent leur contrat existant.

`DarwinIndirectRecordCalls.MatrixFrameEffectsRequireExactCurrentContract` couvre les contrats matriciels/affines courants et 22 mutations rejetées du contrat. `ObjCAffineImageValueCopy.CurrentProducerInitializesThePublishedCopy` prouve le passage du résultat SDK à la copie CoreImage et à la reconstruction indépendante pour publication. `RejectsWrongProducerFrameAndSavedIR` vérifie douze mutations par producteur : écritures d’entrée manquantes, résultat hors cadre, fournisseur ou support ABI incorrect et réutilisation d’une entrée Concat consommée. `GeneratedCMatchesOriginalMachineAndSDKResults` exécute le C généré inchangé et les mots ARM64 originaux avec CoreGraphics natif à O0/O2 sur Apple ARM64 : 1000 cas par producteur comparent les 48 octets du résultat, les deux entrées, les identités sélecteur/récepteur, un appel, les objets retournés, les écritures privées et les valeurs de garde. Les autres hôtes ignorent ce test SDK natif.

`MatrixFrameEffectsRequireExactCurrentContract` vérifie aussi le consommateur CGRect et ses 22 mutations rejetées. `ObjCAffineImageValueCopy.CGRectInputUsesTheSameCurrentFrameOwner` valide rotation → emprunt CGRect → réinitialisation par rotation → publication CoreImage. `CGRectBorrowRejectsExpiredInputsAndChangedABI` rejette huit changements d’initialisation, limites, imports et supports ABI. `GeneratedCMatchesOriginalMachineAndSDKResults` exécute aussi cette séquence complète à O0/O2 sur 1000 cas face aux instructions originales et au SDK natif, avec contrôle de l’angle sauvegardé, des 48 octets finaux, des objets et des gardes.

`FrameMetadataAccessorUsesCurrentCatalogAndABI` vérifie la déclaration commune, les deux registres de réponse et la publication actuelle du witness de frame. `FrameMetadataAccessorRejectsChangedImportAndBytes` refuse les imports faibles, les changements de fournisseur/nom/addend, les requêtes contenant des adresses privées, les spills partiels, les mauvais rechargements et les appels originaux modifiés. L’oracle ARM64 original/C généré appelle aussi le véritable accesseur de métadonnées URL de Foundation : les deux variantes exécutent chacune 2048 cas sous O0/O2 et vérifient le choix dynamique du witness, tous les octets de sortie, les entrées conservées, les nombres d’appels et les gardes. Il ne prouve pas l’allocation dynamique de pile ni les effets mémoire des witnesses.

`AArch64ExclusiveTests.cpp` couvre largeurs, paires, acquire/release, chevauchements de registres, alias, défauts, instantanés, annulation ou échec des observateurs et concurrence entre CPU. `RAMReservationTests.cpp` couvre écritures identiques, ABA, réutilisation, annulation et interférences des chaînes et de `ENTER` sur KVM/Unicorn. Les programmes Windows ARM64 originaux exécutent des boucles exclusives. `scripts/check_aarch64_exclusives.py` observe les instructions originales et exceptions d’alignement dans la CI Windows ARM64. Ces observations natives ne prouvent pas l’exécution des backends ARM64 KVM/WHP ; les profils indisponibles restent explicitement ignorés. Les mêmes cas couvrent Unicorn logiciel, les interférences entre contrats, les écritures identiques et ABA, les alias exécutables au cours d’une même exécution, ainsi que `DC ZVA` et l’annulation par les observateurs.
 `windows-alignment-oracle.yml` exécute aussi la sonde ARM64 : 1 320 observations couvrent chaque décalage non aligné, quatre séquences de chargement/stockage et la mémoire accessible en écriture, en lecture seule, inaccessible ou traversant une limite de page. La sonde conserve la largeur complète des registres et les éventuelles écritures partielles précédant une faute. `WindowsExclusiveProcessTests.cpp` compare 1 320 observations Windows ARM64 originales aux empreintes natives de `WindowsExclusiveNative.def`. Seul le placement du code et des données est normalisé ; les registres, métadonnées d’exception et effets RAM sont conservés.

`AArch64AtomicTests.cpp` couvre 168 encodages LSE assemblés indépendamment, les alias de registres, les comparaisons signées, droits, annulations, réservations physiques et transferts NZCV. `scripts/check_aarch64_atomics.py` collecte 1 100 observations Windows ARM64 originales avec résultats, contexte d’exception et empreinte RAM complets ; les tests du parseur refusent les preuves absentes ou incohérentes. L’exécution KVM/WHP native exige une validation distincte. La régression du processus checked est `WindowsAtomicProcessTests.cpp` ; `WindowsAtomicResults.def` conserve les condensats des enregistrements complets.

Les cibles natives structurellement constantes utilisent directement l’ordonnanceur existant avec contrôle de faisabilité. Une cible symbolique unique ne conserve le prédicat entrant qu’après une énumération exhaustive. Les régressions vérifient 128 transferts constants avec le budget de requêtes d’une exécution linéaire et 32 transferts calculés avec deux requêtes d’énumération par transfert, en préservant les bits hauts libres des adresses et les domaines des branches. Les états complets modifiés, l’absence d’alignement, une limite de cibles nulle et les budgets de requêtes ou d’instructions insuffisants sont refusés. Les contrôles existants de refus des cibles multiples et des énumérations incomplètes restent requis.

Une branche native ne conserve le domaine entrant sur une arête qu’après une preuve UNSAT complète excluant l’autre. Les tests vérifient 32 transferts conditionnels dans les deux orientations avec 512 portes du solveur, des budgets de requêtes exacts ou réduits d’une unité et des portes épuisées. Un alignement modifié ou absent, des comparaisons inversées et un état final modifié doivent être refusés ; les tests existants de contrôle indéfini arbitraire et de deux arêtes réalisables restent requis.

Les caches de traduction en bits et le stockage du parcours ne suivent que les nœuds et variables atteints. `NeverDSolverTests` vérifie les identifiants élevés et clairsemés, la croissance du contexte entre assertions incrémentales, la réutilisation des bits en cache, l’extraction des modèles et le changement des hypothèses. Les expressions larges sans lien restent non encodées ; les violations de largeur atteintes, les racines mal formées et les budgets de portes épuisés restent refusés.

`SourceFrameAnalysis.CallStorage*` vérifie les appels exacts, définitions entrantes, initialisation, remplissage, fuites, bornes et cycles sans autoriser la publication du source. `ObjCFrameBlockBorrows.*` vérifie les emprunts synchrones bornés par le descripteur et 19 mutations des imports, en-têtes, ABI et instructions. Le remplissage reste non prouvé ; les champs de propriété non initialisés sont rejetés. Construction du bloc, lectures des captures et fermeture du callback restent des contrôles de publication distincts.

Les tests de publication block/copie couvrent aussi deux plages disjointes de 48 octets, le chevauchement du descripteur, les corps de callbacks modifiés, les instructions et IR périmées, les occurrences d’appel détachées et l’ordre exact de projection. `MixedWidthFrameCopiesMeetEveryInitializedByte` et `FrameCoverageCannotHideMissingBytesOrPointerJoins` vérifient les écritures de 8/16 octets dans les deux ordres de jonction, les octets manquants, l’invalidation après emprunt modifiable et les identités de pointeur conservées après écrasement partiel.

Les tests de relation de boucle couvrent les temporaires fixes et variables pour un nombre arbitraire d’itérations, les offsets distincts, les plans appariés, les plages partielles ou non alignées, les deux ordres d’octets et les rangs temporaires. La composition native réserve le nouveau stockage au candidat. Préfixes absents, octets non déclarés ou non définis, mauvaises projections, affectations omises, comportement modifié et ensembles définis incompatibles refusent la certification. Les budgets exacts d’exécution, de requêtes et d’observations passent ; une unité de moins échoue. L’inférence ne finance pas la preuve suivante. Les durées restent liées au condensat, sans établir un ABI natif ordinaire.

Les tests de relation de boucle native couvrent la collecte conditionnelle différée et les frontières de refus non auditées pour un nombre arbitraire d’itérations. Les plans manuels et inférés revérifient tout le domaine d’entrée et d’induction ; branches invalides accessibles, mises à jour natives modifiées et budgets de requêtes ou d’instructions épuisés refusent les certificats. Les tests lient les octets modifiés des frontières inaccessibles, conservent les défauts stricts et le refus des plans mal formés, vérifient les deux témoins et les options combinées, ainsi que les refus des API statiques et des instructions superposées. Le schéma sémantique 17 lie cette admission ; ABI natif ordinaire et composition source restent des obligations distinctes.

`ObjCSuperGetterSources` couvre les getters CGRect à quatre porteurs, dix mutations de publication rejetées et les appelants Boolean/CGRect partageant un corps machine. L’oracle d’exécution vérifie à O0 et O2 les bits exacts du retour (zéro négatif, infini et charge utile NaN compris), l’identité du récepteur/de la classe et le chargement du sélecteur après l’appel de métadonnées. Apple ARM64 exécute le thunk original et le C généré ; les autres hôtes exécutent le C généré avec leur ABI native de structures.

`LowIRLoopInference` couvre les projections de compteurs de 8, 24 et 32 bits avec bits supérieurs initiaux arbitraires, les deux sens, les registres, les cadres, les temporaires de fonction et les deux ordres des octets. Les preuves complètes réussissent ; résultats modifiés, stagnation, débordement étroit et sorties par égalité sautées sont refusés. Les budgets exacts des opérations, requêtes, chemins, candidats de rang et élargissements réussissent, tandis qu’une unité de moins échoue. Les limites de la preuve finale sont vérifiées séparément pour les opérations, requêtes et observations.

`ObjCCallHints.SDKRecordData*` vérifie les deux enregistrements externes, chaque décalage double, les deux architectures Darwin et les alias du fournisseur, ainsi que les imports modifiés ou faibles, bibliothèques absentes, corrections contradictoires, stockage inscriptible et plages incomplètes. `python3 -m unittest scripts.tests.test_generate_darwin_record_data_declarations scripts.tests.test_generate_darwin_data_declarations` vérifie les conflits de profils, agencements alternatifs, tailles/alignements invalides, TLS et exports propres aux architectures. Reproduire le catalogue avec `generate_darwin_record_data_declarations.py`, le SDK et libclang fixés, le chemin de sortie et `--check` ; cette vérification des déclarations ne démontre ni l’initialisation des résultats natifs indirects ni la récupération des méthodes.

`LowIRLoopInference.ProjectedBounds*` couvre les sorties par égalité avec bits supérieurs arbitraires des compteurs et bornes, les champs de 8/24/32 bits, les trois types de stockage et les deux ordres des octets. Les preuves refusent les bornes modifiées, la stagnation, les sorties sautées, le débordement et les changements des octets supérieurs observés. Les budgets d’inférence et de preuve restent séparés, avec tests exacts et réduits d’une unité.

`LowIRLoopInference.LateCounter*` couvre l’initialisation constante qui ne révèle les champs de 8/24/32 bits qu’après généralisation : registres, cadres, temporaires de fonction, deux ordres des octets et bits supérieurs de borne arbitraires. Les sorties par égalité passent la preuve complète ; stagnation, sorties sautées, bornes changeantes et mutations des octets supérieurs observés sont refusées. Les budgets exacts et réduits d’une unité sont vérifiés séparément pour l’inférence et la preuve finale.

`LowIRLoopInference.ProjectedComparisonBits*` vérifie les égalités étroites mémorisées aux en-têtes de boucle avec bits supérieurs de borne arbitraires : 8/24/32 bits, trois stockages, deux ordres des octets et initialisation constante ou avec bits supérieurs. Les preuves refusent les modifications du cache, des octets supérieurs observés et des bornes, ainsi que la stagnation et les sorties sautées. Les budgets exacts et réduits d’une unité sont vérifiés séparément pour l’inférence et la preuve finale.

`LowIRLoopInference.OrderedComparisonBits*` couvre les deux codages booléens des sorties par ordre non signé : compteurs de 8/24/32 bits, trois stockages et deux ordres des octets. Les preuves refusent les mises à jour non terminantes, comparaisons ou bornes modifiées et mutations des octets supérieurs observés. Les budgets exacts et réduits d’une unité sont séparés. Les fixtures qui changent leur codage réassocient l’empreinte des opérations originales avant preuve.

`LowIRLoopInference.MutablePrefixBounds*` couvre les bornes dérivées de 8/24/32 bits avec bits supérieurs variables, trois stockages de compteur, les deux ordres des octets et les sorties directes/mémorisées. Il vérifie non-terminaison, bornes mobiles par égalité, mutations observables des bits supérieurs/caches et budgets exacts ou réduits d’une unité. Une borne mobile comparée par ordre non signé peut terminer au rebouclage ; une régression en donne la preuve complète.

`LowIRLoopInference.SharedTemplatesFitIndependentOperationBudgets` prouve des compteurs partiels imbriqués avec au plus 1 024 opérations d’inférence et 640 opérations de preuve indépendante. Les expressions pures identiques et les lectures immuables du préfixe sont partagées uniquement dans une reconstruction de point de coupure, en conservant l’identité des opérandes, les largeurs de sortie et les espaces de localisation. Les tests observent les mots complets des compteurs et des bornes, rejettent un calcul de préfixe modifié et refusent les budgets réduits d’une opération. Les cas existants de registres, de trame, de temporaires de fonction, d’ordre des octets et de non-terminaison restent requis.

`LowIRLoopInference.CompletedEntailments*` vérifie l’isolation des sessions entre boucles de frame terminantes et non terminantes dans les deux ordres d’octets, l’épuisement du solveur/des nœuds et les budgets de preuve indépendants. Les régressions à bornes variables testent le budget logique exact et réduit d’une unité malgré les accès au cache ; les preuves natives à contextes répétés vérifient la prise en compte du domaine.

`LowIRLoopInference.IncrementalEntailmentsKeepRollingBudgets` vérifie la réutilisation de l’encodeur dans un même domaine de contraintes. Un changement de domaine supprime l’encodeur ; si la capacité cumulée de portes est épuisée, une seule nouvelle tentative avec un encodeur neuf est comptée comme une requête supplémentaire. Les mots entiers des compteurs et des bornes restent observés dans les deux ordres d’octets, avec des budgets de requêtes exacts et inférieurs d’une unité, le refus des dépassements de portes, de largeur ou de recherche et un budget indépendant pour la preuve finale.

`LowIRLoopInference.RebuiltCounterLanes*` couvre les mises à jour projetées exactement reconnues lorsque les autres bits du compteur sont reconstruits depuis le préfixe ou changent indépendamment. Les cas de registres, de cadre et de temporaires de fonction couvrent les deux ordres d’octets, des compteurs de 1/3/4 octets et des sorties directes ou mises en cache, avec observation complète des compteurs, bornes et étiquettes. La suppression d’une étiquette haute observée, les mises à jour non terminantes, l’absence de garde de sortie et les budgets d’inférence ou de preuve trop courts d’une unité restent refusés. La reconnaissance structurelle ne propose que des élargissements et des rangs ; les preuves complètes des transitions et la preuve finale restent obligatoires. Des budgets fixes d’opérations et de requêtes couvrent aussi les compteurs projetés symboliques, sans transformer les coïncidences du préfixe constant en relations supplémentaires.

`LowIRLoopInference.ProjectedCounterCopies*` couvre les boucles imbriquées qui copient une tranche du compteur via un mot portant une étiquette indépendante avant de l’incrémenter. Les 144 cas d’état complet couvrent registres, cadres, temporaires de fonction, les deux ordres d’octets, des tranches de 1/3/4 octets, des sorties directes ou mémorisées et des copies de mots entiers comme témoins. Les égalités projetées doivent tenir sur les arrivées sauvegardées et chaque transition entrante ; les bits hauts restent indépendants. L’implication dans le domaine de transition peut reconnaître une récurrence additive entre paramètres distincts. Les étiquettes hautes supprimées, mises à jour invalides, gardes absentes et budgets d’inférence ou de preuve finale réduits d’une unité restent refusés.

`LowIRTransferredCounterState.*` et `LowIRLoopInference.TransferredCountersKeepProofBoundaries` couvrent un compteur changeant d’emplacement entre points de coupure, alors que d’autres boucles peuvent éviter chaque point. Les transferts symboliques exacts d’un pas unitaire proposent des gardes du compteur source et un rang de secours avec un autre emplacement à un point ; toutes les gardes et tous les rangs exigent des preuves complètes des transitions. Les 192 cas couvrent registres, cadres, temporaires de fonction, les deux ordres d’octets, des compteurs de 1/3/4/8 octets, des étiquettes indépendantes et des témoins sans déplacement. Résultats ou étiquettes modifiés, mauvais rangs, mises à jour non terminantes, gardes absentes et budgets insuffisants d’inférence ou de preuve finale sont refusés. Le parcours utilise le quota existant de nœuds symboliques ; les sélecteurs de graphe optionnels peuvent garder un budget nul. Les cas incluent le décompte jusqu’à zéro et l’incrémentation jusqu’à une borne d’entrée. La découverte d’un compteur diffère l’élimination des bornes et des gardes de champ jusqu’à la reconstruction de tous les modèles de coupure ; l’élargissement habituel et la preuve indépendante continuent. La matrice des états complets comporte douze groupes nommés selon le stockage, le sens et le transfert, avec seize combinaisons chacun ; CTest rapporte et limite séparément chaque groupe.

`LowIRLoopRefinement.GuardedCuts*` et `BinaryLowIRLoopRefinement.GuardedCuts*` couvrent PC répétés, registres/cadre/drapeaux, ordres des octets, domaines non sélectionnés finis ou cycliques, recouvrement, mauvais côté, généralisation, témoins de valeurs indéfinies, métadonnées, empreintes et budgets. Des tests natifs indépendants prouvent deux contextes R10 au même PC et l’antériorité du contrôle des frontières non auditées. La certification ABI reste séparée.

`BinaryLowIRLoopInference.NativeSelectors*` couvre deux contextes de registre, des contextes distingués uniquement par le cadre, trois domaines conjoints, des modèles inséparables, des mutations des origines et du corps natif, ainsi que les budgets indépendants exacts et réduits d’une unité. Le nombre d’itérations est arbitraire, sans constante d’entrée ajoutée.

`NativeSelectorsGeneralize*` vérifie la récupération automatique et les preuves natives complètes de phases alternées dans les registres et le cadre, y compris les masques d’octet aux bits hauts symboliques. `NativeSelectorState*` couvre les rangs/corps incorrects, les corruptions hors masque, les affectations invalides et les budgets de travail/métadonnées exacts ou réduits d’une unité. Des plans explicites valides composent aussi le constructeur réel avec des vérifications natives complètes avant et après : coupes avec et sans chevauchement, provenance du préfixe original conservée, scans de repli facturés et débordements temporaires refusés. Cette couverture reste distincte de l’inférence automatique.

`DarwinIndirectRecordCalls` vérifie le contrat MakeScale actuel et ses 22 mutations d’import/ABI, puis consomme un résultat privé complet de 48 octets avec la preuve partagée de copie par valeur. Les plages mal alignées, décalées, chevauchantes ou hors cadre sont refusées. Supprimer l’effet d’écriture certaine entraîne aussi un refus, même si l’ABI de retour complète est conservée.

`SourceFrameAnalysis.IncomingResultAddressNeedsCompleteEntryIdentity` rejette dix mutations d’entrée, de porteur ou d’écriture et l’absence d’ABI d’entrée. `NativeSourceHints.IndirectResultTailCallRetainsExplicitOutputAddress` relifte une queue directe et vérifie le paramètre de sortie explicite, six écritures et le contrôle de publication.

`NativeSourceHints.FourDoubleCallerDemandNeedsEveryUnchangedCarrier` contrôle les quatre voies basses, les écritures hautes indépendantes et neuf mutations de déclaration ou de contrôle. `FourDoubleReturnRequiresEveryComputedLowLane` rejette douze cas de résultat incomplet ou de contrat périmé. `DarwinNativeRecordReturns.FourComputedDoublesExecuteAtO0AndO2` compare les 32 octets à un oracle arithmétique indépendant sur 2048 cas par niveau d’optimisation.

`DarwinIndirectRecordCalls.AffineInvertSnapshotsItsCompleteAliasedInput` exécute 2560 cas à O0 et O2, avec entrées/sorties identiques, chevauchantes ou séparées. Il contrôle les bits d’entrée, un appel, les 48 octets du résultat et tout le stockage gardé. Cet oracle valide la copie physique et la capture, pas l’exécution de la machine originale ou du SDK natif. Le test des contrats matriciels/affines courants conserve 22 mutations rejetées par contrat.

`DarwinIndirectRecordCalls.AffineTranslatePreservesScalarBitsAndSnapshotsAliasedInput` exécute 2560 cas à chacun des niveaux O0 et O2. Il vérifie les motifs binaires des deux scalaires, les six champs d’entrée, un appel, tous les octets de sortie et la mémoire protégée pour des positions identiques, chevauchantes ou distinctes. Quatre mutations de l’ABI scalaire et les 22 mutations communes d’importation/ABI sont refusées. Le substitut bit à bit vérifie les arguments physiques et la copie préalable ; ce n’est ni un oracle mathématique de translation ni une exécution du code machine original.

`NativeFloatingReturnProof.HFAResultFieldsNeedTheExactCompleteDefinedCall` couvre neuf sélections de champs et dix-sept mutations refusées de l’appel, du registre, de la largeur, du décalage ou de SSA. `HFAFieldExtractionNeedsADominatingCall` refuse un producteur sur un chemin frère. `NativeSourceHints.HFAFieldTypeRequiresCurrentCallAndFrameProofForPublication` lifte un appelant ARM64 de cinq instructions, relifte le résultat scalaire déduit et vérifie la publication ; un fournisseur incorrect ou l’absence de restauration LR/SP est refusé. Ces tests portent sur les types et projections source, pas sur l’exécution du corps machine original.

La préemption explicite CPU0, le temps virtuel et les limites sont décrits dans [l’ordonnancement des pilotes](driver-scheduling.md).

`SwiftOnceSources.FoldedObjCGetterTailsExecuteOnceAndRetainsAtO0AndO2` replie de vraies queues de retour ARM64/x64, avec retain combiné ou séparé et prédicats séparés ou intégrés, puis exécute le C produit avec des substituts du runtime à O0/O2. Il vérifie les bits du résultat, une initialisation unique, l’ordre des appels et une valeur en cache modifiée. `FoldedObjCGetterTailsRevalidateCurrentStorageAndCalls` refuse les mutations de largeur, ordre, intrinsèques, stockage, résultat, appels et imports actuels malgré un plan enregistré. Ces contrôles utilisent du code et des substituts contrôlés ; ils n’exécutent ni la machine WMF d’origine ni le runtime Swift natif.

`SourceFrameAnalysis.CompleteOutput*` couvre les préfixes complets ou courts, les jointures de tous les retours, les écritures SDK terminales, les octets manquants, les fuites de pointeurs et les restrictions de porteurs. Les cas appelants refusent les certificats absents ou courts, le mauvais alignement, les limites du cadre et le chevauchement des registres sauvegardés, les alias, l’invalidation par une écriture ultérieure et les valeurs opaques vivantes. `NativeSourceHints.CompleteNativeOutput*` rejoue des producteurs et consommateurs ARM64 assemblés, exige toute la plage d’entrée SDK et refuse les preuves périmées de code, CFG, ABI, audit, fournisseur et occurrence d’appel. Ces vérifications portent sur l’initialisation des octets et l’acceptation du code source, sans exécuter le corps machine original ni certifier un retour logique natif.

`MedCallingConvValueFlow.FPInputsFollowOnlyAuthenticatedCallPrefixes` / `NativeSourceHints.PreservedFPPrefixesRetainAllEntryInputsAfterSDKCalls`: Les régressions du préfixe vérifient trois lectures valides et dix-neuf cas refusés de porteurs, préfixes, rattachement d’appel et valeurs inutilisées. Un appelant ARM64 assemblé préserve les quatre voies double entrantes pendant un appel SDK ; un nouveau lifting vérifie l’ABI complète et l’acceptation du code source. La méthode WMF acceptée et inchangée `0x36350` réussit aussi 2048 cas à O0 et autant à O2 face à une expression native CoreGraphics indépendante de retournement, translation, normalisation, concaténation et application, avec contrôle des 32 octets, du récepteur/sélecteur et des protections d’entrée, y compris les dimensions nulles, négatives, infinies et NaN. Le corps machine WMF original n’est pas exécuté.

`SourceABI.SwiftEntryCapturesAndReturnsTheErrorRegisterOnEveryPath` vérifie la capture ARM64/x64, les deux chemins de retour et le refus des preuves de transport absentes ou modifiées. `NativeSwiftCallsKeepBothResultsAndPostCallErrorBranches` conserve le résultat, le registre d’erreur actualisé et la condition suivante, avec collisions de noms privés et les deux ordres d’émission. Le C généré s’exécute à O0/O2 sur la cible Darwin native, comparé à des oracles indépendants de succès/échec. `SwiftFunctionSymbols.RegularExpressionInitializerRetainsContextAndError` refuse les alias, symboles complets modifiés, entrées hors code et formats d’image non pris en charge. Ces tests n’exécutent pas le constructeur WMF original et ne prouvent pas la récupération complète des méthodes appelantes.

`NativeSourceHints.SwiftErrorDeclaration*` reconstruit les entrées ARM64/x64 assemblées après remplacement d’une ABI scalaire observée par la déclaration du compilateur. L’absence ou l’incomplétude de l’audit courant interdit ce remplacement ; les contrats de source explicites dans les options, MedIR ou HighIR restent prioritaires. Les tests d’entrée rejettent aussi une marque de sortie d’erreur MedIR absente ou une largeur d’opérande incorrecte avant la conversion vers HighIR.

La capture d’entrée reste une racine de vivacité lorsque tous les chemins écrasent le registre d’erreur, y compris lors du nettoyage final de la source après la liaison once. `NativeSourceHints.SwiftErrorCallsRequireCurrentDirectNativeProjection` rejette les fonctions appelées absentes, nulles, modifiées ou non prouvées, ainsi que les cibles modifiées, appels indirects, résultats incomplets, opérandes absents et effets incompatibles.


`SwiftFunctionSymbols.RepeatedDeclarationsKeepEveryRecordField` vérifie les enregistrements dupliqués identiques et rejette les noms, tailles, provenances de limites ou origines modifiés. `NativeSourceHints.SwiftErrorCallResults*` teste l’inférence automatique des appelants ARM64/x64 et rejette les cibles actuelles absentes, les opérations machine modifiées, les audits périmés, les ABI incomplets et les extractions de résultats absentes, réduites ou sans lien. L’exécution du code d’entrée couvre aussi des déclarations de débogage facultatives contradictoires en conservant la convention liée et les rôles d’erreur et de contexte.

Les générateurs de witness Swift vérifient `CurrentValueSubject: Publisher` et `Range<Bound: Comparable>: RangeExpression` sur ARM64/x86-64 pour macOS et Mac Catalyst. `scripts.tests.test_generate_swift_witness_contracts` rejette les modifications des entrées génériques, types ou membres de réponse des métadonnées, prototypes, fournisseurs d’exportations et les flux incomplets. `ObjCSourceBindings.SwiftWitnessUndefRequiresExactDescriptorContract` et `SwiftWitnessUndefRejectsUnprovedInputAndABI` vérifient les deux descripteurs sur les deux architectures, avec 33 mutations par descripteur et architecture concernant l’identité runtime/import, le stockage faible ou contradictoire, l’ABI et les effets. Ces catalogues n’accordent aucun contrat de disposition ou d’emprunt de pile.

`scripts.tests.test_generate_swift_data_declarations` vérifie la requête complète du descripteur `String.Index` et rejette les changements de cellules symboliques, octets ou longueurs de recette, flux de métadonnées/cache, ABI runtime et les définitions dupliquées ou manquantes. `ObjCSourceBindings.SwiftRangeIndexDescriptorKeepsItsCompleteRecipe` vérifie le descripteur non initial à l’offset 3 sur les deux architectures ; `SwiftRangeIndexDescriptorRejectsStaleIdentityAndRecipe` rejette 20 mutations par architecture et revalide les indications d’adresse publiées ainsi que l’émission des helpers.

`ObjCSourceBindings.PrivateFramePointerTailRequiresExactStoreOnEveryPath` couvre les cycles de variables objet après fusion des PHI et une valeur de pile privée dans le même cycle. Le cycle d’objets préserve le stockage exact du pointeur ; une valeur de pile, un écrasement partiel ou une fuite inconnue rejette la preuve.

`ObjCCallHints.FoundationGenericNSRangeKeepsSixPointersAndTwoWords` vérifie les deux architectures, fournisseurs et tous les arguments et résultats ; il rejette les imports faibles, décalages, fournisseurs étrangers, symboles périmés et effets d’emprunt inventés.

Le lecteur String de `scripts.tests.test_generate_swift_witness_contracts` vérifie le flux complet, rejette 28 modifications du stockage, de l’ABI et du flux ainsi que sept déclarations ambiguës et borne l’entrée. Les tests de liaison couvrent quatre descripteurs sur les deux architectures avec 33 mutations par paire. L’identité n’accorde aucun agencement de pile ni emprunt.

`PreparedFiniteKeys.*` vérifie la destruction du contexte et le renommage, l’ordre et les limites des projections, l’invalidation explicite après déplacement, les résultats malformés ou incomplets, les domaines vides ou non uniques et les limites exactes de capacité. Les régressions existantes du cache et des décalages couvrent aussi ce chemin.

`SourceABI.SwiftPointTransformKeepsTwoFloatingInputsAndResults` rejette les changements de registres, de disposition, de contexte et de résultat indirect sur les deux architectures. `SourceABI.SwiftPointForwardingPreservesBothIEEECarriers` exécute le code de transfert avec -O0/-O2 et vérifie les zéros signés, sous-normaux, infinis et charges NaN des deux champs. Les tests de déclaration acceptent les formes du compilateur et les arguments nommés, et rejettent les signatures modifiées et les identités ambiguës.

La fixture MainActor vérifie le flux complet des métadonnées fixes et de la table statique, et rejette les changements de stockage, d’ABI, d’extraction ou d’identité, les effets supplémentaires, les déclarations absentes ou dupliquées et les budgets dépassés. Les deux catalogues exigent les trois exports SDK pour chaque cible. Les tests de liaison couvrent les quatre descripteurs sur arm64/x64 avec 33 mutations par descripteur et architecture. Le test d’exécution sur l’hôte compare la table publique pour cinq motifs binaires de l’argument d’instanciation.

`BitVectorEncodingClone.WatchMigrationAndGrowthOutliveTheSource` agrandit les tables et listes après copie et destruction de la source, modifie indépendamment une copie sœur, interrompt la propagation après une visite et vérifie les modèles complets repris contre les clauses originales et des relations booléennes indépendantes.

`ObjCCallHints.SwiftPublishedAccessorsKeepOpaqueValueAndAllKeyPaths` vérifie les deux accesseurs sur ARM64/x86-64 et les deux fournisseurs Combine canoniques, en rejetant neuf mutations d’ABI et huit d’identité d’importation par combinaison. La validation SDK indépendante exécute le C généré des deux configurations source à O0/O2 sur ARM64 et compare les 24 octets, les gardes d’entrée/sortie et deux identités owner sur 128 appels. Huit configurations de compilation croisée couvrent les deux architectures sur macOS/Mac Catalyst. L’oracle conserve les références consommées par le setter et n’accorde aucun raccourci de propriété ou d’emprunt au produit.

`ObjCCallHints.SwiftMainActorSharedKeepsObjectAndMetatypeContext` vérifie les transporteurs complets du résultat et de swiftself sur ARM64/x86-64, en rejetant dix mutations d’ABI et dix mutations d’identité d’import par architecture. La validation indépendante du SDK exécute le C généré sans modification pour les deux configurations d’architecture source à O0/O2 sur un hôte ARM64 : 128 appels préservent l’identité du singleton et du métatype ainsi que l’équilibre des références. Huit configurations de compilation croisée couvrent macOS et Mac Catalyst sur les deux architectures ; l’exécution native x86-64 constitue une couverture distincte.

`BitVectorEncodingClone.RootQueuePreservesDecisionsAcrossGrowthAndBudgets` vérifie le mélange de variables racine et indécidées, les racines hors décision, la copie d’une copie, la destruction des sources, l’ajout de variables, les deux polarités par défaut, l’interruption bornée et la reprise, les conflits et redémarrages. Les modèles complets et tous les compteurs doivent correspondre à un encodage neuf.

`ContextFiniteProofs.*` vérifie l’isolation des contextes et propriétaires, leur remplacement, le déplacement des jetons, les prédicats exacts et projections ordonnées, l’ajout de nœuds, les résultats complets ou incomplets, les limites de stockage et l’éviction LRU. Les tests de trame exigent la requête finale d’unicité avant stockage et maintiennent la limite de nœuds même en cas de succès du cache.

`LinuxPriorityTests.cpp` vérifie les états explicites, l’isolation des threads, les observations absentes, le JSON mal formé, l’admission des profils et les effets des refus. Des programmes bruts x64/AArch64 indépendants à O0/O2 vérifient le bornage nice, la réduction des arguments à 32 bits, les permissions CAP_SYS_NICE/RLIMIT_NICE et le codage getpriority du noyau. Exécuter `LinuxPriority.*` et `Backends/LinuxPriorityProcess.*` dans `NeverDLinuxProcessTests`, puis les suites complètes des processus Linux, Android natif et API publique de processus pour les changements partagés noyau/JSON. Les transports natifs facultatifs absents restent des tests explicitement ignorés.

`LinuxKernelAvailability.*` valide les entrées d’absence explicite et l’admission des profils. `Backends/LinuxKernelProcess.*` utilise des programmes bruts indépendants x64/AArch64 à O0/O2 pour vérifier ENOSYS avant les arguments et le rejet persistant des appels non spécifiés ou sans rapport. Le test Android compare SVC brut à `syscall` de Bionic, en distinguant retour brut et effets sur errno. Les changements de disponibilité nécessitent ces tests ciblés, les suites complètes des processus Linux et de l’API publique, ainsi que les suites Android syscall, entrée native et signaux.

`CompletedQueryCache.*` vérifie les domaines complets sur un octet, chaque emplacement compact, la croissance, l’isolation du contexte et du propriétaire, les entrées invalides ou incomplètes et les limites exactes de stockage. Les branches natives conservent leurs coûts logiques fixes et les budgets exacts ou réduits d’une unité malgré le travail évité par les réponses complètes.


`BinaryLowIRRefinement.NativeTargetDomainsKeepIndependentProjections` / `FrameOffsets.FrameAndJointTargetProjectionsKeepIndependentSearches` vérifient les chaînes répétées de cibles natives avec changements de branche et écritures de trame symboliques, les coûts logiques fixes, les budgets exacts ou insuffisants d’une requête, les limites de cibles invalides, l’épuisement des portes et les observations finales incorrectes. Les projections alternées de trame et de cibles corrélées préservent aussi les tuples complets, l’ordre des observations et le refus des résultats incomplets lors du remplacement du prédicat.
`FrameOffsets.Cached*` vérifie les translations avec bits hauts libres de la racine, le repliement non signé, les changements de forme des sommes, les deux modes de cache, la séparation des prédicats, la capacité nulle, les refus de budget de requêtes/nœuds et la distinction entre domaines vides et non uniques. La première requête conserve une preuve complète ; les translations suivantes peuvent utiliser une preuve déjà achevée sans budget de requêtes restant.

## Contrats des noyaux Android GKI publiés

`AndroidTestExecution.def` donne à `FiniteRegistryRejectsBeforeSuccessAndCanBeReused` un délai CTest total de 120 secondes et `RUN_SERIAL`. Chacune des deux charges conserve sa limite propre de 30 secondes ; la sérialisation évite la contention entre tests de capacité. Les six variantes O0/O2 et de relocation suivent cette politique.

`LinuxPIDFD.*` vérifie avant chargement les branches, enums invalides, conflit GKI/absence et catalogues mal formés, excessifs ou contradictoires. `Backends/LinuxPIDFDProcess.*` exécute des appelants O0/O2 x64/AArch64 indépendants pour les huit branches: flags, allocation commune, limites, fermeture/réutilisation, catalogue fermé, erreurs de non-chef et ordre scalaire/vectoriel. Les cibles absentes et non-chefs précèdent l’épuisement FD; les flags de thread et le catalogue vide avec self implicite sont couverts. Les vecteurs opposent longueur négative précoce et métadonnées suivantes inaccessibles, ainsi qu’une étendue originale dépassant la limite utilisateur alors que l’étendue plafonnée tient, pour pidfds et les deux flux capturés. Les cas Android `ReleasedGKIProcessDescriptorsShareRawAndBionicOwnership`, `ReleasedGKIVectorImportRetainsRawAndBionicErrors` et `ReleasedGKICatalogueRetainsRawAndBionicLookupErrors` conservent erreurs brutes, errno Bionic, catalogue et épuisement sur six profils de relocation. Exécuter ces cas puis les suites Linux processus, Android native et API publique complètes. Les tests exécutent le modèle sans démarrer les huit noyaux GKI. Voir les [contrats GKI publiés](android-gki-kernels.md).

`ProcessCPUClocksRetainIdentityAndIdleSeparation`, `ProcessCPUClocksKeepMissingObservationBoundaries`, `LinuxClock.ProcessCPUObservationsShareAliasesAndRemainFixedWhileIdle`: Vérifie les huit révisions : identité brute/Bionic, PROF/VIRT/SCHED, 32 bits bas, cible avant faute de pointeur, observations absentes, alias, secondes CPU non négatives et séparation CPU/repos mural. `AndroidTimeTests.cpp` vérifie sorties et sentinelles ; le syscall coopératif vérifie le TID courant non chef.

`ZeroTimeoutPollRetainsReadinessAndOrderedCopies` vérifie les appels bruts O0/O2 des huit GKI : descripteurs vivants, négatifs ou fermés, doublons, réduction des arguments, ordre délai/masque, timespec nulle en lecture seule, import complet avant sélection et conservation des premiers `revents` lors d’une faute ultérieure. `ZeroTimeoutPollKeepsUnobservedBoundaries` maintient les limites inconnues du noyau, des ressources, masques, attentes et disponibilités. `ReleasedGKIZeroTimeoutPollSharesRawAndBionicResults` vérifie sous Android la table commune et errno dans six profils de compactage.

## Attributs de répertoire groupés bornés

bulk-attributes vérifie groupes complets, ensemble noms/types, gardes des octets inutilisés, low32 FD, mots bitmap, erreurs natives, dup, open indépendants, EOF et rewind zéro. Modes littéral/inconnu uniquement virtuels. Les modèles couvrent aussi stat complet, invalidation, noms NFD/255 octets, alias entrée/sortie, erreurs de transport/budget, déplacements/SWAP/suppression/réutilisation et droits explicites. Inventaire requis :65 cas par plateforme,195 ARM64 et130 Intel. Seul ARM64 HVF correspondant est vérifié localement. native5s, guest/Python5,000,000us/quantum1024 et public10s sont inchangés.

## Liens physiques Darwin bornés

link suit la cible symbolique finale ; linkat flags=0 choisit le lien lui-même, AT_SYMLINK_FOLLOW sa cible. Seuls low32 0/0x40 sont admis ; les autres bits bas donnent EINVAL avant import. Recherche source et EPERM des répertoires précèdent la destination ; une destination existante donne EEXIST. La destination exige le droit de mutation et le même domaine de montage explicitement établi. Alias initiaux et conflits connus de périphérique, mode ou flags restent exclus.

Un alias ne consomme que l’entrée et le chemin/NUL, sans nouvel inode. Octets, droits d’attributs, validité des métadonnées et baux de mapping appartiennent à l’objet partagé. Les politiques explicites actualisent compte de liens et ctime ; sans elles, stat complet reste inconnu. Les attributs invalident stat, le contenu invalide les observations d’attributs. Descriptions et derniers mappings conservent les coûts retirés ; seul un coût immédiatement libérable est crédité. Les sous-arbres utilisent identité et parent exacts ; les alias externes restent en place et les cibles relatives utilisent le parent sélectionné.

Après plusieurs noms, F_GETPATH/ATTR_CMN_NAME restent non pris en charge même avec un ou zéro nom ; aucun modèle général de cache APFS. bulk NAME utilise l’entrée réelle, rename/SWAP du même objet conserve les deux noms. Casse EXCL, O_SYMLINK, Intel HVF, iOS physique, ACL, mappings cohérents/signaux EOF, dyld, Mach IPC, threads et frameworks complets restent des lacunes. Seul ce contrat étend les exclusions précédentes.

```text
link(9), linkat(471), AT_SYMLINK_FOLLOW=0x40
DarwinFiles, FileEntry, LinkEntry, NameIdentity, Contents, LinkNode
LinkedNames, HadMultipleNames, DetachedNames
F_GETPATH, ATTR_CMN_NAME, getattrlist(220), fgetattrlist(228), getattrlistat(476)
getattrlistbulk(461), O_SYMLINK
hard-links
hard-links-values
hard-links-name-unsupported
hard-links-attributes-unsupported
HardLink*, HardLinksShareObjectsAndRetainExplicitNameBoundary
native5s / compile120s / drain1s / reap1s
guest/Python5,000,000us / quantum1024 / public10s
34 model cases / 20 guest cases / 20 public cases / 5 Python profiles
65 mandatory workloads per platform / ARM64 195 / Intel 130
```

bulk-attributes vérifie groupes complets, ensemble noms/types, gardes des octets inutilisés, low32 FD, mots bitmap, erreurs natives, dup, open indépendants, EOF et rewind zéro. Modes littéral/inconnu uniquement virtuels. Les modèles couvrent aussi stat complet, invalidation, noms NFD/255 octets, alias entrée/sortie, erreurs de transport/budget, déplacements/SWAP/suppression/réutilisation et droits explicites. Inventaire requis :63 cas par plateforme,189 ARM64 et126 Intel. Seul ARM64 HVF correspondant est vérifié localement. native5s, guest/Python5,000,000us/quantum1024 et public10s sont inchangés.

`MaterializedRuntimePreservesOwnedObjectsOnNativeWindows` vérifie exécution modélisée originale, restauration, permissions et exécution native Windows des deux images : réallocation/libération du tas, pointeurs intérieurs encodés, réarmement FLS, verrous récursifs, LastError et pages virtuelles réservées, engagées et protégées. `MaterializationRequiresKnownSupportedState` refuse version absente et TLS dynamique. `RuntimeRestorationHasTheSameCAPIAndCLIContract` compare octets exacts et rapports. Les contrôles de construction Linux et observations Wine ne remplacent pas les preuves de durée de vie sous Windows natif.

`NeverDUnpackDriverTests` couvre entrée, imports noyau, ressources conservées, ABI, exports, ordonnancement, requêtes et déchargement, C API/CLI et somme PE. Les cas KVM/WHP obligatoires et ImageHlp sous Windows ne prouvent pas un chargement noyau natif. [UNPACK](unpack.md).

`NeverDKernelSnapshotTests` vérifie les instantanés de diagnostic après une faute mémoire terminale ou une instruction non prise en charge. Les états validés des périphériques et de la distribution restent lisibles, sans effacer la faute initiale ni autoriser un nouvel accès CPU. Les propriétaires corrompus, listes cycliques, extensions invalides et pointeurs de distribution partiellement initialisés restent rejetés. La validation native KVM/WHP exige les cas du backend correspondant.

`KernelUnpackStateTests.cpp` ajoute à `NeverDKernelSnapshotTests` neuf cas portables couvrant les contrats d’allocation des pools, les copies indépendantes, les durées de vie libérées, la mémoire manquante et les dépendances restantes. Les cas de faute terminale capturent aussi les pools vivants. `UnpackDriver.StoppedViewOwnsLivePoolContentsAndContracts` vérifie l’état public de l’observateur après la destruction de la session. Ces cas sont obligatoires dans le contrôle natif des pilotes et ne certifient pas une restauration dans le noyau natif.

Les régressions de surveillance des écritures vérifient leur visibilité avant l’instruction suivante, le comptage exact sans journal des écritures et la propagation des erreurs de l’observateur. Les contrats legacy et checked sont obligatoires sur les backends KVM/WHP correspondants.

`UnpackDriver.CommittedWriteWatchesSuspendBeforeTheNextInstruction`; `UnpackDriver.CommittedWriteObserverFailuresRemainAPIErrors`.

## Tests de l’état opaque

`X86PreservedState.*` vérifie formes scalaires fraîches, alias exacts, réinitialisation stricte et refus des octets/séquences/versions périmés. `OriginalBinaryUndefinedIndependence.*Opaque*` couvre branches, appels internes, cibles indirectes exhaustives, profils exacts et budgets de métadonnées exacts/moins un calculés par décodage indépendant. `BinaryLowIR*.*Opaque*` couvre témoins et choix indéfinis arbitraires, sources inductives multiples, refus tardifs de rang/budget, préservation scalaire depuis l’entrée réelle et modification d’octets d’une source ultérieure à LowIR identique mais résumé différent. `NativeUndefinedIndependence.*Opaque*` et `NativeStackControl.*FreshMemoryCall*` vérifient intérieurs de groupes, frontières avant coupure, reçus périmés et cible évaluée avant mutation de pile. Reconstruire les consommateurs concernés, dont `NeverDInterpreterLLVMRefinementTests` ; rapporter séparément sanitizers, fautes compilées et tests ordinaires.

`scripts/check_windows_nonlocal_finally.py` compile et exécute nativement des programmes MSVC x86/x64 à O0/O2, avec et sans GS. Six cas distinguent les appels ordinaires et le déroulement dans finally, les sauts conditionnels vers la fonction parente et les return qui arrêtent le déroulement. Les répétitions vérifient les zones de garde locales et la chaîne x86 ; une trace de nettoyage volontairement modifiée doit être rejetée par les attentes originales. Le job Windows EH conserve les empreintes des sources et images, les sorties du compilateur, les cartes de liaison et les observations. Dans l’environnement MSVC correspondant, préciser `--arch x86` ou `--arch x64` et `--output`. Il s’agit d’une référence du runtime original, pas d’une preuve de prise en charge de ces transitions non locales par NeverD. Quatre nouveaux cas déclenchent une seconde exception dès la reprise du parent ; deux vérifient un compteur de l’appelant avec gardes. La chaîne x86 est contrôlée après chaque appel et au point de reprise. Le schéma 2 est requis ; les anciens relevés finaux ne suffisent pas.

`scripts/check_windows_native_seh_resume.py` teste séparément un protocole expérimental Windows x64 LLVM/CRT à O0/O2. `_local_unwind` reçoit le SP physique et la continuation adressable du parent, distincts du cadre source. MASM vérifie huit GPR préservés, XMM6–XMM15, SP et gardes, le suffixe exécuté ou sauté et une seconde exception. Outils et empreintes sont conservés. Le succès ne permet pas la reconstruction NeverD et ne résout ni PE32, ni les alias échappés, ni l’imbrication arbitraire, ni les deux sorties C. Utiliser `--output` dans MSVC x64 natif. L’entrée de workflow `windows_eh_protocol_only` exécute ces expériences natives sans reconstruire NeverD ; elle ne remplace pas les régressions du moteur.

`scripts/check_windows_native_seh_bridge.py` Un pont x64 à cadre fixe possède en assembleur les reprises et unwind, et appelle LLVM optimisé par ABI ordinaire. O0/O2 couvrent chacun huit chemins et 256 appels, octets bruts, codes réels, compteurs et erreur persistante, avec six contrôles corrompus. Sources exactes, unwind/load-config final et CRT résolu sont conservés. Autorité mémoire, imbrication arbitraire, concurrence, EHCONT/CET et reconstruction de production restent non prouvées.

`RegistrationTryLevel.EH4Publication*` et `EH4CookieStoresMustOwnDistinctPrivateBytes` vérifient les cadres directs PE32 EH4 avec allocation ADD/SUB, sauvegarde des registres, cookies empilés et écritures disp8/disp32. Les sources ou décalages modifiés, les cookies qui se chevauchent et les écritures dans les registres sauvegardés ou les données de gestion du runtime doivent être rejetés ; le LowIR partagé vérifie séparément les valeurs et leur durée de vie.

`PipelineOutcome.SourceEHRefusalsAgreeAcrossSingleAndShardedEmission` vérifie la projection source avec et sans optimisation pour PE32, ELF et Mach-O sur x86, x64 et AArch64. Les émissions LLVM monofonction et fragmentée conservent le même contrat EH natif explicitement incomplet ; la réécriture binaire le refuse toujours.

`RegistrationCallNoReturn` refuse les étendues, cibles ou plages d’opérations modifiées, les appels conditionnels et une architecture ou un format incorrects. Le test PE32 réaligné couvre un appel terminal prouvé indépendamment et une continuation ordinaire dont la suppression exige une preuve actuelle ; une preuve mémoire invalide ne recrée pas une arête déjà absente.

`SafeSEHReference.*` vérifie l’appartenance à une table SafeSEH immuable, les stockages malformés ou ambigus, les relocalisations, les autres architectures/formats et l’ordre des déclarations entre fragments. `PipelineOutcome.NativeFinallyInputsRetainSourceLLVM` utilise `NEVERD_NONLOCAL_FINALLY_INPUTS` pour vérifier 32 combinaisons LLVM des fixtures MSVC natives x86/x64, O0/O2 et GS, avec ou sans optimisation source. LLVM et les signatures des appels résolus sont vérifiés ; la reconstruction native x86 non prise en charge doit toujours être refusée. Le job Windows EH dédié télécharge l’artefact natif et exécute cette matrice ; sans répertoire d’entrée, le test est explicitement ignoré.

`RegistrationPrologueSaves.*` et `PipelineOptNone.*` vérifient la mémoire source, les arguments et sélecteurs protégés, ainsi que l’optimisation du code ordinaire. La matrice MSVC valide l’export x86 `/Od` (`/GS-`, `/GS`) `nonlocal_finally_return` avec contrôle COFF indépendant. `check_windows_finally_rewrite.py` compare les IR brut et optimisé dans les deux modes de patch à deux bases imposées : 24 exécutions, 1536 appels, gardes de pile et de chaîne, et témoin négatif. L’adaptation EXE vers DLL ne change que les en-têtes, exige l’absence de TLS et conserve le code ; un observateur SEH extérieur fournit la recherche d’exception. Les autres formes MSVC restent des tests d’analyse et de refus.

`RegistrationEH4Wrapper.*` couvre les deux bases, les données mutables ou immuables, les branches MXCSR, les définitions sur chaque chemin, l’isolation du cadre, les chevauchements et les relocations PE exactes. Chaque profil MSVC possède un témoin négatif indépendant.

`LocalUnwindInsideCheckedSEHHandlerCarriesTheParentFrame` vérifie les appels de déroulement local depuis un gestionnaire SEH Windows x64 certifié et les entrées ordinaires/exceptionnelles partagées. Les contre-exemples couvrent allocation incohérente, SP instable ou partiel, racines indépendantes, entrée incomplète, arcs exceptionnels absents ou falsifiés, budget épuisé, mémoire de pile inconnue, relocalisations externes et runtime non fiable. La preuve LowIR et le certificat du module alimentent la vérification SSA ; les tests de continuation retournée gardent leurs règles d’entrée distinctes.

`OrdinaryInternalReturnsRetainTheParentsReturnPC` et `OrdinaryInternalWritesCanUseTheParentsPrivateAllocation` vérifient la corruption du PC du parent et les écritures locales disjointes sur PE, ELF et Mach-O x64, ainsi que ELF i386. Préserver seulement le PC de l’appelé ne suffit pas à autoriser un appel ordinaire.

`LLVMFrameSlotProof.RepeatedClosedQueriesDoNotRepeatProofWork` borne le travail des requêtes positives et négatives répétées sur x86, x64, ARM et AArch64. Les tests de contexte conservent les refus pour valeurs liées, SP d’entrée, largeur et budget nul, et abandonnent les réponses après un graphe possible provisoire ou reconstruit et un changement de fonction.

`RegistrationState.LocalUnwindRetiresLevelsAfterCheckedFinallyEffects` vérifie aussi les arrêts sous une borne, les sorties sentinelles, les liens parents sautant l’indice demandé et les réunions de niveaux d’arrêt distincts. Un corps finally absent reste refusé lorsqu’il est parcouru ; un nettoyage sauté ne fournit aucun effet d’écriture de frame.

`RegistrationState.LocalUnwindRetiresLevelsAfterCheckedFinallyEffects` couvre aussi les bornes constantes hors de la table, la moitié haute des valeurs non signées et -2. Les sorties sans itération conservent le niveau initial et les faits mémoire du cadre ; les bornes dynamiques et les niveaux courants invalides restent refusés.

`RegistrationState.MalformedSEHScopeGraphsPublishNoStateFacts` vérifie les mauvaises sentinelles, cycles, liens futurs/hors limites, niveaux initiaux et rôles handler/filtre malgré une analyse syntaxique complète. Les contrôles d’état initial actif et de table vide préservent les sentinelles valides EH3/EH4. Les adresses trop larges des handlers et filtres sont également refusées sans publier de faits.

Le solveur source des états d’enregistrement partage un contrôle des zones administratives entre les emprunts d’objets, la construction des objets catch et les écritures local-finally. `RegistrationState.SEHObjectBorrowsExcludeSavedStackAndExceptionPointers` et `SEHObjectWritesCannotBorrowWholeOrPartialCookieCells` vérifient les lectures, écritures et chevauchements partiels EH3/EH4 avec SavedESP, les pointeurs d’exception et les cookies. `RegistrationCallback.RealignedCatchObjectsCannotReplaceRuntimeAnchors` protège le cadre d’entrée sauvegardé indépendamment des lectures ultérieures. Les objets ordinaires adjacents restent admissibles.

`RAMReservationTests.cpp` vérifie les témoins publics pour les écritures identiques et ABA, les plages retenues, la réutilisation des adresses, les mappings partagés, le rollback, l’annulation, les écritures validées avant une faute et l’exécution opaque. `UnpackDriver.RelocationFactsRequireUninterruptedLoaderWrites` vérifie les faits possédés aux adresses préférées, inférieures et noyau : restaurer les octets ne rétablit pas la provenance. `DriverGuardExecution.SessionFixupsInvalidateOriginalLoaderFacts` distingue les corrections CFG actives des pointeurs de repli inactifs.

`UnpackDriver.SnapshotPreservesOnlyUnmodifiedLoaderRelocationFacts` vérifie la sortie PE, un lecteur DIR64 indépendant, le rebasage du modèle et l’exclusion des enregistrements de débogage réécrits. `UnpackDriver.SnapshotRelocationFactsBindSourceAndFormatWrites` refuse les incohérences de source, base ou ordre et exclut les remplacements de formatage même à octets identiques. Ces contrôles valident les métadonnées de diagnostic, pas une récupération native.

`OnlyCanonicalWaitPreservesLocalFinallyFrameEffects` vérifie neuf formes intrinsic, l’écriture du finally dans le cadre parent, la restauration de l’ESP des arguments, le retrait de registration et les entrées de distribution des exceptions. Seul le FWAIT canonique réussit ; les huit autres formes incorrectes ou différentes restent refusées.

`NeverDNativeFinallyInputTests` possède séparément la matrice des entrées MSVC. `NeverDPipelineOutcomeTests` reste obligatoire sur chaque plateforme CI et ne dépend pas de fichiers natifs facultatifs. Le travail Windows EH construit et exécute cette cible avec ses images vérifiées. Le CI macOS sélectionne explicitement Homebrew Clang 22 pour les tests de remplacement de source, indépendamment du compilateur de NeverD. Les méthodes de sondage de pile non prises en charge restent refusées.

Les cibles de tests MSVC utilisent `/bigobj` pour les nombreux segments COFF issus des modèles GoogleTest et LLVM. Les autres compilateurs sont inchangés. Les tests de configuration vérifient la commande générée ; le CI Windows natif vérifie encore la compilation et l’exécution.

Le refus contrôlé des doubles décalages indique le compteur masqué et la largeur de l’opérande lorsque la destination et les indicateurs sont indéfinis. `X64DoubleShift` vérifie la conservation du motif par les sorties typées et l’ancienne API d’erreur, sans changement des registres ou de la RAM ni observation d’accès mémoire ; le test de pilote vérifie ce même motif avant l’envoi du scénario.

## Correctifs de source et objets natifs

L'inventaire actuel `unittests/Inputs/source-patch-expansion.json` contient 283 cas CPU, 14 de disposition, 16 de rappels, 265 de contrats d'exceptions et la liste C API exacte de l'hôte. `scripts/qualify_source_patch_expansion.py` exige cet inventaire complet, sans échec ni saut, sur un commit source exact et propre. `scripts/check_source_patch_expansion_runtime.py` exécute séparément rappels, dépendances et combinaisons IR/objet via le chargeur natif : 84 observations fonctionnelles, 84 d'exceptions et deux contrôles de bibliothèque/symbole absent par hôte. Il vérifie de vraies bibliothèques anciennes/nouvelles, les arguments flottants/sur pile, les appels répétés à l'original, le nettoyage unique, les métadonnées du chargeur et les empreintes de publication. CPU, compatibilité et processus OS natifs restent des preuves distinctes.

Les six jobs natifs OS/ISA sélectionnés ont réussi sans échec ni saut : 3669 exécutions GoogleTest, 1008 observations de processus natifs (504 fonctionnelles et 504 d’exceptions C++), 12 refus réels du chargeur, 96 images et 84 reçus de publication.

| Hôte | Source | Harness | Job CI | Tests | Observations / refus |
|---|---|---|---|---|---|
| Linux x64 | [61fb1d3e759](https://github.com/NeverSight/NeverD/commit/61fb1d3e759f6796d23341782e7f4d624295f27c) | [197126208b6](https://github.com/gmh5225/test_mac_intel/commit/197126208b665bec0db5c6dc74278931300229af) | [116845056048](https://github.com/gmh5225/test_mac_intel/actions/runs/38861651227/job/116845056048) | 626 | 168 / 2 |
| Linux ARM64 | [61fb1d3e759](https://github.com/NeverSight/NeverD/commit/61fb1d3e759f6796d23341782e7f4d624295f27c) | [197126208b6](https://github.com/gmh5225/test_mac_intel/commit/197126208b665bec0db5c6dc74278931300229af) | [116845055863](https://github.com/gmh5225/test_mac_intel/actions/runs/38861651227/job/116845055863) | 600 | 168 / 2 |
| macOS Intel | [b7a180c7ac3](https://github.com/NeverSight/NeverD/commit/b7a180c7ac35fc2f05be3568a86104d42fc32800) | [cba0906a114](https://github.com/gmh5225/test_mac_intel/commit/cba0906a11461d6e29bbe68f9337515fe084b610) | [117185095063](https://github.com/gmh5225/test_mac_intel/actions/runs/38963782346/job/117185095063) | 624 | 168 / 2 |
| macOS ARM64 | [61fb1d3e759](https://github.com/NeverSight/NeverD/commit/61fb1d3e759f6796d23341782e7f4d624295f27c) | [f6311a611e0](https://github.com/gmh5225/test_mac_intel/commit/f6311a611e095bcffb7537c7ae3b40c826d1e2e1) | [116879179194](https://github.com/gmh5225/test_mac_intel/actions/runs/38872352550/job/116879179194) | 624 | 168 / 2 |
| Windows x64 | [76ce83e138d](https://github.com/NeverSight/NeverD/commit/76ce83e138de639b8d75206c78bd5ccbb9cfd8dd) | [a42b117681f](https://github.com/gmh5225/test_mac_intel/commit/a42b117681f81d922e09d98ccb1a1c4525055947) | [116908799030](https://github.com/gmh5225/test_mac_intel/actions/runs/38881414688/job/116908799030) | 598 | 168 / 2 |
| Windows ARM64 | [76ce83e138d](https://github.com/NeverSight/NeverD/commit/76ce83e138de639b8d75206c78bd5ccbb9cfd8dd) | [cba0906a114](https://github.com/gmh5225/test_mac_intel/commit/cba0906a11461d6e29bbe68f9337515fe084b610) | [117014878954](https://github.com/gmh5225/test_mac_intel/actions/runs/38913475295/job/117014878954) | 597 | 168 / 2 |

Ces artefacts qualifient exactement les commits source et harness ci-dessous. Les commits ultérieurs d’intégration dev et de documentation ont leurs propres contrôles locaux et documentaires. Les anciens échecs ou annulations restent des échecs. Les 216 observations supplémentaires historiques, PE ARM32 et les résultats CPU/compatibilité Apple 32 bits anciens ne prouvent aucune nouvelle couverture matérielle native ou d’exceptions C++.

La qualification Windows ARM64 utilise une DLL C Unicorn ARM64 native, réellement construite à partir du sous-module fixé avec LLVM-MinGW vérifié, une bibliothèque d'import MSVC et une cible CMake explicitement substituée. La copie de compilation isolée authentifie trois corrections d'hôte : paire de sauts sans SEH, callback ARM64 de validation des pages avec synchronisation du cache d'instructions et masques immédiats 64 bits pour Windows LLP64. Les sources et la révision du sous-module restent inchangées. Cela qualifie l'hôte de la matrice CPU, sans établir la prise en charge du JIT MSVC ARM64 par défaut. Les cinq contrôles de reprise de l'hôte restent distincts des preuves des processus patchés natifs et des exceptions C++.

[source-patching.md](source-patching.md): `CPU` — source / IR / object, 283 checks.

`NeverDSourcePatchTests` · `NeverDSourcePatchMatrixTests` · `SourcePatchPE` · `NEVERD_SOURCE_PATCH_TEST_CLANG_EXECUTABLE` · `NEVERD_TEST_REQUIRE_WINDOWS_RUNTIME=1`.

`sourcePatchTargetTriple` choisit le mode ARM, l’ABI flottante ELF et le sous-type CPU Mach-O à partir de l’image. `COFFPatchObject` et `MachOPatchObject` authentifient les symboles, définitions auxiliaires／de section et enregistrements natifs sans inventer d’ID MC. Les installateurs de format enregistrent les tables réelles. Les 283 tests CPU exigent source／IR／objets, quatre architectures, trois formats, état, arguments flottants／de pile et deux rebasages non nuls. Les conteneurs Mach-O 32 bits anciens gardent du vrai code compilateur ; ils ne certifient pas un OS.

[Correctifs de source et objets natifs](source-patching.md)

```sh
cmake --build build-source --target NeverDSourcePatchTests \
  NeverDSourcePatchMatrixTests --parallel 4
ctest --test-dir build-source -L \
  '^(NeverDSourcePatchTests|NeverDSourcePatchMatrixTests)$' \
  --output-on-failure --parallel 4
```

`OriginalBinaryUndefinedIndependence.KernelPackedFlags*` vérifie IF à CPL0 avec un contrôle CPL3, la correspondance des profils et des empreintes, les refus TF/AC/IOPL, la dépendance finale obligatoire d'IF même sans observations ordinaires, la restauration et les budgets exacts ou courts d'une opération. `InterpreterMachineStateModel.GenerationRefusesUnsupportedOrMalformedInput` interdit aussi une sélection implicite de l'ABI source utilisateur. L'admission des instructions indéfinies et les guards de restauration des pilotes restent inchangés.

`NeverDX86X87IntegerLoadTests` compare les instructions originales `FILD m16/m32/m64` à Codegen, HighC et LLVMC en default/NoOpt et C O0/O2. Les valeurs binary80, les gardes, le mot de contrôle et C1 défini couvrent tous les RC, PC valides et masques d'exception. Le modèle concret exécute toutes les entrées 16 bits et les frontières des puissances de deux des entiers larges. Les contrôles négatifs couvrent états d'exception inconnus/en attente, étendues mémoire exactes, métadonnées malformées et preuve de destination vide sur toutes les branches, boucles équilibrées/non équilibrées et appels inconnus. Les conversions pures conservent état FP et remplissage. L'entrée d'une fonction part de la pile vide imposée par la convention d'appel, avec des valeurs de case indéfinies ; ailleurs, une destination inconnue ou occupée refuse la publication complète. Les oracles natifs exigent x64 GCC/Clang ; ils ne certifient ni l'état x87 complet, ni le débordement de pile, ni la priorité des fautes natives, ni l'exécution native Linux/macOS/x86-32. `NeverDLLVMCIntrinsicSemanticTests` exécute aussi `llvm.abs` scalaire jusqu'à 64 bits en C O0/O2 avec pièges de comportement indéfini, minimum signé défini et évaluation unique.

```sh
cmake --build build-release --target NeverDX86X87IntegerLoadTests NeverDLLVMCIntrinsicSemanticTests
ctest --test-dir build-release -L '^(NeverDX86X87IntegerLoadTests|NeverDLLVMCIntrinsicSemanticTests)$' --output-on-failure
```

L’exécution KVM x64 vérifiée confie toute la boucle d’instructions au thread vCPU privé via `withExecutionOwner`. La boucle conserve l’admission, les transactions RAM, les hooks et les budgets ; chaque entrée native garde ses contrôles et la priorité des exceptions. L’appelant surveille les entrées actives et attend l’acquittement de l’annulation. Les hooks CPU exécutés sur ce thread ne doivent pas dépendre de l’état local du thread appelant. Une entrée native autonome conserve sa finalisation sur son appelant. `ExecutionOwnerKeepsAdmissionAndTransfersOnOneThread` et `OwnedLoopDeadlineAcknowledgesAnActualNonExitingVCPU` vérifient la propriété et l’annulation réelle ; ce changement ne certifie pas un pilote récupéré.

Le workflow Windows des patches source exécute aussi `scripts/check_source_patch_pe_runtime.py` : trois originaux et 27 remplacements pour x86/x64/ARM64, puis 30 observations de processus par architecture. x86/x64 utilisent Windows x64 et ARM64 utilise `windows-11-arm`. Commit, architecture PE, empreintes et inventaire doivent correspondre. Ce profil C ne valide pas les exceptions C++ ARM64. `NEVERD_TEST_MATRIX_NEVERC=/path/to/neverc` sélectionne le mode ordinaire de NeverC. Les 66 vérifications de 3389.1.5 couvrent x64/ARM64 avec ELF, PE et Mach-O ; x86/ARM32 sont indisponibles et aucun autre compilateur n’est choisi automatiquement. L’adaptateur PE utilise `-fno-autolink` ; les objets externes `.drectve` restent refusés.

La matrice compare aussi les reçus `target` des objets natifs compilés et fournis à un inventaire ABI indépendant. Après les entrées malformées, les tests doivent installer et exécuter l’objet non modifié comme témoin valide.

La matrice facultative `NeverCProfiles/*` vérifie 30 cas sur six profils x64/ARM64 : IR C, objets C, DynCode hosted C, auxiliaires non intégrés, récursion et refus du C++. `SourcePatch.NeverCRejectsCppBeforeStartingTheCompiler` démontre ce refus même sans NeverC installé. `SourcePatchException.NeverC*` exécute les résultats C et une exception traversant deux cadres hosted C ; les exceptions C++ Clang sont vérifiées séparément. Les conversions scalaires Swift en registre et mémoire vérifient les bits et MXCSR aux deux niveaux d’optimisation. Le parseur mobile accepte seulement le préfixe pragma exact du backend C et refuse toujours les déclarations conditionnelles ou directives modifiées.

```sh
NEVERD_TEST_MATRIX_NEVERC=/path/to/neverc build-source-full/bin/NeverDSourcePatchMatrixTests --gtest_filter="NeverCProfiles/*"
```

La qualification native fixe NeverC à `182fd2c5dc`, avec des originaux indépendants et l’installateur NeverD actuel. `check_source_patch_hosted_pe_runtime.py` exige 36 observations par architecture Windows pour les résultats IR/objet/hosted C et deux cadres C traversés par une exception. `check_source_patch_elf_runtime.py` exige 120 observations par architecture Linux pour C, la propagation hosted et neuf scénarios d’exceptions C++ Clang. Reçus, empreintes et architecture réelle doivent correspondre ; cela ne signifie pas que NeverC lui-même tourne sur l’hôte CI. Sous Linux x64 et ARM64, les neuf scénarios sont exécutés pour chacune des voies IR Clang, objets natifs Clang et objets natifs GCC. NeverC reste limité au C.

Les 204 observations de l’ancien profil de traduction sont historiques et ne prouvent pas le contrat actuel limité au C. Les trois voies NeverC actuelles utilisent C ; Clang C++ FH3 est qualifié séparément. macOS x64 utilise Rosetta 2. Unicorn/QEMU ne remplacent pas la validation native du système et du dérouleur.

`InterpreterSpecialization.HighAddress*` et `BinaryLowIRRefinement.HighAddress*` couvrent les adresses hautes, les plages qui se chevauchent, les octets de retour de CALL, la restauration de pile, les données égales aux étiquettes, le code invalide ou absent et les budgets exacts ou insuffisants. Un exécuteur d’octets indépendant et un retour modifié comme contre-exemple distinguent valeurs et étiquettes.


`NeverDRawEnvironmentRequirementTests` vérifie les copies LowIR, les formes valides et mal formées, l’émulation stricte et non stricte, step/run symboliques, Low-to-Med, la génération C/LLVM directe, les enveloppes d’état machine et la nouvelle spécialisation. Des témoins ordinaires positifs et des marqueurs inaccessibles couvrent l’indépendance statique, les deux côtés du raffinement et le raffinement du binaire original vers le candidat ; aucun certificat n’est publié après un refus.

`PEFixedImageTest.RawCode*` couvre les deux moitiés d’adresses, retours physiques, registres et mémoire complets, données modifiables inconnues, lectures intégrales des imports, code absent, exclusion de l’image, déclarations invalides ou inutilisées, raffinement, contrats d’alias explicites et reçus modifiés. Les limites exactes ou réduites d’une unité incluent plusieurs mappings, liaisons et sorties terminales. `PipelineRefusesUnusedRawEnvironmentDomains` vérifie le refus du code source avant récupération.

`RawCodeNativeReturn*` vérifie deux retours physiques, un intervalle pouvant être aliasé, une cellule non prouvée abandonnée, les adresses étroites, tous les effets et les limites exactes de preuve. `SymStorePreservation.Additional*` et `SymStorePreservation.AbsentAdditional*` vérifient les unions dans les deux ordres d’octets, les époques après écriture, les octets absents, les plages invalides et l’absence de mutation quand le budget manque.

`FrameOffsets.*Normalization*` couvre identités exactes, entrées supplémentaires, identité de racine, prédicats infaisables sans témoin mis en cache, comportement par défaut, coûts de structure et de mesure et refus après dépassement des nœuds. `FrameNormalizationPreservesStoresAndNativeReturns` et `RawCodeFrameNormalization*` vérifient les effets mémoire originaux et retours physiques avec des oracles d’octets indépendants, les deux ordres d’octets applicables, budgets exacts ou insuffisants et reçus modifiés. `FrameNormalizationStrategyBindsIndependentProof` vérifie les deux identités de preuve binaire.

`NormalizationRetryReusesOriginalTranslatedQuery` · `IncompleteNormalizationRetryNeverSuppliesCachedEvidence` · `NormalizationTheoremsNeverPopulateFiniteDomains`.

`NormalizationFeasibilityCachesExactTranslatedTheorems` · `NormalizationFeasibilityRejectsIncompleteAndUnrelatedProofs` · `NormalizationFeasibilityRetainsStorageAndWorkLimits`.

`MachineExitRetReadsAliasedBytesBeforePhysicalPop` · `MachineExitCallCapturesTargetBeforeAliasingPush` · `MachineExitJumpRetainsDynamicAndOriginalDirectTargets` · `MachineExitKeepsInternalCallsAndReturnProofs` · `MachineExitRequiresExactDomainBytesAndTransferKind` · `MachineExitIntegrityBudgetsAndOrdinaryConsumers` · `MachineExitProvesLiveInternalReturnCells`.

`ConstantAddressesReuseOnlyCompletedPredicateProof` · `ConstantPredicateReuseStillRequiresEachReadCertificate` · `ConstantPredicateReusePreservesInfeasibleControlEdges`.

`NormalizationChargesOnlyTheUncachedReadabilityPrefix` / `ReadabilityPrefixInspectionPreservesLazyAndCopiedCaches` vérifie que l’historique en cache n’est pas facturé à nouveau, que les constantes larges ajoutées restent facturées, que les budgets insuffisants de travail et de nœuds refusent et que les copies du cache de lisibilité restent indépendantes.

## Qualification native de Lift

Le workflow `Lift native qualification` couvre les 108 cas auparavant non validés (62 échecs et 46 tests ignorés). Il installe Clang 23 ou ultérieur, GNU GCC et les bibliothèques de développement i386 sur un exécuteur Linux x86-64 natif, puis initialise le corpus binaire épinglé. `unittests/Inputs/lift-qualification.json` conserve chaque identité de test originale. `scripts/run_lift_qualification.py` rejette les cas absents, dupliqués, désactivés, ignorés ou en échec, ainsi que toute sortie de processus non nulle. `qualification.json` enregistre chaque réussite, les révisions du code et du corpus, les versions des compilateurs et les empreintes des binaires.

Ce profil exécute les contrôles natifs i386/x86-64, la précision étendue x87 et les contrôles Swift SSE générés des résultats, de l’état et des exceptions non masquées aux deux niveaux d’optimisation. La parité AArch64 décode le véritable `.text` d’un runtime Rust épinglé. Le décodage pour une autre cible ne prouve pas son exécution native ; utilisez les tâches distinctes de processus natifs pour les correctifs source Windows/Linux x64/ARM64 et les contrôles locaux macOS.

```bash
python3 scripts/run_lift_qualification.py \
  --binary build-release/bin/NeverDLiftTests \
  --neverd build-release/bin/neverd \
  --output build-release/lift-qualification
```

Le profil natif exige aussi les contrôles des constantes et écritures d’entiers larges LLVM-C, ainsi que l’exécution native des tables synthétisées i386. Les observateurs de signaux Swift utilisent un stockage brut indépendant, avec des contrôles positifs et des contrôles négatifs séparés pour les écritures prématurées de l’état et du résultat aux deux niveaux d’optimisation. Lire une variable Swift `inout` active depuis le gestionnaire provoquerait une violation d’exclusivité et invaliderait l’observation de l’exception.

`NeverDFPParameterMaskTests` exécute l’ABI partagée et `FPParameterMask.*`, conserve les octets utiles, écritures antérieures, définitions ambiguës et retours non masqués, et exclut seulement les octets entièrement effacés ou remplacés. Il couvre le transfert D0, les temporaires D16-D31 et les deux branches d’un retour FP. `NeverDARM32ObjectImmediateTests` exécute séparément cinq différentiels C ARM32 ; Windows EH CI utilise Clang 18, avec des formes NEON zip/mask différentes de Clang 23. Les CALL directs/indirects sans opérandes ABI récupérés conservent les registres FP explicitement préparés.

Le job Linux x64 natif exige aussi trois vérifications de remplacement C++ avec exceptions : IR Clang, objets natifs Clang et objets natifs GCC. XML et code de sortie sont audités séparément ; tout échec ou saut invalide la qualification. NeverC ne traite pas ces entrées C++.

Le travail de qualification natif compile depuis les sources la révision épinglée du fork LLVM, avec la correction de portée des spécificateurs x64 PLT/AArch64. Le paquet précompilé r4 seul ne qualifie pas le chemin des exceptions Clang IR.

## Décalages des imports dylib Darwin

`StartupDylibAddendsPreserveDataAndTLSAliasing` vérifie +8/-4, la modification du pointeur TLS et un nouvel état par processus. C, CLI et Python réel couvrent les profils. L’inventaire obligatoire contient 101 méthodes par profil et 303 cas ARM64 correspondants ; le catalogue natif commun reste 82. Le matériel indisponible ne vaut pas exécution native.

[Darwin](../darwin-emulation.md#explicit-startup-dylibs-and-main-thread-tls)

## Couverture des verrous de fichier entier Darwin ordinaires

`DarwinAdvisoryLockOptions` et `DarwinAdvisoryLockTest` couvrent les verrous de fichier entier : objets et budgets initiaux, les deux tailles de page, priorité des actions, promotion/rétrogradation, ordre FD/genre, durée de vie dup/fcntl/dup2, liens physiques, renommage, unlink d’un objet ouvert sans nom et refus de création. Les charges strictes C/CLI/Python et sans SDK s’exécutent sur cinq profils logiciels et trois profils HVF correspondants, et les 237 cas natifs ARM64 correspondants doivent tous réussir. Intel natif, iOS physique, pairs externes et cycle de vie d’attente restent non vérifiés.


## Couverture de la synchronisation des fichiers Darwin ordinaires

`DarwinSynchronizationOptions` et `DarwinSynchronizationTest` couvrent les droits initiaux, les budgets partagés, les deux tailles de page, les modes d’accès des descripteurs, les fournisseurs absents ou vides, l’ordre FD/genre, dup/fcntl/dup2/réutilisation, liens, renommage, unlink d’un objet ouvert sans nom et refus d’objets recréés. La charge sans SDK et C/CLI/Python s’exécutent sur cinq profils logiciels et trois profils ARM64 HVF, et les 249 cas ARM64 correspondants doivent tous réussir. Intel, iOS physique, durabilité, annulation complète et attentes asynchrones restent non vérifiés.


## Couverture de la synchronisation des données Darwin ordinaires

`DarwinDataSynchronizationOptions` et `DarwinDataSynchronizationTest` couvrent l’admission initiale, les deux tailles de page, l’ordre FD/genre/fournisseur, les environnements absents ou vides, dup/fcntl/dup2/réutilisation, la recréation et les enregistrements d’écriture/troncature validés ; `DarwinSynchronizationTest.DataGrantCannotSupplyFileCompletionProvider` et `FileGrantCannotSupplyDataCompletionProvider` montrent qu’aucune finalité ne fournit le droit de l’autre. Les 249 cas ARM64 correspondants doivent tous réussir. Intel, iOS physique, durabilité, annulation et attentes asynchrones restent non vérifiés.


## Couverture de l’achèvement des fichiers Darwin ordinaires créés

`DarwinCreatedSynchronizationOptions` et `DarwinCreatedSynchronizationTest` couvrent les prérequis de politique, les finalités et valeurs par défaut indépendantes, la séparation initial/création, liens, renommage, suppression d’un objet ouvert, recréation, réutilisation et admission échouée. `CreatedRegularSynchronizationKeepsIndependentProvidersAndState` est obligatoire sur chaque transport ARM64 correspondant disponible, les cas de rapport de processus s’exécutent dans `NeverDLinuxProcessTests`, et les attentes conservent tout l’état `F_GETFL` après écriture (65538, issu du propriétaire existant `FileWasWritten` (`0x10000`)). Intel, iOS physique, durabilité et cycle de vie fournisseur/attente restent non vérifiés.


## Couverture des verrous consultatifs des fichiers Darwin ordinaires créés

`DarwinCreatedAdvisoryLockOptions` et `DarwinCreatedAdvisoryLockTest` couvrent les prérequis de politique, les valeurs par défaut indépendantes, `O_CREAT` existant, l’état persistant des descriptions initiales et créées, l’aller-retour de l’historique `F_SETFL` et la libération de la dernière description. `CreatedRegularAdvisoryLocksKeepProviderAndDescriptionStatus` est obligatoire sur les transports ARM64 correspondants disponibles, les tests stricts de processus s’exécutent dans `NeverDLinuxProcessTests`, et `SymbolicDescriptorTruncateAndControlShareOnlyDescriptions` fixe `ENOTTY` (25) pour l’historique reconnu et zéro pour les flux opaques. Intel, iOS physique, pairs externes et cycle de vie attente/fournisseur restent non vérifiés.


## Couverture des attributs des fichiers Darwin ordinaires créés

Les nouveaux fichiers ordinaires reçoivent séparément les droits de modification du mode et du propriétaire par une déclaration explicite. Les deux indicateurs valent false par défaut ; true exige une politique de création complète. Réutiliser un nom ne transfère pas les droits existants. Une modification réussie utilise mutation_time comme ctime virtuelle. Une demande sans changement du propriétaire ni du groupe nécessite le fournisseur et conserve chaque octet. Les métadonnées ou groupes inconnus restent non pris en charge.

`DarwinCreatedAttributeOptions` et `DarwinCreatedAttributeTest` enregistrent 3 cas d’admission et 13 cas sur chacune des pages de 4096/16384 octets : indicateurs indépendants et dates initiales, `O_CREAT` existant, remplacements, chaque route mode/owner, ID inactifs et actifs égaux, sécurité ou groupes inconnus, unlink d’un objet ouvert, admission échouée et métadonnées invalidées. `CreatedRegularAttributesKeepIndependentProvidersAndObjectState` est obligatoire sur les transports ARM64 correspondants disponibles, le JSON strict s’exécute dans `NeverDLinuxProcessTests`, les 252 cas ARM64 correspondants doivent tous réussir, et les dates natives ne sont pas des valeurs littérales de ctime virtuel. Intel, iOS physique, frameworks complets, privilège root et DAC général restent non vérifiés.


## Couverture de l’achèvement complet et de barrière Darwin ordinaire

Les fournisseurs explicites de synchronisation complète et de barrière terminent indépendamment les opérations sur les fichiers ordinaires. Les droits initiaux et les droits à la création sont distincts ; les indicateurs valent false par défaut et true exige une politique de création complète. La terminaison préserve toutes les observations du modèle et ignore le paramètre inutilisé. La barrière est prise en charge directement, sans promotion de montage ni repli. Ces déclarations ne vident pas le stockage hôte et ne prouvent pas la durabilité physique.

`DarwinFullSynchronizationOptions` et `DarwinFullSynchronizationTest` enregistrent 3 cas d’admission et 12 cas paramétrés sur les pages de 4096/16384 octets et les commandes 51/85 : valeurs par défaut, prérequis de politique, modes d’accès, porteurs, FD invalides ou fermés, droits absents/vides/d’une autre finalité, dup/fcntl/dup2/réutilisation, liens, renommage, suppression d’un objet ouvert, recréation et admission échouée. `FullAndBarrierSynchronizationKeepIndependentObjectState` est obligatoire sur chaque transport ARM64 correspondant disponible, et les 255 cas ARM64 correspondants doivent tous réussir. Les témoins natifs ne montrent que des achèvements observés, ni le support de barrier ni la durabilité ; l’épuisement de l’admission d’inode virtuel est non pris en charge plutôt qu’un `ENOSPC` (28) supposé.


## Modifications explicites des dates des fichiers ordinaires

Les fournisseurs explicites de modification des dates autorisent indépendamment les fichiers ordinaires. Les droits initiaux et ceux des nouveaux fichiers créés avec succès sont distincts. Le drapeau de création vaut false par défaut ; true exige une politique complète. Les requêtes NULL utilisent uniquement un échantillon de date courante déclaré séparément. Le stockage des dates demandées et le ctime virtuel fixe sont des observations distinctes. Aucune horloge ni aucun système de fichiers hôte n’est consulté ; l’environnement complet des frameworks macOS/iOS reste incomplet.

`DarwinTimestampMutationOptions` et `DarwinTimestampMutationTest` couvrent les droits initiaux/créés, les limites de catalogue partagées, les requêtes explicites et `NULL`, la saturation, les bornes de date de naissance, l’ordre des erreurs, la propriété effective et les permissions de groupe, les enregistrements stat entiers avec gardes, les liens physiques, le renommage et l’unlink d’un objet ouvert. Un processus C++, le JSON strict, C/CLI et une méthode Python couvrent cinq profils logiciels et trois profils ARM64 HVF obligatoires, et chaque cas ARM64 correspondant doit réussir ; les captures natives sont des preuves sur leur système de fichiers, non une règle de stockage universelle. Intel, iOS physique et le cycle de vie général de `setattr` restent non vérifiés.

## Observations explicites du système de fichiers

Les instantanés explicites de système de fichiers fournissent indépendamment la capacité, le type et les noms de montage des fichiers ordinaires et des répertoires. Les valeurs nulles et les noms vides sont valides, sans consulter le système hôte. Les liaisons suivent les objets réels après duplication, déplacement ou suppression avec descripteur ouvert ; les noms de remplacement ne les héritent pas. Un nouveau fichier ordinaire reçoit l’instantané du parent réel uniquement avec le drapeau explicite et une politique de création complète. Les requêtes de l’environnement de fichiers sont utilisables ; l’ensemble des frameworks macOS/iOS reste incomplet.

`DarwinFileSystemOptions` et `DarwinFileSystemTest` couvrent les champs larges/signés exacts, les noms UTF-8/vides/de longueur maximale, les enregistrements complets avec gardes, l’ordre chemin/FD/sortie, la sortie partielle sans effet, la recherche de groupe, les ancêtres root/spéciaux/inconnus, les répertoires implicites, les liens suivis, dup/fcntl, la non-héritabilité d’un même ID, le renommage, l’unlink d’un objet ouvert, la réutilisation et la création explicite/par défaut/non liée. Un processus C++, le JSON strict, C/CLI et une méthode Python exécutent les modes virtuels commun et indépendant sur cinq profils légers, et les trois cas ARM64 HVF correspondants sont obligatoires. Intel, iOS physique, le nettoyage fatal par défaut des processus enfants et les frameworks Apple complets restent non vérifiés.

`DarwinCreatedAttributesPublic.PreserveProvidersAcrossCAndCLI` inscrit séparément cinq plateformes et conserve les 180 exécutions C API/CLI dans la limite initiale de 30 secondes par cas. `DarwinCreatedRegularAttributesRejectMalformedProvidersBeforeLoading` conserve les dix entrées invalides. Les régressions mobiles vérifient le texte inchangé et refusent les directives modifiées. Les douze variantes scalaires, appels/Blocks et Swift doivent être recompilées et exécutées, puis vérifiées par `test_mobile_ios_single_session.py`.

## Énumération déclarée des montages

La liste déclarée des montages fournit des observations ordonnées et des actualisations explicites. Chaque processus possède son cache ; les doublons sont conservés et une liste vide diffère d’une liste inconnue. Cette requête de système de fichiers devient utilisable, mais dyld, Mach IPC et les environnements complets Objective-C/Swift et Foundation/UIKit restent incomplets.

`DarwinMountEnumerationOptions` et `DarwinMountEnumerationTest` exercent les deux tailles de page, les budgets partagés d’entrées/octets, l’ordre des doublons, les porteurs de taille signés et hauts, les tables inconnues ou vides, les sorties `NULL` et trop courtes, la priorité des indicateurs, les enregistrements partiels, l’actualisation manquante et les fautes tardives, la réinitialisation du cache et les observations indépendantes `statfs`/`fstatfs`. Les tests JSON stricts atteignent les deux analyseurs d’instantanés imbriqués et gardent l’enveloppe distincte de 64 KiB ; les trois cas ARM64 HVF correspondants sont obligatoires. Matériel Intel, iOS physique, nettoyage fatal par défaut des processus enfants et frameworks Apple complets restent non vérifiés.

## Complétion des instructions scalaires Swift

Le Swift x86_64 récupéré prend en charge ADD/SUB/MUL/DIV scalaires en registre et mémoire, les conversions des entiers signés 32/64 bits vers Float32/Float64 et les conversions Float32/Float64 dans les deux sens, y compris VEX. Les bits numériques restent associés au MXCSR complet en entrée/sortie. Les opérations empaquetées, SQRT/MIN/MAX, FMA, arrondis dédiés et approximations restent refusés ; l’environnement complet des frameworks macOS/iOS reste incomplet.

Les formes mixtes historiques/génériques et historiques/VEX vérifient un auxiliaire par contrat numérique/état. Des observateurs SSE originaux indépendants et des valeurs littérales comparent Onone/O pour arrondis, indicateurs persistants, DAZ/FTZ, sous-normaux, zéros signés, NaN et toutes les conversions scalaires. Les pièges arithmétiques et de conversion non masqués exigent Linux x64 natif ou macOS Intel et des sentinelles résultat/état inchangées. Ils sont explicitement ignorés sur ARM64 car Rosetta masque les exceptions.

## Modes explicites des répertoires ordinaires

Les fournisseurs explicites de mode prennent en charge les répertoires ordinaires et les fichiers. Les autorisations initiales et celles des nouveaux répertoires sont indépendantes des mutations de noms et des objets enfants. Les environnements complets dyld, Mach IPC, Objective-C/Swift et Foundation/UIKit, ainsi que la validation sur iOS physique, restent incomplets.

`DarwinModeTest` couvre les deux tailles de page avec des enregistrements stat complets et indépendants, des permissions modifiées et égales, l’autorité stricte, l’admission d’alias, des droits initiaux/créés indépendants, les porteurs, les erreurs, les curseurs, les déplacements/échanges et les deux ordres espace de noms/mode. `DirectoryModesPreserveIndependentObjectAndNamespaceState` est obligatoire sur les trois profils ARM64 HVF correspondants disponibles, et cinq profils logiciels légers réussissent processus, C/CLI et Python. Le propriétaire Darwin complet est qualifié comme composition de fragments séquentiels disjoints, et non comme une affirmation unique de stabilité temporelle sans fragmentation. Matériel Intel, iOS physique et environnement de frameworks Apple complet restent non vérifiés.

## Dates explicites des répertoires ordinaires

Les fournisseurs explicites de dates prennent en charge utimes/futimes pour les répertoires initiaux et nouveaux autorisés séparément. Les droits sur les noms, les modes et la propriété restent indépendants. Les environnements Apple complets et la vérification sur iOS physique restent incomplets.

Les cas de dates de répertoire couvrent les deux tailles de page, les enregistrements `stat` littéraux complets avec gardes, les droits initiaux/créés, tous les ordres date/espace de noms, les alias, les décisions propriétaire/non-propriétaire, déplacements/échanges, suppression/réutilisation d’un objet ouvert et invalidation permanente. Cinq profils logiciels légers et les trois profils ARM64 HVF correspondants réussissent, et le propriétaire Darwin complet est réconcilié sur quatre fragments séquentiels disjoints (pas une affirmation de stabilité temporelle sans fragmentation). Intel/iOS physiques, sécurité native non-propriétaire/spéciale et environnements d’exécution Apple complets restent non vérifiés.

## Propriété explicite des répertoires ordinaires

Les fournisseurs explicites de propriété prennent en charge chown/fchown/fchownat pour les répertoires ordinaires initiaux et nouveaux autorisés séparément. Un changement de groupe met aussi à jour le parent réel utilisé pour créer les enfants. Les droits sur les noms, les modes et les dates restent indépendants. Les environnements Apple complets et la vérification sur iOS physique restent incomplets.

Les cas de propriété de répertoire couvrent les deux tailles de page, les enregistrements `stat` littéraux complets avec gardes, des droits initiaux/créés indépendants, l’héritage du groupe du parent pour les 3 routes et les 3 genres d’enfant, les alias, les ID actifs/inactifs, la connaissance des groupes, déplacements/échanges, suppression/réutilisation d’un objet ouvert et invalidation permanente. Cinq profils logiciels et trois profils ARM64 HVF correspondants réussissent ; le propriétaire Darwin complet est réconcilié sur quatre fragments séquentiels disjoints, plus des rejeux isolés des échecs initiaux de limite de temps de l’invité, ce qui n’est pas une affirmation de stabilité temporelle sans fragmentation. Intel/iOS physiques, sécurité native non-propriétaire/spéciale et environnements d’exécution Apple complets restent non vérifiés.

## Régression de la propriété symbolique

`DarwinSymbolicOwnershipTestData.h` fournit des enregistrements `stat` complets de 144 octets rédigés indépendamment, avec deux gardes de 8 octets, et `DarwinOwnershipTests.cpp` couvre l’autorité initiale/créée exacte, les identifiants et groupes, l’ordre d’erreur descripteur contre SEARCH, les cibles pendantes/cycliques, alias/dup/déplacement/échange/unlink d’un objet ouvert/réutilisation et l’invalidation permanente ; les contrôles JSON stricts conservent les booléens, les valeurs par défaut et les prérequis de création. `SymbolicOwnershipKeepsVnodeAndTargetGrantsSeparate` est requis sur chaque plateforme native correspondante via `scripts/NativeDarwinTests.def` ; exécuter les cinq profils logiciels, les trois cas ARM64 HVF correspondants et les routes C/CLI/Python (les sauts ne comptent pas comme acceptation native). Matériel Intel, iOS physique et environnements d’exécution Apple complets restent non vérifiés.

## Instantanés du système de fichiers pour les répertoires créés

Un indicateur de création indépendant lie un nouveau répertoire à l’instantané déclaré de son parent réel, s’il existe. Les descripteurs ouverts conservent ce lien après déplacement et suppression. Les environnements Apple complets et la vérification sur iOS physique restent incomplets.

Les cas d’instantanés de répertoires créés couvrent les deux tailles de page et routes, des enregistrements littéraux de 2200 octets avec gardes, des indicateurs indépendants, parent à instantané nul contre parent non lié, exclusion initial/symbolique, liaison du parent après déplacements/échanges, `rmdir` d’un objet ouvert/réutilisation de nom, création échouée ou à inodes épuisés et invalidation permanente, sur cinq profils logiciels et trois profils ARM64 HVF correspondants. Les comparaisons natives n’excluent que les cinq compteurs uint64 dynamiques. Le propriétaire Darwin complet est réconcilié sur quatre fragments séquentiels disjoints (pas une affirmation de stabilité temporelle sans fragmentation). Environnements/frameworks Apple, Intel natif et iOS physique restent inachevés.

## Instantanés du système de fichiers pour les vnodes symboliques

Les instantanés explicites prennent en charge les descripteurs de liens symboliques, même avec des cibles absentes ou cycliques. Les chemins suivent toujours la cible. Les nouveaux liens utilisent un indicateur indépendant pour le parent réel. Les environnements Apple complets et iOS physique restent non vérifiés.

La couverture des instantanés de vnodes symboliques utilise les deux tailles de page et les routes chemin et FD : instantanés littéraux complets de 2200 octets avec gardes, déclarations lien/cible à ID identiques, instantanés inconnus/vides/nuls, cibles pendantes/cycliques/non UTF-8, les 8 combinaisons d’indicateurs de création, déplacements, parents échangés, unlink d’un objet ouvert, remplacement et budgets exacts. Les comparaisons natives ne masquent que les cinq compteurs uint64 dynamiques ; cinq profils logiciels et trois profils ARM64 HVF correspondants réussissent, et le composite Darwin complet ne se qualifie que lui-même, pas comme affirmation de stabilité temporelle sans fragmentation. Intel natif, iOS physique et environnements d’exécution Apple complets restent non vérifiés.

`LLVMCValues.NativeBlockAddressesCannotBecomeZeroConstants` refuse les adresses de blocs dans les retours, conversions entières, calculs d’adresses et tables imbriquées, pour le module entier et une fonction sélectionnée. La matrice couvre 32/64 bits, les deux ordres d’octets et ELF/COFF/Mach-O. Les constantes de symboles non prises en charge sont aussi refusées, sans devenir nulles. Ce contrat de refus n’implémente pas une reprise native portable.

`X86_64_PipelineE2E.DecompileC_InteriorCodeAddressRefusesWithoutReplacingOutput` Le CLI vérifie refus du module et de la fonction aux deux optimisations, sans écraser une sortie existante. Les autres fonctions atomiques doivent émettre C. L’observation des bits bas reste non prise en charge ; vérifier LLVM ne prouve pas sa sémantique.


### Inventaire explicite de mémoire physique

`KernelPhysicalInventoryTests` vérifie unités, terminaison, allocations indépendantes, refus sans effets, copie de déclaration, dépendances capturées, épinglage, identité physique et pénurie. `DriverPhysicalInventoryTests` couvre le transport strict et le cycle complet normal/relocalisé, la recherche dynamique et la lecture après libération sur Unicorn/KVM/WHP. Le contrôle UNPACK inutilisé maintient le refus. Les 13 cas par backend natif sont obligatoires ; une exécution indisponible localement reste ignorée.

### Requête explicite de protection des adresses du noyau

`KernelVaShadowQueryTests` couvre valeurs indépendantes, tailles, pages, troncature ULONG, deux sorties, chevauchement, droits, alias, objets, contexte, IRQL et dépendances. `DriverVaShadowQueryTests` couvre transport strict et cycles relocalisés Unicorn/KVM/WHP avec imports et appels dynamiques. Une déclaration inutilisée refuse toujours la restauration UNPACK. Les 19 identités par backend natif sont obligatoires ; une exécution indisponible est explicitement ignorée. Les tests de version couvrent aussi le validateur partagé.

## Qualification des correctifs source après intégration

La qualification native Linux exécute aussi toute la suite `HighSwiftEmitter` : conversions de registres et de mémoire, partage des auxiliaires legacy/VEX, comparaisons avec le SSE original et exceptions non masquées. Utilisez LLVM compilé depuis les sources corrigées : r4 peut mal encoder les ancrages GOT i386 PIC ; une distance incorrecte bloque désormais la publication. Dix cas `SessionCAPITest` propres à Linux/ELF restent explicitement ignorés sur macOS et Windows. L’audit vérifie exactement leurs noms, leurs étiquettes de propriétaire et leurs raisons initiales, exige toujours leur exécution native Linux et ne les compte jamais comme réussis. Le test natif sans retour tient compte des symboles Mach-O et de la largeur reconstruite de l’argument.

### Capture bornée du contexte appelant noyau

`KernelContextCaptureTests` couvre tous les octets, gardes, pile, flags, alias, chevauchements, objets, permissions, IRQL et échecs injectés. `DriverContextCaptureTests` vérifie GPR/FPCW/MXCSR/XMM vivants, cycles relocalisés entrée/requête/unload, imports/appels dynamiques et dépendances. Les douze comparaisons complètes ont un budget de test explicite de 400000 instructions ; le collector varie FPCW séparément du contrôle initial. Les 17 identités par backend natif sont obligatoires ; WHP indisponible sous Linux reste explicitement ignoré. Les tests utilisateur x64/ARM64 préservent le comportement antérieur.

### Coordonnées de région symbolique traversant zéro

`SymRegionWrap.*` vérifie les deux ordres d’octets, les accès complets et partiels traversant le zéro relatif, les origines d’entrée sans rebouclage, les époques inconnues copiées, les budgets de préservation exacts et insuffisants, ainsi que le refus des dépassements absolus/scalaires. `InterpreterSpecialization.NativeReturnCellProofKeepsStoreAcrossRelativeZero` affirme la forme d’adresse symbolique `base - 1` et vérifie les effets complets du STORE, les mots d’adresse de retour natifs et l’état restauré de la pile avec un oracle d’octets indépendant. L’absence de preuve de séparation ou d’alignement d’entrée doit toujours entraîner un refus.

### Comparaison et échange dans le modèle raw séquentiel

`SymAtomicCmpxchg.*` et `InterpreterSpecialization.AtomicCmpxchg*` couvrent tous les effets par octet, les deux ordres d’octets, la provenance de l’ancienne valeur, les alias entrée/sortie, les cellules de retour natives, l’invalidation des spills affines aux jonctions, la conservation des occurrences ordonnées, l’admission stricte et les budgets exacts/insuffisants. L’oracle indépendant par octet ne modélise que les valeurs séquentielles. Les contrôles d’enveloppe source exigent un refus de mémoire ordonnée pour des graphes initialisés et structurellement valides. Les contrôles LowIR indépendants lient aussi des sidecars complets et exigent l’absence de certificat. Les preuves binaires natives peuvent refuser plus tôt, faute d’un audit complet des sorties architecturalement indéfinies de LOCK CMPXCHG. Les reçus raw lient ordre, espace d’adressage et opérandes souhaités. Exécutez les suites responsables avant d’annoncer le support ; les définitions seules ne prouvent aucune exécution.

`InterpreterSpecialization.AtomicUpdates*` couvre ADD/XCHG pour toutes les largeurs scalaires et les deux ordres d’octets, les sorties anciennes chevauchantes, les retours natifs, les opérations sans changement, les provenances entre nœuds, le refus hors domaine explicite et les budgets exacts ou insuffisants de préservation. Exécuter avec les suites complètes de spécialisation, de stockage conditionnel et d’atomiques symboliques. L’oracle ne modélise que les valeurs séquentielles.

`InterpreterSpecialization.WideIntegerConcat*` vérifie les deux ordres d’octets, les mots hauts/bas, les constantes, les sorties chevauchantes, le contrôle par le mot haut, les formes invalides, les budgets exacts/insuffisants et la provenance mémoire inconnue. `PSHUFD`, décodé strictement, couvre les 256 sélecteurs et les destinations identiques/distinctes avec un oracle indépendant par indices de mots 32 bits. `BinaryLowIRRefinement.WideIntegerConcatCompletesOnlyRawRecovery` conserve les refus de preuve native et des deux dispositions source.

`InterpreterSpecialization.Timestamp*` vérifie les échantillons complets, les moitiés hautes nulles, les lectures indépendantes/répétées, la préservation des registres/drapeaux/mémoire/bases de segments, les budgets exacts/insuffisants, les groupes malformés et les origines inconnues avec des oracles indépendants de valeur et d’état. `BinaryLowIRRefinement.TimestampCompletesOnlyRawRecovery` vérifie la récupération brute et le maintien des refus natifs/source. Les cas existants `X86_64_Intrinsics` vérifient l’émission source et tous les bits en une seule lecture ; `DriverTimestamp` vérifie séparément l’horloge commune Unicorn/KVM/WHP, l’état, les budgets et le débordement. Une exclusion de plateforme ne prouve pas l’exécution du backend.

`KernelObjectTests.cpp` vérifie ID connus, erreurs de type/droits/mode, informations de handle, sorties invalides sans fuite, déchargement et réutilisation des piles. `DriverObjectTests.cpp` exécute le fixture original `driver_objects.c` sur Unicorn/KVM/WHP/HVF disponibles, Legacy/CheckedX64, adresses préférées/rebasées et ordonnancement coopératif/par 17 instructions. `NativeDriverTests.def` impose les résultats KVM/WHP ; absence et saut restent des lacunes. Ces fixtures ne certifient ni ACL, ni sortie générale de processus, ni classes non implémentées.

`KernelDataExportTests.cpp` vérifie identité, disponibilité, capacité des thunks, lecture seule/NX, débogueur non déclaré et reconstruction. `DriverDataExportTests.cpp` exécute le pilote original `driver_data.c` avec de vrais imports DATA sur les backends disponibles, deux contrats et deux bases, avec déchargement et refus d’écriture/exécution. Scénario, ABI C, CLI et Python testent les booléens et les rapports. `NativeDriverTests.def` exige des résultats natifs ; les backends indisponibles restent des lacunes.

`KernelNamespaceTests.cpp` vérifie types, noms relatifs/casse, tailles/ordre de copie, octets de fin, droits, portée processus, IRQL, sorties invalides et suppression retenue. `DriverNamespaceTests.cpp` exécute le pilote original `driver_namespace.c` sur les Unicorn/KVM/WHP/HVF disponibles, deux contrats, deux adresses et ordonnanceurs coopératif/17 instructions. `NativeDriverTests.def` exige les résultats natifs ; backends indisponibles et classes information/sécurité non prises en charge restent des lacunes.

`KernelRegistryTests.cpp` couvre ouvertures distinctes, références typées, handles copiés, portée processus, droits génériques, identités supprimées, tampons courts/impairs, sorties aliasées et limites d’échec/capacité. `DriverRegistryObjectTests.cpp` exécute l’original `fixtures/driver_registry_objects.c` sur les moteurs disponibles, deux contrats et deux bases, avec ordonnanceur coopératif ou quantum de 17 instructions. Une fuite volontaire vérifie le refus de déchargement ; les quatre combinaisons sont obligatoires pour l’acceptation native.

`KernelDeviceStackTests.cpp` vérifie les voisins actuels, les résultats empruntés ou retenus, la suppression de la cible ou du voisin, la dernière référence, les entrées invalides ou corrompues et le rejet IRQL avant acquisition. Le pilote original `fixtures/driver_device_queries.c` est exécuté par `DriverDeviceQueryTests.cpp` sur les backends disponibles, avec les deux contrats et adresses de chargement, en ordonnancement coopératif et préemptif de 17 instructions. Il vérifie le stockage conservé après detach/delete et le refus de déchargement en cas de fuite volontaire ; les quatre combinaisons natives contrat/adresse sont requises.

KernelFileObjectTests et KernelObjectTests couvrent types, sortie remise à zéro, droits génériques, compteurs par processus et globaux, refus de réouverture en callback, reprise après route invalide, sortie du demandeur, nettoyages répétés et CLOSE en attente. KernelPnpRequestTests conserve la réponse différée ; KernelFrameworkFileTests vérifie processus et LOCK_CONTROL. driver_file_objects.c conserve ses tests de pointeurs. Le code original driver_file_handles.c couvre CLEANUP/CLOSE synchrones et différés, libération par worker système, numéros réutilisés et fuites, en coopération et par tranches de 17 instructions. Le véritable WDK driver_kmdf_file_handles.c vérifie processus système, restauration du demandeur et nettoyage sans callback : configurer NEVERD_KMDF_FILE_HANDLES_FIXTURE et éventuellement NEVERD_KMDF_FILE_HANDLES_CFG_FIXTURE. DriverFileObjectTests utilise les backends disponibles, les deux contrats et bases. WDK ou backends manquants sont explicitement ignorés. Le système de fichiers exige une couverture distincte. Les CLEANUP/CLOSE KMDF issus du scénario conservent le processus, le thread et PreviousMode du demandeur ; le mode F ferme un handle conservé depuis le CLEANUP d’un autre fichier et vérifie le contexte restauré.

`KernelFileQueryTests.cpp` vérifie paquets empruntés/natifs, publication immédiate/en attente, alias et remplissage IOSB, achèvement worker, durée de vie, classes locales, portée des handles et refus IRQL/APC. `KernelFileCreateTests.cpp` et `DriverFileSystemTests.cpp` couvrent six classes et les limites des noms. driver_file_queries.c et driver_filesystem_provider.c parcourent les backends, contrats, bases et ordonnancements coopératif/17 instructions disponibles. Les images WDK normales/CFG utilisent NEVERD_WDM_FILE_QUERIES_FIXTURE, NEVERD_WDM_FILE_QUERIES_CFG_FIXTURE, NEVERD_WDM_FILESYSTEM_FIXTURE et NEVERD_WDM_FILESYSTEM_CFG_FIXTURE. C API/CLI/Python vérifient origines, octets complets et erreurs traitées. Les sondes du noyau original couvrent 156 cas de production et 18 d’achèvement, avec frontières explicites d’allocation, dispatch et notification ; elles ne prouvent ni système de fichiers complet ni APC général. Matériel et images absents restent des skips explicites.

`KernelIRPStack.ReadWriteCompletionPreservesStoredFilePosition` vérifie une position 64 bits indépendante pour les fichiers synchrones/asynchrones, les fins immédiates/en attente, les succès/avertissements/erreurs et les longueurs nulles/non nulles. Les images WDK normales/CFG de `driver_wdm_stack.c` relisent la position entre READ, WRITE et le nettoyage.

Les régressions vérifient bornes de sortie, NULL, restaurations imbriquées, IRQL invalide et identité des imports. L’original `driver_processors.c` exécute entrée, worker et DPC selon backend, contrat, base et ordonnancement. `NEVERD_WDM_PROCESSORS_FIXTURE` et `NEVERD_WDM_PROCESSORS_CFG_FIXTURE` ajoutent de véritables images WDK normales/CFG pour les appels inline et exports dynamiques ; les backends indisponibles sont explicitement ignorés.

Les régressions vérifient toute la largeur, les bases admises, les capacités limites, l’ordre de traitement des bases invalides, les alias de sortie et les défauts du terminateur. Le pilote original `driver_int64_strings.c` teste les imports et la résolution dynamique à l’entrée, dans le travail différé et au déchargement, ainsi que le refus à IRQL élevé. Les options `NEVERD_WDM_INT64_STRINGS_FIXTURE` et `NEVERD_WDM_INT64_STRINGS_CFG_FIXTURE` couvrent de véritables images WDK normales/CFG selon les moteurs, contrats, adresses de chargement et modes de planification disponibles.


`DriverFileSystemTests.cpp` / `KernelFileSystemTests.cpp` / `DriverFileSystemExecutionTests.cpp` / `DriverScenarioPublic` / `test_driver_filesystem_integration.py`: Le champ facultatif `filesystem` déclare les volumes de session avant DriverEntry. Son omission laisse la disponibilité inconnue ; `[]` indique zéro fournisseur. Chaque volume déclare sa racine. `ZwOpenFile` et les formes FILE_OPEN de `ZwCreateFile` et `IoCreateFile` ouvrent les nœuds existants par de véritables requêtes CREATE. Noms, filtres invités, partage, handles et références utilisent les propriétaires communs, sans consulter les fichiers hôtes. Création, remplacement, suppression, métadonnées, I/O de données, énumération et contrôles restent non pris en charge. `NEVERD_WDM_FILESYSTEM_FIXTURE`, `NEVERD_WDM_FILESYSTEM_CFG_FIXTURE`, `NEVERD_TEST_DRIVER_FILESYSTEM_FIXTURE`, `NEVERD_TEST_LIBNEVERD`. `UnusedFileSystemDeclarationCannotAuthorizeRuntimeRecovery`: `configuration.filesystem` conserve l’entrée ; `filesystem` publie l’état indépendant avec `device_object` et `end_of_file`, même après arrêt ou erreur de projection. `devices` contient seulement les périphériques invités. Les volumes de session peuvent subsister après déchargement, mais références, handles, attachements et IRP invités doivent disparaître. Toute déclaration, même `[]`, empêche la restauration exécutable UNPACK. Unicorn historique peut appliquer une écriture refusée avant l’arrêt ; le diagnostic conserve l’erreur de projection.

`KernelFileCreateTests.cpp` vérifie rétention des paquets, conflits, racines conservées pendant l’attente, annulation explicite, sorties en échec/alias et déchargement. `DriverFileSystemExecutionTests.cpp` exécute les appelants originaux et WDK normal/CFG sur les contrats, bases et backends disponibles avec les deux ordonnancements. C API/CLI/Python gardent les mêmes identités. Les indisponibilités restent des skips ; les frontières événement/APC des sondes ne prouvent pas un noyau complet.

`KernelFileTransfers` vérifie paquets, déplacements spéciaux, ajout seul, longueur nulle, alias de sortie, états immédiats/en attente, notification du worker et refus avant publication. `OriginalBufferedNativeFileTransfers` / `GenuineWdkBufferedNativeFileTransfers` exécutent les appels importés et résolus dynamiquement selon backend, contrat, adresse et ordonnancement. Configurer `NEVERD_WDM_FILE_TRANSFERS_FIXTURE` / `NEVERD_WDM_FILE_TRANSFERS_CFG_FIXTURE` pour les images WDK normales/CFG ; les backends indisponibles sont explicitement ignorés.

Les régressions CRT couvrent tous les octets/unités UTF-16, les largeurs, les buffers en lecture seule sans modification, compte/capacité, troncature, ordre NULL, alias successifs, fautes partielles, mémoire libérée et limite de parcours. L’original `driver_crt_strings.c` et les images WDK authentiques `NEVERD_WDM_CRT_STRINGS_FIXTURE`/`NEVERD_WDM_CRT_STRINGS_CFG_FIXTURE` vérifient imports et résolution dynamique à l’entrée, dans un worker et au déchargement, aux IRQL passif/dispatch et avec les deux ordonnancements. La porte native exige les deux contrats et bases ; les backends indisponibles restent explicitement ignorés.

Les régressions distinguent l’effacement complet de la conservation en erreur, les comptes nuls, la largeur complète, le chevauchement, les zones paginées/libérées/en lecture seule et les limites. Les sondes PE vérifient les décalages DOS non signés, résultats 64 bits, frontières, acceptation de signature seule et ordre des fautes. Les fixtures CRT originales et WDK authentiques testent import/résolution dynamique à l’entrée, en worker et au déchargement. L’export `RtlImageNtHeader` absent des en-têtes WDK fixés reçoit une déclaration ABI locale ; types PE et bibliothèques d’import restent ceux du kit. Le ntoskrnl.lib WDK fixé lie memcpy_s comme code invité. La fixture originale vérifie son import direct ; les deux vérifient les appels dynamiques à l’export.

`KernelFileTransfers` vérifie les droits de flush, les paquets sans tampon pour chaque mode de transfert, Information sur 64 bits, la publication/libération avant retour, les notifications worker/région protégée et le rejet des appels asynchrones/concurrents. Les fixtures originales et WDK existantes exécutent aussi les flushes importés et résolus dynamiquement, avec IOSB utilisateur et neuf modes d’achèvement.

`KernelFileTransfers` vérifie les paquets de contrôle, la troncature ULONG, les pointeurs de longueur nulle, la copie d’entrées en lecture seule, les alias IOSB, les bornes séparées, le report et la notification du thread appelant. Les fixtures originales et WDK existantes exécutent les deux API par import et recherche dynamique avec quatre formes de tampon et neuf modes de complétion.

Les régressions couvrent les alias de sortie, les arguments étroits, les longueurs impaires, les descripteurs relus, les chevauchements, les échecs d’allocation, le refus NLS, les fautes partielles, les durées de vie et APC_LEVEL. Les tests temporels couvrent les fractions de seconde, la limite ULONG et les alias. Les pilotes CRT originaux et WDK authentiques exécutent les appels statiques et dynamiques à l’entrée, dans le worker et au déchargement ; l’entrée teste aussi APC_LEVEL.

Les régressions parcourent ASCII et la plage large indépendante de NLS avec des bits hauts, puis vérifient refus, arité et APC_LEVEL. Les pilotes CRT originaux et WDK authentiques vérifient les trois imports et résolutions dynamiques à l’entrée, dans le worker et au déchargement. Le wint_t de ctype.h du WDK reste sur 16 bits ; les attentes ne viennent pas du CRT hôte.

Les régressions vérifient les règles short des trois entrées, les lectures aux limites invitées, les tampons successifs, les NUL intégrés, les entrées libérées ou paginées et IRQL. Les fixtures CRT originales et WDK réelles exécutent les appels statiques et dynamiques à l’entrée, dans le worker et au déchargement, pour les deux ordonnancements, contrats et bases. Les backends indisponibles restent explicitement ignorés.

Les régressions couvrent threads conservés/périmés, contextes demandeur/worker/attaché, limites et trous des modules, largeur de sortie, durée de vie, droits et IRQL. Les fixtures CRT originales et WDK réelles exécutent des requêtes KernelMode statiques/dynamiques ; les fixtures de fichiers vérifient aussi les appelants UserMode. Les deux familles WDK incluent normal/CFG. Deux déclarations absentes utilisent des ABI locales avec les types du kit. Les backends indisponibles restent ignorés.

Les contrôles MDL historiques couvrent les appels WDK réels statiques et dynamiques, un worker attaché, les alias d’image originaux, la réduction du mode, l’IRQL, les changements de processus, les descripteurs périmés, les doubles mappages et la pénurie de budget injectée. La pénurie noyau préserve le MDL et signale le bugcheck non modélisé ; celle en mode utilisateur reste interceptable. Les sondes du wrapper original prouvent seulement les arguments transmis et la largeur du retour, pas le mappeur injecté.

`KernelFileQueries.BaseDevice*` vérifie la base sous deux filtres, les références inchangées, les pointeurs d’extension ignorés, les phases de création/nettoyage/fermeture, les enregistrements corrompus et l’IRQL. Les fixtures originales et WDK réelles normales/CFG exécutent les requêtes statiques et dynamiques dans la matrice existante de moteurs, relocalisation, ordonnancement et durée de vie des appelants.

`KernelDevicePointer.*` vérifie références, sorties superposées, échecs et statuts informatifs, restauration du thread et des APC après CREATE/CLEANUP différés, largeur des arguments, partage, ordre des écritures en cas de faute, admission et déchargement. Les fixtures originale et WDK ajoutent des modes immédiat, CREATE/CLEANUP terminés par worker et référence gardée jusqu’au déchargement, avec recherche dynamique. `KernelFileSystemExecution.*OpensExistingFiles` couvre les deux ordonnanceurs, contrats et bases ; les transports indisponibles restent des sauts explicites.

`KernelMDLUserMapping.ProcessProbe*` vérifie largeurs, normalisation, IRQL, admission des processus vivants, identité du thread pendant la sonde, restauration imbriquée, reprise après exception et pénuries à l’attachement/restauration. Le véritable pilote WDK exécute appels statiques/dynamiques, gestionnaire d’exception après détachement, appels au même processus attaché, partage des pages physiques et libération des verrous. Les sondes du wrapper original et de sa fonction de terminaison prouvent le contrôle entre auxiliaires explicitement injectés, pas le noyau entier.

`KernelObjects.FilterVersion*` vérifie arité exacte, résultat indépendant de l’appelant et limite IRQL du code paginable. Les fixtures CRT originales et WDK authentiques utilisent imports statiques et résolution dynamique à l’entrée, dans le worker et au déchargement, avec entrée à APC_LEVEL. Les sondes des deux instructions originales vérifient le registre de retour complet et l’absence d’effets sur la mémoire de données, sans auxiliaire injecté.

`KernelPhysicalRAM.AddressQueries*` et `KernelMDLUserMapping.PhysicalQuery*` vérifient alias, espaces d’adresses, réutilisation des VA, limites, PFN complets, IRQL, verrous et révocation. Le pilote WDK réel compare les appels statiques et dynamiques à `MmGetPhysicalAddress` aux PFN des MDL, avec vues utilisateur en lecture seule, vues système au niveau DPC et remappage conservant un ancien alias verrouillé.

`KernelMDLUserMapping.PrimaryQuery*` couvre les octets exacts, les propriétaires voisins sur une page, les adresses complètes, l’IRQL, la libération, les alias, les mappings remplacés, la protection en lecture et les projections principales non prises en charge. Le pilote WDK réel exécute `MmGetVirtualForPhysical` statiquement et dynamiquement, avec une vue système au niveau DPC et la réaffectation d’une VA utilisateur conservant un ancien alias verrouillé.

`DriverKernelModel.StackQuery*` / `KernelMDLUserMapping.StackQuery*` couvre activation, retrait, restauration imbriquée, limites complètes, IRQL, attachement, chevauchement des sorties et ordre des écritures High puis Low en cas de faute. Les pilotes CRT original et WDK réel appellent les API statiquement et dynamiquement à l’entrée, au travail et au déchargement, vérifient une variable locale et interrogent les limites à DISPATCH_LEVEL.

`KernelMDLChain.CreateMdl*` et `KernelMDLUserMapping.CreateMdl*` vérifient largeurs, octets conservés, métadonnées vides ou débordantes, durées de vie, verrous, alias, échecs de libération, réemploi partiel, refus IRP et IRQL. Le pilote WDK réel couvre appels statiques/dynamiques, pool propre, stockage intérieur et pile, identité physique et déchargement complet. Les sondes originales distinguent écritures, traduction des drapeaux et frontières d’allocation/libération injectées.

`KernelMDLChain.AdvanceMdl*` et `KernelMDLUserMapping.AdvanceMdl*` vérifient les franchissements répétés, la marque PFN, les refus en fin, la largeur des arguments, le mapping complet, les échecs de nettoyage, les droits et les durées de vie. Le vrai WDK exécute les appels statiques/dynamiques et les deux nettoyages. Les sondes distinguent la routine complète, la restauration et le wrapper de démontage avec frontières type de mapping/libération PTE injectées, sans exécuter la base de pages du système.

## Transferts vectoriels alignés classiques

`NeverDX86LegacyAlignedMoveTests` vérifie la préservation des registres de MOVDQA, MOVAPS et MOVAPD et leur alignement de 16 octets avant tout accès mémoire, y compris le débordement de largeur d’adresse et les bases FS/GS explicites. Un accès non aligné doit préserver les registres de destination et la mémoire. Une base de segment absente reste refusée. Ces tests couvrent le lifting et l’émulateur ; la récupération symbolique exacte doit prouver séparément la garde d’alignement conservée.

```sh
cmake --build build-release --target NeverDX86LegacyAlignedMoveTests
ctest --test-dir build-release -L '^NeverDX86LegacyAlignedMoveTests$' --output-on-failure
```

`InterpreterSpecialization.Alignment*` et `PEFixedImageTest.RawAlign*` vérifient une preuve indépendante par reste, les entrées invalides, les budgets exacts, la conservation des gardes natives et la falsification des reçus. Les audits des déplacements classiques lient toutes les opérations, garde d’alignement comprise, sans certifier la conservation des banques d’état opaques.

```sh
cmake --build build-release --target NeverDInterpreterSpecializationTests NeverDPEFixedImageTests NeverDX86UndefinedEffectsTests
ctest --test-dir build-release -L "^(NeverDInterpreterSpecializationTests|NeverDPEFixedImageTests|NeverDX86UndefinedEffectsTests)$" --output-on-failure
```

`NeverDX86NativeStateAuditTests` vérifie strictement les octets natifs et les détails du décodeur pour REP MOVSQ x64 canonique et LDMXCSR classique. Les reçus des sorties indéfinies lient toutes les opérations. Des oracles indépendants d’état complet et de copie ordonnée couvrent chevauchement, compte nul, adressage, octets manquants et bits réservés. Les preuves existantes du compte, de la direction, de la mémoire, du masque MXCSR effectif et de la validité restent nécessaires. Cet audit ne certifie ni la reprise après faute partielle ni la conservation de l’état opaque.

```sh
cmake --build build-release --target NeverDX86NativeStateAuditTests
ctest --test-dir build-release -L "^NeverDX86NativeStateAuditTests$" --output-on-failure
```

`NeverDX86ScalarMoveAuditTests` vérifie strictement MOVSS/MOVSD classique contre les octets originaux et tous les détails du décodeur. Des oracles indépendants par octet couvrent fusion des registres, extension à zéro des chargements, écritures scalaires, tous les résidus d’alignement, adressage 16/32/64 bits et conservation complète des registres, indicateurs et MXCSR. Des octets absents ou une écriture en mémoire non modifiable ne doivent valider aucune sortie architecturale. Les formes chaîne, VEX/EVEX, segmentées et malformées restent refusées ; les reçus lient toutes les opérations sans certifier la conservation de l’état opaque.

```sh
cmake --build build-release --target NeverDX86ScalarMoveAuditTests NeverDX86LegacyAlignedMoveTests NeverDX86UndefinedEffectsTests
ctest --test-dir build-release -L "^(NeverDX86ScalarMoveAuditTests|NeverDX86LegacyAlignedMoveTests|NeverDX86UndefinedEffectsTests)$" --output-on-failure
```

`SymStorePreservation.Independent*`, `RepeatedRegionsFormAUnionAndChargeEveryScan`, `EmptyIndependentRegionsKeepOriginalWorkAccounting` et `ExecutorUsesIndependentRegionsForOnlyOneStore` couvrent un STORE conservant deux ou trois racines courantes indépendantes, les deux ordres des octets, les plages partielles traversant le zéro relatif, les déclarations chevauchantes, les lacunes non protégées et les générations inconnues après écriture. Les budgets exacts et inférieurs d’une unité vérifient le coût complet ; les régions absentes ne doivent pas être matérialisées. Références invalides ou hors limites, bases étroites ou constantes, intervalles vides ou inversés et base propre à l’écriture sont refusés sans modifier l’état. Un `AdditionalRegions` vide conserve les coûts existants de la racine unique et de `AdditionalRanges`. L’exécuteur vérifie l’événement unique, les octets voisins de la même région et l’invalidation par une écriture ordinaire ultérieure. `SymAtomicCmpxchg.IndependentRegionsShareTheWritePhaseAndItsBudget` couvre les comparaisons égales ou différentes, les budgets exacts ou insuffisants, deux racines protégées, la sortie de l’ancienne valeur et le refus conservateur existant.

`NeverDSymConditionalStoreTests` couvre les effets bornés sur les octets des banques absolues et symboliques, les deux boutismes, les recouvrements, le rebouclage, les époques inconnues et les budgets exacts. Les tests d’exécution couvrent STORE, ADD/XCHG/CMPXCHG atomiques scalaires, les registres adresse/valeur/sortie qui se recouvrent, la publication différée de Old, les formes invalides et le havoc après refus. `SymStorePreservation` vérifie le même chemin atomique avec préservation explicite du cadre et budgets exacts ou insuffisants d’une unité. Le comportement sans descripteur reste inchangé ; ces contrôles ne certifient ni les droits d’accès ni la restauration complète du programme.

`NeverDSymConditionalStoreTests` couvre aussi l’association de régions conditionnelles choisies avec une conservation prouvée : alias partiels d’octets, époques inconnues des régions non suivies, budgets exact et inférieur d’une unité, régions malformées, et publication ou refus de l’ancienne valeur atomique.


`AbsoluteMemoryFactsTests.inc` couvre les cibles absolues entre nœuds, les jonctions contradictoires, les écritures alias partielles ou inconnues et la séparation de pile dans les deux ordres d’octets, avec ou sans chaînage. Un exécuteur indépendant vérifie les effets ; exclusions absentes et budgets courts doivent refuser. `SymStorePreservation.Absolute*` et `SymState.AbsoluteProjections*` couvrent coexistence, adresses hautes, projections pures bornées, époques inconnues et refus transactionnel. Exécuter `NeverDInterpreterSpecializationTests`, `NeverDSymbolicIntegerIntrinsicTests`, `NeverDSymMemoryKnowledgeTests`, puis les suites d’indépendance native et de raffinement LowIR.

Les régressions de mémoire absolue couvrent des lots bornés contigus et dispersés, l’inclusion complète des écritures et cellules, et des alias concrets aux deux limites du cadre et des exclusions. Les unions ordonnées et inversées doivent conserver les mêmes cellules, abandonner les intervalles vides et laisser l’état inchangé lorsqu’il manque une unité de travail à la préservation.

## Régressions des lectures finies en RAM ordinaire

`LowIRReadTrace.*` vérifie les entrées partagées, les deux ordres d’octets, les changements d’adresse/largeur/ordre/nombre, toutes les branches, les chevauchements partiels avec les écritures antérieures du cadre, les valeurs indéfinies, les lectures répétées indépendantes, les budgets exacts/insuffisants et le refus des boucles. `OriginalBinaryUndefinedIndependence.OrdinaryReadTracePreservesNativeMemoryInputs` vérifie l’indépendance native originale, le raffinement natif vers LowIR et le refus d’un pointeur modifié. Exécuter `NeverDLowIRRefinementTests`, `NeverDLowIRUndefinedIndependenceTests`, `NeverDOriginalBinaryUndefinedIndependenceTests`, `NeverDPEFixedImageTests` et `NeverDInterpreterSpecializationTests`. Ces preuves seules ne qualifient ni le C compilé ni un backend CPU concret.

## Régressions des requêtes scalaires natives

`NativeQueryTrace.*` couvre réponses indépendantes, quatre extensions par zéro, mutations des sélecteurs/nombres/ordres, sélecteurs indéfinis, lectures entrelacées, toutes les branches, état préservé, audits de codage/détails, groupes malformés, budgets, empreintes et refus statiques/inductifs. `NativeScalarQueryDescriptor.*` vérifie les limites génériques et les reçus effectifs.

`NeverDOriginalBinaryUndefinedIndependenceTests`, `NeverDInterpreterSpecializationTests`, `NeverDLowIRRefinementTests`, `NeverDLowIRUndefinedIndependenceTests`, `NeverDX86NativeStateAuditTests`, `NeverDX86LegacyGSRecoveryTests`, `NeverDPEFixedImageTests`.

Les régressions couvrent la conservation exacte de CC, F1 et CD 03, le refus des métadonnées forgées, les sorties sans successeur et les budgets d’opérations exacts ou insuffisants. Un piège fourni comme opération ordinaire ne peut pas continuer vers un RETURN dans la même instruction ou la suivante. La preuve originale couvre aussi UD2 : les pièges inaccessibles gardent l’audit Missing et les divergences d’exception, d’octets ou d’audit sont refusées. Un piège accessible empêche la preuve originale et le raffinement vers un candidat à retour ordinaire.

`NeverDInterpreterSpecializationTests`, `NeverDPEFixedImageTests`, `NeverDOriginalBinaryUndefinedIndependenceTests`, `NeverDLowIRRefinementTests`.

`NativeStackControl.TrapExit*` · `InterpreterSpecialization.TrapIntrinsicsCannotFallThroughWithoutAnAuthenticatedExit` · `PEFixedImageTest.MachineTrapExitEndsRegionAtDeclaredTrap` · `PEFixedImageTest.UndeclaredTrapRemainsUnsupported` · `PEFixedImageTest.MachineTrapExitRejectsNonTrapInstruction` · `NativeUndefinedIndependence.UntakenTrapStillRequiresExactEvidence`.

`NativeStackControl.JumpExit*` vérifie les cibles directes, par registre et en mémoire, les emplacements en arrière ou non alignés, les preuves périmées et les chevauchements de temporaires. `InterpreterMachineRegionSourceTest.MemoryJumpExitsReadCurrentGuestSlots` exécute HighC et LLVMC à O0/O2 avec UBSan, pour les modèles de valeurs indéfinies sélectionnées et fraîches. Il compare l'état et la mémoire complets, les contenus variables et une écriture aliasée préalable. Ce test à adresse fixe exige Linux x64 ; ses adresses PE occupent l'espace inaccessible entre les zones d'ASan. Exécuter `NeverDInterpreterSpecializationTests` et `NeverDInterpreterMachineStateTests`.

Ces vérifications qualifient les régions déclarées, sans prouver la gestion des exceptions ni l’équivalence source/native.


`PEFixedImageTest.EntryObject*`, `InterpreterSpecialization.EntryObject*`, `FrameOffsets.DisjointRelativeRangesKeepEqualRootsAndBoundaryBytes`.

Les régressions des objets d’entrée vérifient copies symboliques, sauvegardes et cases copiées, boucles à l’exécution, liaisons perdues et jonctions, alias, écritures larges/atomiques/segmentées complètes, bornes relatives, déclarations malformées, mutations des reçus et budgets exacts ou insuffisants de préparation et d’opérations, ainsi que l’épuisement des budgets de nœuds. Des oracles indépendants d’octets et de registres vérifient les effets conservés. Exécuter ensemble les suites propriétaires et les refus des consommateurs raw ; aucun certificat de fonction entière, C compilé ou ABI ordinaire n’en découle.

`NeverDInterpreterSpecializationTests`, `NeverDPEFixedImageTests`, `NeverDRawEnvironmentRequirementTests`, `NeverDOriginalBinaryUndefinedIndependenceTests`, `NeverDLowIRRefinementTests`.

Exécutez `NeverDObjCSourceCallTests` (`SourceFrameAnalysis.*`) et `NeverDCSourcePresentationTests` pour vérifier la provenance des octets, l’accord des chemins, les stockages écrasés ou échappés, les plages d’image immuables, les budgets, les encodages et les limites des métadonnées. `NeverDWorkerStackText` compile des cas PE publics x64/ARM64 dans les deux voies C, y compris les écrasements inconnus. Clang et lld-link sont requis ; l’exécution Windows native est une validation distincte.

Les arguments pointeurs validés utilisent les mêmes annotations de texte de l’image, même si LLVM porte l’adresse dans un entier. Les cas couvrent x86/x64/ARM64 avec COFF, ELF et Mach-O : déclarations rejetées, valeurs numériques identiques, adresses dynamiques, mémoire modifiable et commentaires désactivés ou échappés. L’argument conserve son adresse d’origine ; l’affichage des octets initiaux ne prouve pas leur immutabilité.

L’analyse du type de retour suit les copies des adresses d’importation et des cibles chargées avec la même preuve bornée de case que la récupération de l’ABI d’appel. Les tests couvrent x86/x64/ARM32/ARM64 avec COFF, ELF et Mach-O, ainsi que les collisions numériques, adresses dynamiques, cycles, substitutions de segment et déclarations non void.

<!-- i18n-section: desktop-gui-workflow -->
## Vérification du bureau sous Windows, Linux et macOS

`NeverDGuiBytecode` vérifie le dépôt et les positions. `NeverDWorkerScriptSession` et `NeverDWorkerWebDocument` testent la lecture. Dans `NeverDGuiNativeUi`, `documentChatPreviewsAndRevealsTheSelectedLine` simule le modèle localement et clique sur la référence puis le bouton d’ouverture pour les six formats. `NeverDHarness.Handoff` vérifie le refus après remplacement du fichier.

`NeverDGuiBytecode` vérifie aussi les sauts vers les numéros de ligne affichés et les PC exacts, les intervalles entre instructions et l’historique. Les tests du processus de travail couvrent les pages filtrées, les extraits Unicode et la relecture d’un résultat. Dans `NeverDHarness.Appearance`, `scriptSearchReadsTheExactSavedHit` vérifie la navigation au clavier, le changement d’onglet et le retour au résultat enregistré.

`NeverDGuiController` vérifie le démarrage rapide, les quatre onglets de révision et l’ordre des fichiers déposés. Exécutez `reviewInputsShareTheDesktop` avec le vrai processus de travail et indiquez un répertoire vide dans `NEVERD_REVIEW_CAPTURES` pour voir les cinq thèmes. Testez les outils avec `NeverDGuiObjectInspector`, `NeverDGuiWebReview`, `NeverDGuiComparison` et `NeverDGuiLineage`.

Lancez `gh workflow run gui.yml --ref BRANCH` en indiquant la branche à vérifier. Laissez les
deux options désactivées pour exécuter toute la suite avec le SDK de test. Les gestes natifs
sont vérifiés avant CTest hors écran : une boîte de dialogue système ouverte par un test en
arrière-plan peut intercepter les clics sur un volet flottant. Consultez aussi le journal
d’ancrage natif. Même si la fenêtre est agrandie, la barre de défilement reçoit les clics sur
sa piste. Pour redimensionner la fenêtre, faites glisser une partie libre du même bord.
Utilisez séparément `handoff_only` pour vérifier le transfert avec le moteur réel sous
Windows, Linux et macOS.

Pour les PR de ce dépôt vers `dev`, toute modification des
[chemins indiqués](../../.github/workflows/harness-handoff-pr.yml)
déclenche automatiquement la demande de test du transfert. Vérifiez les
trois tâches du dernier commit de la PR, pas seulement la demande. Laissez
`handoff_head` vide lors d’une exécution manuelle.

Sous Linux, `run_x11_desktop.py` attend le signal `--startup` d’Openbox et
vérifie que le gestionnaire contrôle l’écran X11 avant de lancer les deux
tests natifs. Openbox peut annoncer son identité avant de pouvoir afficher la
première fenêtre.

Au premier test d’ancrage, attendre l’affichage de la fenêtre principale
avant de détacher le panneau. Les deux fenêtres se partagent un seul
délai de 30 secondes.

Lancez la passerelle de test avec les arguments enregistrés, sans modifier
les séparateurs de chemin. `NeverDGuiUnits` répète la notification de fin de
détection pendant que le processus propriétaire lit une page enregistrée.
Cette notification seule ne doit pas démarrer une réplique d’analyse.

Pour vérifier qu’une modification renvoie immédiatement la page affichée,
attendre `indexReady()` avant la première lecture. La fin de l’indexation
peut invalider une page lue plus tôt. Dans le sélecteur de dossiers,
attendre le rendu du nouveau chemin avant de cliquer sur le dossier
parent. Vérifier l’appui sur le bouton et la destination.

Dans `ChatReplayWorkspace`, attendre que le serveur de test reçoive la
nouvelle requête avant de lire `retry.json`. Garder la réponse en attente
jusqu’à la panne simulée. Sous Windows, un fichier ouvert en lecture peut
empêcher le remplacement de la tentative planifiée.

Dans `ChatReplayEnvelopes`, relever les métadonnées du fichier avant
l’envoi de la réponse partielle par le serveur de test. Attendre que
`conversation.json` change avant de l’ouvrir. Vérifier la réponse en cours
et l’éventuel brouillon dans la même version du fichier.

Pour les 913 cas de discussion hors ligne, lancez `ChatDiagnostics`
(discussion principale et tests communs) et `ChatSideDiagnostics`
(discussion latérale). Chaque groupe couvre les trois protocoles.

<!-- i18n-section: interactive-byte-patches -->
## Responsabilité des correctifs interactifs

`NeverDBytePatchTests` vérifie la couche de modifications, le refus des relocalisations, l’assemblage relatif au PC, la signature PE et la somme de contrôle. `NeverDWorkerPatch` vérifie l’aperçu, les entrées périmées, l’annulation et le rétablissement, la restauration groupée, les répliques en lecture seule, la réouverture et l’export exclusif.

`NeverDWorkerNativePatch` répète ces vérifications avec le SDK réel. `NeverDWorkerSourceBytePatch` vérifie sous Linux la preuve source, la prévisualisation isolée, les symboles de pile et le remplacement natif en C.

`NeverDGuiPatchKeys` vérifie toutes les secondes touches via les raccourcis de `QWindow`, y compris les menus en attente, l’annulation et la saisie dans l’éditeur. `NeverDGuiNativePatchKeys` vérifie les octets du SDK réel, Hex, les fenêtres flottantes et les opérations annuler, rétablir et restaurer. Exécuter le même programme sous X11 couvre aussi les menus natifs.

```sh
cmake --build build-gui --target neverd-gui-patch-tests
ctest --test-dir build-gui -R 'NeverDGui(Native)?PatchKeys$' --output-on-failure
NEVERD_PATCH_NATIVE_WORKER="$PWD/build-gui/bin/neverd-worker" \
  python3 tools/neverd-gui/tests/run_wayland_docking.py \
  build-gui/bin/neverd-gui-patch-tests
ctest --test-dir build-release/unittests/patch --output-on-failure
ctest --test-dir build-gui -R 'NeverDWorker(Patch|NativePatch|SourceBytePatch)$' --output-on-failure
PYTHONPATH=pluginsdk/python NEVERD_TEST_LIBNEVERD="$PWD/build-release/bin/libneverd.so" \
  NEVERD_TEST_CLI="$PWD/build-release/bin/neverd" \
  python3 -m unittest discover -s pluginsdk/python/tests -p test_byte_patch_integration.py -v
QT_QPA_PLATFORM=offscreen build-gui/bin/neverd-gui-unit-tests patchShortcutsDoNotTakeHexRaysKeys patchMenuUsesEngineChoicesAndFixedKeys cancelledPatchMenuDiscardsItsPendingKey
QT_QPA_PLATFORM=offscreen NEVERD_PATCH_NATIVE_WORKER="$PWD/build-gui/bin/neverd-worker" \
  build-gui/bin/neverd-gui-tests nativePatchValueAndLargePreview
```

`NeverDSourceCallABITests` vérifie les supports fixes et variadiques Windows ARM64, largeurs, épuisement des registres et positions de pile. `NeverDWorkerCallSiteTypes` exécute les deux sorties C avec des fonctions séparées à O0/O2 : float nommé, double en registres et sur la pile, entiers et résultat flottant. Les arguments non promus et écritures partielles sont refusés sans modifier l’instantané d’analyse. Cela ne valide pas l’exécution native Windows ARM64.

Cette régression worker couvre aussi dix-huit paramètres mixtes registre/pile, un retour flottant et le refus d’un argument de pile écrit seulement à moitié.

`SourceCallABI` et `CallRegisterConstant` vérifient temporaires expirés, effets opaques, plages d’octets, occurrences ambiguës et limites exactes du budget. Le worker exécute aussi les deux sorties C d’un appelant calculant son compteur variadique par soustraction.

`LowScalarConstant.SelfDifference*` compare cette récupération à une exécution concrète de motifs d’octets pour les largeurs de un à huit octets, avec refus des occurrences distinctes, de la mémoire et des formes invalides. `ConstantBranch.SelfDifferenceRecoversTheActualInstructionBoundary` couvre x86, x64 et AArch64 sous ELF, COFF et Mach-O. Les tests worker exécutent la branche récupérée et le compteur vectoriel System V obtenu par auto-soustraction via HighC et LLVMC à O0/O2.

`X86CarryArithmeticFlags.SelfSubtract*` et `APXSelfSubtract*` vérifient le résultat, les indicateurs arithmétiques et les registres préservés. Les tests de branches scalaires du worker comparent l’exécution native à HighC/LLVMC en O0/O2, y compris les branches issues de SUB/CMP sur un même registre.

`BinaryRewriteRelocationTest`, dans le fork LLVM NeverSight, vérifie les octets finaux de x64 PLT, GOT i386, GOTPCREL Mach-O et PAGE/PAGEOFF AArch64. La compilation intégrée de NeverD compile directement le fork enregistré. Ces contrôles MC ne valident pas l’exécution native des exceptions.

`MedCachedCallTarget.HighIRCallsTheCapturedValueAfterTheSlotChanges` couvre les captures en registre et les sauvegardes privées. `I386CallContract.AStoreWiderThanASlotFillsEachSlotItCovers` exécute HighC et LLVMC en O0/O2 sur Linux x86 avec deux arguments scalaires distincts, pour des cibles en mémoire et en registre. L’inventaire ABI Python et le contrôle des catalogues GUI incluent les interfaces et messages des sections d’analyse.

`NeverDSelfCompareFlagTests` exécute les fonctions originales et reconstruites pour x86, x64, ARM32 et AArch64. Exécuter séparément la voie machine par défaut, `NEVERD_SEMANTIC_HIGHC=1` et `NEVERD_SEMANTIC_LLVMC=1`. La matrice couvre les indicateurs CMP/SUB sur un même opérande, les branches et les valeurs conditionnelles, avec des tests logiques et des opérandes décalés comme témoins, ainsi que les régressions existantes de débordement signé.

La matrice exécute aussi des cas sans argument d’égalité et de débordement de soustraction. Ils ne nécessitent aucune valeur de registre entrante et ne doivent acquérir aucun piège d’état inconnu dans les deux voies C.

Les tests des entrées d’importation HFA compilent des prototypes C stricts et exécutent les arguments et résultats complets des déclarations locales et des en-têtes. Les deux voies C couvrent les structures float et double, les appels en chaîne et l’exécution AArch64.

## Vérification des déclarations sélectionnées

`Win64CallContract.AddressOnlySymbolsDoNotInventCallableTypes` combine les adresses avec des fournisseurs retournant entier, pointeur, flottant ou void. `AddressOnlyCallbackConvertsToItsKnownParameterType` exécute un callback typé. `SelectedWordCalleesKeepTheirPointerDeclarations` / `PipelineOutcome.OmittedPointerDeclarationsStayInSourceModules` compare les sélections séparées, l’unité complète et les caches froid/chaud. Le C produit depuis les modèles x64/ARM64 PE, ELF et Mach-O est exécuté sur l’hôte à O0/O2 avec UBSan ; cela ne qualifie pas l’exécution native de toutes les cibles. Relancer les tests des contrats d’appel, projections de pointeurs, ABI source et cache des appelés.

Pour modifier cette postcondition mémoire, exécuter ensemble `NeverDSymbolicCallEffectTests`, `NeverDSymbolicIntegerIntrinsicTests` et `NeverDSymMemoryKnowledgeTests`. Ils vérifient les valeurs conservées, les résultats conditionnels, les nouveaux états inconnus, les cibles antérieures à l’appel et le refus des entrées invalides.

`NeverDSymbolicCallEffectTests` vérifie aussi les conditions des deux branches, les effets antérieurs, les appels répétés et la disjonction complète après fusion. Un effet contradictoire bloque les opérations et callbacks suivants. Ces régressions d’exploration sans solveur ne valident aucun contrat d’API externe.

`MemoryAdditionReturnsItsSnapshotThroughBothRoutes` et les contrôles d’échange exécutent les deux voies C à O0/O2 avec UBSan : quatre largeurs x64, adresses non alignées, ancienne valeur et octets voisins. `LLVMCIntrinsicSemantics.NativeAddition*` / `NativeExchange*` exécutent aussi l’IR LLVM original, conservent les écritures à résultat inutilisé et refusent les contrats modifiés. FS/GS est compilé sans accès au TLS hôte. L’exécution exige un hôte x64 ; elle ne certifie ni contention ni fautes matérielles.

`X86LegacyAtomic.LockedArithmetic*` vérifie les largeurs x86/x64, les indicateurs indépendants, les registres sources et CF, les immédiats signés, les octets voisins non alignés, les mappings en lecture seule ou tronqués, FS/GS et les témoins sans verrou. Les opérations verrouillées non prises en charge ne deviennent pas des stores ordinaires. `InterpreterLLVMRefinement.RawAtomicsStopBeforeLLVMProof` couvre les quatre formes et maintient le refus de preuve pour la mémoire ordonnée.

`X86LegacyAtomic.NeutralLogic*` vérifie les largeurs, FS/GS, la mémoire, les indicateurs définis et DF, avec refus des écritures interdites, accès incomplets, autres immédiats et HLE. `NeverDX86NeutralAtomicSourceTests` exécute les deux routes C pour COFF/ELF/MachO à O0/O2 avec UBSan, bits de poids fort et huit décalages ; un hôte x64 est requis. Pour les types déclarés, exécuter aussi `NeverDHighControlFlowTests` et `NeverDHighCIntegerWidthTests`.

## Validation des branches scalaires

`NeverDConstantBranchTests` couvre x86/x64/ARM64 et PE, ELF, Mach-O : prédécesseurs directs, jonctions unanimes et lectures immuables. Les alternatives non prouvées, entrées indéfinies, registres détruits par un appel et entrées indépendantes restent dynamiques. `NeverDConstantBranchSourceTests` compile et exécute les deux voies C x64/ARM64, avec et sans optimisation du pipeline, à O0/O2 avec UBSan. Les corps purement entiers utilisent les en-têtes standard de l’hôte ; cela ne certifie ni ARM64 natif ni les pilotes Windows. La comparaison du worker avec du code machine ELF x64 indépendant vérifie aussi la navigation à froid, les références et les octets E9 ignorés.

Une cible prouvée dans le bloc courant est examinée d’abord : des prédécesseurs sans rapport ne peuvent épuiser son budget. Une régression avec un long préfixe vérifie cette limite.

La propagation des constantes et des copies MedIR partage `canPropagateConstantToOperand` : une cible calculée reste une valeur SSA, même constante, et ne devient pas une adresse de stockage de pointeur. Les appels directs et les arguments ordinaires restent simplifiés. `NeverDImageAnalysisBoundaryTests` couvre x86/x64/ARM32/ARM64 ; `NeverDIndirectCallValueSourceTests` exécute les deux voies C x64/ARM64 dans les trois formats natifs. La vue de l’image originale vérifie la syntaxe et l’absence de lectures inventées, et ne s’exécute pas sans son fournisseur d’image.

`NeverDReadOnlyProtectionSourceTests` exécute les lectures et écritures globales de HighC et LLVM C avec Clang hôte, O0/O2 et UBSan, à partir d’instructions x64/ARM64 dans PE, ELF et Mach-O. Les deux modes d’optimisation et les noms de sections trompeurs sont couverts. `NeverDReadOnlyBytesTests` vérifie les permissions, les plages RELRO complètes et les plages invalides ; la suite des pointeurs lie le même ELF avec relro puis norelro. Cette exécution C hôte ne qualifie ni ARM64 natif ni le noyau Windows.

`RelroKeepsPartialPagesAndStaticStartupWritable` vérifie les limites de page x86, x64, ARM et ARM64 et les garanties explicites du chargeur. Le test de pointeurs natifs exécute des exemples Linux x64 indépendants avec RELRO partiel et sans chargeur dynamique, écrivant puis lisant une globale. `NeverDDataSymbolBindingTests` vérifie la protection complète des pointeurs et les deux voies C. Ces tests ne certifient pas les configurations de pages ARM natives.

`NeverDLowScalarConstantTests` et `NeverDIndirectCallValueSourceTests` vérifient les appels entre blocs et leurs refus, avec exécution des deux voies C. `NeverDLLVMCSourcePointerTests` exécute pointeurs, rappels, alias et déclarations externes à O0/O2 avec UBSan. La suite native compile un exemple public MinGW et refuse les dispositions MSVCRT/UCRT incompatibles. Cela ne certifie ni le noyau ni une exécution ARM64 native.

`X86RepState.ImageCopiesRetainEveryAccessedByte` vérifie les copies dans les deux sens, puis après remplissage du même stockage, pour x64 COFF, ELF et Mach-O. Les deux voies C sont compilées et exécutées à O0/O2 avec UBSan ; un résultat calculé indépendamment observe chaque octet copié. Les hôtes autres que x64 ignorent explicitement cette vérification d’exécution.

`NeverDFiniteScalarBranchTests` couvre les répartitions arithmétiques sans table sur x86/x64/AArch64 et COFF/ELF/Mach-O : masques dispersés, arithmétique modulaire, écritures partielles, valeurs détruites, durées temporaires, budgets, entrées étrangères et nouvelles arêtes. `NeverDFiniteScalarBranchSourceTests` exécute tous les cas des deux voies C avec ou sans optimisation, O0/O2 et UBSan, et vérifie l’identité distincte des pointeurs de code stockés et le refus si SSA est omise.

`NeverDCalleeSourceCLI` vérifie des chaînes d’appels x64 PE/ELF encodées indépendamment via la CLI réelle : sélection par adresse/nom, définitions transitives, exclusion des fonctions sans rapport, sortie d’une seule fonction, limite de profondeur exacte/dépassée, cycles et refus de racines/appelés. Un échec de fermeture préserve la sortie existante. L’unité C complète de trois fonctions est compilée et exécutée à O0/O2 avec un résultat attendu indépendant ; les cas récursifs sont seulement inspectés. Il couvre aussi une fonction feuille appelée directement, sans métadonnées de déroulement ni symbole et séparée par des NOP, ainsi que sa sélection par adresse numérique après la découverte complète des fonctions.

La régression couvre aussi les relocations de pointeurs de fonction sans rapport dans le même stockage, les destinations dans l’image, les motifs entiers ressemblant à des adresses, le déplacement final de la source et les lectures via les deux registres mis à jour. `ConstantAddressFactsExcludeUnprovedAndNonAddressResults` vérifie les limites x86/x64 : entrées dynamiques, segments, largeur réduite, interfaces mal formées et sorties non adressables. `ZeroCountAndOffsetFormsKeepTheirNumericInputs` vérifie la conservation des entrées ; seuls les cas à compteur nul de largeur naturelle sont exécutés sur l’hôte. Les plages tronquées et débordements du compteur sont refusés. Les contrôles spécifiques aux intrinsics natifs sont explicitement ignorés si LLVM ne les fournit pas.

## Transactions neutres dans le slot de retour

`NeverDMedPrologueSavesTests` couvre les largeurs, décalages, valeurs vivantes, lecteurs d’indicateurs/PHI et l’invalidation après modification. `NeverDPipelineOutcomeTests` vérifie la séparation des requêtes machine et correctif. `NeverDX86NeutralAtomicSourceTests` compare des instructions originales écrites indépendamment aux deux voies C pour COFF/ELF/MachO, y compris un pointeur de pile modifié, en O0/O2 avec UBSan. Cette exécution exige Linux x64 ; les preuves i386 ne certifient pas une exécution native i386.


## Audits des lectures superviseur canoniques

`InterpreterSpecialization.SupervisorRead*` utilise le lifting strict réel et refuse un audit dégradé à `Missing`. `BinaryLowIRRefinement.SupervisorReadCompletesOnlyRawRecovery` vérifie la limite de récupération des octets originaux et le refus maintenu des preuves natives et de l’encapsulation source.

## Couverture constante des expressions OR/XOR

`SymExprMask.ConstantCover*` vérifie exhaustivement les masques et entrées sur quatre bits, les mots de 8–257 bits, les bits hauts utiles, les sources profondes partagées et les refus liés aux budgets de mots et de termes. `FrameOffsets.ConstantCoveredBitsExposeOffsetsWithoutSolverQueries` vérifie un déplacement constant sans requête au solveur et un contre-exemple dépendant de l’entrée. Exécuter `NeverDSymbolicTests` et `NeverDInterpreterSpecializationTests`.

## Stockage image parcouru par un curseur

`CImageObjects.AdvancingCursorsKeepTheWholeMutableImageObject` exécute les parcours dans les deux sens, copies intermédiaires, conversions de même largeur et chemins de lecture/écriture ou écriture seule pour COFF/ELF/Mach-O à O0/O2 avec ASan/UBSan. `CursorStorageNeedsAnAddressPreservingMemoryPath` refuse les constantes scalaires, pointeurs chargés, réductions de largeur et calculs sans accès mémoire ; `DirectBoundedTablesKeepTheirExtent` conserve les indices directs bornés. Compiler `NeverDLiftTests`, puis lancer `ctest --test-dir build-release -R '^CImageObjects[.]' --output-on-failure --parallel 4`.

`CImageObjects.EscapingUnsizedAddressesKeepTheirImageStorage` exécute les lectures de l’appelant via des adresses nommées, anonymes et intérieures pour COFF/ELF/Mach-O, à O0/O2 avec ASan/UBSan. Sans lecture locale ni taille de symbole, tous les octets d’origine, les alias et la limite du symbole suivant sont conservés. Les scalaires de taille connue gardent leur type.

`CImageObjects.SharedAddressUsesKeepStorageInEitherFunctionOrder` exécute un nœud d’adresse partagé entre une lecture locale d’un octet et une fonction qui renvoie l’adresse, dans les deux ordres de fonctions et avec la même matrice de formats, noms, optimisations et sanitizers.

`CImageObjects.EscapingUnsizedStorageBeyondTheEmbedLimitIsRefused` refuse un objet sans taille dont l’adresse sort de la fonction et dont l’étendue dépasse la limite commune d’incorporation, pour COFF, ELF et Mach-O, avec ou sans nom, avec les noms du listing et l’admission par relocation ELF. Le refus laisse la sortie vide.

Les emplacements de pile synthétiques LLVM C conservent les 128 bits écrits avant la sélection dynamique de l’une des moitiés de 64 bits. `LLVMCValues.WideFrameStoreRetainsBothRuntimeSelectedWords` vérifie l’adressage par addition et par OR fondé sur l’alignement à O0/O2 avec ASan/UBSan et le contrat documenté `-fno-strict-aliasing`. Exécuter `NeverDLLVMCValueTests` ainsi que les suites connexes sur les cadres, les vecteurs et les enregistrements affichés.

`MedLLVMDirectData.OriginalImageCursorsIgnoreUnrelatedPointerRelocations` exécute les boucles de curseurs modifiables x64/AArch64 et COFF/ELF/Mach-O via LLVM C à O0/O2 avec ASan/UBSan. En mode source explicite de l’image originale, les adresses établies utilisent l’image active partagée même près de relocalisations de pointeurs sans rapport. Les collisions numériques restent scalaires et les miroirs autonomes gardent leur validation. Exécuter `NeverDMedLLVMDirectDataTests` et les suites de limites de relocalisation.

<!-- i18n-section: mutable-alignment-guards -->

`MedMutableSource.AlignmentChecks*` exécute les entrées alignées et les conditions inactives dans les deux chemins C à O0/O2, exige un piège pour les entrées non alignées actives et rejette les largeurs, alignements, sorties et espaces d’adressage incorrects.

`InterpreterMachineRegionSourceTest.ArchitecturalChoiceSource*` exécute les deux sorties C à O0/O2 avec ASan/UBSan. Les régressions comparent l’état complet, la mémoire et les enregistrements après des échecs dans les deux branches et une nouvelle visite de boucle. Une séquence de 48 instructions vérifie succès, épuisement et discordance au début, au milieu et à la fin. Un cas distinct de 3300 instructions dépasse l’ancienne capacité en blocs et vérifie les deux exports C sans les compiler. Exécuter `NeverDInterpreterMachineStateTests` ; ces fixtures internes ne certifient pas une fonction native arbitraire.

`MedMutableSource.SharedRejectionChainsPreserveEveryCommittedPrefix` vérifie une chaîne de 2048 conditions avec deux sorties d’échec partagées, dans l’ordre normal et inversé des blocs. Les deux voies C sont exécutées à O0/O2 avec UBSan ; les valeurs de retour et les préfixes de mémoire invitée déjà écrits sont comparés lors des échecs initiaux, intermédiaires, finaux et du succès.

`X86ArithmeticUndefinedAudit` dans `NeverDX86UndefinedEffectsTests` vérifie les encodages exacts des formes registre historiques PADDB/W/D/Q et PSUBB/W/D/Q, le débordement indépendant des voies, les indicateurs inchangés et tous les registres de 512 bits. Les formes canoniques IMUL immédiat x64 lient les imm8/imm32 étendus avec signe et quatre indicateurs indéfinis indépendants. Les formes mémoire, MMX/VEX et les incohérences entre octets et décodage exigent leurs propres preuves. `ArchitecturalChoiceSourcePackedArithmeticAndImmediateProducts` exécute les deux voies C en O0/O2 avec ASan/UBSan et vérifie que toute instruction attend des entrées complètes et concordantes avant de modifier sa destination ou son curseur.

`X86PackedSelectionAudit` vérifie les formes registre canoniques PSHUFD, PCMPEQD, PAND, PACKSSDW/PACKSSWB, PUNPCKLQDQ et MOVMSKPD : 256 commandes de permutation, limites de saturation signée, égalité partielle, alias, banques vectorielles complètes et conservation des drapeaux. PAND mémoire conserve l’[alignement exigé par Intel](https://cdrdv2-public.intel.com/671436/253665-sdm-vol-1.pdf) avant la lecture ou la modification de la destination. `X86LegacyAlignedMove.PackedAnd*` vérifie le bouclage des adresses, les bases FS/GS explicites, la mémoire indisponible et l’absence de modification en cas d’échec. Le cas de source avec choix exécute les deux voies C à O0/O2 avec ASan/UBSan et conserve le contrôle dynamique d’alignement. Ces tests ne certifient pas l’état opaque du processeur.

`InterpreterMachineRegionSourceTest.SegmentedChoiceSource*` exécute les bases FS/GS explicites dans les deux sorties C à O0/O2 avec ASan/UBSan. Des oracles d’octets indépendants comparent état complet, mémoire et cellules de retour superposées, rebouclage des adresses, réservations et bandes inchangées. Les refus couvrent authentification, V1, budget et états non pris en charge. Exécuter `NeverDInterpreterMachineStateTests` avec les suites d’environnement brut, d’image fixe et de source de continuation ; ces programmes propres ne certifient pas l’exécution native du noyau.

`X86NativeStateAudit.CR4*` vérifie 48 encodages de transfert CR4 admis et 34 paires incohérentes entre octets et décodage. Les tests exigent six indicateurs arithmétiques indéfinis, les intrinsèques natifs inchangés et aucune preuve de préservation d’état opaque. `CR4FlagCoverageDoesNotAuthorizeMachineRegionExecution` refuse la récupération de source sans contrat d’état de contrôle. Ces tests décodent et lèvent des octets propres au projet ; ils n’exécutent aucune instruction privilégiée.

`PageGlobal*` couvre bits hauts inconnus, deux branches, relations lecture/écriture, 63 changements interdits, autres états, opérandes invalides, budgets et identité. Exécuter `NeverDInterpreterSpecializationTests`, `NeverDInterpreterMachineStateTests`, `NeverDLowIRRefinementTests` et `NeverDInterpreterLLVMRefinementTests`. Ces tests de valeurs n’exécutent aucune instruction privilégiée.

`KernelPageGlobalSource*` dans `NeverDInterpreterMachineStateTests` vérifie état complet, pile de retour, CR4, toutes les réservations insuffisantes/incorrectes et POPFQ/CLI/STI noyau avec HighC/LLVMC, O0/O2, ASan/UBSan. Refus de domaine, anciennes structures et budgets restent vérifiés ; seul le C scalaire généré est exécuté.

`AtomicSourceRequiresAnUnmodifiedSupportedReceipt` rejette les preuves absentes ou modifiées et CMPXCHG non pris en charge. `ScalarAtomicsRetainTransactionsAndPhysicalState` vérifie XCHG et LOCK XADD sur 1/2/4/8 octets avec des attentes indépendantes d’état, de drapeaux et d’octets, y compris les adresses non alignées et les alias du mot de retour. Les deux voies C s’exécutent en O0/O2 avec ASan/UBSan sous les profils utilisateur et noyau. Exécuter `NeverDInterpreterMachineStateTests` et les suites d’environnement brut, de spécialisation, de source de continuation et de génération C. Ces tests ne certifient ni la contention ni les fautes.

`InterpreterSpecialization.AlignmentProducersPrecedeWideGuardContexts` / `RuntimeValidityStillRefinesAnEnclosingGuard`: Les régressions d’alignement utilisent un oracle arithmétique indépendant pour les deux chemins, tous les résidus des bits bas, les compteurs larges, les deux issues du seuil et le bouclage non signé. Elles vérifient aussi le refus d’une boucle mal alignée, l’affinement des conditions externes après stagnation des producteurs, et les budgets exacts ou inférieurs d’une opération ou requête. Elles ne certifient ni l’ABI source ordinaire ni les fautes natives.

Les régressions ReadPrefetch contrôlent octets, opérandes, preuves séparées des sorties indéfinies et états opaques, contrats mal formés et preuves modifiées. Les deux voies C conservent les quatre indices répétés et comparent état complet et mémoire à un oracle indépendant sous O0/O2 avec sanitizers : adresses non mappées, rebouclage sur 32 bits et retours physiques. Placement en cache et durée ne sont pas comparés.

Les régressions StreamingStore vérifient octets, opérandes, alignement, étendues entièrement inscriptibles, contrats invalides et preuves modifiées. Des attentes indépendantes comparent tout l’état et la mémoire, y compris un stockage écrasant l’adresse de retour physique. Les deux voies C s’exécutent à O0/O2 avec sanitizers sous les profils utilisateur et noyau. Ces contrôles ne certifient pas l’exécution native du noyau, concurrente ou fautive.

`InterpreterSpecialization.RepeatedCounts*`; `InterpreterMachineRegionSourceTest.FiniteRepeatedCountsPreserveFullState`; `InterpreterMachineRegionSourceTest.FiniteCopyAndPaddingPreserveLoopState`.
Ces tests vérifient partitions exhaustives, domaines distincts des prédécesseurs, écritures du préfixe, découverte désactivée, domaines incomplets et budgets exacts ou courts d’une unité. Les deux voies C s’exécutent à O0/O2 avec ASan/UBSan. Les oracles indépendants couvrent état complet, octets, compteurs plafonnés, directions, chevauchements, pointeurs invalides à zéro, terminaisons précoces et remplissage. Ils ne prouvent pas la récupération d’une ABI ordinaire.

## Ajouts de suites ultérieurs

`AnUnobservedSpillCanForwardTheReturnedAddress` copie, sur x86, x64, ARM et AArch64, un pointeur choisi sur deux chemins via un second emplacement de pile, et vérifie les observateurs, les lectures qui se chevauchent, les appels, les entrées PHI et les fuites d’adresse intérieure.

`RegistrationRealignedLayout.EH3OwnsItsRecordAfterASeparateCleanup` et `RegistrationRealignedLayout.EH3MayPrecedeEveryKnownFunction` vérifient l’installation PE32 EH3.

`ExceptionCFGEdge.AGuardedFaultKeepsTheFrameBeforeItsReturn` vérifie qu’un chargement, un stockage ou une division atteint son pad avant que la séquence de retour ne restaure RBX. Exécuter `ItaniumSourceEH.APadSeesNoRegisterAWayOutRestored*` avec Clang et GCC.

`SEHSourceRuns.OutOfLineFiltersReadOnlyTheirInstallersFrame` construit `seh_filter_entry.c` pour Win32.

Les contrôles du mot par défaut de l’appelant couvrent un argument lié, une copie d’identité, un registre non lié et un retour relocalisé à côté d’un usage numérique.

`commandPaletteUsesListSelection`, `findInViewUnfoldsHiddenMatchesAndHonorsOptions` et `calculatorKeepsTheExpressionAndCopiesOneValue` couvrent la palette de commandes, la recherche dans la vue et la calculatrice. La ligne d’apparence `general` élargit la colonne d’octets d’opcode sans modifier le listing.

`quickStartKeepsReturnDistinctFromHover`, `copyLogSelectionKeepsTheDraft` et `columnFeedbackFollowsOnlyClickableHeadings` couvrent l’action par défaut Entrée du démarrage rapide, la copie du journal de sortie et les en-têtes de colonnes triables. `pseudocodeToolbarFollowsLanguage`, `foldedPageFollowsLanguage`, `jumpDialogFollowsLanguage` et `codeModesFollowDockWidth` couvrent la barre F5, les résumés repliés, la boîte de saut après un changement de langue, et la disposition des boutons lorsque le volet se rétrécit.

`NeverDReturnContractTests` vérifie la paire de mots 32 bits renvoyée par l’installateur de filtre Win32 et distingue un gestionnaire d’une sortie vers le répartiteur. `MedFrameRegions.OutgoingWordsBelowARealignment` vérifie qu’une lecture, une adresse échappée ou un trou conserve le store correspondant après le réalignement, sans publier de disposition exacte du cadre.

`titleBarControlsTheWindow`, `toolbarCommandsKeepTheirVisualHierarchy`, `dockTabTitleFollowsPaneFocus`, `crowdedDockTitles`, `navigationHoverPreviewsWithoutMovingTheCursor` et `statusBarKeepsTheFileWithTemporaryMessages` couvrent la barre de titre, la hiérarchie des barres d’outils, le focus du volet, les onglets serrés, l’aperçu de la bande de navigation et le résumé de fichier de la barre d’état.

Pour un throw ou un rethrow CRT direct, les tests de recherche imbriquée fournissent aussi la déclaration d’import à deux mots avant SSA. Ils exigent les deux régions try avec et sans cette déclaration. Un mot, une largeur, une position de pile, une liaison ou une identité d’appel modifiés doivent invalider le contrat d’appel déclaré.

`SEHSourceRuns.AFilterReturnsOneWordAndItsParentReturnsTwo` construit le même cas à deux filtres pour Win32 aux trois niveaux. Il vérifie un retour normal et les deux choix de la valeur de huit octets lors d’une faute. Le filtre interne écrit l’octet 5 et renvoie zéro dans EAX. Le filtre externe observe le nouveau mot haut, et le parent doit le renvoyer dans EDX avec le mot bas inchangé dans EAX. Vérifiez les deux bases d’image pour chaque route C. `X86SEHDisplay.OnlyPrivateRealignedLocalsMoveIntoTheDisplayFrame` vérifie séparément les coordonnées d’entrée et d’exécution. Il change un accès, un rechargement ou un appel à la fois et vérifie qu’une preuve échouée laisse l’allocation alignée d’origine intacte. Il couvre aussi les accès partiels à un registre sauvegardé par le filtre et le remplacement complet de son emplacement de pile. Le filtre peut passer un local à une feuille avec ou sans pointeur de cadre. Vérifiez l’adresse et les octets touchés par la feuille. Un pointeur renvoyé ou stocké, un mot manquant, un registre entrant, un accès indexé ou un octet qui atteint le parent sauvegardé doivent laisser la disposition d’origine intacte.

`SEHSourceRuns.AFilterCanBorrowBytesInAnAlignedParent` passe un local Win32 de huit octets par un filtre. Un second chemin le remet d’abord à une feuille dans le corps protégé. Le filtre calcule un nouvel octet à partir de l’octet écrit par cette feuille, et le gestionnaire en modifie un troisième. Un autre filtre prend deux adresses et copie un octet modifié d’un local vers l’autre. Un appel dans le corps protégé copie le même octet avant une opération qui peut fauter. Dans les deux cas, la feuille enregistre l’octet dans un stockage d’image inscriptible. Comparez le résultat entier et l’octet enregistré après les retours normaux et les fautes aux trois niveaux. Un autre cas recharge un pointeur local pour un stockage d’octet sur chaque chemin et une lecture de mot à leur jointure. `X86SEHDisplay.APrivatePointerCanSurviveTheProtectedCall` vérifie les déplacements enregistrés du pointeur et de sa cible. Un écrasement partiel, une écriture de filtre dans le pointeur, un changement après activation ou un usage ultérieur de l’adresse par un appel ou un gestionnaire empêche la conversion. `X86SEHDisplay.ALeafMayRecordTheByteButNotItsAddress` vérifie les deux codages de stockage absolu. Une destination ambiguë ou incomplète, un stockage en lecture seule, un emplacement d’import, un stockage indirect ou une partie encore vivante d’un pointeur parent empêche le changement de cadre. `X86SEHDisplay.AProtectedCallKeepsTheOrderOfBorrowedWords` et `X86SEHDisplay.AFilterKeepsTheOrderOfBorrowedWords` vérifient les push, les emplacements réservés, les pointeurs inversés et les alias. Un trou, une écriture partielle, un accès hors limites, un nettoyage non apparié ou un rechargement d’argument sortant empêche le changement de cadre.

Pour un select et pour un PHI, copiez deux fois le pointeur de l’appelant et exigez l’argument lui-même sur le bras d’exécution. Tronquer puis étendre à zéro avant les copies doit empêcher cette preuve.

Chargez aussi un pointeur via l’argument et écrasez son emplacement avant le choix. Vérifiez que le retour utilise le seul chargement et qu’une lecture étroite fait encore échouer la preuve. Dans la fixture PE, un appel remplace le pointeur sauvegardé et choisit soit l’ancien pointeur, soit un élément de tableau en lecture seule. Après les deux appels, modifiez les anciens et nouveaux objets. Vérifiez les deux identités, leurs valeurs distinctes, l’élément de tableau et le nombre d’appels.

Pour une mise à jour d’octet sur l’une ou l’autre arête, le test de jointure variadique exige une seule lecture du mot initialisé à l’appel. Un store initial manquant ou remplacé, un octet non spécifié, une écriture couvrant deux mots ou un usage local ultérieur empêchent cette lecture. Les exécutions PE vérifient l’octet modifié et les octets inchangés de cet argument sur les deux chemins.

`UnreadPushes.Win32AllocationCanCrossAProvenLeaf` vérifie un local réservé par un push de prologue. Remplacez chaque octet après un appel de feuille direct. Conservez le push pour un appelé manquant, indirect ou imbriqué, un mot libéré, une lecture antérieure, un remplacement partiel, une fuite ou une arête exceptionnelle. Une adresse absolue mappée peut occuper quatre ou huit octets. Une adresse tronquée, une adresse hors plage et une coïncidence numérique ne peuvent pas établir un stockage distinct.

Répétez l’échange via un emplacement d’image inscriptible. Un tableau statique, un pointeur sauvegardé et un résultat d’appel arrivent sur des arêtes différentes. Vérifiez l’identité et la valeur de chacun après le changement de l’emplacement. Les contrôles IR directs exigent un seul chargement pour un select et pour un PHI. Ils couvrent aussi un initialiseur non nul et une relocation qui commence juste avant l’emplacement. Ni l’un ni l’autre n’établit une cellule remplie par le programme.

Les tests de l’ordonnanceur chevauchent aussi deux requêtes synchrones depuis de petites piles d’appelant et vérifient que chacune conserve son fil, ses valeurs locales et la livraison des exceptions.

`releaseNotesFitWrappedText` compare un paragraphe unique renvoyé à la ligne avec un paragraphe plus long. Seul le second doit défiler. `loadFileKeepsItsChoicesAndFeedbackTogether` vérifie la liste des formats, la position d’une erreur par rapport à son champ, et un aller-retour entre un en-tête et des octets bruts sans perdre de brouillon. `loadListKeepsFiveCompleteRows` place une police plus haute dans une ligne du milieu, vérifie la cinquième ligne et atteint la suivante au clavier. `loadGroupsFitTranslatedOptions` vérifie les légendes et cases agrandies. `commandPickerUsesOneSurface` vérifie que le sélecteur de commandes n’utilise qu’une surface. `findRangeFollowsLanguageWithoutStepping` atteint la limite de recherche, puis change de langue sans modifier la sélection ni perdre le message.

Le select ou le PHI renvoyé peut passer par deux copies de largeur complète. Vérifiez qu’une extraction étroite suivie d’une extension à zéro reste numérique. Compilez les projections ELF en `-O0` et `-O2` avec les sanitizers d’adresse et de comportement indéfini. Passez l’ancienne adresse elle-même comme mot d’exécution. Ce bras conserve les bits d’origine tandis que le bras statique lit le même octet dans l’objet reconstruit.

`FastLibraryRecords` vérifie que les lecteurs d’une même image empruntent des déclarations de slots non modifiées, gardent les modifications privées et enregistrent les slots manquants comme dépendances. Il compare aussi les premières lectures concurrentes à des appels locaux indépendants.

`ALeafCallbackCanFollowTheFrameThatPassesIt` vérifie une copie de registre Win64 vers un appel, avec des témoins pour un appel tronqué, une plage de déroulement partielle, des gestionnaires, des registres écrasés et des sauts dans le cadre. `SEHSourceRuns.ACallbackCanReplaceThePointerInItsCallersFrame` passe un emplacement et un remplacement par une unité de traduction distincte sur Win32 et Win64. Les objets pointés peuvent se chevaucher. Comparez l’ancien pointeur, le pointeur renvoyé et l’emplacement rechargé, puis vérifiez tous les octets des deux objets. `Win64CallContract.ForwardedStackWordsKeepTheArgumentsBeforeThem` vérifie le suffixe de pile transmis et refuse une source écrasée, un premier registre modifié, un trou ou une restauration incomplète.

`SEHSourceRuns.AWin64FilterSeesTheSlotAtTheFaultingLoad` exerce le même transfert dans un appel protégé. Un chargement peut fauter avant que le rappel n’écrive quoi que ce soit, ou après qu’il a modifié un octet et remplacé l’emplacement. Le filtre enregistre ce qu’il lit et modifie un autre octet. Le gestionnaire écrit via le même emplacement. Vérifiez les deux mots complets et l’identité du pointeur après la récupération et après un retour normal.

`SEHSourceRuns.AFilterReadsTheSlotTheCallbackReplaced` emprunte les deux mots à l’appelant sur Win32 et Win64. Le retour normal et les deux points de faute atteignent un rapporteur distinct. Les builds Win64 optimisés passent l’état par R8. Le test compare l’état, le mot sélectionné et chaque octet aux trois niveaux d’optimisation sur les deux routes C.

`UnreadPushes.Win32ASelectorMayReturnEitherImageWord` sépare le mot empilé d’un argument compté, d’un appel de feuille et d’une lecture via l’une ou l’autre adresse renvoyée. Des dispositions inconnues, des emplacements décalés, un argument qui se chevauche, un objet incomplet, et un registre ou une extension différents doivent conserver le stockage d’origine.

Comparez l’appel conditionnel de `requested` avec l’appel inconditionnel de `after_request`. Les deux choisissent entre le pointeur renvoyé et une valeur par défaut en lecture seule. Vérifiez le nombre d’appels sur les deux chemins, changez le mot de l’appelé, puis comparez chaque pointeur et la valeur qu’il lit maintenant. `MedLLVMDirectData.AReturnedChoiceKeepsEachAddressInItsImage` vérifie le même résultat d’appel SSA sur un select ou un PHI. Renvoyez un entier égal à l’adresse d’origine, conservez l’appel unique, et distinguez le résultat tronqué d’un pointeur entier.

`Win64CallContract.AFormatReadsTheArgumentsTheCallerForwards` vérifie un enveloppeur qui transmet les registres d’entrée inchangés au CRT Windows. Il contrôle les lectures d’entrée, le registre de format, le `long` de quatre octets, l’argument de largeur d’une conversion étoile et le premier emplacement de pile. Une DLL étrangère, des octets inscriptibles ou incomplets, un correctif qui se chevauche, un terminateur patché et des conversions non prises en charge doivent laisser l’appel non lié. `SEHSourceRuns.OnlyOnePrintfPathPassesAStackWord` exécute un enveloppeur Win64 dont le format le plus long lit un cinquième argument. Le chemin le plus court reçoit un pointeur nul et doit sauter le chargement. La sortie et les comptes de retour des deux formats doivent concorder avec l’original aux trois niveaux d’optimisation. `SysVCallContract.EachPathToASharedCallPassesWhatItsFormatNames` vérifie que LLVM C voit les deux listes d’arguments et que le lifting machine conserve un seul appel.

`HighControlFlowSemantics.StoreEntryMayBypassThePrecedingLoad` conserve un stockage qu’un saut peut atteindre sans le chargement précédent, pour une destination ordinaire et une destination mémoire. L’arête prise stocke la valeur antérieure du local ; seul le chemin de poursuite réécrit les octets lus. `HighControlFlowSemantics.EqualAddressCallsStillExecuteTwice` conserve les deux évaluations d’adresse lorsqu’elles appellent encore une fonction. `HighControlFlowSemantics.UninterruptedStoreBackKeepsOnlyTheRead` supprime une suite ininterrompue de réécritures du mot chargé et conserve la lecture. `HighControlFlowSemantics.StoreEntryCanAlsoBeAnExceptionHandler` conserve un stockage qu’un gestionnaire d’exception peut atteindre sans le chargement précédent. `HighControlFlowSemantics.NarrowViewDoesNotRestoreTheLoadedWord` conserve un stockage étroit qui ne restaure pas le mot chargé. `HighControlFlowDAG.StoreBackBoundsSharedAddressComparison` conserve le stockage lorsque la comparaison d’adresse partagée dépasse la limite de visites. `FastDecompile.StraightPreviewChargesTheSummaryAndTheListing` vérifie qu’un aperçu x64 en ligne droite facture à la fois le résumé et le listing avant d’évaluer un corps manqué. `HighCStoreForwarding.LivenessVisitsUsesOnlyForLiveCandidates` vérifie que la vivacité ne parcourt les usages que pour les candidats encore vivants. `HighCStoreForwarding.CleanupReturnDoesNotKeepNestedCallResult` laisse un retour de nettoyage indépendant d’un résultat d’appel imbriqué ordinaire. `HighCStoreForwarding.SharedLandingPadInputsHaveOneDeclarationEach` conserve une déclaration pour chaque entrée de landing pad partagée. `AArch64SVEVector.SharedConsumerVisitsItsInputsOnceButChecksEveryUse` vérifie qu’un consommateur vectoriel partagé visite ses entrées une fois et refuse encore un usage non pris en charge de la même valeur. `HighControlFlowSemantics.PlainAssignmentsInACatchStillNeedLiveness` ne conserve une affectation locale dans un catch que si une lecture ultérieure l’utilise encore. `CSourceDefinitions.LLVMSourceNamesKeepCollidingSymbolsAndSkipHelpers` conserve les noms source LLVM en collision et saute les orthographes d’aide. `CSourceDefinitions.LLVMCalleeDeclarationsFollowOnlyAddressPreservingUses` ne suit que les usages qui préservent l’adresse lors de la collecte des déclarations d’appelés. L’archive CLI autonome de macOS embarque CPython et omet Tcl/Tk, tkinter et idle. La CLI ne les utilise pas, et le framework Tcl de python.org ne peut pas être signé de façon ad hoc parce qu’il contient des scripts d’aide non signés.

`MIPSSourceReturnTargets.PublishedResultNeeds*` accepte aussi les retours de données séparés et un PHI joint ; un stockage dans la feuille, un chargement de cadre, un chargement de registre sauvegardé, un stockage antérieur de l’appelant et une cible patchée refusent encore. `FastDecompile.IndependentWalkStopsAtCachedTransfers` partage une table de lifting x64 entre les parcours ; une lecture indépendante s’arrête encore à un appel ou un branchement mis en cache et facture le budget d’instructions localement. `FastDecompile.PreparedPagesKeepTargetsAndArgumentsLocalToTheWalk` compare des lectures locales, d’aperçu et indépendantes répétées des mêmes corps à un parcours neuf. `FastPrototype.AStatedStubDoesNotChangeItsImportSlot` n’applique un prototype déclaré pour un stub d’import qu’à un appel direct de ce stub. `HighExprUseCounts.ASharedReadCountsItsUnsharedChainTwice` compte deux fois une chaîne non partagée partagée et n’enregistre les visites qu’aux nœuds partagés. `HighExprUseCounts.CountsKeepFullWidthIdsAndParameterVersions` conserve l’identifiant de largeur complète et la version de paramètre de chaque variable comptée. `GoStackResults.ARefusedResultLayoutReplacesTheEarlierVerification` refuse une disposition de résultat Go après la vérification initiale ; l’audit enregistre `MedIRFailed`, conserve le LowIR et efface la vérification MedIR. `HighSourceExpressions.CommonTerminalTail*`, `HighSourceExpressions.GuardedAddress*` et `HighSourceExpressions.GuardAndCallShareTheComputedTarget` couvrent les continuations terminales communes, les bases d’adresse gardées et les cibles d’appel indirect partagées. `SymConditionalControls.LiteralXorEqualityUsesTheDecodedConstant` et `SymMBAObservedWindow.FinishesFlagWindowsExposedByArithmeticMeasurement` couvrent l’égalité XOR littérale et les fenêtres de drapeaux observées.

`HighControlFlowSemantics.IndirectNoReturnEndsOnlyItsOwnPath` vérifie la preuve noreturn d’un appel indirect sur Call, Assign et ExprStmt : seul le bras prouvé sans retour écrit `__builtin_unreachable()` après l’argument, et l’autre bras peut encore revenir. `MIPSSourceReturnTargets.DirectCallsCheckOnlyObservedIntegerSlots` couvre les lectures non observées imbriquées et les cycles sur n32/n64, les deux ordres d’octets et les deux projections. Quand un wrapper transmet un argument à une seule cible connue, le registre ne peut être ignoré que si cette cible et tous les chemins suivants ne le lisent pas. Le transfert, une lecture ultérieure, un appel indirect, un patch et une dépendance récursive refusent encore. `MIPSScalarCalls.IndirectTailPreservesTheCapturedTargetAndLink` vérifie un rappel conditionnel `jr $t9` retardé sur o32, n32 et n64, dans les deux ordres d’octets. `FastDecompile.LocalBranchesKeepThePreviewInstructionLimit` vérifie que les branches fermées restent facturées selon la limite d’instructions de l’aperçu et que le listing correspond à une lecture neuve. `X64FunctionAddresses.TheCalleeCallsThroughTheOutgoingStackWord` vérifie les cinquième et sixième arguments à travers le PC de retour, un registre sauvegardé et une allocation de pile. `X64FunctionAddresses.AGuardedCallKeepsThePointerLoadedFromTheStack` suit une copie complète de registre à travers un test de nullité. `SEHSourceRuns.TheFifthArgumentCanBeANullCallback` envoie d’abord un pointeur nul, puis un rappel feuille, au même receveur Win64. `SEHSourceRuns.TwoCallbacksShareASlotAcrossAFault` appelle deux fois le même wrapper avec des rappels différents dans le cinquième argument. `X86SEHDisplay.AFilterCanTestTheIdentityOfAPrivatePointer` vérifie la comparaison d’un pointeur privé. `SEHSourceRuns.AFilterCanInspectAndUpdateTheSelectedWord` vérifie qu’un filtre inspecte et met à jour le mot sélectionné. `X86SEHDisplay.AFilterCanWriteThroughThePointerItCompared` vérifie une écriture à travers le pointeur comparé.

`FastDecompile.AReturningCallKeepsThePreviewInstructionLimit` vérifie qu’un aperçu avec un appel direct qui revient reste facturé selon la limite d’instructions et que le listing correspond à un aperçu neuf. `X86SEHDisplay.TheParentCanTestWhichPointerTheCallInstalled` vérifie une comparaison directe après l’appel protégé. `X86SEHDisplay.AParentComparisonCanReadTheWordInMemory` couvre les deux ordres d’opérandes d’une comparaison mémoire et une soustraction vers ECX. `X86SEHDisplay.AParentCanReadAScalarFromImageStorage` couvre les deux encodages absolus, les données en lecture seule et un accès qui se termine au dernier octet. `MIPSAccessChecks.WordLogicRequiresBothFullWidthOperands` exige que les deux opérandes d’une logique de mot bit à bit soient des mots pleine largeur. `MIPSAccessChecks.WordLogicDoesNotCarryAddressAlignment` vérifie que le résultat d’une logique de mot ne porte pas l’alignement d’adresse. `MIPSAccessChecks.AnUnversionedRegisterCanReadAFreshUnknown` vérifie qu’un registre non versionné ne peut pas porter une preuve de mot. `MIPSWordChecks.LLVMSourceReusesOnlyProvedOperands` vérifie que la source LLVM ne réutilise que les opérandes prouvés. `MIPSAccessChecks.AWordCheckOnSPDoesNotReadTheSaveAtSP` vérifie qu’un contrôle de mot sur SP en n32 ne compte pas la sauvegarde à `0(sp)` comme lue. `MedParameterEntry.OnlyAnIntactSpillCarriesAPointerRole` vérifie que seul un déversement intact peut porter un rôle de pointeur. `MedParameterEntry.AConstantFallthroughStillProvesALocalLeaf` vérifie qu’une poursuite constante prouve encore une feuille locale. `HighCIntegerWidths.ArmBarriersDoNotRequireNeon` vérifie que les barrières ARM n’exigent pas NEON. `HighCIntegerWidths.DiscardedX87ConstantStillStoresTenBytes` vérifie qu’une constante x87 abandonnée stocke encore dix octets. `HighCIntegerWidths.A32BitTargetInitializesASigned128BitObject` et `HighCIntegerWidths.A64BitTargetInitializesASigned128BitObject` vérifient l’initialisation 128 bits signée. `HighCSourceCalls.LocalSymbolDoesNotInheritALongerVariadicPrefix` vérifie qu’un symbole local n’hérite pas d’un préfixe variadique plus long. `TypeRender.HeaderChecksDoNotDependOnGlibcPaddingNames` vérifie que les contrôles d’en-tête ne dépendent pas des noms de remplissage de glibc. `HighCObservedReads.StackCheckKeepsTheReloadAndFailureEdge` vérifie qu’un contrôle de pile ELF direct conserve le rechargement et le bras d’échec. `CImageObjects.AReadOnlyWordABackingHoldsReadsAsItsValue` vérifie qu’un mot relocalisé dans une sauvegarde en lecture seule se lit comme sa valeur chargée. `MedLLVMDirectData.ARelocatedPointerAlreadyAddressesTheWritableTable` vérifie qu’un pointeur relocalisé adresse déjà la table inscriptible.

`tabCloseFollowsThePointer` et `tabCloseIconKeepsItsSizeAndInset` vérifient la croix du bouton de fermeture au survol, à l’appui et au relâchement. `pdbPromptAlignsBothLocations` et `pdbPromptFitsThePolishedPathLines` vérifient l’alignement de longs chemins et une police de lecture plus grande. `localTypeFilterKeepsFocusWhileBrowsing` couvre une correspondance, une absence et la liste complète, y compris une recherche limitée à l’origine. `typePickerWaitsForTheCurrentSearchAndRestoresThePreview` et `typeLibraryPickerKeepsTheVisibleChoice` vérifient un changement de palette avec les boîtes déjà ouvertes. `queryCommandsFitThePane` agrandit avec du texte sélectionné et vérifie que seul le volet vide annonce l’indication. Un aller-retour sémantique exige que l’exécution atteigne l’adresse de retour désignée ; un délai dépassé ou un arrêt ailleurs est refusé avant la comparaison. Pour la RAM visible par l’appelant, les routes objet, HighC et LLVM-C comparent les octets finaux, pas le nombre ni la largeur des stockages. `X86SEHDisplay.AReplacementMayKeepTheOriginalTarget` vérifie un déplacement conditionnel et un déversement commun, avec les deux ordres de prédécesseurs. `X86SEHDisplay.AProtectedCallKeepsThePositionOfImmediateWords` place un entier avant ou entre les adresses. `X86SEHDisplay.ADirectArgumentIsPrivateEvenBeforeTheLeafReturns` vérifie une adresse passée directement sans pointeur sauvegardé. `MIPSCallTarget.N32ReadsTheCallbackThroughABoundObjectAddress` vérifie un rappel n32 chargé via l’adresse d’un objet lié. `MIPSCallTarget.N32ZeroShiftKeepsTheRuntimeCallee` vérifie qu’un décalage nul conserve l’appelé n32 d’exécution. `HighControlFlowSemantics.RejectingCallsGuardTheSuccessfulContinuation` vérifie que des appels de rejet successifs deviennent des gardes autour du retour réussi. `HighControlFlowSemantics.FinalLoopCanReleaseItsOnlyReturningArm` vérifie que la dernière boucle peut placer sa sortie terminale après la boucle. `HighValueForward.ReturnTheSelectedWordOnTheEdgeThatComputesIt` vérifie qu’un if/else final renvoie le mot pleine largeur sélectionné sur chaque arête qui le définit. `HighValueForward.OnlyTheEmptyFinalVoidJoinCanFallThrough` vérifie que seul un retour void final vide peut tomber sur l’accolade fermante. `HighCPointerAddresses.ImmutableSlotLoadsConvertTheirAddressOnce` convertit une seule fois l’adresse d’un emplacement GOT en lecture seule en entier.

`HighValueForward.EveryLeafMustDefineTheReturnedWord` vérifie qu’une valeur héritée a encore besoin de la jointure lorsqu’une feuille ne définit pas le mot. `ReturnContracts.OnlyTheImageEntryNamedByTheCortexMResetVectorIsVoid` vérifie que seule l’entrée d’image nommée par un vecteur de réinitialisation Cortex-M validé est void. `ReturnContracts.ClearingCallUsedRegistersIsNotAnIntegerResult` vérifie qu’un effacement complet des registres utilisés par l’appelant x86-64 n’est pas un résultat entier. `MIPSScalarCalls.LocalGOTInitialCallbackForwardsAnUntouchedArgument` vérifie qu’un rappel GOT local inscriptible transmet un argument entier intact. `LLVMCPointerAddresses.LocalMIPSGOTWordsReachTheSameMutableCallback` vérifie que LLVM C fait atteindre aux mots GOT MIPS locaux le même rappel mutable. `LLVMCValues.ZeroLengthStorageKeepsItsAddressWithoutAnElement` vérifie qu’un tableau global de longueur nulle conserve son adresse sans initialiseur d’élément. `LLVMCSourcePointers.TestTheRecordPointerBeforeReadingItsFirstMember` vérifie que LLVM C teste un pointeur d’enregistrement avant de lire son premier membre.

`HighValueForward.AnAllowedSetKeepsTheAddressOfEachTest` vérifie que des rejets imbriqués de constantes scalaires distinctes deviennent un seul switch et conservent l’adresse de chaque comparaison. `HighValueForward.ALoopGuardKeepsTheSentinelReadAfterTheNullCheck` vérifie qu’un contrôle de curseur court-circuité précède encore sa lecture sentinelle. `HighValueForward.ADirectFlagOrAnEagerOperatorIsNotACursorGuard` refuse un drapeau direct ou un opérateur bit à bit impatient comme telle garde. `HighValueForward.AFinalFlagUpdateKeepsTheSameWordOnBothEdges` vérifie qu’une fonction void peut montrer les deux bras d’une mise à jour de drapeau complémentaire. `HighControlFlowSemantics.FallthroughKeepsOneFinalOutputStore` conserve une seule copie d’un calcul de sortie partagé à une jointure de poursuite. `MIPSEntryGP.AnUnmappedDynamicLocalGOTPageNeedsStorageToo` signale un chargement prouvé d’une cellule de page GOT locale dynamique sans stockage relocalisable. `MIPSEntryGP.StaticGOTPageMustBeRebasedWhenItsCellIsRead` exige la même identité de stockage pour une cellule de page GOT statique. `X86SEHDisplay.NormalAndHandlerReloadsCanReachOnePointerTest` vérifie une comparaison commune après des rechargements indépendants sur le chemin normal et dans le gestionnaire. `LinuxKernelExecution.WaitEventChecksTaskStateAndQueueOwnership` et `LinuxI386Execution.WaitEventChecksTaskStateAndQueueOwnership` vérifient l’attente d’une condition par une tâche. `LinuxKernelExecution.WaitEventResumesOnlyRecordedCalls` et `LinuxI386Execution.WaitEventResumesOnlyRecordedCalls` rejouent un réveil d’événement et un réveil de signal, puis exigent la préparation interrompue suivante. Un `schedule` manquant, inattendu ou répété arrête l’exécution. `LinuxKernelExecution.DriverPolicyOnlyAnswersExplicitRescheduleCheck` et le test i386 correspondant ne répondent aux contrôles de réordonnancement que lorsque `need_resched` est explicitement faux.

`ARM32_DirectCalls.AJoinConsultsAnUnnamedThumbCallee` vérifie qu’un registre de retour M-profile joint peut consulter un appelé Thumb sans nom pour zéro entrée ou une seule entrée R0, et qu’une préparation explicite de R0 reste une borne inférieure lorsqu’un registre d’argument secondaire rejoint. `HighControlFlowSemantics.PositiveBoundAndUnitLatchMakeOneSignedTest` récupère un test de boucle signé à partir d’une borne positive et d’un verrou unitaire. `HighValueForward.ALoopLimitAndASampledBitKeepSeparateExits` sépare un délai d’un test d’état masqué sur un échantillon déjà capturé. `HighSourceExpressions.SeparateVoidReturnsKeepTheirInstructionSites` conserve deux retours void nus à des sites d’instruction distincts. `HighSourceExpressions.CommonTerminalCallUsesTheValueActuallyPublished` partage un appel de publication gardé sans relire l’emplacement. `MedParameterEntry.AByteCursorStartsAtOneIntactParameter` vérifie qu’un curseur d’octets parti d’un paramètre d’entrée intact peut affiner cette entrée en pointeur d’octet. `LinuxKernelExecution.GPIOTransactionsCheckLifetimeAndABI` et `LinuxI386Execution.GPIOTransactionsCheckLifetimeAndABI` confrontent des appels GPIO consommateurs ordonnés, des descripteurs vivants et une libération gérée ou non. `LinuxKernelExecution.DeviceProbeErrorsRetainErrnoAndReason` et `LinuxI386Execution.DeviceProbeErrorsRetainErrnoAndReason` conservent l’errno d’origine, la journalisation facultative de `-ENOMEM` et les raisons de sonde différée. `LinuxKernelExecution.NetworkLogsRetainTheInterfaceAndPriority` et `LinuxI386Execution.NetworkLogsRetainTheInterfaceAndPriority` conservent le pointeur d’interface d’origine, la priorité et le descripteur de débogage. `LinuxKernelExecution.DeviceTreeSharesRawCellsAcrossTypedHelpers`, `LinuxKernelExecution.DeviceTreeSharesReadOnlyStringsAcrossAPIs`, `LinuxKernelExecution.DeviceTreeBoundsOutputsAndKeepsNodesDistinct`, `LinuxI386Execution.DeviceTreeSharesRawCellsAcrossTypedHelpers`, `LinuxI386Execution.DeviceTreeSharesReadOnlyStringsAcrossAPIs`, `LinuxI386Execution.DeviceTreeBoundsOutputsAndKeepsNodesDistinct` et `LinuxI386Execution.DeviceTreeRejectsWideAndErrorHandles` vérifient l’ABI de l’arbre de périphériques, y compris les largeurs de pile et de pointeur i386.

Les tests de l’inspecteur d’objets `test_unreal_prefix_evidence_is_shared_and_read_only` et `test_unreal_manifest_preserves_declared_version` confrontent le préfixe de sérialisation Unreal, la déclaration de manifeste et le rapport en lecture seule. `HighSourceExpressions.AGuardedCursorKeepsTheFinalStoreOnZeroTrips` conserve le stockage terminateur final même à zéro tour. `LLVMCSourcePointers.AddressArithmeticCanWrapBeforeTheNullTest` vérifie qu’une addition d’adresse avant le test de pointeur nul peut reboucler sans lire l’enregistrement. `NeverDArm64LinuxGKI` vérifie la récupération d’image arm64 avec ou sans stub EFI. `--list-dtbs` liste les entrées d’arbre de base et d’overlay avant d’appliquer les overlays.

`MedParameterEntry.AStackArgumentCanAdvanceInItsIncomingSlot` vérifie qu’un argument de pile peut avancer dans son propre emplacement d’entrée. `MedParameterEntry.AWordReadBackThroughAnIntegerUpdateHasOneElementType` vérifie qu’un mot relu via une mise à jour entière n’a qu’un type d’élément. `FastPrototype.KernelStatusNeedsIndependentResultsAndFourBytes` exige des résultats indépendants et une largeur de quatre octets pour reconnaître un statut noyau. `MedConstantPropagation.FixedMIPSAccessRebasesOnlyTheMemoryOperand` ne relocalise que l’opérande mémoire d’un accès MIPS fixe. `MIPSEntryGP.ALocalPageRetainsTheWritableWordAndItsStorage` conserve le mot GOT inscriptible et son stockage. `LinuxI386Execution.FSImportsPersistAcrossNestedCalls` vérifie les importations FS à travers les appels imbriqués. `UnicornI386.SavedFSBaseRetainsAll32Bits` conserve les 32 bits de la base FS. `I386CallContract.ARegisterCanReloadItsCallTargetAboveTheArguments` recharge la cible d’appel au-dessus des arguments. `X86SEHDisplay.ALeafCanKeepThePointerItReadBeforeReplacingIt` conserve le pointeur lu avant remplacement. `X86SEHDisplay.AWrapperCallsOnlyTheCallbackGivenAtThisSite` n’appelle que le rappel donné à cet endroit. `CSourcePresentation.Win32PrintfConsumesBothWordsBeforeTheNextArgument` consomme les deux mots de printf avant l’argument suivant. `SEHSourceRuns.AnAlignedFilterSeesTheSlotAtTheFaultingLoad` exécute le filtre aligné sur Win32. `test_matching_a_package_counts_missing_and_ambiguous_files_without_loading_modules` prévisualise l’index d’un paquet de modules. `test_raw_dtb_block_padding_is_outside_the_last_tree` place le remplissage de bloc DTB brut hors du dernier arbre. `test_kernel_and_properties_share_the_package_budget` fait partager au noyau et à l’arbre de périphériques le budget de l’archive. `test_stack_offset_names_use_the_displayed_frame_slots` nomme les locaux d’après les emplacements de cadre affichés.

`ARM32_DirectCalls.ALoopTestCarriesThePreviousCallsClobber` vérifie qu’un test de boucle peut porter l’écrasement R1 de l’appel précédent jusqu’à la préparation de R0. `FastPrototype.AReadAfterACallRespectsTheRenderedVoidReturn` exige qu’une lecture après l’appel respecte le retour void rendu. `HighFrameStoreForwarding.RetainsTheHomeOfSuccessiveInPlaceUpdates` conserve l’emplacement de cadre des mises à jour successives sur place. `HighControlFlowSemantics.OnlyOneLatchArmRetriesTheHeader` conserve l’en-tête de boucle lorsqu’un seul bras réessaie. `HighControlFlowSemantics.UpdatedResultKeepsItsSharedReload` laisse le rechargement partagé à la jointure. `HighValueForward.AGuardedRetryCallsOnlyForPresentCells` n’appelle la reprise gardée que pour les cellules présentes. `HighValueForward.ALogicalDiamondMaterializesOneTruthValue` matérialise une seule valeur de vérité à partir de constantes complémentaires. `MIPSSourceFrame.AShortLoadReadsTheStartOfTheStoredWord` lit un chargement court depuis le début de l’octet du mot stocké. `I386CallContract.AFormatArgumentCanBeReloadedFromAnAdjacentLocal` recharge un argument de format depuis un local adjacent. `CSourcePresentation.WindowsPrintfCanAlsoPrintTheFormatAddress` imprime à la fois le littéral de format et l’adresse du tableau complet. `LinuxI386Execution.DriverRegistrationSerialDriverLifetime` et `LinuxI386Execution.DriverRegistrationUSBSerialArray` vérifient l’enregistrement TTY série et USB série i386. `test_request_names_prefer_real_modules_and_verify_alias_only_selections` préfère les vrais noms de modules. `test_i386_tty_preparation_checks_guest_width_and_ordered_records` prépare le TTY i386 selon la largeur invitée.

`MedParameterEntry.AnIndexedByteScanCanStartAtASpilledParameter` vérifie qu’un balayage d’octets indexé peut commencer à un paramètre déversé. `HighControlFlowSemantics.CountdownRetriesDoNotConsumeAnItem` laisse les reprises du compte à rebours hors du bord de consommation. `HighValueForward.AZeroTestSelectsTheIntegerLiteralAtTheJoin` choisit le littéral entier au joint par un test de zéro. `RegistrationInstructionRange.AFilterCanFollowAnIndependentCallee` permet à un filtre de suivre un appelé indépendant. `MIPSN32Calls.PointerSpillsPreserveTheIncomingLinkAcrossCalls` confronte le diagnostic de `tryConvert` lorsque la preuve échoue. `MIPSSourceReturnTargets.PrivateSpillNeedsEveryCalleesStackBoundary` vérifie qu’une feuille qui ne fait que réserver de l’espace respecte encore les bornes de pile. `LinuxKernelExecution.ClockTransactionsCheckReferencesAndABI` et `LinuxI386Execution.ClockTransactionsCheckReferencesAndABI` rejouent les appels consommateurs d’horloge. `TTYBaudTests.test_requires_a_backend_and_the_kernel_encoder` exige un backend et l’encodeur du noyau pour `--tty-baud`. `test_documented_clock_enable_failure_releases_preparation` libère la référence de préparation après l’échec de `clk_enable`. `test_clock_observations_match_lifetime_and_guest_word_size` confronte la durée de vie et la largeur de mot invitée.

`HighControlFlowSemantics.MixedTerminationIsLocalToTheProvenCall` limite la preuve de terminaison à l’appel prouvé. `HighControlFlowSemantics.ReturnCopiesCanEndAtTheirRegisterPhi` permet aux copies de retour de s’arrêter à leur PHI de registre. `HighControlFlowSemantics.ACheckedSentinelInitializesTheResult` initialise le résultat avec une sentinelle vérifiée. `HighValueForward.AFailedGuardAndAnEmptyRangeKeepTheResultZero` conserve le résultat à zéro après une garde échouée et une plage vide. `HighValueForward.AGuardedStatusReadOnlyCallsOnTheFailurePath` n’appelle la lecture de statut gardée que sur le chemin d’échec. `FastPrototype.PointerResultNeedsTheReturnedAddressAndAFullWrite` exige l’adresse renvoyée et une écriture complète pour reconnaître un résultat pointeur. `X86SEHDisplay.ASecondCallbackCanRestoreTheInitialTarget` distingue la cible initiale que le second rappel peut restaurer. `HighCIntegerWidths.SignedWordArithmeticNeedsOnlyIntegerTypes` exige que l’arithmétique de mot signé n’utilise que des types entiers. `MIPSScalarCalls.DirectTailAtAnotherEntryKeepsThePhysicalLink` conserve le lien physique pour une queue directe à une autre entrée. `LinuxFileNamespace.FallocateTracksReservedPagesSeparatelyFromData` suit les pages réservées séparément des données. `AndroidPoll.FallocateUsesBothBionicAliases` utilise les deux alias Bionic. `LinuxKernelExecution.RegulatorConsumersTrackOwnershipAndRanges` et `LinuxI386Execution.RegulatorConsumersTrackOwnershipAndRanges` suivent la propriété et les plages d’un consommateur d’alimentation. `LinuxKernelExecution.RegulatorBulkChecksSupplyArrayAndLifetime` et `LinuxI386Execution.RegulatorBulkChecksSupplyArrayAndLifetime` vérifient le tableau et la durée de vie d’une alimentation groupée. `test_documented_regulator_failure_keeps_the_group_disabled` laisse le groupe désactivé après un échec d’activation.

`HighValueForward.AFinalCallCannotFollowAProvedStop` empêche un appel final de suivre un arrêt prouvé. `HighValueForward.EachCheckedCallCanFinishItsOwnCleanup` laisse chaque appel vérifié terminer son propre nettoyage. `HighValueForward.AStoreAndItsChangeFlagShareTheGuard` fait partager la garde au stockage et à l’indicateur de changement. `HighValueForward.ProtectedResultsKeepTheTestAfterEveryLastValue` conserve le test protégé après chaque dernière valeur. `HighValueForward.AFinalRetryReturnsItsChosenWord` renvoie le mot choisi depuis la reprise finale. `LinuxKernelExecution.BufferedFirmwareKeepsCallerOwnership` et `LinuxI386Execution.BufferedFirmwareKeepsCallerOwnership` conservent la propriété appelante du firmware en tampon. `LinuxKernelExecution.FirmwareCallbacksResumeTheCorrectGate` et `LinuxI386Execution.FirmwareCallbacksResumeTheCorrectGate` reprennent le rappel de firmware à la bonne porte. `test_firmware_reads_only_selected_files_and_slices` ne lit que les fichiers et tranches choisis. `test_firmware_file_is_embedded_before_guest_execution` intègre le fichier de firmware avant l’exécution invitée. `NeverDGameBoyAdvanceTests` et `GameBoyAdvancePipeline` vérifient la reconnaissance de cartouche et les échanges ARM/Thumb. `ObjectInspector.CartridgeHeaderUsesTheActualResetTarget` utilise la cible de reset réelle. `ObjectInspector.UnrealImportSymbolEvidenceIsRowEvidence` et `ObjectInspector.UnrealExportSymbolEvidenceIsRowEvidence` laissent la preuve de symbole Unreal sur la ligne.

`LinuxKernelExecution.ResetControlsCheckSharedCountsAndGetterABIs` et `LinuxI386Execution.ResetControlsCheckSharedCountsAndGetterABIs` vérifient les comptes partagés et l’ABI d’acquisition des contrôles de reset. `HighSourceExpressions.FirstTripEstablishesTheLastValue` récupère la première affectation d’une valeur portée par la boucle lorsque un index nul prouve que la première sortie est inaccessible. `FastAArch64.OnlyAVerifiedKernelWarningResumesInsideItsFunction` ne reprend qu’à un avertissement noyau vérifié.

`AHandlerForwardsTheSamePairAsTheProtectedCall` vérifie la jointure Win32 avec des entrées PHI inversées. `SEHSourceRuns.AdjustingTheResultKeepsTheArgumentsOfTheCallback` s’exécute sous Win32 et Win64 aux trois niveaux d’optimisation. `AForwardedPairReturnsBothWordsAcrossAnIndirectCall`, `AForwardedPairKeepsAlignedActivationsSeparate` et `AForwardedPairCanUseReservedOutgoingWords` vérifient l’ordre des arguments, les activations alignées et les mots sortants réservés d’une paire transmise. `LinuxFileNamespace.PathHandlesRespectTheLookupAndFlagContracts` et `LinuxFileNamespace.PathHandlesCannotBecomeDataDescriptors` vérifient la recherche, les drapeaux et le refus des opérations de données des descripteurs de chemin. `LinuxPIDFDProcess.PathDescriptorsRetainNamesAndSkipDataOperations` conserve les noms de chemin et saute les opérations de données. `AndroidPoll.PathDescriptorsUseBionicOpenAndOpenAtAliases` utilise les alias Bionic open et openat.

`HighSourceExpressions.ClonedLiteralKeepsTheOriginalReturn`, `HighSourceExpressions.TheEarlyReleaseReturnsOnItsOwnEdge` et `HighSourceExpressions.AGuardedActionSharesItsLiteralExit` vérifient la sortie littérale, la libération anticipée et l’action gardée. `HighSourceExpressions.AGuardedSentinelTestsTheWordJustRead` conserve la première et la dernière lecture d’un parcours sentinelle. `ReturnContracts.ATailCanForwardAnOmittedStackCheck` permet à un transfert de queue direct de rendre un contrôle de pile omis. `FastPrototype.KernelCheckedStatusSurvivesAnUnusedCall` conserve un résultat de statut noyau arm64 inutilisé. `GameBoyAdvance.MultibootRequiresTheRamPlacement` exige de placer un programme multiboot en RAM de travail. `GameBoyAdvance.CartridgeIOCanOverrideTheROMBytes` et `FastARM.CartridgeDataPortIsNotAnImmutableNumber` gardent dynamiques les lectures GPIO de cartouche. `CSourcePresentation.RelocatedSlotsShareAnUnnamedWritableArray` et `SEHSourceRuns.ACallbackWritesThroughARelocatedTable` vérifient les données PE inscriptibles atteintes seulement par une table de pointeurs relogée. `LinuxFileNamespace.CreationQuerySurvivesNameLossAndDescriptorReuse`, `LinuxPIDFDProcess.CreationQueryTracksWhichOpenCreatedTheFile` et `AndroidPoll.CreationQueryFollowsTheSelectedKernel` vérifient `F_CREATED_QUERY`. `LinuxFileNamespace.OrdinaryOpenFlagsCheckOnlyTheLastSymlink`, `LinuxPIDFDProcess.OrdinaryOpenFlagsPreserveLookupErrors` et `AndroidPoll.OrdinaryOpenFlagsKeepBionicErrnoAndStatus` vérifient les drapeaux d’ouverture ordinaire.

`HighCIntegerWidths.ADeadFetchStillAddsExactlyOnce` exécute encore le fetch-add exactement une fois lorsque l’ancienne valeur est jetée. `ReturnContracts.AnImportedTailDefinesOnlyItsDeclaredResult` laisse un transfert de queue importé ne définir que son résultat déclaré. `SysVCallContract.AProbedStackStillHasARegisterSaveArea` conserve la zone de sauvegarde des registres après une sonde de pile. `HighSourceExpressions.ExclusiveFinalizersReturnTheirOwnCall` laisse les chemins de finalisation exclusifs renvoyer leur propre appel. `FastPrototype.RecordMemberAccessDoesNotRetypeTheReceiver` ne retype pas le récepteur à cause d’un accès de membre. `LLVMCSourcePointers.ConstantPointerStorageKeepsWritableTargets` et `LLVMCSourcePointers.ConstantObjectAddressesCrossOpaquePointerUses` vérifient les qualificatifs de pointeur LLVM C. `FastARM.DeviceReadsAndWritesAreSeparateStatements` et `GameBoyAdvance.DeviceMemoryRequiresAPlatformAndAnOverlappingByte` gardent observables les accès périphériques GBA. `LinuxFileNamespace.MemFDRequiresPositiveBoundedReservations`, `LinuxFileNamespace.MemFDNamesAreBoundedDisplaysAndNeverPaths`, `LinuxFileNamespace.MemFDWritesTouchTimesBeforeCheckingSeals`, `LinuxFileNamespace.MemFDSealsCoverVectorsAndPartialPages`, `LinuxPIDFDProcess.MemFDSealsAndAllocationFollowTheGuestPage` et `AndroidPoll.MemFDUsesRawAndVariadicSyscallRoutes` vérifient les fichiers mémoire anonymes. `LinuxKernelExecution.RuntimePMReadsInlineUpdatesAndCommitsTogether` et `LinuxI386Execution.RuntimePMReadsInlineUpdatesAndCommitsTogether` rejouent la gestion d’énergie d’exécution.

`LinuxFileNamespace.OpenAt2ChecksSizedArgumentsBeforeNames`, `LinuxFileNamespace.OpenAt2WalksCatalogueLinksWithinTheSelectedRoot`, `LinuxPIDFDProcess.OpenAt2UsesTheGuestRootAndStrictArguments` et `AndroidPoll.OpenAt2SharesRawAndBionicSyscallResolution` vérifient `openat2`. `FastARM.OnlyARM7RotatesTheAlignedWord` et `GameBoyAdvancePipeline.MemoryProfileFollowsTheSelectedImage` vérifient les transferts non alignés ARM7TDMI. `FastX86Vector.ConcurrentPagesKeepTheirOwnVectorWidths` laisse les pages concurrentes garder leurs propres largeurs vectorielles. `LLVMCSourcePointers.CallsTakeAnAddressInAQualifiedRecord` laisse un appel prendre une adresse dans un enregistrement qualifié.

`FastARM.SignedHalfwordUsesOneByteAtAnOddAddress` laisse l’ARM7TDMI ne lire qu’un octet signé à une adresse impaire. `FastARM.AVariableLaneKeepsEachDeviceRead` laisse une voie variable conserver chaque lecture de périphérique. `MedParameterEntry.ANullTestNeitherProvesNorConflictsWithAForwardedObject` laisse un test de nullité ni prouver ni contredire un objet transmis.

`test_plain_cartridge` vérifie que le point d’entrée léger traite lui-même une cartouche valide. `test_cartridge_rotated_function_pointer`, `GameBoyAdvancePipeline.LiteralRangeCoversOnlyTheBusBytes` et `GameBoyAdvancePipeline.ExchangeUsesTheRotatedWordOfTheBusRead` vérifient les branchements via des littéraux pivotés. `SysVCallContract.TheMessageAndItsSubstitutionHaveSeparateEvidence` vérifie séparément les preuves du message et de sa substitution. `LocalTypesDebugContext.PointerFieldsKeepOnlyImmediatePointeeQualifiers` et `LLVMCSourcePointers.HighCCapturesAQualifiedMemberAcrossACall` vérifient les champs pointeurs qualifiés.
