**Langues** : [English](../gui-qualification.md) | [简体中文](../zh-CN/gui-qualification.md) | [繁體中文](../zh-TW/gui-qualification.md) | [日本語](../ja/gui-qualification.md) | [한국어](../ko/gui-qualification.md) | [Français](gui-qualification.md) | [Deutsch](../de/gui-qualification.md) | [Español](../es/gui-qualification.md) | [Italiano](../it/gui-qualification.md) | [Русский](../ru/gui-qualification.md) | [العربية](../ar/gui-qualification.md)

[← Index de la documentation](README.md)

# Validation du bureau

> Cette page résume le [dossier en anglais](../gui-qualification.md). Elle conserve ce qui a été livré, la dernière validation sous Linux et le travail d’acceptation restant ; les résultats historiques sous macOS et avec Qt Quick restent dans le dossier en anglais.

Cette page consigne la première implémentation exécutable pour l’issue #108. Elle ne prétend pas que tous les critères de publication P0 à P4 soient remplis, et ses résultats historiques ne disent rien de la base Qt 6.12 actuelle.

## Livré et exercé localement

- Une application Qt Widgets facultative, un worker à ABI C indépendant de Qt et une CLI construite séparément. L’exécutable GUI ne dépend ni du moteur ni de LLVM.
- Le bureau de désassembleur classique dès le premier lancement : liste des fonctions, désassemblage linéaire et graphe, pseudo-code et IR, hexadécimal, imports, exports, noms, chaînes, segments, signets, références croisées, sortie avec ligne de commande, bande de navigation et barre d’état, avec les raccourcis par défaut classiques, les couleurs Dark+ et Light+ de Visual Studio Code et des icônes SVG, pour la plupart des Codicons (CC BY 4.0), d’une couleur par type de commande.
- Des bases de projet `.nddb` qui contiennent l’entrée, l’état annexe et l’état de l’atelier, écrites de façon transactionnelle avec une compression parallèle des blocs.
- Annotations et renommages atomiques, historique d’annulation et de rétablissement lié à l’entrée, journal de reprise, verrou d’écriture partagé par la CLI et le worker, et Enregistrer, Abandonner ou Annuler lors des changements de session.
- Contributions de requêtes déclaratives en lecture seule, MCP sans interface, rattachement explicitement activé au projet GUI actif, et connexions manuelles stdio et Streamable HTTP avec historique borné et annulation.
- Les 11 langues fournies : 469 clés sources traduites, vérifications des variables de substitution et des sauts de ligne, anglais par défaut au premier lancement, changement de langue en direct et vérifications de l’arabe de droite à gauche.

## Dernière validation : Linux, 2026-10-06

La configuration à moteur fixture utilisée par le workflow GUI de bureau a réussi **14/14 tests CTest** sous Ubuntu 26.04 x86-64 avec Qt 6.8.3. Ils couvrent la distribution des requêtes, le repliement des fonctions de bibliothèque, les tests unitaires de l’atelier, les tests du contrôleur, une sonde de widgets intégrée de 25 étapes (ouverture, boîte de dialogue de saut, historique, graphe, pseudo-code, hexadécimal, ancrage, restauration du bureau, changement de langue en direct et invite de modifications non enregistrées), des tests de fumée, de langues, de MCP et du worker. La même sonde a franchi les 25 étapes avec le vrai moteur sur l’échantillon `ls` de 11 Mo.

Les exécutions antérieures sous macOS avec l’atelier Qt Quick et avec les builds Widgets Qt 6.11.1 et 6.8.3 (20 et 22 tests CTest, sans échec ni test ignoré) sont historiques.

## Travail d’acceptation restant

| Domaine | Validation ou capacité restante |
| --- | --- |
| Performances P0 | Mesures de latence de bout en bout en production, de mémoire de l’arbre de processus, de première vue utile et de charge concurrente sur du matériel de référence ; confirmation des objectifs de fluidité. |
| Correspondances P2 | Provenance complète des contributeurs et correspondances de source C, HighIR, LLVM et VM ; les ancres Low et Med actuelles sont précises mais partielles. |
| Volets indépendants P2 | Instances multiples et groupes de synchronisation définis par l’utilisateur. |
| Extensions P3 | Menus et panneaux déclaratifs riches, et préférences persistantes pour les manifestes importés. |
| Builds de plateforme P4 | Empaquetage et validation natifs sous Linux et Windows consignés à partir d’exécutions réelles ; le workflow de contrat Qt sur trois plateformes existe. |
| Accessibilité et saisie P4 | Lecteurs d’écran natifs, composition IME CJK, copie de texte à directions mixtes, tests en DPI mixte et multi-écrans, et qualification Linux X11 et Wayland. |
| Publication P4 | Signature ou notarisation, installeurs par plateforme, distribution du code source correspondant et artefacts de publication. |

Gardez l’issue #108 ouverte jusqu’à ce que les éléments d’acceptation restants soient vérifiés ou que les mainteneurs révisent explicitement son périmètre. Une GUI macOS fonctionnelle est disponible dès maintenant, mais la portabilité du code source et les vérifications hors écran ne suffisent pas à établir que la publication est prête sur chaque plateforme cible.
