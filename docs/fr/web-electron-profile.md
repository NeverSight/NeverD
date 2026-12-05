**Langues** : [English](../web-electron-profile.md) | [简体中文](../zh-CN/web-electron-profile.md) | [繁體中文](../zh-TW/web-electron-profile.md) | [日本語](../ja/web-electron-profile.md) | [한국어](../ko/web-electron-profile.md) | [Français](web-electron-profile.md) | [Deutsch](../de/web-electron-profile.md) | [Español](../es/web-electron-profile.md) | [Italiano](../it/web-electron-profile.md) | [Русский](../ru/web-electron-profile.md) | [العربية](../ar/web-electron-profile.md)

[← Index de la documentation](README.md)

# Manifeste Electron et preuves sources

> Cette page résume le [guide en anglais](../web-electron-profile.md) ; les règles des expressions de chemin et le tableau complet des budgets restent dans le guide en anglais.

Il s’agit de consommateurs de preuves C++ en processus, pour des artefacts capturés explicitement choisis et des unités de source analysées. Ils complètent le [lecteur ASAR](web-asar-profile.md) ; ils n’authentifient pas une distribution Electron, ne déduisent pas sa version d’exécution, n’exécutent pas le code de l’application et n’établissent pas un graphe complet de l’application.

## Candidats d’entrée du manifeste

`electron-40-package-entry-candidates-v1` lit du JSON borné depuis un fichier original ou un membre ASAR disponible. Un `main` absent, nul, faux, égal à zéro ou à une chaîne vide sélectionne le repli documenté `index.js`, une chaîne non vide est une déclaration, et les autres types de valeur restent non pris en charge. `.mjs`, `.cjs` et le champ `type` fournissent un candidat de type de source, jamais un mode d’exécution vérifié.

L’empreinte du manifeste doit correspondre à son occurrence capturée. Un chemin d’entrée n’est comparé qu’aux membres exacts et disponibles situés sous le répertoire du manifeste dans le même espace de noms capturé, les membres ASAR utilisant l’espace de noms virtuel de l’extraction, y compris les fichiers dépaquetés associés. Il n’y a ni recherche d’extension, d’index ou de paquet, ni repli sur l’hôte, ni récupération distante, et les chemins avec composants parents, absolus, de périphérique ou non sûrs n’autorisent jamais une autre lecture. Les champs de nom, de version et de nom de produit ne sont consignés que par leur présence, une dépendance Electron déclarée est une métadonnée et non la preuve qu’une exécution donnée est installée, et la sélection rapporte `framework_evidence: caller_selected_profile`.

## Frontières visibles dans la source

`electron-static-boundaries-v1` s’appuie sur les propriétaires partagés de la syntaxe, des liaisons, des modules et des valeurs primitives finies, et `javascript-module-origin-candidates-v2` fournit la provenance syntaxique depuis les imports ESM et les candidats require littéraux, à travers des initialiseurs non réécrits, la déstructuration et l’accès statique aux membres. Un alias n’établit jamais l’initialisation, l’accessibilité, le contenu d’un objet, le comportement d’un getter ni une valeur de fonction à l’exécution. Un require masqué, des liaisons réaffectées, un eval direct possible, des cycles d’alias, des membres calculés et la propagation interprocédurale n’inventent aucune origine, et les noms de la source ne suffisent pas à identifier une API Electron.

Le consommateur reconnaît la syntaxe de module explicite `electron`, `electron/main` ou `electron/renderer`, y compris les imports renommés et la déstructuration de require, dans quatre catégories fixes :

- la construction de `BrowserWindow`, les options de préchargement déclarées de façon unique et les appels `loadFile` / `loadURL` sur des fenêtres construites ;
- les candidats `webContents.send` / `postMessage` sur des fenêtres construites ;
- les candidats `ipcMain` handle/listen/suppression et `ipcRenderer` invoke/send/listen/suppression ;
- les candidats `contextBridge.exposeInMainWorld` et `exposeInIsolatedWorld`.

Chaque frontière conserve le nœud et la plage d’origine, l’indice de requête de module, l’identifiant d’analyse et les nœuds de construction, de valeur et d’API, ce qui permet de la relier aux pages de modules, à la navigation, aux ancres de stockage de source et aux vues de source revues. Les canaux, URL, chemins et clés d’API exposées ne font pas partie de la sortie ordinaire, et les valeurs dynamiques restent explicites. Chaque synthèse rapporte `analysis_status: partial` et `runtime_targets_verified: false` : un compte nul signifie aucune correspondance sous ce profil, pas l’absence d’IPC, et aucun verdict n’est rendu sur les permissions, les valeurs de sécurité par défaut, l’exploitabilité ou le flux de messages à l’exécution.

## Interfaces et budgets

L’API C ajoute `neverd_web_electron_manifest_analyze_json`, `neverd_web_electron_source_analyze_json` et `neverd_web_electron_source_records_json` ; les opérations du worker utilisent les mêmes noms sans `neverd_` ni `_json`. Les champs inconnus sont refusés, les résultats utilisent des révisions web exactes et la politique partagée `metadata-only-v1`, et l’analyse du manifeste reste disponible sans l’analyseur JavaScript tandis que les opérations sur les sources renvoient `capability_unavailable`.

```console
neverd web electron-manifest ./captured-app 2
neverd web electron-manifest ./package.json
neverd web electron-source ./main.js commonjs
neverd web asar-manifest ./app.asar 0 - 1
neverd web asar-electron ./app.asar 0 - 0 commonjs
neverd web bun-electron ./standalone 0 module
neverd web electron-ipc ./captured-app 2 1:commonjs 3:commonjs
neverd web asar-ipc ./app.asar 0 - 1 0:commonjs 2:commonjs
neverd web electron-entries ./captured-app 2 1:commonjs 3:commonjs
neverd web asar-entries ./app.asar 0 - 1 0:commonjs 2:commonjs
```

Les indices sont indicatifs : choisissez la position réelle de l’artefact capturé, du membre ou du module Bun ; `-` laisse les ressources dépaquetées d’ASAR non associées. Aucun fichier JavaScript temporaire, exécutable externe ou lancement de la cible n’intervient. Les budgets, comme 1 Mio d’octets de manifeste, 2000000 d’étapes d’analyse, 10000 enregistrements de frontière et des pages de 1 à 512 entrées, sont des limites par analyse, pas une garantie de mémoire ou de durée pour tout le processus.

## Sélection explicite de sources et corrélation des canaux

`electron-scoped-channel-candidates-v1` accepte un manifeste analysé et 1 à 16 paires source/preuve explicitement choisies, chacune étant un membre capturé exact sous le répertoire du manifeste dans un même espace de noms d’occurrences. Un fichier dépaqueté et son occurrence ASAR restent des identités distinctes même si leurs octets sont identiques, et l’analyseur ne découvre ni n’importe jamais de sources. Les canaux constants privés se comparent par égalité UTF-16 exacte, et leurs identités proviennent de toute la portée sélectionnée et du rang de première occurrence.

Le résultat regroupe les candidats IPC et compte les paires compatibles (renderer invoke et main handle, renderer send et main listen, webContents send et renderer listen) sans construire chaque paire. Les arguments dynamiques, absents ou non textuels conservent des extrémités non résolues, et les clés ContextBridge ne sont pas des noms de canaux IPC. Les options sont `{"schema_version":1,"source_ids":[...]}` plus l’identifiant d’artefact du manifeste, transmises à `neverd_web_electron_ipc_analyze_json` et `neverd_web_electron_ipc_records_json` ou aux `web_electron_ipc_analyze` / `web_electron_ipc_records` du worker.

Tous les résultats restent partiels : `scope_evidence` vaut `caller_selected_manifest_and_sources`, `selection_complete` est faux et `runtime_routing_verified` / `process_roles_verified` sont faux. Des chaînes égales ne prouvent pas que les appels s’exécutent, que leurs API sont intactes, que les deux extrémités résident dans des processus compatibles ou que les messages atteignent un gestionnaire actif.

## Candidats d’entrée de préchargement et de rendu capturés

`electron-captured-entry-candidates-v1` réutilise le même propriétaire d’admission. Il exige des preuves de manifeste et de source en cache mais aucune analyse IPC, et ne compare que les membres exacts et disponibles de l’espace de noms capturé : ni recherche par nom de base, ni repli sur l’extension, ni consultation du système de fichiers, ni analyse HTML automatique, ni fermeture des imports.

`javascript-captured-portable-path-candidates-v1` gère les expressions de chemin privées. Ses racines sont les `__dirname`/`__filename` CommonJS non réécrits, `app.getAppPath()` et `import.meta.url` ; les alias simples, la concaténation de chaînes, les gabarits, les appels natifs `path`/`node:path` join, resolve, normalize et dirname, ainsi que `url`/`node:url` fileURLToPath et les constructeurs URL suivent des règles finies dans un espace de noms virtuel de racine capturée. Les littéraux absolus externes, les répertoires de travail inconnus, les sorties de la racine, les composants non sûrs, la recherche dynamique, l’eval direct et les résultats interprocéduraux sont refusés, et les références avec requête, fragment ou URL absolue sortent du profil.

Les entrées renvoient vers la frontière, la racine de chemin et l’opération, avec un refus fixe ou un état de membre exact, mais les chemins et URL n’apparaissent jamais dans la sortie. Les opérations sont `neverd_web_electron_entries_analyze_json`, `neverd_web_electron_entry_records_json`, `web_electron_entries_analyze` et `web_electron_entry_records`. Les synthèses restent partielles, avec `runtime_entries_verified`, `runtime_path_bases_verified` et `selection_complete` faux et `html_analysis: not_analyzed`.

## Frontières et adaptateurs connexes

Le [profil HTML](web-html-profile.md) distinct inspecte des candidats HTML et script explicitement choisis, et l’association d’entrées ne construit aucune fermeture complète HTML ou d’imports. Le routage des canaux à l’exécution, les enveloppes et flots de données généraux, l’authentification de la distribution et la vérification de la version d’exécution restent non qualifiés. NW.js/VSIX, Tauri/Wails et CEF/WebView ont leurs propres [profils d’adaptateurs de bureau](../web-desktop-adapter-matrix.md) ; la qualification exécutée relève du [registre](../web-analysis-implementation.md) et l’acceptation de l’ensemble du ticket de l’[audit d’acceptation](../web-epic-acceptance.md).
