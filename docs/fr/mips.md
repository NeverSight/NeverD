**Langues** : [English](../mips.md) | [简体中文](../zh-CN/mips.md) | [繁體中文](../zh-TW/mips.md) | [日本語](../ja/mips.md) | [한국어](../ko/mips.md) | [Français](mips.md) | [Deutsch](../de/mips.md) | [Español](../es/mips.md) | [Italiano](../it/mips.md) | [Русский](../ru/mips.md) | [العربية](../ar/mips.md)

[← Index de la documentation](README.md)

# Analyse MIPS

> Cette page résume le [guide anglais](../mips.md). Elle conserve le périmètre, les commandes et les limites de prise en charge ; les preuves d’exécution révision par révision, les nombres d’exécutions et les reçus restent dans le guide anglais.

Le chemin d’analyse MIPS expérimental cible les programmes ELF liés contenant des instructions MIPS32/o32 et MIPS64/n32 ou n64 classiques, dans les deux ordres d’octets. Les profils couvrent :

- les instructions entières classiques des Releases 1, 2, 3 et 5, les instructions flottantes scalaires FR=0/FR=1 et les instructions paired-single FR=1 ;
- les instructions entières et flottantes FR=1 de la Release 6, en classique comme en microMIPS ;
- les profils microMIPS pré-R6 : flottant scalaire/paired-single et entier ;
- MIPS16e32 et MIPS16e2, ainsi que MSA en Release 5/o32 et n64 ;
- MIPS IV/V n32/n64 classiques, qui admettent la tranche entière et flottante implémentée, avec des contrôles d’instructions propres à chaque version.

Le profil ELF sélectionné détermine la largeur des registres, l’ordre des octets, la disposition de la pile et le triplet cible LLVM. MIPS64 et AArch64 sont des jeux d’instructions différents.

Les dispositions de champs de bits DWARF 2/3 utilisent l’ordre des octets de la cible lors de la conversion des décalages à l’intérieur d’une unité de stockage. Pour les objets ELF n32 non liés, la construction LLVM depuis les sources et le SDK r8 lisent les décalages des chaînes de débogage dans les addends de relocation explicites. Avec r7, liez d’abord l’objet.

## Sortie LLVM native

`neverd_lift_to_obj` transmet le profil ELF chargé au backend Mips de LLVM NeverSight. `neverd_roundtrip_obj` renvoie un objet ELF relogeable, et sa liste de fonctions signale les symboles de fonction définis avec leur taille ELF. Utilisez l’éditeur de liens de la cible pour placer les sections et résoudre les relocations.

| ABI d’entrée | Registres et pointeurs | Sortie native |
| --- | --- | --- |
| o32 | Pointeurs 32 bits et quatre mots d’argument, y compris en MIPS III avec des GPR 64 bits | ELF32, les deux ordres d’octets |
| n32 | GPR 64 bits avec pointeurs 32 bits | ELF32 avec `EF_MIPS_ABI2`, les deux ordres d’octets |
| n64 | GPR et pointeurs 64 bits | ELF64, les deux ordres d’octets |

Pour MIPS32 et MIPS64 classiques scalaires, l’en-tête ELF identifie la Release 1. En classique comme en microMIPS, les Releases 3 et 5 partagent les indicateurs d’en-tête de la Release 2 et tirent leur révision d’ISA de `.MIPS.abiflags`. Un enregistrement microMIPS scalaire porte le bit ASE microMIPS ; sans cet enregistrement, le chargeur admet le sous-ensemble de la Release 2. MIPS32 Release 1/o32 admet aussi MIPS16e avec des NaN legacy, et l’en-tête ELF et tout enregistrement ABI doivent s’accorder sur la capacité MIPS16. La Release 1 utilise ses propres encodages d’instructions en désassemblage et en lifting : l’encodage attribué plus tard à EHB joue le rôle de SSNOP, et ROTR exige la Release 2 ou une extension SmartMIPS identifiée séparément.

Le backend sélectionne l’ISA ou la Release historique, l’ABI à virgule flottante et l’adressage indépendant de la position à partir de l’entrée. Des attributs de fonction peuvent choisir l’encodage classique, MIPS16 ou microMIPS ; un remplacement au niveau de la fonction qui modifie l’ISA d’entrée ou la convention d’appel produit un diagnostic. Les symboles de fonctions compressées portent leur mode d’instruction afin qu’un éditeur de liens natif puisse construire des pointeurs appelables. Les appels de Release 6 utilisent une adresse balisée lorsqu’ils basculent entre fonctions classiques et microMIPS, et lorsque le mode d’un appelé est résolu à l’édition de liens, LLD fournit le thunk de changement de mode.

Le fork LLVM de NeverSight est distribué sous forme de révisions numérotées du SDK, et la révision choisie borne ce que la sortie native sait faire :

| SDK | Sortie native ajoutée |
| --- | --- |
| r7 | Profils classiques avec ABI qualifiée uniquement |
| r8 | MIPS III/o32, MIPS V, MIPS16 et microMIPS o32, plus la sortie à adresse fixe |
| r9 | Corps microMIPS64 scalaires pour les Releases 2, 3 et 5 dans les deux ordres d’octets ; n32 conserve des pointeurs ELF32 et n64 des pointeurs ELF64 |
| r10 | Sortie objet et à adresse fixe microMIPS64 scalaire de la Release 6 pour ces ABI et ces ordres d’octets |
| r11–r13 | Ordre des registres de `ALIGN` en microMIPS R6, `jrc16 $ra` encodé en `0x47e3` et `bc` pour les branchements inconditionnels locaux (un SDK plus ancien signale un diagnostic pour la génération de code microMIPS R6) ; appels directs entre MIPS classique et MIPS16 avec le tag d’ISA conservé sur les pointeurs de fonction ; appels PIC MIPS16, adaptateurs hard-float, accès small-data et TLS statiques |
| r14–r19 | Branchements MIPS16 étendus avec `R_MIPS16_PC16_S1` résolu par LLD ; chargements MIPS16 depuis le pool de constantes ; texte MIPS16 écrit par `-save-temps=obj` ; assembleur C indépendant de la position enregistré pour MIPS16 et microMIPS R6 ; alias de comparaison à zéro retardés et macros de branchement rejetés en microMIPS R6 |
| r20–r23 | Plages de call-sites d’exception et landing pads pour MIPS16 et microMIPS ; recherche DWARF de l’adresse de retour qui conserve le bit d’ISA ; chargements étroits et transferts de mots de registres flottants 64 bits pour microMIPS ; le lecteur ELF prend la largeur des registres flottants dans les indicateurs d’ABI MIPS |
| r24 | Reprend la correction de génération de code x86 pour les chargements partiels et la correction du délai d’expiration des processus enfants sous Windows ; les sources de la cible MIPS sont identiques à celles de r23 |
| r25 | Le bitcode n32 se lie en ELF32 sous Linux et en bare metal ; retours de doubles mots o32 GP64 ; indicateurs d’ISA et d’ABI flottante combinés entre les membres d’archive (natif, Full LTO et ThinLTO) ; adaptateurs à virgule flottante pour les appels entre fonctions classiques et MIPS16 dans l’éditeur de liens o32 |
| r26 | L’assembleur et LLD prennent en charge les relocalisations TLS des modèles general-dynamic et local-dynamic dans les bibliothèques partagées MIPS16 o32, dans les deux ordres d’octets. |

Le fork émet aussi du code et des données à adresse fixe via `addPassesToEmitBinaryRewrite`. Il signale les plages de fonctions à leurs adresses physiques en octets et balise les pointeurs vers les fonctions compressées. Les contrôles natifs couvrent les adresses n64 au-delà de 4 GiB. Les appels directs vérifient l’alignement et la région de saut sélectionnée par PC+4, échanges de mode compris. L’émission à adresse fixe signale les sauts qui nécessitent un veneer et les références qui exigent un état GOT, GP ou TLS détenu par l’éditeur de liens. Pour un exécutable construit à partir d’objets relogeables disponibles, `neverd patch --relink` utilise LLD pour résoudre à nouveau le programme. Voir la [réédition de liens](#relinking-a-mips-elf-executable).

<a id="relinking-a-static-mips-elf"></a>
<a id="relinking-a-mips-elf-executable"></a>

### Réédition de liens d’un exécutable ou d’une bibliothèque partagée ELF MIPS

`neverd patch --relink` prend un exécutable ou une bibliothèque partagée liés, les objets et bibliothèques MIPS d’origine dans l’ordre d’édition de liens, un objet reconstruit et le script LLD d’origine. Il commence par reproduire l’ELF d’entrée octet pour octet. Il substitue ensuite l’objet reconstruit à la même position et lie le programme complet. L’objet d’origine et l’objet reconstruit doivent chacun définir la fonction globale nommée avec une taille de symbole ELF non nulle ; conservez donc la table des symboles dans l’ELF lié. La sortie hérite des permissions de l’ELF d’entrée ouvert.

```json
{
  "objects": ["start.o", "calc.o"],
  "original": "calc.o",
  "replacement": "updated.o",
  "function": "calc",
  "layout": "base.ld",
  "sectionLayout": "section.ld",
  "section": ".calc.update"
}
```

```sh
neverd patch app --relink=build.json --linker-path=/path/to/ld.lld --mode=section -o app.section
neverd patch app --relink=build.json --linker-path=/path/to/ld.lld --mode=inplace -o app.inplace
```

- **Manifeste.** Les chemins sont relatifs au manifeste. Fournissez des scripts d’édition de liens autonomes. Si l’édition de liens d’origine utilisait `--emit-relocs` de LLD, définissez `"emitRelocs": true` pour que les deux éditions de liens conservent les enregistrements de relocation statiques. Si elle utilisait `--gc-sections`, définissez `"gcSections": true` ; les deux éditions de liens écartent alors les sections d’entrée non référencées et respectent `KEEP()` dans la disposition correspondante. Les deux options valent `false` par défaut et peuvent se combiner. Écrivez les sélecteurs propres à un fichier avec le même chemin relatif que l’argument objet, par exemple `"../objects/unit.o"(.text.calc)` ; un sélecteur tel que `*(.text.calc)` correspond à cette section dans n’importe quel objet.
- **Mode `section`.** `sectionLayout` doit placer la fonction dans la section de sortie exécutable nommée, sur une plage disjointe de sa plage d’origine. La fonction peut grandir, et LLD résout les appelants.
- **Mode `inplace`.** La disposition d’origine est réutilisée, et `sectionLayout` et `section` sont facultatifs. La fonction doit tenir dans sa plage d’origine, à la même adresse virtuelle et au même décalage de fichier. Le point d’entrée du programme, les segments de chargement et tous les octets chargés hors de cette plage doivent correspondre à l’original.
- **Publication.** Les deux modes vérifient l’ABI cible et publient l’exécutable de façon atomique. L’adresse d’entrée de chaque ELF doit pointer vers des octets présents dans le fichier, dans un segment `PT_LOAD` avec `PF_X`, et le bit zéro sélectionne le mode d’ISA d’entrée.
- **Édition de liens d’origine.** Liez l’original avec le même pilote LLD, le même ordre des objets et la même disposition, par exemple `ld.lld -static -T base.ld -o app start.o calc.o`. Pour un exécutable statique indépendant de la position (PIE), utilisez `ld.lld -static -pie --no-dynamic-linker -T base.ld -o app start.o calc.o` ; NeverD reconnaît un exécutable `ET_DYN` avec `DF_1_PIE`, sans interpréteur ni dépendance à des bibliothèques partagées, et le manifeste est le même que pour un exécutable à adresse fixe. Dans un PIE, `inplace` conserve l’adresse de la fonction relative à la base de l’image.
- **Programmes dynamiques et bibliothèques partagées.** Pour un exécutable lié dynamiquement, listez dans `objects` les bibliothèques partagées MIPS d’origine à leurs positions d’édition de liens ; l’ELF d’origine fournit le chemin de l’interpréteur, le mode à adresse fixe ou PIE, le chemin de recherche à l’exécution et les indicateurs de liaison immédiate ou d’origine. Pour une bibliothèque partagée, définissez `"shared": true` et fournissez sa disposition d’édition de liens d’origine, ses entrées d’édition de liens ordonnées et l’objet de fonction reconstruit. LLD reproduit la bibliothèque avec `-shared` et son SONAME enregistré, et NeverD compare les symboles dynamiques publics, leurs versions, leurs liaisons et leurs tailles de données, ainsi que les définitions de versions et leurs parents.
- **Archives et LTO.** Listez chaque bibliothèque statique ordinaire dans `objects` à sa position d’origine, par exemple `["crt.o", "app.o", "calc.o", "libc.a"]`. Les deux invocations de LLD utilisent la même archive et en sélectionnent les membres selon les besoins. Les archives thin renvoient à des membres externes ; fournissez donc une archive ordinaire lors de l’édition de liens d’origine. Une archive ordinaire peut contenir ensemble des objets MIPS natifs, du bitcode Clang Full LTO et du bitcode ThinLTO. Lorsque la fonction sélectionnée utilise elle-même Full LTO ou ThinLTO, exécutez `ld.lld -r -o calc.o calc.bc` du fork pendant la construction d’origine, conservez cet objet ELF relogeable et générez le remplaçant de la même façon. L’éditeur de liens vérifie la convention d’appel flottante de chaque membre d’archive sélectionné ; si un appelant hard-float et un appelé soft-float ne s’accordent pas sur la manière de passer un `double`, les deux modes conservent la sortie précédente et signalent le conflit d’ABI.
- **Mise à niveau de LLD.** Passez `--original-linker-path=/path/to/old/ld.lld` en plus de `--linker-path=/path/to/new/ld.lld`. Le premier pilote doit reproduire l’intégralité du fichier d’origine, y compris la version de l’éditeur de liens enregistrée dans `.comment` ; le second doit produire un ELF neuf. S’il se termine avec succès sans en écrire, les deux modes signalent une erreur et préservent toute sortie précédente. Par défaut, les deux éditions de liens utilisent `--linker-path`, dont la valeur par défaut est `ld.lld`. Les chemins d’éditeur de liens relatifs et les entrées relatives de `PATH` sont résolus depuis le répertoire où vous invoquez NeverD.
- **Taille de page Linux.** Définissez `"linuxPageSize": 65536` pour exiger une disposition en pages de 64 KiB ; ce champ facultatif accepte 4096, 8192, 16384, 32768 et 65536. Les deux modes vérifient l’ELF d’origine et l’ELF reconstruit avant publication : la table complète des en-têtes de programme doit tenir dans une seule page cible, les mappages adossés au fichier doivent avoir des décalages de fichier et des décalages virtuels congrus, et les pages de chargement occupées doivent être en ordre croissant et disjointes, queues remplies de zéros comprises. Une disposition en conflit signale la taille de page cible et l’adresse du segment. Lisez la taille de page du noyau de déploiement avec `getconf PAGESIZE` ou `getauxval(AT_PAGESZ)`.
- **Espace de `.comment`.** Une chaîne de producteur LLD plus courte peut réduire `.comment` et déplacer la table des sections ; si le premier segment de chargement inclut l’en-tête ELF, cela modifie `e_shoff` même lorsque la fonction est le seul code modifié. Pour une mise à jour `inplace`, la carte d’édition de liens d’origine donne la position et la taille à réserver pour `.comment`. Cette disposition o32 réserve la section d’origine de 267 octets après `.mdebug.abi32` :

```ld
SECTIONS { .comment 0 : { *(.comment) . = MAX(., 267); } }
INSERT AFTER .mdebug.abi32;
```

L’éditeur de liens d’origine doit toujours reproduire l’intégralité de l’ELF d’entrée avec cette disposition. Le nouvel éditeur de liens conserve sa propre chaîne de producteur, et une chaîne plus longue peut encore déplacer la table des sections et faire échouer le contrôle `inplace`.

La matrice de qualification exécute chaque ligne dans les deux ordres d’octets, avec le programme d’origine et les deux modes. Ses fixtures de point d’entrée utilisent `_start` comme alias global de la fonction sélectionnée pour la réédition de liens : le chargeur démarre à cette fonction en mode classique et microMIPS pour les trois ABI, et en mode MIPS16 pour o32. Les lignes o32 par release s’exécutent sur les profils d’ISA MIPS32 et MIPS64 ; le fork marque un exécutable MIPS64/o32 avec `EF_MIPS_32BITMODE`, ELF32 et l’ABI o32, et `neverd identify` indique le profil ELF.

| Jeu d’instructions | ABI | Points d’entrée |
| --- | --- | --- |
| MIPS I, II | o32 | Classique |
| MIPS III, IV, V | o32, n32, n64 | Classique |
| MIPS32/64 R1, R2, R3, R5, R6 | o32, n32, n64 | Classique |
| microMIPS R2, R3, R5, R6 | o32, n32, n64 | Classique et microMIPS balisé |
| MIPS16 R2 | o32 | Classique et MIPS16 balisé |

Ces lignes qualifient la réédition de liens statique. Le lifting des instructions MIPS64/o32 prend actuellement en charge le MIPS III historique classique.

Pour construire les outils à partir du checkout du fork épinglé de NeverD, exécutez

```sh
git submodule update --init third_party/llvm-project
cmake -S third_party/llvm-project/llvm -B build-mips-tools -G Ninja \
  -DCMAKE_BUILD_TYPE=Release '-DLLVM_ENABLE_PROJECTS=clang;lld' \
  -DLLVM_TARGETS_TO_BUILD=Mips -DLLVM_ENABLE_RTTI=ON
cmake --build build-mips-tools --target clang llc llvm-mc llvm-ar lld
```

Utilisez `build-mips-tools/bin/ld.lld` comme éditeur de liens et passez `--clang build-mips-tools/bin/clang` pour inclure les cas de convention d’appel C. Exécutez `python3 scripts/check_mips_elf_relink.py qualify --help` pour obtenir tous les chemins d’outils, puis `python3 scripts/check_mips_elf_relink.py execute --root products` sous Linux avec QEMU en mode utilisateur et pyelftools.

## Limites de l’implémentation

- L’identification et le chargement ELF partagent les contrôles de classe, d’ISA, d’ABI et d’encodage. Les tables dynamiques sans sections, les suffixes GOT globaux MIPS et les veneers PLT standard conservent l’identité des symboles, et les pointeurs de données et les enregistrements de trame DWARF utilisent l’ordre des octets de la cible. Les tables de relocation d’exécution sont lues depuis `PT_DYNAMIC`, y compris lorsqu’une table des sections est présente. Les relocations non implémentées (dont les corrections d’exécution REL32/32/64) et les liaisons GOT d’import de données/TLS échouent explicitement.
- Pour les exécutables non PIC à adresse fixe, un enregistrement global d’informations de registres dans `.reginfo` ou `.MIPS.options` fournit le `$gp` ordinaire à l’entrée de fonction ; n32 étend par signe la valeur ELF32 dans son GPR 64 bits. Dans le code PIC et CPIC lié en o32, n32 et n64, l’entrée ordinaire peut établir GP à partir de son `$t9` entrant et d’un déplacement de l’éditeur de liens, et chaque chemin entrant, y compris les arêtes de retour de boucle, doit établir la même valeur.
- En n32, un chargement ou un stockage passant par un symbole ELF32 étendu par signe utilise l’adresse 32 bits de ce symbole lorsque le programme subit une réédition de liens ; les autres usages du registre conservent les 64 bits.
- Le désassemblage classique consomme quatre octets. Un transfert retardé et son slot forment une unité d’exécution sémantique de huit octets : le branchement lit sa condition et sa cible indirecte avant le slot, écrit son lien avant le slot et transfère après lui. Les instructions branch-likely annulent le slot sur le chemin faux, et une entrée directement dans un slot décode cette instruction de façon indépendante.
- L’arithmétique entière, les décalages/rotations, les comparaisons, les déplacements conditionnels, la multiplication HI/LO et les chargements/stockages entiers alignés ont des règles explicites dans le lifter. Les résultats MIPS64 sur un mot sont étendus par signe là où l’ISA l’exige. Les écritures dans `$zero` écartent le résultat sans écarter les effets mémoire requis.
- `LWL`/`LWR` et `LDL`/`LDR` MIPS64 conservent la plage exacte d’octets de chaque instruction et ne combinent jamais une paire en une lecture spéculative plus large. `SWL`/`SWR` partagent un contrat de stockage partiel entre les encodages classique, microMIPS et MIPS16e2, et en MIPS64 classique pré-R6 comme en microMIPS64, `SDL`/`SDR` sont également pris en charge par le lifter.
- o32 utilise `$a0`–`$a3`, une zone d’arguments de l’appelant de 16 octets et des paires de registres alignées pour les entiers 64 bits. n32 et n64 utilisent les registres 4–11 et des emplacements d’argument de huit octets. n32 sélectionne ELF32 avec ABI2 et une ISA 64 bits : ses pointeurs et le `long` C occupent quatre octets, tandis que ses registres généraux et le lien sauvegardé en occupent huit. Une reconstruction ABI typée complète n’est pas revendiquée.
- `DIV`/`DIVU` sur mot définissent HI/LO ensemble. Un diviseur nul rend inconnus les deux résultats LowIR, sans inventer d’exception arithmétique ni adopter la valeur d’un CPU particulier. Le source généré a un domaine explicitement plus étroit : **toute division conservée qui s’exécute exige un diviseur non nul**. Son contrôle de domaine à l’exécution n’est pas une exception MIPS.
- La couverture reste incomplète pour les profils MIPS I–III historiques, les formes à virgule flottante hors des tranches qualifiées, l’arithmétique à trap et les formes MSA/DSP hors des tranches ci-dessous. Les instructions non prises en charge, les slots manquants et les transferts dans un delay slot produisent des erreurs, et non des NOP de remplacement. La classification ABI générale des agrégats pour le source, la récupération arbitraire de PIC/gp, la sélection de cible sur entrée brute et la réécriture de code natif ne sont pas revendiquées. Unicorn est une référence de test, pas un backend d’exécution invité MIPS de NeverD.

## État DSP et arithmétique packée en MIPS32 classique

La tranche DSP admet les ELF MIPS32r2/o32 classiques dans les deux ordres d’octets lorsque `.MIPS.abiflags` déclare l’ASE DSP ; DSPR2 est admis lorsque les indicateurs d’ABI contiennent le bit 0x2, seul ou avec le bit DSP. Elle couvre `RDDSP`, `WRDSP`, l’arithmétique packée `ADDU.QB`, `ADDQ.PH` et `SUBQ.PH` avec leurs formes saturantes, les décalages packés, les conversions de précision, la réplication, les chargements indexés, les opérations sur accumulateurs, `CMP.PH` et `BPOSGE32`, ainsi que les 46 instructions de la révision deux. Les effets d’état sur DSPControl, comme le débordement sticky et les bits de condition, survivent à une destination `$zero`. La réutilisation du décodeur s’appuie sur les preuves de fonctionnalités de l’image courante : un encodage reconnu par Capstone sans ces preuves n’autorise pas son lifting. DSP64, le DSP/MSA compressé et le branchement compact DSP `BPOSGE32C` de la Release 6 ont des exigences d’ISA et d’ABI distinctes.

## Limites des instructions et du source microMIPS

Le chargeur accepte les ELF microMIPS r2 et r6 liés pour o32, n32 et n64 dans les deux ordres d’octets, et confronte l’en-tête ELF à toute preuve `.MIPS.abiflags` disponible. `st_other` fournit l’encodage de chaque fonction définie, et un `st_value` pair peut désigner une fonction microMIPS. Les tags d’entrée, les plages de symboles et les modes de flot de contrôle entrants doivent concorder. Les images mixtes conservent la preuve de mode locale pendant la découverte, la construction du CFG et les requêtes de flot d’instructions du SDK ; une destination inconnue n’est jamais traitée silencieusement comme du code classique. Le décodeur scalaire fait correspondre les encodages microMIPS explicites aux formes sémantiques entières existantes, et les encodages flottants microMIPS pré-R6 partagent l’owner sémantique COP1 classique. Les instructions physiques occupent deux ou quatre octets, et les valeurs de lien conservent le tag de mode de l’appelant. Les deux routes source conservent les attributs de fonction explicites qui sélectionnent ou excluent l’encodage microMIPS et MIPS16, et un retour au niveau du source doit prouver le RA entrant capturé, bit de mode compris. Les tests source visent des fonctions feuilles entières et flottantes bornées, les effets mémoire, les arguments de pile o32 et la capture des branchements/slots. La couverture complète de l’ISA microMIPS reste un travail distinct.

## Sous-ensemble entier et contrôle MIPS16e32

Les ELF MIPS32 R1 et R2 o32 liés peuvent déclarer MIPS16 dans l’en-tête et, lorsqu’il est présent, dans `.MIPS.abiflags`. Les symboles de fonction utilisent `STO_MIPS_MIPS16`, et son bit microMIPS qui le recouvre ne change pas la famille d’ISA. Des indicateurs, symboles, tags d’entrée ou plages de mode en conflit sont des erreurs, et MIPS16 et microMIPS ne peuvent pas coexister dans une même image admise. Le jeu scalaire comprend `LI`, `ADDIU`, `ADJSP`, `CMPI`, les formes logiques et de comparaison, les décalages, `MULT`/`MULTU`, `MFHI`/`MFLO`, `MOVE`, les accès mémoire ordinaires et relatifs à SP, ainsi que `SAVE`/`RESTORE`. `EXTEND` et son suffixe forment une seule instruction de quatre octets. `B`, `BEQZ`/`BNEZ`, `BTEQZ`/`BTNEZ`, `JRC` et `JALRC` n’ont pas de delay slot, et `JR`/`JALR` exigent un slot de deux octets, non étendu et qui n’est pas une instruction de contrôle. HighC et LLVMC conservent les attributs `mips16,nomicromips`.

MIPS16e2 r2/o32 exige à la fois MIPS16 (0x400) et MIPS16e2 (0x4000) dans un enregistrement d’indicateurs d’ABI explicite. Ses formes `EXTEND` de quatre octets admises sont `ADDIU` basé sur GP, `ANDI`/`ORI`/`XORI`/`LUI`, les chargements et stockages relatifs à GP, `LWL`/`LWR`/`SWL`/`SWR`, `EXT`/`INS` et les déplacements conditionnels. L’Unicorn épinglé est antérieur à e2 ; il n’est donc **pas** un oracle e2 d’origine : les encodages sont vérifiés par rapport à des octets GNU littéraux et à des attentes LowIR indépendantes, et une exécution matérielle ou e2 d’origine indépendante reste indisponible. La tranche système (`LL`/`SC`, `RDHWR`, `DI`/`EI`, `MFC0`/`MTC0`, `PAUSE`, `CACHE`/`PREF`) est qualifiée au niveau LowIR par rapport à un modèle de machine explicite, lié avec `NdOpEmulator::setMIPSReservationModel`, `MIPSSystemContext`, `MIPSCP0Platform` et `MIPSCachePlatform`. HighC, LLVM et LLVMC refusent explicitement l’abaissement natif de cette tranche à état.

## Vecteurs et registres de contrôle MSA en MIPS32 classique

Le profil MSA o32 exige un ELF MIPS32 Release 5 classique ou microMIPS, dans les deux ordres d’octets, dont `.MIPS.abiflags` déclare explicitement MSA, des registres CPR1 de 128 bits et le tag d’ABI FP64 6. Les autres révisions et les combinaisons DSP/MSA sont refusées. Le profil entier couvre les formes d’arithmétique vectorielle, de comparaison, de décalage, de manipulation de bits, de permutation et `LD`/`ST` décrites par `MIPSMSA.def`, ainsi que les formes flottantes de `MIPSMSAFloat.def`. LowIR accepte les 32 registres W, mais la qualification au niveau du source est plus étroite : chaque entrée vectorielle doit être initialisée sur chaque chemin de feuille entrant, et sans image, toutes les écritures dans `W20`..`W31` sont refusées. Le profil n64 préserve `F24` à `F31`. L’ABI vectorielle générale et la restauration des registres sauvegardés restent à faire.

## Instructions classiques de la Release 6

Les ELF MIPS32r6/o32 et MIPS64r6/n64 liés sélectionnent un décodeur entier propre à la révision. Il couvre la multiplication à trois registres, la multiplication haute, la division et le modulo, les sélections conditionnelles, les opérations de comptage des bits de tête, l’alignement de bits/octets, l’arithmétique à échelle et à immédiat supérieur, la génération d’adresses relatives au PC et les chargements, ainsi que les transferts compacts conditionnels, inconditionnels et indirects. Un diviseur nul produit un résultat imprévisible explicite. Les liens compacts sauvegardent PC+4, utilisent l’échelle d’immédiat physique et ne consomment pas de delay slot. Un transfert de contrôle placé dans le slot interdit d’un branchement compact conditionnel lève une faute en cas de passage en séquence ; le lifting d’un branchement compact conditionnel exige donc les octets de l’instruction suivante. La Release 6 prend aussi en charge le lifting de `LL`/`SC`, `LLD`/`SCD`, `LLWP`/`SCWP` et `LLDP`/`SCDP`. Les encodages HI/LO et branch-likely supprimés ne peuvent pas passer par le lifter de la Release 2 via ce profil. La génération de source écarte actuellement les effets de réservation active et d’état de carte, et l’exécution privilégiée générale et les ASE facultatifs de la Release 6 exigent une couverture supplémentaire.

## Qualification au niveau du source de la mémoire ordinaire

LowIR préserve les contrôles de chargement/stockage ordinaires et l’ordre des fautes, y compris les résultats de chargement morts et les chargements dans les delay slots. L’équivalence HighC/LLVM/LLVMC pour les accès RAM ordinaires n’est qualifiée que lorsque chaque accès d’origine est valide, dans un stockage accessible et aligné comme l’exige la cible. Cela ne couvre ni le MMIO ni la remise des fautes mémoire architecturales. Les déréférencements C ordinaires et l’élimination de code mort existante de MedIR et du compilateur peuvent supprimer un chargement inutilisé : un `LBU v0,0(a0); LI v0,1; JRC ra` sur une adresse non mappée provoque une faute dans l’original et dans LowIR, alors que le C généré peut renvoyer 1. La même limite s’applique au MIPS classique. Il s’agit d’une limite ouverte du contrat d’effets du source, et non d’un cas d’équivalence de faute réussi ; les intrinsics merge-load explicites ont leur propre contrat d’effets, testé séparément.

## Tests

Les fixtures de `unittests/lift/mips` ne contiennent aucun firmware de fournisseur. Les tests ELF construisent les octets indépendamment du chargeur, la sémantique entière s’appuie sur des attentes mathématiques et sur une référence différentielle Unicorn épinglée, et les tests de contrôle couvrent la capture des opérandes avant le slot, les liens visibles, l’annulation et les slots entrés indépendamment.

```sh
python3 scripts/build.py build-mips --target NeverDMIPSTests NeverDMIPSIntegerTests NeverDMIPSFlowTests NeverDMIPSSDKTests NeverDMIPSPipelineTests neverd --parallel 4
ctest --test-dir build-mips --build-config Release -L '^NeverDMIPS.*Tests$' --output-on-failure --parallel 4
```

Le lanceur supplémentaire `unittests/lift/mips/roundtrip.py` compile les HighC et LLVMC générés pour leurs cibles d’origine, puis compare les valeurs de retour et les effets mémoire aux originaux en assembleur dans l’Unicorn épinglé. Utilisez `roundtrip.py --encoding micro` pour les feuilles assembleur microMIPS dans les deux ordres d’octets et avec les deux backends C. Voir le [guide de test](testing.md) pour la configuration. Un test enregistré n’affirme pas qu’il a réussi sur chaque hôte.

`neverd-mips-bench micromips|micromipsel capstone|decode|lift CODE REPEATS` compare les performances physiques de Capstone et du décodeur pour microMIPS ; les profils `mips16` et `mips16el` font de même pour MIPS16.

## Workflow du firmware TP-Link

Partez du profil ELF réellement extrait plutôt que de supposer qu’un appareil est MIPS64. Le firmware officiel Archer C7 V5 US retenu pour ce travail contient 387 enfants ELF, tous en ELF32 MIPS big endian. Parmi eux, 385 déclarent MIPS32r2/o32 ; deux objets MIPS I historiques restent hors du profil initial.

L’extraction du firmware précède l’analyse d’instructions par NeverD. Cette image expose directement un système de fichiers SquashFS compressé en XZ ; tpbreak est donc inutile. Pour les formats chiffrés pris en charge, [tpbreak](https://afflicted.sh/blog/posts/tpbreak.html) peut aider à obtenir le contenu ; il ne fournit pas la sémantique des instructions MIPS et ne prouve pas qu’un firmware modifié puisse être signé.

Voir [le reçu d’analyse de l’Archer C7](../firmware/archer-c7-v5.md) pour la source officielle, les hachages, la frontière d’extraction et la cible d’analyse retenue. Les conteneurs et le mappage de firmware sont suivis séparément par [#1727](https://github.com/NeverSight/NeverD/issues/1727) ; le travail sur l’ISA relève de [#97](https://github.com/NeverSight/NeverD/issues/97).

## ISA historiques et FPU scalaire

### Ordonnancement historique MIPS I–III

Les profils ELF classiques liés MIPS I/II o32 et MIPS III o32/n32/n64 sont admis dans les deux ordres d’octets. Le catalogue de mots physiques partagé rejette les instructions introduites dans des ISA ultérieures, les alias réservés à une release et les preuves d’ABI en conflit. Les profils flottants MIPS I/II exigent des FPR 32 bits appariés, et l’ELF32 MIPS III o32 utilise des GPR 64 bits avec des pointeurs et des mots d’argument de quatre octets. Chaque instruction admise porte dans LowIR et MedIR des opérations ordonnées de début et de retrait : un branchement et son delay slot exécuté se retirent séparément, et le slot annulé d’un branch-likely ne fait pas avancer l’ordonnancement. L’exécution exige un instantané `MIPSSystemContext::Historical` lié par l’appelant, qui peut se poursuivre à travers les blocs de base, les appels et des instances d’émulateur distinctes. L’ordonnancement vérifie les délais de chargement de MIPS I, les dépendances de déplacement de coprocesseur et de condition de I à III, les paires de registres FR=0 et la restriction de deux instructions entre une lecture et une écriture de HI/LO. Une exécution non liée refuse ces opérations ordonnées.

### MIPS IV et V historiques

Les fichiers ELF n32/n64 classiques liés peuvent sélectionner MIPS IV ou MIPS V dans les deux ordres d’octets. `e_flags` et `.MIPS.abiflags` doivent s’accorder sur le niveau d’architecture historique, qui est distinct du numéro de release MIPS32/MIPS64. Les profils historiques rejettent les déclarations d’ASE modernes, le mode compressé et les preuves NaN2008. IV admet la tranche entière et COP1/COP1X scalaire implémentée ; V admet en plus paired-single et `LUXC1`/`SUXC1`. Les formes réservées aux releases, telles que `ROTR`, `EXT` et `MFHC1`, ne peuvent pas entrer via un alias Capstone. L’exécution flottante utilise le contrat de calcul pré-R6 existant, y compris les NaN legacy, les arrondis, les indicateurs sticky et les exceptions activées. Le matériel physique MIPS IV/V n’est pas qualifié, et le décodage et le lifting des instructions des deux profils o32 exigent une qualification distincte.

### FPU scalaire classique de la Release 2

L’owner FP scalaire admet COP1/COP1X classique pré-R6 avec une preuve explicite du mode de registres : o32 FP64 (ABI FP GNU 6) ou n32/n64 hard double (ABI 1) établit FR=1, et o32 hard double (ABI 1) avec une preuve CPR1 32 bits établit FR=0. Les largeurs CPR1 en conflit, `EF_MIPS_FP64` avec FR=0 et FR=0 sous Release 6 sont rejetés. Les images FPXX et entières seules n’établissent pas de mode FPR. LowIR en FR=0 conserve 32 mots FPR physiques indépendants et assemble un double à partir du mot bas d’un registre pair et du mot haut de son partenaire impair. Les opérations et accès mémoire en double rejettent les opérandes de registre impairs.

### FPU scalaire de la Release 6

Le flottant scalaire classique et microMIPS utilise un owner sémantique COP1 commun pour les deux largeurs de GPR et les deux ordres d’octets. Les 98 formes d’arithmétique, de conversion et de comparaison comprennent les `MADDF`/`MSUBF` fusionnés et les 22 prédicats de masque implémentés pour chaque largeur flottante. Un exécuteur FPU scalaire de Release 6 lié par l’appelant fournit les résultats propres à l’implémentation ; l’adaptateur Unicorn facultatif sélectionne `MIPS32R6_GENERIC` ou `I6400`. HighC et LLVMC conservent les opérations COP1 natives via de l’assembleur volatile, y compris le FCSR ambiant et les exceptions activées, et leur qualification au niveau du source exige des octets FPR initialisés sur chaque chemin entrant et un profil ELF FR=1 explicite. Les paramètres et résultats scalaires float/double suivent o32 FP64 ou le hard float n32/n64. Un profil non spécifié, soft-float ou FPXX n’autorise ni arguments, ni résultats, ni accès FPR à virgule flottante.

Pour un appel direct non typé n32/n64 dont le corps ne fait que transmettre un argument physique à une seule cible connue, l’argument est suivi sur cette cible et sur tous les chemins suivants. Les nouveaux bits non lus ne sont publiés qu’après intersection avec une preuve d’entrée indépendante. Une sélection d’une seule fonction inclut aussi un second lot borné de corps natifs omis, sans les ajouter à la sélection. Dans une procédure ELF classique sans cadre, un rappel conditionnel peut transmettre un mot entier complet par un `jr $t9` retardé lorsque le site d’appel a une signature fixe avec des arguments de registres. Le saut capture `$t9` avant le créneau de retard, tandis que l’appelé voit les arguments après ce créneau. L’appelant a besoin d’une entrée de fonction indépendante et d’un SP et d’un RA inchangés sur chaque chemin. Une signature manquante, un instantané de cible perdu ou un porteur de retour rétréci est rejeté. Un mot entier n32 occupe encore huit octets.

Sur MIPS64, les bits hauts d’un opérande mot doivent correspondre à son signe. Un contrôle antérieur de la même valeur, une extension de signe explicite depuis un mot ou une constante scalaire portant ces bits prouvent cette condition. Les appels et les intrinsèques opaques terminent les preuves locales. Un registre non versionné peut produire un nouvel inconnu à chaque lecture et ne peut pas porter de preuve. HighIR et la source LLVM partagent la preuve de mot. Le lifting machine émet encore chaque contrôle. Une opération bit à bit sur des mots prouvés applique la même opération au bit 31 et à tous les bits au-dessus. Cela couvre AND, OR, XOR et NOR. Le résultat a son propre alignement d’adresse. Une addition pleine largeur peut retenir depuis le bit de signe, donc son résultat a besoin d’un contrôle indépendant. L’épilogue n32 peut utiliser `ADDIU` pour restaurer SP. Son contrôle de mot observe les bits de SP et laisse une sauvegarde de registre privée à `0(sp)` non observée. Une lecture réelle des octets sauvegardés, même plus étroite, compte encore.

Sur o32, n32 et n64, une relocation R_MIPS_32 ou R_MIPS_64 conservée peut identifier un mot en lecture seule qui tient l’adresse d’un objet de rappel. Le mot doit nommer exactement l’objet défini et n’avoir qu’une relocation. Un initialiseur qui identifie une fonction locale fournit alors une preuve d’argument pour les appels via l’objet ou ses champs. L’appel utilise encore le pointeur chargé à l’exécution. Sur n32, le calcul d’adresse applique le déplacement de champ au mot étendu en signe. Sans liaison ni prototype, un appel indirect via un pointeur mutable peut perdre un argument entier entrant transmis dans la source High ou LLVM. Conserver les types DWARF de l’appelant et du pointeur de fonction préserve cet argument dans les programmes n32 testés des releases 2, 3, 5 et 6.

Un mot local inscriptible du GOT dynamique principal peut d’abord pointer vers une variable de rappel relocalisée ou une table de rappels. Un déplacement constant non nul exige un objet ELF qui couvre tout le champ. L’appel transmet au moins les arguments entiers de la routine locale initiale. Les arguments supplémentaires préparés pour une routine de remplacement restent. Les deux chargements restent dans le programme. Une unité C complète peut définir des mots GOT locaux à côté du résolveur dynamique lorsque tous les accès restent dans les objets identifiés séparément. Une table de mots de rappel adjacents conserve un stockage partagé lorsque chaque mot se relocalise vers une définition connue, ou est un mot zéro sans relocation, import ni propriétaire d’exécution. Un stockage ultérieur peut installer un rappel dans un champ initialement vide.

Dans un ELF à adresse fixe, l’adresse d’un chargement ou d’un stockage peut être une constante plus un indice borné, ou un choix entre deux constantes. Chaque accès possible doit tenir dans sa section de données sans franchir une limite d’objet connue. Seul l’opérande mémoire utilise le stockage relocalisé. Un usage entier distinct conserve la valeur d’origine. Une adresse n32 dans un registre large doit porter l’extension de signe de l’adresse ELF32.

Une cellule GOT locale d’une image liée de façon statique ou dynamique peut aussi contenir une adresse de page de 64 Kio arrondie hors de l’image mappée. Après les deux mots réservés, la plage locale d’un GOT dynamique se termine à `DT_MIPS_LOCAL_GOTNO`. Si la fenêtre de déplacement signé de 16 bits ne recouvre que le segment de chargement inscriptible du GOT lui-même, la section de données de tête peut fournir le stockage de la page. La conversion de source vérifie la largeur complète de chaque accès dans le bloc, y compris les indices de tableau masqués. Les deux vues C initialisent le mot GOT inscriptible relativement à la section et gardent les chargements suivants vivants. Les références directes aux objets de la section partagent ses octets. Un chargement partiel, une correspondance concurrente ou un usage non prouvé de la page empêchent encore la conversion. Les enregistrements GP à portée ne peuvent pas fournir la preuve GP de toute l’image.

Sur o32, n32 et n64 32 bits, une feuille peut déverser un argument dans son propre cadre et le recharger dans `v0`. Tous les accès mémoire doivent rester dans le cadre actif, et chaque retour doit restaurer le pointeur de pile. Chaque octet lu depuis un déversement exige un stockage atteignant sur chaque chemin. Un rechargement plus étroit peut sélectionner des octets d’un déversement entier naturellement aligné. Le stockage contenant entier doit atteindre le chargement sur tous les chemins, sans écrasement partiel. Son décalage d’octet suit l’ordre des octets de la cible. Les mêmes contrôles d’origine s’appliquent aux valeurs stockées et aux conditions de branchement. Un emplacement privé seul n’établit pas son contenu.

Lorsque cette preuve échoue, `LowToMedConverter::tryConvert` renvoie un diagnostic. Le pipeline peut réessayer après avoir collecté les faits des appelés directs, sans publier un corps partiel. Les appels directs à `convert` lèvent encore `LowToMedConversionError` pour le même échec. Une feuille qui réserve de l’espace sans le toucher doit respecter les mêmes bornes de pile. Le calcul de ses décalages de pile ne compte pas comme une lecture mémoire et n’établit pas l’origine d’une valeur renvoyée.

Un branchement conditionnel ou une chute en ligne droite vers une autre procédure peut se terminer par un appel et un retour synthétiques. Cette paire n’a aucun octet d’instruction à la destination. Pour le code ELF classique sans cadre, les deux procédures ont besoin de symboles d’entrée indépendants. La preuve vérifie l’opérande de branchement et les deux successeurs, tout préfixe en ligne droite avant la destination, et les opérations exactes d’appel et de retour. Un chemin partant de l’entrée de l’appelant peut aussi chuter après des instructions ordinaires. La paire synthétique seule ne peut pas établir le transfert.
