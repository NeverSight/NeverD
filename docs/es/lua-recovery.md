**Idiomas**: [English](../lua-recovery.md) | [简体中文](../zh-CN/lua-recovery.md) | [繁體中文](../zh-TW/lua-recovery.md) | [日本語](../ja/lua-recovery.md) | [한국어](../ko/lua-recovery.md) | [Français](../fr/lua-recovery.md) | [Deutsch](../de/lua-recovery.md) | [Español](lua-recovery.md) | [Italiano](../it/lua-recovery.md) | [Русский](../ru/lua-recovery.md) | [العربية](../ar/lua-recovery.md)

[← Índice de documentación](README.md)

# Recuperación de código fuente de Lua

Arrastre el archivo al [banco de trabajo](gui.md) para ver el código fuente junto a las instrucciones originales.

> Esta página resume la [guía en inglés](../lua-recovery.md). Conserva los comandos, la tabla de versiones y perfiles, los estados del resultado, los límites de seguridad y los comandos de verificación; los detalles de formato y de emisión de cada versión quedan en la guía en inglés.

Ejecute `neverd lua` o elija **Paleta de comandos → Reconstruir código Lua…**. Ambos usan el mismo lector C++ sin conexión, y el banco de trabajo envía la solicitud a su worker de análisis. Elija **Luau oficial** para un artefacto de un compilador estándar, o **Luau oficial 0.659** para exigir las versiones de bytecode y de tipos de esa versión. El bytecode de Luau no tiene una firma que lo identifique, así que un nombre de archivo por sí solo no basta para determinar la codificación de sus opcodes.

```sh
neverd lua sample.luac
neverd lua sample.luac --json -o inventory.json
neverd lua sample.luac --prototype=1 -o function.lua
neverd lua game.luauc --profile=luau-0.659
```

La vista de código predeterminada selecciona el prototipo de entrada. El informe JSON enumera los ID de prototipo (numerados desde cero), el código, los diagnósticos y los datos de navegación. En el banco de trabajo, seleccione un prototipo y una fila de bytecode para saltar a la línea de código correspondiente; **Evidencia** muestra la cabecera, los metadatos de depuración y el SHA-256 de la entrada. Copiar y exportar el código afectan al prototipo seleccionado, la exportación del informe incluye todos los prototipos y las exportaciones a archivo siempre crean uno nuevo. Ctrl+C en la CLI y **Cancelar** en el diálogo solicitan la detención; cerrar el diálogo libera su worker.

## Cobertura por versión

| Entrada o perfil seleccionado | Identificación | Validado con |
| --- | --- | --- |
| UTF-8 `.lua`, `.luau` | Extensión y comprobación de texto | Extracción, copia/exportación y paridad entre CLI y GUI |
| PUC Lua 1.0, 1.1, 2.1, 2.2 | Entrada de código fuente; estas versiones se publicaron antes del compilador binario externo | Extracción UTF-8 |
| PUC Lua 2.4 | Firma y versión de disco 0x23 | 2.4, incluido un generador original de 32 bits |
| PUC Lua 2.5 y 3.0 | Versión de disco compartida 0x25 | 2.5 y 3.0 |
| PUC Lua 3.1 y 3.2 | Versiones de disco distintas 0x31 y 0x32 | 3.1 y 3.2.2 |
| PUC Lua 4.0 | Firma, versión 0x40 y sonda numérica | 4.0.1 |
| PUC Lua 5.0 | Firma, versión 0x50, formato de instrucciones y sonda numérica | 5.0.3 |
| PUC Lua 5.1 | Firma, versión 0x51, cabecera de ABI | 5.1.5 |
| PUC Lua 5.2 | Firma, versión 0x52, cabecera de ABI y cola | 5.2.4 |
| PUC Lua 5.3 | Firma, versión 0x53 y sondas numéricas | 5.3.6 |
| PUC Lua 5.4 | Firma, versión 0x54 y sondas numéricas | 5.4.8 |
| PUC Lua 5.5 | Firma, versión 0x55 y cuatro sondas de representación | 5.5.0 |
| LuaJIT 1.0 y 1.1 | Perfiles de ejecución explícitos y cabecera de Lua 5.1 compartida | 1.0.3 y 1.1.8 |
| LuaJIT 2.0 | ESC-LJ, volcado v1 | Revisión `d7b8df8edd962bd5acb800c86be5ad88d407bd37` |
| LuaJIT 2.1 | ESC-LJ, volcado v2 y marcas de compatibilidad | Ambos formatos de trama del volcado en la revisión `3bfb8fa4ab970b36d42d108ead04e92341c49998` |
| Luau oficial 0.659 | Perfil explícito, bytecode 6, versión de tipos 3 | Compilador `f8a1e0129dce62c8c07ed5828781438e74452671`, `-O0`, incluidos los metadatos de tipos de `-t1` |
| Luau oficial | Perfil explícito, versiones serializadas de 1 a 14, versiones de tipos de 1 a 3 cuando existen | Salida del compilador propio para cada versión serializada y las tres codificaciones de tipos |
| Otras revisiones, codificaciones o incrustaciones | Conserva la evidencia de versión y perfil disponible; los formatos no admitidos se detienen en su límite | Sin validar |

- Elija `luajit-1.0` para un generador LuaJIT 1.0 conocido: su cabecera alfa de Lua 5.1 coincide con la firma de archivo posterior, pero el formato de sus prototipos es distinto. El perfil `luajit-1.1` registra un runtime indicado por quien llama para el formato 5.1 estable. La detección automática informa de la familia de formato serializado y prueba el orden de registros alfa cuando falla el formato estable; ambos intentos comparten el presupuesto del trabajo.
- Los fixtures de PUC usan `int` de C de 32 bits, números binary64 y palabras de instrucción little-endian. El lector sigue el orden de bytes de la cabecera y el `size_t` serializado de 4 u 8 bytes; un `lua_Number` entero, los números de formato de chunk no estándar y otras representaciones numéricas dan un resultado «no admitido».
- La revisión del generador y la configuración GC64 de un volcado de LuaJIT no pueden deducirse de sus bytes. El perfil de Luau cubre los formatos serializados estables de las etiquetas upstream hasta la 0.748; el bytecode de clase experimental 100 y los codificadores de opcodes personalizados necesitan su propio formato.

## Cómo leer el resultado

- `language-recovery-v1` registra el SHA-256 de la entrada, el perfil seleccionado, la evidencia de la cabecera, el prototipo raíz y el inventario de funciones. Los desplazamientos de instrucción son desplazamientos de bytes del archivo, los PC cuentan palabras serializadas y los números de línea del código fuente empiezan en uno. Los nombres de depuración y los números de línea originales se mantienen separados de los nombres generados de registros y upvalues.
- El resultado global y cada función tienen un estado explícito. El texto sin formato produce `extracted_source` y un cuerpo totalmente expresado produce `reconstructed_source`. Una instrucción sin resolver, una ventana de resultados abierta, una vida útil de captura o una bifurcación sin resolver produce `partial_reconstruction` y un diagnóstico para ese prototipo, mientras que las funciones hermanas completadas y la evidencia del bytecode siguen siendo consultables.
- Los registros mal formados, los perfiles desconocidos, los fallos de E/S, el agotamiento del presupuesto y la cancelación tienen resultados distintos. La CLI termina con un código distinto de cero cuando la recuperación es incompleta y aun así puede exportar la evidencia con `--json`.
- Los analizadores leen bytes inmutables sin invocar un cargador de Lua, una VM ni un plugin. Una solicitud admite como máximo 512 KiB de entrada, 8.192 palabras de instrucción y 32.768 elementos de inventario y decodificación; la expansión del texto y el anidamiento tienen límites independientes. De datos sin información de depuración no se deduce ningún identificador original ni la versión del generador.

## Verificación

- Las fuentes propias y el manifiesto del compilador de `unittests/lua/fixtures` cubren artefactos con y sin información de depuración, flujo de control, varargs, subtipos enteros, orden de metamétodos y finalización. El script de calificación de comportamiento compila las entradas propias, comprueba los hashes de bytes registrados y ejecuta el **código fuente** original y el recuperado con el intérprete correspondiente. El bytecode enviado nunca se ejecuta.
- El manifiesto de versiones registra el compilador, las opciones, el hash de la entrada y observaciones independientes de las instrucciones. Para reproducir una entrada, ejecute `python3 unittests/lua/qualify_releases.py ID --cli PATH --compiler PATH --runtime PATH`.
- `unittests/lua/LuaRecoveryTests.cpp` cubre operandos dañados, palabras auxiliares ausentes, cada prefijo truncado de chunks representativos y la cancelación. `tools/neverd-gui/tests/LuaRecoveryDialogTests.cpp` compara exportaciones reales de la CLI y del escritorio.

```sh
python3 scripts/build.py build-release --target NeverDLuaRecoveryTests neverd-gui-lua-tests --parallel 4
ctest --test-dir build-release -R 'LuaRecovery' --output-on-failure
python3 unittests/lua/qualify.py --tools /path/to/fixture-toolchains --neverd build-release/bin/neverd
```

Entre las referencias del formato serializado se incluyen las [versiones de PUC Lua](https://www.lua.org/versions.html), las [definiciones del volcado de LuaJIT](https://github.com/LuaJIT/LuaJIT/blob/3bfb8fa4ab970b36d42d108ead04e92341c49998/src/lj_bcdump.h) y las [definiciones del bytecode de Luau 0.659](https://github.com/luau-lang/luau/blob/f8a1e0129dce62c8c07ed5828781438e74452671/Common/include/Luau/Bytecode.h).
