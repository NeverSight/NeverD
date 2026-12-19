**Idiomas**: [English](../object-inspector.md) | [简体中文](../zh-CN/object-inspector.md) | [繁體中文](../zh-TW/object-inspector.md) | [日本語](../ja/object-inspector.md) | [한국어](../ko/object-inspector.md) | [Français](../fr/object-inspector.md) | [Deutsch](../de/object-inspector.md) | [Español](object-inspector.md) | [Italiano](../it/object-inspector.md) | [Русский](../ru/object-inspector.md) | [العربية](../ar/object-inspector.md)

[← Índice de documentación](README.md)

# Inspector de objetos

> Esta guía cubre la inspección y la edición controlada. La matriz detallada, las especificaciones y las mediciones completas se encuentran en la [guía en inglés](../object-inspector.md).

El inspector de objetos lee la estructura almacenada de un artefacto local antes del análisis del programa. La CLI, la API C versión 1 y el entorno Qt comparten las consultas, los identificadores de campo, las coordenadas, los diagnósticos y los planes de edición. (`neverd_object_inspector_json_v1`)

## Inspeccionar un artefacto

```sh
neverd objdump program.exe --headers --sections --table=directories
neverd objdump universal --slice=1 --table=load_commands --json
neverd objdump library.a --member=0 --headers --json
neverd objdump program.elf --symbols --filter=entry --limit=50 --offset=0 --json
neverd objdump image.bin --raw-arch=x86_64 --raw-map=0x10000:0:0x1000 --segments
neverd objdump contract.json --input-kind=evm --profile=compiler-json --table=regions
neverd objdump weights.gguf --table=tensors --limit=20 --json
neverd objdump --capabilities
```

El resumen enumera las tablas disponibles. Usa `--section` o `--segment` para acotar la estructura, `--range=KIND:START:SIZE` para buscar rangos de almacenamiento o destino y `--bytes=START:SIZE` para leer bytes físicos acotados. JSON usa cadenas hexadecimales para conservar toda la precisión de las coordenadas.

Selecciona **Archivo → Inspeccionar archivo objeto…** o **Ver → Abrir subvistas → Inspector de objetos**. Filtra las tablas, escribe un filtro de campos y pulsa Intro, o haz clic en un encabezado para ordenar. Si coinciden los nombres sin distinguir mayúsculas de minúsculas o los valores numéricos son iguales, el desempate sigue el orden lexicográfico ascendente de los identificadores de campo, incluso si el orden principal es descendente. **Bytes del campo (hex)** muestra la codificación y **Bytes de destino (hex)** los datos del archivo referenciados. **Desensamblado** requiere una ubicación de instrucción asociada de forma inequívoca a la entrada cargada.

Al aplicar un filtro de campos, el inspector borra las filas y los detalles anteriores. Si aplicas otro filtro antes de que termine la búsqueda, solo verás los resultados del último. El panel de detalles muestra el primer campo que coincide y queda vacío si no hay coincidencias.

| Ubicación | Significado |
| --- | --- |
| Archivo | Bytes físicos de la entrada o del miembro identificado y almacenado por separado |
| Corte, miembro | Desplazamiento relativo al elemento seleccionado dentro del contenedor |
| Decodificado | Desplazamiento dentro del miembro decodificado o la representación de origen |
| RVA, VA, VM | Dirección relativa al PE, dirección virtual o dirección virtual propia del perfil |
| PC | Coordenada de instrucción en la región de bytecode seleccionada |

Un rango ELF rellenado con ceros tiene ubicación virtual. La codificación de la entrada de certificados PE y el certificado tienen rangos físicos separados. Un miembro comprimido puede tener un rango físico de almacenamiento y desplazamientos decodificados para sus campos. El mismo desplazamiento en dos cortes Mach-O identifica posiciones físicas diferentes.

## Planes de edición y exportación

```sh
neverd objedit sample.o --new-plan > changes.json
neverd objedit sample.o --plan changes.json
neverd objedit sample.o --plan changes.json --apply -o sample.edited.o
neverd objdump library.a --member=0 --extract -o member.o --json
```

Un plan versión 1 vincula el SHA-256 original y el perfil, además del corte, contrato EVM o bifurcación seleccionados. Una operación de anchura fija incluye `field` y los valores hexadecimales `old_bytes` y `new_bytes`. `mapped_bytes` aporta `va` y usa las comprobaciones de asignación y reubicación de la superposición de bytes existente.

En Qt se prepara un campo válido y se pueden deshacer o rehacer las operaciones preparadas. Al importar un plan hay que volver a previsualizarlo antes de exportar a una ruta nueva. El exportador vuelve a leer la salida temporal y conserva el original. `changes` incluye los bytes exactos modificados y la suma de comprobación PE no nula que se recalcule. Un plan vacío que conserva los bytes incluye relleno y datos finales.

La edición nativa estructurada se aplica a los metadatos no firmados de PE y Mach-O validados, a la sección de metadatos COFF que puede descartar el enlazador y a las notas ELF no asignadas. Al exportar una nota SBF v0 se comparan la imagen VM heredada, la entrada, las funciones y las reubicaciones. Las anotaciones locales EVM acotadas conservan el bytecode de creación y ejecución y el estado del compromiso.

Un GGUF individual usa `gguf_reconstruction` de forma explícita con `keep`, `remove` o `replace`. La auditoría registra desplazamientos anteriores y nuevos, relleno y rangos sin referencias. La exportación verifica metadatos y huellas del contenido de cada tensor. La lista habitual lee metadatos. JavaScript reutiliza la verificación de reescritura sin conexión y exporta a un directorio nuevo.

## Compatibilidad y límites

`neverd objdump --capabilities` muestra inspección, extracción, previsualización y escritura por familia de entrada, contenedor, perfil, arquitectura y tipo de archivo. El perfil determina el alcance de la escritura estructurada. Los artefactos nativos firmados, GGUF dividido y SBF v1–v4 son de solo lectura para las modificaciones estructuradas.

La entrada en bruto requiere un mapa explícito. Un archivo debe tener un miembro integrado seleccionable sin ambigüedad y los archivos thin enumeran referencias externas. Se puede inspeccionar un DEX de un APK o un Mach-O seleccionado en una `.app` o IPA admitida. Los paquetes Web requieren el perfil exacto del productor y un directorio nuevo para los perfiles con exportación. Las tablas de desenrollado y depuración, la exportación independiente de caché dyld, los contenedores externos de firmware y la reordenación de secciones nativas tienen entradas separadas.

[Matriz de la versión](../object-inspector.md#release-matrix-v1).

<a id="qualification"></a>

## Validación

La validación Release usa el proceso de trabajo real de Qt y comprueba coordenadas, exportación transaccional y regresiones de carga. En macOS ARM64 pasaron 125 pruebas. Se reprodujeron 18 planes en ambos sentidos entre Qt y la CLI, con relecturas independientes. La validación nativa de Windows, Linux y macOS Intel queda pendiente.

```sh
python3 scripts/build.py build-release --config Release --parallel 4 \
  --target NeverDObjectInspectorTests neverd-gui-object-inspector-tests \
  neverd-gui-model-scan-tests NeverDBytePatchTests NeverDNativeBufferTests \
  NeverDPEHeaderMappingTests NeverDSBFLoaderTests
ctest --test-dir build-release -C Release --no-tests=error --output-on-failure \
  -L '^(NeverDObjectInspectorTests|ObjectInspector|NeverDBytePatchTests|NeverDNativeBufferTests|NeverDPEHeaderMappingTests|NeverDSBFLoaderTests|Model)$'
```

## Medir el tiempo de respuesta

El corpus fijo incluye PE, ELF y Mach-O con 24.000 símbolos cada uno. Qt fuera de pantalla usa el proceso real para medir la primera tabla, la latencia de filtrado en régimen estable y el pico de RSS. Los comandos siguientes reproducen la prueba. Las huellas de las entradas y las observaciones históricas están en la referencia inglesa. [Referencia de tiempos de respuesta](../object-inspector.md#responsiveness-baseline).

```sh
python3 tools/neverd-gui/benchmarks/object_inspector_bench.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --linker-directory /path/to/lld/bin \
  --corpus build-release/object-inspector-corpus \
  --output build-release/object-inspector-benchmark.json --revision "$(git rev-parse HEAD)"
python3 tools/neverd/tests/object_inspector_reference_test.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --llvm-directory /path/to/llvm/bin --corpus build-release/object-inspector-corpus
```
