**Idiomas**: [English](../harness-tools.md) | [简体中文](../zh-CN/harness-tools.md) | [繁體中文](../zh-TW/harness-tools.md) | [日本語](../ja/harness-tools.md) | [한국어](../ko/harness-tools.md) | [Français](../fr/harness-tools.md) | [Deutsch](../de/harness-tools.md) | [Español](harness-tools.md) | [Italiano](../it/harness-tools.md) | [Русский](../ru/harness-tools.md) | [العربية](../ar/harness-tools.md)

[← Índice de documentación](README.md)

# Centro de herramientas y pasarela MCP de Harness

> [Guía en inglés](../harness-tools.md)

Registra cada programa una sola vez en Harness. Cada CLI externa solo necesita una entrada MCP para la pasarela, no una copia de la configuración de cada servidor. **Se comparte el catálogo, no los procesos ni los identificadores de solicitud.** No hace falta dejar abierta la ventana de Qt.

## Registrar una fuente

En `neverd-harness-gui`, abre **Ajustes del espacio de trabajo → General → Centro de herramientas** o inicia el programa con `--show-tool-center`. Elige un ejecutable local e introduce un argumento por campo sin comillas de shell. Para un complemento de proceso, selecciona su manifiesto y su [catálogo de herramientas](tools-layer.md). El registro no instala paquetes ni examina el proyecto.

La fuente queda habilitada, pero inicialmente nadie tiene acceso. Marca **NeverD Harness** (`agent`), **Clientes externos** (`external`) o ambos. Los cambios se guardan de inmediato. Sustituye las rutas del ejemplo: ambos podrán usar el servidor de documentación, pero solo Harness podrá usar el complemento de cálculo.

```sh
neverd-harness tools add-mcp docs -- /opt/docs/bin/server --stdio
neverd-harness tools add-plugin /opt/math/plugin.json --catalog /opt/math/tools.json --id math
neverd-harness tools grant docs agent
neverd-harness tools grant docs external
neverd-harness tools grant math agent
neverd-harness tools list
```

El archivo `tools.json` del directorio de datos de Harness guarda las fuentes y los permisos. No es el catálogo del complemento. Para aislar una configuración, indica el mismo directorio con `--data-dir` en la ventana, la CLI de gestión y la pasarela. El permiso abarca toda la fuente. Los clientes externos que usan ese directorio comparten el permiso externo.

## Conectar un cliente externo

Abre **Conectar clientes externos** en el centro de herramientas. Cada fila muestra la ruta del archivo de usuario y el estado del registro, sin probar la conexión. Pulsa **Actualizar** si cambias la configuración fuera de la aplicación.

Pulsa **Conectar** junto a tu cliente y reinicia ese cliente. Solo se registra `neverd` para tu cuenta. No se instala la CLI, no se inician herramientas ni se aprueban llamadas. Por ejemplo, `codex exec` aún puede requerir aprobación.

- Codex CLI: `~/.codex/config.toml` (o `$CODEX_HOME/config.toml`). Comprueba la entrada con `codex mcp get neverd`.
- Claude Code: `~/.claude.json` (o `$CLAUDE_CONFIG_DIR/.claude.json`). No se modifica el archivo `.mcp.json` del proyecto. Comprueba la entrada con `claude mcp get neverd`.

Otros archivos de usuario predeterminados:

- OpenCode: `~/.config/opencode/opencode.json` (`$XDG_CONFIG_HOME`, `$OPENCODE_CONFIG`)
- Grok Build: `~/.grok/config.toml`
- OMP (Oh My Pi): `~/.omp/agent/mcp.json` (`$PI_CODING_AGENT_DIR/mcp.json`)
- Cursor: `~/.cursor/mcp.json`
- Gemini CLI: `~/.gemini/settings.json`
- GitHub Copilot CLI: `~/.copilot/mcp-config.json` (`$COPILOT_HOME/mcp-config.json`)
- Qwen Code: `~/.qwen/settings.json`
- Kiro: `~/.kiro/settings/mcp.json`
- Windsurf: `~/.codeium/windsurf/mcp_config.json`
- VS Code: `Code/User/mcp.json`
- Claude Desktop: `Claude/claude_desktop_config.json`

La conexión, la prueba y la desconexión usan la ruta indicada en la fila. Si cambia, actualiza la lista y compruébala. Si OpenCode tiene tanto `opencode.json` como `opencode.jsonc`, el centro de herramientas no elige entre ellos. Indica la ruta absoluta del archivo deseado en `OPENCODE_CONFIG`.

Usa las mismas variables de entorno para Qt y el cliente. No se modifican archivos no válidos (incluido el JSON vacío o con comentarios), archivos o directorios enlazados simbólicamente ni archivos con varios enlaces físicos. Repetir el registro conserva las herramientas desactivadas y las reglas de aprobación. Si `neverd` apunta a otro servidor, añade la pasarela manualmente con otro nombre.

**Desconectar** solo aparece si el centro de herramientas registró la pasarela y no se modificó la entrada. Antes de eliminarla, Harness vuelve a leer el archivo y verifica la marca `NEVERD_HARNESS_REGISTRATION`, el comando y el directorio de datos. No modifica el otro cliente, los demás servidores ni los permisos de las herramientas. Reinicia el cliente afectado.

Las entradas manuales o antiguas sin marca no se gestionan, aunque coincidan. También se protegen las entradas personalizadas, desactivadas o en conflicto. Usa `codex mcp remove neverd` o `claude mcp remove --scope user neverd` solo si has verificado la entrada y quieres eliminarla manualmente.

### Historial de copias y vista previa

Antes de modificar el archivo al **Conectar**, **Desconectar** o **Restaurar**, Harness guarda una copia completa o anota que no existía. Por defecto conserva las 10 versiones más recientes de cada registro en `client-backups`, en el directorio de datos de Harness. También reconoce la copia única anterior. Si falla la copia, no escribe. Actualizar, previsualizar, probar la conexión o repetir una acción sin cambios no crea versiones.

Abre **Historial de copias** junto al cliente. Elige por fecha y acción, de la más reciente a la más antigua. Cada versión refleja el estado **anterior** a esa acción. Revisa la entrada `neverd` que se añadirá (`+`) o eliminará (`-`), pulsa **Restaurar** y reinicia el cliente. La vista previa omite los demás ajustes y las variables de entorno. Los servidores añadidos y los cambios posteriores se conservan. Para deshacer una restauración, elige «Antes de restaurar».

Si el archivo cambia tras la vista previa, actualiza y vuelve a comprobarlo. No se escribe si el estado coincide, la entrada está protegida, el archivo se borró a mano o la copia no es válida. Solo al deshacer el último cambio sin otras modificaciones se recuperan los bytes originales o se elimina el archivo creado por el Centro de herramientas.

En **Historial de copias**, elige entre 1 y 50 en **Copias que conservar** y pulsa **Guardar**. Si al bajar el límite se eliminarán versiones antiguas, revisa cuántas antes de confirmar. **Eliminar versión…** borra solo la copia elegida, incluso si es la última. **Borrar copias antiguas…** conserva solo la más reciente sin cambiar el límite. La eliminación es irreversible. Solo afecta a las copias de este registro, no a los ajustes del cliente ni a otros clientes. Si cambia la lista, revísala de nuevo.

**Mantén la copia en privado.** Puede contener credenciales. Base64 no es cifrado. No subas la copia ni la uses para sobrescribir toda la configuración actual.

### Resumen de copias

Abre **Conectar clientes externos → Resumen de copias**. Cada registro actual muestra el número de copias, la última hora local, el límite y el espacio ocupado. El total incluye el índice y los archivos que enumera, no archivos ajenos ni registros no disponibles. Incluso sin copias, la política puede ocupar algo de espacio.

Elige clientes o **Seleccionar todo**. **Fijar límite…** permite elegir de 1 a 50 copias incluso antes de la primera. **Borrar copias antiguas…** conserva solo la última de cada cliente sin modificar los límites. Revisa cuántas se conservarán y eliminarán y el espacio estimado que se liberará. Cancelar no escribe nada. **Aplicar cambios** vuelve a comprobar la selección. Si cambió el historial, actualiza y revisa de nuevo. La eliminación es irreversible y no modifica la configuración de los clientes.

**Restaurar varios clientes.** Selecciona los clientes y elige una versión para cada uno (por defecto, la más reciente). **Vista previa de restauración…** reúne los cambios de `neverd`. Se excluyen los clientes sin copias. Pulsa **Cancelar** para ajustar la selección. **Restaurar** vuelve a comprobar cada cliente y omite los conflictos, las coincidencias y los archivos o copias modificados desde la vista previa, sin detener a los demás. Antes de cada escritura se guarda una versión **Antes de restaurar**. Se conservan los cambios posteriores en otros ajustes. Revisa el resultado y reinicia solo los clientes restaurados.

**Deshacer un lote.** Abre **Historial de restauraciones**, elige un lote por fecha y cliente y pulsa **Vista previa al deshacer…**. Revisa juntos los cambios inversos de `neverd`. **Deshacer lote** solo afecta a las restauraciones correctas que aún no se han deshecho. Si hay conflictos, faltan copias, hubo operaciones posteriores en la puerta de enlace o cambió el archivo desde la vista previa, se omite ese cliente. Se conservan los demás servidores y los ajustes posteriores. Tras resolver un conflicto, vuelve a previsualizar el lote para reintentar los pendientes. Reinicia solo los clientes modificados.

El historial conserva los últimos 50 lotes con cambios, del más reciente al más antiguo. Guarda resultados, no el contenido de la configuración. Eliminar copias puede impedir deshacer una operación. Para restauraciones anteriores a este registro usa el **Historial de copias** de cada cliente.

**Deshacer de forma selectiva y recuperar tras una interrupción.** Antes de la vista previa, desmarca los clientes que quieras dejar intactos. Solo puedes elegir cambios correctos aún no deshechos. Si se interrumpe una restauración o su reversión, reinicia Harness y revisa el historial. Los 50 lotes más recientes pueden incluir intentos interrumpidos. Harness contrasta la operación pendiente con el archivo y la copia, sin repetir escrituras en el cliente. Revisa los resultados sin confirmar. Se omiten los pasos no iniciados.

**Cifrar copias…** es opcional. Confirma para cifrar las copias existentes de los perfiles actuales y todas las nuevas en este directorio de datos de Harness. Hasta entonces puedes leer las copias antiguas sin convertirlas. Quedan fuera la configuración activa, el historial y las copias antiguas de otros perfiles. Conserva la credencial del sistema y `client-backups/protection`: perder cualquiera de ellos puede impedir la lectura. En caso de bloqueo, desbloquea el almacén de credenciales y actualiza. Si se interrumpe la conversión, pueden quedar archivos sin cifrar. Termina con **Verificar cifrado…**. Sin la clave se bloquean los cambios en vez de guardar copias sin cifrar.

Una vez activado el cifrado, abre **Claves y transferencia** en el resumen de copias.

- **Crear clave de recuperación**: mientras tengas acceso, guarda un archivo `.ndkey` nuevo fuera del directorio de datos de Harness. Guárdalo en privado y separado de las copias. Quien tenga ambos podrá leerlas. Si pierdes la credencial del sistema, usa **Recuperar acceso** con la clave correspondiente y el archivo de protección intacto. No podrás generar una clave para descifrar las copias después de perder el acceso. En Windows puedes escribir directamente una ruta local como `D:\Offline keys\recovery.ndkey`. Usa un nombre de archivo nuevo y evita `..`.
- **Rotar clave de cifrado** vuelve a cifrar los historiales protegidos y crea un nuevo archivo de recuperación. Si se interrumpe, conserva el archivo nuevo y selecciona **Reanudar rotación**. Las exportaciones anteriores siguen necesitando su clave original.
- **Exportar copias cifradas** crea una carpeta nueva `client-backups` para los perfiles actuales. Transfiere por separado la carpeta completa y la clave. Activa el cifrado en el nuevo dispositivo y revisa la vista previa en **Importar desde otro dispositivo**. Se omiten los historiales existentes. La importación vuelve a cifrar las versiones con la clave local sin modificar la configuración. Revisa y confirma la restauración por separado: solo se añade o elimina la entrada gestionada `neverd` con las rutas locales. Se omiten los conflictos.

**Cambio de sistema.** Harness usa el llavero de macOS, DPAPI en Windows o Secret Service en Linux. En macOS, al cambiar la ubicación de un perfil de cliente, no modifiques la variable `HOME` de la cuenta. En Linux, comprueba que el servicio esté activo y desbloqueado en la sesión de escritorio actual. En Windows, copiar el directorio `credentials` no da acceso a otra cuenta. En ambos sentidos, usa la exportación cifrada y su archivo `.ndkey`, no la credencial del sistema. Tras importar, crea una clave de recuperación para el destino si aún no la tiene. Conserva el original hasta verificar la restauración.

**Comprobar la restauración en la interfaz.** El archivo `.ndkey` de origen desbloquea la exportación, no el historial local del destino. Para probar el proceso sin tocar tus perfiles, ejecuta `gh workflow run harness-native-backups.yml --ref dev`. La prueba maneja `neverd-harness-gui` con perfiles temporales en los tres sistemas, crea copias, rota la clave y recupera el acceso tras reiniciar sin la credencial del sistema. En los seis sentidos de transferencia comprueba que la importación no cambie los ajustes y luego abre la vista previa y confirma la restauración por separado.

**Selectores del sistema.** En «Claves y transferencia», elige dónde guardar un nuevo archivo `.ndkey` o abre uno existente. Al exportar, selecciona la carpeta superior; al importar, selecciona la propia carpeta `client-backups`. La prueba comprueba las rutas devueltas y que al volver a abrir el selector y cancelar se conserve la selección. Requiere AppKit en macOS, el cuadro de diálogo común de Windows o GTK 3 en Linux. El selector alternativo de Qt Quick no cuenta como prueba superada.

**Si el sistema pregunta si quieres reemplazar el archivo de clave**, cancela para volver al cuadro de guardado y elige un nombre libre. Aunque confirmes el reemplazo, el selector solo devuelve la ruta. Al crear una clave de recuperación o rotar la clave de cifrado, Harness impide la sobrescritura al aplicar los cambios y conserva intacta la clave anterior.

**Si se bloquea la operación.** Comprueba que la clave corresponda a la copia de seguridad. Guarda la clave con un nombre libre y exporta a una carpeta con permiso de escritura que aún no contenga `client-backups`. Las pruebas de la interfaz usan nombres con caracteres chinos, espacios, `#` y la cadena literal `%23`, y rutas de exportación de más de 300 caracteres. Verifican que una clave incorrecta no desbloquee el historial y que un nombre ya usado o la falta de permiso de escritura no alteren los archivos existentes, el historial ni la configuración de los clientes.

### Probar conexión

Pulsa **Probar conexión** en la fila que coincide con la pasarela. Harness inicia una nueva pasarela, completa el intercambio inicial de MCP y lee `tools/list`. Se muestran los nombres públicos y su origen (servidor MCP o complemento de proceso). Solo se inician fuentes activas con acceso externo. No se envían instrucciones al modelo ni `tools/call`.

El resultado indica si los nombres los confirmó el cliente, su módulo MCP o solo la pasarela. Harness busca el cliente en `PATH` y utiliza un perfil temporal que solo contiene esta pasarela. No instala paquetes ni copia tus credenciales.

- **Codex CLI, Claude Code, Grok Build, Cursor, GitHub Copilot CLI y Qwen Code** proporcionan los nombres directamente. Copilot usa una sesión sin conexión y Qwen lee el evento de inicialización del comando local `/about`.
- **OpenCode** envía las definiciones de herramientas a un proveedor local temporal que solo devuelve los nombres. Si no hay nombres disponibles, Harness comprueba la conexión con `mcp list`.
- **OMP (Oh My Pi)** utiliza el módulo MCP oficial. Tanto `bun` como `omp` deben estar en `PATH`, y `omp` debe apuntar al paquete instalado `@oh-my-pi/pi-coding-agent`. Con un ejecutable independiente sin el módulo, solo se muestran resultados de la pasarela.
- **Gemini CLI** usa Node.js y `@google/gemini-cli-core` instalado junto a la CLI. Sin este módulo, `mcp list` solo comprueba la conexión.
- **VS Code** abre una ventana temporal con un perfil y un directorio de extensiones independientes. Harness solo inicia `neverd` y lee los nombres publicados por `vscode.lm.tools`. Se necesita una versión de escritorio compatible (`code` en `PATH` o la aplicación en la ubicación predeterminada de macOS). La versión portátil también usa un perfil temporal independiente.
- **Kiro, Windsurf (Cascade) y Claude Desktop**: actualice `neverd` en su cliente habitual o reinicie el cliente. Repita la prueba sin desconectarse. Para los registros del centro de herramientas, Harness comprueba si una conexión activa solicitó la misma lista mediante `tools/list`. Esta comprobación también sirve de alternativa para VS Code. No se leen ni copian datos de inicio de sesión. Se confirma la lista enviada por la pasarela, **no** qué herramientas ha filtrado o autorizado el cliente. Si no hay coincidencias, solo se muestra el resultado de la pasarela.

**Compruebe los nombres en el cliente de escritorio.** Inicie sesión allí si se le solicita. Despliegue `neverd` en el panel de servidores MCP de Kiro, en la configuración MCP de Cascade en Windsurf o en el menú de conectores de Claude Desktop. Compare los nombres con el centro de herramientas y compruebe cuáles están habilitadas. Si Harness muestra `lab__stamp` y `math__square` pero el cliente deshabilita la segunda, cuente solo `lab__stamp`. El estado de conexión o un recuento no confirman los nombres. No cambie permisos para igualar las listas.

Para una prueba temporal, haga una copia de la configuración del cliente **antes de abrir la aplicación**. Utilice un perfil independiente y compruebe el directorio que realmente utiliza. En macOS, cambiar solo `HOME` no aísla Claude Desktop. Al arrancar, la aplicación puede reescribir las preferencias incluso antes de iniciar sesión.

Si no se puede consultar el cliente o la prueba falla, la ventana indica que los resultados proceden de la pasarela. Si la conexión funciona pero la lista está vacía, revisa el acceso externo y repite la prueba. Las políticas del proyecto y las aprobaciones siguen vigentes en las sesiones reales.

### Configuración manual

Elige **Conectar clientes externos → Copiar configuración**. La entrada generada incluye la ruta real de la CLI y el directorio de datos. Ejemplo para un cliente con formato `mcpServers` y el directorio predeterminado:

```json
{
  "mcpServers": {
    "neverd": {
      "command": "/opt/neverd/bin/neverd-harness",
      "args": ["gateway", "--stdio"]
    }
  }
}
```

En otros formatos utiliza el mismo ejecutable y la misma lista de argumentos. No uses `serve --stdio`, que es el protocolo privado del escritorio. [`gateway --stdio`](../../tools/neverd-harness/gateway/Gateway.cpp) solo publica herramientas MCP. No expone conversaciones, acciones del proyecto, credenciales del modelo ni la sesión de trabajo conectada. Tampoco reenvía recursos, plantillas de instrucciones ni tráfico HTTP.

## Recorrido de una llamada

```text
neverd-harness-gui ── serve --stdio ── manageTools ─┐
neverd-harness tools ──────────────────────────────┴─ ToolCatalog → tools.json

HarnessLoop                 ── agent    ─┐
MCP client → gateway --stdio ── external ─┴─ ToolHub ← ToolCatalog
                                             │
                                    NphTools / ToolRegistry
                                             │
                                  ┌──────────┴──────────┐
                             StdioMcpClient       ProcessActions
                                  │                     │
                              MCP server           NPH plugin
```

1. La ventana usa la conexión existente para llamar a [`manageTools`](../../tools/neverd-harness-gui/ui/ToolCenter.qml). Comparte con la CLI los componentes [`ToolCommands`](../../tools/neverd-harness/ToolCommands.cpp) y [`ToolCatalog`](../../tools/neverd-harness/runtime/ToolCatalog.cpp) para validar y guardar la configuración de forma atómica. Consultar la lista no inicia programas ni muestra sus argumentos.

2. [`ToolHub`](../../tools/neverd-harness/runtime/ToolHub.cpp) selecciona las fuentes habilitadas y autorizadas para cada consumidor y las registra en su instancia de [`NphTools`](../../tools/neverd-harness/runtime/NphTools.cpp). [`ToolRegistry`](../../lib/tools/ToolRegistry.cpp) fija los registros exactos por paso del modelo o conexión a la pasarela. La herramienta `search` del servidor `docs` aparece como `docs__search`. Los nombres largos o no portables reciben un sufijo hash. Usa el nombre publicado.

3. [`StdioMcpClient`](../../tools/neverd-harness/runtime/StdioMcpClient.cpp) inicializa el proceso, recorre las páginas de `tools/list` y reenvía `tools/call` conservando el esquema de entrada. El proveedor valida los argumentos. Se omiten las herramientas marcadas como destructivas o explícitamente no limitadas a la lectura. El adaptador de ND, [`AnalysisSession`](../../tools/neverd-harness/runtime/AnalysisSession.cpp), mantiene la comprobación de identidad del archivo y la lectura de recursos.

4. Para un [complemento de proceso](plugin-host.md), [`installProcessTools`](../../lib/tools/ProcessTools.cpp) vincula las acciones mediante [`ProcessActions`](../../lib/plugin/ProcessActions.cpp). Solo se admiten acciones `read` independientes, sin interfaz, con `context: "none"` y sin servicios obligatorios del anfitrión. El valor 9 se devuelve como `{"data":9}`. La cancelación pasa por NPH y cerrar un cliente solo detiene sus propios proveedores.

## Permisos y solución de problemas

**Comprueba el ejecutable, no solo sus anotaciones.** Los programas se ejecutan con tus permisos y sin aislamiento. Puede haber herramientas MCP disponibles sin anotaciones. Los argumentos se guardan localmente: no incluyas secretos. Los resultados pueden incorporarse a la entrada del modelo y al historial.

```sh
neverd-harness tools doctor
neverd-harness tools revoke docs external
neverd-harness tools disable math
neverd-harness tools enable math
neverd-harness tools remove math
```

- **Falta una herramienta:** comprueba el directorio, la activación y los permisos. Tras añadir una fuente u otorgar acceso, inicia otra ejecución de Harness o vuelve a conectar el cliente. Revocar el permiso, deshabilitar la fuente o cambiar su entrada bloquea las llamadas posteriores al comprobarlas, aunque el nombre siga en una lista anterior. No se deshace el trabajo iniciado.

- **Error de inicialización:** `doctor` comprueba archivos locales y cabeceras del catálogo, pero no negocia una conexión. Corrige o deshabilita la fuente indicada y vuelve a intentarlo. `remove` borra solo la entrada, no los archivos.

- **Pruebas de regresión:** tras compilar la CLI y los programas auxiliares con las pruebas activadas, verifica localmente el protocolo, los proveedores y el espacio de trabajo. No se necesita un modelo de pago.

```sh
ctest --test-dir build-harness -C Release --output-on-failure \
  -R '^NeverDHarness\.(gateway_protocol|tool_hub|client_registration|Interactions|Appearance)$'
```
