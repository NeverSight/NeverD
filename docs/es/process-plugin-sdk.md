**Idiomas**: [English](../process-plugin-sdk.md) | [简体中文](../zh-CN/process-plugin-sdk.md) | [繁體中文](../zh-TW/process-plugin-sdk.md) | [日本語](../ja/process-plugin-sdk.md) | [한국어](../ko/process-plugin-sdk.md) | [Français](../fr/process-plugin-sdk.md) | [Deutsch](../de/process-plugin-sdk.md) | [Español](process-plugin-sdk.md) | [Italiano](../it/process-plugin-sdk.md) | [Русский](../ru/process-plugin-sdk.md) | [العربية](../ar/process-plugin-sdk.md)

[← Índice de documentación](README.md)

# SDK de plugins de proceso externos

> Esta página resume la [guía en inglés](../process-plugin-sdk.md). Conserva el ciclo de vida del proveedor, los límites del protocolo, las reglas de resultados y artefactos, los ejemplos incluidos y el comando de verificación.

Los proveedores externos son programas independientes. El ayudante de Python `pluginsdk/gui/neverd_gui_plugin.py` requiere Python 3.8+ y solo la biblioteca estándar. El nombre de manifiesto `neverd.gui-plugin.v1` se mantiene por compatibilidad. El protocolo de proceso no depende de Qt ni de Python embebido, así que cualquier lenguaje, incluido un ejecutable de C++ compilado aparte, puede implementar el mismo entramado.

## Ciclo de vida del proveedor

- El host lanza el ejecutable y la lista de argumentos del manifiesto sin usar un shell. Cada trama es una longitud de cuatro bytes en big-endian seguida de JSON UTF-8 con un anidamiento máximo de 64 niveles.
- El proveedor envía primero `hello` y después el host envía una invocación `start` capturada. El progreso, los registros, las consultas y sus respuestas llevan la identidad exacta de la tarea. A continuación el proveedor envía un único `result` y termina. `run(handler)` se encarga de este intercambio. Reserva stdout para las tramas del protocolo.
- La salida y la cancelación terminan todo el árbol de procesos del proveedor: su job de Windows o su grupo de procesos POSIX. Un descendiente POSIX que inicia su propia sesión o grupo queda fuera de ese árbol; si sigue reteniendo las tuberías del proveedor un segundo después de que este termine, la tarea falla.
- `Task` expone el contexto, los parámetros validados, el directorio de salida, el progreso, los registros, las consultas declaradas, los servicios y las suscripciones a eventos. Los fallos de consulta conservan su estado estructurado y su código de error. Las consultas obligatorias deben propagar los fallos; las secciones opcionales pueden informar de forma explícita una limitación de cobertura.

## Resultados y artefactos

Los resultados contienen vistas de texto, tabla o grafo y descriptores de artefactos. Los artefactos se resuelven dentro del directorio de salida de la tarea, usan rutas relativas y enlazan el resumen SHA-256 del archivo. Se rechazan las salidas hacia la raíz o hacia directorios hermanos, las salidas mediante enlaces simbólicos y las rutas de recibo reservadas, también con Python 3.8. Los candidatos de secciones de análisis siguen siendo operaciones de escritura explícitas del host según el contrato existente del SDK; un proveedor nunca modifica la entrada por sí mismo.

## Ejemplos independientes

- Workbench Explorer (`pluginsdk/gui/examples/workbench-explorer`) genera informes de funciones, tablas de instrucciones, vistas del CFG y artefactos exportables. Su manifiesto de desarrollo independiente muestra parámetros, progreso en segundo plano, gestión de fallos y candidatos para añadir imágenes.
- Host Observer (`pluginsdk/common/examples/host-observer`) descubre e invoca servicios del host y observa los eventos del contexto del proyecto.
- Tool Roundtrip (`pluginsdk/common/examples/tool-roundtrip`) aporta declaraciones de acciones y un llamador determinista para el consumidor de Tools, que suministran las capas independientes de Tools y de la CLI.

Cada script prepare copia su paquete de proveedor completo y registra el ejecutable exacto de Python, de modo que el ejemplo puede ejecutarse fuera del árbol de código fuente sin `PYTHONPATH` ni una instalación embebida del SDK. Las consultas de informe de Workbench necesitan un proyecto cargado, que aportan el worker y los adaptadores de GUI/CLI; el proveedor no enlaza el motor de análisis.

## Verificación

```sh
python -m unittest discover -s pluginsdk/gui/tests -v
```

`NeverDProcessPluginSDK` registra la misma suite en la compilación de pruebas de NPH. Ejecútala con cada intérprete admitido que califiques. La suite ejercita el entramado fragmentado, las identidades de tarea, los errores, los servicios y eventos, la contención de artefactos y la construcción de los informes de ejemplo, sin cargar el motor de análisis.
