**Idiomas**: [English](../memory-safety-scan.md) | [简体中文](../zh-CN/memory-safety-scan.md) | [繁體中文](../zh-TW/memory-safety-scan.md) | [日本語](../ja/memory-safety-scan.md) | [한국어](../ko/memory-safety-scan.md) | [Français](../fr/memory-safety-scan.md) | [Deutsch](../de/memory-safety-scan.md) | [Español](memory-safety-scan.md) | [Italiano](../it/memory-safety-scan.md) | [Русский](../ru/memory-safety-scan.md) | [العربية](../ar/memory-safety-scan.md)

[← Índice de documentación](README.md)

# Análisis de seguridad de memoria nativo

> Esta página resume la [guía en inglés](../memory-safety-scan.md). Conserva los comandos, los campos del informe, los códigos de salida, los destinos ELF admitidos y los límites; los contadores detallados y las reglas de prueba de Audit quedan en la guía en inglés.

Ejecute el análisis estático solo sobre un binario que posea o que esté autorizado a evaluar. De forma predeterminada comprueba la vida útil de los objetos, la inicialización, los límites y las cadenas de formato.

```sh
neverd scan program -o scan.json
neverd scan program --analyzer=audit
neverd scan program --analyzer=hunt --max-paths=32
```

Al copiar una compilación de macOS, mantenga juntos `neverd` y su `libneverd.dylib` correspondiente. La CLI busca el SDK en su propio directorio, así que el par copiado puede ejecutarse directamente.

En el banco de trabajo de escritorio, abra el binario y elija **Opciones → Análisis → Análisis de seguridad de memoria**. Seleccione los analizadores y haga clic en **Analizar**. La línea de estado de cada analizador muestra su cobertura. Seleccione un hallazgo para inspeccionar su ámbito, sus evidencias y su origen. Con las mismas entradas y la misma configuración, la CLI y el banco de trabajo generan el mismo informe.

## Punteros de datos

`neverd scan binary --data-ptr` escribe un informe JSON `neverd.data-ptr-scan` v1 en la salida estándar o en `-o file`. El cargador nativo elige la ISA, la ABI, el ancho de puntero y el orden de bytes. PE/COFF y ELF usan `.data`; Mach-O usa `__data`.

- `code_references` cuenta las instrucciones distintas con una referencia recuperada de lectura, escritura o dirección hacia `.data`. Una instrucción que lee y escribe el mismo objeto cuenta una vez. `incomplete_functions` cuenta las funciones visitadas con una decodificación incompleta o una instrucción sin elevar; sus referencias recuperadas siguen contando.
- `data_pointers` cuenta las ranuras de ancho completo de `.data`, respaldadas por el archivo, cuya reubicación se resuelve dentro de una sección de datos legible y no ejecutable. Ranuras distintas pueden apuntar al mismo objeto, y eliminar las reubicaciones puede reducir esta cifra aunque los bytes almacenados no cambien.

Las referencias de código requieren una dirección recuperable en una función descubierta. Las cargas a través de tablas de punteros mutables, como los accesos basados en GOT en código PIC de MIPS y PowerPC, pueden dejar desconocida la dirección final, y una imagen sin símbolos (stripped) puede perder los límites de las funciones. Consulte `functions_scanned` junto con los contadores. Para MIPS, RISC-V y PowerPC, analice imágenes ELF enlazadas.

Si tiene éxito, devuelve 0. Una sección de datos ausente, un análisis cancelado o una opción de seguridad de memoria incompatible devuelve 1. Los llamadores del SDK pueden usar `neverd_session_data_ptr_scan_json` o, en Python, `Session.scan_data_pointers()`.

## Cómo leer un informe

En el nivel superior, `schema` es `neverd.memory-safety-scan` y `schema_version` es `1`. El informe registra el formato y la arquitectura de la imagen, un veredicto agregado, dos resúmenes de analizador y una lista de hallazgos agrupados. Consulte el [esquema JSON](../memory-safety-scan-v1.schema.json).

Cada observación de `findings[].observations` indica su `analyzer` y lleva el `finding` completo, con la procedencia de los símbolos, la alcanzabilidad y las evidencias. Los grupos identifican una `property`, una `location` en la imagen cargada y el `scope` analizado. Propiedades o ámbitos distintos en una misma instrucción forman grupos separados.

| Estado del analizador | Significado |
| --- | --- |
| `completed` | El analizador terminó su inventario. Algunas propiedades pueden seguir siendo `UNKNOWN`. |
| `disabled` | El llamador eligió el otro analizador. |
| `canceled` | Un punto de control de cancelación detuvo el analizador. |
| `unsupported` | La entrada o la elevación recuperada no permitía el análisis solicitado. El resumen indica el motivo. |
| `budget_exhausted` | Un límite de elevación o de análisis acortó la cobertura. |
| `failed` | La solicitud o el analizador falló. El resumen incluye un diagnóstico. |

`coverage_complete` significa que todos los analizadores **seleccionados** terminaron su inventario dentro del presupuesto. `ok` significa que al menos un analizador terminó su pasada o produjo observaciones antes de detenerse. Cualquier hallazgo `UNSAFE` establecido produce el código de salida **2**, incluso si otro analizador se detuvo. Sin un hallazgo así, una observación no concluyente o un analizador seleccionado incompleto producen `UNKNOWN` y el código de salida **1**. En cualquier otro caso, el veredicto es `SAFE` dentro de las comprobaciones estáticas seleccionadas y el código de salida es **0**. Los errores de argumentos, de carga de archivos y de salida también devuelven **1**.

Cuando Audit llega a la pasada de memoria, `analyzers.audit.direct_read_initialization` cuenta las lecturas directas visitadas, cada una en exactamente una fila. Un `outside_or_unresolved` distinto de cero significa que Audit no pudo demostrar ni la inicialización de toda la lectura por el almacenamiento anterior ni que se tratara de una ranura de pila local, por ejemplo con almacenamiento del llamador o una dirección sin resolver. Puede acompañar a `SAFE` y a `coverage_complete: true`, y deja abierta la inicialización de esos bytes. Para las lecturas indexadas en tiempo de ejecución, `analyzers.audit.indexed_read_output` indica si los bytes se escribieron antes de la lectura y si llegan a la salida de la función.

## ELF de MIPS, PowerPC y RISC-V

El mismo comando `neverd scan` lee la arquitectura, el orden de bytes y la ABI del ELF. La CLI, el worker de escritorio y el SDK comparten esta selección.

| Destino ELF | Caso de control enlazado de lectura de pila |
| --- | --- |
| MIPS32r2 o32 y MIPS64r2 n64, big- y little-endian | `UNSAFE`: identifica la lectura sin inicializar y su función. |
| MIPS64r2 n32, big- y little-endian | `UNSAFE`: comprueba además la condición de palabra con signo de 32 bits en el registro de pila de 64 bits. |
| MIPS III o32, big- y little-endian | Un acceso que requiere traducción MMU en tiempo de ejecución produce `UNKNOWN` con `unresolved-memory-translation`. |
| PowerPC32 y PowerPC64 ELFv1/ELFv2, big- y little-endian | `UNSAFE`: identifica la lectura sin inicializar y su función. |
| RISC-V ILP32, LP64, ILP32D y LP64D, little-endian | `UNSAFE`: identifica la lectura sin inicializar y su función. |

Para reconstruir los casos de control enlazados, ejecute `python3 unittests/safety/fixtures/elf-profiles/build.py --clang clang --lld ld.lld --ppc64-ld powerpc64le-linux-gnu-ld` con Clang/LLD 22 y GNU PowerPC64 binutils 2.40. GNU ld proporciona los descriptores de función de ELFv1.

## Propiedad del montón y archivos de depuración asociados

Una llamada a `malloc` puede dejar su puntero en el registro de retorno de la ABI incluso en una función `void`. Una declaración coincidente permite que el análisis distinga esa fuga de una función que transfiere la propiedad a su llamador. En PE de x64 y ARM64, el análisis comprueba la identidad del PDB, la contribución de código del procedimiento y el tipo de retorno de CodeView. En un dSYM externo de Mach-O, la imagen y el archivo asociado deben coincidir en arquitectura y UUID de compilación; un mapa por sí solo aporta nombres. Si el contrato de retorno queda sin resolver, el análisis informa `UNKNOWN` para este patrón.

## Límites y evidencias

Un análisis usa una imagen cargada, una elevación nativa y un conjunto de hechos interprocedimentales y de sitios resueltos del catálogo. Cada analizador aplica sus presupuestos habituales de rutas, pasos, bucles, profundidad de llamadas, punto fijo y solucionador, y el análisis acepta opciones de símbolos, catálogo y presupuesto. Ctrl-C en la CLI o **Cancelar análisis** en el banco de trabajo solicita una parada cooperativa; la pasada en curso puede terminar antes del siguiente punto de control, y las evidencias del trabajo completado permanecen en el informe. El worker de escritorio informa de un error si una respuesta supera su límite de transporte de 8 MiB; para escribir un informe mayor, use `neverd scan program -o scan.json`.

El análisis no requiere ejecutar el destino ni instalar Lean. El informe de la versión 1 contiene solo observaciones estáticas y no emite certificados de prueba, por lo que las obligaciones sin resolver mantienen su veredicto `UNKNOWN`. Consulte [las evidencias compartidas y el piloto M3, #1675](https://github.com/NeverSight/NeverD/issues/1675).

## SDK

En C, llame a `neverd_session_scan_json(session, NULL)` para usar los valores predeterminados. Para elegir un solo analizador, inicialice `neverd_scan_options` a cero, establezca `struct_size` e indique `NEVERD_SCAN_AUDIT` o `NEVERD_SCAN_HUNT` en `analyzers`. Para sustituir el catálogo o los presupuestos, pase en `analysis` un `neverd_safety_options` prestado. La devolución de llamada opcional `cancel` y su `context` se prestan hasta el retorno. Libere el JSON con `neverd_free_string`. En Python, `Session.scan(analyzer="both")` devuelve el mismo informe como un mapeo, incluidos los resultados parciales. Consulte [los límites del análisis y los campos de evidencia](memory-safety.md).
