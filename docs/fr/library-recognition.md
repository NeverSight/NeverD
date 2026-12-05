**Langues** : [English](../library-recognition.md) | [简体中文](../zh-CN/library-recognition.md) | [繁體中文](../zh-TW/library-recognition.md) | [日本語](../ja/library-recognition.md) | [한국어](../ko/library-recognition.md) | [Français](library-recognition.md) | [Deutsch](../de/library-recognition.md) | [Español](../es/library-recognition.md) | [Italiano](../it/library-recognition.md) | [Русский](../ru/library-recognition.md) | [العربية](../ar/library-recognition.md)

[← Index de la documentation](README.md)

# Reconnaissance des bibliothèques et vues source

> Cette page résume le [guide en anglais](../library-recognition.md) ; le détail de chaque fixture et les cas limites du repliage restent dans le guide en anglais.

Les packs de caractéristiques de bibliothèque rattachent des preuves à des fonctions et à des instructions existantes, ce qui donne des identités lisibles et un repliage réversible du code source dans HighC et LLVMC. La reconnaissance ne remplace jamais un corps de fonction, n’ajoute aucune fonction appelée à une opération en ligne, ne modifie pas les arguments d’un appel et n’autorise pas la réécriture du binaire.

## Profils pris en charge

L’arborescence `signatures/features` épinglée contient 59 règles ; son tableau de couverture (`signatures/features/COVERAGE.md`), ses manifestes et les sorties de compilateur archivées consignent les sources, les empreintes, les chaînes d’outils et les configurations.

| Profil | Opérations (règles) |
| --- | --- |
| libc++ `cc7be199`, Clang 22.1.6, arm64 Mach-O, C++17, O2 | `basic_string<char/wchar_t>` et `vector<uint32_t/uint64_t>` : size, empty, data, capacity (16) |
| MSVC STL 14.44.35207, x64 PE/COFF, `/MT`, C++17, O2 | mêmes accesseurs de chaîne et de vector (16) |
| Chaînes ATL/MFC sur le profil MSVC, `StrTraitATL<ChTraitsCRT>` | construction, copie, affectation, GetBuffer, ReleaseBuffer (10 règles d’octets de fonction entière) ; length, empty, data (6 règles d’expression) |
| ATL COM sur le profil MSVC, `CComPtr<IUnknown>` | construction, copie, affectation, libération, destruction (6) |
| musl 1.2.5, Clang 22.1.6, ELF x64 | memcpy, memmove, memset, memcmp, strlen (5 règles d’octets de fonction entière) |

Chaque règle exige une preuve indépendante : un symbole de membre ou un type de récepteur authentifié avec la disposition et le flot de données (STL, chaînes ATL/MFC) ; l’identité du récepteur avec les emplacements virtuels, les gardes, les écritures et l’ordre AddRef/Release (COM) ; ou des motifs d’octets entièrement vérifiés (libc). Les règles CString et libc ne revendiquent qu’une couverture de fonction entière.

Les noms génériques de constructeur, de destructeur et d’affectation C++ n’identifient aucune bibliothèque à eux seuls, et une révision de source indique la provenance d’une règle, pas la version utilisée pour compiler une cible. Les autres dispositions, allocateurs ou traits, `vector<bool>`, configurations de débogage ou de durcissement, autres architectures, LTO et sosies structurels dépouillés de symboles sans identité de récepteur indépendante restent non classés.

## Chargement et inspection

Utilisez un seul fichier de caractéristiques ou la sélection automatique dans une arborescence de signatures :

```sh
neverd funcs input.exe --auto --sig-base signatures --json
neverd decompile input.exe --func 0x140001000 \
  --sig-file signatures/features/rules/msvc-14.44.35207-x64-release-stl.json
neverd decompile input.exe --func 0x140001000 --llvm \
  --auto --sig-base signatures --json -o source-view.json
```

`decompile --json` renvoie `schema_version:1` et un tableau de pages de source C. Il exige `--func` et le langage C par défaut (`--llvm` en option), et ne se combine ni avec `--no-opt` ni avec la dévirtualisation. Limites : 2 Mio par page, 32 Mio par fonction et 64 Mio pour le résultat JSON de la CLI ; un dépassement est une erreur.

Dans l’atelier, ouvrez le binaire, choisissez **Fichier → Charger un fichier → Fichier de signatures FLIRT...** puis sélectionnez un pack de caractéristiques `.json` ou un fichier `.pat`. Dans les volets C et LLVMC, la bascule **Replier le code de bibliothèque** affiche chaque opération de bibliothèque reconnue sous forme de résumé d’une ligne ; cliquez sur un résumé ou appuyez sur + du pavé numérique pour restaurer son code source. La copie et l’exportation conservent le code source complet. Charger un autre pack invalide l’analyse et l’état de repliage, et un pack rejeté laisse en place le dernier instantané valide.

## Contrat d’identité et de correspondance

La session conserve séparément les noms bruts, les noms de liaison, les noms d’affichage et les identifiants C émis. Les noms de l’utilisateur l’emportent, puis viennent les informations de débogage, les symboles, les imports/exports et les données MAP de l’éditeur de liens ; une correspondance unique de fonction entière ne devient le nom d’affichage que s’il n’existe aucun nom faisant autorité. La reconnaissance ne génère pas de bibliothèque de types STL : les vues informées par PDB qui mentionnent des types d’enregistrement externes comme `vector` ou `basic_string` ne se compilent donc toujours pas seules.

`neverd_resolve_addr` expose, en option, `display_name`, `linkage_name`, les origines du nom et de l’affichage, `recognition_state` et `library_annotations` ; les listes de fonctions, les références croisées, les graphes d’appels et les pages de source partagent cette identité. Une requête antérieure à l’analyse renvoie `pending`, et non « aucune correspondance ».

`neverd_ir_view_json` ajoute `function_identity` et `library_regions` aux pages C. Une région porte une portée (`whole-function`, `inline-expression`, `inline-region` ou `call-site`), les occurrences d’origine, les empreintes de règle, de profil et de preuve, ainsi que des plages d’octets UTF-8 ; les régions de site d’appel portent aussi l’adresse `callee` d’origine et `callee_identity`. Aucune structure de l’ABI C ne grandit, et les clients existants peuvent ignorer ces champs facultatifs. Voir le [protocole du worker](../../tools/neverd-worker/PROTOCOL.md#ir-and-c-source-mapping).

La reconnaissance et la possibilité de repliage sont deux résultats distincts. Un repliage exige que chaque occurrence conservée soit entièrement associée au code source émis, et que l’émission marquée reproduise le C ordinaire octet pour octet avant la publication de toute plage ; les observations supprimées ou ambiguës restent inconnues, et les régions qui se chevauchent restent dépliées, sauf si une opération englobante prouvée possède un repliage imbriqué. La gestion des exceptions n’est pas revendiquée : des cibles de nettoyage inconnues, des métadonnées partielles et des chemins d’exception non pris en charge ne peuvent pas prouver une politique COM.

## Vérification

Compilez et exécutez `NeverDLibraryRecognitionTests` et `NeverDSessionCAPITests` comme décrit dans le [guide des tests](testing.md). Ils consomment les sorties de compilateur d’origine du dépôt de caractéristiques et couvrent les cinq profils, les quasi-correspondances, les conflits, la priorité des noms et l’association réversible au code source. Le [reçu du consommateur](https://github.com/NeverSight/signatures/blob/c64a088bb107abbb3bdcc04fc1b69230badce7a3/features/consumer-tests.md) consigne la révision du moteur testée, les nombres exacts, les échecs de référence et la couverture ignorée ; une matrice de profils réussie n’implique ni un agrégat de tests vert pour tout le dépôt ni la prise en charge d’une configuration d’exécution non testée.
