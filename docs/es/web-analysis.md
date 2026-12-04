**Idiomas**: [English](../web-analysis.md) | [简体中文](../zh-CN/web-analysis.md) | [繁體中文](../zh-TW/web-analysis.md) | [日本語](../ja/web-analysis.md) | [한국어](../ko/web-analysis.md) | [Français](../fr/web-analysis.md) | [Deutsch](../de/web-analysis.md) | [Español](web-analysis.md) | [Italiano](../it/web-analysis.md) | [Русский](../ru/web-analysis.md) | [العربية](../ar/web-analysis.md)

[← Índice de documentación](README.md)

# Análisis web sin conexión

> Esta página resume la [guía en inglés](../web-analysis.md); la lista completa de comandos, las secuencias de llamadas, las reglas de cada perfil y las tablas de límites permanecen allí.

El comando `neverd web` y la API C independiente inspeccionan archivos admitidos sin ejecutarlos. Ofrecen inventario inmutable de artefactos, consultas sobre la sintaxis de JavaScript y los enlaces léxicos, valores primitivos acotados, metadatos de efectos conservadores, recibos de reescritura, evidencia de módulos, particiones de bundles, vistas de código fuente revisadas y decodificación de source maps. Los perfiles de [Bun](web-bun-profile.md), [ASAR](web-asar-profile.md) y [HTML](web-html-profile.md) alimentan la misma API de análisis con código fuente, recursos, source maps y cachés. El trabajo más amplio sobre JavaScript, paquetes, escritorio y protocolos sigue en curso; consulte el [registro de implementación](../web-analysis-implementation.md) y la [matriz de compatibilidad](../web-support-matrix.md).

```console
neverd web inspect ./input-directory
neverd web source ./bundle.js script
neverd web source ./entry.mjs module
neverd web source ./entry.cjs commonjs
neverd web bindings ./bundle.js script
neverd web semantics ./bundle.js script
neverd web rewrite ./bundle.js script string_recovery
neverd web rewrite ./bundle.js script constant_folding
neverd web rewrite ./bundle.js script scope_renaming
neverd web rewrite ./bundle.js script boolean_branches
neverd web modules ./entry.mjs module
neverd web bundles ./webpack-bundle.js script
neverd web view ./bundle.js script
neverd web navigate ./bundle.js script
neverd web anchor ./bundle.js script 0 16
neverd web map ./bundle.js.map
```

La guía en inglés lista todas las formas de comando, incluidas las de paquetes, archivos comprimidos, escritorio, Bun, ASAR, HTML y código nativo. Los comandos correctos emiten JSON delimitado por saltos de línea, y un comando de código fuente con sintaxis rechazada emite el resumen de diagnóstico y devuelve un estado de salida distinto de cero. La salida ordinaria contiene identidades, hashes, tamaños, tipos de sintaxis y posiciones; las rutas, los identificadores, los valores literales, las URL de source maps y el texto fuente incrustado se omiten bajo `metadata-only-v1`. El comando explícito `view` emite una proyección de visualización estructural con etiquetas en lugar de nombres, valores y comentarios, nunca JavaScript transformado ejecutable. El comando independiente `bun-export` divulga explícitamente el código fuente sin procesar y los nombres en un directorio local nuevo (consulte la [exportación local de Bun](web-bun-profile.md)).

`rewrite` y `bun-rewrite` analizan una pasada explícita de reescritura primitiva o de cambio léxico de nombres y solo imprimen metadatos. `rewrite-export` y `bun-rewrite-export` exigen ese recibo de vista previa exacto y un directorio local nuevo, y ningún candidato sin procesar se expone mediante el worker ni MCP. Las comprobaciones de sustitución local no establecen la equivalencia del programa completo ni de la reflexión sobre el código fuente. Consulte el [perfil de reescritura primitiva](web-source-rewrite-profile.md), el [perfil de cambio léxico de nombres](../web-scope-rename-profile.md) y el [perfil de ramas booleanas](../web-boolean-branches-profile.md).

Todo el código de análisis y de adaptadores es C++, y el análisis sintáctico de JavaScript incorpora un subconjunto fijado del analizador/AST de Hermes. No hay máquina virtual de JavaScript, evaluación del objetivo, instalación de paquetes, carga de plugins, analizador en subproceso ni resolución automática de red o archivos. Los bytes de entrada son datos, incluidos `eval`, `require`, las importaciones, las referencias a source maps y los archivos de configuración ejecutables.

Otros perfiles, cada uno con sus propios límites, cubren [flujos](../web-stream-profile.md), [interfaces](../web-interface-profile.md), [paquetes](../web-package-profile.md), [avisos de seguridad](../web-package-advisory-profile.md), [evaluación y revisión](../web-package-assessment-profile.md), [metadatos de atestación](../web-package-attestation-profile.md), [archivos comprimidos e integridad](../web-package-archive-profile.md), [ZIP32](../web-zip-profile.md), [manifiestos de escritorio](../web-desktop-manifest-profile.md), [traza de instalación](../web-package-install-profile.md), [comparación de comportamiento](../web-package-behavior-diff-profile.md), [características de sintaxis del cliente](../web-client-feature-profile.md), [archivos de configuración](../web-configuration-file-profile.md) y el [adaptador MCP web](../web-mcp-profile.md). Ninguno instala paquetes ni inicia una aplicación, extensión, entorno de ejecución o ayudante nativo, y ninguno emite un veredicto de inocuidad, de publicador o de seguridad.

## Ciclo de vida del SDK

Incluya explícitamente [`NeverDCAPIWeb.h`](../../include/neverd/sdk/NeverDCAPIWeb.h). El tipo opaco `neverd_web_session_t` es independiente de la sesión binaria nativa, y las cadenas devueltas se liberan con `neverd_free_string()`. No se afirma ningún binding de Python para este dominio. El worker de C++ expone las mismas operaciones con el prefijo `web_` y mantiene separados el estado del proyecto web y el del proyecto nativo (consulte el [protocolo del worker](../../tools/neverd-worker/PROTOCOL.md#offline-web-operations)).

1. Cree una sesión e inspeccione `neverd_web_capabilities_json()`.
2. Previsualice un archivo o directorio elegido explícitamente; las opciones no vacías exigen `schema_version: 1`.
3. Confirme el token de vista previa; el lector vuelve a capturar la entrada y compara la identidad de la instantánea antes de publicar.
4. Consulte las páginas de artefactos con la revisión exacta como cadena decimal y envíe un ID de artefacto con un tipo de código fuente explícito a `source_analyze`, o un ID de artefacto de source map a `source_map_analyze`.
5. Ejecute `source_bindings_analyze`, `source_semantics_analyze`, `source_modules_analyze` o `source_bundles_analyze` sobre un código fuente analizado y pagine sus registros de 1 a 512 entradas.
6. Para ver el código fuente, previsualice una política, inspeccione los metadatos de sus rangos, confirme su token y lea fragmentos de texto acotados.
7. Libere cada respuesta propia y destruya la sesión cuando terminen las llamadas pendientes.

Las llamadas de sesión son síncronas y serializadas, y no existe ninguna operación de cancelación activa. Un gancho de asignación del analizador limita su arena y comprueba un plazo cooperativo, pero no hay límite de RSS para todo el proceso. Todas las cachés se limitan a la revisión publicada y se vacían al importar con éxito.

## Vistas de código fuente revisadas

`javascript-source-view-v1` conserva por defecto solo la sintaxis fija y el espacio en blanco ASCII, y sustituye identificadores, literales, comentarios y hashbangs. Las etiquetas `binding_N` son alias de visualización, no renombrados que conserven la semántica, y la estructura, los recuentos, las posiciones y los hashes siguen visibles, así que esto no es una garantía de anonimato. Las operaciones `source_view_preview`, `source_view_records`, `source_view_commit` y `source_view_chunk` también son operaciones del worker: una vista previa devuelve solo metadatos y un token, cada intento de confirmación consume el candidato pendiente, y solo un token correcto lo publica.

Para divulgar localmente regiones originales, pase una política de esquema 1 con `locally_reviewed: true` y `reviewed_ranges` (hasta 64 rangos sin solapamiento que cubran regiones léxicas o de diseño completas). La vista previa no divulga nada, y después se requiere una confirmación. El SDK trata la revisión local como una **afirmación del llamante**, no como prueba de la aprobación de una persona ni de la autorización para enviar ese texto a un modelo o servicio de red. El texto devuelto se marca como `untrusted_target_source` y debe seguir siendo un dato inerte, y la CLI solo usa la política estructural predeterminada.

## Navegación por el código fuente y anclas de almacenamiento

`source_navigation_analyze` construye el índice acotado `javascript-source-navigation-v1`, y `source_navigation_records` pagina `functions`, `calls`, `references`, `features`, `desktop_bridges`, `config_merges` y `config_files`. Cada fila conserva su identidad de AST y su rango de bytes UTF-8 original. La contención describe la sintaxis del código fuente, no la activación en tiempo de ejecución, y los registros indican `runtime_target: not_proven` y `runtime_call_graph: not_analyzed`.

`source_anchor` solo devuelve metadatos: líneas y columnas UTF-16 desde cero, el almacenamiento original y una proyección opcional a una vista confirmada. Los extremos deben caer en límites de escalares UTF-8 y de CRLF, y de ello no se infiere ninguna asociación con source maps ni la autenticidad del productor.

| Correspondencia de almacenamiento | Significado |
|---|---|
| `byte_identity` | Bytes exactos del código fuente original admitido, de un miembro ASAR disponible o de un miembro cliente de Bun validado como UTF-8 |
| `unicode_boundary_conversion` | Rango original exacto con el mismo decodificador Latin-1/UTF-16LE que la extracción de código fuente de Bun |
| `containing_compressed_frame` | Trama Zstd completa de un source map de Bun; no hay desplazamiento comprimido por carácter |
| `encoded_member_not_located` | Un miembro JSON `sourcesContent` decodificado; los desplazamientos codificados sin procesar son nulos |

Los comandos `bun-navigate`, `bun-view` y `bun-anchor` seleccionan un índice de módulo desde cero y un tipo de código fuente explícitos en la misma canalización en proceso, sin archivo temporal ni extractor externo.

## Evidencia de Electron

Las consultas de manifiesto y código fuente de Electron (`electron-manifest`, `electron-source`, `asar-electron`, `bun-electron`) son consumidores independientes que solo manejan metadatos. Los nombres del código fuente no autentican las API, y el enrutamiento en tiempo de ejecución, los roles de proceso y la cobertura de toda la aplicación siguen sin demostrarse. Los comandos, límites y casos de rechazo están en el [perfil de Electron](web-electron-profile.md).

## Traspaso explícito a nativo

`native_open` selecciona una aparición de archivo original, una región de recurso de Bun extraída o un miembro ASAR disponible. Un runtime de Bun debe seleccionarse como su contenedor original completo, porque los prefijos nativos, las cachés de JSC, el código fuente codificado y las regiones de source maps no son imágenes nativas independientes. Los bytes seleccionados se copian del spool inmutable a un búfer de entrada nativo acotado (limitado a 256 MiB) y el SHA-256 completo se comprueba con la aparición capturada; no se reabre ninguna ruta del host. Un Mach-O universal se rechaza hasta que pueda seleccionarse explícitamente una porción.

La ABI de C devuelve un nuevo `neverd_session_t` propio, que se destruye con `neverd_session_destroy`. `native_metadata` informa de la procedencia y los recuentos sin nombres ni cadenas sin procesar, y `native_analyze` ejecuta explícitamente la canalización nativa estática existente, cuyo `pipeline_status` es independiente de la cobertura de toda la aplicación. Las sesiones nativas respaldadas por una instantánea no tienen ruta de archivo, por lo que la persistencia de anotaciones dependiente de la ruta y el parcheo binario fallan explícitamente. Los comandos `native`, `bun-native` y `asar-native` solo cargan e informan, y sus variantes `-analyze` solicitan el análisis estático. Las consultas del SDK nativo pueden exponer símbolos y cadenas originales, por lo que los llamantes deben aplicar su propia política de divulgación.

## Almacenamiento de los bytes originales

Las importaciones POSIX se transmiten a un spool temporal privado por instantánea, creado de forma exclusiva con el modo `0600` y desvinculado antes de copiar los bytes de destino. No se expone ninguna ruta ni descriptor temporal, y los fragmentos de bytes originales mantienen vivo su almacenamiento, de modo que ediciones, sustituciones o borrados posteriores no pueden alterar la evidencia. Los límites predeterminado y máximo son 512 MiB por instantánea y 256 MiB por miembro original, y una sesión conserva como máximo 1 GiB de bytes originales. La instantánea es efímera, no es una exportación ni un archivo persistente de evidencia. Windows implementa el lector `windows-ntfs-handle-v1` para NTFS local fijo, seguido en la [línea de producto de Windows](../web-windows-product.md).

## Enlaces léxicos y efectos

El perfil de enlaces resuelve las identidades de declaración a través de los ámbitos de script, módulo, CommonJS, función, bloque, bucle, catch, switch y clase. `lexical_binding` vincula una aparición de identificador con una familia de declaraciones y no prueba ningún valor, inicialización ni alcanzabilidad en tiempo de ejecución, y `external` solo significa que el nombre no está en el código fuente proporcionado. La búsqueda con `with` y las posibles declaraciones de un eval directo dan clasificaciones dinámicas. Una semántica de nodo desconocida o un fallo de presupuesto no publican ningún grafo parcial, y el estado de enlace `ok` no autoriza a reescribir el código fuente.

`javascript-primitive-values-v1` evalúa una lista blanca acotada de literales y operaciones primitivas; los identificadores, propiedades, llamadas y objetos no se evalúan, y los valores siguen siendo privados. `would_throw` describe la evaluación de ese nodo, no la prueba de que la ejecución llegue a él. `javascript-conservative-effects-v1` informa de los posibles efectos de la evaluación inmediata por separado de los cuerpos de función diferidos, no es un grafo de llamadas y siempre declara `authorizes_source_rewrites: false`. En estos análisis la CLI devuelve 0 para resultados completos o parciales y 1 cuando el análisis no está disponible, no es compatible o se ha agotado.

## Módulos, bundles y source maps

`javascript-module-evidence-v1` registra importaciones ESM estáticas, exportaciones, reexportaciones, expresiones de importación dinámica y candidatos sintácticos `require(...)` / `require.resolve(...)` con sus rangos de bytes originales, y ninguna solicitud establece ejecución ni alcanzabilidad. `admitted-relative-file-v1` compara solo especificadores ESM estáticos literales `./` o `../` con nombres exactos, sensibles a mayúsculas, ya capturados en una instantánea de directorio. Una coincidencia es un `exact_admitted_file_candidate` con `runtime_target_verified: false`, lo que no establece la configuración del cargador ni el éxito del enlazado. Para el código fuente HTML en línea, `html-inline-module-file-candidates-v2` aplica el contexto del documento y de la base (consulte el [contrato HTML](web-html-profile.md)).

`webpack5-basic-loader-v1` reconoce una IIFE anónima, síncrona y de nivel superior con un prefijo de tabla, caché y cargador, emparejada como árbol sintáctico. La interceptación, el despacho con `.call`, los chunks divididos y las reescrituras generales de minificadores quedan fuera del perfil. Los registros de fábrica son particiones de la unidad analizada sin modificar, con rangos de bytes originales y resúmenes SHA-256, y no inventan nombres de archivo ni módulos ejecutables. Ningún resultado de bundle autoriza a reescribir el código fuente ni autentica a un productor.

El decodificador de source maps sigue el subconjunto admitido de [ECMA-426](https://tc39.es/ecma426/): mapas básicos de la versión 3 y secciones de índice en línea acotadas. Las URL de sección externas se rechazan, y `sourceRoot`, `file`, `sources` y los nombres nunca autorizan E/S. Decodificar un mapa solo prueba su formato admitido: `source_map_lookup` toma un ID de código fuente generado y una posición de byte explícitos, y su asociación sigue siendo una `caller_assertion` con `provenance_verified: false`.

## Compilación y cualificación

`NEVERD_ENABLE_WEB_ANALYSIS` controla el backend y su subopción `NEVERD_ENABLE_WEB_JAVASCRIPT` controla el analizador incorporado; si se desactiva, la API C conserva stubs no disponibles. `NEVERD_ENABLE_WEB_ASAR` exige además una instalación preparada de ICU4C 77.1 con datos de Unicode 16.0 y no tiene alternativa mediante herramientas externas.

```console
cmake --build build-release --target NeverDWebArtifactTests NeverDWebSourceTests NeverDWebSourceMapTests NeverDWebSDKTests --parallel 4
ctest --test-dir build-release/unittests/web --output-on-failure
```

Las pruebas del SDK lanzan la CLI de C++ con un `PATH` inutilizable, ejercitan código objetivo que nunca debe ejecutarse y comprueban que los valores canario sensibles no entren en la salida ordinaria. No cualifican todos los hosts, contenedores, características de sintaxis ni techos de recursos; consulte la [matriz de compatibilidad](../web-support-matrix.md) para los límites.
