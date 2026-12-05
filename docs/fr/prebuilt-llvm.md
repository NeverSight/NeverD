**Langues** : [English](../prebuilt-llvm.md) | [简体中文](../zh-CN/prebuilt-llvm.md) | [繁體中文](../zh-TW/prebuilt-llvm.md) | [日本語](../ja/prebuilt-llvm.md) | [한국어](../ko/prebuilt-llvm.md) | [Français](prebuilt-llvm.md) | [Deutsch](../de/prebuilt-llvm.md) | [Español](../es/prebuilt-llvm.md) | [Italiano](../it/prebuilt-llvm.md) | [Русский](../ru/prebuilt-llvm.md) | [العربية](../ar/prebuilt-llvm.md)

[← Index de la documentation](README.md)

# Paquets LLVM précompilés

> Cette page résume le [guide en anglais](../prebuilt-llvm.md). Elle conserve les options CMake, les ressources de publication, la vérification et les caches, les règles de révision et la commande de publication.

NeverD compile par défaut son fork de LLVM (`third_party/llvm-project`) à partir des sources, et la première configuration prend souvent 30 à 60 minutes. Un paquet précompilé évite cette étape. La [vue d’ensemble du projet](project.md) en donne la version courte.

## Utiliser un paquet

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DNEVERD_LLVM_PREBUILT=ON \
  -DNEVERD_LLVM_PREBUILT_TAG=neverd-llvm-v23.0.0-r26
cmake --build build
```

CMake choisit la ressource correspondant à l’hôte sur lequel il s’exécute :

| Hôte | Ressource de publication |
| --- | --- |
| macOS arm64 | `neverd-llvm-macos-arm64.tar.xz` |
| Linux x86_64 | `neverd-llvm-linux-x86_64.tar.xz` |
| Windows x64 | `neverd-llvm-windows-x64.zip` |

Le workflow manuel `CI` compile le sous-module LLVM à partir des sources ; passez `use_prebuilt_llvm` à `true` pour valider à la place les paquets publiés.

## Vérification et caches

- Chaque archive est vérifiée avant extraction : d’abord par rapport à l’empreinte figée dans `cmake/NeverDLLVMPrebuilt.cmake` ou, pour une étiquette que ces empreintes ne couvrent pas, par rapport à son fichier `.sha256` publié. Elle est ensuite extraite sous `~/.cache/neverd-llvm/<tag>/<arch>/`, ou dans le chemin défini par `NEVERD_LLVM_PREBUILT_CACHE_DIR`.
- Pour la version par défaut figée, le fichier `BUILDINFO.txt` du paquet doit en outre indiquer le commit exact du sous-module LLVM. Une archive périmée ou republiée échoue avant l’extraction.
- Les builds de publication utilisent ccache sous macOS et Linux, et sccache avec le backend de cache de GitHub Actions pour les builds Windows clang-cl. Les caches du compilateur n’accélèrent que les recompilations et ne sont jamais publiés comme ressources de publication.

## Révisions du paquet

- La valeur par défaut est `neverd-llvm-v23.0.0-r26`. Son étiquette Git, sa cible de publication, son commit source et ses trois empreintes d’archive forment une seule épingle de source révisée et immuable ; chaque révision a son propre répertoire de cache.
- Les répertoires de build qui gardent en cache l’ancienne étiquette de base, ou l’une des étiquettes de `neverd-llvm-v23.0.0-r1` à `neverd-llvm-v23.0.0-r25`, passent automatiquement à `r26`, sauf s’ils définissent aussi explicitement `NEVERD_LLVM_PREBUILT_SHA256`.

## Publier une nouvelle révision

Si le fork de LLVM change alors que LLVM annonce toujours `23.0.0`, publiez la révision suivante (`neverd-llvm-v23.0.0-r27`, puis `-r28`) plutôt que d’écraser une publication existante ou d’inventer la version `23.0.1` de LLVM :

```bash
gh workflow run neverd-release.yml \
  --repo NeverSight/llvm-project \
  --ref main \
  -f release_tag=neverd-llvm-v23.0.0-r27 \
  -f overwrite_existing_assets=false
```

Lorsque le workflow réussit, mettez à jour ensemble l’étiquette par défaut, le commit épinglé et les trois empreintes dans `cmake/NeverDLLVMPrebuilt.cmake`. `overwrite_existing_assets` n’existe que pour la récupération d’anciennes publications et reste désactivé dans le flux normal.

## Audit

Lancez manuellement le workflow `Prebuilt LLVM Audit` pour contrôler une révision. Il exécute `scripts/audit_prebuilt_llvm_release.py`, qui compare l’épingle de source avec la publication GitHub réelle et avec chaque fichier de somme de contrôle publié.
