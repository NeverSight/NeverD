**Langues** : [English](../gui-plugins.md) | [简体中文](../zh-CN/gui-plugins.md) | [繁體中文](../zh-TW/gui-plugins.md) | [日本語](../ja/gui-plugins.md) | [한국어](../ko/gui-plugins.md) | [Français](gui-plugins.md) | [Deutsch](../de/gui-plugins.md) | [Español](../es/gui-plugins.md) | [Italiano](../it/gui-plugins.md) | [Русский](../ru/gui-plugins.md) | [العربية](../ar/gui-plugins.md)

[← Index de la documentation](README.md)

# Plugins de processus GUI

> Cette page résume le [guide en anglais](../gui-plugins.md). Elle conserve le gestionnaire de plugins, le manifeste, le protocole de processus, le cycle de vie des tâches, les vues de résultat et les limites ; les modules GUI natifs, les réglages des menus contextuels, l’import de code généré et la démonstration pas à pas restent dans le guide en anglais.

Les plugins de processus GUI ajoutent des commandes externes à l’atelier sans lier leur code à NeverD. Un fournisseur peut être écrit dans n’importe quel langage qui implémente le protocole ci-dessous. L’atelier exécute les fournisseurs via [NPH](plugin-host.md), l’hôte que la CLI `neverd-plugin-host` utilise aussi, et aucun objet C++ du moteur ni widget Qt ne franchit la frontière du fournisseur. Cela reste distinct des [plugins natifs et Python du moteur](plugins.md).

## Gestionnaire de plugins et tâches

Choisissez **Plugins → Gestionnaire de plugins…**, puis **Importer un plugin…** et sélectionnez le manifeste. Le gestionnaire liste les plugins installés avec leur version, leur réglage d’activation enregistré et leur état d’activation ; sélectionnez une ligne pour voir son ID stable, le chemin de son manifeste et ses diagnostics. **Désactiver** annule le travail actif et en file d’attente tout en conservant l’installation, **Activer** lie une nouvelle génération de composant, **Réessayer l’activation** relit un manifeste réparé et **Désinstaller** oublie l’installation. La lecture de la liste ne lance jamais de processus fournisseur. Les enregistrements sont conservés d’un lancement à l’autre, et `--process-plugin` (ou `--plugin`) charge un manifeste au démarrage.

**Tâches et résultats des plugins** rouvre le volet des tâches. Il démarre masqué et s’ouvre quand une commande de plugin s’exécute. L’historique des tâches est regroupé par nom de plugin et par ID de plugin stable, et **Afficher le journal** révèle le journal conservé de la tâche sélectionnée.

Un plugin GUI natif peut aussi monter ses propres Qt Widgets dans l’atelier : importez son `plugin.json`, sélectionnez-le et choisissez **Activer**. L’activation charge le module ; n’activez donc que des modules de confiance. L’[en-tête du SDK GUI](../../pluginsdk/gui/GuiPluginUi.h) déclare le contrat `neverd.gui-ui.v1` ; construisez le module avec les mêmes Qt, chaîne d’outils C++, architecture et configuration de build que l’atelier.

## Manifeste v1

Le schéma racine est `neverd.gui-plugin.v1` :

| Champ | Contrat |
| --- | --- |
| `id`, `name`, `version` | ID unique en minuscules, nom affiché, chaîne de version du fournisseur |
| `program` | Exécutable en chemin absolu, fichier relatif au manifeste, ou nom d’exécutable résolu dans le PATH à l’import |
| `arguments` | Tableau de chaînes explicite, jamais une commande shell ; le répertoire de travail est celui du manifeste |
| `queries` | Sous-ensemble déclaré de `metadata/functions/disasm/decompile/cfg/xrefs/strings/bytes/imports/resolve/analysis_sections` |
| `icon` | Icône facultative du groupe de plugins : `builtin:extensions` ou un fichier local relatif au manifeste |
| `actions` | 1 à 32 entrées avec `id,title,context`, et en option `context_menu,icon,parameters,timeout_ms` |

Le `context` d’une action vaut `none`, `project`, `address` ou `function`. Les actions apparaissent dans le menu Plugins et dans la palette de commandes, et `context_menu:true` les ajoute aux menus contextuels du désassemblage et du code. Les ID d’action deviennent `plugin.<plugin-id>:<action-id>`. Les champs de paramètre ont `id,title,type,default` ; les types sont `string` (jusqu’à 4096 caractères), `boolean`, un `integer` borné et `choice` (jusqu’à 32 chaînes distinctes).

Limites : manifeste de 64 Kio, 16 plugins installés, 32 arguments ou définitions d’action, 16 champs de paramètre, 8 jobs non terminés et 64 lignes d’historique en mémoire.

## Contexte capturé et requêtes

`start.context` porte l’identité du projet et, quand ils sont disponibles, l’adresse courante, la fonction et le texte sélectionné. Un fournisseur envoie des requêtes en lecture seule déclarées, avec un ID de requête unique, et l’hôte les achemine vers le worker avec la révision exacte capturée ([protocole du worker](../../tools/neverd-worker/PROTOCOL.md)). Les opérations non déclarées échouent, il n’existe aucune commande d’annotation, de renommage, de correctif ni d’ouverture, et 16 requêtes au plus peuvent être en attente. Un changement de session ou de projet rend les jobs inachevés obsolètes et arrête leur fournisseur.

## Protocole de processus v1

Les messages utilisent une longueur non signée de quatre octets en gros-boutiste suivie de JSON UTF-8, 1 Mio au plus par trame. La sortie standard ne porte que des messages du protocole ; utilisez `log` ou stderr pour les diagnostics. Chaque message inclut `protocol:1`.

1. Le fournisseur envoie `{type:"hello",protocol:1}` dans les cinq secondes et ne démarre aucun travail avant de recevoir `start`.
2. L’hôte envoie `start` avec `task_id,action,context,parameters,output_dir`.
3. Le fournisseur peut envoyer `progress`, `log` ou `query` ; chacun porte `task_id`.
4. Le fournisseur envoie exactement un `result` ou un `error`, puis se termine. Un résultat n’est publié qu’après une sortie réussie, un cadrage complet, la propriété de la session courante et les vérifications des artefacts.

| Message | Champs en plus de `protocol,type,task_id` |
| --- | --- |
| `progress` | `progress:{label,done?,total?}` ; les compteurs sont des entiers positifs ou nuls et `done≤total` ; le total peut être omis quand il est inconnu |
| `log` | `text`, jusqu’à 8192 caractères |
| `query` | `id,operation,payload` |
| `query_reply` de l’hôte | `id,reply`, où reply est l’enveloppe de réponse du worker |
| `result` | `result:{views:[],artifacts?:[],image_addition?:object}` |
| `error` | `message` |

Un job peut contenir au plus 10000 messages, 16 Mio de sortie de protocole et 64 Kio de journaux et de stderr cumulés. Le délai d’expiration par défaut d’une action est de 60000 ms, et un manifeste peut choisir de 100 à 3600000 ms.

## Tâches et résultats

Les jobs s’exécutent en série : `queued → starting → running → succeeded/failed`, avec les états terminaux supplémentaires `cancelled`, `timed_out` et `stale`. L’annulation de la version 1 termine le fournisseur, via un objet Job sous Windows et un groupe de processus distinct sous Unix ; il n’existe pas de message d’annulation coopérative. Fermer un dock de résultat n’annule pas le travail.

Un résultat contient au plus 16 vues : `text` (texte brut jusqu’à 262144 caractères), `table` (jusqu’à 16 colonnes et 512 lignes ; Entrée ou un double-clic suit l’adresse facultative) et `graph` (jusqu’à 128 nœuds et 512 arêtes). Jusqu’à 16 `artifacts` sont des enregistrements `{title,path,sha256}` dont les chemins sont relatifs au répertoire du job. Les fichiers pèsent 64 Mio au plus, leurs octets sont vérifiés avant publication et export, et un export copie vers un nouveau fichier puis vérifie son empreinte. Un fournisseur peut proposer un `image_addition`, que l’utilisateur importe avec **Importer le code dans l’image** ; il est appliqué via l’[API des sections d’analyse](analysis-sections.md).

## Développement et vérification

Assistant du fournisseur et source exécutable : [SDK GUI](../../pluginsdk/gui/README.md) et [Workbench Explorer](../../pluginsdk/gui/examples/workbench-explorer/README.md).

```sh
python -m unittest discover -s pluginsdk/gui/tests -v
python scripts/build.py build-gui --target neverd-gui-plugin-tests --parallel 4
ctest --test-dir build-gui -R '^NeverDGuiPlugins$' --output-on-failure
```

Les tests hors écran n’établissent ni le comportement réel du clavier et des lecteurs d’écran, ni celui de l’empaquetage par plateforme sur un vrai bureau ; ils demandent leur propre validation.
