**Langues** : [English](../gui.md) | [简体中文](../zh-CN/gui.md) | [繁體中文](../zh-TW/gui.md) | [日本語](../ja/gui.md) | [한국어](../ko/gui.md) | [Français](gui.md) | [Deutsch](../de/gui.md) | [Español](../es/gui.md) | [Italiano](../it/gui.md) | [Русский](../ru/gui.md) | [العربية](../ar/gui.md)

[← Index de la documentation](README.md)

# Atelier de bureau NeverD

> Cette page résume le [guide en anglais](../gui.md) ; le tableau complet des raccourcis, le comportement des boîtes de dialogue et les cas limites y restent détaillés.

L’atelier de bureau est une application Qt Widgets qui s’appuie sur des processus `neverd-worker` distincts pour la navigation et pour les analyses coûteuses. Il démarre avec la disposition d’un désassembleur interactif classique, dont il reprend les noms de fenêtres, les menus et les raccourcis par défaut, avec les couleurs Visual Studio Code Dark+ (par défaut), Light+ et à contraste élevé. La plupart des icônes sont des Codicons, les icônes de Visual Studio Code (CC BY 4.0, mentionnées dans « À propos de NeverD »), chacune peinte d’une seule couleur unie selon le type de commande et adaptée au thème ; les formats d’opérande sont des contours de JetBrains Mono NL ; le chrome des contrôles, les glyphes du démarrage rapide et le logo sont ceux de NeverD. Les workers lient la même bibliothèque partagée `libneverd` que la CLI par son ABI C publique : l’analyse et la décompilation restent donc dans la bibliothèque, et Qt se limite à présenter les résultats et à coordonner les requêtes. Les requêtes de source et de graphe utilisent un worker jetable en lecture seule, de sorte qu’une longue décompilation ne retient ni la liste des fonctions ni le désassemblage. L’interface ne lie ni LLVM ni la CLI, et la navigation n’exige aucun service de modèle.

## Compilation

Qt est facultatif et n’est recherché que si `NEVERD_BUILD_GUI=ON` :

```sh
cmake -S . -B build -DNEVERD_BUILD_GUI=ON -DCMAKE_PREFIX_PATH=/path/to/Qt/6.12.0/platform
python3 scripts/build.py build --target neverd neverd-gui
```

Pour un développement rapide du bureau, compilez par rapport à un moteur partagé existant et de version identique :

```sh
cmake -S tools/neverd-gui -B build-gui -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.12.0/platform \
  -DNEVERD_ENGINE_LIBRARY=/path/to/libneverd.so
python3 scripts/build.py build-gui
ctest --test-dir build-gui --output-on-failure
```

| Usage | Ligne de commande (CLI) | GUI |
| --- | --- | --- |
| Analyser un binaire | `neverd` | `neverd-gui` |
| Travailler avec des projets Harness | `neverd-harness` | `neverd-harness-gui` |

Commandes courtes dans `bin/` : `nd` et `nd-gui` pour NeverD, `ndh` et `ndh-gui` pour Harness (CLI et GUI, respectivement). Windows utilise des scripts `.cmd` et macOS des scripts pour les interfaces graphiques. Les autres raccourcis sont des liens symboliques relatifs. Pour les omettre, configurez avec `-DNEVERD_COMMAND_ALIASES=OFF`.

Sous Windows, chaque nom prend l’extension `.exe`. Sous macOS, ouvrez `bin/neverd-gui.app` ou `bin/neverd-harness-gui.app` dans le répertoire de compilation ; les `NeverD.app` et `NeverD Harness.app` empaquetés embarquent leur worker dans le bundle et gardent les deux commandes CLI dans `bin/`. Windows est livré avec une archive ZIP et Linux avec une archive tar.xz ; Debian et Ubuntu disposent aussi d’un `.deb` facultatif, et Arch Linux d’un `.pkg.tar.zst` natif. Sous Linux, exécutez `build-gui/bin/neverd-gui FILE` ou utilisez l’entrée de bureau installée.

La compilation exige C++20, CMake 3.24+, Qt 6.12+ (Core, Gui, Widgets, Network, Svg, Sql avec son pilote SQLite, Concurrent et LinguistTools, plus les en-têtes GuiPrivate et WidgetsPrivate) et Python 3.10+ pour les tests et l’adaptateur MCP. La première configuration télécharge nlohmann/json 3.11.3 et KDDockWidgets 2.4.1 en vérifiant des empreintes SHA-256 figées. La CI de bureau épingle Qt 6.12.0 ; consultez le [guide d’empaquetage](../../tools/neverd-gui/PACKAGING.md#qt-baseline) pour les correctifs de sécurité requis, et livrez le build Qt exact qui a servi à compiler les en-têtes privés. Sous Windows, définissez `NEVERD_ENGINE_LIBRARY` sur la DLL d’exécution et `NEVERD_ENGINE_IMPLIB` sur sa bibliothèque d’import `.lib`. Le worker seul se compile sans Qt avec `NEVERD_BUILD_WORKER=ON` ou en configurant `tools/neverd-worker` de façon autonome.

## Ouverture des fichiers

Ouvrez un binaire ou un projet avec **Fichier → Ouvrir**, ou déposez un fichier sur le démarrage rapide, sur l’atelier ou sur une vue flottante. Le fichier source reste en place. Les URL web ne sont pas acceptées. **Fichier → Nouvelle instance** démarre un autre atelier avec son propre worker. Un fichier déjà ouvert dans un autre atelier n’est pas ouvert deux fois, car son verrou d’écriture le limite à un seul atelier. Si un programme est déjà ouvert, l’ouverture d’un autre programme via **Fichier → Ouvrir**, les fichiers récents ou un glisser-déposer lance par défaut un atelier distinct, comme dans IDA. L’atelier actuel et ses modifications non enregistrées restent intacts ; **Ouvrir les autres fichiers dans une nouvelle instance** dans **Options → Général** désactive ce comportement.

Dans l’atelier, choisissez **Affichage → Outils d’examen**. Depuis le **Démarrage rapide**, choisissez **Continuer** ou appuyez sur **Échap** pour accéder à l’atelier sans ouvrir de fichier. Les outils s’ouvrent dans des onglets ancrables, sans remplacer le programme actif ni ouvrir de fenêtre séparée. Fermer un onglet le masque. Pour le retrouver, utilisez le même menu. Vous pouvez aussi déposer des fichiers ou dossiers locaux sur le démarrage rapide ou dans l’atelier :

- **Inspecteur d’objets** : si aucun projet n’est ouvert, déposez un seul fichier `.o`, `.obj`, `.a` ou `.lib`, ou un dossier d’artefacts. Pour charger un fichier objet comme programme, utilisez **Fichier → Ouvrir**.
- **Examen hors ligne des paquets** : déposez `package.json`, `package-lock.json`, `npm-shrinkwrap.json` ou une archive TAR, TGZ ou ZIP pour en voir un aperçu, sans écriture automatique. Un fichier `.ndreview` permet de consulter un examen enregistré. Ses décisions ne s’appliquent qu’après confirmation de la restauration.
- **Comparer des binaires** : déposez ensemble deux fichiers distincts, par exemple deux fichiers `.o`. Le premier remplit le champ **Principal**, le second le champ **Secondaire**. Vérifiez l’ordre, puis cliquez sur **Comparer** pour lancer la comparaison.
- **Graphe de comparaison des versions** : déposez un ou plusieurs rapports `.nddiff` ou un seul graphe `.ndlineage`. Pour restaurer une comparaison précise, sélectionnez les deux entrées d’origine dans l’onglet **Comparaison binaire**, déposez-y un fichier `.nddiff`, puis cliquez sur **Rouvrir la comparaison**.

**Inverser les côtés** échange les chemins, les formats et les adresses de base. Dans chaque liste, **F8** et **Shift+F8** parcourent en boucle les changements de la paire de fonctions. **Différences uniquement** compare les valeurs complètes et masque les champs identiques des deux côtés.

**Ajouter au graphe des versions** ouvre la comparaison enregistrée sans envoyer les brouillons.

Dans l’onglet d’examen hors ligne, les commandes de sélection des éléments de preuve apparaissent après la capture de l’aperçu. Le nom de fichier suggère le format du conteneur ou du manifeste. Vérifiez ce choix avant d’inspecter une archive ou d’évaluer un manifeste. Le simple aperçu d’un autre paquet ne modifie pas le rapport en cours.

Après la comparaison des binaires, sélectionnez une paire de fonctions. Les deux listes d’instructions défilent ensemble. Pour les rapports enregistrés, **Comparer les instantanés** montre les deux versions du rapport sélectionné. Dans l’évaluation d’un paquet, sélectionnez un résultat pour consulter les **Détails** ou le JSON. **Entrées** affiche de nouveau les réglages.

Le détail de la revue s’ouvre dans le même onglet de comparaison. Cliquez sur **Retour** ou appuyez sur Échap pour revenir à la page précédente. Le brouillon est conservé sans être envoyé.

Déposez un fichier [Lua](lua-recovery.md), [Java](jvm-recovery.md) ou [Python](python-recovery.md) sur le démarrage rapide ou dans l’atelier. Pour une archive JAR ou un paquet Python, choisissez le membre au-dessus du désassemblage. Sélectionnez une fonction à gauche : **Bytecode** affiche les instructions d’origine de la machine virtuelle et **Pseudo-code** le code source reconstruit. Si les lignes sont associées, la sélection se répercute dans l’autre vue. Les fichiers source s’affichent tels quels, sans générer de bytecode. Fermer le document rétablit la disposition précédente.

Déposez aussi un module WebAssembly ou un assemblage .NET CLI dans la fenêtre principale. Sélectionnez la fonction ou la méthode à gauche : les instructions originales occupent le centre et le C récupéré (pas du C#) la droite. En cas de refus, le diagnostic reste visible. Les DLL natives restent des images natives.

Pour un fichier Web UTF-8 local (`.js`, `.mjs`, `.cjs`, `.html`, `.htm`, `.css`, `.jsx`, `.tsx`), le texte original reste au centre et l’extrait sélectionné à droite. Le lecteur hors ligne peut isoler les fonctions JavaScript de premier niveau et les scripts intégrés au HTML. En l’absence de résultat fiable, le texte entier reste accessible. Il n’exécute rien et ne télécharge aucun script. Dans le chat, retirez la pastille pour omettre la sélection. Cliquez sur un numéro pour prévisualiser la preuve, puis ouvrez-la dans l’atelier pour atteindre la ligne sans perdre le brouillon.

Si la syntaxe d’un fichier `.js` est rejetée en mode script classique, le lecteur essaie celle des modules ES. Le volet droit affiche la première section disponible avec la numérotation d’origine. Sélectionnez le nom du fichier pour le lire en entier.

Dans chaque volet, appuyez sur `G` et saisissez un numéro de la marge. Pour le code source, utilisez le numéro de ligne affiché, celui du fichier d’origine pour un extrait Web. Pour les instructions de la machine virtuelle, indiquez le PC décimal exact d’une instruction de la fonction active. Filtrez les fonctions avec `Ctrl+P`, parcourez les résultats avec les flèches et validez avec Entrée. Dans la liste des fonctions, `Ctrl+F` filtre les noms. Dans un volet de code, ce raccourci recherche du texte. Précédent et Suivant restaurent les deux curseurs, y compris entre membres du même fichier JAR ou paquet Python. Si la vérification du membre cible échoue, la vue et l’historique restent inchangés.

Une référence de code ne fait passer au premier plan que l’onglet ou le volet flottant visé. Si seuls le code source ou les instructions sont disponibles, le chat de l’atelier utilise la position du volet qui contient du texte.

Dans le **Démarrage rapide**, l’icône indique le format du fichier. Sauf pour les projets, le format est déduit de l’en-tête. Si celui-ci n’est pas reconnu, l’icône affiche `BIN`. Dans le menu **Fichier** et la boîte de sélection de fichiers, les icônes se fondent uniquement sur l’extension.

Faites un clic droit sur un fichier récent et choisissez **Effacer l’historique**. Après confirmation, seuls les chemins et les dates d’ouverture sont effacés, pas les fichiers.

Lorsque la liste est vide, Entrée choisit **Nouveau**. L’indication Entrée marque l’action par défaut ; survoler une autre action ne la déplace pas.

**Appliquer automatiquement les signatures fournies à l’ouverture** est désactivé par défaut dans **Options → Général**. Une fois cette option activée, l’arbre résolu est utilisé : d’abord `signature/` à côté de l’exécutable, puis `NEVERD_SIGNATURE_DIR` et, uniquement pour les paquets macOS signés avec un certificat, le répertoire de données utilisateur. Une erreur de chargement ne bloque pas l’ouverture. Le chargement manuel reste disponible.

**Fichier → Charger un fichier → Appliquer les signatures fournies** applique immédiatement le même arbre au fichier ouvert, sans choisir de répertoire. Le menu contextuel de la fenêtre des fonctions le propose aussi, sur une ligne ou sous les lignes. Si la bibliothèque manque, la fenêtre affiche la destination avant le téléchargement : `signature/` à côté du programme ou de l’`.app`, ou le dossier Application Support de l’utilisateur pour les seuls paquets macOS signés avec un certificat. Elle indique l’étape, le volume reçu et le pourcentage si la taille totale est connue. On peut annuler le téléchargement, réessayer en cas d’échec ou poursuivre l’extraction en arrière-plan.

Une capture PE sans les données TLS ou de certificat finales se charge en signalant les métadonnées indisponibles ; des métadonnées d’entrée ou d’import inutilisables sont signalées dans **Sortie**, et un point d’entrée inconnu s’ouvre sur une région de code mappée pour la navigation, sans reconstruire l’OEP du programme. Les chemins locaux utilisent UTF-8 sur toutes les plateformes : des noms en chinois, des espaces et d’autres caractères Unicode fonctionnent donc sans modifier la page de code de Windows. Les menus et les listes utilisent les familles Noto fournies, à la taille par défaut de la plateforme, les vues de code utilisent JetBrains Mono NL fourni, Ctrl plus la molette (Commande sous macOS) change la police du code, et **Réinitialiser la taille de police** rétablit la valeur par défaut de la plateforme.

Sous Windows, la taille minimale est de 13 pixels logiques. L’interface utilise Noto Sans SemiBold pour les caractères latins et JetBrains Mono NL Bold pour le code. Essayez la police de code fournie avec `neverd-gui --default-code-font` pour une session sans modifier votre choix enregistré.

Un double-clic sur un nom de fonction dans une vue de code la suit dans la même fenêtre. Précédent et suivant restent dans la fenêtre de code active et reviennent là où elle se trouvait : chaque saut ajoute une étape à l’historique, les clics et touches qui suivent un saut n’en ajoutent aucune, et la flèche à côté du bouton de la barre d’outils énumère les étapes qu’elle atteint. Un double-clic sur une étiquette goto passe au bloc qu’elle désigne, et Précédent revient au goto.

Dans le pseudo-code, double-cliquez sur le nom d’une fonction auxiliaire intégrée à NeverD, comme `neverd_x86_write_mxcsr`. Les déclarations se déplient et la vue affiche la définition dans le même volet. Appuyez sur **Esc** pour revenir à l’emplacement exact de l’appel. La vue retrouve sa position de défilement et les déclarations leur état initial, replié ou déplié. Pour revoir la définition, choisissez **Aller à la position suivante** dans la barre d’outils ou appuyez sur **Ctrl+Enter**.

Les flèches en pointillés du graphe indiquent les transferts sur exception vers le code de reprise du noyau, et non les branchements ordinaires ou la poursuite en séquence.

## Disposition

Un démarrage sans fichier n’affiche que le démarrage rapide, et **Afficher au démarrage** décide si le démarrage suivant l’affiche encore ; **Fichier → Démarrage rapide** l’affiche à tout moment. Chaque fichier récent montre son format (ELF, PE, Mach-O, base de données NeverD ou binaire brut), son nom, son dossier et sa dernière ouverture. La position, la taille et l’état agrandi de la fenêtre ne sont restaurés qu’une fois au démarrage, le plein écran F11 dure le temps de l’exécution en cours, et **Fenêtres → Charger le bureau** restaure aussi la géométrie de fenêtre enregistrée. Le bureau par défaut contient :

- une barre de titre que l’atelier dessine lui-même : l’icône de l’application, les menus, un centre de commandes qui nomme le fichier ouvert et ouvre la palette de commandes (**Ctrl+Shift+P**), et les boutons de fenêtre ;
- en haut, la bande de navigation : tout l’espace d’adresses coloré selon les fonctions de bibliothèque, les fonctions ordinaires, les instructions, les données, les octets inexplorés et les symboles externes. Le pointeur jaune marque la position actuelle. Au survol, de courtes marques au-dessus et au-dessous de la bande indiquent l’aperçu, et la clé de légende correspondante s’allume, sans se déplacer. Cliquez ou faites glisser pour naviguer. S’il reste de la place près de la légende, l’adresse d’aperçu reste visible pendant le glisser. Le nom de segment cède avant l’adresse ;
- **Fonctions** à gauche, paginée depuis le worker, de sorte qu’un million de fonctions ne coûte que les lignes visibles ;
- **Vue NeverD-A** au centre, avec **Vue hexadécimale-1**, **Importations** et **Exportations** en onglets ;
- **Sortie** en bas, avec une ligne de commande pour les expressions et les commandes de l’atelier ;
- la barre d’état avec l’indicateur d’analyse (`AU: idle`, `AU: loading`, `AU: finding functions`, `AU: indexing references` et `AU: analysis finished`), le sens de recherche et l’espace disque libre. Le résumé du fichier à l’autre bout reste visible pendant les messages temporaires. Quand la fenêtre se rétrécit, le résumé perd d’abord son icône, puis se raccourcit au milieu. Survolez-le pour le texte complet et le chemin.

Dans **Sortie**, sélectionnez du texte du journal et cliquez sur **Copier** à côté de la ligne de commande pour ne copier que ce texte. Une coche confirme la copie. Copier et effacer la sortie ne modifient pas la commande en cours de saisie. La flèche Haut parcourt l’historique ; si le volet est trop étroit, survolez le champ pour voir la position actuelle. Esc rétablit le brouillon.

L’ouverture d’un fichier ne bloque jamais l’atelier avec une boîte d’attente : une carte au-dessus de **Vue NeverD-A** nomme le fichier, l’étape en cours du moteur, les secondes écoulées et une fine barre, et **Sortie** consigne la durée de l’analyse initiale. Chaque fenêtre est ancrable : faites glisser les onglets pour les scinder, les empiler ou les détacher, et faites glisser la barre de titre interne d’une fenêtre flottante sur une cible d’ancrage pour la remettre en place. **Fenêtres → Enregistrer le bureau** mémorise une disposition et **Réinitialiser le bureau** revient à celle par défaut.

Chaque groupe a un onglet sélectionné ; celui dont le titre est plus gras a le focus clavier. En contraste élevé, un trait en haut marque aussi l’onglet courant de chaque groupe. L’onglet courant et celui sous le pointeur affichent le bouton de fermeture. Sa croix reste centrée au survol et à l’appui. Un surlignage neutre la distingue du bouton Fermer rouge d’une fenêtre.

Les nouvelles sous-vues, comme celles des chaînes et des types locaux, s’ouvrent dans le groupe d’onglets du désassemblage en cours. Si vous avez fermé cette vue, un autre groupe de documents est réutilisé dans la mesure du possible. Les fenêtres de saut, de références croisées et de recherche apparaissent au-dessus du volet d’origine si le bureau le permet.

Si les chaînes apparaissent sous le désassemblage après la restauration du bureau, cliquez sur le bouton des chaînes dans la barre d’outils ou appuyez sur Shift+F12. Le premier appel ramène l’onglet dans le groupe du désassemblage, même s’il était fermé lors de l’enregistrement. Le menu des fenêtres change de vue sans la déplacer.

Dans le désassemblage, appuyez sur F5 ou Tab. Le premier document de pseudo-code ou de représentation intermédiaire s’ouvre à droite, même si sa position enregistrée était en dessous. Les suivants s’ouvrent dans des onglets de la même colonne.

Les tâches des plugins s’ouvrent dans un onglet du même groupe. Les résultats de la recherche s’affichent sous le document pour que le désassemblage reste visible quand vous parcourez les correspondances.

## Vues

L’[Inspecteur d’objets](object-inspector.md) affiche le programme principal ou le script ouvert dans l’atelier. La restauration de la disposition réaffiche le fichier courant. La vue s’actualise quand vous changez de fichier et se vide à la fermeture du projet. Les plages du fichier, des membres et de l’espace virtuel sont disponibles avant l’analyse.

Si aucun projet n’est ouvert, déposez un fichier objet indépendant ou un dossier sur l’onglet. Vous pouvez aussi choisir **Inspecter un fichier objet…** ou **Inspecter un dossier d’artefacts…** dans la palette de commandes. L’onglet lui-même ne comporte pas de bouton de sélection de fichier ou de dossier.

Faites un clic droit sur la ligne voulue et choisissez **Modifier la valeur**. Vous pouvez aussi double-cliquer sur la ligne ou la sélectionner et appuyer sur F2 ou Entrée. Entrée valide la saisie, Échap l’annule. **Enregistrer sous…** enregistre une copie vérifiée dans un nouveau fichier sans modifier l’original.

**Désassemblage** est l’image entière en un seul listing ordonné par adresse, au format classique : en-têtes de segment, en-têtes de fonction avec leurs attributs et leurs variables de pile, `proc`/`endp`, étiquettes `loc_`, éléments de données, alignements et commentaires de références croisées, et l’écriture classique des instructions (`retn`, `[rbp+var_30]`). La gouttière à flèches trace les branches, un clic sur un identifiant en surligne toutes les occurrences, et **Recherche → Verrouiller la surbrillance** maintient jusqu’à huit mots en surbrillance, chacun dans sa couleur. Appuyez sur **Shift+V** sur une instruction pour ouvrir l’inspecteur d’instruction : il explique ce que fait l’instruction et, pour une instruction native, donne ses octets, ses opérations LowIR ordonnées et les opérations MedIR qui en descendent (voir le [guide de navigation par instruction](../gui-instruction-navigation.md#inspect-one-instruction)). La **vue en graphe** (Space) dispose la fonction courante en couches, avec des arêtes conditionnelles vertes et rouges et une vue d’ensemble du graphe.

L’ouverture d’un fichier ne démarre que le désassemblage. **F5** ouvre une fenêtre de pseudo-code indépendante pour la fonction courante et **Tab** passe à la dernière fenêtre de code ; dans une fenêtre de source, F5 reconstruit l’analyse de cette fonction. Les curseurs se suivent, comme dans Hex-Rays : un déplacement dans l’une des vues sélectionne les lignes correspondantes dans l’autre sans ajouter d’historique, et **Synchroniser avec le désassemblage** dans le menu de la fenêtre de code le désactive. Changer d’onglet laisse une décompilation commencée se terminer en arrière-plan, et **Annuler les requêtes en attente** arrête explicitement le travail.

Dans la vue F5 normale, HighC et LLVM C affichent directement les variables locales et masquent la structure de stockage générée et le remplissage non référencé. Lorsque plusieurs variables partagent des octets, des pointeurs locaux peuvent désigner des éléments d’un même tableau. En cas de doute, la structure est conservée. Si l’alignement du champ suivant risque d’agrandir la structure ou si sa taille finale est inconnue, les octets de remplissage nécessaires restent sur la ligne du champ précédent. Activez **Agencement de la pile** pour voir la disposition d’origine dans les fenêtres de la session sans relancer l’analyse. La copie du texte intégral et l’exportation conservent cette disposition.

Les valeurs voisines peuvent apparaître sous la forme `p[0]` et `p[1]`. Le scalaire précédent ne s’affiche séparément que si ni la fonction appelante ni la fonction appelée ne peuvent y accéder par le tableau. La longueur du tableau couvre tout l’espace restant, et pas seulement les octets écrits lors d’un appel. F5 omet `_Alignas` si l’alignement naturel du tableau suffit aux deux fonctions.

Le pseudo-code s’affiche dans le langage d’écriture de la fonction : C++, Rust ou Go quand son symbole l’indique, C sinon, et **C** dans le menu de la fenêtre affiche toute fonction en C. `neverd decompile --language=rust`, `go` ou `source` affiche les mêmes vues depuis la CLI. Le commutateur **Rapide** affiche le texte de la voie de décompilation rapide pour une lecture rapide ; il est moins exact, et Ctrl+F5 écrit toujours la décompilation complète. Les nombres s’affichent en hexadécimal, sauf si le décimal est leur lecture naturelle ; un clic droit sur un nombre propose ses bases, et **H** bascule entre hexadécimal et décimal. Les blocs entre accolades se replient avec la flèche à côté du numéro de ligne ou avec Ctrl+Shift+[ et Ctrl+Shift+], et la copie inclut toujours le code masqué.

Dans la fenêtre **F5**, activez **Assembleur seul** à côté de **Rapide**. La signature de la fonction reste visible et chaque instruction récupérée occupe une ligne. Sélectionnez une instruction pour accéder à son adresse dans le désassemblage. Des avertissements signalent les lacunes. Cette option ne concerne que la fenêtre active et ne modifie pas le code exporté. Désactivez-la pour revenir à la vue précédente.

La vue inclut le prologue et l’épilogue d’origine. En C et C++, les blocs Intel commencent par `__declspec(naked)` et les blocs GNU par `__attribute__((naked))`. Rust utilise `#[unsafe(naked)]` et `core::arch::naked_asm!`. En Go, la mention `naked` figure uniquement dans le bloc de commentaires. Si la syntaxe de Go ne permet pas de représenter une instruction, tout le bloc utilise la syntaxe native indiquée pour garder le même ordre des opérandes. La mention `naked` décrit l’affichage. Elle ne prouve pas que la fonction d’origine portait cet attribut et ne garantit pas que le texte soit compilable.

Les noms identifiés des cibles d’appel, des importations et des données figurent en commentaire à côté des opérandes d’origine. Les instructions et les étiquettes restent en couleur même dans les chaînes et les commentaires Go. La copie conserve uniquement le texte.

Dans **Assembleur seul**, un branchement direct vers une instruction vérifiée de cette liste nomme une étiquette locale, telle que loc_11EC5. Un double-clic sur la référence, ou Enter sur celle-ci, mène à la définition. Retour ramène au branchement. Copier la fonction inclut les définitions. Une sélection ne copie que le texte choisi. Les modèles GNU utilisent des noms locaux commençant par .L. Rust utilise des étiquettes numériques directionnelles, avec le nom d’adresse dans un commentaire. Les sauts indirects, les appels, les constantes et les cibles non vérifiées conservent leurs opérandes.

Dans le pseudocode ordinaire, les appels C qui accèdent aux ports et aux registres MSR restent courts et modifiables. Si une seule instruction correspond, la vue Intel l’affiche en commentaire, par exemple `value = __inbyte(port); /* in al, dx */`.

Le HighC natif ignore par défaut la simplification symbolique facultative des expressions ; le menu **Optimisation** de la fenêtre de source l’active, et **Simplification symbolique de toutes les fonctions** en fait le comportement par défaut. Le C via LLVM utilise par défaut la reconstruction du flot de contrôle et O2, et propose aussi O0, O1, O3 et une sélection de passes personnalisée. Les équivalents CLI sont `--llvm-opt=O2`, `--llvm-control-flow=true` et `--symbolic-simplify`. La vue **LLVM IR** montre l’IR relevé, avec les emplacements temporaires promus en SSA, sous la forme d’un module autonome qui se lit et s’assemble seul, et `neverd export --format ir --func` écrit le même module.

Les chaînes sont recherchées par défaut en ASCII, UTF-8, UTF-16LE et UTF-32LE, et les chaînes C dans les pages de code courantes (windows-1252, GBK, Big5, Shift-JIS et EUC-KR) en une seule passe ; **Options → Littéraux de chaîne** choisit les encodages, une page de code préférée et la longueur minimale. **Recherche → Références aux chaînes** (Ctrl+Shift+F12, ou `strref [text]` en ligne de commande) liste chaque instruction qui référence une chaîne. **Vue hexadécimale-1** suit le curseur du désassemblage, et **Encodage du texte** dans son menu contextuel lit la colonne de texte dans un autre encodage.

**Importations**, **Exportations**, **Noms**, **Chaînes**, **Segments** et **Signets** sont des sélecteurs avec filtre rapide et colonnes triables, et un filtre en cours peut être annulé puis repris. La flèche de tri et son en-tête identifient la colonne active. Seuls les en-têtes cliquables réagissent au survol et à l’appui. **Aller n’importe où** (G) accepte une adresse, un nom ou une expression comme `main+0x10` et prévisualise l’endroit où mène Enter. Les références croisées (X, Ctrl+X, Ctrl+J) listent les références d’appel (`p`), de saut (`j`), de lecture (`r`), d’écriture (`w`) et d’offset (`o`) issues de l’index de références du worker. **Affichage → Ouvrir les sous-vues → Bibliothèques de types** (Shift+F11) liste les bibliothèques système dont les types rejoignent ceux du programme, et le projet conserve ce choix dans `libraries.json`. **Affichage → Ouvrir les sous-vues → Chemins d’appel** trouve des chemins d’appel entre fonctions : Shift+F9 démarre un chemin à la fonction sous le curseur et Ctrl+Shift+F9 ajoute l’étape suivante. La ligne de commande de la fenêtre de sortie évalue les expressions en hexadécimal et exécute `g`, `x`, `n`, `c`, `d`, `f`, `graph`, `hex`, `strref`, `analyze` et `save` ; `help` les liste.

## Liens

Dans le filtre de **Types locaux**, saisissez un nom ; la liste met en évidence le texte correspondant. Utilisez Haut, Bas, Page Up ou Page Down pour prévisualiser un autre type sans quitter le filtre. Continuez à taper pour affiner les résultats, ou appuyez sur Tab pour entrer dans la liste. Un filtre sans correspondance laisse les largeurs de colonnes intactes, même si vous filtrez seulement par origine.

**Édition → Copier le lien** copie un lien `neverd://` vers l’endroit que montre la vue qui a le focus (une adresse, une fonction ou une ligne de pseudo-code, une ligne de liste ou un type local). Il prend la forme de celui d’IDA, `neverd:///<input>/<resource>?rva=0x1240&view=pseudocode`, avec l’adresse relative à la base de l’image et les premiers chiffres du SHA-256 de l’entrée, afin que NeverD puisse refuser les liens vers un autre build. **Aller à → Aller au lien** suit un lien `neverd://` ou un lien IDA `ida://`. `neverd-gui --list-instances` liste les ateliers en cours d’exécution, `neverd-gui neverd://…` (ou `--link URL`) envoie un lien à l’atelier qui possède son programme, et `neverd-gui --register-link-handler` fait ouvrir ces liens de cette manière depuis n’importe où. Les serveurs résident dans le répertoire d’exécution de l’utilisateur et refusent les connexions des autres utilisateurs.

## Clavier

Les commandes suivent par défaut le schéma historique d’IDA, plus F5, Tab et Ctrl+F5 du décompilateur ; **Options → Raccourcis** liste chaque commande avec sa touche. Les raccourcis à une seule touche ne s’appliquent que lorsqu’une vue d’analyse a le focus clavier.

| Touche | Action |
| --- | --- |
| G | Aller à une adresse, un nom ou une expression |
| Esc / Ctrl+Enter | Position précédente / suivante |
| Enter / Alt+Enter | Suivre l’opérande / le suivre dans une nouvelle vue |
| Space | Basculer entre vue en graphe et vue texte |
| F5 / Tab | Ouvrir le pseudo-code / basculer entre le désassemblage et la dernière fenêtre de code |
| X / Ctrl+X / Ctrl+J | Références à l’opérande / à l’élément / depuis l’élément |
| N | Renommer le nom sous le curseur, ou l’adresse |
| P | Créer une fonction à l’adresse |
| D / A / U | Transformer l’élément en données / chaîne / octets |
| T / Y | Afficher l’opérande comme offset de structure / définir un type |
| ; ou / | Saisir ou modifier le commentaire de l’adresse courante |
| Alt+M / Ctrl+M | Marquer une position / aller à une position marquée |
| Alt+T, Ctrl+T / Alt+B, Ctrl+B | Rechercher du texte / des octets, et répéter |
| Ctrl+Shift+Up / Ctrl+Shift+Down | Fonction précédente / suivante |
| Shift+F3, Shift+F4, Shift+F7, Shift+F12 | Fonctions, Noms, Segments, Chaînes |
| Ctrl+F | Filtre rapide dans une liste ; recherche de texte dans une fenêtre de code |
| Ctrl+W | Enregistrer le projet |
| Ctrl+Shift+P | Palette de commandes |

Le centre de commandes affiche « Palette de commandes » puis le nom du fichier ouvert. Le raccourci apparaît si la place le permet. Cliquez le centre de commandes, ou placez-y le focus avec Tab puis appuyez sur Entrée ou Espace, pour ouvrir la palette en dessous. **Ctrl+Shift+P** ouvre la palette au-dessus du volet actif. Dans la palette et la liste des raccourcis, utilisez ↑, ↓, **Page précédente** et **Page suivante** pour parcourir les résultats sans quitter le champ de recherche.

Dans la palette de commandes et la liste des raccourcis, deux libellés de touches côte à côte sont des alternatives. Par exemple, `;` ou `/` ouvre le même éditeur de commentaire. Dans une boîte de dialogue, Return actionne le bouton par défaut, généralement **OK**, comme dans IDA et sous Windows. **Édition → Copier** (Ctrl+C) copie la sélection de la fenêtre qui a le focus et, dans une fenêtre de désassemblage ou de code sans sélection, le mot sous le curseur. **Édition → Exporter les données** (Shift+E) exporte les éléments sélectionnés ou les octets de la vue hexadécimale sous forme de texte hexadécimal, de chaîne C ou de tableaux C. `scripts/compare_gui_with_ida.py --ida <installation>` compare le tableau des raccourcis à une installation d’IDA.

Dans **Recherche → Rechercher dans la vue**, désactiver **Boucler** affiche à la fois l’avis de début ou de fin et la position de la correspondance. Changer la langue de l’interface met l’avis à jour sur place et laisse la sélection inchangée.

## Chargement d’un nouveau fichier

Un binaire sans projet affiche d’abord **Charger un nouveau fichier**, comme IDA. La liste nomme chaque manière dont le moteur peut lire le fichier, par exemple `ELF64 for x86-64 (Shared object) [elf]` et `Portable executable for AMD64 (PE) [pe]`, avec `Binary file` en dernier. Une ligne que NeverD ne peut pas charger est grisée, avec la raison dans son infobulle, et la première ligne chargeable est sélectionnée. **Binary file** lit n’importe quel fichier comme le code d’un seul processeur, ce dont les firmwares et les vidages mémoire ont besoin : NeverD déduit le processeur des octets à l’aide de modèles statistiques de 28 jeux d’instructions, indique ce que les octets ont montré et vous laisse le choix quand ils ne tranchent rien. **Base de l’image**, **Offset dans le fichier**, **Taille à charger** et **Point d’entrée** sont en hexadécimal, et **Plate-forme**, par défaut **Détecter d’après le code**, sélectionne les conventions d’appel et les tailles des types C. Le choix est conservé dans `load.json` ; la CLI le reçoit sous la forme `--loader binary --processor aarch64 --load-base 0x80000` (plus `--load-offset`, `--load-size`, `--load-entry` et `--platform`), et `neverd identify <input>` liste les mêmes lignes. **Fichier → Charger un fichier → Recharger le fichier d’entrée** relit l’entrée avec un nouveau worker et conserve les annotations enregistrées.

Si une valeur est invalide, l’atelier marque le premier champ à corriger et en explique la raison juste sous les champs. Changer de format puis y revenir conserve les valeurs déjà saisies.

Dans **Plugins → Gestionnaire de plugins… → Enregistrer un processeur…**, choisissez un
[plugin d’architecture](architecture-plugins.md) Python de confiance. Le script peut s’exécuter
avec vos droits dès l’identification du fichier dans le processus d’analyse. Si le contenu ne
permet pas de choisir, sélectionnez le processeur à la main. L’entrée est un PC logique, pas un
décalage de fichier. Dans le désassemblage, **Espace** affiche le graphe et **F5** le pseudo-code,
sauf pour les processeurs limités au désassemblage. Le projet retient le choix sans installer de script.

Les informations de débogage sont proposées avant le chargement du fichier, uniquement pour une entrée nouvellement ouverte, et le projet conserve chaque réponse :

- Un PE qui nomme un PDB dans son enregistrement CodeView demande **Charger un fichier PDB**. Si la copie correspondante se trouve ailleurs, les deux chemins s’alignent pour comparaison. Survolez pour lire un chemin raccourci en entier. Les descriptions accessibles des boutons de réponse comprennent les chemins complets. **Charger le PDB** utilise la copie locale correspondante. À défaut, **Télécharger le PDB** récupère le fichier auprès du premier serveur de symboles du chemin de recherche qui le propose (`_NT_ALT_SYMBOL_PATH` et `_NT_SYMBOL_PATH`, par défaut le serveur public de Microsoft), en n’envoyant que le nom et l’identité de build du PDB ; la CLI utilise `--symbol-path` et `--download-symbols`.
- Une image ELF ou Mach-O avec DWARF demande **Informations DWARF trouvées**. La boîte de dialogue nomme le fichier qui les contient, trouvé dans l’ordre de GDB (`.dSYM`, le répertoire build-ID, `.gnu_debuglink` et les fichiers `.debug` séparés) ; la CLI le refuse avec `--no-dwarf`.
- Une MAP d’éditeur de liens ne se charge que pour une image qu’aucun PDB ni DWARF ne décrit, après avoir demandé **Fichier MAP trouvé** ; `--map`, `--no-map` et `--map-unchecked` la contrôlent. Si la compilation diffère, la boîte de dialogue compare les horodatages ou les positions de la section, ou indique le nombre de fonctions hors du code. **Sans MAP** ouvre par défaut le fichier sans ces noms. **Charger quand même** les ajoute sans vérification.
- Une image avec une table de symboles statique demande d’abord **Table des symboles trouvée**, puisque n’importe qui peut y écrire des noms trompeurs ; `--no-symtab` ignore la table.

**Fichier → Charger un fichier** permet plus tard de charger un **Fichier PDB**, un **Fichier DWARF** ou un **Fichier MAP** dans l’image ouverte, et **Fichier d’en-tête C** (Ctrl+F9) ouvre l’éditeur de types locaux avec les déclarations d’un en-tête. Un PE sans identité CodeView peut faire confirmer pour l’analyse un PDB choisi après des contrôles de machine et de disposition des sections, et `--pdb <file> --pdb-unverified` fait de même en ligne de commande.

## Enregistrement et partage d’un projet

Le projet d’un binaire est un dossier placé à côté de lui et nommé d’après lui : `ls` garde son projet dans `ls.neverd/`. Les renommages, modifications de fonctions, éléments de données, formats d’opérandes, modifications de code, types locaux, signets, fichiers de débogage et bibliothèques de types sont écrits au fil de l’eau, tandis que les commentaires sont mis en attente jusqu’à **Fichier → Enregistrer** (Ctrl+W). Le dossier contient une table JSON par type de modification (`project.json`, `annotations.json`, `renames.json`, `functions.json`, `items.json`, `operands.json`, `code.json`, `types.json`, `load.json`, `bookmarks.json`, `debug.json` et `libraries.json`), ses propres `.gitignore` et `.gitattributes`, et un répertoire `local/` avec l’historique d’annulation, le journal, le bureau et le verrou d’écriture de chaque utilisateur, qui reste hors du contrôle de version. Les tables sont écrites avec des clés triées et des lignes ordonnées par adresse, si bien qu’un diff ne montre que les modifications. `project.json` enregistre le nom, la taille et le SHA-256 du binaire, et un projet ouvert avec un autre build le signale dans la fenêtre de sortie.

Une équipe partage le dossier par git, sans serveur de projet. Exécutez `neverd setup-git` une fois dans chaque clone : il configure le pilote de fusion `neverd merge-project`, qui fusionne chaque table ligne par ligne et champ par champ, de sorte que des modifications à des adresses différentes n’entrent jamais en conflit et que seule une ligne modifiée différemment des deux côtés est marquée en conflit. L’atelier surveille le dossier et charge les changements que git ou un autre outil y apporte pendant qu’il est ouvert. Des scripts et des agents IA peuvent modifier directement les fichiers JSON, ou utiliser la CLI (`neverd annotate`, `rename`, `function-edits`, `items`, `operands`, `bookmarks`) tant qu’aucun atelier ne détient le projet, ou la connexion MCP de l’atelier lorsqu’il en détient un.

## Bases de données

**Fichier → Empaqueter la base de données** écrit le projet et son binaire dans un seul fichier SQLite, `ls.nddb` pour `ls`, en enregistrant d’abord les commentaires en attente ; chaque empaquetage est une transaction, si bien qu’une base n’est jamais laissée à moitié écrite. Ouvrez directement un fichier `.nddb` pour poursuivre un projet n’importe où, même sans le binaire d’origine : l’entrée est dépaquetée dans un répertoire de travail et vérifiée par rapport à son SHA-256, et **Fichier → Enregistrer** réécrit les modifications dans la base, en demandant d’abord si le projet qu’elle contient a changé entre-temps. Un binaire situé dans un dossier où vous ne pouvez pas écrire, comme `/usr/bin`, s’ouvre malgré tout, la base, les fichiers de commentaires et le verrou d’écriture étant conservés dans le répertoire de données de l’utilisateur. Chaque base porte l’identifiant d’application SQLite `NDDB`, de sorte qu’une base renommée s’ouvre toujours, et le fichier SQLite d’une autre application n’est jamais lu ni écrit.

## Modifications, historique et analyse

Les commentaires sont mis en attente puis enregistrés explicitement, tandis que les renommages, les modifications de fonctions et les éléments de données sont validés immédiatement. Ouvrir un autre fichier, redémarrer le worker ou quitter avec des modifications non enregistrées propose Enregistrer, Abandonner et Annuler. Les commandes d’annotation, de renommage, de modification de fonction et d’élément de données disposent d’un historique d’annulation et de rétablissement borné, lié au hachage de l’entrée, un journal en écriture anticipée récupère un enregistrement interrompu, et un seul worker possède une entrée modifiable grâce à un verrou consultatif du système d’exploitation.

- **Édition → Fonctions → Créer une fonction** (P) crée une fonction au curseur et **Supprimer la fonction** cesse de la traiter comme une fonction ; **Modifier la fonction** (Alt+P) ouvre la boîte de dialogue d’IDA avec le nom, la couleur et **Ne revient pas**. Les modifications sont conservées dans `functions.json`, que `neverd function-edits <input>` lit et écrit aussi.
- **Édition → Renommer** (N) nomme n’importe quelle adresse comme le montrent le listing et le pseudo-code. Un nom ne contient pas d’espace et n’est jamais un nom automatique tel que `sub_1234`. Les noms sont stockés dans `renames.json`, et `neverd rename <input> --addr <address> --to <name>` les écrit.
- **Édition → Code** (C) définit des instructions natives depuis l’octet sélectionné jusqu’à la fin d’un bloc de base, **Données** (D) fait défiler octet, mot, double mot et quadruple mot, **Chaîne** (A) fait de la chaîne située là un élément, et **Annuler la définition** (U) affiche les octets comme des octets. Les éléments sont stockés dans `items.json` (`neverd items <input> --data <address> --size 4`).
- **Édition → Type d’opérande** affiche le nombre d’un opérande en hexadécimal (Q), décimal (H), binaire (B), caractère (R), offset (O), à signe changé (`_`) ou en complément bit à bit (`~`). **Offset de structure** (T) classe les types locaux selon les accès que la fonction effectue par le même pointeur et applique le membre à chaque instruction qui l’utilise.
- **Édition → Définir le type** (Y) donne à une fonction, un paramètre, une variable locale ou globale une déclaration C tirée des types locaux du programme, vérifiée pendant la saisie. Les menus du pseudo-code proposent aussi **Scinder la variable**, **Associer à une variable** et **Dissocier la variable**. Chaque modification est une seule étape d’annulation, et les assertions de type sont stockées dans `code.json`.

L’ouverture d’un fichier ne lance jamais l’analyse du programme entier : le listing, la liste des fonctions, les références et le graphe proviennent du chargeur et d’un travail fonction par fonction, et le worker inactif ajoute les fonctions que trouve son détecteur, puis construit l’index des références en parallèle. **Options → Analyse → Analyse du programme entier** exécute le pipeline complet à la demande et ajoute au listing les tables de sauts de switch retrouvées. Lorsque l’analyse en temps d’inactivité est activée, le premier worker d’analyse rend aussi le pseudo-code avant votre première visite, en commençant par la plus petite fonction, en conservant le texte compact dans `local/render-ahead` et les faits du listing dans `local/listing-facts`, que vous pouvez supprimer à tout moment.

## Types aux sites d’appel

HighC suit les pointeurs d’enregistrement à travers les copies locales, les sauvegardes privées de pile et les jonctions de branches, si bien que les accès aux membres conservent leurs noms de champs lorsque les chemins s’accordent sur le type. Pour les vtables primaires Itanium ordinaires d’ELF et de Mach-O, un récepteur typé et des emplacements relogés validés identifient la méthode virtuelle déclarée : l’appel affiche un commentaire `virtual` et gagne des références `vcall` et `vslot`. Elles décrivent la déclaration du type statique et ne prouvent pas la cible de redéfinition à l’exécution. Dans **Pseudo-code** ou **LLVM C**, placez le curseur sur une ligne d’appel et choisissez **Définir le type d’appel** : saisissez une déclaration C complète telle que `int log(const char *format, ...);` et listez les types réels des arguments de fin, un par ligne. Le prototype s’applique à cet appel dans les deux vues C. La fonctionnalité accepte les ABI C scalaires et à pointeurs sur x64 et AArch64 pour PE, ELF et Mach-O, et une valeur de registre, une écriture de pile sortante ou un porteur flottant variadique non prouvés font refuser la modification, sans inventer d’argument.

## Langues, requêtes et MCP

L’interface démarre en anglais et regroupe les 11 langues du projet ; **Options → Langue** bascule immédiatement sans recharger l’analyse, et l’arabe met en miroir le cadre des fenêtres tandis que le code et les adresses restent de gauche à droite. **Options → Général** choisit le thème (Dark+, Light+, Sombre à contraste élevé, Clair à contraste élevé ou Système, qui suit le mode clair ou sombre du bureau et son réglage de contraste élevé).

Changer de langue met à jour sur place la barre d’outils F5, le statut, les résumés repliés, le démarrage rapide et la boîte Aller à, en conservant la vue, la sélection et le texte saisi. Si le volet F5 se rétrécit, les libellés des boutons disparaissent d’abord ; les icônes et les infobulles restent. Si les icônes ne tiennent plus, les boutons passent sous le sélecteur de vue. Élargir le volet rétablit les libellés.

**Affichage → Ouvrir les sous-vues → Requêtes d’analyse** exécute les requêtes intégrées de métadonnées d’image, de fonctions et de chaînes. Les résultats utilisent la police de code de l’atelier. En changer la taille conserve la sélection de texte. **Importer des requêtes** ajoute des définitions de requêtes en lecture seule depuis un fichier JSON versionné ; elles ne peuvent pas exécuter de scripts (voir le schéma de manifeste dans le [protocole du worker](../../tools/neverd-worker/PROTOCOL.md#declarative-contribution-manifests)). La CLI expose les mêmes catégories, chacune avec `--json` :

La liste des requêtes reçoit le focus à l’ouverture. Utilisez les flèches pour choisir une requête. La liste s’élargit pour afficher les commandes si la place le permet. Faites glisser le séparateur pour régler sa largeur.

| Opération de requête | Exemple CLI |
|---|---|
| `metadata` | `neverd info binary --json` |
| `functions` | `neverd funcs binary --json` |
| `strings` | `neverd strings binary --json` |
| `disasm` | `neverd disasm binary --func=main --json` |
| `decompile` | `neverd decompile binary --func=main --json` |
| `xrefs` | `neverd xrefs binary --addr=0xADDRESS --json` |

Pour réutiliser une requête, enregistrez sa commande et ses options dans un fichier d’arguments texte tel que `functions.args` :

```text
funcs
--json
```

Exécutez-la sur n’importe quelle entrée avec `neverd @functions.args binary`. **Affichage → Ouvrir les sous-vues → Connexions MCP** ne démarre des connexions que sur demande : des programmes stdio locaux avec une liste d’arguments explicite, et Streamable HTTP avec vérification TLS, identifiants bearer facultatifs et fichier d’AC personnalisé. Ici, MCP est un client d’interopérabilité, pas un fournisseur de modèles. Le serveur MCP natif de NeverD, `neverd-mcp`, parle le JSON-RPC délimité par des sauts de ligne de MCP 2025-11-25 et exécute le moteur dans son propre processus :

```sh
neverd-mcp --file /absolute/path/to/binary
```

Pour partager le projet de l’interface ouvert, activez le partage de session dans Connexions MCP et attachez-vous avec son fichier d’identifiants :

```sh
neverd-mcp --attach /absolute/path/to/credentials.json
```

L’attachement interroge le même worker et la même révision, ne démarre jamais un autre écrivain de projet, et prend fin à l’arrêt du partage, à la fermeture de l’interface ou à un changement du projet. Voir les [détails MCP](../../tools/neverd-mcp/README.md).

## Empaquetage et qualification

`cmake --install build-gui --prefix dist` invoque le script de déploiement de Qt pour les plugins Widgets, Svg et Sql, et le moteur correspondant ainsi que ses dépendances doivent figurer dans un paquet distribuable. macOS peut créer un bundle de développement signé ad hoc :

```sh
python3 tools/neverd-gui/package_macos.py --build-dir build-gui \
  --engine /absolute/path/to/libneverd.dylib \
  --qt-dir /path/to/Qt/6.12.0/macos --output dist/NeverD.app
```

C’est une application de développement, pas une version notarisée. Testez les boîtes de dialogue natives, les IME, l’accessibilité, les écrans à DPI mixtes et l’empaquetage de plateforme sur chaque plateforme cible avant une publication, car les tests hors écran ne les prouvent pas. `--startup-benchmark` écrit les jalons de démarrage, de l’entrée principale au premier listing peint (voir le [banc de mesure](../../tools/neverd-gui/benchmarks/README.md)). Consultez le [guide d’empaquetage](../../tools/neverd-gui/PACKAGING.md) pour les dépendances et les licences, et le [dossier de qualification](gui-qualification.md) pour les preuves mesurées et les critères de publication restants.

## Modifications interactives d’octets

Appuyez sur **J** dans une vue d’analyse ou dans la vue hexadécimale pour ouvrir le menu Patch ; une seconde touche choisit l’action : J (NOP), A (assembler), B (octets), F (remplir une plage d’instructions sélectionnée), G (toujours brancher), N (ne jamais brancher), I (inverser), S (sauter l’appel), K (sauter avec une valeur de retour), C (immédiat), W (réécrire la fonction), R (restaurer), P (octets modifiés) et E (exporter). Les mêmes actions figurent sous **Édition → Modifier le binaire** et dans le menu contextuel. Dans le désassemblage et la vue hexadécimale, **JJ** applique immédiatement un NOP, **JG**, **JN**, **JI** et **JS** appliquent leur modification d’une seule instruction après validation par le moteur, et Ctrl+Z et Ctrl+Shift+Z l’annulent et la rétablissent. Les modifications d’assemblage affichent un aperçu de l’encodage en direct en syntaxe Intel ou AT&T et complètent les encodages plus courts avec des NOP ; dans la vue hexadécimale, **F2** modifie l’octet courant.

Les lignes de listing modifiées portent un repère et une teinte, et les octets modifiés de la vue hexadécimale sont soulignés ; **Ctrl+Alt+P** ouvre le tableau **Octets modifiés**, et **Sortie** consigne chaque changement validé. Le fichier d’entrée reste inchangé et la superposition se trouve dans `patches.json`. **Réécrire la fonction en C** compile un remplacement avec clang, NeverC ou GCC dans un nouveau binaire et un reçu. **Produire un binaire modifié** rejoue la superposition depuis l’entrée immuable dans un nouveau fichier, refuse les destinations existantes, recalcule les sommes de contrôle PE et ne supprime les signatures de code que sur demande explicite. La CLI prévisualise, applique, annule et exporte les modifications d’octets :

```sh
neverd patch-bytes program --address 0x401000 --kind nop
neverd patch-bytes program --address 0x401000 --kind nop --apply
neverd patch-bytes program --address 0x401000 --revert
neverd patch-bytes program --export -o program.patched
```

Python expose `preview_byte_patch`, `apply_byte_patch`, `revert_byte_patch`, `byte_patches`, `save_byte_patches`, `load_byte_patches`, `assemble` et `export_byte_patches`.

## Plugins de processus externes

**Plugins → Gestionnaire de plugins** importe un manifeste de processus, modifie l’activation enregistrée, relance l’activation, affiche les diagnostics et désinstalle les enregistrements. Les commandes et l’historique des tâches sont regroupés par nom de plugin et identifiant stable, et les fournisseurs s’exécutent hors de l’interface, de sorte que leur exécution de tâches survit à la fermeture du volet des tâches. Voir les [plugins de processus de l’interface](gui-plugins.md), [NPH](plugin-host.md) et les [exemples de SDK indépendant](process-plugin-sdk.md).

Voir les [corrections de cadre de pile](../gui-stack-frame.md) et les [tableaux, alignement et opérandes d’énumération](../gui-data-presentation.md).
