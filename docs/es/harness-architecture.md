**Idiomas**: [English](../harness-architecture.md) | [简体中文](../zh-CN/harness-architecture.md) | [繁體中文](../zh-TW/harness-architecture.md) | [日本語](../ja/harness-architecture.md) | [한국어](../ko/harness-architecture.md) | [Français](../fr/harness-architecture.md) | [Deutsch](../de/harness-architecture.md) | [Español](harness-architecture.md) | [Italiano](../it/harness-architecture.md) | [Русский](../ru/harness-architecture.md) | [العربية](../ar/harness-architecture.md)

[← Índice de documentación](README.md)

# Arquitectura de NeverD Harness y del banco de trabajo

> [Guía en inglés](../harness-architecture.md)

**Arquitectura implementada. El punto de entrada predeterminado no cambia.** Un único paquete de escritorio ofrece dos entradas independientes. Empieza en Harness para investigar varios archivos o sesiones. Abre directamente el banco de trabajo para consultar una ubicación conocida o editar un proyecto. Ninguna ventana requiere que la otra esté abierta.

## Componentes actuales

| Punto de entrada | Responsabilidad | Límites |
|---|---|---|
| `neverd-harness-gui` y `neverd-harness run` | Gestionar investigaciones que abarcan varios objetos, con objetivos, conversaciones, evidencias y propuestas revisadas. | El [entorno de ejecución de Harness](../../tools/neverd-harness/README.md) gestiona el proyecto. Ambos puntos de entrada usan la conversación seleccionada, sin compartir un proceso en ejecución. |
| `neverd-gui` y `neverd-harness-ui` | Examinar código, grafos, referencias y tipos. Consultar a Harness sobre la selección actual y saltar desde la respuesta a una dirección. | El [complemento](gui-plugins.md) es un cliente, no el entorno de ejecución. Tiene su propio chat. Al cambiar de proyecto se cancela la solicitud vinculada a la sesión. |
| `neverd`, `neverd-worker` y `libneverd` | Ofrecer análisis por línea de comandos, sesiones de worker y la semántica del código binario. | Harness normalmente lee los datos a través de un worker por objeto. El complemento del banco de trabajo consulta la sesión activa mediante un puente local. El modelo no define la semántica de las instrucciones. |

El [paquete de escritorio](../../tools/neverd-gui/PACKAGING.md) puede prescindir de Harness. Los dos clientes gráficos inician `neverd-harness serve --stdio` con modos de sesión distintos. Usar el mismo ejecutable no implica compartir conversación, bloqueo de escritura ni autorización.

Cada cliente recupera su propia conversación. [HarnessProcess](../../tools/neverd-harness/client/HarnessProcess.cpp) reúne todos los fragmentos de una actualización grande antes de mostrarla. El complemento solo recibe los campos del chat destinados a la interfaz. El protocolo privado de escritorio no es MCP. La pasarela y `neverd-mcp` comparten la [negociación de versión](../../tools/common/transport/McpProtocol.h), pero no las herramientas ni los permisos.

**Esfuerzo de razonamiento automático.** En modo automático, empieza la consulta con `ultrathink` para solicitar el nivel confirmado más alto en ese turno. Una cita no es una orden. En los demás casos, Harness evalúa localmente la tarea, el contexto y los resultados de las herramientas. Varias restricciones pueden justificar un esfuerzo alto sin consulta adicional; una traducción larga puede usar uno bajo.

Solo si la dificultad no está clara y hay al menos dos niveles disponibles puede haber **una evaluación adicional por turno, con posible coste**. Por defecto evalúa el modelo actual. Para usar otro del mismo servidor, abre `/advisor`, activa «Consultar al asesor para el esfuerzo automático» y guarda. Es independiente de la consulta automática. El modelo principal sigue respondiendo. Los niveles manuales omiten la evaluación; ni los reintentos ni las herramientas la repiten.

Solo se envían extractos de la pregunta actual y, si está disponible, de la pregunta anterior del usuario. La evaluación no usa herramientas y tiene un límite de 128 tokens de salida y 8 segundos. Si el nivel devuelto no es válido, se aplican las reglas locales. El reloj desglosa el tiempo y los tokens de la evaluación, ya incluidos en los totales. Para usar solo reglas locales, define `NEVERD_HARNESS_LOCAL_EFFORT_ONLY=1` al iniciar.

Si el primer paso pide expresamente usar `read_project_file` y están disponibles tanto la herramienta como el nivel habitual de conversación, una tarea que de otro modo sería ambigua empieza en el nivel habitual de conversación sin evaluación adicional. La interfaz muestra el motivo. Los resultados y fallos posteriores ajustan el nivel.

Si ya se conoce la ruta, Harness recomienda leer el archivo directamente sin buscarlo en paralelo. Si en una consulta de chat normal solo se han leído archivos del proyecto y todas las lecturas han tenido éxito, Harness pide al modelo que responda directamente si ya tiene datos suficientes. Puede seguir buscando datos que falten o realizar comprobaciones solicitadas. No se limita el número de llamadas ni se impiden búsquedas o reintentos. Añade `--baseline-cli PATH --paired-rounds 3` a la prueba de pago indicada abajo para comparar el modo automático híbrido de dos compilaciones en tres rondas, alternando el orden. `toolSteps` registra las categorías de herramientas por petición al modelo sin guardar los argumentos.

La prueba opcional de pago [`ChatEffort.py --study`](../../tools/neverd-harness/README.md#opt-in-text-quality-trials) compara los modos automáticos local e híbrido con cuatro niveles fijos mediante problemas de razonamiento y lecturas sucesivas de archivos. Verifica las respuestas, el contenido y el orden de lectura e incluye el tiempo y los tokens de la evaluación. Se evalúa la respuesta tal como se muestra. Si solo se pide un valor, se indica al modelo que no añada los cálculos en notas. Las notas que envíe siguen siendo visibles.

En comparaciones por pares, comprueba la respuesta visible y la secuencia de lecturas antes de medir la velocidad. Examina `judgeMs`, `answerMs` y `toolMs` por separado. Omitir la evaluación no siempre ahorra tokens ni acelera las solicitudes más lentas: un esfuerzo mayor puede prolongar la respuesta.

Compara `p90Ms` y `p95Ms` además de la mediana. `atOrAboveP90` incluye todos los turnos que alcanzan o superan el umbral. `answerAfterProgressMs` incluye generación y transmisión, no solo razonamiento. El informe por pares separa las tareas de texto y de archivos en `byWorkload`. No sumes `p90AnswerQueueMs` y `p90AnswerAfterProgressMs`: pueden proceder de turnos diferentes.

En `auto.vsBaseline`, compara los nuevos errores y los nuevos aciertos. Un `tokenDelta` positivo indica mayor consumo.

**Presupuesto de razonamiento basado en el historial (desactivado por defecto).** [`EffortBudget.py`](../../tools/neverd-harness/README.md#historical-effort-budget) compara mediciones calificadas sin conexión y no lee chats privados. Solo en una primera pregunta ambigua sin herramientas se puede sustituir la evaluación del modelo por `medium` o `high`. Deben coincidir el modelo, el endpoint y el límite de salida. Se conservan el nivel manual, el asesor activado, las solicitudes explícitas de razonamiento profundo y las cadenas de herramientas. La aplicación muestra el nivel y el motivo. La comparación por pares con `--history-budget` tiene coste. Descarte la propuesta si falla alguna respuesta o lectura obligatoria, o si no bajan tanto la latencia P90 como el total de tokens. Para probarla, asigne el contenido JSON validado a `NEVERD_HARNESS_EFFORT_BUDGET` solo para ese proceso. Reinicie sin la variable para desactivarla.

En cuatro rondas emparejadas con `morph-dsv41flash-1214`, ambas variantes lograron 20/20 en los turnos cuya decisión cambió. En ellos la latencia P90 bajó un 20,1 % y los tokens un 16,2 %. En los 80 pares, el consumo bajó un 4,1 %, pero la P90 subió un 7,4 %. Las dos diferencias en la puntuación estricta (78/80 frente a 80/80) ocurrieron en turnos con herramientas sin cambios de política. El experimento sigue desactivado.

**Latencia con razonamiento alto.** [`--high-budget`](../../tools/neverd-harness/README.md#high-effort-latency-study) calcula sin conexión un objetivo orientativo a partir de ejecuciones anteriores correctas. Conserva `high`, el límite de salida y las comprobaciones. La indicación solo se aplica a la prueba de texto aislada, no a los chats normales ni a las cadenas de herramientas. Las tareas lentas se fijan según la referencia anterior para comparar las mismas tareas en ambas variantes.

En cuatro rondas con `morph-dsv41flash-1214`, ambas variantes acertaron 7/8 en las tareas antes lentas, pero se perdió un acierto y se ganó otro. La latencia P90 (el máximo con ocho muestras) subió de 17,730 a 37,861 s y el consumo de 18 584 a 24 669 tokens. La prueba no superó los criterios. Auto sigue igual.

En el chat principal y en el lateral, debajo de la respuesta aparecen el nivel enviado en la última solicitud y el motivo. Si la primera elección fue distinta, pulsa el reloj para comparar. El valor predeterminado del proveedor indica que no se envió un nivel explícito. No se mide el razonamiento interno del modelo.

## Compartir herramientas no implica compartir proyectos

En el [Centro de herramientas](harness-tools.md) se registran una sola vez los servidores MCP locales y los complementos de proceso que cumplen los requisitos. `ToolHub` usa la [capa Tools](tools-layer.md) existente para seleccionar las fuentes por separado para Harness y para los clientes externos. Ambos permisos están desactivados de forma predeterminada. Instalar un complemento en el banco de trabajo no otorga ninguno de ellos.

Los clientes externos usan `neverd-harness gateway --stdio` sin necesidad de abrir ninguna ventana. Comparten el catálogo, pero no los proveedores en ejecución, las credenciales ni las conversaciones. Para examinar un archivo de entrada concreto o una sesión del banco de trabajo compartida de forma explícita, usa [NeverD MCP](../../tools/neverd-mcp/README.md) con `--file` o `--attach`. Las dos vías de registro usan el nombre `neverd` de forma predeterminada. Si configuras ambas en un mismo cliente, asigna a la conexión directa otro nombre con `--name`.

El inspector de evidencias usa el worker o proveedor MCP elegido a partir de la siguiente lectura. Las lecturas en curso conservan su origen. En el chat del complemento, una dirección escrita en la pregunta no basta para navegar. Hace falta una lectura completa y correcta con una dirección resuelta por el mismo worker aún conectado. El banco de trabajo vuelve a comprobar el proyecto, la sesión y la revisión. Las evidencias anteriores siguen disponibles para consulta. Un desensamblado vacío no ofrece un destino al que saltar. Se puede ir a una función sin referencias cruzadas si el worker confirma su dirección en la misma revisión.

Harness comprueba que las páginas de la instantánea sean consecutivas hasta el final declarado. Si hay un salto o la lectura termina antes de tiempo, solo conserva la parte inicial verificada y la marca como parcial. El inspector permite abrir el banco de trabajo y proponer un cambio de nombre solo para una [ubicación guardada y verificada](../../tools/neverd-harness/runtime/WorkbenchLink.cpp). El entorno de ejecución vuelve a leer las pruebas con cada acción. En un proyecto abierto, el usuario aprueba el cambio en el banco de trabajo correspondiente y este lo ejecuta.

Incluso sin el complemento de chat, el banco de trabajo anuncia en `get_info` las operaciones de `handoff` que admite. Harness comprueba que se admiten la operación y la consulta del comprobante antes de registrar la intención de escribir. Si al abrir sin conexión se recibe `project_locked` antes de escribir, el cambio de nombre sigue en estado `pending` para revisarlo en el banco de trabajo. Si se pierde la respuesta a una escritura en vivo, consulte el comprobante sin repetir la escritura.

## Flujo entre ventanas sin modelo

1. **Abrir la evidencia.** En el [inspector](../../tools/neverd-harness-gui/ui/EvidenceView.qml), consulte una función por nombre con el proceso nativo y ábrala en el entorno de NeverD. El [enlace](gui.md) usa la dirección relativa resuelta y la vista, no el texto de consulta. Elija el proyecto si movió el archivo o hay varias copias idénticas. Se rechaza otra compilación. Si no se verifica la ubicación o la revisión, se conserva la evidencia histórica.
2. **Devolver una observación.** Seleccione código, escriba la pregunta en el complemento y pulse ↗ en lugar de Enviar. Verifique investigación, conversación, dirección, selección e ID de evidencia. Al confirmar se añade al borrador sin llamar al modelo. Cancelar o cambiar de proyecto no transfiere nada. No se copian chats privados, credenciales ni permisos.
3. **Revisar un nombre.** Proponga un nombre desde la evidencia de entrada de la función. En Cambios, elija revisar en el entorno de trabajo. El chat adjunto no ofrece `propose_change`. El [comando revisado](https://github.com/NeverSight/NeverD/issues/2206) exige el proyecto correspondiente, guardado junto al archivo y sin cambios pendientes. Compare ambos nombres y la evidencia antes de aprobar. Resuelva las notas aparte y actualice la evidencia. Si pierde la respuesta, verificar el comprobante solo lee el historial y el nombre. Solo se deshace si coincide la última entrada.

Por ejemplo, que una función solo acepte los valores 1 y 2 para un byte no demuestra que ese byte represente la «versión». Distingue la comprobación observada de su interpretación. Una referencia válida confirma la fuente, no la conclusión del analista.

## Criterios de aceptación y decisión de producto

Prueba el recorrido de ida y vuelta con un archivo de entrada renombrado, otra compilación, dos proyectos con bytes idénticos, una modificación intermedia y una respuesta perdida. Comprueba que un cambio rechazado deje el proyecto intacto, que uno aceptado pueda deshacerse cuando siga siendo el último del historial y que un cliente de la pasarela no obtenga acceso a la investigación.

Compara cuatro formas de analizar: solo con el banco de trabajo, con el asistente integrado, con un agente externo que use el mismo motor y con el espacio de trabajo de Harness vinculado al banco de trabajo. Mide el tiempo hasta obtener una respuesta correcta y verificada de forma independiente, el número de cambios erróneos aceptados, el tiempo necesario para retomar el trabajo al día siguiente y el coste del modelo. Presenta por separado los resultados de las tareas que afectan a una sola función y de las que abarcan varios objetos. Cambia el punto de entrada predeterminado solo si los resultados lo justifican. Esta arquitectura no requiere un motor nuevo, un demonio global, un segundo proceso de escritura en el proyecto ni un instalador independiente.

Copie la [plantilla CSV en blanco](../../tools/neverd-harness/tests/fixtures/handoff-study-template.csv) para cada participante y asigne a cada uno un número de bloque anónimo distinto. Resuma los registros con [HandoffStudy.py](../../tools/neverd-harness/tests/HandoffStudy.py). Las mediciones ausentes se muestran como `NA`. No se incluyen resultados de pruebas con personas.
