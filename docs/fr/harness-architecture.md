**Langues** : [English](../harness-architecture.md) | [简体中文](../zh-CN/harness-architecture.md) | [繁體中文](../zh-TW/harness-architecture.md) | [日本語](../ja/harness-architecture.md) | [한국어](../ko/harness-architecture.md) | [Français](harness-architecture.md) | [Deutsch](../de/harness-architecture.md) | [Español](../es/harness-architecture.md) | [Italiano](../it/harness-architecture.md) | [Русский](../ru/harness-architecture.md) | [العربية](../ar/harness-architecture.md)

[← Index de la documentation](README.md)

# Architecture de NeverD Harness et de l’atelier

> [Guide en anglais](../harness-architecture.md)

**Proposition, sans modification des réglages par défaut.** Conserver une seule distribution de bureau avec deux points d’entrée. Commencez une investigation dans Harness si la question porte sur plusieurs fichiers ou sessions. Ouvrez directement l’atelier si vous connaissez déjà l’emplacement à examiner ou souhaitez modifier un projet. Pour travailler de façon autonome dans l’une des fenêtres, il ne devrait pas être nécessaire de garder l’autre ouverte.

## Composants livrés aujourd’hui

| Point d’entrée | Rôle | Limites |
|---|---|---|
| `neverd-harness-gui` et `neverd-harness run` | Gérer les investigations portant sur plusieurs objets, avec leurs objectifs, conversations, éléments de preuve et propositions examinées. | L’[environnement d’exécution de Harness](../../tools/neverd-harness/README.md) gère le projet. Les deux points d’entrée utilisent la conversation sélectionnée, mais pas un même processus en cours d’exécution. |
| `neverd-gui` et `neverd-harness-ui` | Examiner le code, les graphes, les références et les types. Interroger Harness sur la sélection actuelle et revenir à une adresse depuis une réponse. | Le [plugin](gui-plugins.md) est un client, non l’environnement d’exécution. Sa conversation est distincte. Changer de projet annule la requête liée à la session. |
| `neverd`, `neverd-worker` et `libneverd` | Fournir l’analyse en ligne de commande, les sessions des workers et la sémantique du code binaire. | Harness lit normalement les données par l’intermédiaire d’un worker par objet. Le plugin de l’atelier consulte la session active via un pont local. Ce n’est pas le modèle qui définit la sémantique des instructions. |

Le [paquet de bureau](../../tools/neverd-gui/PACKAGING.md) peut être distribué sans Harness. Les deux clients graphiques lancent `neverd-harness serve --stdio` dans des modes de session différents. Utiliser le même exécutable n’implique pas de partager une conversation, un verrou d’écriture ou une autorisation.

## Partager les outils ne partage pas le projet

Le [Centre d’outils](harness-tools.md) permet d’enregistrer une seule fois les serveurs MCP locaux et les plugins de processus admissibles. `ToolHub` sélectionne les sources séparément pour Harness et pour les clients externes via la [couche d’outils](tools-layer.md) existante. Les deux autorisations sont désactivées au départ. L’installation d’un plugin dans l’atelier n’en accorde aucune.

Les clients externes utilisent `neverd-harness gateway --stdio` sans avoir à ouvrir de fenêtre. Ils partagent un catalogue, mais ni les fournisseurs en cours d’exécution, ni les identifiants d’accès, ni les conversations. Pour examiner une entrée précise ou une session de l’atelier explicitement partagée, utilisez [NeverD MCP](../../tools/neverd-mcp/README.md) avec `--file` ou `--attach`. Les deux méthodes d’enregistrement utilisent par défaut le nom `neverd`. Si vous les combinez dans la configuration d’un même client, attribuez un nom distinct à la connexion directe avec `--name`.

## Passage proposé entre les deux interfaces

1. **Ouvrir un élément de preuve à sa source.** Aujourd’hui, le [bouton de la vue des preuves](../../tools/neverd-harness-gui/ui/EvidenceView.qml) ne transmet que l’identifiant de l’objet. Retrouvez l’élément enregistré dans le projet d’analyse visé. Réutilisez les [liens de l’atelier](gui.md) avec l’empreinte du fichier d’entrée, une adresse relative vérifiée et la vue demandée. Refusez toute autre version compilée. Si plusieurs projets peuvent convenir, demandez à l’analyste de choisir. Si l’emplacement ou la révision ne peut pas être vérifié, affichez l’enregistrement historique plutôt que de deviner.
2. **Poursuivre dans une investigation.** Laissez l’analyste choisir la destination et prévisualiser la question, la sélection et les éléments de preuve à transférer. Préservez leur provenance et leur périmètre. Ne fusionnez jamais des conversations privées ou des autorisations au seul motif que deux objets ont la même empreinte. Une annulation doit laisser la destination intacte.
3. **Examiner les modifications sans fermer l’atelier.** Aujourd’hui, une conversation liée à la session ne peut pas utiliser `propose_change`, et un processus d’écriture autonome doit attendre que l’atelier libère son verrou. Réutilisez la procédure de renommage avec validation décrite dans [#2206](https://github.com/NeverSight/NeverD/issues/2206). Affichez les deux noms, la justification et les éléments de preuve. N’enregistrez pas les modifications sans rapport avec le renommage. Après approbation, le processus qui détient le verrou d’écriture vérifie à nouveau l’entrée, la révision et l’ancienne valeur, enregistre une seule fois et renvoie un accusé de réception. Refusez les modifications fondées sur un état périmé. Ne relancez pas une écriture dont le résultat est incertain et n’annulez pas une modification si d’autres sont intervenues depuis.

Par exemple, le fait qu’une fonction n’accepte que les valeurs 1 et 2 pour un octet ne prouve pas que cet octet désigne une « version ». Distinguez le contrôle observé de son interprétation. Une référence valide confirme la source, pas la conclusion de l’analyste.

## Critères d’acceptation et décision produit

Testez l’aller-retour avec un fichier d’entrée renommé, une autre version compilée, deux projets portant sur des octets identiques, une modification intermédiaire et une réponse perdue. Vérifiez qu’une modification refusée laisse le projet intact, qu’une modification acceptée peut être annulée si elle se trouve toujours en tête de l’historique et qu’un client de la passerelle n’obtient aucun accès à l’investigation.

Comparez l’analyse dans l’atelier seul, l’assistant intégré, un agent externe utilisant le même moteur et l’espace de travail Harness relié à l’atelier. Mesurez le temps nécessaire pour obtenir une réponse correcte et vérifiée de façon indépendante, le nombre de modifications erronées acceptées, le temps de reprise le lendemain et le coût du modèle. Présentez séparément les résultats des tâches portant sur une seule fonction et de celles qui couvrent plusieurs objets. Ne changez le point d’entrée par défaut que si les résultats le justifient. Cette proposition ne nécessite ni nouveau moteur, ni démon global, ni second processus d’écriture pour le projet, ni programme d’installation distinct.
