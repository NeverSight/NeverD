**Idiomas**: [English](../prebuilt-llvm.md) | [简体中文](../zh-CN/prebuilt-llvm.md) | [繁體中文](../zh-TW/prebuilt-llvm.md) | [日本語](../ja/prebuilt-llvm.md) | [한국어](../ko/prebuilt-llvm.md) | [Français](../fr/prebuilt-llvm.md) | [Deutsch](../de/prebuilt-llvm.md) | [Español](prebuilt-llvm.md) | [Italiano](../it/prebuilt-llvm.md) | [Русский](../ru/prebuilt-llvm.md) | [العربية](../ar/prebuilt-llvm.md)

[← Índice de documentación](README.md)

# Paquetes de LLVM precompilados

> Esta página resume la [guía en inglés](../prebuilt-llvm.md). Conserva las opciones de CMake, los assets de release, la verificación y las cachés, las reglas de revisión y el comando de publicación.

NeverD compila por defecto su fork de LLVM (`third_party/llvm-project`) desde el código fuente, y la primera configuración suele tardar entre 30 y 60 minutos. Un paquete precompilado omite ese paso. La [descripción del proyecto](project.md) incluye la versión corta.

## Usar un paquete

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DNEVERD_LLVM_PREBUILT=ON \
  -DNEVERD_LLVM_PREBUILT_TAG=neverd-llvm-v23.0.0-r25
cmake --build build
```

CMake elige el asset correspondiente al host en el que se ejecuta:

| Host | Asset de release |
| --- | --- |
| macOS arm64 | `neverd-llvm-macos-arm64.tar.xz` |
| Linux x86_64 | `neverd-llvm-linux-x86_64.tar.xz` |
| Windows x64 | `neverd-llvm-windows-x64.zip` |

El workflow manual `CI` compila el submódulo de LLVM desde el código fuente; establece `use_prebuilt_llvm` en `true` para validar en su lugar los paquetes publicados.

## Verificación y cachés

- Cada archivo se verifica antes de extraerlo: contra el resumen fijado en `cmake/NeverDLLVMPrebuilt.cmake` o, para una etiqueta que esos valores no cubren, contra su archivo `.sha256` publicado. Después se extrae en `~/.cache/neverd-llvm/<tag>/<arch>/`, o en la ruta indicada por `NEVERD_LLVM_PREBUILT_CACHE_DIR`.
- Para el valor predeterminado fijado, el `BUILDINFO.txt` del paquete también debe nombrar el commit exacto del submódulo de LLVM. Un archivo obsoleto o republicado falla antes de la extracción.
- Los builds de release usan ccache en macOS y Linux, y sccache con el backend de caché de GitHub Actions en los builds de Windows con clang-cl. Las cachés del compilador solo aceleran las recompilaciones y nunca se publican como assets de release.

## Revisiones del paquete

- El valor predeterminado es `neverd-llvm-v23.0.0-r25`. Su etiqueta Git, el destino del release, el commit de código fuente y los tres resúmenes de archivo forman una única referencia fijada, con número de revisión e inmutable; cada revisión tiene su propio directorio de caché.
- Los directorios de build que guardan en caché la etiqueta base anterior, o cualquiera de `neverd-llvm-v23.0.0-r1` a `neverd-llvm-v23.0.0-r24`, pasan automáticamente a `r25`, salvo que también definan un `NEVERD_LLVM_PREBUILT_SHA256` explícito.

## Publicar una revisión nueva

Si el fork de LLVM cambia mientras LLVM sigue informando `23.0.0`, publica la siguiente revisión (`neverd-llvm-v23.0.0-r26` y después `-r27`) en lugar de sobrescribir un release o inventar la versión `23.0.1` de LLVM:

```bash
gh workflow run neverd-release.yml \
  --repo NeverSight/llvm-project \
  --ref main \
  -f release_tag=neverd-llvm-v23.0.0-r26 \
  -f overwrite_existing_assets=false
```

Cuando el workflow termine bien, actualiza juntos la etiqueta predeterminada, el commit fijado y los tres resúmenes en `cmake/NeverDLLVMPrebuilt.cmake`. `overwrite_existing_assets` solo existe para recuperar releases antiguos y se deja desactivado en el flujo normal.

## Auditoría

Ejecuta manualmente el workflow `Prebuilt LLVM Audit` para comprobar una revisión. Lanza `scripts/audit_prebuilt_llvm_release.py`, que compara la referencia fijada con el release real de GitHub y con cada archivo de suma de verificación publicado.
