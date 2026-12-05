**Sprachen**: [English](../prebuilt-llvm.md) | [简体中文](../zh-CN/prebuilt-llvm.md) | [繁體中文](../zh-TW/prebuilt-llvm.md) | [日本語](../ja/prebuilt-llvm.md) | [한국어](../ko/prebuilt-llvm.md) | [Français](../fr/prebuilt-llvm.md) | [Deutsch](prebuilt-llvm.md) | [Español](../es/prebuilt-llvm.md) | [Italiano](../it/prebuilt-llvm.md) | [Русский](../ru/prebuilt-llvm.md) | [العربية](../ar/prebuilt-llvm.md)

[← Dokumentationsindex](README.md)

# Vorkompilierte LLVM-Pakete

> Diese Seite fasst den [englischen Leitfaden](../prebuilt-llvm.md) zusammen. Sie behält die CMake-Optionen, die Release-Assets, Prüfung und Caches, die Revisionsregeln und den Veröffentlichungsbefehl bei.

NeverD baut seinen LLVM-Fork (`third_party/llvm-project`) standardmäßig aus dem Quelltext, und die erste Konfiguration dauert oft 30–60 Minuten. Ein vorkompiliertes Paket überspringt diesen Schritt. Die Kurzfassung steht in der [Projektübersicht](project.md).

## Ein Paket verwenden

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DNEVERD_LLVM_PREBUILT=ON \
  -DNEVERD_LLVM_PREBUILT_TAG=neverd-llvm-v23.0.0-r26
cmake --build build
```

CMake wählt das Asset für den Host, auf dem es läuft:

| Host | Release-Asset |
| --- | --- |
| macOS arm64 | `neverd-llvm-macos-arm64.tar.xz` |
| Linux x86_64 | `neverd-llvm-linux-x86_64.tar.xz` |
| Windows x64 | `neverd-llvm-windows-x64.zip` |

Der manuelle `CI`-Workflow baut das LLVM-Submodul aus dem Quelltext; setzen Sie `use_prebuilt_llvm` auf `true`, um stattdessen die veröffentlichten Pakete zu validieren.

## Prüfung und Caches

- Jedes Archiv wird vor dem Entpacken gegen den in `cmake/NeverDLLVMPrebuilt.cmake` festgeschriebenen Digest geprüft, bei einem Tag, den diese Festschreibungen nicht abdecken, gegen die veröffentlichte `.sha256`-Datei. Danach wird es unter `~/.cache/neverd-llvm/<tag>/<arch>/` oder in dem durch `NEVERD_LLVM_PREBUILT_CACHE_DIR` gesetzten Pfad entpackt.
- Beim festgeschriebenen Standard muss außerdem die `BUILDINFO.txt` im Paket den genauen Commit des LLVM-Submoduls nennen. Ein veraltetes oder neu veröffentlichtes Archiv scheitert vor dem Entpacken.
- Release-Builds nutzen unter macOS und Linux ccache, Windows-clang-cl-Builds sccache mit dem Cache-Backend von GitHub Actions. Compiler-Caches beschleunigen nur Neubuilds und werden nie als Release-Assets veröffentlicht.

## Paketrevisionen

- Standard ist `neverd-llvm-v23.0.0-r26`. Sein Git-Tag, das Release-Ziel, der Quell-Commit und die drei Archiv-Digests bilden einen einzigen unveränderlichen Quell-Pin mit Revisionsnummer; jede Revision hat ein eigenes Cache-Verzeichnis.
- Build-Verzeichnisse, die noch den alten Basis-Tag oder einen der Tags von `neverd-llvm-v23.0.0-r1` bis `neverd-llvm-v23.0.0-r25` zwischenspeichern, wechseln automatisch zu `r26`, sofern sie nicht zusätzlich ein explizites `NEVERD_LLVM_PREBUILT_SHA256` setzen.

## Eine neue Revision veröffentlichen

Ändert sich der LLVM-Fork, während LLVM weiterhin `23.0.0` meldet, veröffentlichen Sie die nächste Revision (`neverd-llvm-v23.0.0-r27`, danach `-r28`), statt ein bestehendes Release zu überschreiben oder die LLVM-Version `23.0.1` zu erfinden:

```bash
gh workflow run neverd-release.yml \
  --repo NeverSight/llvm-project \
  --ref main \
  -f release_tag=neverd-llvm-v23.0.0-r27 \
  -f overwrite_existing_assets=false
```

Nach erfolgreichem Workflow aktualisieren Sie den Standard-Tag, den festgeschriebenen Commit und alle drei Digests in `cmake/NeverDLLVMPrebuilt.cmake` gemeinsam. `overwrite_existing_assets` dient nur der Wiederherstellung älterer Releases und bleibt im Normalfall aus.

## Audit

Führen Sie den Workflow `Prebuilt LLVM Audit` manuell aus, um eine Revision zu prüfen. Er startet `scripts/audit_prebuilt_llvm_release.py` und vergleicht den Quell-Pin mit dem aktuellen GitHub-Release und jeder veröffentlichten Prüfsummendatei.
