**Idiomas**: [English](../object-inspector.md) | [简体中文](../zh-CN/object-inspector.md) | [繁體中文](../zh-TW/object-inspector.md) | [日本語](../ja/object-inspector.md) | [한국어](../ko/object-inspector.md) | [Français](../fr/object-inspector.md) | [Deutsch](../de/object-inspector.md) | [Español](object-inspector.md) | [Italiano](../it/object-inspector.md) | [Русский](../ru/object-inspector.md) | [العربية](../ar/object-inspector.md)

[← Índice de documentación](README.md)

# Inspector de objetos

> Esta guía cubre la inspección y la edición controlada. La matriz detallada, las especificaciones y las mediciones completas se encuentran en la [guía en inglés](../object-inspector.md).

El inspector de objetos lee la estructura almacenada de un artefacto local antes del análisis del programa. La CLI, la API C versión 1 y el entorno Qt comparten las consultas, los identificadores de campo, las coordenadas, los diagnósticos y las reglas de validación. (`neverd_object_inspector_json_v1`)

## Evidencia de versión de Unreal Engine

Abra un recurso o `Build.version` en **Inspector de objetos → Encabezados**. Para un módulo de Windows, elija **Información de versión**. Las mismas filas están disponibles en la CLI y mediante la API C del inspector de objetos.

```sh
neverd objdump example.uasset --headers --json
neverd objdump Build.version --headers
neverd objdump Example.dll --table=version --json
```

- `summary.unreal_file` identifica una coincidencia exacta de archivo SHA-256 en la [base de huellas](https://github.com/NeverSight/signatures/blob/439771a8a48f512bda1cd4870a57cb8a018dae40/engines/unreal/fingerprints.json). Los controles UE1 y UE2 se marcan como `out_of_scope`. La coincidencia de un archivo nunca identifica otros archivos de su directorio.
- `summary.unreal_serialization` enumera series candidatas para un prefijo de versión de paquete little-endian. Un valor compartido por varias versiones o disputado por las tablas de origen sigue siendo ambiguo. Una etiqueta sola no puede establecer la identidad UDK. Este lector no valida el resto del recurso.
- `summary.unreal_build` registra una declaración de manifiesto, incluido JSON compacto que empieza por una clave de objeto. Una lista de cambios cero aparece como null. `summary.unreal_module` en la página de versión PE compara la versión de archivo fija con la rama de publicación en un único recurso de versión. Un desacuerdo es un conflicto. Las cadenas numéricas de producto por sí solas no pueden identificar Unreal.

- Las filas de importación PE pueden llevar `evidence.unreal_symbol`, y las de exportación `evidence.unreal_symbols`, cuando un nombre decorado empieza por un prefijo de clase o nombre MSVC catalogado en la tabla de símbolos Unreal. Una coincidencia `import_prefix` solo demuestra que este módulo referencia el símbolo a través de su tabla de importación. Una coincidencia `export_prefix` solo demuestra que el módulo publica ese nombre. Ningún resultado localiza una implementación en un binario despojado, elige una ABI ni crea un patrón de código máquina.

Inicialice el submódulo `signatures` fijado antes de configurar CMake para incrustar sus tablas en el inspector. Vuelva a configurar después de inicializar un submódulo ausente. Sin ellas, los informes de paquete y manifiesto muestran `unreal_database: false` y conservan los campos almacenados sin inferir una serie. Estos resultados de solo lectura nunca eligen una ABI ni aplican nombres de función.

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

Selecciona **Ver → Herramientas de revisión → Inspector de objetos**. Al restaurar la disposición, el inspector muestra el programa principal o el script abierto en el entorno de trabajo. Se actualiza al cambiar de archivo y se vacía al cerrar el proyecto. Mientras el proyecto esté abierto, no puedes elegir otro archivo o carpeta solo para el inspector. Al volver a mostrar la pestaña se conservan la tabla y los filtros. Restaurar la disposición no abre por sí solo ningún archivo reciente.

Si no hay ningún proyecto abierto, se puede arrastrar un archivo objeto independiente o una carpeta a la pestaña. La paleta de comandos también ofrece las opciones **Inspeccionar archivo objeto…** e **Inspeccionar carpeta de artefactos…**. La pestaña no tiene botones de selección de archivos ni de carpetas.

Filtra las tablas, escribe un filtro de campos y pulsa Intro, o haz clic en un encabezado para ordenar. Si coinciden los nombres sin distinguir mayúsculas de minúsculas o los valores numéricos son iguales, el desempate sigue el orden lexicográfico ascendente de los identificadores de campo, incluso si el orden principal es descendente. **Bytes del campo (hex)** muestra la codificación y **Bytes de destino (hex)** los datos del archivo referenciados. **Desensamblado** requiere una ubicación de instrucción asociada de forma inequívoca a la entrada cargada.

En una carpeta normal, la pestaña solo muestra el nivel actual. Filtra por nombre y haz doble clic o pulsa Intro para abrir un elemento. **Volver a la carpeta** recupera la lista filtrada. Los paquetes de aplicaciones (`.app`) se siguen abriendo como un solo artefacto.

**Buscar campo editable** comprueba la página actual y la primera de cada tabla visible. Puede haber más campos en las páginas siguientes.

Haz clic con el botón derecho en la fila deseada y elige **Editar valor** para cambiar el valor en la propia tabla. También puedes hacer doble clic en la fila o seleccionarla y pulsar F2 o Intro. En los textos de longitud fija, conserva el número de caracteres ASCII imprimibles. Con **Editar en hexadecimal**, cada par de dígitos representa un byte y debes mantener el número total de bytes. Pulsa Intro para confirmar o Esc para cancelar. Puedes deshacer y rehacer los cambios confirmados o elegir **Restaurar valor original** en el menú contextual.

Cada entrada de 8 bytes del directorio de datos PE consta de dos valores de 4 bytes: la RVA (un desplazamiento de archivo para la tabla de certificados) y el tamaño en bytes. Por ejemplo, `00 50 00 00 b0 01 00 00` representa la RVA `0x5000` y el tamaño `0x1b0` (432 bytes). Haz doble clic en la dirección o el tamaño para editar solo ese valor. Para editar toda la entrada, haz clic con el botón derecho en una fila editable y elige **Editar los 8 bytes**. Los intervalos de destino corresponden al original hasta que abras la copia.

En los detalles del campo, `−` indica los bytes originales y `+` los modificados. Puedes seleccionar cada valor sin el signo. **Guardar como…** guarda una copia verificada en un archivo nuevo sin sobrescribir el original. Aunque la pestaña esté oculta, se te avisará si quedan cambios sin guardar al salir.

Puedes filtrar el árbol por el nombre visible de la tabla, su nombre en inglés o su ID. En Mach-O, «Bibliotecas dinámicas», `Dynamic Libraries` y `dylibs` llevan a la misma tabla.

Al aplicar un filtro de campos, el inspector borra las filas y los detalles anteriores. Si aplicas otro filtro antes de que termine la búsqueda, solo verás los resultados del último. El panel de detalles muestra el primer campo que coincide y queda vacío si no hay coincidencias.

| Ubicación | Significado |
| --- | --- |
| Archivo | Bytes físicos de la entrada o del miembro identificado y almacenado por separado |
| Corte, miembro | Desplazamiento relativo al elemento seleccionado dentro del contenedor |
| Decodificado | Desplazamiento dentro del miembro decodificado o la representación de origen |
| RVA, VA, VM | Dirección relativa al PE, dirección virtual o dirección virtual propia del perfil |
| PC | Coordenada de instrucción en la región de bytecode seleccionada |

Un rango ELF rellenado con ceros tiene ubicación virtual. La codificación de la entrada de certificados PE y el certificado tienen rangos físicos separados. Un miembro comprimido puede tener un rango físico de almacenamiento y desplazamientos decodificados para sus campos. El mismo desplazamiento en dos cortes Mach-O identifica posiciones físicas diferentes.

## Planes de edición y exportación desde la CLI

```sh
neverd objedit sample.o --new-plan > changes.json
neverd objedit sample.o --plan changes.json
neverd objedit sample.o --plan changes.json --apply -o sample.edited.o
neverd objdump library.a --member=0 --extract -o member.o --json
```

Un plan versión 1 vincula el SHA-256 original y el perfil, además del corte, contrato EVM o bifurcación seleccionados. Una operación de anchura fija incluye `field` y los valores hexadecimales `old_bytes` y `new_bytes`. `mapped_bytes` aporta `va` y usa las comprobaciones de asignación y reubicación de la superposición de bytes existente.

La CLI y el proceso de trabajo conservan el protocolo de planes de edición. En el entorno de trabajo se editan los campos directamente, sin una fase de preparación ni comandos para importar, exportar o previsualizar planes. El exportador vuelve a leer la salida temporal y conserva el original. `changes` incluye los bytes exactos modificados y la suma de comprobación PE no nula que se recalcule. Un plan vacío que conserva los bytes incluye relleno y datos finales.

En los archivos PE sin firma que admiten la edición, `MajorImageVersion` y `MinorImageVersion` de la cabecera opcional aceptan enteros de 0 a 65535. En los recursos de versión compatibles puedes editar los campos fijos `FileVersion` y `ProductVersion` con el formato `a.b.c.d`. Cada componente admite el mismo intervalo. Los campos de texto del mismo nombre no cambian.

Los campos con `copy_edit` se editan sin cambiar su tamaño. Introduce números en decimal o con 0x. Se respeta el orden de bytes. En un PE con tabla de certificados hay que confirmar cada guardado, ya que la firma de la copia podría quedar invalidada. El original y los datos del certificado no cambian. **Comparar con el original** abre los pares admitidos.

La edición nativa estructurada se aplica a los metadatos no firmados de PE y Mach-O validados, a la sección de metadatos COFF que puede descartar el enlazador y a las notas ELF no asignadas. Al exportar una nota SBF v0 se comparan la imagen VM heredada, la entrada, las funciones y las reubicaciones. Las anotaciones locales EVM acotadas conservan el bytecode de creación y ejecución y el estado del compromiso.

Un GGUF individual usa `gguf_reconstruction` de forma explícita con `keep`, `remove` o `replace`. La auditoría registra desplazamientos anteriores y nuevos, relleno y rangos sin referencias. La exportación verifica metadatos y huellas del contenido de cada tensor. La lista habitual lee metadatos. JavaScript reutiliza la verificación de reescritura sin conexión y exporta a un directorio nuevo.

## Compatibilidad y límites

`neverd objdump --capabilities` muestra inspección, extracción, previsualización y escritura por familia de entrada, contenedor, perfil, arquitectura y tipo de archivo. El perfil determina el alcance de la escritura estructurada. GGUF dividido y SBF v1–v4 son de solo lectura para las modificaciones estructuradas.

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
