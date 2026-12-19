**Idiomas**: [English](../harness-architecture.md) | [简体中文](../zh-CN/harness-architecture.md) | [繁體中文](../zh-TW/harness-architecture.md) | [日本語](../ja/harness-architecture.md) | [한국어](../ko/harness-architecture.md) | [Français](../fr/harness-architecture.md) | [Deutsch](../de/harness-architecture.md) | [Español](harness-architecture.md) | [Italiano](../it/harness-architecture.md) | [Русский](../ru/harness-architecture.md) | [العربية](../ar/harness-architecture.md)

[← Índice de documentación](README.md)

# Arquitectura de NeverD Harness y del banco de trabajo

> [Guía en inglés](../harness-architecture.md)

**Esta propuesta no cambia la configuración predeterminada.** Se propone mantener una única distribución de escritorio con dos puntos de entrada. Inicia una investigación en Harness si la pregunta abarca varios archivos o sesiones. Abre directamente el banco de trabajo si ya sabes dónde buscar o quieres editar un proyecto. Para trabajar de forma independiente en una de las ventanas no debería ser necesario mantener abierta la otra.

## Componentes actuales

| Punto de entrada | Responsabilidad | Límites |
|---|---|---|
| `neverd-harness-gui` y `neverd-harness run` | Gestionar investigaciones que abarcan varios objetos, con objetivos, conversaciones, evidencias y propuestas revisadas. | El [entorno de ejecución de Harness](../../tools/neverd-harness/README.md) gestiona el proyecto. Ambos puntos de entrada usan la conversación seleccionada, sin compartir un proceso en ejecución. |
| `neverd-gui` y `neverd-harness-ui` | Examinar código, grafos, referencias y tipos. Consultar a Harness sobre la selección actual y saltar desde la respuesta a una dirección. | El [complemento](gui-plugins.md) es un cliente, no el entorno de ejecución. Tiene su propio chat. Al cambiar de proyecto se cancela la solicitud vinculada a la sesión. |
| `neverd`, `neverd-worker` y `libneverd` | Ofrecer análisis por línea de comandos, sesiones de worker y la semántica del código binario. | Harness normalmente lee los datos a través de un worker por objeto. El complemento del banco de trabajo consulta la sesión activa mediante un puente local. El modelo no define la semántica de las instrucciones. |

El [paquete de escritorio](../../tools/neverd-gui/PACKAGING.md) puede prescindir de Harness. Los dos clientes gráficos inician `neverd-harness serve --stdio` con modos de sesión distintos. Usar el mismo ejecutable no implica compartir conversación, bloqueo de escritura ni autorización.

## Compartir herramientas no implica compartir proyectos

En el [Centro de herramientas](harness-tools.md) se registran una sola vez los servidores MCP locales y los complementos de proceso que cumplen los requisitos. `ToolHub` usa la [capa Tools](tools-layer.md) existente para seleccionar las fuentes por separado para Harness y para los clientes externos. Ambos permisos están desactivados de forma predeterminada. Instalar un complemento en el banco de trabajo no otorga ninguno de ellos.

Los clientes externos usan `neverd-harness gateway --stdio` sin necesidad de abrir ninguna ventana. Comparten el catálogo, pero no los proveedores en ejecución, las credenciales ni las conversaciones. Para examinar un archivo de entrada concreto o una sesión del banco de trabajo compartida de forma explícita, usa [NeverD MCP](../../tools/neverd-mcp/README.md) con `--file` o `--attach`. Las dos vías de registro usan el nombre `neverd` de forma predeterminada. Si configuras ambas en un mismo cliente, asigna a la conexión directa otro nombre con `--name`.

## Propuesta para pasar de un entorno al otro

1. **Abrir las evidencias en su origen.** Hoy, el [botón de evidencias](../../tools/neverd-harness-gui/ui/EvidenceView.qml) solo transmite el identificador del objeto. Hay que localizar la evidencia guardada en el proyecto de análisis correspondiente. Reutiliza los [enlaces del banco de trabajo](gui.md) con el hash de la entrada, una dirección relativa verificada y la vista solicitada. Rechaza cualquier compilación distinta. Si hay dudas sobre el proyecto, pregunta al analista. Si no se puede verificar la ubicación o la revisión, muestra el registro histórico en vez de hacer suposiciones.
2. **Continuar en una investigación.** Permite que el analista elija el destino y vea de antemano la pregunta, la selección y las evidencias que va a transferir. Conserva el origen y el alcance. Nunca combines conversaciones privadas ni permisos solo porque dos objetos tengan el mismo hash. Si se cancela la operación, el destino debe quedar intacto.
3. **Revisar sin cerrar el banco de trabajo.** Actualmente, un chat vinculado a la sesión no puede usar `propose_change` y, para escribir de forma independiente, otro proceso necesita que el banco de trabajo libere el bloqueo. Reutiliza el proceso de cambio de nombre con revisión descrito en [#2206](https://github.com/NeverSight/NeverD/issues/2206). Muestra ambos nombres, la justificación y las evidencias. No guardes cambios ajenos a esta operación. Tras la aprobación, el proceso que tiene el bloqueo de escritura vuelve a comprobar la entrada, la revisión y el valor anterior, guarda una sola vez y devuelve un comprobante. Rechaza las modificaciones obsoletas. No repitas una escritura si desconoces su resultado ni deshagas un cambio si ha habido otras modificaciones desde entonces.

Por ejemplo, que una función solo acepte los valores 1 y 2 para un byte no demuestra que ese byte represente la «versión». Distingue la comprobación observada de su interpretación. Una referencia válida confirma la fuente, no la conclusión del analista.

## Criterios de aceptación y decisión de producto

Prueba el recorrido de ida y vuelta con un archivo de entrada renombrado, otra compilación, dos proyectos con bytes idénticos, una modificación intermedia y una respuesta perdida. Comprueba que un cambio rechazado deje el proyecto intacto, que uno aceptado pueda deshacerse cuando siga siendo el último del historial y que un cliente de la pasarela no obtenga acceso a la investigación.

Compara cuatro formas de analizar: solo con el banco de trabajo, con el asistente integrado, con un agente externo que use el mismo motor y con el espacio de trabajo de Harness vinculado al banco de trabajo. Mide el tiempo hasta obtener una respuesta correcta y verificada de forma independiente, el número de cambios erróneos aceptados, el tiempo necesario para retomar el trabajo al día siguiente y el coste del modelo. Presenta por separado los resultados de las tareas que afectan a una sola función y de las que abarcan varios objetos. Cambia el punto de entrada predeterminado solo si los resultados lo justifican. Esta propuesta no requiere un motor nuevo, un demonio global, un segundo proceso de escritura en el proyecto ni un instalador independiente.
