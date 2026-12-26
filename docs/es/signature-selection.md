**Idiomas**: [English](../signature-selection.md) | [简体中文](../zh-CN/signature-selection.md) | [繁體中文](../zh-TW/signature-selection.md) | [日本語](../ja/signature-selection.md) | [한국어](../ko/signature-selection.md) | [Français](../fr/signature-selection.md) | [Deutsch](../de/signature-selection.md) | [Español](signature-selection.md) | [Italiano](../it/signature-selection.md) | [Русский](../ru/signature-selection.md) | [العربية](../ar/signature-selection.md)

[← Índice de documentación](README.md)

# Selección automática de firmas

> Esta página resume la [guía en inglés](../signature-selection.md). Conserva los pasos de selección, la tabla de evidencias, los campos del informe y los puntos de entrada de las pruebas; el razonamiento sobre cada biblioteca incluida permanece en la guía en inglés.

`neverd sigs INPUT --auto --sig-base signatures` selecciona los archivos de patrones antes de abrir, analizar o mapear sus entradas de caché. El SDK y la GUI usan la misma selección de `SignatureDB`. Las cargas explícitas con `--sig-file` y `--sig-dir` conservan el contenido que eligió quien llama. La selección de un directorio abarca los patrones `.pat` ordinarios y los `.npat` de NeverD, que comparten los nombres de biblioteca y las partes numeradas. Los archivos `.npat` llevan restricciones de contexto explícitas que los lectores antiguos ignoran, así que estos conservan los paquetes ordinarios.

La carga automática opcional de la interfaz no aplica firmas al abrir hasta activarla. Entonces prefiere `signature/` junto al ejecutable; un enlace simbólico roto cuenta como ausente. Si falta, NeverD prueba `NEVERD_SIGNATURE_DIR` y, solo en paquetes de macOS firmados con certificado, el directorio de datos del usuario (`~/Library/Application Support/NeverD/signature` en macOS, y `/Library/Application Support/NeverD/signature` si existe). La CLI con `--auto` usa el mismo respaldo después de `signature/` junto a `neverd` y los antiguos `signatures/`; `--sig-base` tiene prioridad. Un directorio de respaldo debe contener `pe`, `elf`, `macho` y `features`. Los paquetes de macOS ya no incluyen el árbol de firmas. `neverd sigs --fetch` consulta las GitHub Releases de NeverSight/NeverD y descarga el `*-signatures.tar.xz` más reciente, incluidas las preliminares nightly diarias. Comprueba `SHA256SUMS` cuando esa publicación lo ofrece e instala el árbol en `signature/` junto al programa o a la `.app`. Solo los paquetes de macOS firmados con certificado escriben en Application Support del usuario. La interfaz ofrece la misma descarga si no hay un árbol local. `NEVERD_SIGNATURE_URL` y `NEVERD_SIGNATURE_TAG` fijan un archivo concreto. `NEVERD_SIGNATURE_SUMS_URL`, `NEVERD_SIGNATURE_SHA256` y `NEVERD_SIGNATURE_RELEASES_API_URL` anulan el listado de sumas y la consulta de publicaciones para las pruebas. Si no se puede leer el listado, NeverD vuelve a `neverd-<version>-signatures.tar.xz` de la publicación `v<version>`. Sin red se puede extraer el archivo en ese directorio. Los núcleos Linux reconocidos usan `linux-kernel`. Descomprima primero las imágenes de arranque x86 comprimidas.

## Pasos de selección

1. El formato de la imagen, la arquitectura y el ancho de puntero eligen el directorio de árbol existente `pe`, `elf` o `macho`.
2. `loader/ImageProfile` clasifica el sistema operativo declarado, el dominio de ejecución y el runtime de C a partir de metadatos que el cargador ya conserva. `sigs/SignatureScopes.def` describe las bibliotecas incluidas que se han revisado. Un archivo solo se omite cuando una dimensión conocida de la imagen contradice el ámbito registrado para él.
3. Una cabecera Rich de PE con suma de comprobación válida elige los archivos de release `vs<year>` existentes. Si ese release no está disponible, quedan los candidatos compatibles con la plataforma. Las partes de una biblioteca comparten su selección.

| Imagen | Evidencia usada |
| --- | --- |
| Programa de usuario de Windows | Subsistema GUI/consola o importaciones del runtime de usuario |
| Kernel/controlador de Windows | Subsistema Native más el indicador de imagen de sistema, o importaciones de proveedores del kernel |
| Windows CE / UEFI | Sus subsistemas PE propios |
| Imagen nativa de Android | Nota de identificación de Android o ruta exacta del enlazador de Android |
| Linux / FreeBSD | ABI del sistema explícita, nota de ABI GNU/FreeBSD o un runtime reconocido |
| glibc / musl | Intérprete reconocido; glibc también puede indicarse con `libc.so.6` |
| Módulo del kernel de Linux | Objeto ELF reubicable con descriptor de módulo y registro `vermagic` terminado |
| macOS / iOS / simulador | Plataforma de compilación Mach-O o comando de versión mínima heredado admitido |
| Extensión del kernel de Apple | Tipo de archivo Mach-O `MH_KEXT_BUNDLE` |

## Límites de la clasificación

- El subsistema Native de PE por sí solo no distingue un controlador de un proceso de usuario nativo, y un ELF System V por sí solo no establece Linux, glibc ni el modo usuario. Por eso un objeto ordinario, una imagen estática sin marcas o un kernel sin símbolos pueden seguir sin identificarse. Si los metadatos se contradicen, los candidatos siguen disponibles.
- Ni el nombre de archivo ni una heurística de direcciones aportan evidencia de plataforma. La clasificación describe objetivos de compilación; no demuestra el nivel de privilegio actual de la CPU ni autoriza la ejecución. `user`/`kernel` cubren la distinción prevista entre anillo 3 y anillo 0 en x86, sin aplicar la terminología de anillos a ARM.
- Los paquetes de WDK y de Windows SDK mezclan código específico de plataforma con utilidades comunes, y WDK también contiene bibliotecas de modo usuario, por lo que sus archivos agregados no excluyen ni kernel ni usuario. Las utilidades comunes de MSVC, Intel math, Watcom y libgcc no se descartan solo porque una imagen use otro compilador o sea un kernel.
- Las cadenas de productor de GCC/Clang no identifican la versión de cada biblioteca enlazada estáticamente, así que nunca eligen un release exacto del runtime. Los nombres de biblioteca desconocidos siguen siendo elegibles; añadir un ámbito exige revisar el contenido de esa biblioteca incluida, no el prefijo de su nombre de archivo.
- Linux y Android comparten una familia de kernel. La evidencia de runtime separa los paquetes de bionic, glibc y musl, mientras que las utilidades comunes de libgcc siguen siendo elegibles. Una nota de ABI de Linux por sí sola no indica cuál de esos entornos de usuario emplea una imagen.

La selección es solo una parte del [contrato de calidad y rendimiento de las firmas (inglés)](../signature-quality.md): los paquetes nuevos necesitan cobertura neta medida, exactitud de los nombres finales y comparaciones de tiempo y memoria, no solo más registros.

## Informe

`neverd info INPUT --json` informa `target_profile`, con las evidencias, los conflictos y los años de Visual Studio utilizables; la vista de texto muestra el sistema, el dominio y el runtime. Tras una carga automática, el JSON de cabecera de la sesión también informa `signature_selection`, con el número de archivos disponibles, seleccionados y omitidos, y el comando de texto `sigs` muestra los mismos números; su contrato JSON de matriz de coincidencias no cambia. Una carga fallida conserva la base de datos anterior y sus estadísticas de selección, y un cambio manual correcto las borra.

## Pruebas

`NeverDSignatureTests` cubre entradas desconocidas o contradictorias, contenidos mixtos de WDK, paquetes divididos, releases de MSVC no disponibles, nombres personalizados, metadatos de módulos de Linux y los lectores reales de cabeceras PE/ELF/Mach-O. Un patrón excluido y malformado a propósito demuestra que la selección ocurre antes de cualquier E/S de patrones. Los registros `PT_INTERP` malformados o duplicados fallan en el cargador ELF. `NeverDSessionSignatureProfileTests` ejercita el SDK público desde una cabecera PE real hasta la selección automática, el informe JSON y el restablecimiento por carga manual.

Referencias de formato: [especificación PE de Microsoft](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format), [lector de módulos de Linux](https://github.com/torvalds/linux/blob/master/kernel/module/main.c) y [declaraciones Mach-O de Apple](https://github.com/apple-oss-distributions/xnu/blob/main/EXTERNAL_HEADERS/mach-o/loader.h).
