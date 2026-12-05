**Langues** : [English](../web-analysis.md) | [简体中文](../zh-CN/web-analysis.md) | [繁體中文](../zh-TW/web-analysis.md) | [日本語](../ja/web-analysis.md) | [한국어](../ko/web-analysis.md) | [Français](web-analysis.md) | [Deutsch](../de/web-analysis.md) | [Español](../es/web-analysis.md) | [Italiano](../it/web-analysis.md) | [Русский](../ru/web-analysis.md) | [العربية](../ar/web-analysis.md)

[← Index de la documentation](README.md)

# Analyse Web hors ligne

> Cette page résume le [guide en anglais](../web-analysis.md) ; la liste complète des commandes, les séquences d’appel, les règles de chaque profil et les tableaux de limites y restent.

La commande `neverd web` et l’API C indépendante inspectent des fichiers admis sans les exécuter. Elles fournissent l’inventaire immuable des artefacts, des requêtes sur la syntaxe JavaScript et les liaisons lexicales, des valeurs primitives bornées, des métadonnées d’effets prudentes, des reçus de réécriture, des preuves de modules, des partitions de bundles, des vues de source examinées et le décodage des source maps. Les profils [Bun](web-bun-profile.md), [ASAR](web-asar-profile.md) et [HTML](web-html-profile.md) alimentent la même API d’analyse avec la source, les ressources, les maps et les caches. Le travail plus large sur JavaScript, les paquets, le bureau et les protocoles est en cours ; voir le [registre d’implémentation](../web-analysis-implementation.md) et la [matrice de prise en charge](../web-support-matrix.md).

```console
neverd web inspect ./input-directory
neverd web source ./bundle.js script
neverd web source ./entry.mjs module
neverd web source ./entry.cjs commonjs
neverd web bindings ./bundle.js script
neverd web semantics ./bundle.js script
neverd web rewrite ./bundle.js script string_recovery
neverd web rewrite ./bundle.js script constant_folding
neverd web rewrite ./bundle.js script scope_renaming
neverd web rewrite ./bundle.js script boolean_branches
neverd web modules ./entry.mjs module
neverd web bundles ./webpack-bundle.js script
neverd web view ./bundle.js script
neverd web navigate ./bundle.js script
neverd web anchor ./bundle.js script 0 16
neverd web map ./bundle.js.map
```

Le guide en anglais liste toutes les formes de commande, y compris celles des paquets, archives, bureau, Bun, ASAR, HTML et du natif. Les commandes réussies émettent du JSON délimité par des retours à la ligne, et une commande de source dont la syntaxe est rejetée émet le résumé de diagnostic et renvoie un statut de sortie non nul. La sortie ordinaire contient identités, empreintes, tailles, genres syntaxiques et positions ; chemins, identifiants, valeurs littérales, URL de maps et texte source intégré sont omis sous `metadata-only-v1`. La commande explicite `view` émet une projection d’affichage structurelle avec des étiquettes à la place des noms, valeurs et commentaires, jamais du JavaScript transformé exécutable. La commande distincte `bun-export` divulgue explicitement la source brute et les noms dans un nouveau répertoire local (voir l’[exportation Bun locale](web-bun-profile.md)).

`rewrite` et `bun-rewrite` analysent une passe explicite de réécriture primitive ou de renommage lexical et n’impriment que des métadonnées. `rewrite-export` et `bun-rewrite-export` exigent ce reçu d’aperçu exact et un nouveau répertoire local, et aucun candidat brut n’est exposé par le worker ni par MCP. Les contrôles de substitution locale n’établissent pas l’équivalence du programme entier ni de la réflexion sur la source. Voir le [profil de réécriture primitive](web-source-rewrite-profile.md), le [profil de renommage lexical](../web-scope-rename-profile.md) et le [profil des branches booléennes](../web-boolean-branches-profile.md).

Tout le code d’analyse et d’adaptation est en C++, et l’analyse de JavaScript embarque un sous-ensemble figé de l’analyseur/AST de Hermes. Il n’y a ni machine virtuelle JavaScript, ni évaluation de la cible, ni installation de paquets, ni chargement de modules d’extension, ni analyseur en sous-processus, ni résolution automatique du réseau ou des fichiers. Les octets d’entrée sont des données, y compris `eval`, `require`, les imports, les références de source map et les fichiers de configuration exécutables.

D’autres profils, chacun avec ses propres limites, couvrent les [flux](../web-stream-profile.md), les [interfaces](../web-interface-profile.md), les [paquets](../web-package-profile.md), les [avis de sécurité](../web-package-advisory-profile.md), l’[évaluation et la revue](../web-package-assessment-profile.md), les [métadonnées d’attestation](../web-package-attestation-profile.md), les [archives et l’intégrité](../web-package-archive-profile.md), [ZIP32](../web-zip-profile.md), les [manifestes de bureau](../web-desktop-manifest-profile.md), la [trace d’installation](../web-package-install-profile.md), la [comparaison de comportement](../web-package-behavior-diff-profile.md), les [fonctionnalités de syntaxe client](../web-client-feature-profile.md), les [fichiers de configuration](../web-configuration-file-profile.md) et l’[adaptateur MCP Web](../web-mcp-profile.md). Aucun n’installe de paquets ni ne lance d’application, d’extension, d’environnement d’exécution ou d’assistant natif, et aucun ne rend de verdict de bénignité, d’éditeur ou de sécurité.

## Cycle de vie du SDK

Incluez explicitement [`NeverDCAPIWeb.h`](../../include/neverd/sdk/NeverDCAPIWeb.h). Le type opaque `neverd_web_session_t` est indépendant de la session binaire native, et les chaînes renvoyées se libèrent avec `neverd_free_string()`. Aucune liaison Python n’est revendiquée pour ce domaine. Le worker C++ expose les mêmes opérations avec le préfixe `web_` et garde séparés l’état du projet Web et celui du projet natif (voir le [protocole du worker](../../tools/neverd-worker/PROTOCOL.md#offline-web-operations)).

1. Créez une session et inspectez `neverd_web_capabilities_json()`.
2. Prévisualisez un fichier ou un répertoire explicitement choisi ; des options non vides exigent `schema_version: 1`.
3. Validez le jeton d’aperçu ; le lecteur recapture l’entrée et compare l’identité de l’instantané avant la publication.
4. Interrogez les pages d’artefacts avec la révision exacte en chaîne décimale, puis soumettez un ID d’artefact avec un type de source explicite à `source_analyze`, ou un ID d’artefact de map à `source_map_analyze`.
5. Lancez `source_bindings_analyze`, `source_semantics_analyze`, `source_modules_analyze` ou `source_bundles_analyze` sur une source analysée et parcourez leurs enregistrements par pages de 1 à 512 entrées.
6. Pour afficher une source, prévisualisez une politique, inspectez les métadonnées de ses plages, validez son jeton et lisez des blocs de texte bornés.
7. Libérez chaque réponse possédée et détruisez la session une fois les appels en cours terminés.

Les appels de session sont synchrones et sérialisés, et il n’existe aucune opération d’annulation active. Un crochet d’allocation de l’analyseur limite son arène et vérifie une échéance coopérative, mais il n’y a pas de limite de RSS pour l’ensemble du processus. Tous les caches sont limités à la révision publiée et vidés lors d’un import réussi.

## Vues de source examinées

`javascript-source-view-v1` ne conserve par défaut que la syntaxe fixe et les espaces ASCII, et remplace identifiants, littéraux, commentaires et hashbangs. Les étiquettes `binding_N` sont des alias d’affichage, non des renommages préservant la sémantique, et la structure, les nombres, les positions et les empreintes restent visibles : ce n’est donc pas une garantie d’anonymat. Les opérations `source_view_preview`, `source_view_records`, `source_view_commit` et `source_view_chunk` existent aussi côté worker : un aperçu ne renvoie que des métadonnées et un jeton, chaque tentative de validation consomme le candidat en attente, et seul un jeton correct le publie.

Pour divulguer localement des régions d’origine, passez une politique de schéma 1 avec `locally_reviewed: true` et `reviewed_ranges` (jusqu’à 64 plages sans chevauchement couvrant des régions lexicales ou de mise en page complètes). L’aperçu ne divulgue rien, et une validation ultérieure est nécessaire. Le SDK traite la revue locale comme une **assertion de l’appelant**, non comme la preuve de l’approbation d’une personne ni de l’autorisation d’envoyer ce texte à un modèle ou à un service réseau. Le texte renvoyé est marqué `untrusted_target_source` et doit rester une donnée inerte, et la CLI n’utilise que la politique structurelle par défaut.

## Navigation dans la source et ancres de stockage

`source_navigation_analyze` construit l’index borné `javascript-source-navigation-v1`, et `source_navigation_records` pagine `functions`, `calls`, `references`, `features`, `desktop_bridges`, `config_merges` et `config_files`. Chaque ligne conserve son identité d’AST et sa plage d’octets UTF-8 d’origine. L’inclusion décrit la syntaxe source, non l’activation à l’exécution, et les enregistrements indiquent `runtime_target: not_proven` et `runtime_call_graph: not_analyzed`.

`source_anchor` ne renvoie que des métadonnées : lignes et colonnes UTF-16 à partir de zéro, stockage d’origine et projection facultative dans une vue validée. Les extrémités doivent tomber sur des frontières de scalaires UTF-8 et de CRLF, et aucune association de source map ni authenticité du producteur n’en est déduite.

| Correspondance de stockage | Signification |
|---|---|
| `byte_identity` | Octets exacts de la source admise d’origine, d’un membre ASAR disponible ou d’un membre client Bun validé comme UTF-8 |
| `unicode_boundary_conversion` | Plage d’origine exacte obtenue avec le même décodeur Latin-1/UTF-16LE que l’extraction de source Bun |
| `containing_compressed_frame` | Trame Zstd complète d’une source map Bun ; il n’existe pas de décalage compressé par caractère |
| `encoded_member_not_located` | Un membre JSON `sourcesContent` décodé ; les décalages encodés bruts sont nuls |

Les commandes `bun-navigate`, `bun-view` et `bun-anchor` sélectionnent un indice de module à partir de zéro et un type de source explicites dans le même pipeline en processus, sans fichier temporaire ni extracteur externe.

## Preuves Electron

Les requêtes Electron sur le manifeste et la source (`electron-manifest`, `electron-source`, `asar-electron`, `bun-electron`) sont des consommateurs indépendants limités aux métadonnées. Les noms de la source n’authentifient pas les API, et le routage à l’exécution, les rôles de processus et la couverture de l’application entière restent non prouvés. Voir le [profil Electron](web-electron-profile.md) pour les commandes, les limites et les cas de refus.

## Passage explicite au natif

`native_open` sélectionne une occurrence de fichier d’origine, une région de ressource Bun extraite ou un membre ASAR disponible. Un environnement d’exécution Bun doit être sélectionné comme son conteneur d’origine entier, car les préfixes natifs, les caches JSC, la source encodée et les régions de maps ne sont pas des images natives indépendantes. Les octets sélectionnés sont copiés du spool immuable dans un tampon d’entrée natif borné (plafonné à 256 Mio) et le SHA-256 complet est comparé à l’occurrence capturée ; aucun chemin de l’hôte n’est rouvert. Un Mach-O universel est refusé tant qu’une tranche ne peut pas être sélectionnée explicitement.

L’ABI C renvoie un nouveau `neverd_session_t` possédé, détruit avec `neverd_session_destroy`. `native_metadata` rapporte la provenance et les nombres sans noms ni chaînes brutes, et `native_analyze` exécute explicitement le pipeline natif statique existant, dont le `pipeline_status` est distinct de la couverture de l’application entière. Les sessions natives adossées à un instantané n’ont pas de chemin de fichier : la persistance des annotations dépendant d’un chemin et le patch binaire échouent donc explicitement. Les commandes `native`, `bun-native` et `asar-native` ne font que charger et rapporter, et leurs variantes `-analyze` demandent l’analyse statique. Les requêtes du SDK natif peuvent exposer les symboles et chaînes d’origine ; les appelants doivent donc appliquer leur propre politique de divulgation.

## Stockage des octets d’origine

Les imports POSIX sont diffusés dans un spool temporaire privé par instantané, créé de manière exclusive avec le mode `0600` et délié avant la copie des octets cibles. Aucun chemin ni descripteur temporaire n’est exposé, et les tranches d’octets d’origine maintiennent leur stockage en vie, si bien que des modifications, remplacements ou suppressions ultérieurs ne peuvent altérer la preuve. Les limites par défaut et maximales sont de 512 Mio par instantané et 256 Mio par membre d’origine, et une session détient au plus 1 Gio d’octets d’origine. L’instantané est éphémère, ce n’est ni une exportation ni une archive de preuves persistante. Windows implémente le lecteur `windows-ntfs-handle-v1` pour NTFS local fixe, suivi par la [voie produit Windows](../web-windows-product.md).

## Liaisons lexicales et effets

Le profil des liaisons résout les identités de déclaration à travers les portées de script, de module, CommonJS, de fonction, de bloc, de boucle, de catch, de switch et de classe. `lexical_binding` relie une occurrence d’identifiant à une famille de déclarations et ne prouve aucune valeur, initialisation ou accessibilité à l’exécution, et `external` signifie seulement que le nom est absent de la source fournie. La recherche `with` et les déclarations possibles d’un eval direct produisent des classifications dynamiques. Une sémantique de nœud inconnue ou un dépassement de budget ne publie aucun graphe partiel, et l’état de liaison `ok` n’autorise pas la réécriture de la source.

`javascript-primitive-values-v1` évalue une liste blanche bornée de littéraux et d’opérations primitives ; les identifiants, propriétés, appels et objets ne sont pas évalués, et les valeurs restent privées. `would_throw` décrit l’évaluation de ce nœud, non la preuve que l’exécution l’atteint. `javascript-conservative-effects-v1` signale les effets possibles de l’évaluation immédiate séparément des corps de fonction différés, n’est pas un graphe d’appels et indique toujours `authorizes_source_rewrites: false`. Pour ces analyses, la CLI renvoie 0 pour un résultat terminé ou partiel et 1 lorsque l’analyse est indisponible, non prise en charge ou épuisée.

## Modules, bundles et source maps

`javascript-module-evidence-v1` enregistre les imports ESM statiques, les exports, les réexports, les expressions d’import dynamique et les candidats syntaxiques `require(...)` / `require.resolve(...)` avec leurs plages d’octets d’origine, et aucune requête n’établit l’exécution ni l’accessibilité. `admitted-relative-file-v1` ne compare que les spécificateurs ESM statiques littéraux `./` ou `../` avec des noms exacts, sensibles à la casse, déjà capturés dans un instantané de répertoire. Une correspondance est un `exact_admitted_file_candidate` avec `runtime_target_verified: false`, ce qui n’établit ni la configuration du chargeur ni la réussite de l’édition de liens. Pour les sources HTML en ligne, `html-inline-module-file-candidates-v2` applique le contexte du document et de la base (voir le [contrat HTML](web-html-profile.md)).

`webpack5-basic-loader-v1` reconnaît une IIFE anonyme, synchrone et de niveau supérieur avec un préfixe de table, de cache et de chargeur, appariée comme arbre syntaxique. L’interception, la répartition par `.call`, les chunks fractionnés et les réécritures générales de minifieurs sont hors du profil. Les enregistrements de fabrique sont des partitions de l’unité analysée inchangée, avec plages d’octets d’origine et condensats SHA-256, et n’inventent ni nom de fichier ni module exécutable. Aucun résultat de bundle n’autorise une réécriture de la source ni n’authentifie un producteur.

Le décodeur de source maps suit le sous-ensemble admis de [ECMA-426](https://tc39.es/ecma426/) : cartes de base de version 3 et sections d’index en ligne bornées. Les URL de section externes sont rejetées, et `sourceRoot`, `file`, `sources` et les noms n’autorisent jamais d’E/S. Décoder une map ne prouve que son format admis : `source_map_lookup` prend un ID de source générée et une position d’octet explicites, et son association reste une `caller_assertion` avec `provenance_verified: false`.

## Construction et qualification

`NEVERD_ENABLE_WEB_ANALYSIS` contrôle le backend et sa sous-option `NEVERD_ENABLE_WEB_JAVASCRIPT` contrôle l’analyseur embarqué ; lorsqu’il est désactivé, l’API C conserve des souches indisponibles. `NEVERD_ENABLE_WEB_ASAR` exige en outre une installation préparée d’ICU4C 77.1 avec les données Unicode 16.0 et n’a aucun repli sur un outil externe.

```console
cmake --build build-release --target NeverDWebArtifactTests NeverDWebSourceTests NeverDWebSourceMapTests NeverDWebSDKTests --parallel 4
ctest --test-dir build-release/unittests/web --output-on-failure
```

Les tests du SDK lancent la CLI C++ avec un `PATH` inutilisable, exercent du code cible qui ne doit jamais s’exécuter et vérifient que les valeurs sentinelles sensibles n’entrent pas dans la sortie ordinaire. Ils ne qualifient pas tous les hôtes, conteneurs, fonctionnalités de syntaxe ou plafonds de ressources ; voir la [matrice de prise en charge](../web-support-matrix.md) pour les limites.
