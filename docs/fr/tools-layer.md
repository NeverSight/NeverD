**Langues** : [English](../tools-layer.md) | [简体中文](../zh-CN/tools-layer.md) | [繁體中文](../zh-TW/tools-layer.md) | [日本語](../ja/tools-layer.md) | [한국어](../ko/tools-layer.md) | [Français](tools-layer.md) | [Deutsch](../de/tools-layer.md) | [Español](../es/tools-layer.md) | [Italiano](../it/tools-layer.md) | [Русский](../ru/tools-layer.md) | [العربية](../ar/tools-layer.md)

[← Index de la documentation](README.md)

# Couche Tools : appels de plugins indépendants des modèles

> Cette page résume le [guide en anglais](../tools-layer.md). Elle conserve l’architecture, les règles d’enregistrement et d’appel, le registre des opérations, le protocole sans interface et les commandes de vérification ; la sémantique détaillée des continuations, de l’annulation et de l’arrêt reste dans le guide en anglais.

`neverd_tools` est une bibliothèque C++20 placée au-dessus de NPH. Elle découvre les outils, fige une étape de consommateur, invoque des enregistrements d’actions exacts, conserve les enregistrements d’opérations et achemine les appels de suite explicites. Elle ne dépend ni de Qt, ni de Harness, ni d’un client de modèle, ni du moteur d’analyse, et les commandes `neverd-plugin-host tools` et `neverd-harness` utilisent le registre.

[Centre d’outils et passerelle MCP de Harness](harness-tools.md) — Catalogue commun des serveurs MCP locaux et des plugins de processus, avec des autorisations distinctes pour Harness et les clients externes

```text
neverd-plugin-host tools / NeverD Harness / MCP gateway
                         ↓
                 neverd_tools
       frozen sets, policy, call IDs, continuations
                         ↓
              NPH Actions / ProcessActions
       owner registrations, leases, Tasks, Process, Protocol
                         ↓
           process plugin / MCP server / ND worker
```

## Fonctions implémentées

| Fonction | Implémentation actuelle |
| --- | --- |
| Enregistrement des outils | Ressource propriétaire NPH et jeton d’action exact ; l’activation publie tous les enregistrements ensemble |
| Découverte | Schémas, valeurs par défaut résolues, services requis, effet, éligibilité sans interface et motif d’indisponibilité |
| Exécution | Action synchrone ou asynchrone, progression, inspection, annulation coopérative, données validées et artefacts |
| Étapes de consommateur figées | Générations exactes d’outil et d’action, valeurs par défaut, configuration et contexte du projet |
| Continuations | Action antérieure explicite et opération parente réussie conservée |
| Déduplication | Une seule opération active par session de consommateur, étape et ID d’appel |
| Fournisseur externe | Catalogue `tools.json` facultatif référençant des actions de manifeste ordinaires |
| Adaptateur de projet | La CLI lit via le worker ; les commandes de renommage explicitement activées utilisent le journal des révisions |

Le volet des tâches de la GUI ne découvre pas encore les catalogues Tools, et les en-têtes C++ sont des interfaces de bibliothèque hôte, pas une ABI native de plugin figée.

## Enregistrement et exécution

[plugin/Actions.h](../../include/neverd/plugin/Actions.h), [plugin/ProcessActions.h](../../include/neverd/plugin/ProcessActions.h), [tools/ToolRegistry.h](../../include/neverd/tools/ToolRegistry.h) et [tools/ProcessTools.h](../../include/neverd/tools/ProcessTools.h) portent respectivement les déclarations d’actions, l’adaptateur de fournisseurs, le registre des outils et l’installation atomique du catalogue.

Enregistrez les gestionnaires avec `Actions::add(owner, definition, handler, error)` et les outils avec `ToolRegistry::add({toolId, actionToken, continuationOf}, error)`. Les consommateurs ne peuvent ni découvrir ni invoquer une définition tant que son composant n’est pas activé, et `failActivation` ne retire que les enregistrements de ce composant.

`resolve(session, step, user, profile, error)` capture un jeu d’outils immuable. Le résolveur NPH applique valeurs par défaut → préférences de l’utilisateur → paramètres du projet → paramètres explicites de l’appel, et vérifie chaque couche. Les entrées de processus sont les champs v1 existants (booléen, entier, chaîne et choix), et les mots-clés de schéma de sortie non pris en charge font échouer l’enregistrement.

`call(set, exactToolToken, callId, parameters, parentOperation, error)` vérifie la politique courante, les services requis, le propriétaire et le contexte capturé avant l’invocation NPH. La politique est une fonction du consommateur, vérifiée à la résolution puis de nouveau à l’admission ; l’hôte ne déduit jamais l’approbation d’un modèle à partir du texte d’un plugin. Les jetons incluent l’identité de l’hôte, si bien qu’un remplacement du même nom ne peut pas rediriger un ancien jeu. Toutes les modifications et tous les rappels s’exécutent sur la séquence de contrôle NPH, et les autres threads publient leurs achèvements via son répartiteur.

## Opérations et annulation

- La clé `(consumer session, step ID, call ID)` est enregistrée avant l’exécution du code du fournisseur. La répéter avec des données identiques renvoie l’opération existante, des données différentes renvoient `call_conflict`, et une nouvelle clé démarre une nouvelle opération.
- Les ID d’opération portent une identité d’exécution neuve que chaque requête sans interface doit répéter, et un enregistrement absent renvoie `outcome_unknown`. Aucune écriture incertaine n’est relancée automatiquement.
- Une continuation exige une opération parente réussie de la même session de consommateur, et le contexte d’origine doit toujours correspondre : un rapport à r0 reste donc périmé après une modification en r1.
- L’annulation est une demande : `cancelling` reste non terminal tant que le fournisseur n’a pas quitté et que les réponses des commandes acceptées ne sont pas arrivées. Un processus annulé peut encore avoir un reçu de renommage réussi, et aucun retour en arrière n’est effectué.
- Chaque job de processus a son propre curseur de commandes, et le worker reste l’autorité pour les conflits de révision et les validations durables.
- `ProcessActions::shutdown(done)` est asynchrone : gardez donc l’hôte NPH, le répartiteur et l’adaptateur de services en vie jusqu’à son achèvement.

## Plugin externe et exemple sans interface

Le paquet indépendant [Tool Roundtrip](../../pluginsdk/common/examples/tool-roundtrip/README.md) inspecte une fenêtre d’instructions d’entrée, applique un nom validé via la commande de renommage durable du worker, puis vérifie le nom persisté avec un nouveau rapport.

```powershell
python pluginsdk/common/examples/tool-roundtrip/prepare.py E:/plugins/tool-roundtrip
python E:/plugins/tool-roundtrip/caller.py --host <bin>/neverd-plugin-host.exe `
  --worker <bin>/neverd-worker.exe --input E:/samples/test.exe `
  --function 0x140001000 --output E:/reports/tool-roundtrip-1
```

L’appelant de l’exemple active les écritures dans le projet : utilisez donc une copie jetable de l’entrée. Les noms et l’historique du projet changent, mais les octets machine d’origine restent inchangés. Pour intégrer un autre appelant :

```text
neverd-plugin-host tools plugin.json tools.json --output <new-directory>
  [--worker <exe> --input <binary> --function <address> --address <address>]
  [--allow-project-writes]
```

La première ligne de la sortie standard est `event:ready`, avec `runtime` et `context`. Envoyez des lignes JSON sur l’entrée standard, chacune avec `id`, ce `runtime` et `op` :

| `op` | Autres champs de la requête | Résultat |
| --- | --- | --- |
| `resolve` | `session`, `step`, `user` et `profile` facultatifs | `set`, `tools[]` et `context` |
| `plugins` | Aucun | Déclarations installées, état souhaité et diagnostics |
| `call` | `set`, `registration`, `call_id`, `parameters` et `parent_operation` facultatifs | Instantané de l’opération dans `value` |
| `inspect` | `operation` | Instantané conservé, ou inconnu |
| `cancel` | `operation` | Annulation demandée |
| `release` | `set` | Jeu invalidé ; opérations conservées |

Les notifications utilisent `event:operation` et `value`, et les réponses conservent l’`id` de la requête. Ctrl+C ou la fin de l’entrée standard (EOF) arrête les nouvelles entrées et annule les fournisseurs pendant que les commandes acceptées se vident. Les répertoires de sortie doivent être nouveaux, et les répertoires d’opération contiennent les artefacts vérifiés et un `receipt.json` atomique. Les fournisseurs utilisent toujours le protocole v1 à trames ; seul l’adaptateur d’actions de processus accepte le résultat `data` ou les messages `command` déclarés, et les réponses utilisent `command_reply`.

## Vérification

Utilisez le [profil autonome de NPH](plugin-host.md) :

```text
python scripts/build.py build-nph --target neverd-plugin-host neverd-tools-tests neverd-tools-process-tests --parallel 4
ctest --test-dir build-nph --build-config Release -R "^(NeverDTools\.|NeverDPluginHost\.|NeverDPluginCLI$)" --output-on-failure --parallel 4
python tools/neverd-plugin-host/tests/tools_worker_test.py <host> <worker> <engine-library>
```

`NeverDToolsWorker` utilise le vrai moteur, un plugin externe copié, de véritables reçus de renommage et une relecture après réouverture, et CTest l’enregistre lorsqu’un vrai worker est disponible. Windows est vérifié ; les chemins Linux et macOS doivent encore être qualifiés.
