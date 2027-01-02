**Idiomas**: [English](../testing.md) | [简体中文](../zh-CN/testing.md) | [繁體中文](../zh-TW/testing.md) | [日本語](../ja/testing.md) | [한국어](../ko/testing.md) | [Français](../fr/testing.md) | [Deutsch](../de/testing.md) | [Español](testing.md) | [Italiano](../it/testing.md) | [Русский](../ru/testing.md) | [العربية](../ar/testing.md)

<!-- i18n-source: 44928f21b9887eb593524e8fa85ff7d0c77dfff0a9845ae57e96400b7000283a -->

[← Índice de documentación](README.md)

# Pruebas de NeverD

Las pruebas de NeverD comprueban tres cosas: que una representación tiene la forma esperada, que una ruta del pipeline procesa un fixture binario y que el código generado conserva el comportamiento observable. Empiece por la suite más pequeña que cubra su cambio y use los objetivos agregados para cambios de riesgo. La cobertura detallada de cada suite está en los [detalles de pruebas](testing-details.md).

<a id="contents"></a>
<!-- i18n-section: contents -->
## Contenido

- [Configurar una compilación de pruebas](#configure-a-test-build)
- [Flujo incremental de CTest](#incremental-ctest-workflow)
- [Objetivos de un solo paso](#one-shot-targets)
- [¿Qué pruebas deben cambiar con el código?](#which-tests-should-change-with-code)
- [Disposición de las pruebas](#test-layout)
- [Cómo se producen los fixtures](#how-fixtures-are-produced)
- [Suites enfocadas](#focused-suites)
- [Validación del asignador](#allocator-validation)
- [Bibliotecas de aceleración](#acceleration-libraries)
- [Relación con CI](#ci-relationship)

<a id="configure-a-test-build"></a>
<!-- i18n-section: configure-a-test-build -->
## Configurar una compilación de pruebas

Las pruebas están desactivadas salvo que `BUILD_TESTING` esté activado. Use Release para la suite completa. Debug conserva las aserciones, pero es demasiado lento para benchmarks.

```bash
cmake -S . -B build-release -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON
python scripts/build.py build-release --parallel 4
```

`scripts/build.py` actualiza las dependencias NeverSight en cada ejecución. Conserve `neverd-dependency-inputs.json` y `neverd-build-receipt.json` junto a su evidencia de pruebas. Una actualización fallida no es una aprobación.

Los fixtures necesitan estas herramientas en `PATH`:

- `clang` para compilación cruzada, más `ld.lld` y `lld-link` para fixtures ELF y PE enlazados.
- `rustc` para las pruebas de fuente SBF, y `rustc` y `go` para las pruebas de dialecto de fuente.
- En Windows, las pruebas de lifting y de contrato de llamada descargan cabeceras Linux x86_64. Defina `NEVERD_TEST_LINUX_X64_SYSROOT` para una compilación sin conexión.
- En macOS, defina `SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"` si un Clang independiente no encuentra `libSystem`.

Una prueba omitida es cobertura no ejecutada. Lea el motivo de la omisión y no la informe como aprobada. Véase [CONTRIBUTING.md](CONTRIBUTING.md) para los perfiles de compilación.

<a id="incremental-ctest-workflow"></a>
<!-- i18n-section: incremental-ctest-workflow -->
## Flujo incremental de CTest

Compile el ejecutable propietario y luego ejecute su etiqueta:

```bash
# Lifter, loader, and format tests
cmake --build build-release --target NeverDLiftTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDLiftTests$' --output-on-failure --parallel 4

# Main semantic binary
cmake --build build-release --target NeverDSemanticTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDSemanticTests$' --output-on-failure --parallel 4

# A label-only focused transform binary
cmake --build build-release --target NeverDIndCallXformTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDIndCallXformTests$' --output-on-failure --parallel 4

# Every EVM case, after building the NeverDEVM*Tests targets
ctest --test-dir build-release --build-config Release \
  -R 'EVM' --output-on-failure --parallel 4
```

Para ejecutar un solo caso, liste los nombres y luego selecciónelo:

```bash
ctest --test-dir build-release --build-config Release -N \
  -L '^NeverDLiftTests$'
ctest --test-dir build-release --build-config Release \
  -R '^COFFARMPipeline\.ARM32ThumbLiftAndDecompile$' \
  --output-on-failure
```

| Opción | Propósito |
|--------|---------|
| `-N` | Listar casos sin ejecutarlos |
| `-L '<regex>'` | Seleccionar por etiqueta del binario de prueba |
| `-R '<regex>'` | Seleccionar por nombre de caso |
| `--output-on-failure` | Mostrar la salida solo de los fallos |
| `--stop-on-failure` | Detenerse tras el primer fallo |
| `--parallel 4` | Ejecutar hasta cuatro casos a la vez |

CTest descubre los casos con `DISCOVERY_MODE PRE_TEST`, de modo que el binario debe existir primero. En un árbol de compilación reutilizado, un ejecutable obsoleto puede registrar los mismos casos. Compruebe `ctest --show-only=json-v1`, luego use `ctest -I` o ejecute el binario recompilado directamente. Los tiempos máximos viven en `cmake/AddNeverD.cmake`.

<a id="one-shot-targets"></a>
<!-- i18n-section: one-shot-targets -->
## Objetivos de un solo paso

Estos objetivos construyen sus dependencias y ejecutan CTest, por ejemplo `cmake --build build-release --target check-neverd`.

| Objetivo CMake | Selección |
|--------------|-----------|
| `check-neverd` | Cada prueba registrada |
| `check-neverd-semantic` | `NeverDSemanticTests` |
| `check-neverd-sbf` | Cada objetivo `NeverDSBF*Tests` |
| `check-neverd-mobile` | `NeverDMobileTests` |
| `check-neverd-patch-full` | `NeverDPatchFullTests` |
| `check-neverd-switch-xform` | `NeverDSwitchXformTests` |
| `check-neverd-cfgloop-xform` | `NeverDCFGLoopXformTests` |
| `check-neverd-twotable-xform` | `NeverDTwoTableXformTests` |

`check-neverd-semantic` excluye los binarios aparte de transformación y de parche. `NeverDIndCallXformTests` y `NeverDAvxUpperXformTests` no tienen objetivo atajo, así que selecciónelos por etiqueta.

<a id="which-tests-should-change-with-code"></a>
<!-- i18n-section: which-tests-should-change-with-code -->
## ¿Qué pruebas deben cambiar con el código?

| Cambio | Empiece con | Luego considere |
|--------|------------|---------------|
| Lifter o decodificador | Un caso con nombre en `NeverDLiftTests` | El recorrido semántico correspondiente |
| CFG, detección de funciones, tablas de salto | Casos de CFG y de switch en `NeverDLiftTests` | `NeverDSwitchXformTests`, `NeverDCFGLoopXformTests`, `NeverDTwoTableXformTests` |
| MedIR, ABI, flags, tipos, SSA | Casos de MedIR y de convención de llamada | Casos de `NeverDSemanticTests` entre ISA |
| HighIR o C estructurado | `NeverDHighControlFlowTests` | `NeverDCFGLoopXformTests`, `NeverDCSourcePresentationTests` |
| Salida de LLVM a C | `NeverDLLVMCPhiTests` | `NeverDCSourcePresentationTests` |
| Loader o relocalización de entrada | El fixture de formato correspondiente en `unittests/lift` | Una prueba completa de carga y descompilación para ese formato |
| Generación de código de reescritura | `RewriteCodegenRTTests` | `NeverDPatchFullTests` |
| Transformación LLVM usada por el parcheo | El binario de transformación enfocado | `NeverDPatchFullTests` |
| API C o CLI | `NeverDSessionCAPITests`, `unittests/semantic/common/CLIEndToEndTests.cpp`, `tools/neverd/tests/unified_cli_test.py` | La suite de pipeline o de formato relacionada |
| EVM o SBF | El objetivo propietario más pequeño `NeverDEVM*Tests` o `NeverDSBF*Tests` | Todos los objetivos de esa familia |
| Cell SPU | Los casos `SPUDecoder`, `SPUImage`, `SPUInstruction`, `SPUInstructionShape` y `FastSPU` | `NeverDELFIntegerTargetTests` y `NeverDFastDecompileTests` |
| Motorola 68000 | `NeverDELFIntegerTargetTests`, `NeverDMedStackAlignmentTests` y `FastM68K.*` | `NeverDObjectInspectorTests` y `NeverDSessionCAPITests` si cambia la asignación de una imagen plana |
| Game Boy Advance | `NeverDGameBoyAdvanceTests` y los casos `GameBoyAdvancePipeline` en `NeverDLiftTests` | `NeverDObjectInspectorTests` si cambia la inspección de cartucho |
| Reconocimiento de libc | `NeverDLibCTests` | Casos semánticos de llamada y de ABI |
| Análisis de seguridad de memoria | `NeverDSafetyTests` | `NeverDSafetyIntegrationTests` |
| Ejecución de proceso | `NeverDTestProcessTests` | Un caso afectado en cada anfitrión soportado |
| Corpus de funciones sin conexión | `scripts.tests.test_make_function_samples`, `scripts.tests.test_prepare_function_corpus`, `scripts.tests.test_export_function_views`, `scripts.tests.test_check_function_corpus`, `scripts.tests.test_fetch_open_function_sources`, `scripts.tests.test_make_open_function_samples`, `scripts.tests.test_function_corpus_source`, `scripts.tests.test_function_corpus_integer` | El pipeline del [corpus de funciones](../function-corpus.md) |

Pruebe en el límite estable más bajo. Use una prueba de forma LowIR para fijar un lifter, y un recorrido cuando dos formas plausibles puedan comportarse de forma distinta. Prefiera una aserción pequeña a un volcado dorado de una función entera.

<a id="test-layout"></a>
<!-- i18n-section: test-layout -->
## Disposición de las pruebas

`add_neverd_unittest` crea un ejecutable GoogleTest y da a cada caso una etiqueta CTest igual al nombre del objetivo. La mayoría de directorios bajo `unittests/` reflejan un componente en `lib/`.

| Fuente | Objetivo y etiqueta CTest | Cobertura |
|--------|------------------------|----------|
| `unittests/lift` | `NeverDLiftTests` | Lifters, etapas IR, loaders, relocalizaciones, descompilación y parcheo |
| `unittests/semantic` | `NeverDSemanticTests` | Semántica de instrucciones, ABI, flujo de control y expresiones C |
| `unittests/semantic` | `NeverDPatchFullTests` | Equivalencia de reescritura en cuatro ISA y tres formatos |
| `unittests/semantic` | `NeverD*XformTests` | Sondas de transformación pequeñas que se reenlazan con rapidez |
| `unittests/loader` | `NeverDRawISATests` | Identificación del conjunto de instrucciones a partir de bytes en bruto |
| `unittests/libc` | `NeverDLibCTests` | Nombres libc conocidos y clasificación |
| `unittests/safety` | `NeverDSafetyTests`, `NeverDSafetyIntegrationTests` | Auditoría de vida del montículo y búsqueda de desbordamientos de copia |
| `unittests/evm` | `NeverDEVM*Tests` | Decodificación, análisis, semántica y backends EVM |
| `unittests/sbf` | `NeverDSBF*Tests` | Carga, verificación, semántica y backends SBF |
| `unittests/plugin` | `NeverDPluginTests`, `NeverDPythonPluginTests` | Plugins nativos y de Python |
| `unittests/corpus` | `NeverD*EHCorpusTests` | Metadatos de excepciones de binarios reales |
| `unittests/TestProcessTests.cpp` | `NeverDTestProcessTests` | Procesos hijo, comillas, redirección y códigos de salida |

[`unittests/CMakeLists.txt`](../../unittests/CMakeLists.txt) y el `CMakeLists.txt` de cada directorio son la fuente de verdad para el registro.

<a id="pinned-binary-corpus"></a>
<!-- i18n-section: pinned-binary-corpus -->
### Corpus de binarios fijados

`unittests/corpus` es un submódulo de binarios construidos por cadenas de herramientas reales, cada uno fijado por digest con expectativas mínimas de recuperación. Actívelo al configurar:

```bash
cmake -S . -B build-corpus -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON \
  -DNEVERD_ENABLE_BINARY_CORPUS_TESTS=ON
cmake --build build-corpus --target check-neverd-corpus --parallel 4
```

Cada familia también tiene su propio objetivo, como `check-neverd-windows-eh-corpus`.

<a id="how-fixtures-are-produced"></a>
<!-- i18n-section: how-fixtures-are-produced -->
## Cómo se producen los fixtures

<a id="generated-and-checked-in-fixtures"></a>
<!-- i18n-section: generated-and-checked-in-fixtures -->
### Fixtures generados y versionados

`unittests/lift/CMakeLists.txt` compila de forma cruzada fixtures de C y de ensamblador durante la compilación. Compilar `NeverDLiftTests` los actualiza a través de `lift-test-objects`. Defina `NEVERD` para apuntar estas pruebas a otra CLI en un experimento manual.

`unittests/safety/fixtures/binaries` contiene imágenes PE, ELF y Mach-O versionadas para x86-64 y AArch64. La configuración falla si falta alguna. Regenéreelas con `make -C unittests/safety/fixtures matrix`.

<a id="unicorn-differential-roundtrips"></a>
<!-- i18n-section: unicorn-differential-roundtrips -->
### Recorridos diferenciales de Unicorn

1. Escriba un caso pequeño de C o de ensamblador, o construya LLVM IR.
2. Compílelo para el destino con Clang o LLVM.
3. Ejecute el código máquina original en Unicorn y registre el resultado.
4. Haga el lifting con NeverD y compile el LLVM IR emitido de vuelta a código máquina.
5. Ejecute el código nuevo con la misma ABI, entradas, disposición de memoria y modelo de CPU.
6. Compare los resultados.

El controlador compartido es [`SemanticRoundTripFixture.cpp`](../../unittests/semantic/SemanticRoundTripFixture.cpp). Defina `NEVERD_SEMANTIC_HIGHC=1` o `NEVERD_SEMANTIC_LLVMC=1` para probar en su lugar el C descompilado de esa ruta. Compare los casos fallidos de dos ejecuciones así para juzgar un cambio. Un fallo semántico determinista debe hacer fallar la prueba; reserve las omisiones para herramientas externas ausentes.

<a id="evm-and-sbf-differential-tests"></a>
<!-- i18n-section: evm-and-sbf-differential-tests -->
### Pruebas diferenciales de EVM y SBF

Las suites EVM y SBF comparan los backends generados con un intérprete independiente. Tras cambiar cualquiera de las dos familias, ejecute todos sus objetivos. Para EVM, ejecute también la auditoría en vivo del origen:

```bash
python3 scripts/audit_evm_opcode_metadata.py
python3 -m unittest -v scripts.tests.test_audit_evm_opcode_metadata
```

Los casos SBF que necesitan el oráculo o el corpus oficiales se omiten en local salvo que `NEVERD_SBPF_ORACLE` y `NEVERD_AGAVE_CONFORMANCE_ROOT` estén definidos. Véase [EVM](evm.md) y [Solana SBF](sbf.md).

<a id="focused-suites"></a>
<!-- i18n-section: focused-suites -->
## Suites enfocadas

<a id="adversarial-elf"></a>
<!-- i18n-section: adversarial-elf -->
### Entradas ELF anómalas

Las pruebas en memoria combinan 50 000 saltos directos, una tabla de cabeceras de sección dañada y un segmento disperso de 4 GiB. Además de comprobar que el análisis termina, verifican la cobertura de instrucciones y el valor de retorno.

Para `ET_EXEC` y `ET_DYN`, el análisis puede recurrir a asignaciones `PT_LOAD` validadas de forma independiente. Notifica `elf.section_table_invalid` sin modificar la entrada. La ausencia de tabla no es un error en sí misma. `ELFLoader::validateBuffer` sigue rechazando una tabla dañada. El cargador sigue comprobando el conjunto de instrucciones y la ABI de destino.

La recuperación exige al menos un segmento `PT_LOAD` con datos del archivo. No sustituye la tabla de secciones de un objeto `ET_REL` ni deduce el número de cabeceras de programa guardado en la cabecera de la sección cero (`PN_XNUM`). En la prueba de 4 GiB se conserva el rango virtual, pero solo se puede leer la parte inicial presente en el archivo.

```sh
python3 scripts/build.py build-release --target NeverDAdversarialELFTests NeverDSourceImageBytesTests --parallel 4
ctest --test-dir build-release -C Release -L '^NeverD(AdversarialELF|SourceImageBytes)Tests$' --no-tests=error --output-on-failure
```

<a id="fast-decompile-checks"></a>
<!-- i18n-section: fast-decompile-checks -->
### Comprobaciones de descompilación rápida

`NeverDFastDecompileTests` ejecuta la ruta rápida sobre imágenes pequeñas ensambladas a mano para cada arquitectura. Cuente las funciones omitidas por separado, porque una omisión no es una mejora.

<a id="gui-function-lists-and-navigation"></a>
<!-- i18n-section: gui-function-lists-and-navigation -->
### Listas de funciones de la GUI y navegación

Las pruebas del banco de trabajo cubren paginación, cancelación, reintento de filtro y navegación. Véase el [banco de trabajo de escritorio](gui.md).

```sh
cmake --build build-gui --target neverd-qt-tests neverd-qt-query-tests
ctest --test-dir build-gui -R '^NeverDGui' --output-on-failure
```

<a id="structural-binary-comparison"></a>
<!-- i18n-section: structural-binary-comparison -->
### Comparación estructural de binarios

```sh
ctest --test-dir build -L 'NeverDBinaryDiff' --output-on-failure
```

Estas regresiones no establecen una clasificación de rendimiento. Véase [comparación de binarios](../binary-diff.md).

<a id="library-recognition"></a>
<!-- i18n-section: library-recognition -->
### Reconocimiento de bibliotecas

```sh
cmake --build build-release --target NeverDLibraryRecognitionTests \
  NeverDSessionCAPITests NeverDSignatureTests --parallel 4
ctest --test-dir build-release \
  -L '^(NeverDLibraryRecognitionTests|NeverDSessionCAPITests|NeverDSignatureTests)$' \
  --output-on-failure
```

Véase [reconocimiento de bibliotecas](library-recognition.md).

<a id="mips-elf-analysis-and-source-roundtrips"></a>
<!-- i18n-section: mips-elf-analysis-and-source-roundtrips -->
### Análisis ELF MIPS y recorridos de fuente

```sh
python3 scripts/build.py build-mips --target NeverDMIPSTests NeverDMIPSIntegerTests NeverDMIPSFlowTests NeverDMIPSSDKTests NeverDMIPSPipelineTests NeverDMIPSObjectTests neverd --parallel 4
ctest --test-dir build-mips --build-config Release -L '^NeverDMIPS.*Tests$' --output-on-failure --parallel 4
```

El recorrido nativo `unittests/lift/mips/native-object-roundtrip.py` necesita `qemu-user` y GNU binutils para MIPS en Linux. Véase [análisis MIPS](mips.md).

<a id="source-and-native-object-replacement-tests"></a>
<!-- i18n-section: source-and-native-object-replacement-tests -->
### Pruebas de sustitución de fuente y de objetos nativos

`NeverDSourcePatchTests` cubre la API C, la CLI, la publicación y las excepciones. `NeverDSourcePatchMatrixTests` cubre cuatro arquitecturas y tres formatos, y `SourcePatchPE` comprueba las filas de desenrollado PE. Apunte `NEVERD_SOURCE_PATCH_TEST_CLANG_EXECUTABLE` a un Clang compatible. `NEVERD_TEST_REQUIRE_WINDOWS_RUNTIME=1` convierte las entradas de runtime de Windows ausentes en fallos. Véase [parches de fuente y objetos nativos](source-patching.md).

```sh
cmake --build build-source --target NeverDSourcePatchTests \
  NeverDNativeExceptionRewriteContractTests NeverDCOFFExceptionPatchTests --parallel 4
ctest --test-dir build-source -L \
  '^(NeverDSourcePatchTests|NeverDNativeExceptionRewriteContractTests|NeverDCOFFExceptionPatchTests)$' \
  --output-on-failure --parallel 4
```

<a id="cpu-process-and-driver-checks"></a>
<!-- i18n-section: cpu-process-and-driver-checks -->
### Comprobaciones de CPU, proceso y controladores

```bash
cmake -S . -B build-cpu -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON -DNEVERD_ENABLE_CPU_EMULATION=ON \
  -DNEVERD_ENABLE_DRIVER_EMULATION=OFF
cmake --build build-cpu --target NeverDCPUEmulationTests --parallel 4
ctest --test-dir build-cpu -L '^NeverDCPUEmulationTests$' --output-on-failure
```

`NeverDKvmCancellationTests` necesita un anfitrión KVM x64 usable. `NeverDThreadPointerTests` comprueba el acceso al puntero de hilo en x64 y ARM64. Para controladores, configure con `NEVERD_ENABLE_DRIVER_EMULATION=ON`:

```bash
cmake --build build-release --target \
  NeverDDriverEmulationTests NeverDDriverEmulationPublicTests --parallel 4
ctest --test-dir build-release -L '^NeverDDriverEmulation' --output-on-failure
```

`DriverBackendParityTests.cpp` compara cada backend comprobado con Unicorn. Véase [ejecución de CPU](../architecture.md#cpu-execution), [emulación de proceso invitado](process-emulation.md) y [emulación de controladores de Windows](driver-emulation.md).

<a id="reproduce-checked-arm64-cpu-measurements"></a>
<!-- i18n-section: reproduce-checked-arm64-cpu-measurements -->
### Reproducir mediciones comprobadas de CPU ARM64

```bash
cmake --build build-cpu --target neverd-cpu-bench --parallel 4
build-cpu/bin/neverd-cpu-bench --backend hvf --samples 7 --warmup 1
build-cpu/bin/neverd-cpu-bench --backend unicorn --samples 7 --warmup 1
```

Guarde el ejecutable de línea base antes de recompilar y luego compare los dos:

```bash
python3 scripts/benchmark_cpu.py \
  --baseline /path/to/before --baseline-label BEFORE_COMMIT \
  --candidate /path/to/after --candidate-label AFTER_COMMIT \
  --pairs 15 --output /path/to/new-comparison.json
```

Estos son microbenchmarks y no miden el rendimiento completo del SO. Véase [HVF de macOS](macos-hvf.md).

<a id="runtime-module-resources-and-persistent-buffers"></a>
<!-- i18n-section: runtime-module-resources-and-persistent-buffers -->
### Recursos de módulos de ejecución y búferes persistentes

La [referencia de módulos de ejecución](../runtime-modules.md#verification) lista las suites. Pruebe también la compilación solo de CPU de arriba y una compilación con la ejecución desactivada, donde `NeverDExecutionSDKDisabledTests` comprueba el SDK.

<a id="android-class-inventory-performance"></a>
<!-- i18n-section: android-class-inventory-performance -->
### Rendimiento del inventario de clases de Android

Ejecute `check-neverd-mobile` antes de medir. Use un directorio de salida nuevo en cada ejecución.

```sh
python3 -m unittest scripts.tests.test_benchmark_mobile_inventory -v
python3 scripts/benchmark_mobile_inventory.py \
  --output-dir /tmp/neverd-inventory-benchmark \
  --class-count 6000 --dex-count 3 --code-units 64 \
  --extra-string-bytes 8388608 --resource-bytes 16777216 \
  --repetitions 7 --neverd build-release/bin/neverd
```

<a id="allocator-validation"></a>
<!-- i18n-section: allocator-validation -->
## Validación del asignador

Las pruebas del asignador pueden ejecutarse sin LLVM:

```bash
cmake -S unittests/allocator -B build-allocator -G Ninja \
  -DCMAKE_BUILD_TYPE=Release
python scripts/build.py build-allocator
ctest --test-dir build-allocator --output-on-failure
```

En una compilación completa, `NeverDAllocatorTests` también comprueba las asignaciones del SDK:

```bash
python scripts/build.py build-release --target NeverDAllocatorTests
ctest --test-dir build-release/unittests/allocator --output-on-failure
```

Repita la ejecución independiente con `-DNEVERD_ENABLE_MIMALLOC=OFF` para cubrir el asignador del sistema. Para comparar rendimiento, compile la misma revisión con la opción apagada y encendida, alterne ejecuciones de `neverd-bench` sobre entradas idénticas y confirme que ambas compilaciones producen los mismos resultados.

<a id="acceleration-libraries"></a>
<!-- i18n-section: acceleration-libraries -->
## Bibliotecas de aceleración

```bash
cmake -S unittests/acceleration -B build-acceleration -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DNEVERD_TEST_EXPECT_ACCELERATION=ON
python scripts/build.py build-acceleration --parallel 4
ctest --test-dir build-acceleration --output-on-failure --no-tests=error
```

Repita con las cuatro opciones `NEVERD_ENABLE_{TBB,HIGHWAY,SIMDUTF,SIMDJSON}` en `OFF` para la línea base. Compruebe también `NEVERD_ENABLE_MIMALLOC=OFF`, Debug y ASan/UBSan en Unix. El planificador oneTBB no admite fork tras el primer uso ni la descarga dinámica del SDK; tales anfitriones necesitan `NEVERD_ENABLE_TBB=OFF`. Mida con `neverd-acceleration-bench` o `neverd-sorted-search-bench` y compare toda la salida.

<a id="ci-relationship"></a>
<!-- i18n-section: ci-relationship -->
## Relación con CI

- `CI` construye Release con pruebas en Linux, macOS y Windows. El trabajo `Repository and script checks` se ejecuta primero, y `Source provenance` se ejecuta en paralelo.
- `scripts/audit_ci_test_inventory.py` comprueba las pruebas descubiertas, y `scripts/audit_ci_test_results.py` reconcilia cada prueba seleccionada con su resultado.
- `LLVM Style` ejecuta las comprobaciones de documentación. `EVM Upstream Audit` ejecuta la auditoría EVM. `Desktop GUI` posee `tools/neverd-qt/`.
- Ningún fragmento de CI ejecuta todas las suites costosas, de modo que un `check-neverd` local con todas las herramientas cruzadas es la señal más completa.
