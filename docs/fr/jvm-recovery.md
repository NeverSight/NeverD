**Langues** : [English](../jvm-recovery.md) | [简体中文](../zh-CN/jvm-recovery.md) | [繁體中文](../zh-TW/jvm-recovery.md) | [日本語](../ja/jvm-recovery.md) | [한국어](../ko/jvm-recovery.md) | [Français](jvm-recovery.md) | [Deutsch](../de/jvm-recovery.md) | [Español](../es/jvm-recovery.md) | [Italiano](../it/jvm-recovery.md) | [Русский](../ru/jvm-recovery.md) | [العربية](../ar/jvm-recovery.md)

[← Index de la documentation](README.md)

# Récupération de classes Java et de JAR

Déposez le fichier dans [l’atelier](gui.md) pour lire côte à côte le code source et les instructions d’origine.

> Cette page résume le [guide anglais](../jvm-recovery.md). Elle conserve les commandes, la couverture par version, la sélection des membres, les états de résultat, les points d’entrée du SDK et les limites ; les preuves par version, les procédures de qualification et les mesures restent dans le guide anglais.

`neverd java` lit les fichiers class, les JAR et le code source Java UTF-8 joint. Le moteur suit la version du format de classe de l’entrée et ne nécessite aucune installation de JVM. La CLI, le SDK C, le worker et l’atelier de bureau partagent le rapport `language-recovery-v1` et les mêmes diagnostics par méthode.

```sh
neverd java library.jar --inventory --release=17
neverd java library.jar --release=17 --class=example/Calculator --method='sum(II)I'
neverd java library.jar --release=17 --class=example/Calculator --method='sum(II)I' --view=ir
neverd java library.jar --component=4 --view=bytecode
neverd java Example.class --dependency=interfaces.jar --dependency=base.jar --json -o report.json
```

## Couverture par version

| Profil de classe | Couverture |
| --- | --- |
| 45.0–45.3 (Java 1.0 / 1.1) | Longueurs `Code` courtes des premières versions et sortie réelle de compilateur, y compris le bytecode antérieur aux stack maps ; l’arithmétique, le flot de contrôle et le catch typé des exemples sont reconstruits en Java |
| 46–65 (Java 1.2–21) | Une classe de compilateur par version majeure, dont les sorties natives 8, 11, 17 et 21 ; IR typé, remontée en Java méthode par méthode et qualification du comportement |
| 66–71 (Java 22–27) | Une classe de compilateur par version majeure, avec le même sous-ensemble et la même qualification |
| Préversion | À partir de la version majeure 56, la version mineure 65535 exige la version d’exécution correspondante, indiquée explicitement, et `--enable-preview` ; la mineure 0 sélectionne le bytecode ordinaire |
| Métadonnées Kotlin 1.9.0 et 2.4.0 | Deux versions de métadonnées enregistrées dans des classes de version majeure 61 ; la vue d’une méthode applique la sémantique JVM et un rendu Java |

Une version de format de classe identifie un format, pas une version du langage : un en-tête 45.3 peut désigner Java 1.0 ou 1.1, et des compilateurs récents peuvent cibler d’anciens formats. La reconnaissance, l’inventaire, le décodage, la remontée typée et la récupération Java ont des résultats distincts, et une version majeure future produit un diagnostic de version. Les règles formelles figurent dans la [spécification de la JVM](https://docs.oracle.com/javase/specs/jvms/se27/html/jvms-4.html).

## Sélection des membres et preuves

- La vue JAR par défaut sélectionne les entrées de base. Avec une version d’exécution explicite et l’attribut `Multi-Release` activé dans le manifeste principal, chaque chemin logique retient la variante éligible la plus élevée : une requête Java 17 peut ainsi sélectionner une entrée de `META-INF/versions/11/`. Toutes les variantes physiques restent visibles avec leur chemin de membre et leur étendue stockée, et chaque fichier lisible porte le SHA-256 de ses octets décompressés. Un sélecteur de composant permet d’inspecter une entrée non sélectionnée. Le traitement des archives suit la [spécification JAR](https://docs.oracle.com/en/java/javase/26/docs/specs/jar/jar.html).
- L’identité d’une classe découle de l’entrée, de l’artefact englobant, du membre physique, de la variante, de la version d’exécution demandée et du nom interne ; les méthodes utilisent le nom brut et le descripteur. Les lignes d’instruction portent les PC relatifs à la méthode, les offsets physiques, les successeurs et les lignes Java associées. La table des numéros de ligne d’origine, la table des variables locales et les signatures génériques restent accessibles séparément, tandis que les noms de paramètres et de variables locales affichés sont des substituts déterministes.
- Des options `--dependency` répétées fournissent des fichiers class ou des JAR locaux, dans l’ordre. Le graphe de composants enregistre les définitions manquantes, les candidats ambigus et leur ordre ; lorsqu’une définition nécessaire manque ou est ambiguë, le frontal typé laisse la question de l’assignabilité non résolue. La réflexion, le chargement de bibliothèques et l’édition de liens dynamique restent des arêtes non résolues explicites. Les méthodes d’amorçage, les initialiseurs statiques et les chargeurs de classes ne sont jamais exécutés.

## Vues de méthode et résultats

- La vue bytecode affiche les instructions décodées, les références du pool de constantes, les gestionnaires dans l’ordre de répartition et les emplacements d’origine. L’IR typé suit les variables locales, les identités d’allocation et de constructeur, les fusions et les successeurs normaux et exceptionnels. Une méthode mal formée ou non prise en charge conserve son propre diagnostic et la dernière vue disponible, et les autres méthodes restent accessibles.
- Le moteur de rendu Java gère les expressions qualifiées, les effets sur les champs, les constructeurs, les branches et boucles structurées, les régions switch, les catch typés uniques, ainsi que les lambdas SAM entières et la concaténation de chaînes prises en charge. Les régions de moniteur générales, les sous-routines héritées, les jointures complexes, le nettoyage à plusieurs gestionnaires, try-with-resources et les appels dynamiques non pris en charge restent couverts par le bytecode ou l’IR.
- Une ligne `reconstructed_source` contient le Java généré pour une méthode, `extracted_source` le texte d’origine joint, et `disassembly_only` les preuves décodées, éventuellement avec IR typé. Un composant ou un travail peut signaler `partial_reconstruction`, `malformed`, `budget_exceeded`, `unsupported` ou `cancelled`, avec la raison et le décalage d’entrée lorsqu’ils sont disponibles. Les annotations Kotlin conservent leur propre version de métadonnées et leurs valeurs ; voir la [documentation des métadonnées Kotlin](https://kotlinlang.org/docs/metadata-jvm.html).
- Dans l’atelier de bureau, ouvrez **Palette de commandes → Examiner les classes JVM et les JAR…**, choisissez une version, puis un membre physique et une clé de méthode brute. Les onglets présentent le Java, le bytecode, l’IR typé et les preuves sur l’artefact. Sélectionner une instruction localise sa ligne source, et sélectionner une ligne source met en évidence ses instructions. La copie s’applique à l’onglet actif, les exports créent un nouveau fichier et l’export d’un rapport complet inclut les onglets non ouverts.

## SDK et limites

- Le point d’entrée C est `neverd_jvm_recover_json_v1(path, options_json, stop, context)` ; libérez la chaîne renvoyée avec `neverd_free_string`. L’opération du worker est `jvm_recover`, avec un chemin et les mêmes options. Les sélecteurs sont `release`, `preview`, `inventory`, `class`, `method`, `component` et `dependencies` (ordonnées). Un index borné, local au processus, sert les requêtes de méthode successives lorsque les empreintes de contenu, les noms et l’ordre des entrées, la vue d’exécution et les limites d’admission sont identiques.
- Les limites par défaut sont de 32 Mio d’entrée, dépendances comprises, 64 Mio d’archives décompressées, 4 Mio par membre de classe ou de source, 4 096 composants, 32 dépendances et 4 Mio de rapport. Les options du SDK permettent de réduire `max_member_bytes`, `max_expanded_bytes`, `max_method_work` et `max_job_items`.
- Le lecteur d’archives accepte le cadrage ZIP32 sur un seul disque, les entrées stockées et deflate. Les conteneurs ZIP64 et multi-disques donnent des diagnostics explicites, et les archives imbriquées restent opaques. Une erreur globale de conteneur rejette le conteneur, tandis que les erreurs par membre conservent des résultats indépendants. L’annulation est vérifiée aux frontières de fichier et d’analyse, ainsi que pendant l’analyse du bytecode.
- Les fixtures de `unittests/jvm/fixtures` enregistrent les sources propres, les options de compilation, les empreintes et les observations indépendantes de `javap -v -p -c -s`. `qualify.py` les régénère à partir des chaînes d’outils locales (`--jdk8`, `--jdk11`, `--jdk17`, `--jdk21`, `--current`, `--ecj`, `--kotlin` répétable), et `qualify_behavior.py` exécute les builds d’origine et récupéré dans le même banc de test. L’analyse en production ne lit que les octets de l’artefact.
