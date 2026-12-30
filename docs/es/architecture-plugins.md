**Idiomas**: [English](../architecture-plugins.md) | [简体中文](../zh-CN/architecture-plugins.md) | [繁體中文](../zh-TW/architecture-plugins.md) | [日本語](../ja/architecture-plugins.md) | [한국어](../ko/architecture-plugins.md) | [Français](../fr/architecture-plugins.md) | [Deutsch](../de/architecture-plugins.md) | [Español](architecture-plugins.md) | [Italiano](../it/architecture-plugins.md) | [Русский](../ru/architecture-plugins.md) | [العربية](../ar/architecture-plugins.md)

[← Índice de documentación](README.md) · [Python SDK](python-plugins.md)

# Cómo escribir un plugin de arquitectura

Un plugin de procesador puede definir el formato del archivo, los registros, los límites de
cada instrucción, su desensamblado y su semántica LowIR. No hace falta añadir una arquitectura
al núcleo de NeverD. Registre el plugin una vez y use el entorno habitual: abra el archivo,
vea el desensamblado, pulse Espacio para el grafo de flujo de control y F5 para el pseudocódigo.

En la línea de órdenes, `neverd arch` solo carga el archivo Python que indique con `--plugin`.
No busca otros plugins ni abre la entrada como un ejecutable nativo.
**Revise el código y use solo plugins de confianza**. Incluso `--list` importa el módulo con sus permisos.

<!-- i18n-section: examples -->
## Probar los dos ejemplos

Prepare una [compilación Release](../../CONTRIBUTING.md#choose-a-build-profile) con
`NEVERD_BUILD_SHARED=ON`, `NEVERD_ENABLE_PYTHON_PLUGINS=ON` y los archivos de desarrollo de
CPython 3.10 o posterior. Para la interfaz gráfica active `NEVERD_BUILD_GUI=ON`. Si solo usa la
CLI, omita los objetivos `neverd-gui` y `neverd-worker`. Ejecute los comandos desde la raíz del
repositorio y compruebe que los nombres de salida están libres. Si ya instaló el paquete, omita
la compilación y ajuste `nd` y `sdk` al ejecutable y al SDK de Python de esa misma distribución.

```sh
python3 scripts/build.py build-release --target neverd neverd-gui neverd-worker --parallel 4
nd=build-release/bin/neverd
sdk=build-release/bin/sdk/python

python3 -c 'open("tiny8.bin", "xb").write(bytes.fromhex("10 29 20 01 ff"))'
"$nd" arch --plugin "$sdk/examples/tiny_arch.py" tiny8.bin

python3 "$sdk/fixtures/architecture_demo.py" zen2-demo.bin
zen="$sdk/examples/zenella.py"
"$nd" arch --plugin "$zen" --list
"$nd" arch --plugin "$zen" --view disasm zen2-demo.bin
"$nd" arch --plugin "$zen" --view lowir zen2-demo.bin
"$nd" arch --plugin "$zen" --view cfg zen2-demo.bin
"$nd" arch --plugin "$zen" zen2-demo.bin
"$nd" arch --plugin "$zen" --view report --json -o report.json zen2-demo.bin
```

[Tiny8](../../pluginsdk/python/examples/tiny_arch.py) pone 41 en `acc`, suma 1 y retorna.
[El segundo ejemplo](../../pluginsdk/python/fixtures/architecture_demo.py) contiene **datos
sintéticos para el analizador, no una actualización de CPU**. En `uc_1fc0` se calcula
`rdx = rax - 42` y `uc_zf` indica si el resultado es cero. Si lo es, `rcx = rax ^ 0x55`;
en caso contrario, `rcx = rax + 1`. La aritmética es módulo 2⁶⁴. El valor devuelto indica el
estado de finalización según la ABI de recuperación, no el contenido de `rcx`.

La lista lineal muestra 320 registros, incluidas las posiciones sin usar. De los 2304 bytes
mapeados, se alcanzan 72: tres bloques y diez instrucciones, entre ellas dos palabras de secuencia.

```text
[0x380, 0x398) -> 0x3a4, 0x398
[0x398, 0x3a4) -> exit
[0x3a4, 0x3c8) -> exit
```

<!-- i18n-section: workbench -->
## Abrir el ejemplo en el entorno gráfico

1. Inicie la misma compilación de NeverD. Elija **Plugins → Administrador de plugins… →
   Registrar procesador…**. Seleccione `sdk/python/examples/zenella.py`, compruebe la ruta y
   confirme que confía en el código. No es un manifiesto de proceso de la interfaz gráfica.
   Basta con el archivo de ejemplo, sin informe de la CLI ni visor independiente.
2. Abra `zen2-demo.bin` con **Archivo → Abrir**. La cabecera selecciona
   **Zenella — amd_zen2_ucode**. Conserve el desplazamiento y la entrada predeterminados.
   En «Funciones», abra `uc_1fc0` y busque `mov.q rcx, rax` en `0x380`.
3. Pulse **Espacio** en el desensamblado. El bloque que contiene `0x390` lleva a `0x398` y
   `0x3a4`. Pulse **F5** para la función actual. Compruebe el incremento en una rama y el XOR
   con `0x55` en la otra. El grafo y el pseudocódigo usan las operaciones verificadas, no el
   texto del desensamblado. Sitúe el cursor sobre el XOR y pulse **Tab** para volver a `0x3a4`.
4. Registre también `examples/tiny_arch.py`. Al abrir `tiny8.bin` elija **Tiny8 — tiny8** a mano.
   El PC `0x0` es válido. F5 muestra que `state->acc` pasa a valer `0x2A`.

El registro guarda una **ruta local**. Un script activo puede ejecutarse en el proceso de análisis
desde la identificación del archivo, sin aislamiento. Puede desactivarlo o quitar el registro sin
borrar el archivo. Tras modificarlo, vuelva a abrir la entrada. El archivo `load.json` del proyecto
guarda el nombre del plugin, el ID de la ISA, el desplazamiento y la entrada lógica opcional, nunca
una ruta de Python. En otro equipo registre antes su propia copia de confianza. El desplazamiento
localiza el contenedor; la entrada es un PC lógico, como `0x3a4` para el segundo paquete.
No le sume el desplazamiento.

Dispone de la lista de instrucciones, el CFG alcanzable, LowIR y el código fuente. No se presupone
una ABI nativa ni se habilitan la descompilación rápida nativa o los parches en ensamblador.
Un procesador que solo desensambla no genera CFG ni pseudocódigo. Si falla la decodificación,
se conserva la parte ya decodificada y se explica el motivo. NeverD no inventa la semántica restante.
Para adaptar un plugin, implemente el mapeo, la decodificación y la semántica, no las importaciones
de Binary Ninja. Ambos ejemplos usan solo el SDK de NeverD y la biblioteca estándar de Python.

<!-- i18n-section: authoring -->
## Crear su propio procesador

Copie [Tiny8](../../pluginsdk/python/examples/tiny_arch.py) como `mine.py` en la raíz del repositorio.
Cambie el nombre `Tiny8` por `TinySub` y el ID `tiny8` por `tiny_sub`. Para añadir una resta,
incluya `0x21` en la tupla que sigue a `if opcode not in` en `decode` e inserte las dos líneas
siguientes justo después de `n = data[1]`. Conserve los cuatro espacios de sangría.

```python
    if opcode == 0x21:
        return Instruction(2, f"sub acc, {n}", (op("INT_SUB", ACC, const(n, 1), out=ACC),))
```

```sh
python3 -c 'open("tiny-sub.bin", "xb").write(bytes.fromhex("10 29 21 01 ff"))'
"$nd" arch --plugin ./mine.py tiny-sub.bin
```

Estos bytes representan `41 - 1`. Registre `mine.py` y abra `tiny-sub.bin` con **TinySub — tiny_sub**.
Tanto la CLI como F5 deben mostrar `0x28` en `state->acc`. A continuación adapte `load` y `decode`
a su formato y juego de instrucciones. No necesita recompilar ni instalar Binary Ninja.

1. Decore una subclase de `ArchitecturePlugin` con
   `@Plugin(name=..., version=..., type=PluginType.PROCESSOR)`. Defina `architectures` como una tupla
   de descriptores `Architecture` con IDs únicos. Un archivo admite varias ISA. Si solo quiere
   desensamblar, omita los registros. Implemente `probe(data)` solo si el contenido identifica la
   ISA de forma fiable. Devuelva el ID registrado o `None`. Sin detección sigue disponible la selección manual.
2. Declare `Register(name, offset, size)` en orden creciente de desplazamiento en bytes, sin solapamientos.
   Use identificadores de C únicos que no sean palabras reservadas y anchos de 1, 2, 4 u 8 bytes.
   El último campo determina el final del banco. `reg.view(2, 1)` solo accede a los bytes 1 y 2.
   Si la ISA borra los bytes superiores, emita una extensión explícita.
3. `load(data, architecture)` recibe los bytes a partir del desplazamiento elegido y un ID opcional.
   Valide el contenedor, rechace las selecciones ambiguas y devuelva
   `ArchitectureImage(isa, code, decode, base=..., labels=..., metadata=...)`.
   `base` es el PC lógico de `code[0]`. Las etiquetas también nombran PC lógicos. Para un fragmento
   exacto de `data`, indique la posición relativa con `file_offset=...`. El SDK coteja los bytes y
   deduce cero para la entrada completa sin cambios. Omita el parámetro si transforma el código.
   Use metadatos compatibles con JSON. `regions=(FileRegion(name, offset, size, kind), ...)`
   identifica intervalos ordenados y disjuntos relativos a `data`. La vista `info` suma el
   desplazamiento del contenedor para obtener posiciones absolutas.
4. `decode(window, pc)` recibe hasta 4096 bytes del intervalo actual y devuelve
   `Instruction(size, text, (op(...), ...))`. Las llamadas no tienen por qué seguir el orden lineal.
   Para consultar instrucciones vecinas use los bytes mapeados y el PC, no el estado de la última
   llamada. Respete el orden de bytes de la ISA; el banco de estado siempre es little-endian.
5. `const(value, size)` expresa un patrón de bits sin signo; `temp(byte_offset, size)` es un temporal
   local de la instrucción. Un `COND_BR` directo requiere un destino de ocho bytes y una condición
   de uno. `RETURN` termina la ruta. Consulte el [contrato de operaciones](../bytecode-profiles.md#semantic-contract).
   Si solo conoce el tamaño, devuelva `Instruction(size, text, unsupported=reason)`. Si ni siquiera
   conoce el tamaño, lance `ValueError`. Nunca lo sustituya por un NOP.
6. Por defecto una función abarca desde la entrada hasta el final del mapeo. Para varias funciones
   declare intervalos disjuntos con extremo final excluido mediante
   `functions=(FunctionRange(entry, end, name), ...)`. Use `bindings={pc: name}` para llamadas directas
   externas. Al elegir una entrada, las demás funciones declaradas son destinos de llamada con nombre.

El SDK comparte el decodificador con los [perfiles de bytecode externos](../bytecode-profiles.md).
NeverD verifica anchos, flujo de datos de temporales, destinos, solapamientos y enlaces de llamadas.
Construye los bloques LowIR alcanzables antes de adaptar los registros a la ABI de estado. El resultado
refleja la semántica del plugin, no prueba que coincida con el hardware.

<!-- i18n-section: interfaces -->
## Vistas e interfaces

| Opción | Resultado |
| --- | --- |
| `--list` | IDs, orden de bytes y capacidad de desensamblado y traducción, sin entrada |
| `--view info` | Regiones, mapeo, campos, etiquetas, intervalos declarados y metadatos |
| `--view disasm` | Lista lineal y motivos de rechazo para registros de tamaño conocido |
| `--view check` | Validación nativa y recuentos de elementos alcanzables, sin ejecución |
| `--view lowir` | Instrucciones alcanzables validadas y operaciones escalares del plugin |
| `--view cfg` | Bloques semiabiertos y PC lógicos sucesores antes de adaptar la ABI |
| `--view xrefs` | Saltos y llamadas directos por PC de origen, sin continuación secuencial implícita |
| `--view pseudocode` (predeterminada) | HighC con campos de registros, para leer y no para compilar |
| `--view report --json` | Pseudocódigo, CFG, referencias directas y desensamblado alcanzable en un recorrido |
| `--view highc` / `--view llvmc` | C con banco de bytes del llamador; `--optimize` solo con `llvmc` |

`--arch ID` elige la ISA, `--offset N` localiza el contenedor y `--entry PC` elige la entrada lógica
(en decimal o con `0x`). `--entry 0x3a4` selecciona solo el segundo paquete. `--json` devuelve campos
estructurados y `-o PATH` solo crea archivos nuevos. Una operación alcanzable no admitida impide la
recuperación completa y no se entrega código parcial. El límite de entrada es de 64 MiB.
No se ejecutan las instrucciones ni el C generado. En C, `LOAD` y `STORE` usan **direcciones del
anfitrión** aportadas por el llamador, no memoria invitada mapeada. Consulte la
[semántica del estado](../bytecode-profiles.md#semantic-contract).

En Python, `plugin.analyze(data, view="report", ...)` devuelve un diccionario. Para `list`, `probe`,
`info` y `disasm` basta el SDK. Para la recuperación use el anfitrión integrado o importe `HostAPI`
desde `neverd_plugin.ffi` y pase `api=HostAPI(ctypes.CDLL(path_to_matching_libneverd))`.
En la [API de C](../../include/neverd/sdk/NeverDCAPIPlugin.h), llame a `neverd_plugins_architecture_json_v1`
tras `neverd_plugins_load_file` y `neverd_plugins_init`. Envíe `{"schemaVersion":1,"view":"report"}`
y, si procede, `architecture`, `entry`, `offset` y `optimize`. Un puntero nulo indica error del
anfitrión (`neverd_last_error`); si no, lea `ok` y `text` o `error` del JSON. Libere la cadena con
`neverd_free_string` y finalice los plugins.

Para usar la **sesión de archivo** de la interfaz, cargue e inicialice el plugin en esa sesión.
Pase `{"loader":"plugin","plugin":"Zenella","processor":"amd_zen2_ucode"}` a
`neverd_session_set_load_options` y llame a `neverd_session_load`. Use PC lógicos con
`neverd_function_disasm_json`, `neverd_cfg_json` y `neverd_decompile`. Mantenga el plugin inicializado
hasta terminar las consultas.

<!-- i18n-section: zenella -->
## Ejemplo Zenella y limitaciones

[zenella.py](../../pluginsdk/python/examples/zenella.py) es un ejemplo independiente para NeverD,
basado en el estudio de formatos e instrucciones de [Zenella v2.2.0 de Kaya Ercihan](https://github.com/amd-zenith/zenella/tree/687d821f7670761a7512ee3bbe2d5e51b849a8d5)
(GPL-3.0-only). No importa ni distribuye la implementación para Binary Ninja.

- `amd_zen1_ucode` y `amd_zen2_ucode`: formato 0x8004 de 0xc80 bytes. A partir de 0x380 hay
  64 paquetes, cada uno con cuatro operaciones de 64 bits y una palabra de secuencia de 32 bits.
  Los nombres de ROM `uc_1fc0` a `uc_1fff` identifican sus inicios. Se modelan movimientos, casos
  extremos de MOVXY, aritmética entera, acarreo y préstamo, lógica, desplazamientos y rotaciones
  con inmediato acotado, algunos accesos segmentados, pruebas de indicadores, ramas directas dentro
  del rango y acciones de secuencia. El estado ocupa 312 bytes: 32 registros y seis bases de segmento
  de ocho bytes, más dos grupos de cuatro indicadores booleanos de un byte. SF/OF son entradas; no
  se suponen escrituras. La traducción se detiene ante efectos desconocidos en los indicadores,
  recuentos no demostrados, selección condicional MOVXY, modificadores sin modelar o destinos ROM fuera del mapa.
- `amd_zen5_ucode`: 0x3820 bytes. El selector de la segunda cabecera en 0x322 elige la vista de
  coincidencia/máscara 0x8015 en 0x420 o la de candidatos serializados 0x8010 en 0x418. Solo se
  muestran campos inferidos y palabras de secuencia almacenadas, sin deducir flujo ni pseudocódigo.
- `amd_prezen_ucode`: tríadas K8/K10 de 28 bytes y metadatos de los manejadores, solo en lista.
  Las direcciones lógicas empiezan en 0x15000, no en el desplazamiento de archivo 0x40.

El analizador lee un registro en la posición indicada. Rechaza formatos truncados, ISA incompatibles
y cuerpos modernos cifrados. No autentica, modifica, instala ni ejecuta actualizaciones.
Las pruebas usan datos sintéticos y no certifican la conformidad del hardware.
