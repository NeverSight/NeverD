**Langues** : [English](../web-asar-profile.md) | [简体中文](../zh-CN/web-asar-profile.md) | [繁體中文](../zh-TW/web-asar-profile.md) | [日本語](../ja/web-asar-profile.md) | [한국어](../ko/web-asar-profile.md) | [Français](web-asar-profile.md) | [Deutsch](../de/web-asar-profile.md) | [Español](../es/web-asar-profile.md) | [Italiano](../it/web-asar-profile.md) | [Русский](../ru/web-asar-profile.md) | [العربية](../ar/web-asar-profile.md)

[← Index de la documentation](README.md)

# Profil d’extraction ASAR

> Cette page résume le [guide en anglais](../web-asar-profile.md) ; la politique exacte des chemins reste dans le guide en anglais.

`asar-pickle-json-v1` est un lecteur C++ hors ligne et en processus, qui ne lit que des artefacts originaux explicitement choisis. Sa référence de format est [`electron/asar` e4fb057678562b7b6170699a046d983ae6d31cb8](https://github.com/electron/asar/tree/e4fb057678562b7b6170699a046d983ae6d31cb8). La compatibilité avec cette disposition n’établit ni la version du producteur, ni l’identité Electron, ni l’authenticité de l’éditeur.

## Admission et intégrité

Le lecteur valide les deux en-têtes Pickle, les bornes, l’alignement, le remplissage par zéros et l’étendue JSON avant l’analyse. Les décalages des fichiers empaquetés sont des décimaux non signés canoniques relatifs à `8 + headerSize`, les plages de fichiers sont vérifiées sans dépassement, les plages empaquetées non vides ne peuvent pas se chevaucher, et les métadonnées structurelles inconnues comme les clés JSON dupliquées sont rejetées. Tout est validé avant la lecture de la moindre charge utile de membre, et un échec ne publie aucune extraction.

Répertoires, fichiers et liens ont des enregistrements distincts. Les cibles de liens restent privées et ne sont jamais suivies ; les permissions d’entrée ne sont que des métadonnées. Les chemins de membres utilisent `icu-77.1-nfc-casefold-portable-v1` (UTF-8 strict, composants portables, clés de comparaison NFC/pliage de casse complet/NFC, règles des noms de périphériques Windows) ; les clés de comparaison ne renomment jamais les preuves, et les noms d’origine restent des données de manifeste qui ne deviennent jamais des chemins de sortie.

Les déclarations d’intégrité SHA-256 sont facultatives. Pour l’algorithme pris en charge, l’empreinte du fichier entier et chaque bloc déclaré doivent correspondre, et des déclarations mal formées font rejeter l’extraction. `verified_bytes` signifie l’égalité avec une affirmation de l’archive, pas une authentification.

| Condition du membre | Disponibilité | État d’intégrité |
|---|---|---|
| Octets lisibles, sans déclaration | `available` | `missing` |
| Déclaration prise en charge concordante | `available` | `verified_bytes` |
| Déclaration prise en charge divergente | `integrity_mismatch` | `mismatch` |
| Algorithme inconnu présent, octets par ailleurs disponibles | `unsupported_integrity_algorithm` | `unsupported_algorithm` |
| Aucune racine dépaquetée sélectionnée | `unpacked_not_selected` | La déclaration reste non vérifiée |
| Absent/mauvais type/mauvaise taille | `missing_member` / `member_type_mismatch` / `size_mismatch` | La déclaration reste non vérifiée |
| Lien logique | `link_not_followed` | Aucune charge utile exploitable |
| Répertoire | `metadata_only` | Aucune charge utile exploitable |

Les membres indisponibles ne fournissent aucun octet aux opérations de source, de carte ou natives. Un résultat de métadonnées réussi montre leurs limites avec `extraction_status:partial` ; `complete` ne couvre que les membres déclarés et peut inclure des fichiers sans déclaration d’intégrité.

## Association du dépaqueté et consommateurs

L’archive et le répertoire dépaqueté facultatif sont des identifiants d’occurrence opaques dans un même instantané immuable. Le backend ne cherche jamais `app.asar.unpacked` et ne rouvre aucun chemin de l’hôte : les noms relatifs exacts sélectionnent les entrées capturées, et une autre sélection de répertoire donne une autre identité d’extraction.

Les membres empaquetés sont des tranches immuables du tampon de capture d’origine et les membres dépaquetés référencent le fichier capturé sélectionné ; aucun n’est écrit comme exécutable. Les appels de source, de carte et natifs prennent des valeurs `member_id` disponibles, et les ancres de source rapportent les plages d’octets de l’archive pour les membres empaquetés et celles du fichier capturé pour les membres dépaquetés. Les membres de carte ASAR bruts restent `unbound` jusqu’à une association explicite. Aucun échantillon ni module natif n’est exécuté.

## Interfaces et limites

L’ABI C ajoute `neverd_web_asar_extract_json` et `neverd_web_asar_records_json` ; les opérations du worker sont `web_asar_extract` et `web_asar_records`. La sortie ordinaire omet les noms de membres, les cibles de liens et le texte source.

```console
neverd web asar ./app.asar
neverd web inspect ./captured-app
neverd web asar ./captured-app 1 2
neverd web asar-source ./app.asar 0 - 0 module
neverd web asar-view ./app.asar 0 - 0 module
neverd web asar-navigate ./app.asar 0 - 0 module
neverd web asar-anchor ./app.asar 0 - 0 module 7 5
neverd web asar-map ./app.asar 0 - 1
neverd web asar-native ./app.asar 0 - 2
```

Les indices de ces exemples sont indicatifs : utilisez les positions à partir de zéro données par les pages `inspect` et le `member_index` des pages ASAR ; `-` signifie qu’aucun dépaqueté n’est associé. Les entrées doivent rester identiques entre des exécutions CLI indépendantes, et `asar-native-analyze` demande en plus le pipeline natif statique existant.

| Ressource | Plafond |
|---|---:|
| En-tête / profondeur JSON / nœuds JSON / une chaîne | 8 Mio / 64 / 200000 / 4 Kio |
| Membres déclarés / imbrication des répertoires | 10000 / 24 |
| Un chemin / chemins privés cumulés (déclarations plus index dépaqueté sélectionné) | 4 Kio / 8 Mio |
| Un fichier / octets de fichiers déclarés cumulés | 256 Mio / 512 Mio |
| Taille de bloc d’intégrité / nombre de blocs par fichier | 8 Mio / 10000 |
| Extractions en cache / entrées par page d’enregistrements | 4 / 512 |

Ces plafonds s’ajoutent aux budgets de capture, de source, de carte et natifs sans jamais les relever.

`NEVERD_ENABLE_WEB_ASAR=ON` exige ICU4C 77.1 natif (`ICU_ROOT` peut désigner une installation préparée) et Unicode 16.0 à l’exécution ; sans eux, ASAR est signalé comme indisponible, sans repli sur un programme auxiliaire. Le [produit Windows](../web-windows-product.md) embarque son environnement d’exécution ICU qualifié et les mentions de licence.

La qualification et les frontières hôte/version sont suivies dans la [matrice de prise en charge](../web-support-matrix.md) ; la [matrice des adaptateurs de bureau](../web-desktop-adapter-matrix.md) renvoie aux consommateurs Electron, NW.js/VSIX, Tauri/Wails et CEF/WebView. L’extraction ASAR fournit des membres immuables pour l’inspection et l’analyse en aval ; elle n’exporte jamais l’arborescence d’une application sur le disque.
