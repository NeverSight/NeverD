**Langues** : [English](../plugin-host.md) | [简体中文](../zh-CN/plugin-host.md) | [繁體中文](../zh-TW/plugin-host.md) | [日本語](../ja/plugin-host.md) | [한국어](../ko/plugin-host.md) | [Français](plugin-host.md) | [Deutsch](../de/plugin-host.md) | [Español](../es/plugin-host.md) | [Italiano](../it/plugin-host.md) | [Русский](../ru/plugin-host.md) | [العربية](../ar/plugin-host.md)

[← Index de la documentation](README.md)

# Hôte NPH de plugins de processus

> Cette page résume le [guide en anglais](../plugin-host.md). Elle conserve les frontières, les commandes de construction et de test, l’extension de capacités des processus, la ligne de commande et les limites actuelles ; les règles des propriétaires et des baux, la sémantique complète des services et des événements et l’inventaire des tests internes restent dans le guide en anglais.

NPH est le runtime de propriétaires et de tâches, indépendant de Qt, pour les plugins de processus externes. Les interfaces C++ de `include/neverd/plugin` sont des interfaces internes de l’hôte, pas une ABI binaire de plugin stable, et les plugins natifs et les plugins Python intégrés du moteur gardent leurs chargeurs actuels.

## Frontières

| Cible | Responsabilité | Dépendances |
| --- | --- | --- |
| `neverd_plugin_host` | Arbre des propriétaires, activation par étapes, identités d’enregistrement exactes, baux d’invocation, tâches, tubes de processus et arrêt des processus enfants | C++20, Threads et API de processus du système |
| `neverd_plugin_protocol` | Validation du manifeste et des paramètres, répartition des actions, cadrage, artefacts et reçus | NPH, nlohmann JSON, cryptographie du système (OpenSSL Crypto sous Linux) |

Aucune des deux bibliothèques ne charge le moteur d’analyse, Qt ni LLVM. La sémantique binaire et les modifications de projet restent du ressort du SDK et du worker. La validation du protocole accepte les vues texte, tableau et graphe ainsi que les artefacts et les candidats de sections d’analyse ; elle n’installe aucun candidat dans l’image d’entrée.

Les tâches capturent leur contexte de projet, leurs paramètres et leur configuration à l’admission. Le résolveur partagé applique dans l’ordre les valeurs par défaut du plugin, les préférences de l’utilisateur, le profil du projet et les surcharges explicites de l’invocation, puis valide la configuration effective complète. Un fournisseur de processus échange des trames JSON UTF-8 bornées, préfixées par leur longueur, et les descripteurs d’artefacts lient des chemins relatifs et des empreintes SHA-256 au répertoire de sortie de la tâche.

## Construction et vérification

Une petite construction autonome teste les propriétaires et les tâches sans charger le moteur :

```sh
cmake -S lib/plugin -B build-plugin-host -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-plugin-host --parallel 4
ctest --test-dir build-plugin-host --output-on-failure
```

La construction autonome de la CLI ne cherche pas Qt et ne construit pas le moteur d’analyse :

```sh
cmake -S tools/neverd-plugin-host -B build-nph -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-nph --parallel 4
ctest --test-dir build-nph --build-config Release --output-on-failure
```

## Services et événements

`Services` et `Events` sont des registres de l’hôte indépendants de Qt, et `HostServices` adapte le contexte de projet et les opérations de requête existantes pour les appelants GUI, CLI et Tools. Un service a un ID stable, une version majeure exacte entière et strictement positive, et une politique de cohérence : `none`, `project` ou `revision`. Les versions coexistent, et la résolution ne se rabat jamais sur une autre version majeure. Le mappage de requêtes intégré est `analysis.<query-name>@1`, par exemple `analysis.functions` et `analysis.disasm`, et `project.context@1` est une lecture explicite de l’état courant qui fonctionne même sans entrée chargée.

Les événements ont un ID et une version majeure exacte. Les sources intégrées, toutes en version 1, sont `project.context_changed`, `project.revision_changed`, `selection.changed`, `task.changed` et `plugin.installation_changed`. Les notifications n’offrent aucun contrat de persistance, de rejeu ni d’accusé de livraison.

### Extension de capacités des processus

Le manifeste v1 existant accepte des déclarations facultatives `services` et `events` :

```json
{
  "services": [{"id": "project.context", "version": 1}],
  "events": [{"id": "task.changed", "version": 1}]
}
```

Elles étendent un manifeste complet, et chaque entrée exige exactement `id` et `version`. Les déclarations autorisent des appels et des abonnements, pas des permissions de bac à sable du système. Les fournisseurs envoient des trames `type:host` avec l’ID de tâche ou de requête, une opération et une charge utile objet, et les réponses utilisent `type:host_reply`. Une tâche peut détenir au plus 32 abonnements d’événement actifs.

| Opération | Charge utile | Charge utile de la réponse en cas de succès |
| --- | --- | --- |
| `services.list` | `{}` | Descripteurs `services` et versions déclarées `missing` |
| `services.call` | Chaîne `registration`, valeur `payload` | Charge utile du résultat du service |
| `events.list` | `{}` | Descripteurs `events` et versions déclarées `missing` |
| `events.subscribe` | Chaîne `registration` | Chaîne `subscription` |
| `events.unsubscribe` | Chaîne `subscription` | ID d’abonnement et `active:false` ; idempotent |

Le `Task` Python expose `services()`, `service(id, version=1, **payload)`, `events()`, `subscribe(id, version=1)`, `next_event()` et `unsubscribe(id)`. L’[exemple Host Observer](../../pluginsdk/common/examples/host-observer/README.md) autonome montre la découverte, la lecture du contexte, la livraison d’événements et un rapport exporté.

## Ligne de commande

Préparez l’exemple Workbench Explorer, puis listez et exécutez ses actions :

```powershell
python pluginsdk/gui/examples/workbench-explorer/prepare.py E:/plugins/workbench-explorer
neverd-plugin-host list E:/plugins/workbench-explorer/plugin-developer.json
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json context
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json background
```

La sortie standard porte un enregistrement JSON ; la progression, les diagnostics et le chemin du reçu vont sur stderr. Les codes de sortie sont 0 en cas de succès, 1 pour une tâche de fournisseur en échec ou expirée, 2 pour une erreur de configuration ou de démarrage, et 130 pour une annulation. `--output` doit désigner un nouveau répertoire ; sans lui, la CLI en crée un sous `neverd-plugin-results`. Sans worker ni entrée, seules les actions dont le contexte requis est `none` peuvent s’exécuter. Le même manifeste fonctionne aussi dans la GUI, avec un schéma de commande, des paramètres et des règles d’achèvement identiques.

Le catalogue d’installation se gère sans interface :

```powershell
neverd-plugin-host plugins E:/plugins/catalog.json import E:/plugins/workbench-explorer/plugin.json
neverd-plugin-host plugins E:/plugins/catalog.json list
neverd-plugin-host plugins E:/plugins/catalog.json explain workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json disable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json enable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json remove workbench-explorer
```

La lecture du catalogue ne lance aucun fournisseur, une activation en échec enregistre l’intention demandée avec son diagnostic, et la suppression conserve les fichiers du fournisseur. `neverd-plugin-host tools <plugin.json> <tools.json> --output <new-directory>` accepte des opérations resolve, call, inspect, cancel et release en JSON Lines (voir [Tools](tools-layer.md)) ; les écritures dans le projet exigent `--allow-project-writes` et des commandes déclarées.

## Limites actuelles

Cette série met en œuvre l’hébergement de plugins de processus externes et la bibliothèque Tools indépendante des modèles. La négociation de paquets natifs, l’enregistrement de passes LowIR, MedIR et HighIR et les fournisseurs de projet persistants restent des travaux séparés. L’atelier gère les manifestes de processus ([plugins de processus GUI](gui-plugins.md)) et ne découvre pas encore les catalogues Tools.

NeverD Harness et `neverd-harness gateway --stdio` utilisent la même bibliothèque Tools. Dans le [Centre d’outils](harness-tools.md) de `neverd-harness-gui`, ajoutez un plugin de processus ou un serveur MCP sur stdio, puis autorisez séparément l’accès de Harness et celui des clients externes. Aucun des deux consommateurs ne parcourt automatiquement les projets ni n’importe de plugins depuis le volet des tâches de l’atelier.
