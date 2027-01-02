**Idiomas**: [English](../gui.md) | [简体中文](../zh-CN/gui.md) | [繁體中文](../zh-TW/gui.md) | [日本語](../ja/gui.md) | [한국어](../ko/gui.md) | [Français](../fr/gui.md) | [Deutsch](../de/gui.md) | [Español](gui.md) | [Italiano](../it/gui.md) | [Русский](../ru/gui.md) | [العربية](../ar/gui.md)

[← Índice de documentación](README.md)

# Banco de trabajo de escritorio de NeverD

> Esta página resume la [guía en inglés](../gui.md); la tabla completa de atajos, el comportamiento de los cuadros de diálogo y los casos límite se quedan allí.

El banco de trabajo de escritorio es una aplicación Qt Widgets con procesos `neverd-worker` independientes para la navegación y para los análisis costosos. Arranca con la disposición de un desensamblador interactivo clásico y conserva sus nombres de ventanas, menús y atajos predeterminados, con los colores Visual Studio Code Dark+ (predeterminado), Light+ y de alto contraste. La mayoría de los iconos son Codicons, los iconos de Visual Studio Code (CC BY 4.0, con crédito en «Acerca de NeverD»), cada uno pintado de un solo color sólido según el tipo de comando y adecuado al tema; los formatos de operando son contornos de JetBrains Mono NL; el cromo de los controles, los glifos de inicio rápido y el logotipo son de NeverD. Los workers enlazan la misma biblioteca compartida `libneverd` que la CLI mediante su ABI C pública, de modo que el análisis y la descompilación se quedan en la biblioteca y Qt solo presenta resultados y coordina solicitudes. Las solicitudes de código fuente y de grafo usan un worker desechable de solo lectura, por lo que una descompilación larga no retiene las solicitudes de la lista de funciones ni del desensamblado. La GUI no enlaza ni LLVM ni la CLI, y navegar no requiere ningún servicio de modelos.

## Compilación

Qt es opcional y solo se busca cuando `NEVERD_BUILD_GUI=ON`:

```sh
cmake -S . -B build -DNEVERD_BUILD_GUI=ON -DCMAKE_PREFIX_PATH=/path/to/Qt/6.12.0/platform
python3 scripts/build.py build --target neverd neverd-gui
```

Para un desarrollo rápido del escritorio, compile contra un motor compartido existente y de la misma versión:

```sh
cmake -S tools/neverd-gui -B build-gui -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.12.0/platform \
  -DNEVERD_ENGINE_LIBRARY=/path/to/libneverd.so
python3 scripts/build.py build-gui
ctest --test-dir build-gui --output-on-failure
```

| Uso | Línea de comandos (CLI) | GUI |
| --- | --- | --- |
| Analizar un binario | `neverd` | `neverd-gui` |
| Trabajar con proyectos Harness | `neverd-harness` | `neverd-harness-gui` |

Comandos cortos en `bin/`: `nd` y `nd-gui` para NeverD, `ndh` y `ndh-gui` para Harness (CLI y GUI, respectivamente). Windows usa scripts `.cmd` y macOS usa scripts para la interfaz gráfica. Los demás atajos son enlaces simbólicos relativos. Para omitirlos, configure con `-DNEVERD_COMMAND_ALIASES=OFF`.

En Windows, cada nombre lleva la extensión `.exe`. En macOS, abra `bin/neverd-gui.app` o `bin/neverd-harness-gui.app` en el directorio de compilación; los `NeverD.app` y `NeverD Harness.app` empaquetados llevan su worker dentro del bundle y mantienen los dos comandos de la CLI en `bin/`. Windows se distribuye como ZIP y Linux como archivo tar.xz; Debian y Ubuntu ofrecen además un `.deb` opcional, y Arch Linux un `.pkg.tar.zst` nativo. En Linux, ejecute `build-gui/bin/neverd-gui FILE` o use la entrada de escritorio instalada.

La compilación requiere C++20, CMake 3.24+, Qt 6.12+ (Core, Gui, Widgets, Network, Svg, Sql con su controlador SQLite, Concurrent y LinguistTools, más las cabeceras GuiPrivate y WidgetsPrivate) y Python 3.10+ para las pruebas y el adaptador MCP. La primera configuración descarga nlohmann/json 3.11.3 y KDDockWidgets 2.4.1 con resúmenes SHA-256 fijados. La CI de escritorio fija Qt 6.12.0; consulte la [guía de empaquetado](../../tools/neverd-gui/PACKAGING.md#qt-baseline) para los parches de seguridad necesarios, y distribuya la compilación exacta de Qt que se usó para compilar las cabeceras privadas. En Windows, establezca `NEVERD_ENGINE_LIBRARY` en la DLL de ejecución y `NEVERD_ENGINE_IMPLIB` en su biblioteca de importación `.lib`. El worker por sí solo se compila sin Qt con `NEVERD_BUILD_WORKER=ON` o configurando `tools/neverd-worker` de forma independiente.

## Apertura de archivos

Abra un binario o un proyecto con **Archivo → Abrir**, o suelte un archivo sobre el inicio rápido, el banco de trabajo o una vista flotante. El archivo de origen permanece en su sitio. No se aceptan URL web. **Archivo → Nueva instancia** inicia otro banco de trabajo con su propio worker. Un archivo que otro banco de trabajo tiene abierto no se abre dos veces, porque su bloqueo de escritura lo limita a un solo banco de trabajo. Si ya hay un programa abierto, al abrir otro mediante **Archivo → Abrir**, los archivos recientes o arrastrándolo y soltándolo, se inicia por defecto un banco de trabajo aparte, como en IDA. El actual conserva los cambios sin guardar; **Abrir otros archivos en una nueva instancia** en **Opciones → General** lo desactiva.

Seleccione **Ver → Herramientas de revisión**. En **Inicio rápido**, elija **Ir** o pulse **Esc** para entrar en el banco de trabajo sin abrir un archivo. Se abren en pestañas acoplables, sin sustituir el programa actual ni abrir ventanas independientes. Al cerrar una pestaña, solo se oculta. Use el mismo menú para volver a verla. También puede soltar archivos o carpetas locales en el inicio rápido o en el banco de trabajo:

- **Inspector de objetos**: si no hay ningún proyecto abierto, suelte un único archivo `.o`, `.obj`, `.a` o `.lib`, o una carpeta de artefactos. Para cargar un archivo objeto como programa, use **Archivo → Abrir**.
- **Revisión de paquetes sin conexión**: al soltar `package.json`, `package-lock.json`, `npm-shrinkwrap.json` o un archivo TAR, TGZ o ZIP, solo se muestra una vista previa. No se guarda nada automáticamente. Un archivo `.ndreview` permite consultar una revisión guardada sin aplicar sus decisiones hasta que confirme la restauración.
- **Comparar binarios**: suelte a la vez dos archivos distintos, por ejemplo dos archivos `.o`. El primero ocupa el campo **Principal** y el segundo, **Secundario**. Compruebe el orden y pulse **Comparar** para iniciar la comparación.
- **Grafo de comparación de versiones**: suelte uno o varios informes `.nddiff` o un solo grafo `.ndlineage`. Para restaurar una comparación concreta, seleccione las dos entradas originales en la pestaña **Comparación binaria**, suelte allí un archivo `.nddiff` y pulse **Reabrir comparación**.

**Intercambiar lados** cambia las rutas, formatos y direcciones base. En las listas, **F8** y **Shift+F8** recorren los cambios del par de funciones de forma circular. **Solo diferencias** compara los valores completos y oculta los campos iguales en ambos lados.

**Añadir al grafo de versiones** abre la comparación guardada sin enviar los borradores.

En la revisión de paquetes sin conexión, los controles de evidencia aparecen tras capturar lo previsualizado. El nombre del archivo sugiere el formato del contenedor o del manifiesto. Comprueba la selección antes de inspeccionar un archivo comprimido o evaluar un manifiesto. Previsualizar otro paquete no altera el informe actual.

Tras comparar los binarios, seleccione un par de funciones. Las dos listas de instrucciones se desplazan juntas. En los informes guardados, **Comparar instantáneas** muestra ambos lados del informe seleccionado. En la evaluación de un paquete, seleccione un resultado para ver **Detalles** o el JSON. Use **Entradas** para volver a mostrar los ajustes.

Los detalles de la revisión se abren en la misma pestaña de comparación. Pulse **Volver** o Esc para retroceder una página. El borrador se conserva sin enviarse.

Arrastre un archivo de [Lua](lua-recovery.md), [Java](jvm-recovery.md) o [Python](python-recovery.md) al inicio rápido o al banco de trabajo. En un JAR o paquete de Python, elija el miembro encima del desensamblado. Seleccione una función a la izquierda: **Bytecode** muestra las instrucciones originales de la máquina virtual y **Pseudocódigo** el código fuente recuperado. Si hay correspondencia entre líneas, al seleccionar una se localiza la otra. Los archivos fuente se muestran tal cual, sin generar bytecode. Al cerrar el documento se restaura la disposición anterior.

Suelte también módulos WebAssembly o ensamblados .NET CLI en la ventana principal. Elija la función o el método a la izquierda para ver las instrucciones originales en el centro y el código C recuperado (no C#) a la derecha. Si no se recupera el código, se muestra el diagnóstico. Las DLL nativas se siguen abriendo como imágenes nativas.

Para archivos web UTF-8 locales (`.js`, `.mjs`, `.cjs`, `.html`, `.htm`, `.css`, `.jsx`, `.tsx`), se muestra el original en el centro y el fragmento elegido a la derecha. El lector sin conexión puede separar funciones JavaScript de nivel superior y scripts incrustados en HTML. Si no puede hacerlo, el texto completo sigue disponible. No ejecuta páginas ni descarga scripts. En el chat, retire la etiqueta para omitir la selección. Pulse el número de una referencia para previsualizarla y ábrala en el área de trabajo para ir a la línea sin perder el borrador.

Si la sintaxis de un archivo `.js` no es válida como script clásico, el lector prueba la de los módulos ES. A la derecha se muestra la primera sección disponible con la numeración original. Selecciona el nombre del archivo para verlo entero.

Pulsa `G` en cualquiera de los paneles para ir a un número del margen. En el código fuente, introduce la línea que se muestra, que en un fragmento web es la del archivo original. En las instrucciones de la máquina virtual, el PC decimal debe corresponder a una instrucción de la función actual. Usa `Ctrl+P` para filtrar funciones, las flechas para recorrerlas e Intro para abrir la selección. Con `Ctrl+F` puedes filtrar nombres en la lista de funciones o buscar texto en el panel de código activo. Atrás y Adelante restauran ambos cursores incluso al cambiar de miembro dentro del mismo JAR o paquete de Python. Si ya no se puede verificar el destino, la vista y el historial se mantienen intactos.

Al abrir una referencia de código, solo pasa al frente la pestaña o el panel flotante de destino. Si solo hay código fuente o solo hay instrucciones, el chat del área de trabajo usa la posición del panel con contenido.

En **Inicio rápido**, el icono indica el formato del archivo. Salvo en los proyectos, el formato se reconoce por la cabecera. Si no se reconoce, aparece `BIN`. En el menú **Archivo** y en el selector de archivos, los iconos solo se basan en la extensión.

Haga clic con el botón derecho en un archivo reciente y elija **Borrar historial**. Tras la confirmación, solo se borran las rutas y las fechas de apertura, no los archivos.

Si la lista está vacía, Intro elige **Nuevo**. La marca de Intro indica la acción predeterminada; pasar el puntero por otra acción no la mueve.

**Aplicar las firmas incluidas al abrir un archivo** está desactivado por defecto en **Opciones → General**. Al activarlo, se usa el árbol resuelto: primero `signature/` junto al ejecutable, luego `NEVERD_SIGNATURE_DIR` y, solo en paquetes de macOS firmados con certificado, el directorio de datos del usuario. Si falla la carga, el archivo se abre de todos modos. La carga manual sigue disponible.

**Archivo → Cargar archivo → Aplicar las firmas incluidas** aplica al instante el mismo árbol al archivo abierto, sin elegir un directorio. El menú contextual de la ventana de funciones también lo ofrece, sobre una fila o debajo de las filas. Si falta la biblioteca, el diálogo muestra el destino antes de descargar: `signature/` junto al programa o la `.app`, o Application Support del usuario solo para paquetes de macOS firmados con certificado. Muestra la fase, los bytes recibidos y el porcentaje si se conoce el tamaño total. Se puede cancelar la descarga, reintentar si falla o continuar la extracción en segundo plano.

Una captura PE sin los datos finales de TLS o de certificado se carga informando de los metadatos no disponibles; los metadatos de entrada o de importación inutilizables se notifican en **Salida**, y un punto de entrada desconocido se abre en una región de código asignada para navegar, sin reconstruir el OEP del programa. Las rutas locales usan UTF-8 en todas las plataformas, de modo que los nombres en chino, los espacios y otros caracteres Unicode funcionan sin cambiar la página de códigos de Windows. Los menús y las listas usan las familias Noto incluidas al tamaño predeterminado de la plataforma, las vistas de código usan JetBrains Mono NL incluida, Ctrl más la rueda (Command en macOS) cambia la fuente del código, y **Restablecer tamaño de fuente** restaura el valor predeterminado de la plataforma.

En Windows se usan como mínimo 13 píxeles lógicos, Noto Sans SemiBold para el texto latino de la interfaz y JetBrains Mono NL Bold para el código. Prueba la fuente incluida durante una sesión con `neverd-gui --default-code-font` sin modificar tu preferencia guardada.

Hacer doble clic en el nombre de una función en una vista de código la sigue en la misma ventana. Atrás y Adelante permanecen en la ventana de código activa y vuelven a donde estaba: cada salto añade una parada al historial, los clics y las teclas posteriores a un salto no añaden ninguna, y la flecha junto al botón de la barra de herramientas enumera las paradas que alcanza. Hacer doble clic en una etiqueta goto pasa al bloque que etiqueta, y Atrás vuelve al goto.

En el pseudocódigo, haga doble clic en el nombre de una función auxiliar integrada de NeverD, como `neverd_x86_write_mxcsr`. Las declaraciones se despliegan y la vista salta a la definición en el mismo panel. Pulse **Esc** para volver al punto exacto de la llamada y recuperar la posición de desplazamiento y el estado anterior de las declaraciones (plegadas o desplegadas). Para volver a la definición, elija **Saltar a la posición siguiente** en la barra de herramientas o pulse **Ctrl+Enter**.

Las flechas discontinuas del grafo representan transferencias por excepción al código de recuperación del núcleo, no saltos ordinarios ni la continuación secuencial.

## Disposición

Un inicio sin archivo muestra solo el inicio rápido, y **Mostrar al iniciar** decide si el siguiente inicio lo vuelve a mostrar; **Archivo → Inicio rápido** lo muestra en cualquier momento. Cada archivo reciente muestra su formato (ELF, PE, Mach-O, base de datos NeverD o binario sin formato), su nombre, su carpeta y la hora de la última apertura. La posición, el tamaño y el estado maximizado de la ventana se restauran una vez al arrancar, la pantalla completa con F11 dura lo que dura la ejecución actual, y **Ventanas → Cargar escritorio** restaura también la geometría de ventana guardada. El escritorio predeterminado contiene:

- una barra de título que dibuja el propio banco de trabajo: el icono de la aplicación, los menús, un centro de comandos que nombra el archivo abierto y abre la paleta de comandos (**Ctrl+Shift+P**), y los botones de ventana;
- la banda de navegación en la parte superior: todo el espacio de direcciones coloreado según funciones de biblioteca, funciones normales, instrucciones, datos, bytes sin explorar y símbolos externos. El puntero amarillo marca la posición actual. Al pasar el puntero, unas marcas cortas encima y debajo de la banda muestran la vista previa y se enciende la clave de leyenda correspondiente, sin desplazarse. Haga clic o arrastre para navegar. Si queda sitio junto a la leyenda, la dirección de vista previa sigue visible al arrastrar. El nombre del segmento cede antes que la dirección;
- **Funciones** a la izquierda, paginada desde el worker, de modo que un millón de funciones cuesta solo sus filas visibles;
- **Vista NeverD-A** en el centro, con **Vista hexadecimal-1**, **Importaciones** y **Exportaciones** como pestañas;
- **Salida** en la parte inferior, con una línea de comandos para expresiones y comandos del banco de trabajo;
- la barra de estado con el indicador de análisis (`AU: idle`, `AU: loading`, `AU: finding functions`, `AU: indexing references` y `AU: analysis finished`), el sentido de búsqueda y el espacio libre en disco. El resumen del archivo en el otro extremo sigue visible durante los mensajes temporales. Al estrecharse la ventana, el resumen pierde primero su icono y luego se acorta por el medio. Pase el puntero para ver el texto completo y la ruta.

En **Salida**, seleccione texto del registro y pulse **Copiar** junto a la línea de comandos para copiar solo ese texto. Una marca de verificación confirma la copia. Copiar y borrar la salida no cambian el comando que se está escribiendo. La flecha arriba recorre el historial; si el panel es demasiado estrecho, pase el puntero por el campo para ver la posición actual. Esc restaura el borrador.

Abrir un archivo nunca bloquea el banco de trabajo con un cuadro de espera: una tarjeta sobre **Vista NeverD-A** nombra el archivo, el paso actual del motor, los segundos transcurridos y una barra fina, y **Salida** registra cuánto tardó el análisis inicial. Cada ventana es un panel acoplable: arrastre las pestañas para dividirlas, apilarlas o hacerlas flotar, y arrastre la barra de título interna de una ventana flotante sobre un destino de acoplamiento para devolverla. **Ventanas → Guardar escritorio** recuerda una disposición y **Restablecer escritorio** vuelve a la predeterminada.

Cada grupo tiene una pestaña seleccionada; el grupo con el título más grueso tiene el foco del teclado. En alto contraste, una línea superior marca también la pestaña actual de cada grupo. La pestaña actual y la que está bajo el puntero muestran el botón de cierre. Su cruz permanece centrada al pasar y al pulsar. Un resaltado neutro la distingue del botón Cerrar rojo de una ventana.

Las subvistas nuevas, como las de cadenas y tipos locales, se abren en el grupo de pestañas del desensamblado que está usando. Si lo ha cerrado, se reutiliza otro grupo de documentos cuando es posible. Los diálogos de salto, referencias cruzadas y búsqueda aparecen sobre el panel desde el que los abre, si el escritorio lo permite.

Si al restaurar el escritorio las cadenas aparecen debajo del desensamblado, pulse el botón de cadenas de la barra de herramientas o Shift+F12. La primera vez, la pestaña vuelve al grupo del desensamblado, aunque estuviera cerrada al guardar. El menú de ventanas solo cambia de vista.

Pulse F5 o Tab en el desensamblado. El primer documento de pseudocódigo o de IR se abre a la derecha, aunque se hubiera guardado debajo del desensamblado. Los siguientes se abren en pestañas de la misma columna.

Las tareas de plugins se abren en otra pestaña del mismo grupo. Los resultados de la búsqueda aparecen debajo del documento para poder recorrer las coincidencias sin ocultar el desensamblado.

## Vistas

El [Inspector de objetos](object-inspector.md) muestra el programa principal o el script abierto en el entorno de trabajo. Al restaurar la disposición se muestra el archivo actual. La vista se actualiza al cambiar de archivo y se vacía al cerrar el proyecto. Los rangos de archivo, miembro y memoria virtual están disponibles antes del análisis.

Si no hay ningún proyecto abierto, se puede arrastrar un archivo objeto independiente o una carpeta a la pestaña. La paleta de comandos también ofrece las opciones **Inspeccionar archivo objeto…** e **Inspeccionar carpeta de artefactos…**. La pestaña no tiene botones de selección de archivos ni de carpetas.

Haga clic con el botón derecho en la fila que quiere modificar y elija **Editar valor**. También puede hacer doble clic en la fila o seleccionarla y pulsar F2 o Intro. Pulse Intro para confirmar o Esc para cancelar. **Guardar como…** escribe una copia verificada en un archivo nuevo sin modificar el original.

**Desensamblado** es la imagen completa como un único listado ordenado por dirección en el formato clásico: cabeceras de segmento, cabeceras de función con sus atributos y variables de pila, `proc`/`endp`, etiquetas `loc_`, elementos de datos, alineación y comentarios de referencias cruzadas, y la grafía clásica de las instrucciones (`retn`, `[rbp+var_30]`). La canaleta de flechas dibuja las ramas, hacer clic en un identificador resalta todas sus apariciones, y **Buscar → Bloquear resaltado** mantiene resaltadas hasta ocho palabras, cada una en su propio color. Pulse **Shift+V** sobre una instrucción para abrir el inspector de instrucciones: explica qué hace la instrucción y, en una instrucción nativa, muestra sus bytes, sus operaciones LowIR ordenadas y las operaciones MedIR que descienden de ellas (consulte la [guía de navegación por instrucciones](../gui-instruction-navigation.md#inspect-one-instruction)). La **vista de grafo** (Space) dispone la función actual en capas, con aristas condicionales verdes y rojas y una vista general del grafo.

Abrir un archivo solo inicia el desensamblado. **F5** abre una ventana de pseudocódigo independiente para la función actual y **Tab** cambia a la última ventana de código; dentro de una ventana de código fuente, F5 reconstruye el análisis de esa función. Los cursores se siguen mutuamente, como en Hex-Rays: un movimiento en cualquiera de las vistas selecciona las filas correspondientes de la otra sin añadir historial, y **Sincronizar con el desensamblado** en el menú de la ventana de código lo desactiva. Cambiar de pestaña deja que una descompilación iniciada termine en segundo plano, y **Cancelar solicitudes pendientes** detiene el trabajo de forma explícita.

En la vista normal de F5, HighC y LLVM C muestran las variables locales directamente y ocultan la estructura de almacenamiento generada y el relleno sin referencias. Si varias variables comparten memoria, pueden aparecer como punteros locales a elementos de un mismo arreglo. En caso de duda se conserva la estructura. Si alinear el campo siguiente puede aumentar el tamaño de la estructura o se desconoce su tamaño final, el relleno necesario aparece al final de la línea del campo anterior. Active **Diseño de la pila** para ver la disposición original en las ventanas de la sesión sin repetir el análisis. Al copiar todo el texto o exportar se conserva la disposición original.

Los valores contiguos pueden aparecer como `p[0]` y `p[1]`. El escalar anterior solo se muestra por separado si ni la función que llama ni la llamada pueden acceder a él a través del arreglo. Su longitud abarca todo el espacio restante, no solo lo que escribe una llamada. F5 omite `_Alignas` si la alineación natural del arreglo basta para ambas funciones.

El pseudocódigo se lee en el lenguaje en que se escribió la función, C++, Rust o Go cuando su símbolo lo indica y C en caso contrario, y **C** en el menú de la ventana lee toda función como C. `neverd decompile --language=rust`, `go` o `source` imprime las mismas vistas desde la CLI. El interruptor **Rápido** muestra el texto de la ruta de descompilación rápida para una lectura veloz; es menos exacto, y Ctrl+F5 sigue escribiendo la descompilación completa. Los números se imprimen en hexadecimal salvo que el decimal sea su lectura natural; el clic derecho sobre un número ofrece sus bases, y **H** alterna entre hexadecimal y decimal. Los bloques entre llaves se pliegan con la flecha junto al número de línea o con Ctrl+Shift+[ y Ctrl+Shift+], y al copiar siempre se incluye el código oculto.

En la ventana de **F5**, active **Solo ensamblador** junto a **Rápido**. Se conserva la firma de la función y se muestra una instrucción recuperada por línea. Al seleccionar una instrucción se salta a su dirección en el desensamblado. Los avisos indican si faltan instrucciones. La opción solo afecta a esa ventana y no altera el código exportado. Desactívela para volver a la vista anterior.

La vista incluye el prólogo y el epílogo originales. En C y C++, los bloques Intel empiezan por `__declspec(naked)` y los de GNU por `__attribute__((naked))`. Rust usa `#[unsafe(naked)]` y `core::arch::naked_asm!`. En Go, la marca `naked` aparece solo en el bloque de comentarios. Si alguna instrucción no admite la sintaxis de Go, todo el bloque usa la sintaxis nativa indicada para no cambiar el orden de los operandos. La marca `naked` describe la vista: no demuestra que la función original tuviera ese atributo ni garantiza que se pueda compilar el texto.

Los nombres resueltos de los destinos de llamada, las importaciones y los datos aparecen en comentarios junto a los operandos originales. Las instrucciones y las etiquetas conservan sus colores incluso dentro de cadenas o comentarios de Go. Al copiar solo se conserva el texto.

En **Solo ensamblador**, un salto directo a una instrucción verificada de este listado nombra una etiqueta local, como loc_11EC5. Un doble clic en la referencia, o Enter sobre ella, lleva a la definición. Atrás vuelve al salto. Copiar la función incluye las definiciones. Una selección copia solo el texto elegido. Las plantillas GNU usan nombres locales que empiezan por .L. Rust usa etiquetas numéricas direccionales y deja el nombre de la dirección en un comentario. Los saltos indirectos, las llamadas, las constantes y los destinos no verificados conservan sus operandos.

En el pseudocódigo normal, las llamadas en C para acceder a puertos y registros MSR siguen siendo breves y editables. Si solo hay una instrucción que coincide, la vista Intel la muestra en un comentario, por ejemplo `value = __inbyte(port); /* in al, dx */`.

El HighC nativo omite de forma predeterminada la simplificación simbólica opcional de expresiones; el menú **Optimización** de la ventana de código fuente la activa, y **Simplificación simbólica de todas las funciones** la convierte en la predeterminada. C a través de LLVM usa de forma predeterminada la recuperación del flujo de control y O2, y ofrece también O0, O1, O3 y una selección personalizada de pasadas. Los equivalentes de la CLI son `--llvm-opt=O2`, `--llvm-control-flow=true` y `--symbolic-simplify`. La vista **LLVM IR** muestra el IR elevado, con las ranuras temporales promovidas a SSA, como un módulo independiente que se lee y se ensambla por sí solo, y `neverd export --format ir --func` escribe el mismo módulo.

Las cadenas se buscan de forma predeterminada en ASCII, UTF-8, UTF-16LE y UTF-32LE, y las cadenas C en las páginas de códigos habituales (windows-1252, GBK, Big5, Shift-JIS y EUC-KR) en una sola pasada; **Opciones → Literales de cadena** elige las codificaciones, una página de códigos preferida y la longitud mínima. **Buscar → Referencias a cadenas** (Ctrl+Shift+F12, o `strref [text]` en la línea de comandos) lista cada instrucción que hace referencia a una cadena. **Vista hexadecimal-1** sigue el cursor del desensamblado, y **Codificación de texto** en su menú contextual lee la columna de texto con otra codificación.

**Importaciones**, **Exportaciones**, **Nombres**, **Cadenas**, **Segmentos** y **Marcadores** son selectores con filtro rápido y columnas ordenables, y un filtro en curso puede cancelarse y reanudarse. La flecha de orden y su encabezado identifican la columna activa. Solo los encabezados clicables responden al pasar el puntero y al pulsar. **Saltar a cualquier lugar** (G) acepta una dirección, un nombre o una expresión como `main+0x10` y muestra una vista previa de adónde lleva Enter. Las referencias cruzadas (X, Ctrl+X, Ctrl+J) listan las referencias de llamada (`p`), salto (`j`), lectura (`r`), escritura (`w`) y desplazamiento (`o`) del índice de referencias del worker. **Ver → Abrir subvistas → Bibliotecas de tipos** (Shift+F11) lista las bibliotecas del sistema cuyos tipos se suman a los del programa, y el proyecto conserva la elección en `libraries.json`. **Ver → Abrir subvistas → Buscador de rutas** encuentra rutas de llamadas entre funciones: Shift+F9 inicia una ruta en la función bajo el cursor y Ctrl+Shift+F9 añade el siguiente punto de paso. La línea de comandos de la ventana de salida evalúa expresiones en hexadecimal y ejecuta `g`, `x`, `n`, `c`, `d`, `f`, `graph`, `hex`, `strref`, `analyze` y `save`; `help` las lista.

## Enlaces

En el filtro de **Tipos locales** escriba un nombre; la lista resalta el texto coincidente. Use Arriba, Abajo, Page Up o Page Down para previsualizar otro tipo sin salir del filtro. Siga escribiendo para afinar los resultados o pulse Tab para pasar a la lista. Un filtro sin coincidencias deja intactos los anchos de columna, incluso al filtrar solo por origen.

**Editar → Copiar enlace** copia un enlace `neverd://` al lugar que muestra la vista enfocada (una dirección, una función o línea de pseudocódigo, una fila de lista o un tipo local). Tiene la forma del de IDA, `neverd:///<input>/<resource>?rva=0x1240&view=pseudocode`, con la dirección relativa a la base de la imagen y los primeros dígitos del SHA-256 de la entrada, para que NeverD pueda rechazar enlaces a otra compilación. **Saltar → Ir al enlace** sigue un enlace `neverd://` o un enlace `ida://` de IDA. `neverd-gui --list-instances` lista los bancos de trabajo en ejecución, `neverd-gui neverd://…` (o `--link URL`) envía un enlace al banco de trabajo que tiene su programa, y `neverd-gui --register-link-handler` hace que estos enlaces se abran así desde cualquier lugar. Los servidores residen en el directorio de ejecución del usuario y rechazan las conexiones de otros usuarios.

## Teclado

Los comandos siguen de forma predeterminada el esquema clásico de IDA más F5, Tab y Ctrl+F5 del descompilador; **Opciones → Atajos** lista cada comando con su tecla. Los atajos de una sola tecla solo se aplican mientras una vista de análisis tiene el foco del teclado.

| Tecla | Acción |
| --- | --- |
| G | Saltar a una dirección, un nombre o una expresión |
| Esc / Ctrl+Enter | Posición anterior / siguiente |
| Enter / Alt+Enter | Seguir el operando / seguirlo en una vista nueva |
| Space | Alternar entre vista de grafo y de texto |
| F5 / Tab | Abrir el pseudocódigo / alternar entre el desensamblado y la última ventana de código |
| X / Ctrl+X / Ctrl+J | Referencias al operando / al elemento / desde el elemento |
| N | Renombrar el nombre bajo el cursor, o la dirección |
| P | Crear una función en la dirección |
| D / A / U | Convertir el elemento en datos / una cadena / bytes |
| T / Y | Mostrar el operando como desplazamiento de estructura / definir un tipo |
| ; o / | Introducir o editar el comentario de la dirección actual |
| Alt+M / Ctrl+M | Marcar una posición / saltar a una posición marcada |
| Alt+T, Ctrl+T / Alt+B, Ctrl+B | Buscar texto / bytes, y repetir |
| Ctrl+Shift+Up / Ctrl+Shift+Down | Función anterior / siguiente |
| Shift+F3, Shift+F4, Shift+F7, Shift+F12 | Funciones, Nombres, Segmentos, Cadenas |
| Ctrl+F | Filtro rápido en una lista; buscar texto en una ventana de código |
| Ctrl+W | Guardar el proyecto |
| Ctrl+Shift+P | Paleta de comandos |

El centro de comandos muestra «Paleta de comandos» hasta que se abre un archivo. Después muestra su nombre y, si hay espacio, el atajo de teclado. Pulse el centro de comandos, o llegue a él con Tab y pulse Intro o Espacio, para abrir la paleta debajo. **Ctrl+Shift+P** abre la paleta sobre el panel activo. En la paleta y en la lista de atajos, use ↑, ↓, **Re Pág** y **Av Pág** para recorrer los resultados sin salir del campo de búsqueda.

En la paleta de comandos y la lista de atajos, dos etiquetas de tecla juntas son alternativas. Por ejemplo, `;` o `/` abre el mismo editor de comentarios. En un cuadro de diálogo, Return pulsa el botón predeterminado, normalmente **OK**, como en IDA y en Windows. **Editar → Copiar** (Ctrl+C) copia la selección de la ventana enfocada y, en una ventana de desensamblado o de código sin selección, la palabra bajo el cursor. **Editar → Exportar datos** (Shift+E) exporta los elementos seleccionados o los bytes de la vista hexadecimal como texto hexadecimal, una cadena C o arrays de C. `scripts/compare_gui_with_ida.py --ida <installation>` comprueba la tabla de atajos contra una instalación de IDA.

En **Buscar → Buscar en la vista**, desactivar **Dar la vuelta** muestra a la vez el aviso de inicio o final y la posición de la coincidencia. Cambiar el idioma de la interfaz actualiza el aviso en el sitio y deja la selección igual.

## Carga de un archivo nuevo

Un binario sin proyecto muestra primero **Cargar un archivo nuevo**, como IDA. La lista nombra cada forma en que el motor puede leer el archivo, como `ELF64 for x86-64 (Shared object) [elf]` y `Portable executable for AMD64 (PE) [pe]`, con `Binary file` al final. Una fila que NeverD no puede cargar aparece atenuada, con el motivo en su información sobre herramientas, y se elige la primera fila cargable. **Binary file** lee cualquier archivo como código de un solo procesador, como necesitan el firmware y los volcados de memoria: NeverD deduce el procesador a partir de los bytes con modelos estadísticos de 28 conjuntos de instrucciones, dice lo que mostraron los bytes y le deja la elección cuando no resuelven nada. **Base de la imagen**, **Desplazamiento en el archivo**, **Tamaño de carga** y **Punto de entrada** son hexadecimales, y **Plataforma**, por defecto **Detectar a partir del código**, selecciona las convenciones de llamada y los tamaños de los tipos C. La elección se conserva en `load.json`; la CLI la recibe como `--loader binary --processor aarch64 --load-base 0x80000` (más `--load-offset`, `--load-size`, `--load-entry` y `--platform`), y `neverd identify <input>` lista las mismas filas. **Archivo → Cargar archivo → Recargar el archivo de entrada** vuelve a leer la entrada con un worker nuevo y conserva las anotaciones guardadas.

Si un valor no es válido, el banco de trabajo marca el primer campo que hay que corregir y explica el motivo justo debajo de los campos. Cambiar de formato y volver conserva los valores ya escritos.

En **Plugins → Administrador de plugins… → Registrar procesador…**, elija un
[plugin de arquitectura](architecture-plugins.md) de Python de confianza. El script puede ejecutarse
con sus permisos en el proceso de análisis desde la identificación del archivo. Si no se reconoce el
contenido, seleccione el procesador a mano. La entrada es un PC lógico, no un desplazamiento de archivo.
En el desensamblado, **Espacio** muestra el grafo y **F5** el pseudocódigo, salvo si el procesador solo
desensambla. El proyecto guarda la elección sin instalar el script.

La información de depuración se ofrece antes de cargar el archivo, solo para una entrada recién abierta, y el proyecto conserva cada respuesta:

- Un PE que nombra un PDB en su registro CodeView pregunta **Cargar archivo PDB**. Si la copia coincidente está en otro sitio, las dos rutas se alinean para compararlas. Pase el puntero para leer una ruta acortada completa. Las descripciones accesibles de los botones de respuesta incluyen las rutas completas. **Cargar PDB** usa la copia local que coincide. Si no hay ninguna, **Descargar PDB** la obtiene del primer servidor de símbolos de la ruta de búsqueda que la tenga (`_NT_ALT_SYMBOL_PATH` y `_NT_SYMBOL_PATH`, por defecto el servidor público de Microsoft), enviando solo el nombre y la identidad de compilación del PDB; la CLI usa `--symbol-path` y `--download-symbols`.
- Una imagen ELF o Mach-O con DWARF pregunta **Se encontró información DWARF**. El cuadro de diálogo nombra el archivo que la contiene, encontrado en el orden de GDB (`.dSYM`, el directorio de build-ID, `.gnu_debuglink` y los archivos `.debug` separados); la CLI la rechaza con `--no-dwarf`.
- Un MAP del enlazador se carga solo para una imagen que ningún PDB ni DWARF describe, tras preguntar **Se encontró un archivo MAP**; `--map`, `--no-map` y `--map-unchecked` lo controlan. Si la compilación es distinta, se comparan las marcas de tiempo o las posiciones de la sección, o se indica cuántas funciones quedan fuera del código. **Omitir MAP** abre el archivo sin esos nombres de forma predeterminada. **Cargar igualmente** los incluye sin comprobarlos.
- Una imagen con tabla de símbolos estática pregunta primero **Se encontró una tabla de símbolos**, ya que cualquiera puede escribir en ella nombres engañosos; `--no-symtab` omite la tabla.

**Archivo → Cargar archivo** carga más tarde un **Archivo PDB**, un **Archivo DWARF** o un **Archivo MAP** en la imagen abierta, y **Archivo de cabecera C** (Ctrl+F9) abre el editor de tipos locales con las declaraciones de una cabecera. Un PE sin identidad CodeView puede hacer que se confirme para el análisis un PDB elegido tras comprobar la máquina y la disposición de las secciones, y `--pdb <file> --pdb-unverified` hace lo mismo en la línea de comandos.

## Guardar y compartir un proyecto

El proyecto de un binario es una carpeta junto a él, con su mismo nombre: `ls` guarda su proyecto en `ls.neverd/`. Los renombrados, las ediciones de funciones, los elementos de datos, los formatos de operandos, las ediciones de código, los tipos locales, los marcadores, los archivos de depuración y las bibliotecas de tipos se escriben a medida que se hacen, mientras que los comentarios quedan en preparación hasta **Archivo → Guardar** (Ctrl+W). La carpeta contiene una tabla JSON por tipo de edición (`project.json`, `annotations.json`, `renames.json`, `functions.json`, `items.json`, `operands.json`, `code.json`, `types.json`, `load.json`, `bookmarks.json`, `debug.json` y `libraries.json`), sus propios `.gitignore` y `.gitattributes`, y un directorio `local/` con el historial de deshacer, el diario, el escritorio y el bloqueo de escritura de cada usuario, que queda fuera del control de versiones. Las tablas se escriben con claves ordenadas y filas ordenadas por dirección, de modo que un diff muestra solo las ediciones. `project.json` registra el nombre, el tamaño y el SHA-256 del binario, y un proyecto abierto con otra compilación lo indica en la ventana de salida.

Un equipo comparte la carpeta mediante git, sin servidor de proyecto. Ejecute `neverd setup-git` una vez en cada clon: configura el controlador de fusión `neverd merge-project`, que fusiona cada tabla fila a fila y campo a campo, de modo que las ediciones en direcciones distintas nunca entran en conflicto y solo una fila que ambos lados cambiaron de forma distinta se marca como conflicto. El banco de trabajo vigila la carpeta y carga los cambios que git u otra herramienta realicen mientras está abierto. Los scripts y los agentes de IA pueden editar directamente los archivos JSON, o usar la CLI (`neverd annotate`, `rename`, `function-edits`, `items`, `operands`, `bookmarks`) mientras ningún banco de trabajo tenga el proyecto, o la conexión MCP del banco de trabajo mientras alguno lo tenga.

## Bases de datos

**Archivo → Empaquetar base de datos** escribe el proyecto y su binario en un único archivo SQLite, `ls.nddb` para `ls`, guardando antes los comentarios en preparación; cada empaquetado es una transacción, de modo que una base de datos nunca queda a medio escribir. Abra directamente un archivo `.nddb` para continuar un proyecto en cualquier lugar, incluso sin el binario original: la entrada se desempaqueta en un directorio de trabajo y se comprueba con su SHA-256, y **Archivo → Guardar** escribe las ediciones de vuelta en la base de datos, preguntando antes si el proyecto que contiene cambió entretanto. Un binario en una carpeta en la que no se puede escribir, como `/usr/bin`, se abre igualmente, con la base de datos, los archivos de comentarios y el bloqueo de escritura guardados en el directorio de datos del usuario. Cada base de datos lleva el identificador de aplicación SQLite `NDDB`, de modo que una renombrada sigue abriéndose, y el archivo SQLite de otra aplicación nunca se lee ni se escribe.

## Ediciones, historial y análisis

Los comentarios quedan en preparación y se guardan de forma explícita, mientras que los renombrados, las ediciones de funciones y los elementos de datos se confirman al instante. Abrir otro archivo, reiniciar el worker o salir con ediciones sin guardar ofrece Guardar, Descartar y Cancelar. Los comandos de anotación, renombrado, edición de función y elemento de datos tienen un historial acotado de deshacer y rehacer ligado al hash de la entrada, un diario de escritura anticipada recupera un guardado interrumpido, y un solo worker posee una entrada escribible mediante un bloqueo consultivo del sistema operativo.

- **Editar → Funciones → Crear función** (P) inicia una función en el cursor y **Eliminar función** deja de tratarla como función; **Editar función** (Alt+P) abre el cuadro de diálogo de IDA con el nombre, el color y **No retorna**. Las ediciones se conservan en `functions.json`, que `neverd function-edits <input>` también lee y escribe.
- **Editar → Renombrar** (N) nombra cualquier dirección tal como la muestran el listado y el pseudocódigo. Un nombre no tiene espacios y nunca es un nombre automático como `sub_1234`. Los nombres se guardan en `renames.json`, y `neverd rename <input> --addr <address> --to <name>` los escribe.
- **Editar → Código** (C) define instrucciones nativas desde el byte seleccionado hasta el final de un bloque básico, **Datos** (D) recorre byte, palabra, doble palabra y cuádruple palabra, **Cadena** (A) convierte en elemento la cadena que hay allí, y **Quitar definición** (U) muestra los bytes como bytes. Los elementos se guardan en `items.json` (`neverd items <input> --data <address> --size 4`).
- **Editar → Tipo de operando** muestra el número de un operando como hexadecimal (Q), decimal (H), binario (B), carácter (R), desplazamiento (O), con el signo cambiado (`_`) o negado bit a bit (`~`). **Desplazamiento de estructura** (T) ordena los tipos locales según los accesos que la función hace a través del mismo puntero y aplica el miembro a cada instrucción que lo usa.
- **Editar → Definir tipo** (Y) da a una función, un parámetro, una variable local o global una declaración C tomada de los tipos locales del programa, comprobada mientras se escribe. Los menús del pseudocódigo ofrecen también **Dividir variable**, **Asignar a variable** y **Desasociar variable**. Cada cambio es un paso de deshacer, y las aserciones de tipo se guardan en `code.json`.

Abrir un archivo nunca inicia el análisis del programa completo: el listado, la lista de funciones, las referencias y el grafo proceden del cargador y del trabajo por función, y el worker inactivo añade las funciones que encuentra su detector y luego construye el índice de referencias en paralelo. **Opciones → Análisis → Análisis del programa completo** ejecuta la canalización completa cuando se desea y añade al listado las tablas de salto de switch recuperadas. Con el análisis en tiempo inactivo activado, el primer worker de análisis también renderiza el pseudocódigo antes de su primera visita, empezando por la función más pequeña, y guarda el texto compacto en `local/render-ahead` y los hechos del listado en `local/listing-facts`, que puede eliminar en cualquier momento.

## Tipos en los sitios de llamada

HighC sigue los punteros a registros a través de copias locales, guardados privados de pila y uniones de ramas, de modo que los accesos a miembros conservan sus nombres de campo cuando los caminos coinciden en el tipo. Para las vtables primarias Itanium habituales de ELF y Mach-O, un receptor tipado y ranuras reubicadas validadas identifican el método virtual declarado: la llamada muestra un comentario `virtual` y gana referencias `vcall` y `vslot`. Estas describen la declaración del tipo estático y no prueban el destino de la sobrescritura en tiempo de ejecución. En **Pseudocódigo** o **LLVM C**, coloque el cursor en una fila de llamada y elija **Establecer el tipo de llamada**: introduzca una declaración C completa como `int log(const char *format, ...);` y enumere los tipos finales reales, uno por línea. El prototipo se aplica a esa llamada en ambas vistas C. La función admite ABI C escalares y de punteros en x64 y AArch64 para PE, ELF y Mach-O, y un valor de registro, una escritura de pila saliente o un portador de coma flotante variádico no demostrados hacen que se rechace la edición, sin inventar un argumento.

## Idiomas, consultas y MCP

La interfaz arranca en inglés e incluye los 11 idiomas del proyecto; **Opciones → Idioma** cambia al instante sin recargar el análisis, y el árabe refleja el marco de la ventana mientras el código y las direcciones siguen de izquierda a derecha. **Opciones → General** elige el tema (Dark+, Light+, Oscuro de alto contraste, Claro de alto contraste o Sistema, que sigue el modo claro u oscuro del escritorio y su ajuste de alto contraste).

Al cambiar de idioma se actualizan en el sitio la barra de F5, el estado, los resúmenes plegados, el inicio rápido y el diálogo de salto, y se conservan la vista, la selección y el texto escrito. Si el panel de F5 se estrecha, primero desaparecen las etiquetas de los botones; los iconos y las ayudas emergentes permanecen. Si tampoco caben los iconos, los botones pasan debajo del selector de vista. Ensanchar el panel recupera las etiquetas.

**Ver → Abrir subvistas → Consultas de análisis** ejecuta las consultas integradas de metadatos de imagen, funciones y cadenas. Los resultados usan la fuente de código del banco de trabajo. Cambiar su tamaño conserva la selección de texto. **Importar consultas** añade definiciones de consulta de solo lectura desde un archivo JSON versionado; no pueden ejecutar scripts (consulte el esquema del manifiesto en el [protocolo del worker](../../tools/neverd-worker/PROTOCOL.md#declarative-contribution-manifests)). La CLI expone las mismas categorías, cada una con `--json`:

La lista de consultas recibe el foco al abrirse. Use las flechas para elegir una consulta. La lista se ensancha para mostrar los comandos si hay espacio. Arrastre el separador para ajustar el ancho.

| Operación de consulta | Ejemplo de CLI |
|---|---|
| `metadata` | `neverd info binary --json` |
| `functions` | `neverd funcs binary --json` |
| `strings` | `neverd strings binary --json` |
| `disasm` | `neverd disasm binary --func=main --json` |
| `decompile` | `neverd decompile binary --func=main --json` |
| `xrefs` | `neverd xrefs binary --addr=0xADDRESS --json` |

Para reutilizar una consulta, guarde su comando y sus opciones en un archivo de argumentos de texto como `functions.args`:

```text
funcs
--json
```

Ejecútelo sobre cualquier entrada con `neverd @functions.args binary`. **Ver → Abrir subvistas → Conexiones MCP** inicia conexiones solo a petición: programas stdio locales con una lista de argumentos explícita, y Streamable HTTP con verificación TLS, credenciales bearer opcionales y un archivo de CA personalizado. Aquí MCP es un cliente de interoperabilidad, no un proveedor de modelos. El propio servidor MCP nativo de NeverD, `neverd-mcp`, habla el JSON-RPC delimitado por saltos de línea de MCP 2025-11-25 y ejecuta el motor en su propio proceso:

```sh
neverd-mcp --file /absolute/path/to/binary
```

Para compartir el proyecto abierto de la GUI, active el uso compartido de sesión en Conexiones MCP y conéctese con su archivo de credenciales:

```sh
neverd-mcp --attach /absolute/path/to/credentials.json
```

La conexión consulta el mismo worker y la misma revisión, nunca inicia otro escritor del proyecto, y termina cuando se cierra el uso compartido o la GUI, o cuando cambia el proyecto. Consulte los [detalles de MCP](../../tools/neverd-mcp/README.md).

## Empaquetado y cualificación

`cmake --install build-gui --prefix dist` invoca el script de despliegue de Qt para los plugins de Widgets, Svg y Sql, y el motor correspondiente y sus dependencias deben incluirse en un paquete distribuible. macOS puede crear un bundle de desarrollo firmado ad hoc:

```sh
python3 tools/neverd-gui/package_macos.py --build-dir build-gui \
  --engine /absolute/path/to/libneverd.dylib \
  --qt-dir /path/to/Qt/6.12.0/macos --output dist/NeverD.app
```

Esta es una aplicación de desarrollo, no una versión notarizada. Pruebe los cuadros de diálogo nativos, los IME, la accesibilidad, las pantallas con DPI mixto y el empaquetado de plataforma en cada plataforma de destino antes de una publicación pública, porque las pruebas sin pantalla no los demuestran. `--startup-benchmark` escribe los hitos de arranque desde la entrada principal hasta el primer listado pintado (consulte el [banco de pruebas](../../tools/neverd-gui/benchmarks/README.md)). Consulte la [guía de empaquetado](../../tools/neverd-gui/PACKAGING.md) para las dependencias y las licencias, y el [registro de cualificación](gui-qualification.md) para las pruebas medidas y los criterios de publicación pendientes.

## Parches interactivos de bytes

Pulse **J** en una vista de análisis o en Hex para abrir Patch; una segunda tecla elige la acción: J (NOP), A (ensamblar), B (bytes), F (rellenar un rango de instrucciones seleccionado), G (bifurcar siempre), N (no bifurcar nunca), I (invertir), S (omitir la llamada), K (omitir con un valor de retorno), C (inmediato), W (reescribir la función), R (restaurar), P (bytes parcheados) y E (exportar). Las mismas acciones aparecen en **Editar → Parchear** y en el menú contextual. En el desensamblado y en Hex, **JJ** aplica NOP al instante, **JG**, **JN**, **JI** y **JS** aplican su cambio de una sola instrucción tras la validación del motor, y Ctrl+Z y Ctrl+Shift+Z lo deshacen y rehacen. Las ediciones de ensamblado muestran una vista previa de la codificación en directo con sintaxis Intel o AT&T y rellenan con NOP las codificaciones más cortas; en Hex, **F2** edita el byte actual.

Las filas parcheadas del listado llevan una marca y un tinte, y los bytes parcheados de Hex aparecen subrayados; **Ctrl+Alt+P** abre la tabla **Bytes parcheados**, y **Salida** registra cada cambio confirmado. El archivo de entrada permanece sin cambios y la superposición vive en `patches.json`. **Reescribir función en C** compila un reemplazo con clang, NeverC o GCC en un binario nuevo y un recibo. **Generar binario parcheado** reproduce la superposición desde la entrada inmutable en un archivo nuevo, rechaza los destinos existentes, recalcula las sumas de comprobación PE y elimina las firmas de código solo si se pide expresamente. La CLI previsualiza, aplica, revierte y exporta los parches de bytes:

```sh
neverd patch-bytes program --address 0x401000 --kind nop
neverd patch-bytes program --address 0x401000 --kind nop --apply
neverd patch-bytes program --address 0x401000 --revert
neverd patch-bytes program --export -o program.patched
```

Python expone `preview_byte_patch`, `apply_byte_patch`, `revert_byte_patch`, `byte_patches`, `save_byte_patches`, `load_byte_patches`, `assemble` y `export_byte_patches`.

## Plugins de proceso externos

**Plugins → Administrador de plugins** importa un manifiesto de proceso, cambia la habilitación guardada, reintenta la activación, muestra diagnósticos y desinstala registros. Los comandos y el historial de tareas se agrupan por nombre de plugin e ID estable, y los proveedores se ejecutan fuera de la GUI, de modo que su tiempo de ejecución de tareas sobrevive al cierre del panel de tareas. Consulte los [plugins de proceso de la GUI](gui-plugins.md), [NPH](plugin-host.md) y los [ejemplos de SDK independiente](process-plugin-sdk.md).

Véase [correcciones del marco de pila](../gui-stack-frame.md) y [arreglos, alineación y operandos de enumeración](../gui-data-presentation.md).
