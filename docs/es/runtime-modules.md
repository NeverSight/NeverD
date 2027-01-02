**Idiomas**: [English](../runtime-modules.md) | [简体中文](../zh-CN/runtime-modules.md) | [繁體中文](../zh-TW/runtime-modules.md) | [日本語](../ja/runtime-modules.md) | [한국어](../ko/runtime-modules.md) | [Français](../fr/runtime-modules.md) | [Deutsch](../de/runtime-modules.md) | [Español](runtime-modules.md) | [Italiano](../it/runtime-modules.md) | [Русский](../ru/runtime-modules.md) | [العربية](../ar/runtime-modules.md)

[← Índice de documentación](README.md)

# Módulos binarios explícitos e información de depuración

> Esta página resume la [guía en inglés](../runtime-modules.md); los contratos completos, los límites y todas las operaciones permanecen allí.

`NeverDModules` gestiona un catálogo, independiente del formato, de archivos binarios y de depuración aportados por el llamante, y los archivos del sistema y los módulos construidos de forma privada usan la misma interfaz. La preparación es inmediata o diferida, la identidad de depuración se verifica de forma estricta, los mapeos del invitado son transaccionales y los recursos pueden repararse en paradas de CPU validadas. El SDK de C, la interfaz de Python y la CLI JSON Lines comparten un contexto de ejecución persistente para `buffer` y `linux-kernel`. Los adaptadores de controladores de Windows y de Ring3 se mantienen separados.

## Declarar y preparar las entradas

```json
{
  "base_directory": "D:/analysis-inputs",
  "module_defaults": {"load": "eager"},
  "modules": [
    {
      "id": "kernel",
      "image": "ntoskrnl.exe",
      "debug": {"kind": "pdb", "path": "ntkrnlmp.pdb"}
    },
    {
      "id": "support",
      "image": "support.sys",
      "load": "lazy"
    }
  ]
}
```

El [esquema de configuración](../../resources/modules/schema/modules.schema.json) rige este archivo. Un directorio base absoluto explícito resuelve las rutas relativas. El registro no accede a ningún archivo, por lo que los archivos pueden aportarse más tarde, y los campos desconocidos, los ID duplicados, las políticas no válidas y las declaraciones excesivas fallan antes de leer cualquier archivo.

`prepareEager()` prepara todas las declaraciones inmediatas como una única actualización del catálogo y no publica ninguna si falla alguna entrada. El `load` de un módulo sustituye al valor predeterminado, `eager`, y `lookupSymbol(id, name)` prepara su módulo bajo demanda; nada de esto mapea un espacio de direcciones del invitado ni ejecuta una inicialización. `reviseUnprepared(id, image, optionalDebug)` corrige una declaración cuya entrada nunca publicó una observación, `attachDebug` añade información de depuración a una observación existente, y `moduleOptionsFromFile(path)` lee un archivo JSON acotado cuyo `base_directory`, o en su defecto su directorio padre, resuelve las rutas relativas.

## SDK de C y CLI de módulos

Incluya [`NeverDCAPIModules.h`](../../include/neverd/sdk/NeverDCAPIModules.h). `neverd_module_set_t` es una identidad opaca de 64 bits local al proceso (cero no es válido y nunca se reutiliza) que no necesita sesión de decompilador ni emulación de CPU. `neverd_module_set_create_v1` toma una estructura versionada de tamaño exacto, `neverd_module_set_from_file` lee una configuración con nombre, y las demás operaciones (`add_json`, `revise_unprepared_json`, `prepare`, `prepare_eager`, `attach_debug_json`, `inspect_json`, `lookup_symbol_json`, `destroy`) llevan todas el prefijo `neverd_module_set_`. Un fallo devuelve cero o NULL con un diagnóstico UTF-8 propiedad del llamante (como máximo 64 KiB), los resultados JSON también son suyos (como máximo 64 MiB), y `neverd_free_string` libera ambos. Las operaciones concurrentes sobre un mismo catálogo informan de «ocupado».

```sh
neverd modules inspect /path/to/modules.json
neverd modules validate /path/to/modules.json
neverd modules lookup /path/to/modules.json --module=kernel --symbol=KdDebuggerDataBlock
```

La CLI solo llama a estas funciones: `inspect` informa de las declaraciones sin preparar las entradas, `validate` prepara las entradas inmediatas y `lookup` prepara solo la fuente consultada. El código de salida 0 significa éxito o encontrado, 1 una configuración no válida u operación fallida, y 2 una consulta correcta sin coincidencia; el JSON va a stdout y los diagnósticos a stderr.

## Identidad y vida útil de los archivos

La preparación lee bytes de origen acotados y conserva copias privadas de solo lectura, de modo que el análisis, las lecturas diferidas de símbolos y la ejecución futura comparten una misma instantánea. Reemplazar los archivos del llamante no modifica ninguna observación ya preparada, y las copias se eliminan junto con la última observación. `ModuleImage` expone los bytes originales, el `BinaryImage` inmutable, las identidades SHA-256 y el proveedor de depuración, y no posee ningún objeto de invitado, proceso, sesión, CPU ni SO, mientras que `ModuleInstance` aporta los enlaces propios de la ejecución. Los llamantes serializan las operaciones; no se ejecuta ninguna biblioteca del host ni se descarga ningún archivo.

## Archivos de depuración explícitos

`debug.kind` elige `pdb`, `dwarf` o `map`. Sin declaración, el módulo es solo imagen, y las rutas de compilación y los archivos vecinos nunca se buscan. Un archivo complementario declarado es la referencia y nunca recurre a otro formato: PDB usa el cargador de identidad PE/PDB compartido, DWARF dividido conserva la confianza en el archivo complementario, y MAP aporta nombres sin afirmaciones autenticadas de ABI ni de disposición. `attachDebug(id, input)` publica una nueva observación que comparte la instantánea binaria, y un adjunto fallido no cambia nada. `lookupSymbol()` devuelve una dirección de imagen original y la clase de símbolo, nunca una dirección de invitado elegida implícitamente, y los nombres ambiguos fallan. Los nombres de símbolos y la presencia de depuración nunca autorizan la ejecución nativa.

## Inspección y límites

`inspect()` y `moduleSetJSON()` nunca materializan entradas diferidas e informan de rutas, política de carga, estado de preparación, tamaños, hashes, formato, base original, identidad CodeView y capacidades del proveedor. `debug_loaded` significa que el proveedor se cargó, mientras que `debug_identity_verified` actualmente solo se aplica a un PDB coincidente. Los valores predeterminados son 256 módulos, 256 MiB por imagen, 512 MiB por archivo de depuración, 1 GiB de bytes de origen conservados y 1000000 observaciones de símbolos por consulta; `limits` puede fijar límites finitos hasta los techos del esquema, y el JSON de configuración se limita a 2 MiB.

## Instancias de módulos de ejecución

`NeverDEmulationModules` ofrece `ModuleBindings`, `ModuleBinding`, `ModuleInstance` y la ruta compartida de solicitudes de recursos, sin dependencia de Windows. Un enlace nombra un recurso, un ID de instancia, un nombre de invitado, un ámbito, un espacio de direcciones y una base y una extensión opcionales; declararlo no lee ningún archivo. `materialize(batch, builder)` prepara cada observación y cada plan de mapeo antes de publicar juntos la RAM, el estado de las instancias y las exportaciones, y `adopt(batch, validator)` permite a un entorno fijar observaciones sobre mapeos que ya posee. No hay cargador de SO predeterminado: el constructor del llamante se encarga de la reubicación, las importaciones, los privilegios y el conocimiento de los datos de ejecución. Una dirección de exportación obtenida con `lookupSymbol(instance, name)` o `lookupExport` es solo metadatos y no concede permiso de lectura ni de ejecución.

## Solicitudes de recursos y publicación

`requestModule`, `requestDependency` y `requestAddress` crean una solicitud pendiente por propietario de enlaces. Solo un rango declarado pero no mapeado que cubra el acceso nombra un ID de módulo, una dirección desconocida sigue siendo un `UnmappedCandidate` sin nombre de archivo supuesto, y la memoria totalmente mapeada, incluidos los fallos de protección, nunca se reclasifica como módulo ausente. `supply(token, batch, builder)` verifica propietario, versión y secuencia antes de cualquier E/S de archivo; un suministro fallido conserva la solicitud y el estado, uno correcto consume el token una sola vez, y las instancias mapeadas nunca se reemplazan. `resolveModuleRequest` ejecuta un resolutor una sola vez en un límite de parada y nunca inicia la ejecución, descarga archivos ni busca en directorios del host. `ModulePublicationPreparer` y `ModuleMappingFinalizer` permiten a un adaptador preparar metadatos y enlazar todo el lote, `ModuleExport::Forwarded` marca un destino externo resuelto por el entorno, y `AddressSpace::prepareMappings` publica los derechos finales sin un mapeo escribible temporal, mientras que una preparación fallida de origen, enlace o parche no publica nada.

## Paradas de recursos de CPU validadas

`BackendHooks::ResourcePause` es una política de admisión opcional y pura que no debe hacer E/S de archivo, resolver módulos ni ejecutar CPU. Solo un `ExecutionExitKind::ResourcePause` tipado, que llega después, publica la validación final del backend, y `ResourcePause` registra el fallo, el acceso, el `ResumePC` real, la clase de reinicio y la máscara completa de permisos requeridos. El adaptador de software Unicorn x64 admite los límites de obtención de instrucciones, las cargas enteras escalares MOV/MOVZX/MOVSX/MOVSXD y las iteraciones exactas de `REP MOVSB`, y las demás formas conservan su comportamiento actual. Mientras una pausa está pendiente, se rechazan las modificaciones de CPU y las instantáneas, y `ExecutionSession::acknowledgeResourcePause()` conserva un PC de continuación obligatorio que la siguiente ejecución debe usar. `ExecutionEnvironment::prepareExecution` completa los metadatos del adaptador, `ExecutionEnvironment::prepareCPUEntry` actualiza las proyecciones de SO de la RAM confirmada antes de cada entrada en la CPU, y `SessionModelHooks` añade un límite de admisión de SO independiente con `Stop`, `Emulate` y `Defer`.

En ARM64, Unicorn puede reanudar la lectura de instrucciones en una dirección alineada o reintentar una carga de un único entero con alineación natural mediante LDR o LDUR y sus variantes, sin actualizar el registro base.

## Política de tiempo a través de las pausas

`ExecutionBudget::create()` conserva la política de plazo absoluto, y `createWithTimePolicy(..., ExecutionTimePolicy::ActiveWork)` cuenta el trabajo activo acumulado mediante ámbitos `enterWork()`, de modo que los intervalos detenidos no cuestan nada. Los créditos de instrucciones y eventos persisten y nunca se reponen. No es un límite estricto de tiempo de reloj para callbacks arbitrarios del host.

## API C de ejecución persistente

[`NeverDCAPIExecution.h`](../../include/neverd/sdk/NeverDCAPIExecution.h) ofrece 15 exportaciones de ejecución independientes de las sesiones de análisis. La estructura `neverd_execution_options_v1`, de tamaño exacto, contiene `struct_size`, un identificador `module_set` válido y el `configuration_json` obligatorio, y una ejecución conserva su estado de origen después de que el llamante destruya ese identificador. La configuración tiene un `environment` explícito y controles `run` y `bindings` opcionales. El tipo `buffer` acepta bytes de instrucciones y de datos aportados por el llamante sin cargador de SO. Con [`linux-kernel`](../linux-kernel.md) se pueden ejecutar funciones del núcleo y módulos. Los tipos desconocidos producen un error.

```json
{
  "environment": {
    "kind": "buffer",
    "cpu": {"backend": "unicorn", "architecture": "x86_64"},
    "memory_limit": 1048576,
    "entry": "0x10000",
    "stop_pc": "0x10001",
    "stack_pointer": "0x80f00",
    "regions": [
      {"address": "0x10000", "size": 4096, "permissions": "rx", "bytes_hex": "9090"},
      {"address": "0x11000", "size": 4096, "permissions": "rx", "bytes_hex": "4889c84801d0c3"},
      {"address": "0x80000", "size": 4096, "permissions": "rw"},
      {"address": "0xa0000", "size": 4096, "permissions": "rw"}
    ],
    "invocation": {"stack_base": "0xa0000", "stack_size": 4096, "return_pc": "0x10001"}
  },
  "run": {"pause_stages": ["stopped"]}
}
```

Las regiones son rangos de RAM no vacíos, alineados a página y disjuntos, dentro del límite de memoria; sus `permissions` contienen letras `r/w/x/u` únicas, y `bytes_hex` inicializa un prefijo acotado. La creación mapea la RAM inicial pero no ejecuta nada. Alcanzar `stop_pc` produce la etapa `stopped` cuando está seleccionada, y el plan opcional de llamada finita necesita `stack_base`, `stack_size` y `return_pc`.

| Operaciones | Contrato |
|---|---|
| `create_v1`, `destroy` | Retener o liberar una carga de trabajo; las identidades obsoletas o de otro tipo fallan |
| `run_json` | Llevar la ejecución hasta su siguiente evento; un invitado fallido es un informe válido, mientras que un fallo de API devuelve NULL |
| `state_json`, `request_pause` | Pueden llamarse durante una ejecución; la pausa es cooperativa |
| `resume` | De Paused a Ready, sin ejecución ni reposición de cuota |
| `inspect_json`, `instances_json` | Instantáneas en parada del estado y de las instancias publicadas |
| `declare_binding_json`, `supply_json` | Declarar una instancia o suministrar el token retenido |
| `invoke_json` | Instalar una llamada acotada con una ABI explícita |
| `read_memory`, `write_memory` | Búferes acotados del llamante; las ejecuciones terminadas rechazan las escrituras |
| `lookup_symbol_json` | Devolver la dirección de invitado de una instancia mapeada; la ausencia de coincidencia sigue siendo un éxito |
| `command_json` | Validar un sobre de comando y despacharlo por las mismas primitivas |

Todos los nombres de operación llevan el prefijo `neverd_execution_`. Las entradas se toman prestadas durante la llamada, y los errores y resultados JSON son cadenas propiedad del llamante que libera `neverd_free_string`. Las demás operaciones concurrentes, incluido un destroy durante una llamada, devuelven «ocupado», mientras que `state_json` y `request_pause` omiten la protección de ocupado. Añadir una fuente mediante la API de módulos no cambia ninguna instancia del invitado ni reanuda ninguna CPU. El mapeador de búfer solo acepta imágenes de dirección de enlace fija, sin importaciones, reubicaciones ni solicitudes de rebase, y la política de SO para reubicaciones, importaciones y modelos pertenece a adaptadores registrados por separado. Con la emulación de CPU desactivada, las exportaciones siguen siendo enlazables e informan de que la ejecución está desactivada (consulte las [instrucciones de compilación sin la función](../testing.md#runtime-module-resources-and-persistent-buffers)).

## CLI de ejecución interactiva

```powershell
neverd execution E:\lab\execution.json --modules=E:\lab\modules.json
```

La CLI emite un registro `created` con su instantánea inicial en parada y luego lee un comando JSON por línea de stdin; `--modules` es opcional. Cada comando necesita un `id` no vacío y un `op`, y la respuesta lleva ese ID, `schema_version: 1`, `ok: true` y un objeto `result`. Los ID solo sirven para correlacionar respuestas y nunca sustituyen el token de la solicitud de recurso. Una operación fallida emite `ok: false` y una cadena `error` y conserva la carga de trabajo. La CLI reenvía los bytes originales a `neverd_execution_command_json`, de modo que solo el SDK se encarga de la admisión y el despacho.

| `op` | Campos adicionales |
|---|---|
| `state`, `pause`, `resume`, `run`, `inspect`, `instances`, `modules`, `quit` | Ninguno |
| `declare` | `binding`: un objeto de instancia de módulo |
| `supply` | `supply`: el `token` retenido y el lote `bindings` |
| `invoke` | `invocation`: el objeto de llamada finita descrito más abajo |
| `read` | `address`, `size` |
| `write` | `address`, `bytes_hex` |
| `lookup` | `instance_id`, `symbol` |
| `module_add`, `module_revise` | `module`: la misma entrada de origen que la API C de módulos |
| `module_debug` | `module_id`, `debug`: el descriptor explícito del archivo complementario |

Envíe cada comando dependiente después de recibir la respuesta anterior:

```json
{"id":"run-1","op":"run"}
{"id":"inspect-1","op":"inspect"}
{"id":"call-1","op":"invoke","invocation":{"entry":"0x11000","abi":"win64","arguments":[{"value":40},{"value":2}]}}
{"id":"call-run-1","op":"run"}
{"id":"quit-1","op":"quit"}
```

Con la configuración anterior, la función escalar Win64 sin procesar suma sus dos argumentos y devuelve 42. En un evento `awaiting_resource`, añada o corrija la fuente, envíe `supply` con el token exacto del evento y enlaces explícitos, y envíe después otro `run`.

Un `run` se ejecuta en un worker para que `state` y `pause` sigan disponibles, lo que significa que las respuestas pueden llegar desordenadas y deben emparejarse por ID. `quit` o EOF solicita una pausa cooperativa y libera ambos identificadores, sin reanudación ni reintento implícitos. El código de salida 0 indica una sesión de transporte correcta, así que lea el resultado del invitado en `result.state`; los errores de inicio o de E/S salen con 1, y los errores de comando recuperables hacen que la sesión termine con 2 al final.

## Protocolo JSON de ejecución compartido

El códec C++ [`ExecutionRunJSON`](../../include/neverd/emulation/ExecutionRunJSON.h) de `NeverDEmulationWorkload` es el límite de protocolo común de la API C persistente y de la CLI, y `executionRunOptionsFromJSON` solo decodifica opciones de control.

```json
{
  "limits": {
    "instructions": "200000000",
    "events": "1000000",
    "timeout_microseconds": "10000000"
  },
  "time_policy": "active_work",
  "instruction_quantum": 100000,
  "pause_stages": ["after-entry"],
  "memory_transfer_limit": 1048576,
  "enable_resource_pauses": true,
  "pause_unknown_addresses": true
}
```

La política de tiempo es `active_work` o `absolute_deadline`, y decodificarla ni crea ni reinicia un presupuesto. `executionSupplyFromJSON` acepta exactamente `token` y `bindings`, y el token se compone de `owner`, `version` y `sequence`. `guestInvocationFromJSON` exige una entrada explícita y una ABI escalar, que es `win64`, `linux_kernel_i386`, `linux_kernel_i386_cdecl` (todos los argumentos en la pila), `sysv_amd64` o `aapcs64`: un `instance_id` vacío selecciona una dirección absoluta del invitado, un valor no vacío convierte `entry` en una RVA, y los punteros a búfer usan `buffer` con un `offset` opcional. Todas las entradas miden como máximo 2 MiB; los campos desconocidos o duplicados, los números fraccionarios y el desbordamiento de uint64 fallan de forma explícita, y los campos sin signo aceptan enteros JSON o cadenas decimales/`0x`. Los codificadores devuelven `schema_version: 1` y escriben cada valor uint64 como cadena hexadecimal.

En el núcleo i386, cada dirección del invitado y cada posición de argumento ocupa 32 bits. Usa `{"u64":"0x1234567800000001"}` para pasar un entero de 64 bits y `"return_u64":true` en el objeto de llamada para combinar las dos palabras del resultado. El límite de 64 palabras incluye los registros que se omiten para colocar el par completo en la pila.

## Carga de trabajo persistente y entorno

[`ExecutionRun`](../../include/neverd/emulation/ExecutionRun.h) conserva una CPU, una `ExecutionSession`, el presupuesto, la tabla de instancias de módulos y un [`ExecutionEnvironment`](../../include/neverd/emulation/ExecutionEnvironment.h). El entorno posee los objetos de SO canónicos y el estado de fase, y solo el objeto de ejecución ejecuta la CPU, por lo que un entorno no debe sustituir hooks, lanzar otro bucle de CPU ni reconocer paradas de recursos. El objeto de ejecución valida al crearse el inventario de etapas y los `PauseStages` del llamante, y un `StageBoundary` solo pausa cuando está seleccionado. El ciclo de vida síncrono es:

- `create` inicializa el entorno una vez y devuelve `Ready`.
- `run` exige `Ready` y devuelve un evento `Paused`, `AwaitingResource`, `Completed` o `Failed`.
- `resume` cambia `Paused` a `Ready`.
- `supply(token, bindings)` o un `resolve` correcto cambia `AwaitingResource` a `Ready` sin ejecutar instrucciones del invitado.
- `Completed` y `Failed` rechazan la reanudación, el suministro y la modificación de la memoria del invitado.

Una preparación de archivo fallida conserva la acción pendiente y la solicitud, de modo que corregir la entrada no repite trabajo ya terminado. Una reparación correcta reconoce la parada y continúa en `ResumePC`, una entrada o un token no válidos conservan la solicitud para reintentar, y los fallos irrecuperables y los presupuestos agotados terminan la ejecución. `state` y `requestPause` son seguros para hilos, y cualquier otra llamada requiere serialización por parte del llamante.

## Llamadas finitas al invitado en una etapa elegida

`ExecutionRun::invoke(GuestInvocationRequest)` inicia una llamada mientras se está en pausa en una etapa elegida y devuelve `Ready` sin ejecutar instrucciones; `run`, el suministro de recursos, la pausa del usuario y `resume` la hacen avanzar después. La solicitud indica una `IntegerCallingConvention` explícita, una `Entry` absoluta del invitado o una `InstanceID` más una RVA, argumentos escalares, búferes acotados y límites finitos, y no se supone ninguna dirección de archivo ni ABI. `planInvocation` del entorno aporta una pila de RAM privada, ya mapeada, y un límite de retorno ejecutable, `beginInvocation` entra en un marco anidado y, en el retorno reservado, `finishInvocation` restablece la propiedad. El objeto de ejecución devuelve entonces `Paused` con `InvocationComplete` y un `GuestInvocationResult` que contiene el retorno escalar, los búferes y la contabilidad. Un fallo tras la instalación, un retorno desequilibrado, un límite agotado o un fallo terminal del invitado terminan la carga de trabajo en lugar de restaurar una instantánea de CPU anterior.

## Verificación

Compile con `NEVERD_ENABLE_CPU_EMULATION=ON` y `NEVERD_ENABLE_DRIVER_EMULATION=OFF` para ejercitar el límite de CPU independiente. `NeverDModuleTests` y `NeverDModuleCAPITests` cubren los recursos de archivo y el límite C puro, `NeverDExecutionRunTests`, `NeverDExecutionRunJSONTests` y `NeverDExecutionCAPITests` cubren la reanudación, las llamadas finitas y la admisión estricta de JSON, y `NeverDExecutionCAPIDisabledTests` y `NeverDExecutionSDKDisabledTests` cubren las compilaciones desactivadas. Estas comprobaciones no establecen un entorno de SO ni un entorno de ejecución Ring3.
