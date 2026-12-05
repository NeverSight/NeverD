**Langues** : [English](../process-plugin-sdk.md) | [简体中文](../zh-CN/process-plugin-sdk.md) | [繁體中文](../zh-TW/process-plugin-sdk.md) | [日本語](../ja/process-plugin-sdk.md) | [한국어](../ko/process-plugin-sdk.md) | [Français](process-plugin-sdk.md) | [Deutsch](../de/process-plugin-sdk.md) | [Español](../es/process-plugin-sdk.md) | [Italiano](../it/process-plugin-sdk.md) | [Русский](../ru/process-plugin-sdk.md) | [العربية](../ar/process-plugin-sdk.md)

[← Index de la documentation](README.md)

# SDK de plugins de processus externes

> Cette page résume le [guide en anglais](../process-plugin-sdk.md). Elle conserve le cycle de vie d’un fournisseur, les limites du protocole, les règles sur les résultats et les artefacts, les exemples fournis et la commande de vérification.

Les fournisseurs externes sont des programmes autonomes. L’assistant Python `pluginsdk/gui/neverd_gui_plugin.py` demande Python 3.8+ et la seule bibliothèque standard. Le nom de manifeste `neverd.gui-plugin.v1` est conservé pour la compatibilité. Le protocole de processus ne dépend ni de Qt ni de Python embarqué : n’importe quel langage, y compris un exécutable C++ construit à part, peut implémenter le même format de trames.

## Cycle de vie d’un fournisseur

- L’hôte lance l’exécutable et la liste d’arguments du manifeste sans passer par un shell. Une trame est une longueur de quatre octets en gros-boutiste suivie d’un JSON UTF-8 imbriqué sur 64 niveaux au plus.
- Le fournisseur envoie d’abord `hello`, puis l’hôte envoie une invocation `start` capturée. La progression, les journaux, les requêtes et leurs réponses portent l’identité exacte de la tâche. Le fournisseur envoie ensuite un seul `result` et se termine. `run(handler)` gère cet échange. Réservez la sortie standard aux trames du protocole.
- La sortie et l’annulation terminent tout l’arbre de processus du fournisseur : son job Windows ou son groupe de processus POSIX. Un descendant POSIX qui ouvre sa propre session ou son propre groupe est hors de cet arbre ; s’il tient encore les tubes du fournisseur une seconde après la fin de celui-ci, la tâche échoue.
- `Task` expose le contexte, les paramètres validés, le répertoire de sortie, la progression, les journaux, les requêtes déclarées, les services et les abonnements aux événements. Les échecs de requête conservent leur statut structuré et leur code d’erreur. Les requêtes obligatoires doivent propager les échecs ; les sections facultatives peuvent signaler explicitement une limite de couverture.

## Résultats et artefacts

Les résultats contiennent des vues texte, tableau ou graphe et des descripteurs d’artefacts. Les artefacts sont résolus dans le répertoire de sortie de la tâche, utilisent des chemins relatifs et lient l’empreinte SHA-256 du fichier. Les échappées vers la racine ou un répertoire voisin, les échappées par lien symbolique et les chemins de reçu réservés sont refusés, y compris avec Python 3.8. Les candidats de sections d’analyse restent des opérations d’écriture explicites de l’hôte, selon le contrat existant du SDK ; un fournisseur ne modifie jamais l’entrée lui-même.

## Exemples indépendants

- Workbench Explorer (`pluginsdk/gui/examples/workbench-explorer`) produit des rapports de fonctions, des tableaux d’instructions, des vues du CFG et des artefacts exportables. Son manifeste de développement distinct illustre les paramètres, la progression en arrière-plan, la gestion des échecs et les candidats d’ajout d’images.
- Host Observer (`pluginsdk/common/examples/host-observer`) découvre et invoque les services de l’hôte et observe les événements du contexte de projet.
- Tool Roundtrip (`pluginsdk/common/examples/tool-roundtrip`) fournit des déclarations d’actions et un appelant déterministe pour le consommateur de Tools, que fournissent les couches Tools et CLI distinctes.

Chaque script prepare copie le paquet complet du fournisseur et enregistre l’exécutable Python exact : l’exemple peut ainsi tourner hors de l’arborescence des sources, sans `PYTHONPATH` ni installation embarquée du SDK. Les requêtes de rapport de Workbench exigent un projet chargé, que fournissent le worker et les adaptateurs GUI/CLI ; le fournisseur ne lie pas le moteur d’analyse.

## Vérification

```sh
python -m unittest discover -s pluginsdk/gui/tests -v
```

`NeverDProcessPluginSDK` enregistre la même suite dans la build de test NPH. Lancez-la avec chaque interpréteur pris en charge que vous qualifiez. La suite exerce le découpage des trames, les identités de tâche, les erreurs, les services et événements, le confinement des artefacts et la construction des rapports d’exemple, sans charger le moteur d’analyse.
