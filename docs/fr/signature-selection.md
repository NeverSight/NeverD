**Langues** : [English](../signature-selection.md) | [简体中文](../zh-CN/signature-selection.md) | [繁體中文](../zh-TW/signature-selection.md) | [日本語](../ja/signature-selection.md) | [한국어](../ko/signature-selection.md) | [Français](signature-selection.md) | [Deutsch](../de/signature-selection.md) | [Español](../es/signature-selection.md) | [Italiano](../it/signature-selection.md) | [Русский](../ru/signature-selection.md) | [العربية](../ar/signature-selection.md)

[← Index de la documentation](README.md)

# Sélection automatique des signatures

> Cette page résume le [guide en anglais](../signature-selection.md). Elle conserve les étapes de sélection, le tableau des indices, les champs de rapport et les points d’entrée des tests ; les raisons propres à chaque bibliothèque fournie restent dans le guide en anglais.

`neverd sigs INPUT --auto --sig-base signatures` choisit les fichiers de motifs avant d’ouvrir, d’analyser ou de mapper leurs entrées de cache. Le SDK et la GUI utilisent la même sélection `SignatureDB`. Les chargements explicites avec `--sig-file` et `--sig-dir` conservent le contenu choisi par l’appelant. La sélection d’un répertoire couvre les motifs `.pat` ordinaires et les motifs NeverD `.npat`, qui partagent les mêmes noms de bibliothèque et les mêmes parties numérotées. Les fichiers `.npat` portent des contraintes de contexte explicites que les anciens lecteurs ignorent ; ils conservent donc les paquets ordinaires.

L’option de chargement automatique de l’interface n’applique pas les signatures à l’ouverture tant qu’elle est désactivée. Une fois activée, elle préfère `signature/` à côté de l’exécutable ; un lien symbolique cassé y compte comme absent. Sinon NeverD essaie `NEVERD_SIGNATURE_DIR`, puis, uniquement pour les paquets macOS signés avec un certificat, le répertoire de données utilisateur (`~/Library/Application Support/NeverD/signature` sous macOS, et `/Library/Application Support/NeverD/signature` s’il existe). En ligne de commande, `--auto` utilise le même repli après `signature/` à côté de `neverd` et les anciens dossiers `signatures/` ; `--sig-base` prime. Un répertoire de repli doit contenir `pe`, `elf`, `macho` et `features`. Les paquets macOS n’embarquent plus l’arbre de signatures. `neverd sigs --fetch` interroge les GitHub Releases de NeverSight/NeverD et télécharge l’archive `*-signatures.tar.xz` la plus récente, y compris les préversions nightly quotidiennes. Il vérifie `SHA256SUMS` lorsque cette publication le fournit, et l’installe dans `signature/` à côté du programme ou de l’`.app`. Seuls les paquets macOS signés avec un certificat utilisent le dossier Application Support de l’utilisateur. L’interface propose le même téléchargement lorsqu’aucun arbre local n’est trouvé. `NEVERD_SIGNATURE_URL` et `NEVERD_SIGNATURE_TAG` figent une archive précise. `NEVERD_SIGNATURE_SUMS_URL`, `NEVERD_SIGNATURE_SHA256` et `NEVERD_SIGNATURE_RELEASES_API_URL` surchargent la liste de sommes et la requête des publications pour les tests. Si la liste des publications est illisible, NeverD revient à `neverd-<version>-signatures.tar.xz` de la publication `v<version>`. Hors ligne, on peut extraire l’archive dans ce répertoire. Les noyaux Linux reconnus utilisent `linux-kernel`. Décompressez d’abord les images de démarrage x86 compressées.

## Étapes de sélection

1. Le format de l’image, l’architecture et la largeur des pointeurs désignent le répertoire d’arborescence existant `pe`, `elf` ou `macho`.
2. `loader/ImageProfile` classe le système d’exploitation déclaré, le domaine d’exécution et le runtime C à partir des métadonnées que le chargeur conserve déjà. `sigs/SignatureScopes.def` décrit les bibliothèques fournies après revue. Un fichier n’est écarté que si une dimension connue de l’image contredit la portée enregistrée pour lui.
3. Un en-tête Rich PE dont la somme de contrôle est valide désigne les fichiers de version `vs<year>` existants. Si cette version est absente, les candidats compatibles avec la plateforme restent. Les parties d’une bibliothèque partagent sa sélection.

| Image | Indices utilisés |
| --- | --- |
| Programme utilisateur Windows | Sous-système GUI/console ou imports du runtime utilisateur |
| Noyau/pilote Windows | Sous-système Native plus indicateur d’image système, ou imports de fournisseurs du noyau |
| Windows CE / UEFI | Leurs sous-systèmes PE distincts |
| Image native Android | Note d’identification Android ou chemin exact de l’éditeur de liens Android |
| Linux / FreeBSD | ABI du système explicite, note d’ABI GNU/FreeBSD ou runtime reconnu |
| glibc / musl | Interpréteur reconnu ; glibc peut aussi être désignée par `libc.so.6` |
| Module noyau Linux | Objet ELF relogeable avec descripteur de module et enregistrement `vermagic` terminé |
| macOS / iOS / simulateur | Plateforme de build Mach-O ou commande de version minimale ancienne prise en charge |
| Extension du noyau Apple | Type de fichier Mach-O `MH_KEXT_BUNDLE` |

## Limites de la classification

- Le sous-système PE Native seul ne distingue pas un pilote d’un processus utilisateur natif, et un ELF System V seul n’établit ni Linux, ni glibc, ni le mode utilisateur. Un objet ordinaire, une image statique sans marque ou un noyau dépouillé peut donc rester inconnu. Des métadonnées contradictoires laissent tous les candidats disponibles.
- Ni le nom de fichier ni une heuristique d’adresse ne fournissent d’indice de plateforme. La classification décrit les cibles de compilation ; elle ne prouve pas le niveau de privilège actuel du processeur et n’autorise aucune exécution. `user`/`kernel` correspondent à la distinction voulue entre l’anneau 3 et l’anneau 0 sur x86, sans appliquer la terminologie des anneaux à ARM.
- Les paquets WDK et Windows SDK mêlent du code propre à une plateforme et des utilitaires communs, et le WDK contient aussi des bibliothèques en mode utilisateur ; leurs fichiers agrégés n’excluent donc ni le noyau ni le mode utilisateur. Les utilitaires communs de MSVC, d’Intel math, de Watcom et de libgcc ne sont pas écartés simplement parce qu’une image utilise un autre compilateur ou est un noyau.
- Les chaînes de producteur GCC/Clang n’identifient pas la version de chaque bibliothèque liée statiquement ; elles ne servent donc jamais à choisir une version exacte du runtime. Les noms de bibliothèque inconnus restent éligibles ; ajouter une portée exige de relire le contenu de cette bibliothèque fournie, et non le préfixe de son nom de fichier.
- Linux et Android partagent une famille de noyaux. Les indices de runtime séparent les paquets bionic, glibc et musl, tandis que les utilitaires communs de libgcc restent éligibles. Une note d’ABI Linux seule ne dit pas lequel de ces environnements utilisateur une image emploie.

La sélection n’est qu’une partie du [contrat de qualité et de performance des signatures (anglais)](../signature-quality.md) : de nouveaux paquets exigent une couverture nette mesurée, l’exactitude des noms finaux et des comparaisons de temps et de mémoire, pas seulement davantage d’enregistrements.

## Rapport

`neverd info INPUT --json` rapporte `target_profile`, avec les indices, les conflits et les années de Visual Studio utilisables ; la vue texte affiche le système, le domaine et le runtime. Après un chargement automatique, le JSON d’en-tête de la session rapporte aussi `signature_selection`, avec le nombre de fichiers disponibles, sélectionnés et écartés ; la commande texte `sigs` affiche les mêmes nombres, et son contrat JSON de tableau de correspondances reste inchangé. Un chargement en échec conserve la base précédente et ses statistiques de sélection ; une modification manuelle réussie les efface.

## Tests

`NeverDSignatureTests` couvre les entrées inconnues ou contradictoires, les contenus WDK mixtes, les paquets fractionnés, les versions MSVC indisponibles, les noms personnalisés, les métadonnées de module Linux et les vrais lecteurs d’en-têtes PE/ELF/Mach-O. Un motif exclu volontairement malformé prouve que la sélection a lieu avant toute E/S sur les motifs. Les enregistrements `PT_INTERP` malformés ou en double échouent dans le chargeur ELF. `NeverDSessionSignatureProfileTests` exerce le SDK public depuis un vrai en-tête PE jusqu’à la sélection automatique, au rapport JSON et à la réinitialisation par chargement manuel.

Références de format : [spécification PE de Microsoft](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format), [lecteur de modules Linux](https://github.com/torvalds/linux/blob/master/kernel/module/main.c) et [déclarations Mach-O d’Apple](https://github.com/apple-oss-distributions/xnu/blob/main/EXTERNAL_HEADERS/mach-o/loader.h).
