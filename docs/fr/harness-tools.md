**Langues** : [English](../harness-tools.md) | [简体中文](../zh-CN/harness-tools.md) | [繁體中文](../zh-TW/harness-tools.md) | [日本語](../ja/harness-tools.md) | [한국어](../ko/harness-tools.md) | [Français](harness-tools.md) | [Deutsch](../de/harness-tools.md) | [Español](../es/harness-tools.md) | [Italiano](../it/harness-tools.md) | [Русский](../ru/harness-tools.md) | [العربية](../ar/harness-tools.md)

[← Index de la documentation](README.md)

# Centre d’outils et passerelle MCP de Harness

> [Guide en anglais](../harness-tools.md)

Enregistrez chaque programme une seule fois dans Harness. Chaque CLI externe n’a besoin que d’une entrée MCP pour la passerelle, pas d’une copie de la configuration de chaque serveur. **Le catalogue est partagé, mais pas les processus ni les identifiants de requête.** La fenêtre Qt peut rester fermée.

## Enregistrer une source

Dans `neverd-harness-gui`, ouvrez **Paramètres de l’espace de travail → Général → Centre d’outils** ou lancez l’application avec `--show-tool-center`. Sélectionnez un exécutable local et saisissez un argument par champ, sans guillemets de shell. Pour un plugin de processus, choisissez son manifeste et son [catalogue d’outils](tools-layer.md). L’enregistrement n’installe aucun paquet et ne parcourt pas le projet.

La source est activée par défaut, mais personne n’y a encore accès. Cochez **NeverD Harness** (`agent`), **Clients externes** (`external`) ou les deux. Les modifications sont enregistrées immédiatement. Remplacez les chemins ci-dessous : les deux clients auront accès au serveur documentaire, mais seul Harness pourra utiliser le plugin de calcul.

```sh
neverd-harness tools add-mcp docs -- /opt/docs/bin/server --stdio
neverd-harness tools add-plugin /opt/math/plugin.json --catalog /opt/math/tools.json --id math
neverd-harness tools grant docs agent
neverd-harness tools grant docs external
neverd-harness tools grant math agent
neverd-harness tools list
```

Le fichier `tools.json` du répertoire de données de Harness contient les sources et leurs autorisations. Ce n’est pas le catalogue du plugin. Pour isoler une configuration, passez le même `--data-dir` à l’interface, à la CLI de gestion et à la passerelle. Une autorisation couvre toute la source. Tous les clients externes utilisant ce répertoire ont les mêmes droits.

## Connecter un client externe

Ouvrez **Connecter des clients externes** dans le centre d’outils. Chaque ligne affiche le chemin du fichier utilisateur et l’état de l’enregistrement, sans tester la connexion. Cliquez sur **Actualiser** après une modification externe.

Cliquez sur **Connecter** en regard du client voulu, puis redémarrez ce client. Seule la passerelle `neverd` est enregistrée pour votre compte. Cela n’installe pas la CLI, ne lance pas les outils et n’approuve aucun appel. Ainsi, `codex exec` peut toujours exiger une approbation.

- Codex CLI : `~/.codex/config.toml` (ou `$CODEX_HOME/config.toml`). Vérifiez avec `codex mcp get neverd`.
- Claude Code : `~/.claude.json` (ou `$CLAUDE_CONFIG_DIR/.claude.json`), sans modifier le fichier `.mcp.json` du projet. Vérifiez avec `claude mcp get neverd`.

Autres fichiers utilisateur par défaut :

- OpenCode: `~/.config/opencode/opencode.json` (`$XDG_CONFIG_HOME`, `$OPENCODE_CONFIG`)
- Grok Build: `~/.grok/config.toml`
- OMP (Oh My Pi): `~/.omp/agent/mcp.json` (`$PI_CODING_AGENT_DIR/mcp.json`)
- Cursor: `~/.cursor/mcp.json`
- Gemini CLI: `~/.gemini/settings.json`
- GitHub Copilot CLI: `~/.copilot/mcp-config.json` (`$COPILOT_HOME/mcp-config.json`)
- Qwen Code: `~/.qwen/settings.json`
- Kiro: `~/.kiro/settings/mcp.json`
- Windsurf: `~/.codeium/windsurf/mcp_config.json`
- VS Code: `Code/User/mcp.json`
- Claude Desktop: `Claude/claude_desktop_config.json`

La connexion, le test et la déconnexion visent le chemin affiché. S’il change, actualisez la liste et vérifiez-le. Si OpenCode possède à la fois `opencode.json` et `opencode.jsonc`, le centre d’outils ne choisit pas à votre place. Indiquez le chemin absolu du fichier voulu dans `OPENCODE_CONFIG`.

Utilisez les mêmes variables d’environnement pour Qt et le client. Le centre d’outils ne modifie ni les fichiers invalides (dont le JSON vide ou commenté), ni les fichiers ou dossiers accessibles par lien symbolique, ni les fichiers ayant plusieurs liens physiques. Un nouvel enregistrement conserve les outils désactivés et les règles d’approbation. Si `neverd` désigne un autre serveur, ajoutez la passerelle manuellement sous un autre nom.

**Déconnecter** n’apparaît que pour une passerelle enregistrée par le centre d’outils et restée intacte. Avant de la supprimer, Harness relit le fichier et vérifie le marqueur `NEVERD_HARNESS_REGISTRATION`, la commande et le répertoire de données. L’autre client, les autres serveurs et les autorisations des outils restent inchangés. Redémarrez le client concerné.

Les entrées manuelles ou anciennes sans marqueur ne sont pas gérées, même si elles sont identiques. Les entrées personnalisées, désactivées ou en conflit sont également protégées. N’utilisez `codex mcp remove neverd` ou `claude mcp remove --scope user neverd` qu’après avoir vérifié l’entrée à supprimer manuellement.

### Historique des sauvegardes et aperçu

Avant toute modification par **Connecter**, **Déconnecter** ou **Restaurer**, Harness sauvegarde le fichier entier ou note son absence. Par défaut, il conserve les 10 dernières versions par enregistrement dans `client-backups`, sous le répertoire de données de Harness. L’ancienne sauvegarde unique reste lisible. En cas d’échec, le fichier reste intact. L’actualisation, l’aperçu, les tests et les actions sans effet ne créent pas de version.

Ouvrez **Historique des sauvegardes** à côté du client. Choisissez la date et l’action, de la plus récente à la plus ancienne. Chaque version correspond à l’état **avant** l’action. Vérifiez l’ajout (`+`) ou la suppression (`-`) de `neverd`, cliquez sur **Restaurer**, puis redémarrez le client. L’aperçu exclut les autres paramètres et les variables d’environnement. Les serveurs ajoutés et les modifications ultérieures sont conservés. Pour annuler une restauration, choisissez « Avant restauration ».

Si le fichier change après l’aperçu, actualisez et vérifiez à nouveau. Rien n’est écrit si l’état correspond déjà, si l’entrée est protégée, si le fichier a été supprimé manuellement ou si la sauvegarde est invalide. Seule l’annulation de la dernière opération sur un fichier resté intact peut rétablir les octets d’origine ou supprimer le fichier créé par le Centre d’outils.

Dans **Historique des sauvegardes**, indiquez un nombre de 1 à 50 dans **Sauvegardes à garder**, puis cliquez sur **Enregistrer**. Si la baisse de la limite entraîne des suppressions, vérifiez leur nombre avant de confirmer. **Supprimer la version…** efface seulement la sauvegarde choisie, même la dernière. **Effacer les anciennes sauvegardes…** conserve uniquement la plus récente sans changer la limite. La suppression est définitive. Seules les sauvegardes de cet enregistrement sont concernées, pas les paramètres du client ni les autres clients. Si la liste change, vérifiez-la à nouveau.

**Gardez la sauvegarde privée.** Le fichier peut contenir des identifiants. Base64 n’est pas un chiffrement. Ne publiez pas la sauvegarde et ne l’utilisez pas pour écraser les paramètres actuels.

### Vue des sauvegardes

Ouvrez **Connecter des clients externes → Vue des sauvegardes**. Chaque enregistrement actuel affiche le nombre de sauvegardes, la dernière date en heure locale, la limite et l’espace occupé. Le total inclut l’index et les archives répertoriées, sans les fichiers étrangers ni les enregistrements indisponibles. Même sans sauvegarde, la règle de conservation peut occuper un peu d’espace.

Choisissez les clients ou **Tout sélectionner**. **Fixer la limite…** permet de choisir de 1 à 50 versions avant même la première sauvegarde. **Effacer les anciennes sauvegardes…** ne conserve que la plus récente par client sans changer les limites. Vérifiez les nombres à garder et à supprimer ainsi que l’espace libéré estimé. Annuler n’écrit rien. **Appliquer** vérifie à nouveau la sélection. Si l’historique a changé, actualisez l’aperçu. La suppression est définitive et ne modifie pas les paramètres des clients.

**Restaurer plusieurs clients.** Cochez les clients et choisissez une version pour chacun (la plus récente par défaut). **Aperçu de la restauration…** regroupe les modifications de `neverd`. Les clients sans sauvegarde sont exclus. Cliquez sur **Annuler** pour modifier votre sélection. **Restaurer** vérifie à nouveau chaque client et ignore les conflits, les entrées déjà conformes et les fichiers ou sauvegardes modifiés depuis l’aperçu, sans bloquer les autres clients. Une version **Avant restauration** est enregistrée avant chaque écriture. Les modifications ultérieures des autres réglages sont conservées. Vérifiez le résultat et redémarrez uniquement les clients restaurés.

**Annuler un lot.** Ouvrez **Historique des restaurations**, choisissez un lot selon la date et les clients, puis cliquez sur **Aperçu de l’annulation…**. Examinez ensemble les modifications inverses de `neverd`. **Annuler le lot** ne concerne que les restaurations réussies et non encore annulées. Un conflit, une sauvegarde absente, une opération ultérieure sur la passerelle ou un fichier modifié depuis l’aperçu ne bloque que le client concerné. Les autres serveurs et les réglages modifiés depuis sont conservés. Après résolution d’un conflit, prévisualisez à nouveau le lot pour réessayer les clients restants. Redémarrez uniquement les clients modifiés.

L’historique affiche les 50 derniers lots ayant apporté des modifications, du plus récent au plus ancien. Il conserve les résultats, pas le contenu des configurations. Supprimer une sauvegarde peut empêcher l’annulation. Pour les restaurations antérieures à cet historique, utilisez **Historique des sauvegardes** pour chaque client.

**Annulation sélective et reprise.** Avant l’aperçu, décochez les clients à laisser en l’état. Seules les modifications réussies et non encore annulées sont sélectionnables. Si une restauration ou une annulation est interrompue, redémarrez Harness et consultez l’historique. Les 50 derniers lots peuvent inclure des tentatives interrompues. Harness compare l’opération en attente au fichier et à la sauvegarde sans réécrire les réglages du client. Vérifiez les résultats non confirmés. Les opérations non commencées sont ignorées.

**Chiffrer les sauvegardes…** est facultatif. Confirmez pour chiffrer les sauvegardes existantes des profils actuels et toutes les nouvelles dans ce répertoire de données Harness. D’ici là, les anciennes restent lisibles sans conversion. Les réglages actifs, l’historique et les anciennes sauvegardes des autres profils sont exclus. Conservez l’identifiant système et `client-backups/protection` : la perte de l’un des deux peut rendre les sauvegardes illisibles. Si nécessaire, déverrouillez le gestionnaire d’identifiants et actualisez. Une interruption peut laisser des fichiers en clair. Terminez avec **Vérifier le chiffrement…**. Sans clé, les écritures sont bloquées plutôt que de sauvegarder en clair.

Après activation du chiffrement, ouvrez **Clés et transfert** dans la vue d’ensemble des sauvegardes.

- **Créer une clé de récupération** : tant que vous avez accès aux données, enregistrez un nouveau fichier `.ndkey` hors du répertoire de données de Harness. Gardez-le en lieu sûr, séparé des sauvegardes. Quiconque possède les deux peut les lire. En cas de perte de l’identifiant système, choisissez **Rétablir l’accès** avec cette clé et le fichier de protection intact. Il est impossible de créer la clé de déchiffrement après la perte de l’accès. Sous Windows, vous pouvez saisir un chemin local comme `D:\Offline keys\recovery.ndkey`. Utilisez un nouveau nom de fichier et évitez `..`.
- **Renouveler la clé de chiffrement** chiffre à nouveau les historiques protégés et crée un nouveau fichier de récupération. En cas d’interruption, conservez ce fichier et choisissez **Reprendre la rotation**. Les anciens exports nécessitent toujours leur clé d’origine.
- **Exporter les sauvegardes chiffrées** crée un nouveau dossier `client-backups` pour les profils actuels. Transférez séparément le dossier complet et la clé. Activez le chiffrement sur le nouvel appareil, puis vérifiez l’aperçu dans **Importer depuis un autre appareil**. Les historiques existants sont ignorés. L’import rechiffre les versions localement sans toucher aux réglages. Vérifiez et confirmez la restauration séparément : seule l’entrée gérée `neverd` est ajoutée ou retirée avec les chemins locaux. Les conflits sont ignorés.

**Changement de système.** Harness utilise le trousseau macOS, DPAPI sous Windows ou Secret Service sous Linux. Sur macOS, ne modifiez pas la variable `HOME` du compte pour changer l’emplacement du profil d’un client. Sous Linux, vérifiez que le service est actif et déverrouillé dans votre session graphique. Sous Windows, copier le dossier `credentials` ne donne pas accès aux données depuis un autre compte. Dans les deux sens, utilisez l’export chiffré et le fichier `.ndkey` associé plutôt que l’identifiant système. Après l’import, créez une clé de récupération pour l’appareil de destination s’il n’en a pas. Conservez l’original jusqu’à ce que vous ayez vérifié la restauration.

**Vérifier la restauration dans l’interface.** Le fichier `.ndkey` de la source déverrouille l’export, pas l’historique local de la destination. Pour tester sans toucher à vos profils, exécutez `gh workflow run harness-native-backups.yml --ref dev`. Sur les trois systèmes, le test pilote `neverd-harness-gui` avec des profils temporaires, crée des sauvegardes, renouvelle la clé, puis rétablit l’accès après un redémarrage sans l’identifiant système. Dans chacun des six sens de transfert, il vérifie que l’import laisse les réglages intacts avant de prévisualiser et de confirmer la restauration séparément.

**Sélecteurs du système.** Dans « Clés et transfert », choisissez où enregistrer un nouveau fichier `.ndkey` ou ouvrez un fichier existant. Pour exporter, sélectionnez le dossier parent ; pour importer, sélectionnez le dossier `client-backups` lui-même. Le test vérifie les chemins obtenus et s’assure qu’une réouverture suivie d’une annulation conserve la sélection. Il exige AppKit sous macOS, la boîte de dialogue commune de Windows ou GTK 3 sous Linux. Le sélecteur de secours Qt Quick ne valide pas le test.

**Si le système propose de remplacer le fichier de clé**, annulez pour revenir à la fenêtre d’enregistrement et choisissez un nom libre. Même si vous confirmez le remplacement, le sélecteur ne renvoie que le chemin. Lors de la création d’une clé de récupération ou de la rotation de la clé de chiffrement, Harness refuse l’écrasement à l’application des modifications et conserve la clé existante.

**Si l’opération est bloquée.** Vérifiez que la clé correspond à la sauvegarde. Enregistrez la clé sous un nom libre. Pour l’exportation, choisissez un dossier accessible en écriture qui ne contient pas encore `client-backups`. Les tests de l’interface utilisent des noms avec des caractères chinois, des espaces, `#` et la chaîne littérale `%23`, ainsi que des chemins d’exportation de plus de 300 caractères. Ils vérifient qu’une mauvaise clé ne déverrouille pas l’historique et qu’un nom déjà pris ou un refus d’écriture ne modifie ni les fichiers existants, ni l’historique, ni les paramètres des clients.

### Tester la connexion

Cliquez sur **Tester la connexion** sur la ligne correspondant à la passerelle. Harness démarre une nouvelle passerelle, effectue la négociation MCP et lit `tools/list` pour afficher les noms publics et leur origine (serveur MCP ou plugin de processus). Seules les sources actives autorisées à l’accès externe sont utilisées. Aucun message au modèle ni `tools/call` n’est envoyé.

Le résultat précise si les noms ont été confirmés par le client, par son module MCP ou seulement par la passerelle. Harness cherche le client dans le `PATH` et utilise un profil temporaire limité à cette passerelle. Il n’installe aucun paquet et ne copie pas vos identifiants.

- **Codex CLI, Claude Code, Grok Build, Cursor, GitHub Copilot CLI et Qwen Code** fournissent directement les noms. Copilot utilise une session hors ligne ; Qwen lit l’événement d’initialisation de la commande locale `/about`.
- **OpenCode** transmet les définitions des outils à un fournisseur local temporaire qui ne renvoie que les noms. Si aucun nom n’est disponible, Harness vérifie la connexion avec `mcp list`.
- **OMP (Oh My Pi)** utilise le module MCP officiel. Les exécutables `bun` et `omp` doivent être dans le `PATH`, et `omp` doit pointer vers le paquet installé `@oh-my-pi/pi-coding-agent`. Avec le seul binaire autonome sans module, les résultats viennent de la passerelle.
- **Gemini CLI** utilise Node.js et le paquet `@google/gemini-cli-core` installé à côté de la CLI. Sans ce module, `mcp list` vérifie uniquement la connexion.
- **VS Code** ouvre une fenêtre temporaire avec un profil et un répertoire d’extensions distincts. Harness ne démarre que `neverd` et lit les noms publiés par `vscode.lm.tools`. Une version de bureau compatible est nécessaire (`code` dans le `PATH` ou l’application à son emplacement habituel sous macOS). La version portable utilise elle aussi un profil temporaire distinct.
- **Kiro, Windsurf (Cascade) et Claude Desktop** : actualisez `neverd` dans votre client habituel ou redémarrez le client. Refaites le test sans vous déconnecter. Pour les inscriptions du centre d’outils, Harness vérifie si une connexion active a demandé la même liste via `tools/list`. Cette vérification sert aussi de solution de repli pour VS Code. Aucun identifiant n’est lu ni copié. C’est la liste envoyée par la passerelle qui est confirmée, **pas** le résultat du filtrage ou des autorisations du client. Sans correspondance, seul le résultat de la passerelle apparaît.

**Vérifiez les noms dans le client de bureau.** Connectez-vous dans le client si nécessaire. Dépliez `neverd` dans le panneau des serveurs MCP de Kiro, les paramètres MCP de Cascade dans Windsurf ou le menu des connecteurs de Claude Desktop. Comparez les noms avec le centre d’outils et vérifiez leur activation. Si Harness indique `lab__stamp` et `math__square` mais que le client désactive le second, ne comptez que `lab__stamp`. Un état de connexion ou un nombre ne confirme aucun nom. Ne modifiez pas les autorisations pour faire correspondre les listes.

Pour un test temporaire, sauvegardez la configuration du client **avant de lancer l’application**. Utilisez un profil distinct et vérifiez le répertoire réellement utilisé. Sous macOS, modifier uniquement `HOME` ne suffit pas à isoler Claude Desktop. Le démarrage peut réécrire les préférences avant même la connexion.

Si le client est indisponible ou si le test échoue, la fenêtre signale que la liste provient de la passerelle. Si la connexion réussit mais que la liste est vide, vérifiez l’accès externe puis réessayez. Les règles du projet et les autorisations restent applicables en session réelle.

### Configuration manuelle

Sélectionnez **Connecter des clients externes → Copier la configuration**. La configuration générée contient le chemin réel de la CLI et le répertoire de données. Exemple pour un client au format `mcpServers` avec le répertoire par défaut :

```json
{
  "mcpServers": {
    "neverd": {
      "command": "/opt/neverd/bin/neverd-harness",
      "args": ["gateway", "--stdio"]
    }
  }
}
```

Les autres formats utilisent le même exécutable et le même tableau d’arguments. Ne choisissez pas `serve --stdio`, le protocole privé du bureau. [`gateway --stdio`](../../tools/neverd-harness/gateway/Gateway.cpp) ne publie que des outils MCP, sans exposer les conversations, les actions du projet, les identifiants du modèle ni la session de l’atelier. La passerelle ne relaie ni ressources, ni modèles de requête, ni HTTP.

## Parcours d’un appel

```text
neverd-harness-gui ── serve --stdio ── manageTools ─┐
neverd-harness tools ──────────────────────────────┴─ ToolCatalog → tools.json

HarnessLoop                 ── agent    ─┐
MCP client → gateway --stdio ── external ─┴─ ToolHub ← ToolCatalog
                                             │
                                    NphTools / ToolRegistry
                                             │
                                  ┌──────────┴──────────┐
                             StdioMcpClient       ProcessActions
                                  │                     │
                              MCP server           NPH plugin
```

1. La fenêtre appelle [`manageTools`](../../tools/neverd-harness-gui/ui/ToolCenter.qml) sur sa connexion existante. Elle partage avec la CLI [`ToolCommands`](../../tools/neverd-harness/ToolCommands.cpp) et [`ToolCatalog`](../../tools/neverd-harness/runtime/ToolCatalog.cpp) pour valider et enregistrer les paramètres de façon atomique. L’affichage de la liste ne lance aucun programme et masque les arguments.

2. [`ToolHub`](../../tools/neverd-harness/runtime/ToolHub.cpp) sélectionne les sources activées et autorisées pour le consommateur et les enregistre dans son instance de [`NphTools`](../../tools/neverd-harness/runtime/NphTools.cpp). [`ToolRegistry`](../../lib/tools/ToolRegistry.cpp) fige les enregistrements pour chaque étape du modèle ou connexion à la passerelle. L’outil `search` du serveur `docs` apparaît sous le nom `docs__search`. Un suffixe de hachage est ajouté aux noms trop longs ou non portables. Utilisez le nom annoncé.

3. [`StdioMcpClient`](../../tools/neverd-harness/runtime/StdioMcpClient.cpp) initialise le processus, parcourt les pages de `tools/list` et relaie `tools/call` en conservant le schéma d’entrée. Le fournisseur valide les arguments. Les outils déclarés destructifs ou explicitement non limités à la lecture sont exclus. L’adaptateur ND distinct, [`AnalysisSession`](../../tools/neverd-harness/runtime/AnalysisSession.cpp), continue de vérifier l’identité du fichier et de lire les ressources.

4. Pour un [plugin de processus](plugin-host.md), [`installProcessTools`](../../lib/tools/ProcessTools.cpp) associe les actions via [`ProcessActions`](../../lib/plugin/ProcessActions.cpp). Seules les actions `read` autonomes, sans interface, avec `context: "none"` et sans service hôte requis sont accessibles. La valeur 9 devient `{"data":9}`. NPH gère l’annulation ; la fermeture d’un client arrête uniquement ses propres fournisseurs.

## Autorisations et dépannage

**Vérifiez l’exécutable, pas seulement ses annotations.** Les programmes s’exécutent avec vos droits, sans bac à sable. Un outil MCP sans annotation peut être accessible. Les arguments sont enregistrés localement : n’y mettez pas de secrets. Les résultats peuvent figurer dans l’entrée du modèle et l’historique.

```sh
neverd-harness tools doctor
neverd-harness tools revoke docs external
neverd-harness tools disable math
neverd-harness tools enable math
neverd-harness tools remove math
```

- **Outil absent :** vérifiez le répertoire, l’activation et les droits. Après un ajout ou une autorisation, lancez une nouvelle exécution de Harness ou reconnectez le client. Révoquer, désactiver ou modifier une entrée bloque les appels suivants lors du contrôle, même si le nom figure encore sur une ancienne liste. Le travail déjà entamé n’est pas annulé.

- **Échec de l’initialisation :** `doctor` vérifie les fichiers locaux et les en-têtes du catalogue, pas la négociation réelle. Corrigez ou désactivez la source indiquée puis réessayez. `remove` supprime uniquement l’entrée, pas les fichiers.

- **Tests de régression :** après compilation de la CLI et des programmes de test avec les tests activés, vérifiez localement le protocole, les fournisseurs et l’espace de travail. Aucun modèle payant n’est nécessaire.

```sh
ctest --test-dir build-harness -C Release --output-on-failure \
  -R '^NeverDHarness\.(gateway_protocol|tool_hub|client_registration|Interactions|Appearance)$'
```
