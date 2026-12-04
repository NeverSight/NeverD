**Langues** : [English](../memory-safety-scan.md) | [简体中文](../zh-CN/memory-safety-scan.md) | [繁體中文](../zh-TW/memory-safety-scan.md) | [日本語](../ja/memory-safety-scan.md) | [한국어](../ko/memory-safety-scan.md) | [Français](memory-safety-scan.md) | [Deutsch](../de/memory-safety-scan.md) | [Español](../es/memory-safety-scan.md) | [Italiano](../it/memory-safety-scan.md) | [Русский](../ru/memory-safety-scan.md) | [العربية](../ar/memory-safety-scan.md)

[← Index de la documentation](README.md)

# Analyse de sûreté mémoire native

> Cette page résume le [guide anglais](../memory-safety-scan.md). Elle conserve les commandes, les champs du rapport, les codes de sortie, les cibles ELF prises en charge et les limites ; les compteurs détaillés et les règles de preuve d’Audit restent dans le guide anglais.

Lancez l’analyse statique sur un binaire dont vous êtes propriétaire ou que vous êtes autorisé à évaluer. Par défaut, elle vérifie la durée de vie des objets, l’initialisation, les bornes et les chaînes de format.

```sh
neverd scan program -o scan.json
neverd scan program --analyzer=audit
neverd scan program --analyzer=hunt --max-paths=32
```

Si vous copiez une build macOS, conservez `neverd` avec sa `libneverd.dylib` correspondante. La CLI cherche le SDK dans son propre répertoire, de sorte que la paire copiée s’exécute directement.

Dans l’atelier de bureau, ouvrez le binaire et choisissez **Options → Analyse → Analyse de la sûreté mémoire**. Sélectionnez les analyseurs, puis cliquez sur **Analyser**. La ligne d’état de chaque analyseur indique sa couverture. Sélectionnez un constat pour examiner sa portée, ses preuves et sa source. Avec les mêmes entrées et les mêmes réglages, la CLI et l’atelier produisent le même rapport.

## Pointeurs de données

`neverd scan binary --data-ptr` écrit un rapport JSON `neverd.data-ptr-scan` v1 sur la sortie standard ou dans `-o file`. Le chargeur natif choisit l’ISA, l’ABI, la largeur des pointeurs et l’ordre des octets. PE/COFF et ELF utilisent `.data` ; Mach-O utilise `__data`.

- `code_references` compte les instructions distinctes ayant une référence récupérée en lecture, en écriture ou d’adresse vers `.data`. Une instruction qui lit et écrit le même objet compte une seule fois. `incomplete_functions` compte les fonctions visitées dont le décodage est incomplet ou qui contiennent une instruction non levée ; leurs références récupérées sont tout de même prises en compte.
- `data_pointers` compte les emplacements pleine largeur de `.data`, adossés au fichier, dont la relocalisation se résout dans une section de données lisible et non exécutable. Des emplacements distincts peuvent pointer vers le même objet, et supprimer les relocalisations peut réduire ce nombre même si les octets stockés restent identiques.

Les références de code exigent une adresse récupérable dans une fonction découverte. Les chargements passant par des tables de pointeurs modifiables, comme les accès via la GOT dans le code PIC MIPS et PowerPC, peuvent laisser l’adresse finale inconnue, et une image strippée peut perdre les frontières de fonctions. Consultez `functions_scanned` en même temps que les compteurs. Pour MIPS, RISC-V et PowerPC, analysez des images ELF liées.

Le succès renvoie 0. Une section de données absente, une analyse annulée ou une option de sûreté mémoire incompatible renvoie 1. Les appelants du SDK peuvent utiliser `neverd_session_data_ptr_scan_json` ou, en Python, `Session.scan_data_pointers()`.

## Lire un rapport

Au niveau supérieur, `schema` vaut `neverd.memory-safety-scan` et `schema_version` vaut `1`. Le rapport consigne le format et l’architecture de l’image, un verdict agrégé, deux synthèses d’analyseur et une liste de constats regroupés. Voir le [schéma JSON](../memory-safety-scan-v1.schema.json).

Chaque observation de `findings[].observations` indique son `analyzer` et porte le `finding` complet, avec l’origine des symboles, l’atteignabilité et les preuves. Les groupes identifient une `property`, une `location` dans l’image chargée et le `scope` analysé. Des propriétés ou des portées distinctes sur une même instruction forment des groupes séparés.

| État de l’analyseur | Signification |
| --- | --- |
| `completed` | L’analyseur a terminé son inventaire. Certaines propriétés peuvent rester `UNKNOWN`. |
| `disabled` | L’appelant a choisi l’autre analyseur. |
| `canceled` | Un point de contrôle d’annulation a arrêté l’analyseur. |
| `unsupported` | L’entrée ou le levage récupéré ne permettait pas l’analyse demandée. La synthèse en donne la raison. |
| `budget_exhausted` | Une limite de levage ou d’analyse a écourté la couverture. |
| `failed` | La requête ou l’analyseur a échoué. La synthèse porte un diagnostic. |

`coverage_complete` signifie que tous les analyseurs **sélectionnés** ont terminé leur inventaire dans le budget. `ok` signifie qu’au moins un analyseur a terminé sa passe ou produit des observations avant de s’arrêter. Tout constat `UNSAFE` établi donne le code de sortie **2**, même si un autre analyseur s’est arrêté. En l’absence d’un tel constat, une observation non concluante ou un analyseur sélectionné incomplet donne `UNKNOWN` et le code de sortie **1**. Sinon, le verdict est `SAFE` dans le cadre des vérifications statiques sélectionnées, avec le code de sortie **0**. Les erreurs d’argument, de chargement de fichier et de sortie renvoient aussi **1**.

Quand Audit atteint la passe mémoire, `analyzers.audit.direct_read_initialization` compte les lectures directes visitées, chacune dans exactement une ligne. Un `outside_or_unresolved` non nul signifie qu’Audit n’a pu prouver ni l’initialisation de toute la lecture par le store précédent, ni qu’il s’agit d’un emplacement de pile local, par exemple pour le stockage de l’appelant ou une adresse non résolue. Il peut accompagner `SAFE` et `coverage_complete: true`, et laisse ouverte l’initialisation de ces octets. Pour les lectures indexées à l’exécution, `analyzers.audit.indexed_read_output` indique si les octets ont été écrits avant la lecture et s’ils atteignent la sortie de la fonction.

## ELF MIPS, PowerPC et RISC-V

La même commande `neverd scan` lit l’architecture, l’ordre des octets et l’ABI depuis l’ELF. La CLI, le worker de bureau et le SDK partagent cette sélection.

| Cible ELF | Cas témoin lié de lecture de pile |
| --- | --- |
| MIPS32r2 o32 et MIPS64r2 n64, gros- et petit-boutiste | `UNSAFE` : identifie la lecture non initialisée et sa fonction. |
| MIPS64r2 n32, gros- et petit-boutiste | `UNSAFE` : vérifie aussi la condition de mot signé sur 32 bits pour le registre de pile 64 bits. |
| MIPS III o32, gros- et petit-boutiste | Un accès qui exige une traduction MMU à l’exécution donne `UNKNOWN` avec `unresolved-memory-translation`. |
| PowerPC32 et PowerPC64 ELFv1/ELFv2, gros- et petit-boutiste | `UNSAFE` : identifie la lecture non initialisée et sa fonction. |
| RISC-V ILP32, LP64, ILP32D et LP64D, petit-boutiste | `UNSAFE` : identifie la lecture non initialisée et sa fonction. |

Pour reconstruire les cas témoins liés, exécutez `python3 unittests/safety/fixtures/elf-profiles/build.py --clang clang --lld ld.lld --ppc64-ld powerpc64le-linux-gnu-ld` avec Clang/LLD 22 et GNU PowerPC64 binutils 2.40. GNU ld fournit les descripteurs de fonction ELFv1.

## Propriété du tas et fichiers de débogage associés

Un appel à `malloc` peut laisser son pointeur dans le registre de retour de l’ABI, même dans une fonction `void`. Une déclaration correspondante permet à l’analyse de distinguer cette fuite d’une fonction qui transfère la propriété à son appelant. Sur PE x64 et ARM64, l’analyse vérifie l’identité du PDB, la contribution de code de la procédure et le type de retour CodeView. Pour un dSYM Mach-O externe, l’image et le fichier associé doivent avoir la même architecture et le même UUID de build ; un fichier map ne fournit que des noms. Si le contrat de retour reste non résolu, l’analyse signale `UNKNOWN` pour ce motif.

## Limites et preuves

Une analyse utilise une seule image chargée, un seul levage natif et un seul jeu de faits interprocéduraux et de sites résolus dans le catalogue. Chaque analyseur applique ses budgets habituels de chemins, d’étapes, de boucles, de profondeur d’appel, de point fixe et de solveur, et l’analyse accepte des options de symboles, de catalogue et de budget. Ctrl-C dans la CLI ou **Annuler l’analyse** dans l’atelier demande un arrêt coopératif ; la passe en cours peut se terminer avant le prochain point de contrôle, et les preuves du travail achevé restent dans le rapport. Le worker de bureau signale une erreur si une réponse dépasse sa limite de transport de 8 Mio ; pour écrire un rapport plus volumineux, utilisez `neverd scan program -o scan.json`.

L’analyse n’exige ni exécution de la cible ni installation de Lean. Le rapport de version 1 ne contient que des observations statiques et n’émet pas de certificats de preuve ; les obligations non résolues gardent donc leur verdict `UNKNOWN`. Voir [les preuves partagées et le pilote M3, #1675](https://github.com/NeverSight/NeverD/issues/1675).

## SDK

En C, appelez `neverd_session_scan_json(session, NULL)` pour obtenir les valeurs par défaut. Pour ne sélectionner qu’un analyseur, initialisez `neverd_scan_options` à zéro, renseignez `struct_size` et indiquez `NEVERD_SCAN_AUDIT` ou `NEVERD_SCAN_HUNT` dans `analyzers`. Pour remplacer le catalogue ou les budgets, fournissez dans `analysis` un `neverd_safety_options` emprunté. Le rappel facultatif `cancel` et son `context` sont empruntés jusqu’au retour. Libérez le JSON avec `neverd_free_string`. En Python, `Session.scan(analyzer="both")` renvoie le même rapport sous forme de mapping, y compris les résultats partiels. Voir [les limites d’analyse et les champs de preuve](memory-safety.md).
