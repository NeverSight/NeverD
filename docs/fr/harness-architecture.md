**Langues** : [English](../harness-architecture.md) | [简体中文](../zh-CN/harness-architecture.md) | [繁體中文](../zh-TW/harness-architecture.md) | [日本語](../ja/harness-architecture.md) | [한국어](../ko/harness-architecture.md) | [Français](harness-architecture.md) | [Deutsch](../de/harness-architecture.md) | [Español](../es/harness-architecture.md) | [Italiano](../it/harness-architecture.md) | [Русский](../ru/harness-architecture.md) | [العربية](../ar/harness-architecture.md)

[← Index de la documentation](README.md)

# Architecture de NeverD Harness et de l’atelier

> [Guide en anglais](../harness-architecture.md)

**Architecture en place, point d’entrée par défaut inchangé.** La même distribution de bureau offre deux entrées indépendantes. Commencez dans Harness si la question porte sur plusieurs fichiers ou sessions. Ouvrez directement l’atelier pour examiner un emplacement connu ou modifier un projet. Chaque fenêtre fonctionne sans l’autre.

## Composants livrés aujourd’hui

| Point d’entrée | Rôle | Limites |
|---|---|---|
| `neverd-harness-gui` et `neverd-harness run` | Gérer les investigations portant sur plusieurs objets, avec leurs objectifs, conversations, éléments de preuve et propositions examinées. | L’[environnement d’exécution de Harness](../../tools/neverd-harness/README.md) gère le projet. Les deux points d’entrée utilisent la conversation sélectionnée, mais pas un même processus en cours d’exécution. |
| `neverd-gui` et `neverd-harness-ui` | Examiner le code, les graphes, les références et les types. Interroger Harness sur la sélection actuelle et revenir à une adresse depuis une réponse. | Le [plugin](gui-plugins.md) est un client, non l’environnement d’exécution. Sa conversation est distincte. Changer de projet annule la requête liée à la session. |
| `neverd`, `neverd-worker` et `libneverd` | Fournir l’analyse en ligne de commande, les sessions des workers et la sémantique du code binaire. | Harness lit normalement les données par l’intermédiaire d’un worker par objet. Le plugin de l’atelier consulte la session active via un pont local. Ce n’est pas le modèle qui définit la sémantique des instructions. |

Le [paquet de bureau](../../tools/neverd-gui/PACKAGING.md) peut être distribué sans Harness. Les deux clients graphiques lancent `neverd-harness serve --stdio` dans des modes de session différents. Utiliser le même exécutable n’implique pas de partager une conversation, un verrou d’écriture ou une autorisation.

Chaque client restaure sa propre conversation. [HarnessProcess](../../tools/neverd-harness/client/HarnessProcess.cpp) rassemble tous les fragments d’une mise à jour volumineuse avant de l’afficher. Le plugin ne reçoit que les champs destinés à l’affichage. Le protocole privé du bureau n’est pas MCP. La passerelle et `neverd-mcp` partagent la [négociation de version](../../tools/common/transport/McpProtocol.h), mais ni les outils ni les autorisations.

**Effort de raisonnement automatique.** En mode automatique, commencez la demande par `ultrathink` pour demander le niveau confirmé le plus élevé pour ce tour. Une citation n’est pas une consigne. Sinon, Harness évalue localement la tâche, le contexte et les résultats des outils. Plusieurs contraintes peuvent justifier un effort élevé sans requête supplémentaire, alors qu’une longue traduction peut demander peu d’effort.

Seule une tâche ambiguë avec au moins deux niveaux disponibles peut entraîner **une évaluation supplémentaire potentiellement payante par tour**. Le modèle actuel évalue par défaut. Pour en choisir un autre sur le même serveur, ouvrez `/advisor`, cochez « Confier l’évaluation de l’effort automatique au conseiller » et enregistrez. Ce choix est indépendant de la consultation automatique. Le modèle principal répond toujours. Un niveau manuel évite l’évaluation. Ni les nouvelles tentatives ni les outils ne la répètent.

L’évaluation ne reçoit que des extraits de la question actuelle et, si possible, de la précédente question de l’utilisateur. Elle n’utilise aucun outil et se limite à 128 jetons de sortie et à 8 secondes. Si le niveau renvoyé est invalide, les règles locales s’appliquent. L’horloge détaille le temps et les jetons de l’évaluation, déjà inclus dans les totaux. Pour une sélection locale uniquement, définissez `NEVERD_HARNESS_LOCAL_EFFORT_ONLY=1` au démarrage.

Si la première étape demande explicitement d’utiliser `read_project_file` et que l’outil et le niveau de conversation habituel sont disponibles, une tâche autrement ambiguë démarre au niveau de conversation habituel sans évaluation supplémentaire. L’interface en indique la raison. Le niveau s’adapte ensuite aux résultats et aux échecs.

Si le chemin est connu, Harness recommande de lire directement le fichier sans lancer une recherche en parallèle. Dans une conversation ordinaire, si les seuls appels d’outils pour cette demande ont été des lectures de fichiers du projet et que toutes ont réussi, Harness invite le modèle à répondre directement si les résultats suffisent. Il peut toujours rechercher des faits manquants ou effectuer les vérifications demandées. Cette consigne ne limite pas le nombre d’appels et ne bloque ni la recherche ni les nouvelles tentatives. Ajoutez `--baseline-cli PATH --paired-rounds 3` au test payant ci-dessous pour comparer le mode automatique hybride de deux versions sur trois tours en alternant leur ordre. `toolSteps` consigne les catégories d’outils par requête au modèle, sans les arguments.

Le test facultatif et payant [`ChatEffort.py --study`](../../tools/neverd-harness/README.md#opt-in-text-quality-trials) compare les modes automatiques local et hybride à quatre niveaux fixes sur des problèmes de raisonnement et des lectures successives de fichiers. Il vérifie la réponse, le contenu et l’ordre des lectures, et comptabilise le temps et les jetons de l’évaluation. La note tient compte de la réponse telle qu’elle est affichée. Si seule une valeur est demandée, le modèle est invité à ne pas ajouter ses calculs en note. Les notes qu’il fournit restent visibles.

Pour une comparaison par paires, vérifiez la réponse affichée et la séquence de lectures avant de comparer la vitesse. Examinez séparément `judgeMs`, `answerMs` et `toolMs`. Éviter une évaluation ne réduit pas toujours les jetons ni les délais les plus longs : un effort plus élevé peut allonger la phase de réponse.

Comparez `p90Ms` et `p95Ms` en plus de la médiane. `atOrAboveP90` inclut tous les tours qui atteignent ou dépassent le seuil. `answerAfterProgressMs` comprend la génération et la transmission, pas seulement le raisonnement. Les rapports par paires distinguent les tâches de texte et de fichiers dans `byWorkload`. N’additionnez pas `p90AnswerQueueMs` et `p90AnswerAfterProgressMs` : ces valeurs peuvent provenir de tours différents.

Dans `auto.vsBaseline`, comparez les nouvelles erreurs et les réponses corrigées. Si `tokenDelta` est positif, la consommation a augmenté.

Dans la conversation principale comme dans le volet latéral, le niveau envoyé avec la dernière demande et sa justification figurent sous la réponse. Si le premier choix était différent, cliquez sur l’horloge pour comparer. Le réglage par défaut du fournisseur signifie qu’aucun niveau explicite n’a été envoyé. Il ne s’agit pas d’une mesure du raisonnement interne du modèle.

## Partager les outils ne partage pas le projet

Le [Centre d’outils](harness-tools.md) permet d’enregistrer une seule fois les serveurs MCP locaux et les plugins de processus admissibles. `ToolHub` sélectionne les sources séparément pour Harness et pour les clients externes via la [couche d’outils](tools-layer.md) existante. Les deux autorisations sont désactivées au départ. L’installation d’un plugin dans l’atelier n’en accorde aucune.

Les clients externes utilisent `neverd-harness gateway --stdio` sans avoir à ouvrir de fenêtre. Ils partagent un catalogue, mais ni les fournisseurs en cours d’exécution, ni les identifiants d’accès, ni les conversations. Pour examiner une entrée précise ou une session de l’atelier explicitement partagée, utilisez [NeverD MCP](../../tools/neverd-mcp/README.md) avec `--file` ou `--attach`. Les deux méthodes d’enregistrement utilisent par défaut le nom `neverd`. Si vous les combinez dans la configuration d’un même client, attribuez un nom distinct à la connexion directe avec `--name`.

L’inspecteur de preuves utilise le worker ou le fournisseur MCP choisi dès la prochaine lecture. Une lecture en cours conserve sa source. Dans le chat du plugin, une adresse saisie dans la question ne suffit pas pour naviguer. Il faut une lecture complète et réussie, avec une adresse résolue par le worker toujours connecté à la même session. Le poste de travail vérifie à nouveau le projet, la session et la révision. Les anciennes preuves restent consultables. Un désassemblage vide ne fournit pas de destination. On peut toujours accéder à une fonction sans références croisées si le worker confirme son adresse dans la même révision.

Harness vérifie que les pages de l’instantané se suivent jusqu’à la fin annoncée. En cas de lacune ou de fin prématurée, seul le début vérifié est conservé et marqué comme partiel. L’inspecteur permet d’ouvrir l’atelier ou de proposer un renommage uniquement pour un [emplacement enregistré et vérifié](../../tools/neverd-harness/runtime/WorkbenchLink.cpp). Le moteur d’exécution relit les preuves à chaque action. Pour un projet ouvert, l’utilisateur approuve la modification dans l’atelier correspondant, qui l’exécute.

Même sans le plugin de chat, le poste de travail annonce ses opérations `handoff` dans `get_info`. Harness vérifie que l’opération et la consultation du reçu sont prises en charge avant d’enregistrer une intention d’écriture. Si l’ouverture hors ligne renvoie `project_locked` avant toute écriture, le renommage reste en attente (`pending`) pour examen dans le poste de travail. Si la réponse à une écriture en direct se perd, consultez le reçu sans répéter l’écriture.

## Passer d’une fenêtre à l’autre sans modèle

1. **Ouvrir une preuve.** Dans [l’inspecteur](../../tools/neverd-harness-gui/ui/EvidenceView.qml), cherchez une fonction par son nom avec le processus natif et ouvrez-la dans l’atelier NeverD. Le [lien](gui.md) utilise l’adresse relative résolue et la vue, pas la requête. Après déplacement ou si plusieurs projets ont les mêmes octets, choisissez la destination. Une autre version est refusée. Si la révision ou la position reste incertaine, seule la preuve historique s’affiche.
2. **Renvoyer une observation.** Sélectionnez le code, saisissez la question dans le module et choisissez ↗ au lieu d’Envoyer. Vérifiez l’enquête, la conversation, l’adresse, la sélection et l’identifiant de la preuve. La confirmation complète le brouillon sans appeler de modèle. Une annulation ou un changement de projet ne transfère rien. Discussions privées, identifiants et autorisations restent séparés.
3. **Examiner un renommage.** Proposez un nom depuis la preuve à l’entrée de la fonction. Dans Modifications, choisissez de vérifier dans l’atelier. La discussion intégrée ne propose pas `propose_change`. La [commande contrôlée](https://github.com/NeverSight/NeverD/issues/2206) exige le projet correspondant enregistré à côté du fichier, sans modification en attente. Comparez les deux noms et la preuve avant validation. Traitez les annotations séparément et actualisez la preuve. En cas de réponse perdue, vérifier le reçu ne lit que le nom et l’historique. Annulation uniquement si la dernière entrée correspond.

Par exemple, le fait qu’une fonction n’accepte que les valeurs 1 et 2 pour un octet ne prouve pas que cet octet désigne une « version ». Distinguez le contrôle observé de son interprétation. Une référence valide confirme la source, pas la conclusion de l’analyste.

## Critères d’acceptation et décision produit

Testez l’aller-retour avec un fichier d’entrée renommé, une autre version compilée, deux projets portant sur des octets identiques, une modification intermédiaire et une réponse perdue. Vérifiez qu’une modification refusée laisse le projet intact, qu’une modification acceptée peut être annulée si elle se trouve toujours en tête de l’historique et qu’un client de la passerelle n’obtient aucun accès à l’investigation.

Comparez l’analyse dans l’atelier seul, l’assistant intégré, un agent externe utilisant le même moteur et l’espace de travail Harness relié à l’atelier. Mesurez le temps nécessaire pour obtenir une réponse correcte et vérifiée de façon indépendante, le nombre de modifications erronées acceptées, le temps de reprise le lendemain et le coût du modèle. Présentez séparément les résultats des tâches portant sur une seule fonction et de celles qui couvrent plusieurs objets. Ne changez le point d’entrée par défaut que si les résultats le justifient. Cette architecture ne nécessite ni nouveau moteur, ni démon global, ni second processus d’écriture pour le projet, ni programme d’installation distinct.

Copiez la [fiche CSV vierge](../../tools/neverd-harness/tests/fixtures/handoff-study-template.csv) pour chaque participant et attribuez un numéro de bloc anonyme distinct à chacun. Utilisez [HandoffStudy.py](../../tools/neverd-harness/tests/HandoffStudy.py) pour synthétiser les relevés. Les mesures manquantes sont indiquées par `NA`. Aucun résultat d’essai avec des participants n’est fourni.
