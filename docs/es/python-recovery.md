**Idiomas**: [English](../python-recovery.md) | [简体中文](../zh-CN/python-recovery.md) | [繁體中文](../zh-TW/python-recovery.md) | [日本語](../ja/python-recovery.md) | [한국어](../ko/python-recovery.md) | [Français](../fr/python-recovery.md) | [Deutsch](../de/python-recovery.md) | [Español](python-recovery.md) | [Italiano](../it/python-recovery.md) | [Русский](../ru/python-recovery.md) | [العربية](../ar/python-recovery.md)

[← Índice de documentación](README.md)

# Recuperación de artefactos de Python

Arrastre el archivo al [banco de trabajo](gui.md) para ver el código fuente junto a las instrucciones originales.

> Esta página resume la [guía en inglés](../python-recovery.md). Conserva los comandos, las entradas admitidas, la tabla de versiones de CPython, los campos y límites del informe y los comandos de calificación; el detalle de la cobertura de cada fixture queda en la guía en inglés.

Use **Paleta de comandos → Recuperar código fuente Python…** o `neverd python` para inspeccionar un archivo o un directorio de PyInstaller. Ambos usan el mismo lector C++ sin conexión y el mismo informe `language-recovery-v1`. El lector trata los objetos de código como datos, así que la recuperación no necesita un intérprete de Python ni un empaquetador.

```sh
neverd python module.pyc
neverd python module.pyc --json -o report.json
neverd python module.pyc --function=1 -o function.py
neverd python dist/game --json -o components.json
neverd python dist/game --component=7 --json -o module-report.json
neverd python dist/game --component=7 --function=1 -o member-function.py
neverd python dist/game --native=12 -o extension.so
neverd python entry.marshal --profile=cpython-3.10
```

Los ID de componente se leen en el inventario; los ID de función pertenecen al informe del componente seleccionado o de los scripts de entrada. La vista de paquete predeterminada muestra los scripts de entrada y selecciona el último script en orden de ejecución. Seleccione un módulo para solicitar sus propias funciones, o una instrucción para saltar a su línea reconstruida cuando exista. **Evidencia** expone los mismos diagnósticos y correspondencias que el JSON. Copiar y exportar el código afectan a la función seleccionada, la exportación del informe incluye el inventario completo de la solicitud y toda exportación a archivo exige una ruta nueva. Ctrl+C o **Cancelar** detiene el trabajo.

Una exportación de código fuente Python se completa con éxito cuando el cuerpo solicitado está disponible, y la exportación JSON lo hace para los informes completos de código fuente, desensamblado e inventario. Un trabajo parcial o fallido también escribe su JSON de diagnóstico y devuelve un estado distinto de cero. El comando nativo exporta los bytes seleccionados tras volver a comprobar su SHA-256, abre una sesión de análisis nativo normal e imprime las funciones que descubre; **Abrir en el análisis nativo…** realiza la misma comprobación de identidad antes de abrir el archivo en el banco de trabajo.

## Entradas

| Archivo | Evidencia y resultado |
| --- | --- |
| `.py` original | `extracted_source`. Las exportaciones conservan los bytes exactos, incluidos el BOM y los finales de línea. UTF-8, ASCII y Latin-1 tienen vista de texto; otras codificaciones conservan bytes exportables y un diagnóstico de visualización. |
| `.pyc` | El número mágico determina los formatos de los objetos de código, los opcodes y la tabla de líneas, y las cabeceras de marca de tiempo o de hash conservan sus propios campos. Saber si el archivo fuente está al día exige el original correspondiente. |
| Código marshal sin procesar | Un archivo `.marshal` exige un perfil de CPython calificado indicado de forma explícita. El código empaquetado toma su versión del cookie que lo envuelve o del número mágico de PYZ, y la evidencia contradictoria produce un diagnóstico. |
| PyInstaller onefile, onedir, CArchive y PYZ | Los nombres, rangos y solapamientos de los miembros se validan antes de expandir los miembros zlib. El inventario abarca scripts de entrada, módulos, paquetes, datos e imágenes nativas; las dependencias externas conservan sus nombres de paquete y de miembro, con `missing_member` para las entradas sin resolver. |
| Cython, Nuitka y otras imágenes nativas | Los objetos Mach-O, ELF y PE válidos se encaminan al backend nativo, y un símbolo `PyInit_` identifica la evidencia de una extensión. Las imágenes sin símbolos pueden conservar solo su formato nativo. |
| Ren’Py | El perfil `renpy` acepta código fuente Python admitido, bytecode en disco y miembros de PyInstaller con evidencia de versión. Los contenedores de scripts de Ren’Py (`.rpyc`) no se admiten. |

## Tabla de versiones de CPython

Cada fila usa un archivo de bytecode producido por el intérprete de CPython indicado. El fixture contiene un módulo, dos objetos de código anidados, aritmética y una condición; el desensamblado del compilador aporta desplazamientos de bytes y mnemónicos independientes, y ejecutar el módulo recuperado en el mismo intérprete comprueba ambas ramas y los resultados de las funciones. Un número mágico identifica un formato en disco, y varias versiones de parche pueden compartirlo.

| CPython | Generador probado | Bytes mágicos, en orden de archivo |
| --- | --- | --- |
| 0.9.8 | 0.9.8 | 94 94 94 00 |
| 0.9.9 | 0.9.9 | 01 99 99 00 |
| 1.0 | 1.0.1 | 02 99 99 00 |
| 1.1 | 1.1.1 | 03 99 99 00 |
| 1.2 | 1.2 | 03 99 99 00 |
| 1.3 | 1.3 | 89 2e 0d 0a |
| 1.4 | 1.4 | 04 17 0d 0a |
| 1.5 | 1.5.2 | 99 4e 0d 0a |
| 1.6 | 1.6 | fc c4 0d 0a |
| 2.0 | 2.0.1 | 87 c6 0d 0a |
| 2.1 | 2.1.3 | 2a eb 0d 0a |
| 2.2 | 2.2.3 | 2d ed 0d 0a |
| 2.3 | 2.3.7 | 3b f2 0d 0a |
| 2.4 | 2.4.6 | 6d f2 0d 0a |
| 2.5 | 2.5.6 | b3 f2 0d 0a |
| 2.6 | 2.6.9 | d1 f2 0d 0a |
| 2.7 | 2.7.18 | 03 f3 0d 0a |
| 3.0 | 3.0.1 | 3b 0c 0d 0a |
| 3.1 | 3.1.5 | 4f 0c 0d 0a |
| 3.2 | 3.2.6 | 6c 0c 0d 0a |
| 3.3 | 3.3.7 | 9e 0c 0d 0a |
| 3.4 | 3.4.10 | ee 0c 0d 0a |
| 3.5 | 3.5.0, 3.5.10 | 16 0d 0d 0a, 17 0d 0d 0a |
| 3.6 | 3.6.15 | 33 0d 0d 0a |
| 3.7 | 3.7.17 | 42 0d 0d 0a |
| 3.8 | 3.8.20 | 55 0d 0d 0a |
| 3.9 | 3.9.6 | 61 0d 0d 0a |
| 3.10 | 3.10.16 | 6f 0d 0d 0a |
| 3.11 | 3.11.11 | a7 0d 0d 0a |
| 3.12 | 3.12.8 | cb 0d 0d 0a |
| 3.13 | 3.13.3 | f3 0d 0d 0a |
| 3.14 | 3.14.5 | 2b 0e 0d 0a |
| 3.15 | 3.15.0 | 52 0e 0d 0a |

- CPython 1.1 y 1.2 comparten la misma firma en disco y el mismo formato de instrucciones: la detección automática informa de ambos candidatos y un perfil explícito selecciona el generador registrado. CPython 0.9.8 omite los nombres de código, así que los nombres de función proceden de una asignación envolvente demostrada.
- Las funciones anidadas se pueden seleccionar de forma independiente, y sus informes indican si los valores predeterminados de los parámetros provienen de un enlace de la función envolvente o solo se disponía de los nombres de parámetros del objeto de código. Un operando ausente, una instrucción no admitida o una región de limpieza no demostrada llevan un diagnóstico propio de la función, y las funciones hermanas calificadas siguen siendo accesibles.
- CPython 3.11 y posteriores conservan los rangos de caché en disco, los datos de ubicación y las regiones de la tabla de excepciones. Las funciones que quedan fuera de las reglas de código fuente verificadas conservan la evidencia de sus instrucciones decodificadas.

## Cómo leer el informe

- `components` almacena el nombre lógico del miembro, su padre, ID, tamaño, el SHA-256 del contenido y el backend; los miembros comprimidos también registran su tamaño y hash almacenados. `stored_offset` es relativo al contenedor inmediato, mientras que `stored_file_offset` y `data_file_offset` están presentes cuando se conoce la posición física en un archivo de respaldo. La raíz onedir calcula el hash de los nombres ordenados y de las identidades de archivo.
- `functions` da los desplazamientos del objeto de código y del bytecode en el componente expandido; cuando la decodificación terminó, cada instrucción tiene un PC en bytes, un desplazamiento en el componente, una longitud codificada y sucesores de flujo de control validados. `original_line` se refiere a la tabla de líneas del compilador y `source_line` a la función mostrada. En 3.11, `opcode_pc` identifica el opcode tras los posibles prefijos de operando, `cache_units` cuenta las celdas de dos bytes posteriores y `exception_regions` da los rangos de bytes protegidos semiabiertos, los destinos de los manejadores, la profundidad de desenrollado y el indicador de instrucción guardada.
- Una instrucción cuyo operando designa una entrada del objeto de código lleva `argument`: la constante escrita en Python, el nombre, la variable local, de celda o libre, la comparación, o el operador de `BINARY_OP`, `IS_OP` y `CONTAINS_OP`. Una entrada de más de 48 bytes se nombra por su posición, como `constants[6]`. Cada función enumera las tablas que indexan sus operandos: `constants` (cada una mostrada hasta 1.024 bytes y marcada donde se corta, `null` más allá de los 256 KiB de texto de constantes del trabajo, con `constants_complete: false`), `names`, `locals` y, antes de 3.11, `cells` y `free`.
- `reconstructed_source` y `extracted_source` publican código fuente de procedencia distinta, y `disassembly_only` publica la evidencia decodificada. `available` identifica un módulo empaquetado seleccionable y `metadata_only` describe el inventario o una ruta nativa. Los resultados parciales, mal formados, no admitidos, ausentes, cancelados, de E/S y de presupuesto conservan estados explícitos. En la extracción que conserva los bytes, `source_base64` tiene prioridad sobre el texto opcional que se muestra.
- Un trabajo admite 256 MiB de entradas, 32 MiB por miembro descomprimido y 128 MiB de expansión acumulada. Otros límites son 4.096 componentes, profundidad 64, 131.072 objetos y ranuras de marshal, 1.024 objetos de código, 16.384 palabras de instrucción, 1 MiB de presupuesto de trabajo sobre el código fuente y 4 MiB de informe serializado. Un diagnóstico de presupuesto identifica el trabajo que no pudo terminar.

## Reproducir la calificación

- Las fuentes propias y los manifiestos de `unittests/python/fixtures` registran la versión del generador, la plataforma, la arquitectura, las opciones de compilación, los resúmenes, los bytes y observaciones independientes de las instrucciones. El CTest habitual usa los artefactos almacenados y no necesita ningún generador; la comparación de comportamiento solo se aplica a estos programas controlados.
- Con CPython 3.10.16, `python unittests/python/qualify.py --neverd /path/to/neverd` compara las observaciones de recompilar el original propio y su texto recuperado con la misma optimización. Añada `--check-producer` (con PyInstaller 6.16.0 y Clang) para regenerar las entradas del manifiesto y `--bundles` para construir distribuciones completas onefile y onedir. Con CPython 3.11.11, `python unittests/python/qualify311.py` reproduce el formato en disco y la referencia de desenrollado.
- Para cada entrada de `fixtures/releases.json`, ejecute `python3 unittests/python/qualify_releases.py /path/to/python EXACT_VERSION --cli /path/to/neverd`. Regenera el bytecode propio, compara los desplazamientos y los nombres de las instrucciones y ejecuta solo el programa de prueba recuperado.

Los formatos de bytecode, ubicaciones, excepciones y empaquetado dependen de la versión. Referencias: [desensamblado de CPython 3.10](https://docs.python.org/3.10/library/dis.html), [desensamblado de CPython 3.11](https://docs.python.org/3.11/library/dis.html), [codificación de ubicaciones de 3.11](https://github.com/python/cpython/blob/v3.11.11/Objects/locations.md), [tablas de excepciones de 3.11](https://github.com/python/cpython/blob/v3.11.11/Objects/exception_handling_notes.txt), [PEP 552](https://peps.python.org/pep-0552/), [PEP 626](https://peps.python.org/pep-0626/) y [formatos de archivo de PyInstaller](https://pyinstaller.org/en/stable/advanced-topics.html#inspecting-archives).
