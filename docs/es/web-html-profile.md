**Idiomas**: [English](../web-html-profile.md) | [简体中文](../zh-CN/web-html-profile.md) | [繁體中文](../zh-TW/web-html-profile.md) | [日本語](../ja/web-html-profile.md) | [한국어](../ko/web-html-profile.md) | [Français](../fr/web-html-profile.md) | [Deutsch](../de/web-html-profile.md) | [Español](web-html-profile.md) | [Italiano](../it/web-html-profile.md) | [Русский](../ru/web-html-profile.md) | [العربية](../ar/web-html-profile.md)

[← Índice de documentación](README.md)

# Candidatos de script en el HTML capturado

> Esta página resume la [guía en inglés](../web-html-profile.md); la tabla completa de presupuestos y el inventario de pruebas permanecen allí.

`html-utf8-script-candidates-v1` es un escáner de código fuente en C++ acotado para HTML capturado elegido de forma explícita. Inventaría las declaraciones de scripts y de base, compara las referencias locales con las ocurrencias capturadas y entrega fragmentos de bytes en línea aptos a las API de fuentes JavaScript existentes. Nunca construye un DOM, obtiene una URL, lanza un navegador o una herramienta ni ejecuta código del objetivo; los resúmenes de inventario y de enlaces correctos siguen siendo `partial`.

## Contrato de origen y contexto

El llamador elige un perfil UTF-8, porque los bytes válidos por sí solos no establecen la codificación que elegiría un navegador. NUL, UTF-8 no válido, declaraciones de charset contradictorias y declaraciones heredadas con `http-equiv=content-type` hacen que se rechace el documento, y no se afirma ningún rastreo de codificación, transcodificación ni preprocesamiento de la entrada. Los cuerpos en línea son los bytes originales exactos, con CRLF y grafías de entidades, y los atributos duplicados conservan el primer valor y activan una marca. El decodificador de atributos usa las 2231 referencias con nombre de WHATWG fijadas; los [fixtures y el registrador](../../unittests/web/fixtures/html/README.md) documentan el hash de la instantánea y la [licencia](../../LICENSES/whatwg/LICENSE).

El escaneo de scripts distingue los estados de datos, de escape y de doble escape, y una etiqueta de cierre de script HTML termina el cuerpo con independencia de cómo JavaScript use las comillas. Los comentarios, los contenedores raw-text y RCDATA, `noscript` bajo la hipótesis candidata de scripts habilitados y `plaintext` no inventan scripts anidados. Los registros de plantillas y de contenido ajeno no son aptos para recuperar fuente en línea ni para enlazar entradas, y las estructuras de tokens no admitidas vacían el inventario. Los tipos MIME clásicos, los módulos, los mapas de importación, las reglas de especulación y los bloques de datos son distintos: los parámetros MIME nunca coinciden con una esencia MIME de JavaScript, los espacios solo se eliminan en la comprobación MIME clásica (`type=" module "` es un bloque de datos) y `type` prevalece sobre `language`.

## Candidatos de referencias locales capturadas

Cada script conserva el primer `base href` apto que lo precede en el escaneo de la fuente, resuelto respecto a la ubicación del documento capturado. Es un candidato en orden de la fuente, no la base congelada final del navegador ni su orden de preparación: las ediciones del DOM, la CSP, la verificación de integridad y el momento de ejecución no se evalúan.

El subconjunto de URL locales admite componentes relativos, segmentos de punto, decodificación porcentual UTF-8 y bases de directorio, y los valores de consulta y fragmento siguen siendo privados. Se rechazan los separadores codificados, la codificación no válida, las URL absolutas, de dispositivo o de red, las barras invertidas, los nombres inseguros, los caracteres de control, los componentes de ruta vacíos y el recorrido por encima de la raíz de captura, y una base no admitida nunca recurre a un directorio local. Solo los miembros exactos y disponibles del mismo espacio de nombres pueden aportar un destino; los miembros ASAR usan su espacio de nombres de extracción, incluidos los archivos desempaquetados asociados explícitamente, y unos bytes iguales nunca sustituyen una ocurrencia ASAR. No se busca por host, extensión, índice, paquete ni nombre base. Un archivo HTML independiente o un recurso de Bun no tiene base de directorio capturada, pero sus bytes en línea aptos siguen siendo utilizables.

Las identidades en línea vinculan la ocurrencia del documento y el perfil, la posición de la etiqueta, el hash del cuerpo y el tipo de fuente, y las anclas de fuente suman el desplazamiento del cuerpo al desplazamiento de almacenamiento. Los ID en línea no autorizan ni el traspaso nativo ni la inspección HTML recursiva.

## Candidatos de archivos de módulos en línea

`html-inline-module-file-candidates-v2` reutiliza las reglas de URL local y de miembro exacto. Las importaciones estáticas literales, las reexportaciones y las importaciones dinámicas de una fuente en línea apta usan la ubicación de su documento y la base precedente, y la fuente debe haberse analizado con el tipo declarado en el registro del script. Sin un mapa de importación apto, los nombres simples, las URL absolutas, las importaciones no literales y las URL locales no admitidas no obtienen destino, y las bases ausentes o remotas no pueden recurrir a la raíz de captura.

El contexto vincula el documento HTML, la ocurrencia del script, la fuente y el espacio de nombres, de modo que unos bytes en línea iguales bajo documentos o bases distintos conservan ID distintos y pueden seleccionar archivos distintos. Seleccionar un script externo a través del HTML no adjunta contexto de documento al análisis de módulos propio de ese archivo, que conserva `admitted-relative-file-v1`. Son comparaciones de archivos, con `link_status: partial` y `runtime_base_verified: false`. Sin mapas de importación, `module_url_identity` sigue siendo `not_modeled`, y dos grafías de URL de un mismo archivo no demuestran una misma identidad de módulo en ejecución: el [resolvedor de módulos de HTML](https://html.spec.whatwg.org/multipage/webappapis.html#resolve-a-module-specifier) usa una base de script y el estado del mapa de importación, que este perfil no reconstruye.

## Candidatos de mapas de importación capturados

`import-map-url-evidence-v1` analiza JSON capturado en C++ y normaliza las URL con el [código fuente de Ada 4.0.0](../../LICENSES/ada/README.md) incorporado y fijado por hash. No se ejecuta ningún generador previo, CLI, navegador ni entorno de ejecución de JavaScript, y el analizador es independiente del backend de sintaxis de JS.

El propietario valida las formas de objeto de nivel superior `imports`, `scopes` y `integrity`. Las definiciones exactas preceden a los prefijos coincidentes, y el ámbito más específico precede a los menos específicos y a las importaciones de nivel superior. Las direcciones no válidas se convierten en entradas bloqueantes, y una coincidencia bloqueante o el retroceso por prefijo pone fin a la resolución sin alternativa. Las declaraciones de integridad se inventarían sin verificar una obtención ni un resumen, y las claves JSON decodificadas duplicadas, los sustitutos aislados y las claves que colisionan tras la normalización de URL hacen que se rechace el mapa en lugar de adivinar un orden perdido.

Para HTML, todo mapa de contexto ordinario debe preceder a cualquier script clásico o de módulo ordinario, y los mapas se componen en orden de la fuente, prevaleciendo la primera definición. Una declaración posterior o intercalada produce `html_import_map_timing_unverified`, y un mapa no válido, externo o sin cerrar no puede desaparecer en silencio. Es solo un candidato en orden de la fuente: no se reconstruyen la construcción del DOM, la CSP, modulepreload, los manejadores de eventos ni la inserción dinámica.

Las claves y direcciones del mapa usan la base que precede a la declaración del mapa, mientras que una solicitud usa la de su propio script. Una clave o un ámbito absolutos, de red o relativos a la raíz podrían ocultar una solicitud relativa bajo el origen real desconocido, por lo que se rechaza la asociación con `html_import_map_origin_unverified`, y esas direcciones asignadas nunca se convierten en archivos capturados. Solo una URL que supera por separado la proyección portable a un archivo capturado recibe un `module_url_candidate_id`, asignado a cada URL privada distinta en orden de solicitud y vinculado a su contexto de fuente, y esos contextos informan `module_url_identity: capture_context_url_candidate`. Estos ID no son identidades de módulo del navegador y no se publica ninguna cadena. Los contextos de documento para fuentes externas, el historial de fusión del navegador y el cierre completo de importaciones quedan como trabajo futuro.

## Interfaces

`neverd_web_html_analyze_json(session, revision, artifact_id)` y `neverd_web_html_records_json(session, revision, html_id, kind, offset, limit)` usan la ABI de C existente con longitud y las convenciones de cadenas propias. Los tipos de registro son `scripts`, `bases` y `import_maps`. Las páginas contienen identidades, rangos, categorías fijas, marcas de presencia e ID de artefactos candidatos; los atributos sin procesar, rutas, URL, texto del cuerpo, claves, ámbitos, direcciones y valores de integridad nunca aparecen bajo `metadata-only-v1`.

Las operaciones del worker son `web_html_analyze` y `web_html_records`, y los campos desconocidos se rechazan. El inventario funciona sin el analizador de JS, mientras que analizar un ID en línea devuelve entonces `capability_unavailable`. Una vez analizado un ID en línea, `source_modules_analyze` y `source_module_records` seleccionan automáticamente el perfil HTML, y su `link_context` solo lleva ID y estados fijos, nunca rutas ni texto del mapa de importación.

```console
neverd web html ./captured-app 2
neverd web html ./index.html 0
neverd web html-source ./captured-app 2 0
neverd web html-modules ./captured-app 2 0
neverd web asar-html ./app.asar 0 - 1
neverd web asar-html-source ./app.asar 0 - 1 0
neverd web asar-html-modules ./app.asar 0 - 1 0
```

Los índices son ilustrativos: elija el ordinal del artefacto o miembro capturado y luego un ordinal de registro de script que empieza en cero. Las formas `-source` analizan en la misma sesión un candidato en línea apto o externo exacto, `-` deja sin asociar los recursos desempaquetados, y las formas `-modules` emiten además el resumen de módulos y las páginas de solicitudes, importaciones, exportaciones y atributos. Las comparaciones parciales completadas devuelven el estado de salida 0, y los análisis no disponibles o agotados devuelven 1.

## Presupuestos y calificación

Los principales límites son 4 MiB de HTML, 4 documentos en caché por revisión, 10000 registros combinados de script y base, 1 MiB por cuerpo en línea y páginas de registros de 1 a 512. Los fallos de escaneo descartan todas las declaraciones, un fallo del presupuesto de enlaces descarta todos los enlaces pero conserva el inventario de fuentes, acotado por separado, y el enlace de módulos en línea, las comparaciones de módulos y la normalización de mapas de importación tienen presupuestos contabilizados propios. Un inventario no disponible o un fallo temprano de presupuesto nunca afirma que no haya mapas de importación. Son límites lógicos cooperativos, no garantías de CPU o RSS para todo el proceso, y reemplazar la importación revoca los registros HTML y los ID en línea derivados.

Las pruebas de C++ comprueban la tabla completa de referencias con nombre frente al JSON fijado, los estados del tokenizador, las entradas mal formadas, el agotamiento real de presupuestos, las URL locales, la selección de base y la resolución de mapas de importación; los casos de SDK, CLI y worker cubren la captura inmutable, los valores canario de salida privada, los desplazamientos ASAR empaquetados y desempaquetados, el aislamiento de ocurrencias y los fallos de caché. Los resultados por perfil de compilación figuran en el [registro de implementación](../web-analysis-implementation.md).

Esto no establece el cierre completo de entradas e importaciones de Electron, la equivalencia con el DOM, la alcanzabilidad en ejecución ni la finalización de #716.
