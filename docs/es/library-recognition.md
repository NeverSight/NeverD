**Idiomas**: [English](../library-recognition.md) | [简体中文](../zh-CN/library-recognition.md) | [繁體中文](../zh-TW/library-recognition.md) | [日本語](../ja/library-recognition.md) | [한국어](../ko/library-recognition.md) | [Français](../fr/library-recognition.md) | [Deutsch](../de/library-recognition.md) | [Español](library-recognition.md) | [Italiano](../it/library-recognition.md) | [Русский](../ru/library-recognition.md) | [العربية](../ar/library-recognition.md)

[← Índice de documentación](README.md)

# Reconocimiento de bibliotecas y vistas de código fuente

> Esta página resume la [guía en inglés](../library-recognition.md); los detalles de cada fixture y los casos límite del plegado permanecen allí.

Los paquetes de características de bibliotecas adjuntan evidencias a funciones e instrucciones existentes y ofrecen identidades legibles y plegados reversibles del código fuente en HighC y LLVMC. El reconocimiento no sustituye ningún cuerpo de función, no añade un destino de llamada a una operación en línea, no cambia los argumentos de una llamada ni autoriza la reescritura del binario.

## Perfiles admitidos

El árbol fijado `signatures/features` contiene 59 reglas; su tabla de cobertura (`signatures/features/COVERAGE.md`), los manifiestos y las salidas de compilador archivadas registran orígenes, hashes, conjuntos de herramientas y configuraciones.

| Perfil | Operaciones (reglas) |
| --- | --- |
| libc++ `cc7be199`, Clang 22.1.6, arm64 Mach-O, C++17, O2 | `basic_string<char/wchar_t>` y `vector<uint32_t/uint64_t>`: size, empty, data, capacity (16) |
| MSVC STL 14.44.35207, x64 PE/COFF, `/MT`, C++17, O2 | los mismos accesores de cadena y de vector (16) |
| Cadenas ATL/MFC en el perfil MSVC, `StrTraitATL<ChTraitsCRT>` | construcción, copia, asignación, GetBuffer, ReleaseBuffer (10 reglas de bytes de función completa); length, empty, data (6 reglas de expresión) |
| ATL COM en el perfil MSVC, `CComPtr<IUnknown>` | construcción, copia, asignación, liberación, destrucción (6) |
| musl 1.2.5, Clang 22.1.6, x64 ELF | memcpy, memmove, memset, memcmp, strlen (5 reglas de bytes de función completa) |

Cada regla necesita evidencia independiente: un símbolo de miembro o un tipo de receptor autenticado con su disposición y flujo de datos (STL, cadenas ATL/MFC), la identidad del receptor con ranuras virtuales, guardas, almacenamientos y orden de AddRef/Release (COM), o patrones de bytes totalmente verificados (libc). Las reglas de CString y de libc solo declaran cobertura de función completa.

Los nombres genéricos de constructor, destructor y asignación de C++ no identifican por sí solos ninguna biblioteca, y una revisión de código fuente indica el origen de una regla, no la versión usada para compilar un objetivo. Otras disposiciones, asignadores o traits, `vector<bool>`, configuraciones de depuración o de refuerzo, otras arquitecturas, LTO y las imitaciones estructurales sin símbolos y sin identidad independiente del receptor quedan sin clasificar.

## Carga e inspección

Use un único archivo de características o la selección automática desde un árbol de firmas:

```sh
neverd funcs input.exe --auto --sig-base signatures --json
neverd decompile input.exe --func 0x140001000 \
  --sig-file signatures/features/rules/msvc-14.44.35207-x64-release-stl.json
neverd decompile input.exe --func 0x140001000 --llvm \
  --auto --sig-base signatures --json -o source-view.json
```

`decompile --json` devuelve `schema_version:1` y una matriz de páginas de código C. Exige `--func` y el lenguaje C predeterminado (con `--llvm` opcional), y no se combina con `--no-opt` ni con la desvirtualización. Límites: 2 MiB por página, 32 MiB por función y 64 MiB para el resultado JSON de la CLI; superar uno es un error.

En el banco de trabajo, abra el binario, elija **Archivo → Cargar archivo → Archivo de firmas FLIRT...** y seleccione un paquete de características `.json` o un archivo `.pat`. En los paneles C y LLVMC, el conmutador **Plegar código de biblioteca** muestra cada operación de biblioteca reconocida como un resumen de una línea; haga clic en un resumen o pulse + del teclado numérico para restaurar su código fuente. Copiar y exportar conservan el código fuente completo. Cargar otro paquete invalida el análisis y el estado de plegado, y un paquete rechazado conserva la última instantánea válida.

## Contrato de identidad y correspondencia

La sesión mantiene separados los nombres sin procesar, los nombres de enlace, los nombres para mostrar y los identificadores C emitidos. Prevalecen los nombres del usuario, seguidos de la información de depuración, los símbolos, las importaciones/exportaciones y los datos MAP del enlazador; una coincidencia única de función completa solo pasa a ser el nombre para mostrar cuando no existe un nombre con autoridad. El reconocimiento no genera una biblioteca de tipos de STL, así que las vistas informadas por PDB que mencionan tipos de registro externos como `vector` o `basic_string` siguen sin compilar por sí solas.

`neverd_resolve_addr` expone, de forma opcional, `display_name`, `linkage_name`, los orígenes del nombre y de la visualización, `recognition_state` y `library_annotations`; las listas de funciones, las referencias cruzadas, los grafos de llamadas y las páginas de código comparten esta identidad. Las consultas anteriores al análisis devuelven `pending`, no «sin coincidencia».

`neverd_ir_view_json` añade `function_identity` y `library_regions` a las páginas C. Una región lleva un ámbito (`whole-function`, `inline-expression`, `inline-region` o `call-site`), las apariciones originales, los hashes de regla, perfil y evidencia, y rangos de bytes UTF-8; las regiones de sitio de llamada llevan además la dirección `callee` original y `callee_identity`. Ninguna estructura de la ABI de C crece, y los clientes existentes pueden ignorar estos campos opcionales. Consulte el [protocolo del worker](../../tools/neverd-worker/PROTOCOL.md#ir-and-c-source-mapping).

Reconocimiento y plegabilidad son resultados distintos. Un plegado exige que cada aparición conservada esté asignada por completo al código fuente emitido y que la emisión marcada reproduzca el C ordinario byte a byte antes de publicar cualquier rango; las observaciones eliminadas o ambiguas siguen siendo desconocidas, y las regiones solapadas permanecen desplegadas salvo que una operación contenedora demostrada posea un plegado anidado. No se reclama el manejo de excepciones: objetivos de limpieza desconocidos, metadatos parciales y rutas de excepción no admitidas no pueden demostrar una política COM.

## Verificación

Compile y ejecute `NeverDLibraryRecognitionTests` y `NeverDSessionCAPITests` como se describe en la [guía de pruebas](testing.md). Consumen las salidas de compilador originales del repositorio de características y cubren los cinco perfiles, los casi aciertos, los conflictos, la prioridad de nombres y la asignación reversible al código fuente. El [recibo del consumidor](https://github.com/NeverSight/signatures/blob/c64a088bb107abbb3bdcc04fc1b69230badce7a3/features/consumer-tests.md) registra la revisión del motor probada, los recuentos exactos, los fallos de referencia y la cobertura omitida; que la matriz de perfiles pase no implica un agregado de pruebas en verde para todo el repositorio ni compatibilidad con una configuración de ejecución sin probar.
