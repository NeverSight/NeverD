**Langues** : [English](../runtime-modules.md) | [简体中文](../zh-CN/runtime-modules.md) | [繁體中文](../zh-TW/runtime-modules.md) | [日本語](../ja/runtime-modules.md) | [한국어](../ko/runtime-modules.md) | [Français](runtime-modules.md) | [Deutsch](../de/runtime-modules.md) | [Español](../es/runtime-modules.md) | [Italiano](../it/runtime-modules.md) | [Русский](../ru/runtime-modules.md) | [العربية](../ar/runtime-modules.md)

[← Index de la documentation](README.md)

# Modules binaires explicites et informations de débogage

> Cette page résume le [guide anglais](../runtime-modules.md) ; les contrats complets, les limites et toutes les opérations y restent détaillés.

`NeverDModules` gère un catalogue, indépendant du format, des fichiers binaires et de débogage fournis par l’appelant ; les fichiers système et les modules construits en privé utilisent la même interface. La préparation est immédiate ou différée, l’identité de débogage est vérifiée strictement, les mappages invités sont transactionnels et les ressources peuvent être réparées aux arrêts CPU validés. Le SDK C, la liaison Python et la CLI JSON Lines partagent un contexte d’exécution persistant pour `buffer` et `linux-kernel`. Les adaptateurs des pilotes Windows et de Ring3 restent séparés.

## Déclarer et préparer les entrées

```json
{
  "base_directory": "D:/analysis-inputs",
  "module_defaults": {"load": "eager"},
  "modules": [
    {
      "id": "kernel",
      "image": "ntoskrnl.exe",
      "debug": {"kind": "pdb", "path": "ntkrnlmp.pdb"}
    },
    {
      "id": "support",
      "image": "support.sys",
      "load": "lazy"
    }
  ]
}
```

Le [schéma de configuration](../../resources/modules/schema/modules.schema.json) régit ce fichier. Un répertoire de base absolu explicite résout les chemins relatifs. L’enregistrement n’accède à aucun fichier, de sorte que les fichiers peuvent être fournis plus tard, et les champs inconnus, les ID en double, les politiques invalides et les déclarations excessives échouent avant toute lecture de fichier.

`prepareEager()` prépare toutes les déclarations immédiates comme une seule mise à jour du catalogue et n’en publie aucune si une entrée échoue. Le `load` d’un module remplace la valeur par défaut, `eager`, et `lookupSymbol(id, name)` prépare son module à la demande ; rien de tout cela ne mappe d’espace d’adressage invité ni n’exécute d’initialisation. `reviseUnprepared(id, image, optionalDebug)` corrige une déclaration dont l’entrée n’a jamais publié d’observation, `attachDebug` ajoute des informations de débogage à une observation existante, et `moduleOptionsFromFile(path)` lit un fichier JSON borné dont le `base_directory`, ou à défaut le répertoire parent, résout les chemins relatifs.

## SDK C et CLI des modules

Incluez [`NeverDCAPIModules.h`](../../include/neverd/sdk/NeverDCAPIModules.h). `neverd_module_set_t` est une identité opaque de 64 bits, locale au processus (zéro est invalide, jamais réutilisée), qui n’exige ni session de décompilation ni émulation CPU. `neverd_module_set_create_v1` prend une structure versionnée de taille exacte, `neverd_module_set_from_file` lit une configuration nommée, et les autres opérations (`add_json`, `revise_unprepared_json`, `prepare`, `prepare_eager`, `attach_debug_json`, `inspect_json`, `lookup_symbol_json`, `destroy`) portent toutes le préfixe `neverd_module_set_`. Un échec renvoie zéro ou NULL avec un diagnostic UTF-8 détenu par l’appelant (64 Kio au plus), les résultats JSON lui appartiennent aussi (64 Mio au plus), et `neverd_free_string` libère les deux. Les opérations concurrentes sur un même catalogue signalent « occupé ».

```sh
neverd modules inspect /path/to/modules.json
neverd modules validate /path/to/modules.json
neverd modules lookup /path/to/modules.json --module=kernel --symbol=KdDebuggerDataBlock
```

La CLI ne fait qu’appeler ces fonctions : `inspect` signale les déclarations sans préparer les entrées, `validate` prépare les entrées immédiates et `lookup` ne prépare que la source interrogée. Le code de sortie 0 signifie succès ou trouvé, 1 une configuration invalide ou une opération en échec, et 2 une requête réussie sans correspondance ; le JSON va sur stdout et les diagnostics sur stderr.

## Identité et durée de vie des fichiers

La préparation lit des octets sources bornés et conserve des copies privées en lecture seule, si bien que l’analyse, les lectures de symboles différées et l’exécution future partagent un même instantané. Remplacer les fichiers de l’appelant ne modifie aucune observation déjà préparée, et les copies sont supprimées avec la dernière observation. `ModuleImage` expose les octets d’origine, le `BinaryImage` immuable, les identités SHA-256 et le fournisseur de débogage, sans posséder d’objet invité, de processus, de session, de CPU ni d’OS, tandis que `ModuleInstance` fournit les liaisons propres à l’exécution. Les appelants sérialisent les opérations ; aucune bibliothèque de l’hôte n’est exécutée et aucun fichier n’est téléchargé.

## Fichiers de débogage explicites

`debug.kind` choisit `pdb`, `dwarf` ou `map`. Sans déclaration, le module est limité à l’image, et les chemins de construction comme les fichiers voisins ne sont jamais recherchés. Un fichier complémentaire déclaré fait autorité et ne retombe jamais sur un autre format : PDB utilise le chargeur d’identité PE/PDB partagé, DWARF séparé conserve la confiance accordée au fichier complémentaire, et MAP fournit des noms sans garantie d’ABI ni de disposition authentifiée. `attachDebug(id, input)` publie une nouvelle observation qui partage l’instantané binaire, et un rattachement en échec ne change rien. `lookupSymbol()` renvoie une adresse d’image d’origine et un genre de symbole, jamais une adresse invitée choisie implicitement, et les noms ambigus échouent. Ni les noms de symboles ni la présence de débogage n’autorisent l’exécution native.

## Inspection et limites

`inspect()` et `moduleSetJSON()` ne matérialisent jamais les entrées différées et signalent les chemins, la politique de chargement, l’état de préparation, les tailles, les hachages, le format, la base d’origine, l’identité CodeView et les capacités du fournisseur. `debug_loaded` signifie que le fournisseur s’est chargé, tandis que `debug_identity_verified` ne s’applique actuellement qu’à un PDB correspondant. Les valeurs par défaut sont 256 modules, 256 Mio par image, 512 Mio par fichier de débogage, 1 Gio d’octets sources conservés et 1000000 observations de symboles par requête ; `limits` peut fixer des bornes finies jusqu’aux plafonds du schéma, et le JSON de configuration est limité à 2 Mio.

## Instances de modules d’exécution

`NeverDEmulationModules` fournit `ModuleBindings`, `ModuleBinding`, `ModuleInstance` et le chemin partagé des demandes de ressources, sans dépendance à Windows. Une liaison désigne une ressource, un ID d’instance, un nom invité, une portée, un espace d’adressage et une base et une étendue facultatives ; la déclarer ne lit aucun fichier. `materialize(batch, builder)` prépare chaque observation et chaque plan de mappage avant de publier ensemble la RAM, l’état des instances et les exports, et `adopt(batch, validator)` permet à un environnement d’épingler des observations sur des mappages qu’il possède déjà. Il n’existe pas de chargeur d’OS par défaut : le constructeur de l’appelant gère la relocalisation, les imports, les privilèges et la connaissance des données d’exécution. Une adresse d’export obtenue par `lookupSymbol(instance, name)` ou `lookupExport` n’est qu’une métadonnée et n’accorde aucune permission de lecture ou d’exécution.

## Demandes de ressources et publication

`requestModule`, `requestDependency` et `requestAddress` créent une demande en attente par propriétaire de liaisons. Seule une plage déclarée mais non mappée couvrant l’accès désigne un ID de module, une adresse inconnue reste un `UnmappedCandidate` sans nom de fichier deviné, et une mémoire entièrement mappée, échecs de protection compris, n’est jamais reclassée en module manquant. `supply(token, batch, builder)` vérifie propriétaire, version et séquence avant toute E/S de fichier ; une fourniture en échec conserve la demande et l’état, une fourniture réussie consomme le jeton une seule fois, et les instances mappées ne sont jamais remplacées. `resolveModuleRequest` exécute un résolveur une seule fois à une frontière d’arrêt et ne lance jamais d’exécution, ne télécharge aucun fichier et ne parcourt aucun répertoire de l’hôte. `ModulePublicationPreparer` et `ModuleMappingFinalizer` permettent à un adaptateur de préparer les métadonnées et de lier tout le lot, `ModuleExport::Forwarded` marque une cible externe résolue par l’environnement, et `AddressSpace::prepareMappings` publie les droits finaux sans mappage inscriptible temporaire, tandis qu’une préparation de source, de liaison ou de correctif en échec ne publie rien.

## Arrêts CPU de ressources validés

`BackendHooks::ResourcePause` est une politique d’admission facultative et pure, qui ne doit ni faire d’E/S de fichier, ni résoudre de modules, ni exécuter de CPU. Seul un `ExecutionExitKind::ResourcePause` typé, arrivant ensuite, publie la validation finale du backend, et `ResourcePause` enregistre la faute, l’accès, le `ResumePC` réel, le genre de reprise et le masque complet des permissions requises. L’adaptateur logiciel Unicorn x64 admet les frontières de chargement d’instruction, les chargements entiers scalaires MOV/MOVZX/MOVSX/MOVSXD et les itérations exactes de `REP MOVSB`, et les autres formes gardent leur comportement existant. Tant qu’une pause est en attente, la modification du CPU et les instantanés sont refusés, et `ExecutionSession::acknowledgeResourcePause()` conserve un PC de continuation obligatoire que l’exécution suivante doit utiliser. `ExecutionEnvironment::prepareExecution` termine les métadonnées de l’adaptateur, `ExecutionEnvironment::prepareCPUEntry` rafraîchit les projections d’OS de la RAM validée avant chaque entrée dans le CPU, et `SessionModelHooks` ajoute une frontière d’admission d’OS distincte avec `Stop`, `Emulate` et `Defer`.

Sur ARM64, Unicorn peut reprendre la lecture d’une instruction à une adresse alignée ou réessayer un chargement d’entier unique des familles LDR et LDUR avec alignement naturel et sans mise à jour du registre de base.

## Politique de temps à travers les pauses

`ExecutionBudget::create()` conserve la politique d’échéance absolue, et `createWithTimePolicy(..., ExecutionTimePolicy::ActiveWork)` compte le travail actif cumulé par des portées `enterWork()`, si bien que les intervalles d’arrêt ne coûtent rien. Les crédits d’instructions et d’événements persistent et ne sont jamais reconstitués. Ce n’est pas une borne stricte d’horloge murale sur des rappels arbitraires de l’hôte.

## API C d’exécution persistante

[`NeverDCAPIExecution.h`](../../include/neverd/sdk/NeverDCAPIExecution.h) fournit 15 exports d’exécution indépendants des sessions d’analyse. La structure `neverd_execution_options_v1`, de taille exacte, contient `struct_size`, un descripteur `module_set` valide et le `configuration_json` obligatoire, et une exécution conserve son état source après que l’appelant a détruit ce descripteur. La configuration comporte un `environment` explicite, ainsi que des contrôles `run` et des `bindings` facultatifs. Le type `buffer` accepte des octets d’instructions et de données fournis par l’appelant sans chargeur d’OS. Le type [`linux-kernel`](../linux-kernel.md) permet d’exécuter des fonctions du noyau et des modules. Un type inconnu entraîne une erreur.

```json
{
  "environment": {
    "kind": "buffer",
    "cpu": {"backend": "unicorn", "architecture": "x86_64"},
    "memory_limit": 1048576,
    "entry": "0x10000",
    "stop_pc": "0x10001",
    "stack_pointer": "0x80f00",
    "regions": [
      {"address": "0x10000", "size": 4096, "permissions": "rx", "bytes_hex": "9090"},
      {"address": "0x11000", "size": 4096, "permissions": "rx", "bytes_hex": "4889c84801d0c3"},
      {"address": "0x80000", "size": 4096, "permissions": "rw"},
      {"address": "0xa0000", "size": 4096, "permissions": "rw"}
    ],
    "invocation": {"stack_base": "0xa0000", "stack_size": 4096, "return_pc": "0x10001"}
  },
  "run": {"pause_stages": ["stopped"]}
}
```

Les régions sont des plages de RAM non vides, alignées sur les pages et disjointes, situées dans la limite de mémoire ; leurs `permissions` contiennent des lettres `r/w/x/u` uniques, et `bytes_hex` initialise un préfixe borné. La création mappe la RAM initiale mais n’exécute rien. Atteindre `stop_pc` produit l’étape `stopped` lorsqu’elle est sélectionnée, et le plan facultatif d’appel fini exige `stack_base`, `stack_size` et `return_pc`.

| Opérations | Contrat |
|---|---|
| `create_v1`, `destroy` | Conserver ou libérer une charge de travail ; les identités périmées ou d’un autre type échouent |
| `run_json` | Mener l’exécution jusqu’à son prochain événement ; un invité en échec est un rapport valide, tandis qu’un échec d’API renvoie NULL |
| `state_json`, `request_pause` | Peut être appelé pendant une exécution ; la pause est coopérative |
| `resume` | De Paused à Ready, sans exécution ni reconstitution de quota |
| `inspect_json`, `instances_json` | Instantanés à l’arrêt de l’état et des instances publiées |
| `declare_binding_json`, `supply_json` | Déclarer une instance ou fournir le jeton conservé |
| `invoke_json` | Installer un appel borné avec une ABI explicite |
| `read_memory`, `write_memory` | Tampons bornés appartenant à l’appelant ; les exécutions terminées refusent les écritures |
| `lookup_symbol_json` | Renvoyer l’adresse invitée d’une instance mappée ; l’absence de correspondance reste un succès |
| `command_json` | Valider une enveloppe de commande et la distribuer par les mêmes primitives |

Tous les noms d’opérations portent le préfixe `neverd_execution_`. Les entrées sont empruntées pendant l’appel, et les erreurs comme les résultats JSON sont des chaînes détenues par l’appelant, libérées par `neverd_free_string`. Les autres opérations concurrentes, y compris destroy pendant un appel, renvoient « occupé », tandis que `state_json` et `request_pause` ignorent la garde d’occupation. Ajouter une source par l’API des modules ne change aucune instance invitée et ne reprend aucun CPU. Le mappeur de tampon n’accepte que des images à adresse d’édition de liens fixe, sans imports, relocalisations ni demandes de rebasage, et la politique d’OS pour les relocalisations, les imports et les modèles appartient à des adaptateurs enregistrés séparément. Lorsque l’émulation CPU est désactivée, les exports restent liables et signalent que l’exécution est désactivée (voir les [instructions de build sans la fonctionnalité](../testing.md#runtime-module-resources-and-persistent-buffers)).

## CLI d’exécution interactive

```powershell
neverd execution E:\lab\execution.json --modules=E:\lab\modules.json
```

La CLI émet un enregistrement `created` avec son instantané initial à l’arrêt, puis lit une commande JSON par ligne de stdin ; `--modules` est facultatif. Chaque commande exige un `id` non vide et un `op`, et la réponse porte cet ID, `schema_version: 1`, `ok: true` et un objet `result`. Les ID ne servent qu’à corréler les réponses et ne remplacent jamais le jeton de la demande de ressource. Une opération en échec émet `ok: false` et une chaîne `error` et conserve la charge de travail. La CLI transmet les octets d’origine à `neverd_execution_command_json`, de sorte que seul le SDK gère l’admission et la distribution.

| `op` | Champs supplémentaires |
|---|---|
| `state`, `pause`, `resume`, `run`, `inspect`, `instances`, `modules`, `quit` | Aucun |
| `declare` | `binding` : un objet d’instance de module |
| `supply` | `supply` : le `token` conservé et le lot `bindings` |
| `invoke` | `invocation` : l’objet d’appel fini décrit plus bas |
| `read` | `address`, `size` |
| `write` | `address`, `bytes_hex` |
| `lookup` | `instance_id`, `symbol` |
| `module_add`, `module_revise` | `module` : la même entrée source que l’API C des modules |
| `module_debug` | `module_id`, `debug` : le descripteur explicite du fichier complémentaire |

Envoyez chaque commande dépendante après avoir reçu la réponse précédente :

```json
{"id":"run-1","op":"run"}
{"id":"inspect-1","op":"inspect"}
{"id":"call-1","op":"invoke","invocation":{"entry":"0x11000","abi":"win64","arguments":[{"value":40},{"value":2}]}}
{"id":"call-run-1","op":"run"}
{"id":"quit-1","op":"quit"}
```

Avec la configuration ci-dessus, la fonction scalaire Win64 brute additionne ses deux arguments et renvoie 42. À un événement `awaiting_resource`, ajoutez ou corrigez la source, envoyez `supply` avec le jeton exact de l’événement et des liaisons explicites, puis envoyez un nouveau `run`.

Un `run` s’exécute sur un worker pour que `state` et `pause` restent disponibles, ce qui signifie que les réponses peuvent arriver dans le désordre et doivent être appariées par ID. `quit` ou EOF demande une pause coopérative et libère les deux descripteurs, sans reprise ni nouvel essai implicites. Le code de sortie 0 indique une session de transport réussie ; lisez donc le résultat de l’invité dans `result.state`. Les erreurs de démarrage ou d’E/S donnent le code 1, et les erreurs de commande récupérables font sortir la session avec le code 2 à sa fin.

## Protocole JSON d’exécution partagé

Le codec C++ [`ExecutionRunJSON`](../../include/neverd/emulation/ExecutionRunJSON.h) de `NeverDEmulationWorkload` est la frontière de protocole commune de l’API C persistante et de la CLI, et `executionRunOptionsFromJSON` ne décode que les options de contrôle.

```json
{
  "limits": {
    "instructions": "200000000",
    "events": "1000000",
    "timeout_microseconds": "10000000"
  },
  "time_policy": "active_work",
  "instruction_quantum": 100000,
  "pause_stages": ["after-entry"],
  "memory_transfer_limit": 1048576,
  "enable_resource_pauses": true,
  "pause_unknown_addresses": true
}
```

La politique de temps est `active_work` ou `absolute_deadline`, et la décoder ne crée ni ne réinitialise de budget. `executionSupplyFromJSON` accepte exactement `token` et `bindings`, le jeton étant composé de `owner`, `version` et `sequence`. `guestInvocationFromJSON` exige une entrée explicite et une ABI scalaire, qui est `win64`, `linux_kernel_i386`, `linux_kernel_i386_cdecl` (tous les arguments sur la pile), `sysv_amd64` ou `aapcs64` : un `instance_id` vide sélectionne une adresse invitée absolue, une valeur non vide fait de `entry` une RVA, et les pointeurs de tampon utilisent `buffer` avec un `offset` facultatif. Toutes les entrées font au plus 2 Mio ; les champs inconnus ou en double, les nombres fractionnaires et le dépassement d’uint64 échouent explicitement, et les champs non signés acceptent des entiers JSON ou des chaînes décimales/`0x`. Les encodeurs renvoient `schema_version: 1` et écrivent chaque valeur uint64 sous forme de chaîne hexadécimale.

Pour le noyau i386, les adresses de l’invité et les emplacements des arguments occupent chacun 32 bits. Utilisez `{"u64":"0x1234567800000001"}` pour passer un entier de 64 bits et `"return_u64":true` dans l’objet d’appel pour réunir les deux mots du résultat. La limite de 64 mots inclut le registre éventuellement laissé libre pour placer les deux mots ensemble sur la pile.

## Charge de travail persistante et environnement

[`ExecutionRun`](../../include/neverd/emulation/ExecutionRun.h) conserve un CPU, un `ExecutionSession`, le budget, la table des instances de modules et un [`ExecutionEnvironment`](../../include/neverd/emulation/ExecutionEnvironment.h). L’environnement possède les objets d’OS canoniques et l’état de phase, et seul l’objet d’exécution exécute le CPU : un environnement ne doit donc ni remplacer les crochets, ni lancer une autre boucle CPU, ni accuser réception des arrêts de ressources. L’objet d’exécution valide l’inventaire des étapes et les `PauseStages` de l’appelant à la création, et un `StageBoundary` ne met en pause que s’il est sélectionné. Le cycle de vie synchrone est le suivant :

- `create` initialise une seule fois l’environnement et renvoie `Ready`.
- `run` exige `Ready` et renvoie un événement `Paused`, `AwaitingResource`, `Completed` ou `Failed`.
- `resume` fait passer `Paused` à `Ready`.
- `supply(token, bindings)` ou un `resolve` réussi fait passer `AwaitingResource` à `Ready` sans exécuter d’instruction invitée.
- `Completed` et `Failed` refusent la reprise, la fourniture et la modification de la mémoire invitée.

Une préparation de fichier en échec conserve l’action en attente et la demande, de sorte que corriger l’entrée ne répète aucun travail terminé. Une réparation réussie accuse réception de l’arrêt et reprend à `ResumePC`, une entrée ou un jeton invalide conserve la demande pour un nouvel essai, et les échecs irrécupérables comme les budgets épuisés terminent l’exécution. `state` et `requestPause` sont sûrs vis-à-vis des threads, et tout autre appel exige une sérialisation par l’appelant.

## Appels invités finis à une étape choisie

`ExecutionRun::invoke(GuestInvocationRequest)` démarre un appel pendant une pause à une étape choisie et renvoie `Ready` sans exécuter d’instruction ; `run`, la fourniture de ressources, la pause utilisateur et `resume` le font ensuite avancer. La requête fournit une `IntegerCallingConvention` explicite, une `Entry` invitée absolue ou un `InstanceID` plus une RVA, des arguments scalaires, des tampons bornés et des limites finies, et aucune adresse de fichier ni ABI n’est devinée. `planInvocation` de l’environnement fournit une pile de RAM privée, déjà mappée, et une frontière de retour exécutable, `beginInvocation` entre dans une trame imbriquée, et au retour réservé `finishInvocation` restaure la propriété. L’objet d’exécution renvoie alors `Paused` avec `InvocationComplete` et un `GuestInvocationResult` contenant le retour scalaire, les tampons et la comptabilité. Un échec après installation, un retour déséquilibré, une limite épuisée ou une faute terminale de l’invité terminent la charge de travail au lieu de restaurer un instantané CPU plus ancien.

## Vérification

Compilez avec `NEVERD_ENABLE_CPU_EMULATION=ON` et `NEVERD_ENABLE_DRIVER_EMULATION=OFF` pour exercer la frontière CPU indépendante. `NeverDModuleTests` et `NeverDModuleCAPITests` couvrent les ressources de fichiers et la frontière C pure, `NeverDExecutionRunTests`, `NeverDExecutionRunJSONTests` et `NeverDExecutionCAPITests` couvrent la reprise, les appels finis et l’admission JSON stricte, tandis que `NeverDExecutionCAPIDisabledTests` et `NeverDExecutionSDKDisabledTests` couvrent les builds désactivés. Ces vérifications n’établissent ni un environnement d’OS ni un runtime Ring3.
