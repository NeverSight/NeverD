**Langues** : [English](../lua-recovery.md) | [简体中文](../zh-CN/lua-recovery.md) | [繁體中文](../zh-TW/lua-recovery.md) | [日本語](../ja/lua-recovery.md) | [한국어](../ko/lua-recovery.md) | [Français](lua-recovery.md) | [Deutsch](../de/lua-recovery.md) | [Español](../es/lua-recovery.md) | [Italiano](../it/lua-recovery.md) | [Русский](../ru/lua-recovery.md) | [العربية](../ar/lua-recovery.md)

[← Index de la documentation](README.md)

# Reconstruction de source Lua

Déposez le fichier dans [l’atelier](gui.md) pour lire côte à côte le code source et les instructions d’origine.

> Cette page résume le [guide anglais](../lua-recovery.md). Elle conserve les commandes, le tableau des versions et des profils, les états de résultat, les limites de sécurité et les commandes de vérification ; les détails de disposition et d’émission propres à chaque version restent dans le guide anglais.

Exécutez `neverd lua` ou choisissez **Palette de commandes → Reconstruire le code source Lua…**. Les deux utilisent le même lecteur C++ hors ligne, et l’atelier de bureau envoie la requête à son worker d’analyse. Choisissez **Luau officiel** pour un artefact issu d’un compilateur standard, ou **Luau officiel 0.659** pour exiger les versions de bytecode et de types de cette version. Le bytecode Luau ne comporte aucune signature d’identification : un nom de fichier seul ne permet donc pas de déterminer son encodage des opcodes.

```sh
neverd lua sample.luac
neverd lua sample.luac --json -o inventory.json
neverd lua sample.luac --prototype=1 -o function.lua
neverd lua game.luauc --profile=luau-0.659
```

La vue source par défaut sélectionne le prototype d’entrée. Le rapport JSON liste les identifiants de prototype (numérotés à partir de zéro), le code, les diagnostics et les informations de navigation. Dans l’atelier, sélectionnez un prototype et une ligne de bytecode pour atteindre la ligne de source correspondante ; **Éléments probants** affiche l’en-tête, les métadonnées de débogage et le SHA-256 de l’entrée. La copie et l’export du source portent sur le prototype sélectionné, l’export du rapport inclut tous les prototypes, et un export vers un fichier en crée toujours un nouveau. Ctrl+C dans la CLI et **Annuler** dans la boîte de dialogue demandent l’arrêt ; fermer la boîte de dialogue libère son worker.

## Couverture par version

| Entrée ou profil choisi | Identification | Validé avec |
| --- | --- | --- |
| UTF-8 `.lua`, `.luau` | Extension et contrôle du texte | Extraction, copie/export et parité entre CLI et GUI |
| PUC Lua 1.0, 1.1, 2.1, 2.2 | Entrée source ; ces versions sont antérieures au compilateur binaire externe | Extraction UTF-8 |
| PUC Lua 2.4 | Signature et version disque 0x23 | 2.4, y compris un générateur 32 bits d’origine |
| PUC Lua 2.5 et 3.0 | Version disque 0x25 partagée | 2.5 et 3.0 |
| PUC Lua 3.1 et 3.2 | Versions disque distinctes 0x31 et 0x32 | 3.1 et 3.2.2 |
| PUC Lua 4.0 | Signature, version 0x40 et sonde numérique | 4.0.1 |
| PUC Lua 5.0 | Signature, version 0x50, disposition des instructions et sonde numérique | 5.0.3 |
| PUC Lua 5.1 | Signature, version 0x51, en-tête d’ABI | 5.1.5 |
| PUC Lua 5.2 | Signature, version 0x52, en-tête d’ABI et queue | 5.2.4 |
| PUC Lua 5.3 | Signature, version 0x53 et sondes numériques | 5.3.6 |
| PUC Lua 5.4 | Signature, version 0x54 et sondes numériques | 5.4.8 |
| PUC Lua 5.5 | Signature, version 0x55 et quatre sondes de représentation | 5.5.0 |
| LuaJIT 1.0 et 1.1 | Profils d’exécution explicites et en-tête Lua 5.1 partagé | 1.0.3 et 1.1.8 |
| LuaJIT 2.0 | ESC-LJ, dump v1 | Révision `d7b8df8edd962bd5acb800c86be5ad88d407bd37` |
| LuaJIT 2.1 | ESC-LJ, dump v2 et indicateurs de compatibilité | Les deux dispositions de trame du dump à la révision `3bfb8fa4ab970b36d42d108ead04e92341c49998` |
| Luau officiel 0.659 | Profil explicite, bytecode 6, version de types 3 | Compilateur `f8a1e0129dce62c8c07ed5828781438e74452671`, `-O0`, y compris les métadonnées de types `-t1` |
| Luau officiel | Profil explicite, versions sérialisées 1 à 14, versions de types 1 à 3 lorsqu’elles sont présentes | Sortie du compilateur du projet pour chaque version sérialisée et pour les trois encodages de types |
| Autres révisions, encodages ou intégrations | Conserve les indices de version et de profil disponibles ; les dispositions non prises en charge s’arrêtent à leur limite | Non validé |

- Sélectionnez `luajit-1.0` pour un générateur LuaJIT 1.0 connu : son en-tête Lua 5.1 alpha correspond à la signature de fichier ultérieure, mais la disposition de ses prototypes diffère. Le profil `luajit-1.1` enregistre un runtime fourni par l’appelant pour le format 5.1 stable. La détection automatique indique la famille de format sérialisé et essaie l’ordre des enregistrements alpha lorsque la disposition stable échoue ; les deux essais se partagent le budget du travail.
- Les fixtures PUC utilisent des `int` C de 32 bits, des nombres binary64 et des mots d’instruction petit-boutiens. Le lecteur suit l’ordre des octets de l’en-tête et le `size_t` sérialisé de 4 ou 8 octets ; un `lua_Number` entier, des numéros de format de bloc non standard et d’autres représentations numériques donnent un résultat « non pris en charge ».
- La révision du générateur et la configuration GC64 d’un dump LuaJIT ne peuvent pas être déduites de ses octets. Le profil Luau couvre les formats sérialisés stables des étiquettes amont jusqu’à la 0.748 ; le bytecode de classe expérimental 100 et les encodeurs d’opcodes personnalisés exigent leur propre disposition.

## Lire le résultat

- `language-recovery-v1` enregistre le SHA-256 de l’entrée, le profil choisi, les indices de l’en-tête, le prototype racine et l’inventaire des fonctions. Les décalages d’instruction sont des décalages d’octets dans le fichier, les PC comptent des mots sérialisés et les numéros de ligne de source commencent à un. Les noms de débogage et les numéros de ligne d’origine restent distincts des noms générés de registres et d’upvalues.
- Le résultat d’ensemble et chaque fonction ont un état explicite. Un texte brut produit `extracted_source`, et un corps entièrement exprimé produit `reconstructed_source`. Une instruction non résolue, une fenêtre de résultats ouverte, une durée de vie de capture ou une branche non résolue produit `partial_reconstruction` et un diagnostic pour ce prototype, tandis que les fonctions sœurs terminées et les preuves du bytecode restent consultables.
- Les enregistrements mal formés, les profils inconnus, les échecs d’E/S, l’épuisement du budget et l’annulation ont chacun un résultat distinct. La CLI se termine avec un code non nul lorsque la reconstruction est incomplète et peut quand même exporter les preuves avec `--json`.
- Les analyseurs lisent des octets immuables sans invoquer de chargeur Lua, de VM ni de plugin. Une requête admet au plus 512 Kio d’entrée, 8 192 mots d’instruction et 32 768 éléments d’inventaire et de décodage ; l’expansion du texte et l’imbrication ont chacune leur limite. Aucun identifiant d’origine ni version du générateur n’est déduit de données dont les informations de débogage ont été retirées.

## Vérification

- Les sources propres et le manifeste du compilateur de `unittests/lua/fixtures` couvrent les artefacts avec ou sans informations de débogage, le flux de contrôle, les varargs, les sous-types entiers, l’ordre des métaméthodes et la finalisation. Le script de qualification comportementale compile les entrées propres, vérifie les empreintes d’octets enregistrées et exécute le **texte source** d’origine et le texte reconstruit avec l’interpréteur correspondant. Le bytecode soumis n’est jamais exécuté.
- Le manifeste des versions enregistre le compilateur, les options, l’empreinte de l’entrée et des observations indépendantes des instructions. Pour reproduire une entrée, exécutez `python3 unittests/lua/qualify_releases.py ID --cli PATH --compiler PATH --runtime PATH`.
- `unittests/lua/LuaRecoveryTests.cpp` couvre les opérandes endommagés, les mots auxiliaires manquants, chaque préfixe tronqué de blocs représentatifs et l’annulation. `tools/neverd-gui/tests/LuaRecoveryDialogTests.cpp` compare les exports réels de la CLI et du bureau.

```sh
python3 scripts/build.py build-release --target NeverDLuaRecoveryTests neverd-gui-lua-tests --parallel 4
ctest --test-dir build-release -R 'LuaRecovery' --output-on-failure
python3 unittests/lua/qualify.py --tools /path/to/fixture-toolchains --neverd build-release/bin/neverd
```

Parmi les références du format sérialisé figurent les [versions de PUC Lua](https://www.lua.org/versions.html), les [définitions du dump de LuaJIT](https://github.com/LuaJIT/LuaJIT/blob/3bfb8fa4ab970b36d42d108ead04e92341c49998/src/lj_bcdump.h) et les [définitions du bytecode de Luau 0.659](https://github.com/luau-lang/luau/blob/f8a1e0129dce62c8c07ed5828781438e74452671/Common/include/Luau/Bytecode.h).
