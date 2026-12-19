**Idiomas**: [English](../plugin-host.md) | [简体中文](../zh-CN/plugin-host.md) | [繁體中文](../zh-TW/plugin-host.md) | [日本語](../ja/plugin-host.md) | [한국어](../ko/plugin-host.md) | [Français](../fr/plugin-host.md) | [Deutsch](../de/plugin-host.md) | [Español](plugin-host.md) | [Italiano](../it/plugin-host.md) | [Русский](../ru/plugin-host.md) | [العربية](../ar/plugin-host.md)

[← Índice de documentación](README.md)

# Host NPH de plugins de proceso

> Esta página resume la [guía en inglés](../plugin-host.md). Conserva los límites, los comandos de compilación y prueba, la extensión de capacidades de proceso, la línea de comandos y los límites actuales; las reglas de propietarios y leases, la semántica completa de servicios y eventos y el inventario de pruebas internas permanecen en la guía en inglés.

NPH es el entorno de ejecución de propietarios y tareas, independiente de Qt, para los plugins de proceso externos. Las interfaces C++ de `include/neverd/plugin` son interfaces internas del host, no una ABI binaria estable de plugins, y los plugins nativos y los plugins de Python integrados del motor conservan sus cargadores actuales.

## Límites

| Destino | Responsabilidad | Dependencias |
| --- | --- | --- |
| `neverd_plugin_host` | Árbol de propietarios, activación por etapas, identidades de registro exactas, leases de invocación, tareas, tuberías de proceso y cierre de procesos hijos | C++20, Threads y API de procesos del sistema operativo |
| `neverd_plugin_protocol` | Validación del manifiesto y de los parámetros, despacho de acciones, entramado, artefactos y recibos | NPH, nlohmann JSON, criptografía del sistema operativo (OpenSSL Crypto en Linux) |

Ninguna de las dos bibliotecas carga el motor de análisis, Qt ni LLVM. La semántica binaria y las modificaciones del proyecto siguen en manos del SDK y del worker. La validación del protocolo acepta vistas de texto, tabla y grafo, además de artefactos y candidatos de secciones de análisis; no instala ningún candidato en la imagen de entrada.

Las tareas capturan su contexto de proyecto, sus parámetros y su configuración en la admisión. El resolvedor compartido aplica, por este orden, los valores predeterminados del plugin, las preferencias del usuario, el perfil del proyecto y las sobrescrituras explícitas de la invocación, y después valida la configuración efectiva completa. Un proveedor de proceso intercambia tramas JSON UTF-8 acotadas y prefijadas con su longitud, y los descriptores de artefactos enlazan rutas relativas y resúmenes SHA-256 con el directorio de salida de la tarea.

## Compilación y verificación

Una compilación independiente pequeña prueba los propietarios y las tareas sin cargar el motor:

```sh
cmake -S lib/plugin -B build-plugin-host -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-plugin-host --parallel 4
ctest --test-dir build-plugin-host --output-on-failure
```

La compilación independiente de la CLI no busca Qt ni compila el motor de análisis:

```sh
cmake -S tools/neverd-plugin-host -B build-nph -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-nph --parallel 4
ctest --test-dir build-nph --build-config Release --output-on-failure
```

## Servicios y eventos

`Services` y `Events` son registros del host independientes de Qt, y `HostServices` adapta el contexto del proyecto y las operaciones de consulta existentes para los llamadores de la GUI, la CLI y Tools. Un servicio tiene un ID estable, una versión mayor exacta entera y positiva y una política de coherencia: `none`, `project` o `revision`. Las versiones coexisten y la resolución nunca recurre a otra versión mayor. La correspondencia de consultas integrada es `analysis.<query-name>@1`, por ejemplo `analysis.functions` y `analysis.disasm`, y `project.context@1` es una lectura explícita del estado actual que funciona incluso sin una entrada cargada.

Los eventos tienen un ID y una versión mayor exacta. Las fuentes integradas, todas en la versión 1, son `project.context_changed`, `project.revision_changed`, `selection.changed`, `task.changed` y `plugin.installation_changed`. Las notificaciones no ofrecen ningún contrato de persistencia, repetición ni confirmación de entrega.

### Extensión de capacidades de proceso

El manifiesto v1 existente acepta declaraciones opcionales `services` y `events`:

```json
{
  "services": [{"id": "project.context", "version": 1}],
  "events": [{"id": "task.changed", "version": 1}]
}
```

Extienden un manifiesto completo, y cada entrada exige exactamente `id` y `version`. Las declaraciones permiten llamadas y suscripciones, no permisos de sandbox del sistema operativo. Los proveedores envían tramas `type:host` con el ID de tarea o de solicitud, una operación y una carga útil de objeto, y las respuestas usan `type:host_reply`. Cada tarea puede mantener como máximo 32 suscripciones de eventos activas.

| Operación | Carga útil | Carga útil de la respuesta correcta |
| --- | --- | --- |
| `services.list` | `{}` | Descriptores de `services` y versiones declaradas en `missing` |
| `services.call` | Cadena `registration`, valor `payload` | Carga útil del resultado del servicio |
| `events.list` | `{}` | Descriptores de `events` y versiones declaradas en `missing` |
| `events.subscribe` | Cadena `registration` | Cadena `subscription` |
| `events.unsubscribe` | Cadena `subscription` | ID de suscripción y `active:false`; idempotente |

El `Task` de Python expone `services()`, `service(id, version=1, **payload)`, `events()`, `subscribe(id, version=1)`, `next_event()` y `unsubscribe(id)`. El [ejemplo Host Observer](../../pluginsdk/common/examples/host-observer/README.md) independiente muestra el descubrimiento, la lectura del contexto, la entrega de eventos y un informe exportado.

## Línea de comandos

Prepare el ejemplo Workbench Explorer y luego liste y ejecute sus acciones:

```powershell
python pluginsdk/gui/examples/workbench-explorer/prepare.py E:/plugins/workbench-explorer
neverd-plugin-host list E:/plugins/workbench-explorer/plugin-developer.json
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json context
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json background
```

La salida estándar lleva un registro JSON; el progreso, los diagnósticos y la ruta del recibo van a stderr. Los códigos de salida son 0 si todo va bien, 1 para una tarea de proveedor fallida o expirada, 2 para errores de configuración o de arranque y 130 para una cancelación. `--output` debe ser un directorio nuevo; sin él, la CLI crea uno bajo `neverd-plugin-results`. Sin worker ni entrada, solo pueden ejecutarse las acciones cuyo contexto requerido es `none`. El mismo manifiesto funciona también en la GUI, con idéntico esquema de comandos, parámetros y reglas de finalización.

El catálogo de instalación se gestiona sin interfaz:

```powershell
neverd-plugin-host plugins E:/plugins/catalog.json import E:/plugins/workbench-explorer/plugin.json
neverd-plugin-host plugins E:/plugins/catalog.json list
neverd-plugin-host plugins E:/plugins/catalog.json explain workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json disable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json enable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json remove workbench-explorer
```

Leer el catálogo no inicia ningún proveedor, una activación fallida guarda la intención solicitada junto con su diagnóstico, y la eliminación conserva los archivos del proveedor. `neverd-plugin-host tools <plugin.json> <tools.json> --output <new-directory>` acepta operaciones resolve, call, inspect, cancel y release en JSON Lines (véase [Tools](tools-layer.md)); las escrituras en el proyecto requieren `--allow-project-writes` y comandos declarados.

## Límites actuales

Esta serie implementa el alojamiento de plugins de proceso externos y la biblioteca Tools independiente de modelos. La negociación de paquetes nativos, el registro de pasadas LowIR, MedIR y HighIR y los proveedores de proyecto persistentes siguen siendo trabajo aparte. El entorno de trabajo gestiona manifiestos de proceso ([plugins de proceso GUI](gui-plugins.md)) y aún no descubre catálogos de Tools.

NeverD Harness y `neverd-harness gateway --stdio` usan la misma biblioteca Tools. En el [Centro de herramientas](harness-tools.md) de `neverd-harness-gui`, añada un plugin de proceso o un servidor MCP por stdio y conceda acceso por separado a Harness y a los clientes externos. Ninguno de los dos consumidores explora automáticamente los proyectos ni importa plugins desde el panel de tareas del entorno de trabajo.
