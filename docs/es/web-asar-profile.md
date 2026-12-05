**Idiomas**: [English](../web-asar-profile.md) | [简体中文](../zh-CN/web-asar-profile.md) | [繁體中文](../zh-TW/web-asar-profile.md) | [日本語](../ja/web-asar-profile.md) | [한국어](../ko/web-asar-profile.md) | [Français](../fr/web-asar-profile.md) | [Deutsch](../de/web-asar-profile.md) | [Español](web-asar-profile.md) | [Italiano](../it/web-asar-profile.md) | [Русский](../ru/web-asar-profile.md) | [العربية](../ar/web-asar-profile.md)

[← Índice de documentación](README.md)

# Perfil de extracción ASAR

> Esta página resume la [guía en inglés](../web-asar-profile.md); la política exacta de rutas permanece allí.

`asar-pickle-json-v1` es un lector C++ sin conexión y en el mismo proceso que solo lee artefactos originales elegidos explícitamente. Su referencia de formato es [`electron/asar` e4fb057678562b7b6170699a046d983ae6d31cb8](https://github.com/electron/asar/tree/e4fb057678562b7b6170699a046d983ae6d31cb8). La compatibilidad con esta disposición no establece la versión del productor, la identidad de Electron ni la autenticidad del editor.

## Admisión e integridad

El lector valida los dos encabezados Pickle, los límites, la alineación, el relleno con ceros y la extensión JSON antes de analizar. Los desplazamientos de los archivos empaquetados son decimales sin signo canónicos relativos a `8 + headerSize`, los rangos de archivo se comprueban sin desbordamiento, los rangos empaquetados no vacíos no pueden solaparse, y los metadatos estructurales desconocidos y las claves JSON duplicadas se rechazan. Todo se valida antes de leer cualquier carga útil de un miembro, y un fallo no publica ninguna extracción.

Directorios, archivos y enlaces tienen registros distintos. Los destinos de enlace permanecen privados y nunca se siguen; los permisos de entrada son solo metadatos. Las rutas de miembros usan `icu-77.1-nfc-casefold-portable-v1` (UTF-8 estricto, componentes portables, claves de comparación NFC/plegado completo de mayúsculas/NFC, reglas de nombres de dispositivo de Windows); las claves de comparación nunca renombran la evidencia, y los nombres originales siguen siendo datos del manifiesto que nunca pasan a ser rutas de salida.

Las declaraciones de integridad SHA-256 son opcionales. Para el algoritmo admitido, el resumen del archivo completo y cada bloque declarado deben coincidir, y las declaraciones mal formadas hacen que se rechace la extracción. `verified_bytes` significa igualdad con una afirmación del archivo, no autenticación.

| Condición del miembro | Disponibilidad | Estado de integridad |
|---|---|---|
| Bytes legibles, sin declaración | `available` | `missing` |
| Declaración admitida coincidente | `available` | `verified_bytes` |
| Declaración admitida discrepante | `integrity_mismatch` | `mismatch` |
| Algoritmo desconocido presente y bytes por lo demás disponibles | `unsupported_integrity_algorithm` | `unsupported_algorithm` |
| Ninguna raíz desempaquetada seleccionada | `unpacked_not_selected` | La declaración sigue sin verificar |
| Ausente/tipo incorrecto/tamaño incorrecto | `missing_member` / `member_type_mismatch` / `size_mismatch` | La declaración sigue sin verificar |
| Enlace lógico | `link_not_followed` | Sin carga útil utilizable |
| Directorio | `metadata_only` | Sin carga útil utilizable |

Los miembros no disponibles no proporcionan bytes a las operaciones de fuente, de mapa o nativas. Un resultado de metadatos correcto muestra sus limitaciones con `extraction_status:partial`; `complete` cubre solo los miembros declarados y puede incluir archivos sin declaración de integridad.

## Asociación de lo desempaquetado y consumidores

El archivo y el directorio desempaquetado opcional son ID de ocurrencia opacos de una misma instantánea inmutable. El backend nunca busca `app.asar.unpacked` ni reabre una ruta del host: los nombres relativos exactos seleccionan las entradas capturadas, y otra selección de directorio da otra identidad de extracción.

Los miembros empaquetados son porciones inmutables del búfer de captura original y los desempaquetados hacen referencia al archivo capturado seleccionado; ninguno se escribe como ejecutable. Las llamadas de fuente, de mapa y nativas toman valores `member_id` disponibles, y las anclas de fuente informan los rangos de bytes del archivo para los miembros empaquetados y los del archivo capturado para los desempaquetados. Los miembros de mapa ASAR sin procesar siguen `unbound` hasta que se asocian explícitamente. No se ejecuta ninguna muestra ni complemento nativo.

## Interfaces y límites

La ABI de C añade `neverd_web_asar_extract_json` y `neverd_web_asar_records_json`; las operaciones del worker son `web_asar_extract` y `web_asar_records`. La salida ordinaria omite los nombres de miembros, los destinos de enlaces y el texto fuente.

```console
neverd web asar ./app.asar
neverd web inspect ./captured-app
neverd web asar ./captured-app 1 2
neverd web asar-source ./app.asar 0 - 0 module
neverd web asar-view ./app.asar 0 - 0 module
neverd web asar-navigate ./app.asar 0 - 0 module
neverd web asar-anchor ./app.asar 0 - 0 module 7 5
neverd web asar-map ./app.asar 0 - 1
neverd web asar-native ./app.asar 0 - 2
```

Los índices de estos ejemplos son ilustrativos: use las posiciones desde cero de las páginas de `inspect` y el `member_index` de las páginas ASAR; `-` significa que no hay asociación desempaquetada. Las entradas deben permanecer iguales entre ejecuciones independientes de la CLI, y `asar-native-analyze` solicita además el pipeline nativo estático existente.

| Recurso | Techo |
|---|---:|
| Encabezado / profundidad JSON / nodos JSON / una cadena | 8 MiB / 64 / 200000 / 4 KiB |
| Miembros declarados / anidamiento de directorios | 10000 / 24 |
| Una ruta / rutas privadas acumuladas (declaraciones más el índice desempaquetado seleccionado) | 4 KiB / 8 MiB |
| Un archivo / bytes de archivo declarados acumulados | 256 MiB / 512 MiB |
| Tamaño del bloque de integridad / número de bloques por archivo | 8 MiB / 10000 |
| Extracciones en caché / entradas por página de registros | 4 / 512 |

Estos límites se suman a los presupuestos de captura, fuente, mapa y nativos, y nunca los elevan.

`NEVERD_ENABLE_WEB_ASAR=ON` requiere ICU4C 77.1 nativo (`ICU_ROOT` puede apuntar a una instalación preparada) y Unicode 16.0 en tiempo de ejecución; sin ellos, ASAR se informa como no disponible, sin recurrir a un programa auxiliar. El [producto de Windows](../web-windows-product.md) empaqueta su entorno de ejecución ICU cualificado y los avisos de licencia.

La cualificación y los límites de host y de versión se siguen en la [matriz de compatibilidad](../web-support-matrix.md); la [matriz de adaptadores de escritorio](../web-desktop-adapter-matrix.md) enlaza con los consumidores de Electron, NW.js/VSIX, Tauri/Wails y CEF/WebView. La extracción ASAR proporciona miembros inmutables para la inspección y el análisis posterior; nunca exporta un árbol de aplicación completo al disco.
