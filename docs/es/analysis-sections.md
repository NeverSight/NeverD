**Idiomas**: [English](../analysis-sections.md) | [简体中文](../zh-CN/analysis-sections.md) | [繁體中文](../zh-TW/analysis-sections.md) | [日本語](../ja/analysis-sections.md) | [한국어](../ko/analysis-sections.md) | [Français](../fr/analysis-sections.md) | [Deutsch](../de/analysis-sections.md) | [Español](analysis-sections.md) | [Italiano](../it/analysis-sections.md) | [Русский](../ru/analysis-sections.md) | [العربية](../ar/analysis-sections.md)

[← Índice de documentación](README.md)

# Añadir código o datos a la imagen de análisis activa

> Esta página resume la [guía en inglés](../analysis-sections.md). Conserva el modelo, el flujo en el banco de trabajo, la ABI de C con su ejemplo, los límites, las operaciones del worker, la CLI y los comandos de verificación; el relato de la regresión del listado y los detalles finos de cachés y persistencia permanecen en la guía en inglés.

Las secciones de análisis asignan bytes proporcionados por quien llama a una imagen nativa cargada. Reutilizan los segmentos, secciones y símbolos de `BinaryImage`, y después el decodificador existente, el análisis de funciones y la canalización LowIR → MedIR → HighIR → HighC, de modo que las importaciones, símbolos y globales originales siguen en la misma imagen. No interviene ninguna conversión a LLVM IR ni un decompilador nuevo.

Es una operación sobre la base de datos de análisis: no reescribe las cabeceras PE/ELF/Mach-O, no parchea las funciones originales, no reubica el código máquina suministrado y no exporta un binario modificado ejecutable. El productor debe codificar sus bytes para la dirección virtual solicitada, incluidas las referencias relativas al PC; `source_address` registra una procedencia declarada, no la equivalencia con la función de origen.

## Banco de trabajo

Abra un binario nativo y elija **Editar → Añadir sección de análisis…**. Seleccione un archivo binario sin formato, introduzca una dirección virtual hexadecimal sin usar, un nombre de sección y permisos (`r`, `rw`, `rx` o `rwx`), y declare opcionalmente una función que cubra los bytes. Si todo va bien, el banco de trabajo navega hasta allí y funcionan las vistas habituales de lista de funciones, desensamblado, CFG y pseudocódigo con F5. Si la validación falla, el diálogo permanece abierto con el diagnóstico del motor; los motores antiguos desactivan la acción y los proyectos de solo lectura no pueden añadir ni quitar secciones.

**Guardar** escribe los bytes y las declaraciones en `<input>.neverd/analysis-sections.json`, vinculado al SHA-256 de la entrada original, y **Archivo → Empaquetar base de datos** incluye este archivo auxiliar en el `.nddb`. Al abrir la entrada o el proyecto se restauran las secciones guardadas; un hash ajeno o una sección mal formada hacen fallar la apertura sin sustituir la sesión activa. Los bytes de la entrada no cambian, y **Recargar el archivo de entrada** descarta las adiciones sin guardar.

## ABI de C pública

Las declaraciones están en `include/neverd/sdk/NeverDCAPISession.h`, incluido por `NeverDCAPI.h`:

```c
int neverd_analysis_section_add(neverd_session_t session,
                               const char *description_json,
                               const unsigned char *data, size_t data_size);
int neverd_analysis_section_remove(neverd_session_t session, const char *name);
const char *neverd_analysis_sections_json(neverd_session_t session,
                                        int include_data);
int neverd_analysis_sections_import_json(neverd_session_t session,
                                        const char *state_json);
```

Añadir y quitar devuelven **1 si tienen éxito y 0 si fallan**; lea `neverd_last_error()` tras un fallo y libere las cadenas devueltas con `neverd_free_string()`. El puntero de bytes solo se toma prestado durante la llamada, y las llamadas sobre una sesión deben serializarse como el resto de ediciones de la imagen. Una sola adición declara de forma atómica una sección y cualquier número de funciones dentro de ella. Ejemplo para una sesión x64 ya cargada:

```cpp
const unsigned char Code[] = {
    0xB8, 0x07, 0, 0, 0, 0xC3, // mov eax, 7; ret
    0xB8, 0x1F, 0, 0, 0, 0xC3  // mov eax, 31; ret
};
const char *Description = R"({
  "schema": "neverd.analysis-section.v1",
  "name": ".recovered",
  "address": "0x140100000",
  "permissions": "rx",
  "functions": [
    {"name": "restored_first", "offset": "0x0", "size": 6,
     "source_address": "0x140001000"},
    {"name": "restored_second", "offset": "0x6", "size": 6}
  ]
})";
if (neverd_analysis_section_add(Session, Description, Code, sizeof(Code))) {
  const char *C = neverd_decompile(Session, 0x140100000);
  // Display/use C, then release it. Normal disassembly and CFG APIs also work.
  neverd_free_string(C);
}
```

Elija direcciones que la imagen real no use, y omita `functions` en una sección de datos. Los tamaños son números positivos de bytes, mientras que las direcciones, los desplazamientos y las direcciones de origen son **cadenas hexadecimales** que conservan los valores de 64 bits a través de JSON. Los rangos de función deben caber en los datos suministrados y no solaparse con otras declaraciones.

La consulta devuelve `schema: "neverd.analysis-sections.v1"` y una matriz `sections`; cada sección gana `size`, y un `include_data` distinto de cero añade `data_hex` y un `sample_sha256` raíz. Quite `size` y `data_hex` antes de pasar una descripción exportada a la adición, y pase aparte los bytes decodificados. `neverd_analysis_sections_import_json()` valida la exportación completa y su SHA-256 de origen y luego reemplaza de forma atómica las secciones activas; una sección posterior mal formada deja intacta la imagen en vivo. La ABI de C nunca lee ni escribe archivos auxiliares, así que la persistencia es explícita en el límite del llamador o del worker.

## Validación y límites

La validación cubre las colisiones de nombre y rango con segmentos y secciones asignados, el desbordamiento de direcciones y el ancho del destino, las cadenas de permisos, los conflictos de símbolos, los rangos de función y una primera instrucción decodificable; las entradas de AArch64 exigen alineación de cuatro bytes. Las arquitecturas admitidas son **x86, x64 y AArch64**; las demás fallan de forma explícita. Una función que supera la validación aún puede encontrar después semántica no admitida, que el análisis normal notifica con sus errores existentes.

Cada sesión permite como máximo 128 adiciones, 64 MiB de bytes materializados y 4096 funciones declaradas, sin relleno implícito de ceros ni desplazamiento en el archivo original. La eliminación se limita a las secciones creadas mediante esta API. La consulta de secciones informa de `materialized_sz` para esos bytes con independencia de `file_sz: 0`, de modo que los consumidores del listado distinguen el código o los datos añadidos del almacenamiento sin inicializar. Una edición correcta invalida las cachés de canalización, descubrimiento, cadenas y búsqueda, y una validación fallida no publica ningún cambio en la imagen. Un archivo PDB, DWARF o MAP que entre en conflicto con una sección se rechaza y deja la sesión intacta.

## Integración del worker y de la GUI

El worker expone tres operaciones:

| Operación | Carga útil | Resultado |
| --- | --- | --- |
| `analysis_sections` | `{}` | Descripciones de sección versionadas, sin bytes |
| `analysis_section_add` | Descripción más exactamente uno de `path` o `data_hex` | Metadatos actualizados |
| `analysis_section_remove` | `{"name":".recovered"}` | Metadatos actualizados |

`path` es una ruta UTF-8 a los bytes sin formato, hasta el límite de la sesión y fuera de IPC, mientras que el hexadecimal en línea sigue sujeto al límite existente de 8 MiB por trama. Las funciones por lotes usan la misma matriz `functions` que la ABI de C. Añadir y quitar requieren una sesión de escritura y publican una revisión; los rechazos conservan la revisión. `metadata.analysis_sections_supported` indica si el motor lo admite, así que los motores antiguos conservan sus operaciones de exploración. Los llamadores del lado de la GUI usan `Session::addAnalysisSection()` y `Session::removeAnalysisSection()`.

Las instantáneas del análisis en segundo plano llevan las adiciones activas, incluido el código sin guardar, al worker de análisis de solo lectura, en hexadecimal dentro de una sola trama del worker; las adiciones demasiado grandes para la trama hacen fallar el análisis en segundo plano con `budget_exceeded` antes de codificar ningún byte.

## CLI

La CLI independiente usa la misma biblioteca y el mismo archivo auxiliar que el banco de trabajo:

```powershell
neverd analysis-sections original.sys --json
neverd analysis-sections original.sys --add section.json --data restored.bin --json

# Each process restores saved sections before resolving names or addresses.
neverd sections original.sys --json
neverd funcs original.sys --json
neverd disasm original.sys --func restored_first --json
neverd decompile original.sys --func restored_first
neverd cfg original.sys --func restored_first --json

neverd analysis-sections original.sys --remove .recovered --json
```

`section.json` es la descripción `neverd.analysis-section.v1` mostrada arriba. Sin opciones de edición, el comando lista las adiciones; añadir necesita tanto una descripción como un archivo de bytes sin formato, y añadir y quitar son mutuamente excluyentes. Una edición correcta publica de forma atómica el archivo auxiliar de la entrada, y una fallida deja intacto el estado guardado.

La CLI adquiere el bloqueo de escritura del proyecto **antes** de restaurar el estado guardado, así que rechaza la edición mientras una GUI o un worker posea ese lease; los comandos de lectura no necesitan lease. Un `.nddb` existente sigue siendo su propia instantánea guardada, y este comando no lo crea ni lo edita.

## Verificación

`NeverDWorkerAnalysisSections` ejercita la biblioteca compartida real directamente y mediante IPC, `NeverDGuiAnalysisSections` maneja el diálogo de producción para añadir secciones contra el worker real, y `NeverDAnalysisSectionsCLI` ejecuta subprocesos reales de añadir, listar y quitar sobre PE32, PE64 y ELF para x64 y AArch64.

```sh
python scripts/build.py build --target neverd-worker neverd-gui-analysis-section-tests
ctest --test-dir build -R 'NeverD(WorkerAnalysisSections|GuiAnalysisSections|GuiUnits|GuiQueries)$' --output-on-failure

python scripts/build.py build --target neverd neverd-worker
ctest --test-dir build -R '^NeverDAnalysisSectionsCLI$' --output-on-failure
```
