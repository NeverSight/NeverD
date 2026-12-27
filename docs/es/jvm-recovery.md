**Idiomas**: [English](../jvm-recovery.md) | [简体中文](../zh-CN/jvm-recovery.md) | [繁體中文](../zh-TW/jvm-recovery.md) | [日本語](../ja/jvm-recovery.md) | [한국어](../ko/jvm-recovery.md) | [Français](../fr/jvm-recovery.md) | [Deutsch](../de/jvm-recovery.md) | [Español](jvm-recovery.md) | [Italiano](../it/jvm-recovery.md) | [Русский](../ru/jvm-recovery.md) | [العربية](../ar/jvm-recovery.md)

[← Índice de documentación](README.md)

# Recuperación de clases Java y JAR

Arrastre el archivo al [banco de trabajo](gui.md) para ver el código fuente junto a las instrucciones originales.

> Esta página resume la [guía en inglés](../jvm-recovery.md). Conserva los comandos, la cobertura por versión, la selección de miembros, los estados de resultado, los puntos de entrada del SDK y los límites; las pruebas por versión, los procedimientos de cualificación y las mediciones permanecen en la guía en inglés.

`neverd java` lee archivos class, JAR y código fuente Java UTF-8 adjunto. El motor sigue la versión de formato de clase de la entrada y no requiere instalar una JVM. La CLI, el SDK de C, el worker y el banco de trabajo de escritorio comparten el informe `language-recovery-v1` y los mismos diagnósticos por método.

```sh
neverd java library.jar --inventory --release=17
neverd java library.jar --release=17 --class=example/Calculator --method='sum(II)I'
neverd java library.jar --release=17 --class=example/Calculator --method='sum(II)I' --view=ir
neverd java library.jar --component=4 --view=bytecode
neverd java Example.class --dependency=interfaces.jar --dependency=base.jar --json -o report.json
```

## Cobertura por versión

| Perfil de clase | Cobertura |
| --- | --- |
| 45.0–45.3 (Java 1.0 / 1.1) | Longitudes `Code` cortas de las primeras versiones y salida real de compilador, incluido el bytecode anterior a los stack maps; la aritmética, el flujo de control y el catch tipado de las muestras se recuperan como Java |
| 46–65 (Java 1.2–21) | Una clase de compilador por versión mayor, con salidas nativas de 8, 11, 17 y 21; IR tipado, elevación a Java método a método y cualificación del comportamiento |
| 66–71 (Java 22–27) | Una clase de compilador por versión mayor, con el mismo subconjunto y la misma cualificación |
| Vista previa | Desde la versión mayor 56, la versión menor 65535 exige la versión de ejecución correspondiente, indicada de forma explícita, y `--enable-preview`; la menor 0 selecciona el bytecode ordinario |
| Metadatos de Kotlin 1.9.0 y 2.4.0 | Dos versiones de metadatos registradas en clases de versión mayor 61; la vista de método usa la semántica de la JVM y la representación en Java |

Una versión de archivo class identifica un formato, no una versión del lenguaje: una cabecera 45.3 puede significar Java 1.0 o 1.1, y los compiladores recientes pueden apuntar a formatos antiguos. El reconocimiento, el inventario, la decodificación, la elevación tipada y la recuperación de Java tienen resultados independientes, y una versión mayor futura produce un diagnóstico de versión. Las reglas formales están en la [especificación de la JVM](https://docs.oracle.com/javase/specs/jvms/se27/html/jvms-4.html).

## Selección de miembros y pruebas

- La vista predeterminada de un JAR selecciona las entradas base. Con un entorno de ejecución explícito y el atributo `Multi-Release` activado en el manifiesto principal, cada ruta lógica elige la variante elegible más alta, de modo que una solicitud para Java 17 puede seleccionar una entrada de `META-INF/versions/11/`. Todas las variantes físicas siguen visibles con su ruta de miembro y su extensión almacenada, y cada archivo legible lleva el SHA-256 de sus bytes descomprimidos. Un selector de componente permite inspeccionar una entrada no seleccionada. El tratamiento de archivos sigue la [especificación JAR](https://docs.oracle.com/en/java/javase/26/docs/specs/jar/jar.html).
- La identidad de una clase se deriva de la entrada, el artefacto contenedor, el miembro físico, la variante, el entorno de ejecución solicitado y el nombre interno; los métodos usan el nombre sin procesar y el descriptor. Las filas de instrucciones llevan PC relativos al método, desplazamientos físicos, sucesores y líneas Java asociadas. La tabla de números de línea original, la tabla de variables locales y las firmas genéricas siguen disponibles por separado, mientras que los nombres de parámetros y variables locales mostrados son marcadores deterministas.
- Las opciones `--dependency` repetidas aportan archivos class o JAR locales en orden. El grafo de componentes registra las definiciones ausentes, los candidatos ambiguos y su orden; si falta una definición necesaria o es ambigua, el frontend tipado deja sin resolver la pregunta de asignabilidad. La reflexión, la carga de bibliotecas y el enlace dinámico siguen siendo aristas explícitas sin resolver. Los métodos de arranque, los inicializadores estáticos y los cargadores de clases nunca se ejecutan.

## Vistas de método y resultados

- La vista de bytecode muestra las instrucciones decodificadas, las referencias del pool de constantes, los manejadores en orden de despacho y las ubicaciones originales. El IR tipado sigue las variables locales, las identidades de asignación y de constructor, las fusiones y los sucesores normales y excepcionales. Un método mal formado o no admitido conserva su propio diagnóstico y la última vista disponible, y los demás métodos siguen accesibles.
- El renderizador de Java maneja expresiones cualificadas, efectos sobre campos, constructores, ramas y bucles estructurados, regiones switch, catch tipados únicos, y lambdas SAM enteras y concatenación de cadenas admitidas. Las regiones de monitor generales, las subrutinas heredadas, las uniones complejas, la limpieza con varios manejadores, try-with-resources y las llamadas dinámicas no admitidas siguen cubiertas por el bytecode o el IR.
- Una fila `reconstructed_source` contiene el Java generado para un método, `extracted_source` el texto original adjunto y `disassembly_only` la evidencia decodificada, posiblemente con IR tipado. Un componente o trabajo puede informar `partial_reconstruction`, `malformed`, `budget_exceeded`, `unsupported` o `cancelled`, con el motivo y el desplazamiento de entrada cuando existen. Las anotaciones de Kotlin conservan su propia versión de metadatos y sus valores; véase la [documentación de metadatos de Kotlin](https://kotlinlang.org/docs/metadata-jvm.html).
- En el banco de trabajo, abra **Paleta de comandos → Inspeccionar clases JVM y archivos JAR…**, elija una versión y después un miembro físico y una clave de método sin procesar. Las pestañas muestran Java, bytecode, IR tipado y evidencia del artefacto. Seleccionar una instrucción localiza su línea de código fuente, y seleccionar una línea resalta sus instrucciones. Copiar actúa sobre la pestaña activa, las exportaciones crean un archivo nuevo y la exportación de un informe completo incluye las pestañas no abiertas.

## SDK y límites

- El punto de entrada de C es `neverd_jvm_recover_json_v1(path, options_json, stop, context)`; libere la cadena devuelta con `neverd_free_string`. La operación del worker es `jvm_recover`, con una ruta y las mismas opciones. Los selectores son `release`, `preview`, `inventory`, `class`, `method`, `component` y `dependencies` (en orden). Un índice acotado, local al proceso, atiende solicitudes de método sucesivas cuando coinciden los resúmenes de contenido, los nombres y el orden de entrada, la vista de ejecución y los límites de admisión.
- Los límites predeterminados son 32 MiB de entrada incluidas las dependencias, 64 MiB de archivos expandidos, 4 MiB por miembro de clase o de código fuente, 4.096 componentes, 32 dependencias y 4 MiB de informe. Las opciones del SDK permiten reducir `max_member_bytes`, `max_expanded_bytes`, `max_method_work` y `max_job_items`.
- El lector de archivos admite el entramado ZIP32 de un solo disco, entradas almacenadas y deflate. Los contenedores ZIP64 y de varios discos producen diagnósticos explícitos, y los archivos anidados siguen siendo opacos. Un error global de contenedor rechaza el contenedor, mientras que los errores por miembro conservan resultados independientes. La cancelación se comprueba en los límites de archivo y de análisis sintáctico, y durante el análisis del bytecode.
- Los fixtures de `unittests/jvm/fixtures` registran fuentes propias, indicadores del compilador, hashes y observaciones independientes de `javap -v -p -c -s`. `qualify.py` los regenera con las cadenas de herramientas locales (`--jdk8`, `--jdk11`, `--jdk17`, `--jdk21`, `--current`, `--ecj`, `--kotlin` repetible), y `qualify_behavior.py` ejecuta las compilaciones original y recuperada con el mismo arnés. El análisis en producción solo lee los bytes del artefacto.
