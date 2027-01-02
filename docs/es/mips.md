**Idiomas**: [English](../mips.md) | [简体中文](../zh-CN/mips.md) | [繁體中文](../zh-TW/mips.md) | [日本語](../ja/mips.md) | [한국어](../ko/mips.md) | [Français](../fr/mips.md) | [Deutsch](../de/mips.md) | [Español](mips.md) | [Italiano](../it/mips.md) | [Русский](../ru/mips.md) | [العربية](../ar/mips.md)

[← Índice de documentación](README.md)

# Análisis MIPS

> Esta página resume la [guía en inglés](../mips.md). Conserva el alcance, los comandos y los límites de soporte; la evidencia de ejecución revisión por revisión, los recuentos de ejecuciones y los recibos permanecen en la guía en inglés.

La ruta experimental de análisis MIPS se dirige a programas ELF enlazados con instrucciones clásicas MIPS32/o32 y MIPS64/n32 o n64, en ambos órdenes de bytes. Los perfiles cubren:

- instrucciones enteras clásicas de las Releases 1, 2, 3 y 5, coma flotante escalar FR=0/FR=1 e instrucciones paired-single FR=1;
- instrucciones enteras y de coma flotante FR=1 de la Release 6, clásicas y microMIPS;
- perfiles microMIPS pre-R6 de coma flotante escalar/paired-single y enteros;
- MIPS16e32 y MIPS16e2, y MSA en Release 5/o32 y n64;
- MIPS IV/V n32/n64 clásicos, que admiten el subconjunto entero y de coma flotante implementado con comprobaciones de instrucciones específicas de cada versión.

El perfil ELF seleccionado determina el ancho de los registros, el orden de bytes, la disposición de la pila y el triple de destino de LLVM. MIPS64 y AArch64 son conjuntos de instrucciones distintos.

Los diseños de campos de bits de DWARF 2/3 usan el orden de bytes del destino al convertir desplazamientos dentro de una unidad de almacenamiento. En los objetos ELF n32 sin enlazar, la compilación de LLVM desde fuentes y el SDK r8 leen los desplazamientos de las cadenas de depuración a partir de addends de reubicación explícitos. Con r7, enlace primero el objeto.

## Salida nativa de LLVM

`neverd_lift_to_obj` pasa el perfil ELF cargado al backend Mips de LLVM de NeverSight. `neverd_roundtrip_obj` devuelve un objeto ELF reubicable, y su lista de funciones informa de los símbolos de función definidos con sus tamaños ELF. Use el enlazador de destino para colocar las secciones y resolver las reubicaciones.

| ABI de entrada | Registros y punteros | Salida nativa |
| --- | --- | --- |
| o32 | Punteros de 32 bits y cuatro palabras de argumento, incluso en MIPS III con GPR de 64 bits | ELF32, ambos órdenes de bytes |
| n32 | GPR de 64 bits con punteros de 32 bits | ELF32 con `EF_MIPS_ABI2`, ambos órdenes de bytes |
| n64 | GPR y punteros de 64 bits | ELF64, ambos órdenes de bytes |

En MIPS32 y MIPS64 clásicos escalares, la cabecera ELF identifica la Release 1. Tanto en clásico como en microMIPS, las Releases 3 y 5 comparten los indicadores de cabecera de la Release 2 y toman su revisión de ISA de `.MIPS.abiflags`. Un registro microMIPS escalar lleva el bit ASE de microMIPS; sin este registro, el cargador admite el subconjunto de la Release 2. MIPS32 Release 1/o32 también admite MIPS16e con NaN legacy, y la cabecera ELF y cualquier registro de ABI deben coincidir en la capacidad MIPS16. La Release 1 usa sus propias codificaciones de instrucciones en el desensamblado y en el lifting: la codificación asignada más tarde a EHB actúa como SSNOP, y ROTR requiere la Release 2 o una extensión SmartMIPS identificada por separado.

El backend selecciona la ISA o Release histórica, la ABI de coma flotante y el direccionamiento independiente de la posición a partir de la entrada. Los atributos de función pueden seleccionar la codificación clásica, MIPS16 o microMIPS; una anulación a nivel de función que cambie la ISA de entrada o la convención de llamada produce un diagnóstico. Los símbolos de funciones comprimidas llevan su modo de instrucción para que un enlazador nativo pueda construir punteros invocables. Las llamadas de Release 6 usan una dirección etiquetada al cambiar entre funciones clásicas y microMIPS, y cuando el modo de la función llamada se resuelve en el momento del enlace, LLD proporciona el thunk de cambio de modo.

El fork de LLVM de NeverSight se distribuye como revisiones numeradas del SDK, y la revisión que elija limita lo que puede hacer la salida nativa:

| SDK | Salida nativa que añade |
| --- | --- |
| r7 | Solo perfiles clásicos con una ABI cualificada |
| r8 | MIPS III/o32, MIPS V, MIPS16 y microMIPS o32, además de salida de dirección fija |
| r9 | Cuerpos microMIPS64 escalares para las Releases 2, 3 y 5 en ambos órdenes de bytes; n32 mantiene punteros ELF32 y n64 mantiene punteros ELF64 |
| r10 | Salida de objeto y de dirección fija microMIPS64 escalar de la Release 6 para estas ABI y órdenes de bytes |
| r11–r13 | Orden de registros de `ALIGN` en microMIPS R6, `jrc16 $ra` codificado como `0x47e3` y `bc` para saltos incondicionales locales (un SDK anterior informa de un diagnóstico para la generación de código microMIPS R6); llamadas directas entre MIPS clásico y MIPS16 con la etiqueta de ISA conservada en los punteros a función; llamadas PIC de MIPS16, adaptadores hard-float, accesos small-data y TLS estáticos |
| r14–r19 | Saltos MIPS16 extendidos con `R_MIPS16_PC16_S1` resuelto por LLD; cargas MIPS16 desde el pool de constantes; texto MIPS16 escrito por `-save-temps=obj`; ensamblador C independiente de la posición guardado para MIPS16 y microMIPS R6; alias de comparación con cero retardados y macros de salto rechazados en microMIPS R6 |
| r20–r23 | Rangos de call-sites de excepción y landing pads para MIPS16 y microMIPS; búsqueda DWARF de la dirección de retorno que conserva el bit de ISA; cargas estrechas y transferencias de palabras de registros de coma flotante de 64 bits para microMIPS; el lector ELF toma el ancho de los registros de coma flotante de los indicadores de ABI MIPS |
| r24 | Incorpora la corrección de generación de código x86 para cargas parciales y la corrección del tiempo de espera de procesos hijos en Windows; las fuentes del destino MIPS son idénticas a las de r23 |
| r25 | El bitcode n32 se enlaza como ELF32 en Linux y bare metal; retornos de doble palabra o32 GP64; indicadores de ISA y de ABI de coma flotante combinados entre miembros de archive (nativo, Full LTO y ThinLTO); adaptadores de coma flotante para llamadas entre funciones clásicas y MIPS16 en el enlazador o32 |
| r26 | El ensamblador y LLD admiten las reubicaciones TLS de los modelos general-dynamic y local-dynamic en bibliotecas compartidas MIPS16 o32 con ambos órdenes de bytes. |

El fork también emite código y datos de dirección fija mediante `addPassesToEmitBinaryRewrite`. Informa de los rangos de función en sus direcciones de bytes físicas y etiqueta los punteros a funciones comprimidas. Las comprobaciones nativas cubren direcciones n64 por encima de 4 GiB. Las llamadas directas comprueban la alineación y la región de salto seleccionada por PC+4, incluidos los intercambios de modo. La emisión de dirección fija informa de los saltos que requieren un veneer y de las referencias que requieren estado de GOT, GP o TLS propiedad del enlazador. Para un ejecutable construido a partir de objetos reubicables disponibles, `neverd patch --relink` usa LLD para resolver de nuevo el programa. Véase el [reenlazado](#relinking-a-mips-elf-executable).

<a id="relinking-a-static-mips-elf"></a>
<a id="relinking-a-mips-elf-executable"></a>

### Reenlazado de un ejecutable o una biblioteca compartida ELF MIPS

`neverd patch --relink` toma un ejecutable o una biblioteca compartida enlazados, los objetos y bibliotecas MIPS originales en orden de enlace, un objeto reconstruido y el script original de LLD. Primero reproduce el ELF de entrada byte a byte. A continuación coloca el objeto reconstruido en la misma posición y enlaza el programa completo. Tanto el objeto original como el reconstruido deben definir la función global indicada con un tamaño de símbolo ELF distinto de cero, así que conserve la tabla de símbolos en el ELF enlazado. La salida hereda los permisos del ELF de entrada abierto.

```json
{
  "objects": ["start.o", "calc.o"],
  "original": "calc.o",
  "replacement": "updated.o",
  "function": "calc",
  "layout": "base.ld",
  "sectionLayout": "section.ld",
  "section": ".calc.update"
}
```

```sh
neverd patch app --relink=build.json --linker-path=/path/to/ld.lld --mode=section -o app.section
neverd patch app --relink=build.json --linker-path=/path/to/ld.lld --mode=inplace -o app.inplace
```

- **Manifiesto.** Las rutas son relativas al manifiesto. Proporcione scripts de enlazado autocontenidos. Si el enlace original usó `--emit-relocs` de LLD, establezca `"emitRelocs": true` para que ambos enlaces conserven los registros de reubicación estáticos. Si usó `--gc-sections`, establezca `"gcSections": true`; ambos enlaces descartan entonces las secciones de entrada sin referencias y respetan `KEEP()` en el diseño correspondiente. Ambas opciones valen `false` por defecto y pueden combinarse. Escriba los selectores específicos de un archivo con la misma ruta relativa que el argumento de objeto, por ejemplo `"../objects/unit.o"(.text.calc)`; un selector como `*(.text.calc)` coincide con esa sección en cualquier objeto.
- **Modo `section`.** `sectionLayout` debe colocar la función en la sección de salida ejecutable indicada, en un rango disjunto de su rango original. La función puede crecer, y LLD resuelve los llamadores.
- **Modo `inplace`.** Se reutiliza el diseño original, y `sectionLayout` y `section` son opcionales. La función debe caber en su rango original, en la misma dirección virtual y el mismo desplazamiento de archivo. El punto de entrada del programa, los segmentos de carga y todos los bytes cargados fuera de ese rango deben coincidir con el original.
- **Publicación.** Ambos modos comprueban la ABI de destino y publican el ejecutable de forma atómica. La dirección de entrada de cada ELF debe apuntar a bytes respaldados por el archivo en un segmento `PT_LOAD` con `PF_X`, y el bit cero selecciona el modo de ISA de la entrada.
- **Enlace original.** Enlace el original con el mismo controlador de LLD, el mismo orden de objetos y el mismo diseño, por ejemplo `ld.lld -static -T base.ld -o app start.o calc.o`. Para un ejecutable estático independiente de la posición (PIE), use `ld.lld -static -pie --no-dynamic-linker -T base.ld -o app start.o calc.o`; NeverD reconoce un ejecutable `ET_DYN` con `DF_1_PIE`, sin intérprete y sin dependencias de bibliotecas compartidas, y el manifiesto es el mismo que para un ejecutable de dirección fija. En un PIE, `inplace` conserva la dirección de la función relativa a la base de la imagen.
- **Programas dinámicos y bibliotecas compartidas.** Para un ejecutable enlazado dinámicamente, enumere en `objects` las bibliotecas compartidas MIPS originales en sus posiciones de enlace; el ELF original aporta la ruta del intérprete, el modo de dirección fija o PIE, la ruta de búsqueda en tiempo de ejecución y los indicadores de enlace inmediato o de origen. Para una biblioteca compartida, establezca `"shared": true` y proporcione su diseño de enlace original, las entradas de enlace ordenadas y el objeto de función reconstruido. LLD reproduce la biblioteca con `-shared` y su SONAME registrado, y NeverD compara los símbolos dinámicos públicos, sus versiones, vinculaciones y tamaños de datos, así como las definiciones de versión y sus padres.
- **Archives y LTO.** Enumere cada biblioteca estática ordinaria en `objects` en su posición original, por ejemplo `["crt.o", "app.o", "calc.o", "libc.a"]`. Ambas invocaciones de LLD usan el mismo archive y seleccionan sus miembros según haga falta. Los thin archives hacen referencia a miembros externos, así que proporcione un archive normal en el enlace original. Un archive normal puede contener a la vez objetos MIPS nativos, bitcode de Clang Full LTO y bitcode de ThinLTO. Cuando la propia función seleccionada usa Full LTO o ThinLTO, ejecute `ld.lld -r -o calc.o calc.bc` del fork durante la compilación original, conserve ese objeto ELF reubicable y genere el reemplazo del mismo modo. El enlazador comprueba la convención de llamada de coma flotante de cada miembro de archive seleccionado; si un llamador hard-float y una función llamada soft-float no coinciden en cómo pasar un `double`, ambos modos conservan la salida anterior e informan del conflicto de ABI.
- **Actualización de LLD.** Pase `--original-linker-path=/path/to/old/ld.lld` junto con `--linker-path=/path/to/new/ld.lld`. El primer controlador debe reproducir el archivo original completo, incluida la versión del enlazador registrada en `.comment`; el segundo debe producir un ELF nuevo. Si termina correctamente sin escribir ninguno, ambos modos informan de un error y conservan cualquier salida anterior. De forma predeterminada, ambos enlaces usan `--linker-path`, cuyo valor predeterminado es `ld.lld`. Las rutas relativas del enlazador y las entradas relativas de `PATH` se resuelven desde el directorio donde invoque NeverD.
- **Tamaño de página de Linux.** Establezca `"linuxPageSize": 65536` para exigir un diseño de páginas de 64 KiB; el campo opcional acepta 4096, 8192, 16384, 32768 y 65536. Ambos modos comprueban el ELF original y el reconstruido antes de publicar: toda la tabla de cabeceras de programa debe caber en una página de destino, las asignaciones respaldadas por archivo deben tener desplazamientos de archivo y virtuales congruentes, y las páginas de carga ocupadas deben estar en orden ascendente y ser disjuntas, incluidas las colas rellenas de ceros. Un diseño en conflicto informa del tamaño de página de destino y de la dirección del segmento. Lea el tamaño de página del kernel de despliegue con `getconf PAGESIZE` o `getauxval(AT_PAGESZ)`.
- **Espacio de `.comment`.** Una cadena de productor de LLD más corta puede reducir `.comment` y desplazar la tabla de secciones; si el primer segmento de carga incluye la cabecera ELF, esto cambia `e_shoff` incluso cuando la función es el único código modificado. Para una actualización `inplace`, el mapa de enlace original indica la posición y el tamaño que se deben reservar para `.comment`. Este diseño o32 reserva la sección original de 267 bytes después de `.mdebug.abi32`:

```ld
SECTIONS { .comment 0 : { *(.comment) . = MAX(., 267); } }
INSERT AFTER .mdebug.abi32;
```

El enlazador original debe seguir reproduciendo todo el ELF de entrada con este diseño. El nuevo enlazador conserva su propia cadena de productor, y una cadena más larga todavía puede desplazar la tabla de secciones y hacer fallar la comprobación `inplace`.

La matriz de cualificación ejecuta cada fila en ambos órdenes de bytes con el programa original y ambos modos. Sus fixtures de punto de entrada usan `_start` como alias global de la función seleccionada para el reenlazado: el cargador arranca en esa función en modo clásico y microMIPS para las tres ABI, y en modo MIPS16 para o32. Las filas o32 por release se ejecutan en los perfiles de ISA MIPS32 y MIPS64; el fork marca un ejecutable MIPS64/o32 con `EF_MIPS_32BITMODE`, ELF32 y la ABI o32, y `neverd identify` informa del perfil ELF.

| Conjunto de instrucciones | ABI | Puntos de entrada |
| --- | --- | --- |
| MIPS I, II | o32 | Clásico |
| MIPS III, IV, V | o32, n32, n64 | Clásico |
| MIPS32/64 R1, R2, R3, R5, R6 | o32, n32, n64 | Clásico |
| microMIPS R2, R3, R5, R6 | o32, n32, n64 | Clásico y microMIPS etiquetado |
| MIPS16 R2 | o32 | Clásico y MIPS16 etiquetado |

Estas filas cualifican el reenlazado estático. El lifting de instrucciones de MIPS64/o32 admite actualmente MIPS III clásico histórico.

Para compilar las herramientas desde el checkout del fork fijado de NeverD, ejecute

```sh
git submodule update --init third_party/llvm-project
cmake -S third_party/llvm-project/llvm -B build-mips-tools -G Ninja \
  -DCMAKE_BUILD_TYPE=Release '-DLLVM_ENABLE_PROJECTS=clang;lld' \
  -DLLVM_TARGETS_TO_BUILD=Mips -DLLVM_ENABLE_RTTI=ON
cmake --build build-mips-tools --target clang llc llvm-mc llvm-ar lld
```

Use `build-mips-tools/bin/ld.lld` como enlazador y pase `--clang build-mips-tools/bin/clang` para incluir los casos de convención de llamada de C. Ejecute `python3 scripts/check_mips_elf_relink.py qualify --help` para ver todas las rutas de herramientas y, después, `python3 scripts/check_mips_elf_relink.py execute --root products` en Linux con QEMU en modo usuario y pyelftools.

## Límites de la implementación

- La identificación y la carga de ELF comparten las comprobaciones de clase, ISA, ABI y codificación. Las tablas dinámicas sin secciones, los sufijos GOT globales de MIPS y los veneers PLT estándar conservan las identidades de los símbolos, y los punteros de datos y los registros de trama DWARF usan el orden de bytes del destino. Las tablas de reubicación en tiempo de ejecución se leen desde `PT_DYNAMIC`, incluso cuando hay una tabla de secciones. Las reubicaciones no implementadas (incluidas las correcciones en tiempo de ejecución REL32/32/64) y los enlaces GOT de importación de datos/TLS fallan de forma explícita.
- En los ejecutables no PIC de dirección fija, un registro global de información de registros en `.reginfo` o `.MIPS.options` aporta el `$gp` ordinario a la entrada de la función; n32 extiende con signo el valor ELF32 a su GPR de 64 bits. En el código PIC y CPIC enlazado de o32, n32 y n64, la entrada ordinaria puede establecer GP a partir de su `$t9` entrante y de un desplazamiento del enlazador, y todos los caminos de entrada, incluidos los arcos de retorno de bucle, deben establecer el mismo valor.
- En n32, una carga o un almacenamiento a través de un símbolo ELF32 extendido con signo usa la dirección de 32 bits de ese símbolo cuando el programa se reenlaza; los demás usos del registro conservan los 64 bits.
- El desensamblado clásico consume cuatro bytes. Una transferencia retardada y su ranura forman una unidad de ejecución semántica de ocho bytes: el salto lee su condición y su destino indirecto antes de la ranura, escribe su enlace antes de la ranura y transfiere después de ella. Las instrucciones branch-likely anulan la ranura en el camino falso, y la entrada directa en una ranura decodifica esa instrucción de forma independiente.
- La aritmética entera, los desplazamientos/rotaciones, las comparaciones, los movimientos condicionales, la multiplicación HI/LO y las cargas/almacenamientos enteros alineados tienen reglas explícitas en el lifter. Los resultados de palabra de MIPS64 se extienden con signo donde la ISA lo exige. Las escrituras en `$zero` descartan el resultado sin descartar los efectos de memoria requeridos.
- `LWL`/`LWR` y `LDL`/`LDR` de MIPS64 conservan el intervalo exacto de bytes de cada instrucción y nunca combinan un par en una lectura especulativa más ancha. `SWL`/`SWR` comparten un contrato de almacenamiento parcial entre las codificaciones clásica, microMIPS y MIPS16e2, y MIPS64 clásico pre-R6 y microMIPS64 también aplican lifting a `SDL`/`SDR`.
- o32 usa `$a0`–`$a3`, un área de argumentos del llamador de 16 bytes y pares de registros alineados para enteros de 64 bits. n32 y n64 usan los registros 4–11 y ranuras de argumento de ocho bytes. n32 selecciona ELF32 con ABI2 y una ISA de 64 bits: sus punteros y el `long` de C ocupan cuatro bytes, mientras que sus registros generales y el enlace guardado ocupan ocho. No se afirma una reconstrucción completa de la ABI con tipos.
- Las instrucciones de palabra `DIV`/`DIVU` definen HI/LO conjuntamente. Un divisor cero hace que ambos resultados de LowIR sean desconocidos, sin inventar una excepción aritmética ni adoptar el valor de una CPU concreta. El código fuente generado tiene un dominio explícitamente más estrecho: **toda división conservada que se ejecuta requiere un divisor distinto de cero**. Su comprobación de dominio en tiempo de ejecución no es una excepción de MIPS.
- La cobertura sigue incompleta para los perfiles históricos MIPS I–III, las formas de coma flotante fuera de los subconjuntos cualificados, la aritmética con trap y las formas MSA/DSP fuera de los subconjuntos siguientes. Las instrucciones no admitidas, las ranuras ausentes y las transferencias en una ranura de retardo producen errores, no NOP de sustitución. No se afirman la clasificación general de la ABI para agregados en el código fuente, la recuperación arbitraria de PIC/gp, la selección de destino a partir de entrada sin procesar ni la reescritura de código nativo. Unicorn es una referencia de pruebas, no un backend de ejecución de invitados MIPS de NeverD.

## Estado DSP y aritmética empaquetada en MIPS32 clásico

El subconjunto DSP admite ELF MIPS32r2/o32 clásicos en cualquiera de los dos órdenes de bytes cuando `.MIPS.abiflags` declara la ASE DSP; DSPR2 se admite cuando los indicadores de ABI contienen el bit 0x2, solo o junto con el bit DSP. Abarca `RDDSP`, `WRDSP`, la aritmética empaquetada `ADDU.QB`, `ADDQ.PH` y `SUBQ.PH` con sus formas con saturación, desplazamientos empaquetados, conversiones de precisión, replicación, cargas indexadas, operaciones de acumulador, `CMP.PH` y `BPOSGE32`, además de las 46 instrucciones de la revisión dos. Los efectos de estado sobre DSPControl, como el desbordamiento persistente y los bits de condición, sobreviven a un destino `$zero`. La reutilización del decodificador se basa en la evidencia de funcionalidades de la imagen actual: que Capstone reconozca una codificación sin esa evidencia no autoriza su lifting. DSP64, DSP/MSA comprimido y el salto compacto DSP `BPOSGE32C` de la Release 6 tienen requisitos de ISA y ABI propios.

## Límites de las instrucciones y del código fuente de microMIPS

El cargador acepta ELF microMIPS r2 y r6 enlazados para o32, n32 y n64 en ambos órdenes de bytes, y contrasta la cabecera ELF con cualquier evidencia de `.MIPS.abiflags` disponible. `st_other` aporta la codificación de cada función definida, y un `st_value` par puede designar una función microMIPS. Las etiquetas de entrada, los rangos de símbolos y los modos de flujo de control entrantes deben coincidir. Las imágenes mixtas conservan la evidencia de modo local durante el descubrimiento, la construcción del CFG y las solicitudes de flujo de instrucciones del SDK; un destino desconocido nunca se trata en silencio como código clásico. El decodificador escalar asigna las codificaciones microMIPS explícitas a las formas semánticas enteras existentes, y las codificaciones de coma flotante microMIPS pre-R6 comparten el propietario semántico COP1 clásico. Las instrucciones físicas ocupan dos o cuatro bytes, y los valores de enlace conservan la etiqueta de modo del llamador. Ambas rutas de código fuente conservan los atributos de función explícitos que seleccionan o excluyen la codificación microMIPS y MIPS16, y un retorno a nivel de código fuente debe demostrar el RA entrante capturado, incluido su bit de modo. Las pruebas de código fuente se centran en funciones hoja enteras y de coma flotante acotadas, efectos de memoria, argumentos de pila o32 y captura de saltos y ranuras. La cobertura completa de la ISA microMIPS sigue siendo trabajo aparte.

## Subconjunto entero y de control de MIPS16e32

Los ELF MIPS32 R1 y R2 o32 enlazados pueden declarar MIPS16 en la cabecera y, cuando existe, en `.MIPS.abiflags`. Los símbolos de función usan `STO_MIPS_MIPS16`, y su bit de microMIPS superpuesto no cambia la familia de ISA. Los indicadores, símbolos, etiquetas de entrada o rangos de modo en conflicto son errores, y MIPS16 y microMIPS no pueden coexistir en una misma imagen admitida. El conjunto escalar incluye `LI`, `ADDIU`, `ADJSP`, `CMPI`, las formas lógicas y de comparación, desplazamientos, `MULT`/`MULTU`, `MFHI`/`MFLO`, `MOVE`, accesos a memoria ordinarios y relativos a SP, y `SAVE`/`RESTORE`. `EXTEND` y su sufijo forman una única instrucción de cuatro bytes. `B`, `BEQZ`/`BNEZ`, `BTEQZ`/`BTNEZ`, `JRC` y `JALRC` no tienen ranura de retardo, y `JR`/`JALR` requieren una ranura de dos bytes, no extendida y que no sea de control. HighC y LLVMC conservan los atributos `mips16,nomicromips`.

MIPS16e2 r2/o32 requiere tanto MIPS16 (0x400) como MIPS16e2 (0x4000) en un registro explícito de indicadores de ABI. Sus formas `EXTEND` de cuatro bytes admitidas son `ADDIU` basado en GP, `ANDI`/`ORI`/`XORI`/`LUI`, cargas y almacenamientos relativos a GP, `LWL`/`LWR`/`SWL`/`SWR`, `EXT`/`INS` y los movimientos condicionales. El Unicorn fijado es anterior a e2, por lo que **no** es un oráculo del e2 original: las codificaciones se comprueban con bytes literales de GNU y con expectativas independientes de LowIR, y siguen sin estar disponibles el hardware y una ejecución independiente del e2 original. El subconjunto de sistema (`LL`/`SC`, `RDHWR`, `DI`/`EI`, `MFC0`/`MTC0`, `PAUSE`, `CACHE`/`PREF`) está cualificado en LowIR frente a un modelo de máquina explícito, enlazado con `NdOpEmulator::setMIPSReservationModel`, `MIPSSystemContext`, `MIPSCP0Platform` y `MIPSCachePlatform`. HighC, LLVM y LLVMC rechazan explícitamente el lowering nativo de este subconjunto con estado.

## Vectores MSA y registros de control en MIPS32 clásico

El perfil MSA o32 requiere un ELF MIPS32 Release 5 clásico o microMIPS, en cualquiera de los dos órdenes de bytes, con `.MIPS.abiflags` declarando explícitamente MSA, registros CPR1 de 128 bits y la etiqueta de ABI FP64 6. Se rechazan las demás revisiones y las combinaciones DSP/MSA. El perfil entero abarca las formas de aritmética vectorial, comparación, desplazamiento, manipulación de bits, permutación y `LD`/`ST` descritas en `MIPSMSA.def`, además de las formas de coma flotante de `MIPSMSAFloat.def`. LowIR acepta los 32 registros W, pero la cualificación a nivel de código fuente es más estrecha: cada entrada vectorial debe estar inicializada en cada camino hoja entrante, y sin imagen se rechazan todas las escrituras en `W20`..`W31`. El perfil n64 preserva de `F24` a `F31`. La ABI vectorial general y la restauración de registros guardados quedan como trabajo futuro.

## Instrucciones clásicas de la Release 6

Los ELF MIPS32r6/o32 y MIPS64r6/n64 enlazados seleccionan un decodificador entero específico de la revisión. Abarca multiplicación de tres registros, multiplicación alta, división y módulo, selecciones condicionales, operaciones de conteo de bits iniciales, alineación de bits/bytes, aritmética escalada y con inmediato superior, generación de direcciones relativas al PC y cargas, y transferencias compactas condicionales, incondicionales e indirectas. Un divisor cero produce un resultado impredecible explícito. Los enlaces compactos guardan PC+4, usan la escala de inmediato física y no consumen ranura de retardo. Una transferencia de control en la ranura prohibida de un salto compacto condicional provoca un fallo al continuar en secuencia, así que aplicar lifting a un salto compacto condicional requiere los bytes de la instrucción siguiente. La Release 6 también aplica lifting a `LL`/`SC`, `LLD`/`SCD`, `LLWP`/`SCWP` y `LLDP`/`SCDP`. Las codificaciones HI/LO y branch-likely eliminadas no pueden usar el lifter de la Release 2 a través de este perfil. La generación de código fuente rechaza actualmente los efectos de reserva activa y de estado de placa, y la ejecución privilegiada general y las ASE opcionales de la Release 6 requieren cobertura adicional.

## Cualificación del código fuente para la memoria ordinaria

LowIR preserva las comprobaciones ordinarias de carga/almacenamiento y el orden de los fallos, incluidos los resultados de cargas muertas y las cargas en ranuras de retardo. La equivalencia HighC/LLVM/LLVMC para los accesos ordinarios a RAM solo está cualificada cuando cada acceso original es válido, está dentro del almacenamiento accesible y está alineado como exige el destino. Esto no cubre MMIO ni la entrega de fallos de memoria arquitectónicos. Las desreferencias ordinarias de C y la eliminación de código muerto existente de MedIR y del compilador pueden eliminar una carga sin usar: un `LBU v0,0(a0); LI v0,1; JRC ra` sobre memoria sin asignar provoca un fallo en el original y en LowIR, mientras que el C generado puede devolver 1. La misma limitación se aplica a MIPS clásico. Se trata de una limitación abierta del contrato de efectos del código fuente, no de un caso de equivalencia de fallos superado; los intrinsics merge-load explícitos tienen su propio contrato de efectos, probado por separado.

## Pruebas

Los fixtures de `unittests/lift/mips` no contienen firmware de ningún fabricante. Las pruebas ELF construyen los bytes de forma independiente del cargador, la semántica entera tiene expectativas matemáticas y una referencia diferencial de Unicorn fijada, y las pruebas de control cubren la captura de operandos antes de la ranura, los enlaces visibles, la anulación y las ranuras con entrada independiente.

```sh
python3 scripts/build.py build-mips --target NeverDMIPSTests NeverDMIPSIntegerTests NeverDMIPSFlowTests NeverDMIPSSDKTests NeverDMIPSPipelineTests neverd --parallel 4
ctest --test-dir build-mips --build-config Release -L '^NeverDMIPS.*Tests$' --output-on-failure --parallel 4
```

El ejecutor adicional `unittests/lift/mips/roundtrip.py` compila el HighC y el LLVMC generados para sus destinos originales y compara los valores de retorno y los efectos de memoria con los originales en ensamblador en el Unicorn fijado. Use `roundtrip.py --encoding micro` para las hojas en ensamblador microMIPS en ambos órdenes de bytes y con ambos backends de C. Consulte la [guía de pruebas](testing.md) para la configuración. Una prueba registrada no equivale a afirmar que haya pasado en todos los hosts.

`neverd-mips-bench micromips|micromipsel capstone|decode|lift CODE REPEATS` compara el rendimiento físico de Capstone y del decodificador para microMIPS; los perfiles `mips16` y `mips16el` hacen lo mismo para MIPS16.

## Workflow del firmware de TP-Link

Empiece por el perfil ELF realmente extraído en lugar de suponer que un dispositivo es MIPS64. El firmware oficial Archer C7 V5 US seleccionado para este trabajo contiene 387 ELF secundarios, todos ELF32 MIPS big endian. De ellos, 385 declaran MIPS32r2/o32; dos objetos históricos MIPS I quedan fuera del perfil inicial.

La extracción del firmware precede al análisis de instrucciones de NeverD. Esta imagen expone directamente un sistema de archivos SquashFS comprimido con XZ, por lo que tpbreak no es necesario. Para los formatos cifrados admitidos, [tpbreak](https://afflicted.sh/blog/posts/tpbreak.html) puede ayudar a obtener el contenido; no aporta la semántica de instrucciones MIPS ni demuestra que se pueda firmar un firmware modificado.

Véase [el recibo de análisis del Archer C7](../firmware/archer-c7-v5.md) para la fuente oficial, los hashes, el límite de extracción y el destino de análisis seleccionado. Los contenedores y el mapeo de firmware se siguen por separado en [#1727](https://github.com/NeverSight/NeverD/issues/1727); el trabajo de ISA corresponde a [#97](https://github.com/NeverSight/NeverD/issues/97).

## ISA históricas y FPU escalar

### Planificación histórica de MIPS I–III

Se admiten perfiles ELF clásicos enlazados MIPS I/II o32 y MIPS III o32/n32/n64 en ambos órdenes de bytes. El catálogo compartido de palabras físicas rechaza las instrucciones introducidas en ISA posteriores, los alias exclusivos de una release y la evidencia de ABI en conflicto. Los perfiles de coma flotante de MIPS I/II requieren FPR de 32 bits emparejados, y MIPS III o32 ELF32 usa GPR de 64 bits con punteros y palabras de argumento de cuatro bytes. Cada instrucción admitida lleva en LowIR y MedIR operaciones ordenadas de inicio y de retiro: un salto y su ranura de retardo ejecutada se retiran por separado, y la ranura anulada de un branch-likely no hace avanzar la planificación. La ejecución requiere una instantánea `MIPSSystemContext::Historical` vinculada por el llamador, que puede continuar a través de bloques básicos, llamadas e instancias distintas del emulador. La planificación comprueba los retardos de carga de MIPS I, las dependencias de movimiento de coprocesador y de condición de I a III, los pares de registros FR=0 y la restricción de dos instrucciones entre una lectura y una escritura de HI/LO. La ejecución sin vincular rechaza estas operaciones ordenadas.

### MIPS IV y V históricos

Los ELF n32/n64 clásicos enlazados pueden seleccionar MIPS IV o MIPS V en ambos órdenes de bytes. `e_flags` y `.MIPS.abiflags` deben coincidir en el nivel de arquitectura histórico, que es distinto del número de release de MIPS32/MIPS64. Los perfiles históricos rechazan las declaraciones de ASE modernas, el modo comprimido y la evidencia NaN2008. IV admite el subconjunto entero y de COP1/COP1X escalar implementado; V admite además paired-single y `LUXC1`/`SUXC1`. Las formas exclusivas de release como `ROTR`, `EXT` y `MFHC1` no pueden entrar mediante un alias de Capstone. La ejecución de coma flotante usa el contrato computacional pre-R6 existente, incluidos los NaN legacy, el redondeo, los indicadores persistentes y las excepciones habilitadas. El hardware físico MIPS IV/V no está cualificado, y la decodificación y el lifting de instrucciones de los dos perfiles o32 requieren una cualificación aparte.

### FPU escalar clásica de la Release 2

El propietario FP escalar admite COP1/COP1X clásico pre-R6 con evidencia explícita del modo de registros: o32 FP64 (ABI FP de GNU 6) o n32/n64 hard double (ABI 1) establece FR=1, y o32 hard double (ABI 1) con evidencia de CPR1 de 32 bits establece FR=0. Se rechazan los anchos de CPR1 en conflicto, `EF_MIPS_FP64` con FR=0 y FR=0 bajo la Release 6. Las imágenes FPXX y solo enteras no establecen un modo de FPR. LowIR con FR=0 conserva 32 palabras FPR físicas independientes y forma un double a partir de la palabra baja de un registro par y la palabra alta de su pareja impar. Las operaciones y accesos a memoria con double rechazan los operandos de registro impares.

### FPU escalar de la Release 6

La coma flotante escalar clásica y microMIPS usa un propietario semántico COP1 común para ambos anchos de GPR y ambos órdenes de bytes. Las 98 formas de aritmética, conversión y comparación incluyen los `MADDF`/`MSUBF` fusionados y los 22 predicados de máscara implementados en cada ancho de coma flotante. Un ejecutor FPU escalar de Release 6 vinculado por el llamador aporta los resultados específicos de la implementación; el adaptador opcional de Unicorn selecciona `MIPS32R6_GENERIC` o `I6400`. HighC y LLVMC conservan las operaciones COP1 nativas mediante ensamblador volatile, incluidos el FCSR ambiental y las excepciones habilitadas, y su cualificación a nivel de código fuente requiere bytes de FPR inicializados en cada camino entrante y un perfil ELF FR=1 explícito. Los parámetros y resultados escalares float/double siguen o32 FP64 o hard float n32/n64. Un perfil no especificado, soft-float o FPXX no autoriza argumentos, resultados ni accesos a FPR de coma flotante.

En una llamada directa sin tipo n32/n64 cuyo cuerpo solo reenvía un argumento físico a un único destino conocido, el argumento se sigue en ese destino y en todos los caminos posteriores. Los bits no leídos nuevos se publican solo tras cruzarlos con evidencia de entrada independiente. Una selección de una sola función incluye también un segundo lote acotado de cuerpos nativos omitidos, sin añadirlos a la selección. En un procedimiento ELF clásico sin marco, una retrollamada condicional puede reenviar una palabra entera completa mediante un `jr $t9` retardado cuando el sitio de llamada tiene una firma fija con argumentos de registro. El salto captura `$t9` antes de la ranura de retardo, mientras el llamado ve los argumentos después de esa ranura. El llamador necesita una entrada de función independiente y SP y RA sin cambios en cada camino. Se rechazan una firma ausente, una instantánea de destino perdida o un portador de retorno estrechado. Una palabra entera n32 sigue ocupando ocho bytes.

En MIPS64, los bits altos de un operando de palabra deben coincidir con su signo. Una comprobación previa del mismo valor, una extensión de signo explícita desde una palabra o una constante escalar con esos bits prueban esa condición. Las llamadas y las intrínsecas opacas terminan las pruebas locales. Un registro sin versión puede producir un desconocido nuevo en cada lectura y no puede llevar una prueba. HighIR y la fuente LLVM comparten la prueba de palabra. El lifting de máquina sigue emitiendo cada comprobación. Una operación bit a bit sobre palabras probadas aplica la misma operación al bit 31 y a todos los bits superiores. Eso cubre AND, OR, XOR y NOR. El resultado tiene su propia alineación de dirección. Una suma de ancho completo puede acarrear desde el bit de signo, así que su resultado necesita una comprobación independiente. El epílogo n32 puede usar `ADDIU` para restaurar SP. Su comprobación de palabra observa los bits de SP y deja sin observar un guardado privado de registro en `0(sp)`. Una lectura real de los bytes guardados, aunque sea más estrecha, sigue contando.

En o32, n32 y n64, una reubicación R_MIPS_32 o R_MIPS_64 conservada puede identificar una palabra de solo lectura que guarda la dirección de un objeto de retrollamada. La palabra debe nombrar exactamente el objeto definido y tener una sola reubicación. Un inicializador que identifica una función local aporta entonces evidencia de argumento para las llamadas a través del objeto o de sus campos. La llamada sigue usando el puntero cargado en tiempo de ejecución. En n32, el cálculo de dirección aplica el desplazamiento de campo a la palabra extendida en signo. Sin enlace ni prototipo, una llamada indirecta a través de un puntero mutable puede perder un argumento entero de entrada reenviado en la fuente High o LLVM. Conservar los tipos DWARF del llamador y del puntero de función preserva ese argumento en los programas n32 probados de las releases 2, 3, 5 y 6.

Una palabra local escribible del GOT dinámico principal puede apuntar al principio a una variable de retrollamada reubicada o a una tabla de retrollamadas. Un desplazamiento constante distinto de cero necesita un objeto ELF que cubra todo el campo. La llamada pasa al menos los argumentos enteros de la rutina local inicial. Los argumentos extra preparados para una rutina de reemplazo se conservan. Ambas cargas permanecen en el programa. Una unidad C completa puede definir palabras GOT locales junto al resolvedor dinámico cuando todos los accesos permanecen dentro de los objetos identificados por separado. Una tabla de palabras de retrollamada adyacentes conserva almacenamiento compartido cuando cada palabra se reubica a una definición conocida, o es una palabra cero sin reubicación, importación ni dueño en tiempo de ejecución. Un almacenamiento posterior puede instalar una retrollamada en un campo inicialmente vacío.

En un ELF de dirección fija, la dirección de una carga o un almacenamiento puede ser una constante más un índice acotado, o una elección entre dos constantes. Cada acceso posible debe caber en su sección de datos sin cruzar un límite de objeto conocido. Solo el operando de memoria usa el almacenamiento reubicado. Un uso entero distinto conserva el valor original. Una dirección n32 en un registro ancho debe tener la extensión de signo de la dirección ELF32.

Una celda GOT local de una imagen enlazada de forma estática o dinámica también puede contener una dirección de página de 64 KiB redondeada fuera de la imagen asignada. Después de las dos palabras reservadas, el rango local de un GOT dinámico termina en `DT_MIPS_LOCAL_GOTNO`. Si la ventana de desplazamiento con signo de 16 bits solo se solapa con el segmento de carga escribible del propio GOT, la sección de datos inicial puede aportar el almacenamiento de la página. La conversión de fuente comprueba el ancho completo de cada acceso del bloque, incluidos los índices de matriz enmascarados. Ambas vistas C inicializan la palabra GOT escribible respecto a la sección y mantienen vivas las cargas posteriores. Las referencias directas a objetos de la sección comparten sus bytes. Una carga parcial, una correspondencia concurrente o un uso no demostrado de la página siguen impidiendo la conversión. Los registros GP con alcance no pueden aportar la prueba GP de toda la imagen.

En o32, n32 y n64 de 32 bits, una hoja puede volcar un argumento en su propio marco y recargarlo en `v0`. Todos los accesos a memoria deben permanecer en el marco activo, y cada retorno debe restaurar el puntero de pila. Cada byte leído de un volcado necesita un almacenamiento que lo alcance en cada camino. Una recarga más estrecha puede seleccionar bytes de un volcado entero alineado de forma natural. El almacenamiento contenedor completo debe alcanzar la carga en todos los caminos, sin sobrescritura parcial. Su desplazamiento de byte sigue el orden de bytes del destino. Las mismas comprobaciones de origen se aplican a los valores almacenados y a las condiciones de rama. Una ranura privada por sí sola no establece su contenido.

Cuando esta prueba falla, `LowToMedConverter::tryConvert` devuelve un diagnóstico. La tubería puede reintentar después de reunir hechos de los llamados directos, sin publicar un cuerpo parcial. Las llamadas directas a `convert` siguen lanzando `LowToMedConversionError` ante el mismo fallo. Una hoja que reserva espacio sin tocarlo debe cumplir los mismos límites de pila. Calcular sus desplazamientos de pila no cuenta como una lectura de memoria ni establece el origen de un valor devuelto.

Un salto condicional o una caída en línea recta hacia otro procedimiento puede terminar en una llamada y un retorno sintéticos. Ese par no tiene bytes de instrucción en el destino. Para código ELF clásico sin marco, ambos procedimientos necesitan símbolos de entrada independientes. La prueba comprueba el operando de salto y ambos sucesores, cualquier prefijo en línea recta antes del destino, y las operaciones exactas de llamada y retorno. Un camino que parte de la entrada del llamador también puede caer tras instrucciones ordinarias. El par sintético por sí solo no puede establecer la transferencia.
