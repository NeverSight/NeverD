**Langues** : [English](../analysis-sections.md) | [简体中文](../zh-CN/analysis-sections.md) | [繁體中文](../zh-TW/analysis-sections.md) | [日本語](../ja/analysis-sections.md) | [한국어](../ko/analysis-sections.md) | [Français](analysis-sections.md) | [Deutsch](../de/analysis-sections.md) | [Español](../es/analysis-sections.md) | [Italiano](../it/analysis-sections.md) | [Русский](../ru/analysis-sections.md) | [العربية](../ar/analysis-sections.md)

[← Index de la documentation](README.md)

# Ajouter du code ou des données à l’image d’analyse active

> Cette page résume le [guide en anglais](../analysis-sections.md). Elle conserve le modèle, le parcours dans l’atelier, l’ABI C avec son exemple, les limites, les opérations du worker, la CLI et les commandes de vérification ; le compte rendu de la régression du listing et les détails fins des caches et de la persistance restent dans le guide en anglais.

Les sections d’analyse mappent des octets fournis par l’appelant dans une image native chargée. Elles réutilisent les segments, sections et symboles de `BinaryImage`, puis le décodeur existant, l’analyse de fonctions et le pipeline LowIR → MedIR → HighIR → HighC ; les imports, symboles et globales d’origine restent donc dans la même image. Aucune conversion en LLVM IR ni aucun nouveau décompilateur n’intervient.

Il s’agit d’une opération sur la base d’analyse : elle ne réécrit pas les en-têtes PE/ELF/Mach-O, ne modifie pas les fonctions d’origine, ne relogue pas le code machine fourni et n’exporte pas de binaire modifié exécutable. Le producteur doit encoder ses octets pour l’adresse virtuelle demandée, y compris les références relatives au PC ; `source_address` consigne une provenance déclarée, pas une équivalence avec la fonction source.

## Atelier

Ouvrez un binaire natif et choisissez **Édition → Ajouter une section d’analyse…**. Sélectionnez un fichier binaire brut, saisissez une adresse virtuelle hexadécimale inutilisée, un nom de section et des permissions (`r`, `rw`, `rx` ou `rwx`), puis déclarez éventuellement une fonction couvrant ces octets. En cas de succès, l’atelier s’y positionne, et les vues habituelles (liste des fonctions, désassemblage, CFG et pseudo-code F5) fonctionnent. Si la validation échoue, la boîte de dialogue reste ouverte avec le diagnostic du moteur ; les anciens moteurs désactivent l’action, et les projets en lecture seule ne peuvent ni ajouter ni supprimer de section.

**Enregistrer** écrit les octets et les déclarations dans `<input>.neverd/analysis-sections.json`, lié au SHA-256 de l’entrée d’origine, et **Fichier → Empaqueter la base de données** inclut ce fichier annexe dans le `.nddb`. L’ouverture de l’entrée ou du projet restaure les sections enregistrées ; un hachage étranger ou une section mal formée fait échouer l’ouverture sans remplacer la session active. Les octets de l’entrée restent inchangés, et **Recharger le fichier d’entrée** abandonne les ajouts non enregistrés.

## ABI C publique

Les déclarations se trouvent dans `include/neverd/sdk/NeverDCAPISession.h`, inclus par `NeverDCAPI.h` :

```c
int neverd_analysis_section_add(neverd_session_t session,
                               const char *description_json,
                               const unsigned char *data, size_t data_size);
int neverd_analysis_section_remove(neverd_session_t session, const char *name);
const char *neverd_analysis_sections_json(neverd_session_t session,
                                        int include_data);
int neverd_analysis_sections_import_json(neverd_session_t session,
                                        const char *state_json);
```

L’ajout et la suppression renvoient **1 en cas de succès, 0 en cas d’échec** ; lisez `neverd_last_error()` après un échec et libérez les chaînes renvoyées avec `neverd_free_string()`. Le pointeur d’octets n’est emprunté que pendant l’appel, et les appels sur une même session doivent être sérialisés comme les autres modifications d’image. Un seul ajout déclare de façon atomique une section et un nombre quelconque de fonctions qu’elle contient. Exemple pour une session x64 déjà chargée :

```cpp
const unsigned char Code[] = {
    0xB8, 0x07, 0, 0, 0, 0xC3, // mov eax, 7; ret
    0xB8, 0x1F, 0, 0, 0, 0xC3  // mov eax, 31; ret
};
const char *Description = R"({
  "schema": "neverd.analysis-section.v1",
  "name": ".recovered",
  "address": "0x140100000",
  "permissions": "rx",
  "functions": [
    {"name": "restored_first", "offset": "0x0", "size": 6,
     "source_address": "0x140001000"},
    {"name": "restored_second", "offset": "0x6", "size": 6}
  ]
})";
if (neverd_analysis_section_add(Session, Description, Code, sizeof(Code))) {
  const char *C = neverd_decompile(Session, 0x140100000);
  // Display/use C, then release it. Normal disassembly and CFG APIs also work.
  neverd_free_string(C);
}
```

Choisissez des adresses inutilisées par l’image réelle, et omettez `functions` pour une section de données. Les tailles sont des nombres d’octets positifs, tandis que les adresses, décalages et adresses sources sont des **chaînes hexadécimales** qui préservent les valeurs 64 bits à travers JSON. Les étendues de fonction doivent tenir dans les données fournies et ne pas chevaucher d’autres déclarations.

La requête renvoie `schema: "neverd.analysis-sections.v1"` et un tableau `sections` ; chaque section gagne `size`, et un `include_data` non nul ajoute `data_hex` et un `sample_sha256` racine. Retirez `size` et `data_hex` avant de passer une description exportée à l’ajout, et transmettez séparément les octets décodés. `neverd_analysis_sections_import_json()` valide l’export complet et son SHA-256 source, puis remplace de façon atomique les sections actives ; une section ultérieure mal formée laisse l’image vivante inchangée. L’ABI C ne lit ni n’écrit jamais de fichier annexe : la persistance est donc explicite à la frontière de l’appelant ou du worker.

## Validation et limites

La validation couvre les collisions de nom et d’étendue avec les segments et sections mappés, le dépassement d’adresse et la largeur de la cible, les chaînes de permissions, les conflits de symboles, les étendues de fonction et une première instruction décodable ; les entrées AArch64 exigent un alignement sur quatre octets. Les architectures prises en charge sont **x86, x64 et AArch64** ; les autres échouent explicitement. Une fonction qui passe la validation peut encore rencontrer ensuite une sémantique non prise en charge, que l’analyse normale signale par ses erreurs existantes.

Chaque session autorise au plus 128 ajouts, 64 Mio d’octets matérialisés et 4096 fonctions déclarées, sans remplissage implicite par des zéros ni décalage dans le fichier d’origine. La suppression est limitée aux sections créées par cette API. La requête de sections signale `materialized_sz` pour ces octets, indépendamment de `file_sz: 0`, ce qui permet aux consommateurs du listing de distinguer le code ou les données ajoutés du stockage non initialisé. Une modification réussie invalide les caches du pipeline, de la découverte, des chaînes et de la recherche, et une validation échouée ne publie aucun changement d’image. Un fichier PDB, DWARF ou MAP en conflit avec une section est refusé et laisse la session inchangée.

## Intégration du worker et de la GUI

Le worker expose trois opérations :

| Opération | Charge utile | Résultat |
| --- | --- | --- |
| `analysis_sections` | `{}` | Descriptions de sections versionnées, sans octets |
| `analysis_section_add` | Description plus exactement l’un de `path` ou `data_hex` | Métadonnées mises à jour |
| `analysis_section_remove` | `{"name":".recovered"}` | Métadonnées mises à jour |

`path` est un chemin UTF-8 vers les octets bruts, jusqu’à la limite de la session et hors IPC, tandis que l’hexadécimal en ligne reste soumis à la limite existante de 8 Mio par trame. Les fonctions groupées utilisent le même tableau `functions` que l’ABI C. L’ajout et la suppression exigent une session en écriture et publient une révision ; un rejet préserve la révision. `metadata.analysis_sections_supported` indique la prise en charge par le moteur, de sorte que les anciens moteurs conservent leurs opérations de navigation. Les appelants côté GUI utilisent `Session::addAnalysisSection()` et `Session::removeAnalysisSection()`.

Les instantanés d’analyse en arrière-plan transportent les ajouts actifs, y compris le code non enregistré, vers le worker d’analyse en lecture seule, en hexadécimal dans une seule trame du worker ; les ajouts trop grands pour la trame font échouer l’analyse en arrière-plan avec `budget_exceeded` avant l’encodage du moindre octet.

## CLI

La CLI autonome utilise la même bibliothèque et le même fichier annexe que l’atelier :

```powershell
neverd analysis-sections original.sys --json
neverd analysis-sections original.sys --add section.json --data restored.bin --json

# Each process restores saved sections before resolving names or addresses.
neverd sections original.sys --json
neverd funcs original.sys --json
neverd disasm original.sys --func restored_first --json
neverd decompile original.sys --func restored_first
neverd cfg original.sys --func restored_first --json

neverd analysis-sections original.sys --remove .recovered --json
```

`section.json` est la description `neverd.analysis-section.v1` montrée plus haut. Sans option de modification, la commande liste les ajouts ; l’ajout exige à la fois une description et un fichier d’octets bruts, et l’ajout et la suppression s’excluent mutuellement. Une modification réussie publie de façon atomique le fichier annexe de l’entrée, et une modification échouée laisse l’état enregistré intact.

La CLI acquiert le verrou d’écriture du projet **avant** de restaurer l’état enregistré : elle refuse donc la modification tant qu’une GUI ou un worker détient ce bail ; les commandes de lecture n’en ont pas besoin. Un `.nddb` existant reste son propre instantané enregistré, et cette commande ne le crée ni ne le modifie.

## Vérification

`NeverDWorkerAnalysisSections` exerce la vraie bibliothèque partagée directement et via l’IPC, `NeverDGuiAnalysisSections` pilote la boîte de dialogue d’ajout de section de production face au vrai worker, et `NeverDAnalysisSectionsCLI` lance de vrais sous-processus d’ajout, de listage et de suppression sur PE32, PE64 et ELF pour x64 et AArch64.

```sh
python scripts/build.py build --target neverd-worker neverd-gui-analysis-section-tests
ctest --test-dir build -R 'NeverD(WorkerAnalysisSections|GuiAnalysisSections|GuiUnits|GuiQueries)$' --output-on-failure

python scripts/build.py build --target neverd neverd-worker
ctest --test-dir build -R '^NeverDAnalysisSectionsCLI$' --output-on-failure
```
