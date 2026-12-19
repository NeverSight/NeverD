**Idiomas**: [English](../tools-layer.md) | [简体中文](../zh-CN/tools-layer.md) | [繁體中文](../zh-TW/tools-layer.md) | [日本語](../ja/tools-layer.md) | [한국어](../ko/tools-layer.md) | [Français](../fr/tools-layer.md) | [Deutsch](../de/tools-layer.md) | [Español](tools-layer.md) | [Italiano](../it/tools-layer.md) | [Русский](../ru/tools-layer.md) | [العربية](../ar/tools-layer.md)

[← Índice de documentación](README.md)

# Capa Tools: llamadas a plugins independientes de modelos

> Esta página resume la [guía en inglés](../tools-layer.md). Conserva la arquitectura, las reglas de registro y llamada, el registro de operaciones, el protocolo sin interfaz y los comandos de verificación; la semántica detallada de las continuaciones, la cancelación y el cierre permanece en la guía en inglés.

`neverd_tools` es una biblioteca C++20 situada sobre NPH. Descubre herramientas, congela un paso del consumidor, invoca registros de acción exactos, conserva los registros de operaciones y enruta las llamadas posteriores explícitas. No depende de Qt, de Harness, de un cliente de modelos ni del motor de análisis, y tanto `neverd-plugin-host tools` como `neverd-harness` usan el registro.

[Centro de herramientas y pasarela MCP de Harness](harness-tools.md) — Catálogo común de servidores MCP locales y complementos de proceso con permisos separados para Harness y los clientes externos

```text
neverd-plugin-host tools / NeverD Harness / MCP gateway
                         ↓
                 neverd_tools
       frozen sets, policy, call IDs, continuations
                         ↓
              NPH Actions / ProcessActions
       owner registrations, leases, Tasks, Process, Protocol
                         ↓
           process plugin / MCP server / ND worker
```

## Funciones implementadas

| Función | Implementación actual |
| --- | --- |
| Registro de herramientas | Recurso propietario de NPH y token de acción exacto; la activación publica todos los registros juntos |
| Descubrimiento | Esquemas, valores predeterminados resueltos, servicios necesarios, efecto, aptitud sin interfaz y motivo de no disponibilidad |
| Ejecución | Acción síncrona o asíncrona, progreso, inspección, cancelación cooperativa, datos validados y artefactos |
| Pasos congelados del consumidor | Generaciones exactas de herramienta y acción, valores predeterminados, configuración y contexto del proyecto |
| Continuaciones | Acción previa explícita más una operación padre correcta conservada |
| Deduplicación | Una operación activa por sesión de consumidor, paso e ID de llamada |
| Proveedor externo | Catálogo `tools.json` opcional que referencia acciones de manifiesto ordinarias |
| Adaptador de proyecto | La CLI lee a través del worker; los comandos de renombrado activados explícitamente usan el diario de revisiones |

El panel de tareas de la GUI aún no descubre los catálogos de Tools, y las cabeceras de C++ son interfaces de biblioteca del host, no una ABI nativa de plugins congelada.

## Registro y ejecución

[plugin/Actions.h](../../include/neverd/plugin/Actions.h), [plugin/ProcessActions.h](../../include/neverd/plugin/ProcessActions.h), [tools/ToolRegistry.h](../../include/neverd/tools/ToolRegistry.h) y [tools/ProcessTools.h](../../include/neverd/tools/ProcessTools.h) contienen las declaraciones de acciones, el adaptador de proveedores, el registro de herramientas y la instalación atómica del catálogo.

Registre los manejadores con `Actions::add(owner, definition, handler, error)` y las herramientas con `ToolRegistry::add({toolId, actionToken, continuationOf}, error)`. Los consumidores no pueden descubrir ni invocar una definición hasta que su componente se active, y `failActivation` retira solo los registros de ese componente.

`resolve(session, step, user, profile, error)` captura un conjunto de herramientas inmutable. El resolvedor de NPH aplica valores predeterminados → preferencias del usuario → parámetros del proyecto → parámetros explícitos de la llamada, y comprueba cada capa. Las entradas de proceso son los campos v1 existentes (booleano, entero, cadena y elección), y las palabras clave no admitidas del esquema de salida hacen fallar el registro.

`call(set, exactToolToken, callId, parameters, parentOperation, error)` comprueba la política vigente, los servicios necesarios, el propietario y el contexto capturado antes de la invocación de NPH. La política es una función del consumidor que se comprueba en la resolución y de nuevo en la admisión; el host nunca deduce la aprobación de un modelo a partir del texto de un plugin. Los tokens incluyen la identidad del host, de modo que un reemplazo con el mismo nombre no puede redirigir un conjunto antiguo. Todas las mutaciones y devoluciones de llamada se ejecutan en la secuencia de control de NPH, y los demás hilos publican las finalizaciones a través de su despachador.

## Operaciones y cancelación

- La clave `(consumer session, step ID, call ID)` se registra antes de que se ejecute el código del proveedor. Repetirla con datos idénticos devuelve la operación existente, datos distintos devuelven `call_conflict` y una clave nueva inicia una operación nueva.
- Los ID de operación llevan una identidad de ejecución nueva que toda solicitud sin interfaz debe repetir, y un registro ausente devuelve `outcome_unknown`. Ninguna escritura incierta se reintenta automáticamente.
- Una continuación necesita una operación padre correcta de la misma sesión de consumidor, y el contexto original debe seguir coincidiendo; por eso un informe en r0 sigue obsoleto tras una edición en r1.
- La cancelación es una solicitud: `cancelling` permanece no terminal hasta que el proveedor termina y llegan las respuestas de los comandos aceptados. Un proceso cancelado aún puede tener un recibo de renombrado correcto, y no se revierte nada.
- Cada job de proceso tiene su propio cursor de comandos, y el worker sigue siendo la autoridad en los conflictos de revisión y las confirmaciones duraderas.
- `ProcessActions::shutdown(done)` es asíncrono, así que mantenga vivos el host NPH, el despachador y el adaptador de servicios hasta que termine.

## Plugin externo y ejemplo sin interfaz

El paquete independiente [Tool Roundtrip](../../pluginsdk/common/examples/tool-roundtrip/README.md) inspecciona una ventana de instrucciones de entrada, aplica un nombre revisado mediante el comando de renombrado duradero del worker y verifica el nombre persistido con un informe nuevo.

```powershell
python pluginsdk/common/examples/tool-roundtrip/prepare.py E:/plugins/tool-roundtrip
python E:/plugins/tool-roundtrip/caller.py --host <bin>/neverd-plugin-host.exe `
  --worker <bin>/neverd-worker.exe --input E:/samples/test.exe `
  --function 0x140001000 --output E:/reports/tool-roundtrip-1
```

El llamador del ejemplo activa las escrituras en el proyecto, así que use una copia desechable de la entrada: los nombres y el historial del proyecto cambian, pero los bytes de máquina originales no. Para integrar otro llamador:

```text
neverd-plugin-host tools plugin.json tools.json --output <new-directory>
  [--worker <exe> --input <binary> --function <address> --address <address>]
  [--allow-project-writes]
```

La primera línea de la salida estándar es `event:ready`, con `runtime` y `context`. Envíe líneas JSON por la entrada estándar, cada una con `id`, ese `runtime` y `op`:

| `op` | Otros campos de la solicitud | Resultado |
| --- | --- | --- |
| `resolve` | `session`, `step` y, opcionalmente, `user` y `profile` | `set`, `tools[]` y `context` |
| `plugins` | Ninguno | Declaraciones instaladas, estado deseado y diagnósticos |
| `call` | `set`, `registration`, `call_id` y, opcionalmente, `parameters` y `parent_operation` | Instantánea de la operación en `value` |
| `inspect` | `operation` | Instantánea conservada, o desconocida |
| `cancel` | `operation` | Cancelación solicitada |
| `release` | `set` | Conjunto invalidado; operaciones conservadas |

Las notificaciones usan `event:operation` y `value`, y las respuestas conservan el `id` de la solicitud. Ctrl+C o el EOF de la entrada estándar detienen la entrada nueva y cancelan los proveedores mientras se vacían los comandos aceptados. Los directorios de salida deben ser nuevos, y los directorios de operación contienen artefactos verificados y un `receipt.json` atómico. Los proveedores siguen usando el protocolo v1 con tramas; solo el adaptador de acciones de proceso acepta el resultado `data` o los mensajes `command` declarados, y las respuestas usan `command_reply`.

## Verificación

Use el [perfil independiente de NPH](plugin-host.md):

```text
python scripts/build.py build-nph --target neverd-plugin-host neverd-tools-tests neverd-tools-process-tests --parallel 4
ctest --test-dir build-nph --build-config Release -R "^(NeverDTools\.|NeverDPluginHost\.|NeverDPluginCLI$)" --output-on-failure --parallel 4
python tools/neverd-plugin-host/tests/tools_worker_test.py <host> <worker> <engine-library>
```

`NeverDToolsWorker` usa el motor real, un plugin externo copiado, recibos de renombrado reales y la reapertura con relectura, y CTest lo registra cuando hay un worker real disponible. Windows está verificado; las rutas de Linux y macOS aún necesitan cualificación de plataforma.
