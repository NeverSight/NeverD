**Idiomas**: [English](../gui-plugins.md) | [简体中文](../zh-CN/gui-plugins.md) | [繁體中文](../zh-TW/gui-plugins.md) | [日本語](../ja/gui-plugins.md) | [한국어](../ko/gui-plugins.md) | [Français](../fr/gui-plugins.md) | [Deutsch](../de/gui-plugins.md) | [Español](gui-plugins.md) | [Italiano](../it/gui-plugins.md) | [Русский](../ru/gui-plugins.md) | [العربية](../ar/gui-plugins.md)

[← Índice de documentación](README.md)

# Plugins de proceso GUI

> Esta página resume la [guía en inglés](../gui-plugins.md). Conserva el administrador de plugins, el manifiesto, el protocolo de procesos, el ciclo de vida de las tareas, las vistas de resultados y los límites; los módulos GUI nativos, los ajustes de los menús contextuales, la importación de código generado y el recorrido por el ejemplo permanecen en la guía en inglés.

Los plugins de proceso GUI añaden comandos externos al banco de trabajo sin enlazar su código con NeverD. Un proveedor puede escribirse en cualquier lenguaje que implemente el protocolo descrito abajo. El banco de trabajo ejecuta los proveedores mediante [NPH](plugin-host.md), el host que también usa la CLI `neverd-plugin-host`, y ningún objeto C++ del motor ni widget de Qt cruza la frontera del proveedor. Esto es independiente de los [plugins nativos y de Python del motor](plugins.md).

## Administrador de plugins y tareas

Elija **Plugins → Administrador de plugins…**, después **Importar plugin…** y seleccione el manifiesto. El administrador lista los plugins instalados con su versión, el ajuste de habilitación guardado y el estado de activación; al seleccionar una fila se ven su ID estable, la ruta del manifiesto y los diagnósticos. **Desactivar** cancela el trabajo activo y el que está en cola y conserva la instalación, **Activar** enlaza una nueva generación del componente, **Reintentar activación** vuelve a leer un manifiesto reparado y **Desinstalar** olvida la instalación. Leer la lista nunca inicia un proceso proveedor. Los registros se recuerdan entre arranques, y `--process-plugin` (o `--plugin`) carga un manifiesto al iniciar.

**Tareas y resultados de plugins** vuelve a abrir el panel de tareas. Empieza oculto y se abre cuando se ejecuta un comando de plugin. El historial de tareas se agrupa por nombre de plugin e ID de plugin estable, y **Mostrar registro** muestra el registro conservado de la tarea seleccionada.

Un plugin GUI nativo puede, en cambio, montar sus propios Qt Widgets dentro del banco de trabajo: importe su `plugin.json`, selecciónelo y elija **Activar**. Activarlo carga el módulo, así que active solo módulos de confianza. La [cabecera del SDK de GUI](../../pluginsdk/gui/GuiPluginUi.h) declara el contrato `neverd.gui-ui.v1`; compile el módulo con la misma versión de Qt, la misma cadena de herramientas de C++, la misma arquitectura y la misma configuración de compilación que el banco de trabajo.

## Manifiesto v1

El esquema raíz es `neverd.gui-plugin.v1`:

| Campo | Contrato |
| --- | --- |
| `id`, `name`, `version` | ID único en minúsculas, nombre visible, cadena de versión del proveedor |
| `program` | Ejecutable con ruta absoluta, archivo relativo al manifiesto o nombre de ejecutable resuelto en PATH durante la importación |
| `arguments` | Matriz de cadenas explícita, nunca un comando de shell; el directorio de trabajo es el directorio del manifiesto |
| `queries` | Subconjunto declarado de `metadata/functions/disasm/decompile/cfg/xrefs/strings/bytes/imports/resolve/analysis_sections` |
| `icon` | Icono opcional del grupo de plugins: `builtin:extensions` o un archivo local relativo al manifiesto |
| `actions` | De 1 a 32 entradas con `id,title,context` y, opcionalmente, `context_menu,icon,parameters,timeout_ms` |

El `context` de una acción es `none`, `project`, `address` o `function`. Las acciones aparecen en el menú Plugins y en la paleta de comandos, y `context_menu:true` las añade a los menús contextuales del desensamblado y del código. Los ID de acción pasan a ser `plugin.<plugin-id>:<action-id>`. Los campos de parámetro tienen `id,title,type,default`; los tipos son `string` (hasta 4096 caracteres), `boolean`, un `integer` acotado y `choice` (hasta 32 cadenas distintas).

Límites: manifiesto de 64 KiB, 16 plugins instalados, 32 argumentos o definiciones de acción, 16 campos de parámetro, 8 jobs sin terminar y 64 filas de historial en memoria.

## Contexto capturado y consultas

`start.context` lleva la identidad del proyecto y, cuando están disponibles, la dirección actual, la función y el texto seleccionado. Un proveedor envía consultas de solo lectura declaradas con un ID de solicitud único, y el host las encamina al worker con la revisión exacta capturada ([protocolo del worker](../../tools/neverd-worker/PROTOCOL.md)). Las operaciones no declaradas fallan, no hay comandos de anotación, cambio de nombre, parche ni apertura, y como máximo puede haber 16 consultas pendientes. Un cambio de sesión o de proyecto deja obsoletos los jobs sin terminar y detiene a su proveedor.

## Protocolo de proceso v1

Los mensajes usan una longitud sin signo de cuatro bytes en big-endian seguida de JSON UTF-8, con un máximo de 1 MiB por trama. La salida estándar lleva solo mensajes del protocolo; use `log` o stderr para los diagnósticos. Todos los mensajes incluyen `protocol:1`.

1. El proveedor envía `{type:"hello",protocol:1}` en cinco segundos y no inicia ningún trabajo antes de recibir `start`.
2. El host envía `start` con `task_id,action,context,parameters,output_dir`.
3. El proveedor puede enviar `progress`, `log` o `query`; cada uno lleva `task_id`.
4. El proveedor envía exactamente un `result` o un `error` y termina. Un resultado solo se publica tras una salida correcta, un entramado completo, la titularidad de la sesión vigente y las comprobaciones de artefactos.

| Mensaje | Campos además de `protocol,type,task_id` |
| --- | --- |
| `progress` | `progress:{label,done?,total?}`; los contadores son enteros no negativos y `done≤total`; el total puede omitirse cuando se desconoce |
| `log` | `text`, hasta 8192 caracteres |
| `query` | `id,operation,payload` |
| `query_reply` del host | `id,reply`, donde reply es el sobre de respuesta del worker |
| `result` | `result:{views:[],artifacts?:[],image_addition?:object}` |
| `error` | `message` |

Un job puede llevar como máximo 10000 mensajes, 16 MiB de salida del protocolo y 64 KiB de registros y stderr combinados. El tiempo de espera predeterminado de una acción es de 60000 ms, y un manifiesto puede elegir entre 100 y 3600000 ms.

## Tareas y resultados

Los jobs se ejecutan en serie: `queued → starting → running → succeeded/failed`, con los estados terminales adicionales `cancelled`, `timed_out` y `stale`. La cancelación de la versión 1 termina el proveedor, mediante un objeto Job en Windows y un grupo de procesos aparte en Unix; no existe un mensaje de cancelación cooperativa. Cerrar un panel de resultados no cancela el trabajo.

Un resultado contiene como máximo 16 vistas: `text` (texto sin formato de hasta 262144 caracteres), `table` (hasta 16 columnas y 512 filas; Intro o doble clic siguen la dirección opcional) y `graph` (hasta 128 nodos y 512 aristas). Hasta 16 `artifacts` son registros `{title,path,sha256}` con rutas relativas al directorio del job. Los archivos pesan como máximo 64 MiB, sus bytes se comprueban antes de publicar y exportar, y una exportación copia a un archivo nuevo y verifica su resumen. Un proveedor puede ofrecer un `image_addition`, que el usuario importa con **Importar código a la imagen**; se aplica mediante la [API de secciones de análisis](analysis-sections.md).

## Desarrollo y verificación

Ayudante del proveedor y código fuente ejecutable: [SDK de GUI](../../pluginsdk/gui/README.md) y [Workbench Explorer](../../pluginsdk/gui/examples/workbench-explorer/README.md).

```sh
python -m unittest discover -s pluginsdk/gui/tests -v
python scripts/build.py build-gui --target neverd-gui-plugin-tests --parallel 4
ctest --test-dir build-gui -R '^NeverDGuiPlugins$' --output-on-failure
```

Las pruebas fuera de pantalla no establecen el comportamiento real del teclado, de los lectores de pantalla ni del empaquetado de plataforma en un escritorio real; eso requiere su propia cualificación.
