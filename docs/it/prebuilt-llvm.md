**Lingue**: [English](../prebuilt-llvm.md) | [简体中文](../zh-CN/prebuilt-llvm.md) | [繁體中文](../zh-TW/prebuilt-llvm.md) | [日本語](../ja/prebuilt-llvm.md) | [한국어](../ko/prebuilt-llvm.md) | [Français](../fr/prebuilt-llvm.md) | [Deutsch](../de/prebuilt-llvm.md) | [Español](../es/prebuilt-llvm.md) | [Italiano](prebuilt-llvm.md) | [Русский](../ru/prebuilt-llvm.md) | [العربية](../ar/prebuilt-llvm.md)

[← Indice della documentazione](README.md)

# Pacchetti LLVM precompilati

> Questa pagina riassume la [guida in inglese](../prebuilt-llvm.md). Conserva le opzioni di CMake, gli asset di release, la verifica e le cache, le regole di revisione e il comando di pubblicazione.

NeverD compila per impostazione predefinita il proprio fork di LLVM (`third_party/llvm-project`) dai sorgenti, e la prima configurazione richiede spesso 30–60 minuti. Un pacchetto precompilato salta questo passaggio. La versione breve è nella [panoramica del progetto](project.md).

## Usare un pacchetto

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DNEVERD_LLVM_PREBUILT=ON \
  -DNEVERD_LLVM_PREBUILT_TAG=neverd-llvm-v23.0.0-r26
cmake --build build
```

CMake sceglie l’asset adatto all’host su cui viene eseguito:

| Host | Asset di release |
| --- | --- |
| macOS arm64 | `neverd-llvm-macos-arm64.tar.xz` |
| Linux x86_64 | `neverd-llvm-linux-x86_64.tar.xz` |
| Windows x64 | `neverd-llvm-windows-x64.zip` |

Il workflow manuale `CI` compila dai sorgenti il sottomodulo LLVM; imposta `use_prebuilt_llvm` su `true` per convalidare invece i pacchetti pubblicati.

## Verifica e cache

- Ogni archivio viene verificato prima dell’estrazione rispetto al digest fissato in `cmake/NeverDLLVMPrebuilt.cmake` oppure, per un tag che quei valori non coprono, rispetto al file `.sha256` pubblicato. Viene poi estratto in `~/.cache/neverd-llvm/<tag>/<arch>/` o nel percorso impostato da `NEVERD_LLVM_PREBUILT_CACHE_DIR`.
- Per il valore predefinito fissato, anche il `BUILDINFO.txt` del pacchetto deve indicare l’esatto commit del sottomodulo LLVM. Un archivio obsoleto o ripubblicato fallisce prima dell’estrazione.
- Le build di release usano ccache su macOS e Linux, e sccache con il backend di cache di GitHub Actions per le build Windows con clang-cl. Le cache del compilatore velocizzano soltanto le ricompilazioni e non vengono mai pubblicate come asset di release.

## Revisioni del pacchetto

- Il valore predefinito è `neverd-llvm-v23.0.0-r26`. Il suo tag Git, la destinazione della release, il commit dei sorgenti e i tre digest degli archivi formano un unico pin dei sorgenti, con revisione e immutabile; ogni revisione ha una propria directory di cache.
- Le directory di build che hanno in cache il vecchio tag di base, o uno qualsiasi da `neverd-llvm-v23.0.0-r1` a `neverd-llvm-v23.0.0-r25`, passano automaticamente a `r26`, a meno che non impostino anche un `NEVERD_LLVM_PREBUILT_SHA256` esplicito.

## Pubblicare una nuova revisione

Se il fork di LLVM cambia mentre LLVM riporta ancora `23.0.0`, pubblica la revisione successiva (`neverd-llvm-v23.0.0-r27`, poi `-r28`) invece di sovrascrivere una release o inventare la versione `23.0.1` di LLVM:

```bash
gh workflow run neverd-release.yml \
  --repo NeverSight/llvm-project \
  --ref main \
  -f release_tag=neverd-llvm-v23.0.0-r27 \
  -f overwrite_existing_assets=false
```

Quando il workflow termina con successo, aggiorna insieme il tag predefinito, il commit fissato e tutti e tre i digest in `cmake/NeverDLLVMPrebuilt.cmake`. `overwrite_existing_assets` esiste solo per il ripristino di release legacy e nel flusso normale resta disattivato.

## Audit

Esegui manualmente il workflow `Prebuilt LLVM Audit` per controllare una revisione. Lancia `scripts/audit_prebuilt_llvm_release.py`, che confronta il pin dei sorgenti con la release GitHub reale e con ogni checksum sidecar pubblicato.
