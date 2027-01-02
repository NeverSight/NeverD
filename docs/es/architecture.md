**Idiomas**: [English](../architecture.md) | [简体中文](../zh-CN/architecture.md) | [繁體中文](../zh-TW/architecture.md) | [日本語](../ja/architecture.md) | [한국어](../ko/architecture.md) | [Français](../fr/architecture.md) | [Deutsch](../de/architecture.md) | [Español](architecture.md) | [Italiano](../it/architecture.md) | [Русский](../ru/architecture.md) | [العربية](../ar/architecture.md)

<!-- i18n-source: b3d2add07fb9650a7085a7d2cb75c6fb48b40734914d71ec4ed89ae64c0caf3f -->

[← Índice de documentación](README.md)

# Arquitectura de NeverD

Esta guía describe el código que posee NeverD: cómo un binario recorre el motor, qué componente posee cada decisión y dónde hacer un cambio. LLVM, Capstone y Unicorn conservan su propia arquitectura. Los contratos detallados de instrucciones, formatos y backends individuales están en los [detalles de arquitectura](architecture-details.md).

<a id="contents"></a>
<!-- i18n-section: contents -->
## Contenido

- [Límite del sistema](#system-boundary)
- [Representaciones IR y rutas](#ir-representations-and-routes)
- [Mapa de componentes](#component-map)
- [Contrato de lifting estricto](#strict-lifting-contract)
- [Propiedad de formato e ISA](#format-and-isa-ownership)
- [Soporte y profundidad de las pruebas](#support-and-test-depth)
- [Dónde editar](#where-to-edit)
- [Disposición de directorios](#directory-layout)
- [Sustitución de código fuente y de objetos](#source-and-object-replacement)
- [Ejecución de CPU](#cpu-execution)

<a id="system-boundary"></a>
<!-- i18n-section: system-boundary -->
## Límite del sistema

```mermaid
flowchart LR
  CLI["tools/neverd CLI"] --> CAPI["libneverd C API"]
  SDKUser["SDK user or plugin"] --> CAPI
  CAPI --> Session["sdk::Session"]
  Session --> Loader["format loader"]
  Loader --> Image["BinaryImage"]
  Image --> Pipeline["Pipeline"]
  Pipeline --> Low["LowIR"]
  Low --> Med["MedIR"]
  Med --> High["HighIR"]
  High --> HighC["structured C"]
  Med --> LLVM["LLVM IR"]
  LLVM --> LLVMOut["LLVM IR or LLVM-derived C"]
  LLVM --> Codegen["target codegen"]
  Codegen --> Rewriter["PE / ELF / Mach-O rewriter"]
  Rewriter --> Patched["patched binary"]
```

Todo cliente llega al motor a través de la API C pública en `include/neverd/sdk/NeverDCAPI.h`. La CLI en `tools/neverd` analiza los comandos y crea un `neverd_session_t`. El estado del motor vive en `lib/sdk/capi/SessionImpl.h`. `neverd_session_load` elige un loader y construye un `BinaryImage`, y las operaciones IR ejecutan `lib/pipeline/Pipeline.cpp` bajo demanda. El ejecutable `neverd` enlaza `neverd_shared`, que mantiene privados los archivos de componentes y sus dependencias de LLVM y Capstone.

El banco de trabajo Qt envía las escrituras de proyecto y la navegación a un único `neverd-worker` y ejecuta las lecturas de fuente, IR y grafo en hasta dos workers desechables de solo lectura. Todos los workers usan la misma API C, de modo que la separación no añade semántica de motor aparte. Véase el [banco de trabajo de escritorio](gui.md).

La política de tiempo de compilación se sitúa en el límite del ejecutable:

- `cmake/NeverDMimalloc.cmake` elige el asignador del proceso. `libneverd`, los plugins y los archivos de componentes usan el asignador del anfitrión, y las aplicaciones que incrustan el SDK conservan el suyo.
- `cmake/NeverDPerformance.cmake` posee los proveedores de aceleración. Los componentes llegan al planificador oneTBB compartido a través de `neverd_task_scheduler`.
- `cmake/NeverDForks.cmake` resuelve las ramas de dependencias NeverSight mediante `scripts/build.py` antes de cada compilación y congela una instantánea de fuentes para compilar.

<a id="ir-representations-and-routes"></a>
<!-- i18n-section: ir-representations-and-routes -->
## Representaciones IR y rutas

| Etapa | Propósito | Propietario |
|-------|---------|-------|
| **LowIR** | Operaciones `NdOp` independientes de la arquitectura, bloques básicos, CFG y tablas de salto | `lib/ir/low` |
| **MedIR** | Tipos, convenciones de llamada, modelo de memoria y de pila, flags y flujo de datos similar a SSA | `lib/ir/med` |
| **HighIR** | Expresiones y flujo de control estructurados para C legible | `lib/ir/high` |
| **LLVM IR** | Optimización, C derivado de LLVM, generación de código y reescritura de binarios | `lib/backend/llvm` |

`LowIR -> MedIR` es compartido. A partir de ahí la ruta depende del comando:

- La descompilación predeterminada usa `MedIR -> HighIR -> C`, impresa por `lib/backend/c/HighC`.
- `lift`, `decompile --llvm` y `patch` usan `MedIR -> LLVM IR` y omiten HighIR. `lib/backend/c/LLVMC` imprime C a partir de LLVM IR.
- `neverd fast-decompile` es una ruta aparte en `lib/fast`. Reutiliza el loader, el decodificador y los lifters, pero no construye MedIR ni HighIR. Su salida es solo para lectura.
- La etapa experimental de [recuperación de fuente de intérprete](interpreter-recovery.md) especializa LowIR levantado de forma estricta antes de MedIR. Su evidencia permanece separada de las instrucciones nativas y de los certificados de parche.

Una búsqueda de traducción puede pasar la cadena recibida como formato de una llamada variádica. Al recuperar los parámetros del código fuente, se asigna a esa cadena el papel de mensaje definido por la función importada. Solo se infiere un tipo distinto para el argumento de sustitución en la llamada correspondiente, si los llamadores directos aportan formatos de solo lectura coherentes entre sí y no hay usos contradictorios. Si el valor se guarda temporalmente en una posición privada de la pila, sus usos se atribuyen al parámetro original, pero no se le transfiere la propiedad del almacenamiento. Estas observaciones no confirman la ABI nativa ni modifican la declaración variádica.

Si cabe la posibilidad de que el llamador no haya extendido el byte bajo, HighIR suele conservar el entero promocionado a la entrada. En una función ELF x86-64 no exportada, una prueba de igualdad limitada a ese byte y argumentos distintos extendidos de manera uniforme en las llamadas directas permiten precisar el tipo del parámetro en el código fuente. Una variable local de un byte también puede reflejar el resultado de una carga extendida con signo o con ceros. Solo tras comprobar por completo la vivacidad se puede leer en su lugar la variable local más ancha en las comparaciones. Se mantiene la lectura de memoria original y no se añade ninguna otra.

`PipelineOptions::allowsAnalysisRecovery` separa la recuperación de visualización de la salida binaria. Las rutas de visualización pueden conservar cuerpos tentativos, que LowIR, MedIR y HighIR marcan como `AnalysisOnly`. El parcheo, el lifting a LLVM y la especialización de intérprete siguen siendo estrictos, de modo que una visualización correcta no cualifica una función para parchearla ni para el manejo nativo de excepciones.

<a id="component-map"></a>
<!-- i18n-section: component-map -->
## Mapa de componentes

Cada componente es un archivo estático creado por `add_neverd_component_library`. Las cabeceras públicas reflejan estos directorios bajo `include/neverd`.

<a id="core-pipeline"></a>
<!-- i18n-section: core-pipeline -->
### Pipeline principal

| Directorio | Responsabilidad |
|-----------|----------------|
| `lib/loader` | Detección de formato, carga de PE/COFF, ELF y Mach-O, `BinaryImage` y descubrimiento de funciones |
| `lib/decode` | Decodificación con Capstone y nativa, despacho a lifters |
| `lib/lift` | Semántica de instrucciones escrita a mano para cada ISA |
| `lib/ir` | Tipos comunes, LowIR, MedIR, HighIR e intrínsecos |
| `lib/pipeline` | Detección de funciones y orquestación de cada ruta IR |
| `lib/backend/c` | Renderizado HighC y LLVMC, más formas de C++, Rust y Go |
| `lib/backend/llvm` | Bajada de MedIR a LLVM |
| `lib/backend/codegen` | Generación de código, parcheo PE/ELF/Mach-O y reescritura in situ |
| `lib/pass` | Pasadas de transformación, simplificación y ofuscación de LLVM IR |
| `lib/fast` | Modelo de valores e impresor de la descompilación rápida |
| `lib/sdk` | ABI C pública, sesiones, consultas, persistencia y plugins; agrega el motor en `libneverd` |
| `lib/support` | Ayudas compartidas y SHA-256 |

<a id="types-symbols-and-libraries"></a>
<!-- i18n-section: types-symbols-and-libraries -->
### Tipos, símbolos y bibliotecas

| Directorio | Responsabilidad |
|-----------|----------------|
| `lib/debug` | Información de depuración DWARF, PDB y mapas del enlazador |
| `lib/types` | Biblioteca local de tipos, importación de tipos PDB y renderizado de tipos |
| `lib/sigs` | Análisis de firmas, bases de datos y coincidencia |
| `lib/libc` | Modelos de llamada para rutinas de la biblioteca C |

Véanse el [límite de tipos locales](../architecture-details.md#local-types-boundary), las [bibliotecas de tipos de Microsoft Windows](../microsoft-windows-types.md) y las [fechas reproducibles de las bibliotecas de tipos](../type-generation-reproducibility.md).

<a id="analysis-and-proofs"></a>
<!-- i18n-section: analysis-and-proofs -->
### Análisis y pruebas formales

| Directorio | Responsabilidad |
|-----------|----------------|
| `lib/analysis/core` | Análisis compartido, dominios finitos y orquestación de pruebas |
| `lib/analysis/llvm` | Importación LLVM, equivalencia escalar y recuperación de bucles |
| `lib/analysis/arch` | Adaptadores de recuperación específicos de ISA; la recuperación nativa de intérprete está implementada solo para x64 |
| `lib/analysis/bytecode` | Validación y bajada de bytecode externo, incluidos JVM, Lua y Python |
| `lib/symbolic` | Ejecución simbólica, exploración acotada de caminos y simplificación MBA |
| `lib/solver` | Codificación de vectores de bits y resolución SAT, incluido el backend Z3 opcional |
| `lib/concolic` | Volteos de ramificación concolic con reproducción |
| `lib/safety` | Auditoría de vida del montículo y búsqueda de desbordamientos de copia |
| `lib/diff` | Comparación estructural de binarios |

Un resultado inconcluso del solver nunca autoriza una reescritura. Véase [motores de prueba de vectores de bits](solver.md).

<a id="execution-and-other-inputs"></a>
<!-- i18n-section: execution-and-other-inputs -->
### Ejecución y otras entradas

| Directorio | Responsabilidad |
|-----------|----------------|
| `lib/emulation` | Ejecución de CPU opcional y modelos de SO invitado |
| `lib/translate` | Traducción experimental de x86-64 a AArch64 |
| `lib/modules` | Módulos de ejecución declarados por el llamante |
| `lib/unpack` | Recuperación de ejecutables empaquetados |
| `lib/patch` | Parches de bytes interactivos, ensamblado y exportación |
| `lib/evm` | Análisis y emisión EVM |
| `lib/sbf` | Análisis y emisión de Solana SBF |
| `lib/dalvik` | Decodificación DEX compartida y ejecución acotada |
| `lib/model` | Escaneo de modelos sin conexión |
| `lib/web` | Análisis de artefactos web sin conexión |
| `lib/plugin` | Anfitrión de plugins de proceso |
| `lib/tools` | Llamadas de herramientas por encima del anfitrión de plugins |

<a id="strict-lifting-contract"></a>
<!-- i18n-section: strict-lifting-contract -->
## Contrato de lifting estricto

Los decodificadores y lifters empiezan en modo estricto. Si una instrucción se decodifica pero no tiene lifter, el lifter lanza `UnliftedInstruction` con su dirección, mnemónico y operandos. Nunca omita, adivine ni sustituya una instrucción así por un `NOP`, y nunca capture la excepción solo para continuar. Las codificaciones ilegales fallan la decodificación aunque el lifting estricto esté desactivado.

Para inspección, `decompile --func` y el banco de trabajo conservan una vista C parcial alrededor de una instrucción rechazada y marcan su dirección. Una longitud desconocida detiene solo ese camino. Esta vista no es recompilable, y `--check-all`, la salida de la unidad completa y el lifting nativo siguen informando del rechazo.

La admisión de una función exige evidencia de instrucción decodificada y de flujo de control. La falta de metadatos de desenrollado no descarta una entrada, y admitir código no concede autoridad para reescribir excepciones.

Para corregir un rechazo:

1. Reprodúzcalo con el fixture más pequeño de esa arquitectura.
2. Añada la semántica en `lib/lift/<ISA>`.
3. Compruebe la forma LowIR en `unittests/lift`.
4. Añada un recorrido Unicorn en `unittests/semantic` cuando la instrucción tenga comportamiento observable.

<a id="format-and-isa-ownership"></a>
<!-- i18n-section: format-and-isa-ownership -->
## Propiedad de formato e ISA

La carga y la reescritura viven por separado:

| Formato | Carga y relocalizaciones de entrada | Parcheo y relocalizaciones de salida |
|--------|-------------------------------|---------------------------------|
| PE/COFF | `lib/loader/COFF` | `lib/backend/codegen/COFF` |
| ELF | `lib/loader/ELF` | `lib/backend/codegen/ELF` |
| Mach-O | `lib/loader/MachO` | `lib/backend/codegen/MachO` |

Los lifters viven en `lib/lift/<ISA>` para X86, AArch64, ARM, MIPS, RISCV, PowerPC, SPARC, Xtensa, AVR, M68K y SPU, con declaraciones en `include/neverd/lift`. La emisión LLVM específica del destino está en `lib/backend/llvm/<ISA>` y la generación de código en `lib/backend/codegen/<ISA>`.

Coloque las nuevas reglas específicas de destino para pasadas compartidas en tablas por destino, en lugar de comprobaciones de arquitectura en línea:

- Los hechos de ISA son rasgos `TargetRegInfo` en `lib/ir/<ISA>/TargetRegInfo<ISA>.cpp`.
- Las reglas de convención de llamada son entradas `CallArgumentConvention` en `lib/ir/med/abi/<ISA>/MedCallConvention<Name>.cpp`, registradas en `MedCallConvention.cpp`.
- Las funciones que nunca retornan se listan por runtime bajo `include/neverd/libc`.

Otros destinos tienen sus propias guías: [MIPS](mips.md), [RISC-V y PowerPC](riscv-powerpc.md), [SPARC](../sparc.md), [Xtensa](../xtensa.md), [AVR](../avr.md), [Game Boy Advance](../game-boy-advance.md), [NE de 16 bits](../ne.md), [EVM](evm.md) y [Solana SBF](sbf.md). Las entradas administradas y de bytecode también tienen sus propias guías: [recuperación de artefactos Java](jvm-recovery.md), [recuperación de artefactos de Python](python-recovery.md), [recuperación de fuentes Lua](lua-recovery.md), [WebAssembly](../wasm.md) y [ensamblados .NET](../cil.md). Los contratos de Motorola 68000 y las demás reglas de instrucción están en los [detalles de arquitectura](architecture-details.md#motorola-68000). Véase también [Cell SPU](architecture-details.md#cell-spu). Las explicaciones para usuarios de instrucciones y operaciones de IR están en la [referencia de instrucciones](../instruction-reference.md) y la [referencia de IR](../ir-reference.md). Véase los [contratos semánticos x87](../x87-semantics.md) para la propiedad de las consultas y los límites actuales.

<a id="support-and-test-depth"></a>
<!-- i18n-section: support-and-test-depth -->
## Soporte y profundidad de las pruebas

Cada celda de la matriz de soporte del README está implementada, pero ninguna celda tiene cobertura exhaustiva de cada opcode, caso límite de ABI o cadena de herramientas. `unittests/semantic/probe/patchfull/PatchFullSubstRTTests.cpp` cubre el backend de reescritura de las 12 celdas. La profundidad de integración varía:

| Formato | x86-64 | i386 | AArch64 | ARM32 |
|--------|--------|------|---------|-------|
| PE/COFF | Fixture enlazado | Cuadrícula de backend | Fixture enlazado | Fixture Thumb enlazado |
| ELF | Fixture enlazado + recorrido | Pipeline de objeto + recorrido | Fixture enlazado + recorrido | Fixture enlazado + recorrido |
| Mach-O | Fixture enlazado\* | Pipeline de objeto PIC/no-PIC\* | Fixture enlazado\* | Cuadrícula de backend |

- **Fixture enlazado**: un ejecutable enlazado recorre el loader, el pipeline y el parcheo.
- **Pipeline de objeto**: un objeto reubicable recorre la carga, cada etapa IR y la descompilación, sin enlazar ni ejecutar un binario parcheado.
- **Cuadrícula de backend**: IR representativo recorre el generador de código de reescritura y se compara en Unicorn, sin el loader de ese formato.
- `*`: los fixtures Mach-O necesitan una cadena de herramientas del anfitrión para el destino. macOS moderno no puede enlazar ejecutables i386, de modo que i386 usa objetos thin.

Véase la [guía de pruebas](testing.md) para los comandos.

<a id="where-to-edit"></a>
<!-- i18n-section: where-to-edit -->
## Dónde editar

| Cambio | Empiece aquí | Verifique con |
|--------|------------|-------------|
| Añadir o corregir una instrucción | `lib/lift/<ISA>`; la cabecera pública del lifter si cambia el despacho | `unittests/lift` y un recorrido en `unittests/semantic` |
| Añadir un `NdOp` | `include/neverd/ir/NdOps.h`, luego cada consumidor de la operación | `NeverDLiftTests` y los casos pertinentes de `NeverDSemanticTests` |
| Cambiar el CFG o el descubrimiento de funciones | `lib/ir/low`, `lib/loader/discovery`, `lib/pipeline/PipelineFuncDetect.cpp` | Pruebas de lifting de CFG y tablas de salto, suites de transformación enfocadas |
| Añadir una relocalización de entrada PE o una regla de desenrollado | `lib/loader/COFF` | `COFFARMFormatTests` o un fixture nuevo del loader |
| Añadir una relocalización de salida PE o una regla de parche | `lib/backend/codegen/COFF` | `PatchFormatTests`, `RewriteCodegenRTTests` y la cuadrícula de backend PE |
| Cambiar el comportamiento de ELF o Mach-O | `lib/loader/<Format>` o `lib/backend/codegen/<Format>` | Pruebas de formato correspondientes y la cuadrícula de reescritura |
| Cambiar MedIR o la recuperación de ABI | `lib/ir/med` | Pruebas de lifting de convención de llamada y recorridos entre ISA |
| Cambiar el flujo de control estructurado | `lib/ir/high` | `NeverDCFGLoopXformTests` y pruebas de C estructurado |
| Añadir una transformación LLVM | `lib/pass/ir` e `include/neverd/pass/ir` | Suite de transformación enfocada, más `NeverDPatchFullTests` si cambia la salida de parche |
| Añadir una operación de la API C | `include/neverd/sdk/NeverDCAPI.h` y `lib/sdk/capi/NeverDCAPI*.cpp`; `SessionImpl.h` solo para estado | Pruebas de SDK y CLI; conserve `neverd_last_error` y las convenciones de asignación |
| Añadir un comando de la CLI | `tools/neverd/NeverDCLIOptions.cpp`, `NeverDCLI.h`, `tools/neverd/cmd/NeverDCmd*.cpp` y el despacho en `neverd.cpp` | `unittests/semantic/common/CLIEndToEndTests.cpp`, `tools/neverd/tests/unified_cli_test.py` |
| Cambiar el análisis de seguridad de memoria | `lib/safety`, `include/neverd/safety`, `include/neverd/sdk/NeverDCAPISafety.h` | `NeverDSafetyTests` y `NeverDSafetyIntegrationTests` |
| Añadir una regresión semántica | Un archivo enfocado en `unittests/semantic`, registrado en `unittests/semantic/CMakeLists.txt` | Compile su binario de prueba y luego ejecute `ctest -R` |

Mantenga las ediciones acotadas. No toque loaders, lifters ni backends ajenos solo por uniformidad.

<a id="directory-layout"></a>
<!-- i18n-section: directory-layout -->
## Disposición de directorios

- Coloque la implementación específica de arquitectura bajo su componente en `X86/`, `ARM/` o `AArch64/`. `X86/` cubre i386, x64 y x87. Mantenga los despachadores e interfaces compartidos al nivel del componente.
- El renderizador C conserva las ayudas de arquitectura en `render/<architecture>/` y las interfaces compartidas en `render/HighC/` y `render/LLVMC/`.
- El código de ejecución, análisis y desempaquetado usa `arch/<target>/`.
- Agrupe el código de formato por ELF, COFF y Mach-O, incluidas las codificaciones y los registros de desenrollado propios del formato.
- Coloque las pruebas específicas de arquitectura en `x86/`, `x86_64/`, `x86_32/`, `arm32/` o `aarch64/`.

Mover archivos no cambia los objetivos de componente, los símbolos exportados ni la semántica de instrucciones.

<a id="source-and-object-replacement"></a>
<!-- i18n-section: source-and-object-replacement -->
## Sustitución de código fuente y de objetos

`SourcePatchCompiler` posee la identidad del compilador y la selección de artefactos. `validateSourcePatchTarget` admite fuente e IR suministrado, y `bindSourcePatch` autentica las correspondencias de entrada IR. `PatchObject` posee las secciones nativas, las relocalizaciones y los rangos FDE. `COFFSourceImage` instala la salida PE producida por el compilador. Ambos caminos publican a través de la transacción `publishSourcePatch`. Véase [parches de fuente y objetos nativos](source-patching.md) y, para SEH y el desenrollado de C++, [reconstrucción de excepciones de Windows](windows-exception-reconstruction.md).

<a id="cpu-execution"></a>
<!-- i18n-section: cpu-execution -->
## Ejecución de CPU

`lib/emulation` ejecuta código invitado con independencia de cualquier SO invitado. Compílelo solo con `NEVERD_ENABLE_CPU_EMULATION`, o con `NEVERD_ENABLE_DRIVER_EMULATION` para añadir el entorno de controladores de Windows x64.

| Directorio | Responsabilidad |
|-----------|----------------|
| `core/` | Memoria, fallos, registros y reglas de ejecución compartidas |
| `arch/` | Estado x64 y ARM64, admisión de instrucciones y tablas de páginas |
| `backends/` | Unicorn, KVM (Linux), WHP (Windows) y HVF (macOS) |
| `abi/` | Convenciones de llamada del invitado |
| `runtime/` | Sesiones de CPU y presupuestos de carga de trabajo |
| `os/` | Modelos de Windows, Linux, Android y Darwin |

Para contratos comprobados, `auto` elige el backend de hardware del anfitrión cuando la ISA coincide y Unicorn en caso contrario. El hardware no disponible es un error, y la ejecución nunca cambia de backend después de un efecto. Linux ARM64 KVM y Windows ARM64 WHP siguen teniendo lagunas de validación.

Véase [ejecución de CPU](cpu-execution.md), [ejecución de CPU y cargas invitadas](emulation.md), [emulación de proceso invitado](process-emulation.md), [entornos de proceso macOS/iOS](darwin-emulation.md), [HVF de macOS](macos-hvf.md) y [emulación de controladores de Windows](driver-emulation.md). Véase también la [depuración remota](../remote-debugging.md), la [emulación nativa de Android](../android-native-emulation.md), los [núcleos GKI de Android publicados](android-gki-kernels.md), las [imágenes y módulos del núcleo de Linux y Android](../linux-kernel.md), los [módulos de ejecución](runtime-modules.md), el [desempaquetado](unpack.md), la [planificación de controladores](driver-scheduling.md) y la [inspección sin conexión de guardados QEMU](../qemu-save-snapshot.md).
