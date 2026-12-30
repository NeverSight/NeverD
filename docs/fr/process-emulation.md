**Langues** : [English](../process-emulation.md) | [简体中文](../zh-CN/process-emulation.md) | [繁體中文](../zh-TW/process-emulation.md) | [日本語](../ja/process-emulation.md) | [한국어](../ko/process-emulation.md) | [Français](process-emulation.md) | [Deutsch](../de/process-emulation.md) | [Español](../es/process-emulation.md) | [Italiano](../it/process-emulation.md) | [Русский](../ru/process-emulation.md) | [العربية](../ar/process-emulation.md)

> Mise à jour : consultez le [contrat actuel](../linux-network-contracts.md#poll-and-epoll-waits) pour poll/epoll et stdio avec tampon. Les restrictions de cette page à un délai nul et à GKI décrivent le sous-ensemble précédent de poll.

[← Index de la documentation](README.md)

# Émulation de processus invités

`neverd emulate` exécute une image sous un profil explicite d’OS invité. Le transport CPU, l’analyse d’image, l’entrée du processus et les services OS ont des propriétaires distincts. Activez `NEVERD_ENABLE_CPU_EMULATION=ON` ; l’émulation des pilotes l’inclut aussi.

Le premier profil `linux-elf64-v1` exécute des ELF `ET_EXEC` x64/AArch64 et des PIE statiques `ET_DYN` auto-relocatifs à CPL3 ou EL0. Il charge de vrais segments ELF, construit la pile initiale, reprend par quanta et traite les requêtes explicites d’appels système Linux. C’est un modèle de processus autonome, pas une distribution Linux complète ni une promesse d’exécuter n’importe quel binaire libc. Liaison dynamique, signaux, threads, systèmes de fichiers et services non pris en charge échouent explicitement.

<!-- i18n-section: cli-sdk -->

## CLI et SDK

```bash
neverd emulate guest.elf --profile=linux-elf64-v1 \
  --options='{"backend":"auto","arguments":["guest","argument"],"environment":["MODE=test"],"instruction_limit":100000}'
neverd emulate guest.elf --profile=linux-elf64-v1 --options-file request.json -o report.json
```

Utilisez `--options-file` à la place de `--options` pour lire une requête JSON depuis un fichier. Avec `-o`, le rapport est écrit dans le fichier indiqué et non sur la sortie standard, même si le programme invité échoue ou si son exécution est incomplète. Une erreur de requête ou d’écriture renvoie 1.

Les hôtes Linux compatibles choisissent KVM et les hôtes Windows compatibles WHP ; les autres combinaisons d’ISA hôte/invité utilisent Unicorn. Avec `auto`, la virtualisation matérielle de l’hôte est préférée. Si l’hôte ne peut pas la fournir (pas d’accès au périphérique, API trop ancienne, capacité manquante ou absente de la compilation), la même requête s’exécute sur Unicorn et `backend_selection_reason` indique le backend indisponible et la raison. Un backend choisi explicitement n’est jamais remplacé : s’il est indisponible, c’est l’erreur. L’ELF conserve le modèle de processus Linux même sous Windows. Voir [exécution CPU](cpu-execution.md) pour l’inventaire d’instructions et ses limites.

Le profil Linux exécute le contrat checked user du jeu d’instructions de l’image ; un `execution_contract` nommant un autre contrat est rejeté avant l’exécution de tout code invité. `CPUID`, `RDTSC` et `RDSSP` de l’invité lisent le [processeur checked user](cpu-execution.md) ; une bibliothèque C choisit donc ses chemins SSE2 de base sur chaque backend.

Le CLI émet un seul rapport JSON. Code de sortie 0 si l’invité rend la main ou se termine avec un état nul, 2 si son état de sortie est non nul, 3 pour une exécution incomplète (défauts et limites inclus), 1 pour une configuration/API invalide. L’état réel figure dans `exit_status`. L’entrée C additive [`neverd_emulate_process_json`](../../include/neverd/sdk/NeverDCAPIProcess.h) reçoit une session, un chemin non vide, un profil explicite et un JSON d’options facultatif. Libérez le résultat avec `neverd_free_string` ; NULL indique un échec de configuration détaillé par `neverd_last_error`. Un défaut invité ou un arrêt sur ressource renvoie un rapport. L’image d’analyse de la session n’est ni requise ni modifiée.

[`neverd_elf_dependencies_json`](../../include/neverd/sdk/NeverDCAPIProcess.h) indique ce que demande l’édition de liens dynamique Linux d’un fichier ELF, sans le charger ni l’exécuter : son architecture, son chemin `PT_INTERP` ou null et ses noms `DT_NEEDED` dans l’ordre du fichier. L’appelant résout ces noms selon ses propres règles et fournit les fichiers via `linux_files` ; le moteur ne lit aucun autre fichier. Les noms qui ne sont pas de l’UTF-8 valide échouent, car l’interpréteur les ouvre octet par octet. Python l’expose comme `Session.elf_dependencies`.

```python
report = session.emulate_process(
    "guest.elf", "linux-elf64-v1",
    '{"backend":"unicorn","arguments":["guest"],"environment":[]}',
)
output = bytes.fromhex(report["stdout_hex"])
```

<!-- i18n-section: options-results -->

## Options et résultats

L’objet JSON des options admet au plus 64 KiB de métadonnées et 34880 KiB au total. Les métadonnées excluent deux caractères hexadécimaux par octet validé des images DEX et des écritures de journal Android, des fichiers ordinaires et de l’entrée standard Linux, ainsi que des données TCP/UDP hors ligne. TCP et UDP se partagent une limite de 1 MiB de données décodées. Les adresses des pairs et le surcoût des échappements JSON restent des métadonnées. Champs inconnus/null, types incorrects, NUL intégrés aux chaînes et limites non positives sont rejetés.

| Option | Défaut | Contrat |
|---|---|---|
| `backend` | `auto` | `auto`, `unicorn`, `kvm` ou `whp` |
| `arguments` | Nom du fichier d’entrée | argv complet, argv[0] inclus ; vide = défaut |
| `environment` | `[]` | Chaînes invité explicites ; l’environnement hôte n’est jamais hérité |
| `instruction_limit` | 100000 | Tentatives d’instruction admises et partagées |
| `event_limit` | 10000 | Événements syscall, facturés avant le service OS |
| `timeout_microseconds` | 5000000 | Deadline monotone démarrant après le setup du processus |
| `memory_limit` | 67108864 | Budget mémoire physique/mappé |
| `stack_size` | 1048576 | Pile alignée sur page dans le budget |
| `output_limit` | 1048576 | Total des octets stdout/stderr capturés |
| `instruction_quantum` | 1024 | Intervalle d’admission avant cession à la runtime |
| `linux_kernel` | Absent | Branche GKI explicite, catalogue fixe de tâches invitées, identité uname déclarée ou interfaces du noyau observées absentes |
| `linux_priority` | Absent | Valeurs nice explicites par tâche et droits de l’appelant pour les services Linux bruts de priorité |

`schema_version` vaut 1. Le rapport inclut profil, architecture, backend sélectionné et motif, `stop_reason`, `exit_status` nullable, diagnostic, PC d’entrée/courant, compteurs, enregistrements de services et dernière sortie CPU typée. Adresses, numéros syscall, registres d’arguments et bits de retour sont des chaînes hexadécimales **sans** `0x` ; `stdout_hex`/`stderr_hex` préservent NUL et UTF-8 invalide. Un résultat syscall null signifie aucun retour modélisé (exit ou requête non prise en charge, par exemple), et non un zéro réussi.

<!-- i18n-section: linux-semantics -->

## Sémantique du profil Linux

`writev` partage ces sorties sur x64/ARM64 et via Android Bionic. Il importe au plus 1024 entrées `iovec` avant toute sortie, refuse les longueurs négatives avec `EINVAL`, valide les plages utilisateur et applique le plafond Linux aligné sur les pages. Un descripteur invalide renvoie `EBADF` avant accès au vecteur ; des métadonnées illisibles renvoient `EFAULT` sans sortie. Une faute de données ultérieure conserve le préfixe copié. Le budget couvre tout le vecteur et les deux flux avant publication. `write` et `writev` utilisent les 32 bits bas du descripteur ; le nombre d’entrées suit aussi l’import Linux sur 32 bits. Seule Bionic convertit les erreurs négatives brutes en `-1` et `errno`. `LinuxOutputNativeTests` exécute dix cas originaux sur Linux hôte avec redirections vers des fichiers ordinaires ; les cas modélisés x64/ARM64 vérifient aussi les budgets. Voir le [contrat d’import Linux](https://github.com/torvalds/linux/blob/v6.12/lib/iov_iter.c).

La politique OS réutilise les en-têtes de programme déjà décodés par le chargeur ELF. Elle vérifie tags ABI, alignement des segments, tables d’en-têtes mappées et limites d’adresses utilisateur. Un plan générique vérifie étendues, permissions, chevauchements et budget avant allocation, et ne publie qu’un espace privé entièrement préparé. Il conserve préfixes/restes des pages de fichier, met BSS à zéro, respecte les droits de segment et réserve des pages de garde de pile. Les dispositions à pages chevauchantes et en-têtes contradictoires sont rejetés sans supposition.

Le PIE statique utilise un load bias déterministe d’au moins `0x40000000`, augmenté pour respecter les alignements `PT_LOAD` supérieurs. Segments, PC d’entrée et `AT_PHDR`/`AT_ENTRY` partagent ce biais ; les valeurs originales des en-têtes restent inchangées et `AT_BASE` vaut zéro sans interpréteur. Le mappage utilise les octets du fichier original, jamais les fixups d’analyse ; le guest réalise ses propres relocations et initialisation. Le loader décode `PT_DYNAMIC` depuis des enregistrements bornés du fichier original, indépendamment des sections. Présente, la table doit être lisible, terminée et contenir au plus 4096 entrées. Un programme avec `PT_INTERP` entre par cet interpréteur, qui doit être un fichier du catalogue `linux_files` exactement au chemin nommé ; le modèle ne lit jamais un chemin de l’hôte et ne fournit pas d’éditeur de liens dynamique propre. L’interpréteur doit être une image `ET_DYN` de la même architecture sans `PT_INTERP` propre ; il est projeté à la première adresse de mmap, `0x100000000`, alignée pour ses segments, et on y entre avec ce décalage comme `AT_BASE`, comme le fait [`load_elf_binary`](https://github.com/torvalds/linux/blob/v6.12/fs/binfmt_elf.c) de Linux. `AT_PHDR` et `AT_ENTRY` du programme restent dans le vecteur auxiliaire, et la rupture du programme suit le programme. L’interpréteur charge les dépendances via le catalogue ; sans `PT_INTERP`, les étiquettes externes de dépendance, de filtre et d’audit restent rejetées, puisque personne ne les chargerait.

La pile initiale contient argc/argv/envp/auxv alignés, PHDR/PHENT/PHNUM, entry, taille de page et identités. PID/TID/UID/GID modélisés valent 1000. `AT_RANDOM` contient les 16 premiers octets du SHA-256 d’entrée pour la reproductibilité ; c’est une politique déterministe du modèle, pas une entropie cryptographique. Sur x64, `AT_HWCAP` est l’EDX de la feuille 1 de CPUID du processeur checked user, comme Linux le signale ; `AT_HWCAP2` et les valeurs AArch64 sont nuls. Aucun vDSO n’est fourni.

Les appels implémentés sont `write`, `writev`, `exit`, `exit_group`, `getpid` et `gettid`, `mmap`, `mprotect`, `munmap`, `brk`, avec des numéros distincts pour [x64](https://github.com/torvalds/linux/blob/master/arch/x86/entry/syscalls/syscall_64.tbl) et [ARM64](https://github.com/torvalds/linux/blob/master/include/uapi/asm-generic/unistd.h). Le retour d’un SYSCALL x64 applique les clobbers RCX/R11, RAX et le PC suivant. ARM64 utilise x8 pour le numéro et x0 pour le résultat. Les appels inconnus arrêtent l’exécution avec `unsupported_service` ; aucun syscall hôte n’est exécuté.

Sont aussi implémentés `set_tid_address`, `set_robust_list`, `prlimit64` et `getrandom`. `set_tid_address` enregistre le mot et renvoie le TID de l’appelant ; `set_robust_list` n’accepte que la tête LP64 de 24 octets et renvoie sinon `EINVAL`. Quand une tâche d’une charge multithread se termine, son mot `clear_child_tid` est mis à zéro, une faute étant ignorée comme sous Linux ; une liste robuste qui détient encore un futex ou un verrou en attente arrête la charge, car le parcours owner-died n’est pas modélisé. `prlimit64` cherche la tâche par ID (`ESRCH` sinon), vérifie la ressource (`EINVAL` à partir de 16), puis copie l’ancienne limite : `RLIMIT_STACK` est la projection fixe de `stack_size`, qui ne croît jamais, et `RLIMIT_NOFILE` est `linux_files.descriptor_limit`. Les autres ressources et toute écriture de limite s’arrêtent comme non prises en charge. `getrandom` valide ses drapeaux comme Linux, borne la longueur au plafond de transfert et vérifie toute la plage avant de copier ; une faute après des octets copiés renvoie ce préfixe. Ses octets proviennent d’un flux déterministe du modèle : le bloc N est le SHA-256 du SHA-256 de l’entrée suivi de N en entier 64 bits little-endian. Comme `AT_RANDOM`, c’est une entropie de modèle explicitement reproductible, non un aléa cryptographique, et aucune requête ne bloque. Voir les implémentations Linux de [getrandom](https://github.com/torvalds/linux/blob/v6.12/drivers/char/random.c), de [prlimit64](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c) et de la [liste robuste](https://github.com/torvalds/linux/blob/v6.12/kernel/futex/core.c).

Sous Linux et Android, `getppid` renvoie `linux_files.dynamic_proc.parent_pid`. Avec `prctl`, `PR_SET_NAME` copie jusqu’à 15 octets du nom du thread et `PR_GET_NAME` écrit 16 octets complétés par des zéros. Le nom initial vient de `dynamic_proc.name`. Chaque nouveau thread hérite du nom actuel de son créateur. `/proc/thread-self/comm` indique le nom du thread appelant. `get_robust_list` prend un TID local (0 pour le thread courant) et écrit deux valeurs de 64 bits, d’abord la taille 24 puis le pointeur vers la tête de liste.

`getresuid` et `getresgid` écrivent les identifiants réel, effectif et sauvegardé dans cet ordre. Chacun vaut 1000 sur 32 bits. Une erreur conserve les écritures précédentes. Sous `linux_files.dynamic_proc`, `groups`, `process_group_id` et `session_id` alimentent respectivement `getgroups`, `getpgid`/`getpgrp` et `getsid`. Un tableau vide déclare l’absence de groupes supplémentaires. Sans la valeur demandée, la requête locale s’arrête. Sur arm64, `getpgid(0)` interroge le groupe courant. Bionic propose `getpgrp()` sur les deux architectures.

La recherche part de la racine, du répertoire courant ou, si la fonction le permet, d’un descripteur de répertoire. Pour chaque répertoire traversé dont les métadonnées sont connues, la première catégorie applicable détermine le droit de recherche (propriétaire, groupe principal ou supplémentaire, autres). Son absence renvoie `EACCES` même si le composant suivant manque. Un chemin relatif ne revérifie pas les ancêtres du point de départ.

Les modèles TLS statiques `PT_TLS` sont validés comme faits du loader : un seul modèle, étendues fichier/mémoire bornées, alignement congruent et octets initialisés lisibles. Le démarrage guest alloue/initialise les blocs TLS et installe le pointeur de thread ; le modèle Linux n’invente ni TCB ni DTV propre à libc. Cela permet le TLS local-exec généré par compilateur dans les programmes freestanding. Un interpréteur chargé met en place lui-même le TLS dynamique ; les threads OS restent hors périmètre.

Sur x64, `arch_prctl` prend en charge `ARCH_SET_FS`, `ARCH_GET_FS`, `ARCH_SET_GS` et `ARCH_GET_GS`. Set accepte une base d’espace utilisateur même non mappée ; les déréférencements ultérieurs vérifient toujours les droits. Une base noyau renvoie `EPERM` invité ; une destination Get invalide renvoie `EFAULT` sans défaut CPU. Les autres opérations échouent explicitement. ARM64 installe `TPIDR_EL0` par `MSR` ; `MRS`, accès mémoire FS/GS et restauration de contexte préservent le pointeur entre quanta et entrées backend. Cela n’implémente pas d’ordonnanceur.

Les descripteurs 1 et 2 sont des puits d’octets virtuels. `write` valide les pages utilisateur lisibles, renvoie le préfixe lisible si une page suivante est inaccessible et `EFAULT` si aucun octet ne l’est. Un descripteur invalide donne `EBADF` ; une écriture de longueur nulle valide encore la plage utilisateur, sans exiger de page mappée ni lire les données. L’atomicité des pipes Linux et les fichiers ne sont pas modélisés. La limite de sortie arrête avant publication d’une écriture trop grande.

Les services de mémoire anonyme partagent l'espace d'adressage et le budget physique de l'image et de la pile. `mmap` accepte `MAP_PRIVATE | MAP_ANONYMOUS`, éventuellement avec `MAP_FIXED` et les `MAP_DENYWRITE` et `MAP_NORESERVE` que Linux ignore pour les projections privées, avec `PROT_NONE`, `PROT_READ`, `PROT_READ | PROT_WRITE`, `PROT_READ | PROT_EXEC` ou RWX lisible. Les adresses suggérées libres et alignées sont respectées ; sinon, la recherche part de `0x100000000`, puis de l'adresse utilisateur minimale, en réservant les gardes de pile. Ce placement déterministe ne simule pas l'ASLR Linux. Les nouvelles pages sont indépendantes et remplies de zéros ; une suppression partielle peut libérer les pages non épinglées. Une projection CPU ou une vue du stockage conservée peut prolonger la vie d'une allocation retirée.

Les longueurs sont arrondies aux pages. `munmap` tolère les trous et suppressions répétées ; `mprotect` modifie le préfixe mappé avant de retourner `ENOMEM` au premier trou. `PROT_NONE` conserve l'allocation et les octets sans autoriser l'accès invité. L'appel brut `brk` retourne la limite demandée en cas de succès et l'ancienne en cas d'échec, contrairement au zéro/moins un du wrapper libc. La limite initiale est la fin d'image alignée sur une page. L'extension respecte les autres mappings et le budget ; la réduction conserve les octets de la page partielle restante. Les règles et priorités d'erreur suivent les services Linux de [mapping](https://github.com/torvalds/linux/blob/v6.8/mm/mmap.c) et de [protection](https://github.com/torvalds/linux/blob/v6.8/mm/mprotect.c).

`MAP_FIXED` renvoie `ENOMEM` pour une plage au-delà de la limite utilisateur, puis `EINVAL` pour une adresse non alignée et `EPERM` sous `0x10000`, et ne remplace ce qui y était projeté qu’une fois toutes les autres vérifications passées. Les pages remplacées comptent comme libérées dans le budget mémoire ; un remplacement qui le dépasserait encore renvoie `ENOMEM` et les conserve, comme Linux les conserve quand sa limite d’espace d’adressage refuse. Si l’allocation des nouvelles pages échoue ensuite, la plage reste non projetée. Remplacer la pile, ses gardes, un périphérique ou un objet GPU s’arrête. Une projection privée d’un fichier du catalogue copie ses octets à sa création : le contenu jusqu’à la fin du fichier, des zéros jusqu’à la fin de la dernière page et aucun accès aux pages entièrement après la fin, qui restent inaccessibles quelle que soit la protection donnée ensuite (Linux envoie SIGBUS à l’accès). `MAP_FIXED` et `munmap` remplacent ces pages, comme le fait un éditeur de liens dynamique qui projette toute l’étendue d’une bibliothèque puis chaque segment par-dessus. Un décalage non aligné donne `EINVAL` avant la recherche du descripteur. Après le placement, une dernière page au-delà du plus grand décalage de fichier donne `EOVERFLOW` ; le fichier doit ensuite être lisible, donc un flux de sortie déclaré comme tube donne `EACCES`, et un flux d’entrée déclaré comme tube, un répertoire, un epoll ou un descripteur de processus n’a pas de projection (`ENODEV`). Projeter un fichier mémoire inscriptible, un périphérique, un fichier proc, un socket ou un flux standard non déclaré s’arrête, de même que `madvise(MADV_DONTNEED)` sur des pages de fichier. `pread64` lit à son décalage sans déplacer le curseur : un décalage négatif donne `EINVAL`, un tube `ESPIPE` et un répertoire `EISDIR`. `ptrace(PTRACE_TRACEME)` fait du parent le traceur de la tâche une seule fois puis renvoie `EPERM`, comme pour un programme non lancé sous un débogueur ; un arrêt sur signal ultérieur d’une tâche tracée attend son traceur, non modélisé, donc lui livrer un signal autre que SIGKILL s’arrête. Les autres requêtes ptrace s’arrêtent. Voir les implémentations Linux de [mmap](https://github.com/torvalds/linux/blob/v6.12/mm/mmap.c) et de [ptrace](https://github.com/torvalds/linux/blob/v6.12/kernel/ptrace.c).

`futex` est servi tant que l’appelant est la seule tâche de son processus, comme l’est tout processus Linux brut ici, selon [`kernel/futex`](https://github.com/torvalds/linux/tree/v6.12/kernel/futex). Pour les commandes avec délai, celui-ci est d’abord copié et validé (`EFAULT`, `EINVAL`) ; `FUTEX_CLOCK_REALTIME` avec une commande qui ne mesure aucun délai sur cette horloge, ou une commande inconnue, donne `ENOSYS` ; un ensemble de bits vide ou un mot non aligné donne `EINVAL`, et un mot au-delà de la plage utilisateur `EFAULT`. Un réveil ne trouve alors personne en attente et renvoie 0 ; un réveil partagé exige d’abord sa page (`EFAULT`), un réveil privé non. Une attente lit le mot (`EFAULT`) et renvoie `EAGAIN` s’il diffère ; s’il correspond, l’appelant dormirait sans autre tâche pour le réveiller, donc l’exécution s’arrête, comme pour une attente avec délai. Les commandes de remise en file, wake-op et héritage de priorité, qui agissent sur d’autres tâches, s’arrêtent, de même que tout futex tant qu’un invité Android a plus d’une tâche.

Les mappings partagés de fichiers ordinaires et anonymes, la croissance descendante, les grandes pages, le verrouillage, les clés de protection, les politiques exécution seule/écriture seule et les autres drapeaux restent explicitement non pris en charge : arrêt avant tout effet publié ou retour inventé. Les erreurs ordinaires de plage, longueur et alignement du sous-ensemble admis retournent une erreur invitée et permettent de poursuivre. Aucun pointeur ni demande de mapping invité n'est transmis à l'OS hôte.

Les processus Linux LP64 et Android natifs utilisent par défaut des pages de 4096 octets. AArch64 accepte aussi 16384 et 65536 octets. Les segments ELF, les projections de périphériques et les observations de résidence doivent respecter ce choix. KGSL exige 4096 octets.

```json
{"linux_kernel":{"page_size":16384}}
```

`sched_yield` renvoie 0. Une tâche Linux invitée seule reprend immédiatement. Sous Android API 28, l’appel système direct, `syscall` et la fonction Bionic du même nom écrivent le résultat avant de passer la main au prochain thread invité prêt à s’exécuter. Si aucun autre thread n’est prêt, l’appelant continue. Le budget total d’instructions reste inchangé lors du changement de thread.

Les objets facultatifs `linux_kernel.cpu` et `linux_kernel.sysinfo` fournissent les données de l’invité à `getcpu`, `sched_getaffinity`, `sysinfo` et Bionic. Dans cet exemple, six CPU sont en ligne et le masque initial autorise les CPU 2 et 3. Pour `sched_setaffinity`, `allowed_cpus` associe chaque CPU actif autorisé à son nœud NUMA. Chaque thread hérite du masque de son créateur puis peut le modifier indépendamment. Si le nouveau masque exclut le CPU courant, le thread passe au CPU autorisé de plus petit identifiant. Le modèle ne consulte pas l’hôte.

```json
{"linux_kernel":{
  "cpu":{"current":3,"node":0,"nr_cpu_ids":8,"mask_bytes":8,
         "configured":8,"online":6,"affinity":[2,3],
         "allowed_cpus":[{"cpu":2,"node":0},{"cpu":3,"node":0},
                         {"cpu":5,"node":1}]},
  "sysinfo":{"uptime":2700,"loads":[32768,65536,98304],
             "totalram":8589934592,"freeram":1073741824,
             "sharedram":4194304,"bufferram":67108864,
             "totalswap":2147483648,"freeswap":1073741824,
             "procs":143,"totalhigh":0,"freehigh":0,"mem_unit":1}
}}
```

Pour `rseq` (334 sur x86-64, 293 sur arm64), `prepare_linux_process.py` déclare l’appel absent si `CONFIG_RSEQ=n`. En l’absence de données, la disponibilité reste inconnue. Chaque thread s’enregistre séparément. Pour activer l’appel, précisez `linux_kernel.cpu` et `linux_kernel.rseq` avec `abi` et `clear_on_register`. GKI utilise `cpu_id` jusqu’à 6.1 et `extended` à partir de 6.6. Les formats `extended` et `v2` exigent une entrée `mm_cids` par CPU autorisé. La migration actualise la zone. Si une section critique doit être interrompue, l’exécution s’arrête avec `unsupported_service`. [Exemple et alignement](../process-emulation.md).

```json
{"linux_kernel":{
  "cpu":{"current":2,"node":0,"nr_cpu_ids":8,"mask_bytes":8,
         "configured":8,"online":6,"affinity":[2,3],
         "allowed_cpus":[{"cpu":2,"node":0},{"cpu":3,"node":0}]},
  "rseq":{"abi":"extended","clear_on_register":true,
          "mm_cids":[{"cpu":2,"mm_cid":1},{"cpu":3,"mm_cid":0}]}
}}
```

L’entrée facultative `linux_kernel` consigne l’absence explicitement observée d’interfaces du noyau. Par exemple, un fixture sans implémentation de `pidfd_open` utilise :

```json
{"linux_kernel":{"unavailable_syscalls":["pidfd_open"]}}
```

L’appel brut sélectionné retourne -ENOSYS avant la validation des arguments, comme une entrée de noyau absente, sans créer de descripteur ni modifier la mémoire invitée. Le wrapper `syscall` de Bionic conserve sa conversion habituelle -1/errno. L’entrée omise et une liste vide maintiennent la limite non prise en charge de cette interface ; les autres appels inconnus ne deviennent pas ENOSYS. `pidfd_open`, `rseq`, `close_range`, `epoll_pwait2`, `statx` et `faccessat2` sont admis ; les noms inconnus, doublons et types incorrects sont rejetés. Une bibliothèque C enregistre rseq au démarrage et continue sans lui après ENOSYS, comme sur un noyau compilé sans `CONFIG_RSEQ`. Cette entrée ne déduit ni version du noyau, ni disponibilité sur l’hôte, ni implémentation fonctionnelle de pidfd. Voir [l’implémentation des appels manquants du noyau](https://github.com/torvalds/linux/blob/master/kernel/sys_ni.c).

Un objet facultatif `linux_kernel.uname` déclare l’identité que renvoie `uname` : exactement `nodename`, `release`, `version` et `domainname`, chacun d’au plus 64 octets sans NUL, le `__NEW_UTS_LEN` du noyau. Le nom du système est `Linux` et la machine suit l’architecture de l’invité, `x86_64` ou `aarch64`. `uname` copie tout l’utsname complété par des NUL ; un tampon non inscriptible renvoie `EFAULT` et un tampon partiellement inscriptible s’arrête. Sans la déclaration l’appel s’arrête, car aucune identité de l’hôte n’est jamais lue. Une bibliothèque C compare la version au plus ancien noyau qu’elle prend en charge. Voir [newuname](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c).

Un `linux_kernel.gki` explicite sélectionne une branche Android common publiée de 5.10 à 6.18. Le sous-ensemble implémente `pidfd_open` pour le processus vivant du modèle et les tâches invitées déclarées, ainsi que l’import vectoriel selon la version. Il partage la table de `linux_files`; Bionic et les traps bruts partagent propriété et ordre des erreurs. GKI est incompatible avec une observation de `pidfd_open` absent. Le tableau facultatif `linux_kernel.tasks` déclare un catalogue fixe et fermé de tâches supplémentaires, avec des entrées comme `{ "id": 2000, "group_leader": true }`. Son omission laisse la recherche étrangère non prise en charge; un tableau vide ne connaît que le chef de groupe courant. Un PID hors du catalogue déclaré renvoie ESRCH. Catalogue et observations de priorité doivent être cohérents; le catalogue est incompatible avec les threads Android coopératifs. Le niveau API Android ne sélectionne pas le noyau. Voir les huit sources, descripteurs, tests et limites dans les [contrats GKI publiés](android-gki-kernels.md).

Linux ELF64 et Android API 28 partagent deux jeux facultatifs d’observations de tâches. Cet exemple fournit les compteurs du processus et de ses enfants ainsi que les paramètres d’ordonnancement du thread initial. Les valeurs observées restent fixes au fil des appels.

```json
{"linux_priority":{"tasks":[{"id":1000,"nice":2}]},
 "linux_kernel":{
   "resource_usage":{
     "elapsed_ticks":9001,
     "self":{"user_ns":22999000,"system_ns":4000000,"maxrss_kib":8192,
             "minflt":42,"majflt":0,"inblock":2,"oublock":0,"nvcsw":6,"nivcsw":1},
     "children":{"user_ns":0,"system_ns":0,"maxrss_kib":0,
                 "minflt":0,"majflt":0,"inblock":0,"oublock":0,"nvcsw":0,"nivcsw":0}},
   "scheduling":[{"id":1000,"policy":0,"priority":0,"reset_on_fork":false,
     "rr_interval_ns":0,
     "attributes":{"runtime_ns":4000000,"deadline_ns":0,"period_ns":0,
                   "util_min":0,"util_max":1024,"deadline_flags":0}}]}}
```

- [`getrusage`](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c#L1694-L1788) lit `linux_kernel.resource_usage.self`, `children` ou la ligne du thread appelant dans `threads`. Chaque ligne contient neuf compteurs, avec un `id` supplémentaire pour un thread. Le résultat de 144 octets tronque les temps CPU à la microseconde et met les champs inutilisés à zéro. `maxrss_kib` correspond à des pages invitées entières, en Kio, et prend la même valeur pour les threads et leur processus.
- [`times`](https://github.com/torvalds/linux/blob/v6.12/kernel/sys.c#L970-L992) renvoie `elapsed_ticks`. Un pointeur non nul exige aussi `self` et `children`. Les 32 octets contiennent leurs temps utilisateur et système en unités de 100 Hz, indépendamment de `linux_time.tick_hz`. L’exemple donne `[2,0,0,0]`.
- [`sched_getscheduler`, `sched_getparam` et `sched_getattr`](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/syscalls.c#L958-L1091) cherchent dans `linux_kernel.scheduling` par identifiant. Zéro désigne l’appelant. Les autres identifiants doivent désigner un thread local vivant ou une tâche de `linux_kernel.tasks`. Une observation seule ne crée aucun thread. FIFO et RR utilisent les priorités 1 à 99, les autres politiques la priorité zéro. `reset_on_fork` positionne le bit `0x40000000` du résultat de la politique et le bit 0 des indicateurs d’attributs.
- `sched_getattr` exige les six champs de `attributes`. Les politiques normale, par lots, inactive et étendue prise en charge lisent la valeur nice courante dans `linux_priority`, y compris les modifications de `setpriority`. Les bornes vérifient `0 ≤ util_min ≤ util_max ≤ 1024`. Seule la politique à échéance utilise `deadline_ns`, `period_ns` et `deadline_flags` (masque `0x6`). Passez des indicateurs d’appel nuls et une taille entre 48 octets et une page invitée. L’appel écrit au plus 56 octets, indique la longueur dans `size` et préserve le reste.

Une observation manquante arrête le service. Si le catalogue des tâches est fermé, un identifiant absent renvoie `ESRCH`. Android propose aussi des [fonctions Bionic](https://android.googlesource.com/platform/bionic/+/android-9.0.0_r1/libc/SYSCALLS.TXT) pour les quatre premiers appels. Pour `sched_getattr`, utilisez un appel système direct ou `syscall`.

[`sched_rr_get_interval`](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/syscalls.c#L1475-L1526) lit `rr_interval_ns` dans la ligne de la tâche de `linux_kernel.scheduling`. Zéro est une valeur valide. Si le champ manque, la requête s’arrête. Le résultat `timespec` en LP64 indique les secondes et les nanosecondes restantes. Android propose aussi la fonction Bionic du même nom.

L’entrée facultative `linux_priority` déclare l’état nice des tâches de test ayant l’UID de l’appelant. Les appels bruts `setpriority` et `getpriority` partagent cet état entre Linux ELF64 et Android, sans changer les priorités de l’hôte.

```json
{"linux_priority":{"tasks":[{"id":1000,"nice":0}],
                   "cap_sys_nice":false,"rlimit_nice":0}}
```

Les identifiants sont des entiers signés positifs distincts sur 32 bits ; nice initial vaut -20..19 et `rlimit_nice` 0..40. `cap_sys_nice` et `rlimit_nice` valent par défaut false et 0. Un nouveau thread Android copie la valeur nice actuelle de son créateur. Les modifications ultérieures restent propres à chaque thread. Une requête visant un thread terminé renvoie `ESRCH`. Si nice est inconnu ou si la sélection vaut PRIO_PGRP/PRIO_USER, le service s’arrête comme non pris en charge. PRIO_PROCESS avec who=0 choisit la tâche invitée courante, sinon la tâche désignée. Un sélecteur invalide renvoie -EINVAL brut. La requête de modification borne nice signé sur 32 bits à -20..19. Diminuer nice exige CAP_SYS_NICE ou un RLIMIT_NICE suffisant ; un refus renvoie -EACCES brut sans modifier l’état. La lecture brute renvoie `20 - nice`, soit le codage noyau 40..1, et non le résultat traduit de libc.

[Linux setpriority/getpriority](https://man7.org/linux/man-pages/man2/setpriority.2.html).

`linux_signals` fournit les actions initiales des signaux pour tout le processus. Une entrée absente est inconnue et ne signifie pas `SIG_DFL` ; une liste explicitement vide permet une installation sans lecture de l’action précédente. Les cinq champs sont obligatoires ; les valeurs non signées sur 64 bits hors de la plage exacte de JSON utilisent des chaînes décimales.

```json
{"linux_signals":{"actions":[
  {"signal":11,"handler":0,"flags":0,"restorer":0,"mask":0}
]}}
```

Les numéros de signal vont de 1 à 64. `rt_sigaction` et Bionic partagent l’état, avec une disposition des champs et un ordre des erreurs propres à chaque interface. Les signaux en attente, leur livraison, l’appel des gestionnaires et les masques par thread ne sont pas implémentés ; aucun gestionnaire de l’hôte n’est utilisé. Voir le [contrat complet](../process-emulation.md#linux-profile-semantics).

<a id="windows-pe64-profile"></a>

`linux_kernel.gki` choisit 5.10–6.18 pour `pidfd_open` et l’import vectoriel ; le niveau API Android ne choisit pas le noyau. `linux_kernel.tasks` déclare les tâches vivantes fixes sous la forme `{ "id": 2000, "group_leader": true }`. Sans tableau, cibles étrangères non prises en charge ; vide, seul le chef courant est connu ; hors catalogue : ESRCH. Priorités cohérentes et absence de threads Android coopératifs sont requises. La table est partagée avec `linux_files` ; GKI et pidfd déclaré absent sont incompatibles. Voir le [contrat complet](android-gki-kernels.md).

Le sous-ensemble GKI inclut aussi les horloges CPU de processus observées et le `ppoll` pidfd sans attente. Ce dernier exige une timespec nulle explicite, un masque temporaire null et la limite de `linux_files`. Seuls les `revents` ordonnés sont écrits, sans réécrire le délai ni avancer l’horloge murale. Un descripteur fermé produit POLLNVAL ; un pidfd vivant n’est pas disponible. Attentes bloquantes et autres disponibilités restent non prises en charge.

<!-- i18n-section: linux-clocks -->

## Horloges invitées explicites

L’option `linux_time` fournit des valeurs fixes aux appels système Linux et à Android Bionic. Le modèle ne lit pas l’horloge hôte, ne fait pas avancer le temps avec les instructions et ne suppose aucune époque par défaut.

```json
{"linux_time":{"clocks":[
  {"id":0,"seconds":"4294967297","nanoseconds":987654321},
  {"id":1,"seconds":123,"nanoseconds":456789}],
  "timezone":{"minutes_west":-60,"dst_time":0}}}
```

Les entrées admettent les identifiants statiques 0–9 et 11 et les identifiants CPU négatifs du GKI choisi. Identités doubles, identifiants inconnus et plus de 16384 observations sont refusés. Les secondes sont signées sur 64 bits et non négatives pour le CPU ; les nanosecondes appartiennent à `[0, 1000000000)`. Les entiers JSON restent dans `±9007199254740991`, les chaînes décimales préservent toute la plage ; le fuseau est signé sur 32 bits. C++ utilise `ProcessOptions::LinuxTime` ; les autres profils OS refusent cette option.

`-16006` désigne SCHED pour le PID 2000. PROF et VIRT sont indépendants. Pour le processus courant, SCHED 2, -6 (PID zéro) et -8006 (PID 1000) partagent un échantillon ; les alias PROF sont -8/-8008 et VIRT -7/-8007. Les doublons sont refusés même à valeur égale. Les secondes CPU sont positives ou nulles, les nanosecondes normalisées. L’avancement au repos ne modifie que les horloges murales 0, 1, 4 et 7 ; les échantillons CPU restent fixes. L’exécution ne déduit aucune consommation CPU.

`advance_on_idle: true` active `nanosleep` relatif sur x64/ARM64, y compris les wrappers Android nommés/variadic. Les horloges murales 0, 1, 4 et 7 peuvent coexister avec des échantillons CPU fixes ; les autres types sont exclus de cette politique. Les threads exécutables passent d’abord ; quand tous sont bloqués, le temps atteint la première échéance. Un seul thread avance directement. Les horloges dynamiques/FD/de thread encodées restent non prises en charge.

`clock_nanosleep` brut (x64 230, ARM64 115) vérifie d'abord l'horloge : une horloge inconnue renvoie `EINVAL`, et le temps CPU du thread, monotonic raw et les horloges coarse renvoient `EOPNOTSUPP`. Les attentes relatives sur realtime, monotonic, boottime ou TAI suivent la politique de `nanosleep` ; les autres horloges et les requêtes `TIMER_ABSTIME` valides s'arrêtent. `alarm` x64 et `getitimer`/`setitimer` x64/ARM64 partagent un unique `ITIMER_REAL` qui compte le temps virtuel écoulé ; les valeurs renvoyées sont tronquées à la microseconde et `alarm` arrondit vers le haut comme Linux. Une avance qui atteindrait une échéance armée s'arrête avant qu'une horloge ne bouge, car la délivrance de SIGALRM n'est pas modélisée ; `ITIMER_VIRTUAL` et `ITIMER_PROF` s'arrêtent.

Le TID propre à la tâche courante désigne aussi son groupe, y compris avec les threads Android coopératifs sans catalogue étranger. Un PID étranger absent du catalogue fermé ou vivant sans être chef renvoie `EINVAL` avant tout accès de sortie. Catalogue omis ou échantillon absent d’un groupe connu : arrêt non pris en charge avant la copie. Un type invalide renvoie `EINVAL` ; un échantillon valide peut rencontrer `EFAULT` dans la copie utilisateur. Les traps bruts conservent les erreurs négatives ; Bionic seul actualise errno et renvoie -1. [GKI](android-gki-kernels.md).

Les horloges FD restent non prises en charge. Les horloges CPU encodées par thread suivent la durée de vie des threads locaux. L’identifiant 3 désigne le thread appelant.

`clock_getres` vérifie l’horloge même avec un pointeur nul. La résolution dépend de `hrtimer_resolution_ns` pour les horloges système et de `tick_hz` pour les horloges de faible précision, PROF et VIRT. SCHED renvoie une nanoseconde. Les alarmes exigent un état RTC connu.

```json
{"linux_time":{"tick_hz":300,"hrtimer_resolution_ns":1,"alarm_rtc":false}}
```

<a id="explicit-memory-files"></a>

<!-- i18n-section: linux-files -->

## Fichiers explicites en mémoire

Un fichier ordinaire peut définir séparément [les réponses par nom et la liste ordonnée des noms](android-gki-kernels.md) dans `extended_attributes`.

Les deux chiffres hexadécimaux par octet de valeur et les octets UTF-8 des noms demandés ou énumérés relèvent du budget des fichiers Linux. Les guillemets, les caractères d’échappement supplémentaires et les espaces restent soumis à la limite de 64 Kio de métadonnées.

`linux_files` fournit un catalogue fermé de fichiers immuables à Linux ELF64 et Android. Le tableau obligatoire `files` peut être vide ; chaque entrée exige un chemin absolu canonique `path` et les octets `bytes_hex`. Aucun fichier hôte ni contenu `/proc` implicite n’est consulté. Sans option, les services restent non modélisés ; un chemin absent renvoie `ENOENT`.

```json
{"linux_files":{"files":[
  {"path":"/fixture/data","bytes_hex":"00ff410a805a"}],
  "descriptor_limit":256}}
```

`stdin_hex` déclare les octets que contient un tube sur le descripteur 0 ; une fois lus, le tube signale la fin de fichier. Une lecture vérifie d’abord toute la plage utilisateur, renvoie zéro pour une requête vide et transfère au plus la capacité de tube par défaut de 64 Kio. Un tampon entièrement inaccessible renvoie `EFAULT` ; un tampon accessible seulement en partie s’arrête, car Linux compte une telle copie par tampon de tube, dont l’entrée déclarée ne fixe pas le découpage. `lseek` sur le descripteur 0 renvoie alors `ESPIPE`, comme pour les flux de sortie. Sans `stdin_hex`, lire le descripteur 0 s’arrête au lieu d’inventer des données ou une fin de fichier. Les observations facultatives `stream_metadata` pour `stdin`, `stdout` et `stderr` utilisent la forme d’objet de `metadata` et doivent décrire une FIFO pipefs : mode `S_IFIFO` avec bits de permission, taille et blocs nuls et taille de bloc de 4096 octets. `fstat` et `newfstatat` à chemin vide les signalent ; un flux non déclaré s’arrête toujours. Un tube déclaré répond `ENOTTY` à `TCGETS`, `TIOCGPGRP` et `TIOCGWINSZ`, comme l’ioctl des tubes Linux ; les autres ioctl de flux s’arrêtent. Les octets d’entrée comptent dans le budget d’octets du catalogue. Voir l’[implémentation des tubes Linux](https://github.com/torvalds/linux/blob/v6.12/fs/pipe.c).

```json
{"linux_files":{"files":[],"stdin_hex":"666c61670a",
  "stream_metadata":{"stdin":{"device":13,"inode":41,"mode":4480,
    "link_count":1,"uid":1000,"gid":1000,"size":0,"block_size":4096,
    "blocks":0,"access_time":{"seconds":0,"nanoseconds":0},
    "modification_time":{"seconds":0,"nanoseconds":0},
    "change_time":{"seconds":0,"nanoseconds":0}}}}}
```

Chaque ouverture possède son curseur ; Bionic, `syscall`, les traps et les threads invités partagent les descripteurs. La fermeture libère le plus petit numéro réutilisable. Sont admis `open/openat` en lecture seule, `read/close`, `lseek` ordinaire, `O_CLOEXEC` et le `O_LARGEFILE` de l’architecture. Bionic seul convertit errno. Un défaut de lecture conserve le préfixe copié. stdin ne contient que ce que déclare `stdin_hex`. Les chemins absolus ignorent le descripteur de répertoire. Les chemins relatifs partent d’un répertoire ouvert ou, avec `AT_FDCWD`, du `working_directory` déclaré. L’ouverture, le contrôle d’accès, les requêtes d’état, la lecture des liens, les attributs étendus, la création de répertoires, le renommage et la suppression traitent `.` et `..` dans l’ordre. Ainsi `missing/../data` renvoie `ENOENT`. Pour créer, renommer ou supprimer un fichier ordinaire, tous les curseurs du répertoire parent doivent être au début. Les copies de `dup` partagent un curseur que `lseek(fd, 0, SEEK_SET)` ramène au début. Répertoires, écritures et liens exigent leurs déclarations explicites.

C++: `ProcessOptions::LinuxFiles`. `descriptor_limit`: 3–4096 (256); `files` ≤ 256; `path` < 4096 bytes; component ≤ 255 bytes; data + paths + NUL ≤ 16 MiB; Métadonnées JSON ≤ 64 KiB. [Contract](../process-emulation.md#explicit-memory-files).

Une lecture de longueur nulle peut commencer à la limite de l’espace utilisateur. Après validation de la plage d’adresses initiale, une position de fichier augmentée de la longueur demandée dépassant `INT64_MAX` renvoie `EINVAL`, même à EOF, sans modifier le curseur.

Une entrée peut fournir des `metadata` complets ; C++ utilise `LinuxFileOptions::Metadata`, indexé par un chemin déjà présent. `fstat`/`fstat64` et syscall partagent des observations fixes, sans lire les métadonnées hôtes, déduire size des octets ou déplacer le curseur. Seuls les fichiers réguliers avec tous les champs sont admis ; les entiers pleine largeur utilisent des chaînes décimales. x64/AArch64 écrivent 144/128 octets, avec rdev et remplissage nuls. Un descripteur invalide donne `EBADF`, une sortie entièrement inaccessible `EFAULT`. Métadonnées absentes, flux standard inconnus et droits d’écriture mixtes arrêtent l’exécution sans modifier les octets. Voir le contrat lié pour les champs et limites.

```json
{"linux_files":{"files":[{"path":"/fixture/virtual","bytes_hex":"616263",
  "metadata":{"device":1,"inode":"18446744073709551615","mode":33060,
    "link_count":1,"uid":1000,"gid":1000,"size":0,"block_size":4096,"blocks":0,
    "access_time":{"seconds":0,"nanoseconds":0},
    "modification_time":{"seconds":0,"nanoseconds":0},
    "change_time":{"seconds":0,"nanoseconds":0}}}]}}
```

<!-- i18n-section: windows-pe64 -->

## Profil Windows PE64

`windows-pe64-v1` prend en charge des processus console Windows x64/ARM64 bornés avec PEB/TEB, TLS statique et dynamique, `DllMain`, API Win32 nommées et graphes DLL explicites sans cycle. Les modules invités acceptent les imports de code/données par nom ou ordinal, DIR64, les exports redirigés et les véritables listes du chargeur. `LoadLibraryA` / `LoadLibraryW`, `FreeLibrary` et `GetProcAddress` utilisent le catalogue configuré. CRT/GUI, SEH utilisateur ARM64 fondé sur les cadres de pile, threads et compatibilité Windows générale restent inachevés ; les preuves natives ARM64 KVM/WHP manquent encore.

`WindowsProcessTime.cpp` gère `GetSystemTimeAsFileTime`, `GetTickCount`, `QueryPerformanceCounter`, `QueryPerformanceFrequency` et `ZwDelayExecution` à partir des horloges hôtes. FILETIME compte les unités de 100 ns depuis 1601 ; le compteur de performance utilise une horloge monotone et sa fréquence déclarée de 10 MHz, tandis que les ticks en millisecondes bouclent sur 32 bits. Les délais relatifs non alertables de 500 ms au plus et un intervalle nul aboutissent ; les attentes alertables, les dates absolues positives et les délais plus longs arrêtent explicitement l’exécution sans raccourcir l’attente ni annoncer un succès. Ces services préservent LastError et partagent le même modèle entre les backends CPU. `ZwDelayExecution` ne lit que les 8 bits faibles de `BOOLEAN` ; les bits inutilisés du registre d’argument ne modifient pas la politique d’attente.

[Windows x64 ABI](https://learn.microsoft.com/cpp/build/x64-calling-convention), [QueryPerformanceFrequency](https://learn.microsoft.com/windows/win32/api/profileapi/nf-profileapi-queryperformancefrequency), [FILETIME](https://learn.microsoft.com/windows/win32/api/minwinbase/ns-minwinbase-filetime).

La mémoire virtuelle Windows ajoute `VirtualAlloc`, `VirtualFree`, `VirtualProtect`, `VirtualQuery` et `FlushInstructionCache` pour le processus courant. La couche OS possède les réservations ; `AddressSpace` reste la référence pour les pages validées, les permissions et leur stockage. Les tests couvrent la réécriture de code, les défauts d’accès et la réutilisation du budget mémoire.

`WriteProcessMemory` suit le comportement des pages engagées observé sur x64/ARM64 pour les écritures de 4 Kio au maximum dans le processus courant. Il conserve la protection de chaque région, les préfixes copiés, les nombres d'octets et LastError, y compris `ERROR_NOACCESS`, `ERROR_PARTIAL_COPY` et le succès après un préfixe RX. `WindowsMemoryWriteTests.cpp` contrôle les 25 paires de protections ; `check_windows_memory_write.py` vérifie le même exécutable original dans la CI Windows native. Les destinations non engagées restent explicitement non prises en charge.

Les allocations privées prennent en charge `MEM_RESERVE`, `MEM_COMMIT`, `MEM_DECOMMIT`, `MEM_RELEASE` et `MEM_TOP_DOWN`, avec un alignement de réservation de 64 KiB et des pages de 4 KiB. Une réservation seule ne consomme pas de RAM invitée. Une nouvelle validation conserve les octets et actualise les permissions ; la dévalidation restitue chaque page. La vérification de toute la plage et la préparation des allocations évitent les modifications partielles en cas d’échec ordinaire. La requête renvoie la structure x64/ARM64 de 48 octets et regroupe les pages suivantes d’une même allocation. L’image, l’environnement, le tas, les entrées API et les marges de pile participent au placement ; l’identité de la pile correspond au TEB. Si un `VirtualProtect` réussi rend son emplacement de sortie des anciennes permissions accessible en lecture seule, les nouvelles permissions restent appliquées, les octets de sortie restent inchangés et l’appel réussit. Une modification de protection couvrant des pages non validées renvoie `ERROR_INVALID_ADDRESS`, écrit `PAGE_NOACCESS` dans la sortie des anciennes permissions et ne modifie pas les permissions des pages.

Les protections admises sont `PAGE_NOACCESS`, `PAGE_READONLY`, `PAGE_READWRITE`, `PAGE_EXECUTE_READ` et `PAGE_EXECUTE_READWRITE`. Pages de garde, exécution seule, copie à l’écriture, modificateurs de cache, grandes pages, reset/write-watch/emplacements réservés et modification des mappages internes du modèle restent explicitement non pris en charge. Seules les allocations virtuelles privées peuvent être dévalidées ou libérées.

[VirtualAlloc](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc), [VirtualFree](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualfree), [VirtualProtect](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualprotect), [VirtualQuery](https://learn.microsoft.com/windows/win32/api/memoryapi/nf-memoryapi-virtualquery), [MEMORY_BASIC_INFORMATION](https://learn.microsoft.com/windows/win32/api/winnt/ns-winnt-memory_basic_information).

```bash
neverd emulate guest.exe --profile=windows-pe64-v1 \
  --options='{"backend":"auto","arguments":["guest.exe","argument"],"environment":["MODE=test"]}'
```

L’EXE PE32+ à thread unique conserve sa base préférée et admet des DLL explicites avec entrée facultative et TLS statique. `WindowsProcessOptions::Modules` ou JSON `windows.modules` fournit au plus 64 noms de base invités et chemins d’entrée hôtes via `name` et `path`, sans recherche ni exécution de DLL hôtes. Les noms ASCII ignorent la casse ; doublons et remplacement des fournisseurs système sont refusés. Seuls les fichiers accessibles dans le graphe sont lus. Les imports nommés/ordinaux se lient aux vrais exports ; trous, symboles absents, cycles, imports liés/différés et load configuration/CFG non pris en charge échouent. DIR64 déplace les DLL relogeables en conflit ; collisions fixes et écritures dans les métadonnées de liaison échouent avant la publication de l’image concernée.

`readPEProgramExports` possède les exports originaux et les plages lues ; `WindowsProcessModules` possède le graphe et les portes API communes par fournisseur/nom. `VirtualMemory` réserve toutes les images avant mapping ; `AddressSpace` gère pages et droits. PEB/LDR contient les images réelles, la liste d’initialisation conservant l’ordre d’enregistrement du chargeur. Cet ordre et celui des appels attach selon les dépendances sont distincts. `GetModuleHandleW` accepte NULL ou un nom ASCII sans chemin, ignore la casse et ajoute `.dll` sans extension. Chemins, noms non ASCII et point final restent non pris en charge. Un nom absent renvoie 126 ; le succès conserve LastError. Les modèles API ne sont pas des DLL installées.

Les octets d’entrée et les étendues cumulées des images partagent chacun `memory_limit` ; le runtime compte aussi dans le budget image. La préparation partage 65,536 enregistrements, 64 MiB de lectures de métadonnées, des noms bornés et l’échéance du travail, sans garantie stricte pour les E/S hôtes. Le fixture original EXE→DLL→DLL vérifie rebasage, ordinaux, données partagées, identité API, `MEM_IMAGE`, listes et attach/detach TLS de l’EXE. `NeverDWindowsProcessTests` inclut l’oracle Windows natif, `NeverDPEProgramExportsTests` les métadonnées invalides et budgets, `NeverDProcessPublicTests` la parité C ABI/CLI. Les transports indisponibles sont explicitement ignorés.

`WindowsProcessLifetime` exécute les callbacks TLS puis `DllMain` des DLL en ordre de dépendance, puis le TLS et l’entrée EXE, sur un CPU avec un budget commun. Chaque module possède un index TLS et un bloc aligné indépendant, copié depuis l’image relocalisée et liée dans une arène de 64 KiB. L’argument réservé TLS vaut zéro ; celui de `DllMain` au démarrage/détachement du processus est opaque et non nul. Une sortie explicite détache les DLL initialisées en ordre inverse de la liste du chargeur puis le TLS EXE, même avant l’initialisation EXE. `DllMain(FALSE)` au démarrage termine avec `0xc0000142` sans détachement. Fautes et budgets épuisés n’inventent aucun nettoyage. Le retour de l’entrée PE avec DLL invitées exige une terminaison de thread non prise en charge et s’arrête explicitement. `SizeOfZeroFill` non nul reste exclu ; les octets initialisés à zéro du modèle TLS réel sont admis. Les DLL sans entrée reçoivent TLS attach, mais aucune notification de détachement du processus.

`WindowsProcessExports` partage la résolution nom/ordinal entre imports statiques et `GetProcAddress`, avec code, données, alias et redirections en chaîne. Seules les redirections initiales utilisées ajoutent des modules du catalogue et des dépendances d’initialisation ; les autres ne chargent aucun fichier. Les noms respectent la casse ; un nom absent renvoie NULL/erreur 127, un ordinal directement recherché absent (y compris un trou) NULL/erreur 182, et un argument de requête NULL l’erreur 87, un succès conserve LastError. Les handles inconnus restent non pris en charge. Les entrées API exactes fournisseur/nom sont réservées une fois depuis le registre borné. La résolution vérifie les en-têtes PE et métadonnées d’export actuels de chaque image, refuse toute modification ou lecture impossible, limite la chaîne à 64 entrées et partage les crédits de métadonnées restants et l’échéance du processus. Une redirection vers un trou renvoie la base de l’image cible et conserve LastError ; vers l’ordinal zéro, elle renvoie l’erreur 87. Cette base est une adresse de données et n’autorise pas l’exécution des en-têtes. Les redirections à l’exécution peuvent charger les modules configurés et terminer leur initialisation avant de renvoyer le résultat. La modification active de la table des exports reste non prise en charge.

`WindowsProcessLoader` charge les noms de base DLL ASCII de `windows.modules` et gère références explicites, dépendances partagées et maintien des modules de démarrage. Répéter une résolution redirigée ne rajoute pas de référence. Chaque rechargement attribue une nouvelle génération résidente au même emplacement du catalogue. TLS et `DllMain` utilisent le même CPU, sous les cadres API suspendus ; restaurer les registres conserve les écritures invitées et utilise le retour actuel. Les pointeurs réservés attach/detach dynamiques valent zéro. Un attach échoué lors d’un chargement explicite renvoie 1114 après nettoyage, sans annuler les chargements imbriqués indépendants réussis. Le déchargement libère images et TLS ; le rechargement restaure les octets originaux. Toute modification externe des listes du chargeur ou pointeurs TLS est refusée. Les budgets de fichiers, images et métadonnées restent cumulatifs, même après échec. Les fournisseurs système utilisent la base de leur PE mappé comme handle. Recherche de fichiers, chemins non ASCII, options `LoadLibraryEx`, cycles et transitions réentrantes du même module en initialisation/déchargement restent non pris en charge.

Une DLL donnée comme entrée utilise `WindowsLibraryHost.cpp` : un EXE PE modélisé exécute `LoadLibraryA` → `FreeLibrary` → `ExitProcess` sur le même CPU invité. L’entrée occupe une des 64 places du catalogue, conserve son nom de base et partage les budgets de préparation et d’exécution avec l’hôte et ses dépendances. `GetModuleHandle(NULL)` désigne l’hôte ; `GetModuleFileNameA` accepte les handles des modules résidents. L’ouverture de son propre fichier reste limitée à l’entrée explicite. L’échec d’attachement suit l’erreur 1114 et le nettoyage ordinaires ; aucune signature d’export n’est devinée.

`GetEnvironmentVariableW`, `SetEnvironmentVariableW`, `GetEnvironmentStringsW`, `FreeEnvironmentStringsW`, `ExpandEnvironmentStringsW` partagent le bloc invité courant des paramètres de processus du PEB. Les noms ASCII ignorent la casse ; les valeurs sont en UTF-16. Les modifications valident les entrées, la capacité et les droits d’écriture avant publication. Les instantanés restent indépendants des modifications et libèrent leur mémoire invitée. Le modèle limite le bloc à 64 KiB ; chaînes et expansions sont bornées et vérifient l’échéance. La propriété inconnue des pointeurs, les blocs mal formés, les pages de codes ANSI et le chevauchement des tampons d’expansion restent non pris en charge. `WindowsEnvironmentTests.cpp` compare des fixtures originales x64/ARM64 sur les backends disponibles ; la CI exige un oracle Windows natif indépendant.

`WindowsProcessHeap` centralise allocation, [`HeapReAlloc`](https://learn.microsoft.com/en-us/windows/win32/api/heapapi/nf-heapapi-heaprealloc), libération et taille du tas du processus. Le redimensionnement conserve les octets retenus ; `HEAP_ZERO_MEMORY` initialise les octets ajoutés et `HEAP_REALLOC_IN_PLACE_ONLY` interdit le déplacement. Un redimensionnement échoué conserve le bloc et renvoie NULL avec `ERROR_NOT_ENOUGH_MEMORY` (8), conformément aux observations natives. Les pages indépendantes restituent leur capacité lors des réductions et libérations ; croissance préparée et copies bornées vérifient l’échéance. Tas personnalisés, indicateurs générant des exceptions, propriété inconnue et plages inaccessibles arrêtent explicitement l’exécution. `WindowsHeapTests.cpp` couvre les deux ISA, déplacement imposé, réutilisation du budget et atomicité des échecs ; CI exécute aussi le même EXE original sur Windows natif.

`windows.peb_version` fournit explicitement les champs PEB `major`, `minor`, `build` et `platform`. Les quatre entiers non signés sont obligatoires : `build` occupe 16 bits, les autres 32 bits. Sans cette option, les champs restent initialisés à zéro selon le profil. `WindowsProcessEnvironment` possède leur initialisation sur x64 et ARM64. Cette entrée ne choisit pas les numéros des services natifs et ne certifie pas la compatibilité avec cette version de Windows. Les octets d’environnement dont dépend le code conservé doivent correspondre entre capture et exécution native.

`WindowsSystemModules` construit des images modèles PE64 bornées pour `ntdll.dll`, `kernelbase.dll` et `kernel32.dll` sur les deux ISA. Les recherches ASCII `GetModuleHandleA` / [`GetModuleHandleW`](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getmodulehandlew), `LoadLibraryA` / `LoadLibraryW` et [`GetProcAddress`](https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getprocaddress) partagent leurs bases mappées ; PEB/LDR et `MEM_IMAGE` décrivent les mêmes images. Imports statiques, recherches nommées et redirections invitées partagent les portes API et le résolveur. Les fournisseurs restent résidents, sans rappel invité d’initialisation, et ne bloquent pas le retour du point d’entrée après déchargement des DLL invitées ordinaires. Toute modification des en-têtes ou métadonnées d’export arrête la recherche. Noms système non modélisés et ordinaux non nuls arrêtent explicitement l’exécution ; une différence de casse d’un nom modélisé ou un nom vide renvoie 127, une requête NULL renvoie 87. Octets et adresses générés relèvent du modèle ; dispositions propres aux versions Windows, ordinaux natifs et alias entre fournisseurs ne sont pas reconstruits. `WindowsSystemTests.cpp` compare des EXE originaux x64/ARM64 à Windows natif, avec huit observations indépendantes du retour du thread initial.

`WindowsProcessExceptions` implémente `AddVectoredExceptionHandler`, `RemoveVectoredExceptionHandler` et `RaiseException` sur le même CPU et budget de processus. Les gestionnaires ordonnés peuvent modifier les inscriptions, lever des exceptions imbriquées, appeler les API modélisées, charger des DLL et terminer le processus. Les violations de données x64/ARM64 et divisions entières x64 reprennent après validation des modifications de `CONTEXT`, en conservant registres généraux, SIMD et état FP pris en charge. Les exceptions logicielles reprennent via une véritable instruction de retour du fournisseur modélisé. Limites : 128 inscriptions conservées et 16 cadres imbriqués. Dispositions invalides, pointeurs modifiés, champs non pris en charge et dépassements échouent explicitement. SEH ARM64 et déroulement fondés sur la pile, débogage et fautes d’exécution/de garde restent non pris en charge. `WindowsExceptionTests.cpp` compare des EXE/DLL originaux à Windows natif ; les preuves ARM64 KVM/WHP natives restent à obtenir. [AddVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredexceptionhandler), [RemoveVectoredExceptionHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-removevectoredexceptionhandler), [RaiseException](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-raiseexception), [CONTEXT x64](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-context), [ARM64_NT_CONTEXT](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-arm64_nt_context). Les enregistrements des exceptions logicielles portent `EXCEPTION_SOFTWARE_ORIGINATE` (`0x80`), indépendamment du drapeau de non-continuation fourni par l’appelant ; l’exécutable Windows original vérifie les valeurs exactes des drapeaux des exceptions logicielles et matérielles. [EXCEPTION_RECORD](https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-exception_record).

`WindowsProcessContext` conserve l’origine de chaque cadre de distribution. Les fautes x64 prises en charge d’accès aux données et de division exposent RF (`0x10000`) dans `CONTEXT.EFlags` ; `RaiseException`, même avec un code logiciel de violation d’accès, conserve le contexte courant. L’origine survit à VEH/VCH et à la recherche au déroulement SEH. Une continuation valide restaure les indicateurs CPU logiques sans RF ; les modifications invitées de RF sont rejetées avant publication de l’état. Ce profil limité ne modélise ni points d’arrêt d’instruction ni contrôle invité de RF. `WindowsExceptionTests.cpp` vérifie les enregistrements, la restauration et l’absence de modification CPU/RAM en cas de rejet.

Selon des observations natives indépendantes, Windows ring3 traduit les fautes checked x64 `operand_alignment` en `STATUS_ACCESS_VIOLATION` avec les paramètres `[read, UINT64_MAX]`, y compris pour les écritures. La couche CPU fournit la cause ; Windows ne la déduit pas du vecteur 13 et ne redécode pas l’instruction. `WindowsAlignmentProcessTests.cpp` exécute les instructions PE originales dans 72 scénarios de faute et 9 reprises après correction d’adresse (`72 + 9`), en vérifiant PC, RF, XMM et RAM. Les fautes non classées ou incohérentes restent rejetées. Les rapports de processus et de pilotes préservent `cause` et `error_code` hexadécimal, tous deux nullables, en distinguant absence et zéro. Cette distribution concerne le profil utilisateur checked x64.

`AddVectoredContinueHandler` et `RemoveVectoredContinueHandler` gèrent une liste ordonnée distincte, avec une limite commune de 128 inscriptions conservées avec les gestionnaires d’exception. Après acceptation de la reprise par un gestionnaire d’exception vectorisé, les callbacks de continuation voient le même enregistrement modifiable et le même `CONTEXT`. La validation finale suit ces callbacks, y compris les exceptions imbriquées et les notifications DLL. Un handle ne peut pas être retiré par l’autre famille de gestionnaires. `WindowsContinuationTests.cpp` compare des EXE originaux à Windows natif pour l’ordre, l’arrêt anticipé, les modifications de liste, la réparation du contexte, les appels imbriqués, le chargement et la sortie du processus. Le chemin vectorisé Windows x64 testé autorise la reprise avec `EXCEPTION_NONCONTINUABLE` ; cela ne prouve pas le comportement SEH fondé sur la pile. L’exécution ARM64 native reste non vérifiée. [AddVectoredContinueHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-addvectoredcontinuehandler), [RemoveVectoredContinueHandler](https://learn.microsoft.com/en-us/windows/win32/api/errhandlingapi/nf-errhandlingapi-removevectoredcontinuehandler).

`RtlCaptureContext` est disponible via `kernel32.dll` et `ntdll.dll` pour x64 et ARM64. `WindowsProcessContext` et `IntegerABI` partagés enregistrent PC/SP de l’appelant sans modifier le CPU ni LastError. Les observations Windows natives établissent les indicateurs x64 `0x10000f`, la conservation des zones home/débogage/vecteurs non écrites et les adresses x87 historiques sur 32 bits ; ARM64 copie LR vers PC et met X0/LR à zéro dans le résultat. Registres, SIMD et contrôles flottants proviennent de l’invité ; sélecteurs x64 et masque de capacités MXCSR suivent le CPU invité configuré. Les destinations invalides, non alignées ou partiellement inaccessibles échouent avant publication. `WindowsContextTests.cpp` couvre imports directs, recherche par fournisseur, rappels VEH, sorties traversant une page et atomicité des échecs. `scripts/check_windows_context.py` exécute le programme original sous Windows x64/ARM64, avec un oracle natif distinct pour un état x87 non vide. Ces observations ARM64 ne prouvent pas l’exécution native KVM/WHP. Restauration du contexte, parcours de pile et tables de fonctions dynamiques restent à implémenter séparément. `WindowsProcessServices.def` déclare les restrictions exactes par module : la recherche dans `kernelbase.dll` renvoie `ERROR_PROC_NOT_FOUND` (127), conformément aux observations natives, sans inventer un export. [RtlCaptureContext](https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtlcapturecontext).

`WindowsProcessSEH` utilise le `X64SEH` partagé dans `os/windows/exception/` (`NeverDEmulationWindowsException`, disponible sans pilotes) pour x64 `__C_specific_handler` et UNWIND_INFO V1. Après VEH, il gère filtres, finally, transfert non local, exceptions imbriquées, collisions de déroulement et cadres EXE/DLL relocalisés, avec conservation des GPR/XMM non volatils. Une continuation par filtre exécute VCH avec le même `CONTEXT`. `WindowsSEHTests.cpp` compare 23 scénarios originaux à Windows natif ; KVM/WHP/Unicorn partagent cette sémantique. Le budget du processus couvre la revalidation des générations, en-têtes, octets de déroulement/portées, régions du gestionnaire de langage et liaisons IAT. Métadonnées modifiées ou images retenues déchargées provoquent un échec explicite. SEH ARM64 par cadres, C++ EH, tables de fonctions dynamiques, RtlUnwind/NtContinue généraux et déroulement traversant des callbacks du chargeur/VEH/VCH restent exclus.

Pour `EXCEPTION_NONCONTINUABLE`, un filtre x64 renvoyant `EXCEPTION_CONTINUE_EXECUTION` déclenche `STATUS_NONCONTINUABLE_EXCEPTION` (`0xc0000025`, indicateurs `0x81`, enregistrement lié nul) avec un nouveau contexte. VEH est relancé avant la recherche dans la pile logique conservée, avec le même ordre finally, les mêmes identités de cadres EXE/DLL et les mêmes budgets de profondeur et d’exécution. Les 23 scénarios natifs comprennent 21 exécutions réussies et deux terminaisons : accepter la continuation de cette exception secondaire dans VEH/VCH laisse l’exception non traitée, même après restauration du `CONTEXT` initial. Le modèle signale un échec d’exécution. L’adresse d’une exception logicielle égale le PC sauvegardé ; les adresses du répartiteur interne et la disposition des registres relèvent du modèle. [Windows x64 CI](https://github.com/NeverSight/NeverD/actions/runs/37141166235).

Avant les rappels de déchargement dynamique, le module quitte la liste d’initialisation ; son mappage, la recherche par nom et les listes de chargement/mémoire restent accessibles pendant les rappels. Les oracles de retour d’entrée observent le thread initial indépendamment des threads de travail du système.

`WindowsDynamicTests.cpp` compare des DLL/EXE x64/ARM64 originaux aux observations Windows natives indépendantes : références, dépendances partagées, chargements imbriqués, nettoyage après échec, redirections, sortie, DLL sans entrée et TLS neuf au rechargement. Les régressions refusent les métadonnées modifiées et pointeurs de code périmés, conservent les budgets cumulatifs et les résultats API interrompus non terminés. La CI Windows impose oracle natif et cas WHP ; compilation croisée et Unicorn ARM64 ne prouvent pas l’exécution native ARM64.

Une bibliothèque absente dans la chaîne de transfert de `GetProcAddress` renvoie 127 ; un `LoadLibrary` explicite pour un module absent du catalogue renvoie 126. L’oracle natif et chaque backend disponible vérifient les 41 scénarios déclarés. Sous Windows, le retour après déchargement de toutes les DLL est observé 16 fois par variante de DLL. Un échec d’initialisation lors d’un transfert de `GetProcAddress` renvoie également 127 après nettoyage. Les rappels de détachement du processus préservent le contenu de la pile de l’appelant qui termine.

`WindowsExportTests.cpp` utilise des DLL et EXE x64/ARM64 originaux pour vérifier code/données/ordinaux redirigés, alias, requêtes d’initialisation, rebasage, casse, absences, LastError, cycles, cibles non résidentes, pointeurs invalides et modifications après une requête réussie. Le même EXE dispose d’un oracle Windows natif indépendant ; les cas WHP sont obligatoires en CI native. Les tests C ABI/CLI comparent les rapports complets. Les preuves matérielles ARM64 natives restent à obtenir. Des variantes EXE avec et sans table d’exports couvrent les deux graphes, l’ordre PEB, le détachement et les erreurs nom/ordinal/NULL.

`WindowsLifetimeTests.cpp` compare des traces figées aux processus Windows natifs indépendants et à KVM/WHP/Unicorn : sortie normale, retour d’entrée, deux échecs DLL, quatre sorties précoces et DLL sans entrée. Il vérifie aussi fautes des callbacks, budgets communs, champs TLS relocalisés et capacité TLS cumulée. La sonde native de retour conserve le handle du thread initial et vérifie 64 fois son code de sortie et la séquence exacte de notifications thread/processus. Les threads enfants restants sont terminés après observation ; la sortie du processus ne représente pas le retour de l’entrée.

```json
{"windows":{"modules":[{"name":"middle.dll","path":"inputs/middle.dll"},{"name":"leaf.dll","path":"inputs/leaf.dll"}]}}
```

GS sur x64 et x18 sur ARM64 pointent vers TEB : limites de pile, pointeur propre, PID/TID, PEB, paramètres, LastError et TLS. L’entrée UTF-8 stricte devient UTF-16, argv suit les règles de citation Microsoft CRT. Les noms d’environnement sont ASCII ; les doublons sans distinction de casse sont refusés, les valeurs Unicode sont permises et le bloc trié finit par deux NUL. Aucun environnement ni système de fichiers hôte n’est hérité. Le TLS statique copie son modèle, initialise BSS à zéro et écrit un index 32 bits ; le TLS dynamique utilise d’autres cases TEB. Les callbacks d’attachement/détachement sont relus en mémoire, dans l’ordre, avec un budget et une échéance partagés. La sortie normale du processus déclenche le détachement. Le retour de l’entrée est admis seulement sans DLL invitée résidente ; un second `ExitProcess` pendant le nettoyage de sortie reste non pris en charge.

`WindowsProcessServices.def` définit exactement `ExitProcess`, `RtlExitUserProcess`, les handles de sortie et `WriteFile` synchrone, LastError, les identifiants et pseudo-handles processus/thread, `GetCommandLineW` / `HeapReAlloc`, allocation/libération/taille du tas, TLS dynamique et `LoadLibraryA` / `LoadLibraryW` / `FreeLibrary` / `GetModuleHandleA` / `GetModuleHandleW` / `GetProcAddress`. La résolution exige les noms exacts dans `kernel32.dll`, `kernelbase.dll` ou `ntdll.dll`. Les syscalls directs et faux points de retour ne choisissent pas de modèle. Le tas appartient au processus et est récupéré ; la sortie garde les octets binaires. Les erreurs Win32 se distinguent des E/S asynchrones et exceptions utilisateur non prises en charge. Les alias observent la remise à zéro initiale du compteur et le véritable emplacement de retour.

`windows.native_calls` conserve module/fonction, arguments scalaires déclarés et résultat nullable, sans inventer de numéro NT. `NeverDWindowsProcessTests` couvre PE réel, TLS du compilateur, callbacks modifiés, tas, alias, métadonnées invalides, privilèges et budgets ; `NeverDProcessPublicTests` vérifie CLI/C ABI. La CI Windows exécute directement le même EXE comme référence indépendante et exige les tests WHP. Une preuve d’exécution ARM64 native nécessite encore une machine adaptée.

Pour un tampon d’entrée non vide et inaccessible en lecture, `WriteFile` renvoie `ERROR_INVALID_USER_BUFFER` (1784), remet à zéro le nombre d’octets écrits et ne produit aucun octet.

`windows.defer_unmodeled` charge une image dont certains faits de chargement ne sont pas implémentés par le modèle et ne s'arrête que si l'exécution dépend de l'un d'eux. Les exportations hors de l'inventaire d'API et les modules hors du catalogue sont liés à des entrées opaques : chaque identité se résout en une adresse, et l'exécuter provoque un arrêt `unsupported_service` qui nomme `module!export`. Les répertoires que le modèle n'interprète pas restent non interprétés, les métadonnées que le fichier ne fournit pas ne sont pas lues au chargement, et la distribution d'exceptions par cadres à travers une telle image s'arrête. `observeProcess` ajoute un `ProcessObserver` qui lit le processus arrêté à son démarrage et à chaque surveillance d'exécution ; il ne peut pas modifier l'état de l'invité, et lorsqu'il met fin à l'exécution le rapport indique `observer`. Le [dépaquetage](unpack.md) repose sur ces deux mécanismes.

[PE/COFF](https://learn.microsoft.com/windows/win32/debug/pe-format), [ARM64 ABI](https://learn.microsoft.com/cpp/build/arm64-windows-abi-conventions), [WriteFile](https://learn.microsoft.com/windows/win32/api/fileapi/nf-fileapi-writefile), [TLS](https://learn.microsoft.com/windows/win32/api/processthreadsapi/nf-processthreadsapi-tlsgetvalue), [Wine 10.0 loader](https://github.com/wine-mirror/wine/blob/wine-10.0/dlls/ntdll/loader.c). [GetProcAddress](https://learn.microsoft.com/windows/win32/api/libloaderapi/nf-libloaderapi-getprocaddress).

<!-- i18n-section: verification -->

## Vérification

```bash
cmake --build build-cpu --target NeverDLinuxProcessTests NeverDExecutionSessionTests NeverDX64MemoryUpdateTests NeverDThreadPointerTests --parallel 4
ctest --test-dir build-cpu -L '^NeverD(LinuxProcess|ExecutionSession|X64MemoryUpdate|ThreadPointer)Tests$' --output-on-failure
# Dans un build avec bibliothèque partagée/CLI :
cmake --build build-cpu --target NeverDProcessPublicTests --parallel 4
ctest --test-dir build-cpu -L '^NeverDProcessPublicTests$' --output-on-failure
```

Les tests compilent des entrées ELF autonomes en assembleur et C pour les deux ISA : data/BSS, démarrage réel, erreurs système, sortie binaire, permissions, écritures partielles, services non pris en charge et budgets entre quanta. Les fixtures TLS initialisent des blocs alignés indépendants, leur BSS et les pointeurs de thread, puis vérifient leur conservation ; x64 vérifie aussi les erreurs `arch_prctl` sans perte de la base antérieure. Les backends indisponibles sont explicitement ignorés. La suite publique traverse l'ABI C partagée et la CLI et compare rapports et codes de sortie. Les PIE vérifient auxv et les slots RELA initialement nuls avant leurs propres relocations de données et de fonctions. Les tests de mapping conservent les fixups quand la source d'analyse est choisie ; ceux des tables dynamiques couvrent l'absence de sections et les entrées malformées ou dépendantes. Les deux ISA exercent allocation, protection, trous, remapping, extension/réduction du tas et erreurs traitées. De vraies écritures invitées vérifient les fautes après protection totale ou partielle. x64 réécrit du code à la même adresse entre RW et RX et appelle les deux versions ; le même ELF exécuté nativement sous Linux sert d'oracle indépendant. Les tests mémoire couvrent épuisement, récupération et instantanés de mapping faisant autorité sans retenir la RAM. La compilation croisée et Unicorn ARM64 ne prouvent pas le fonctionnement natif ARM64 KVM/WHP.
