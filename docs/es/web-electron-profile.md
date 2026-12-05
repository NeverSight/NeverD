**Idiomas**: [English](../web-electron-profile.md) | [简体中文](../zh-CN/web-electron-profile.md) | [繁體中文](../zh-TW/web-electron-profile.md) | [日本語](../ja/web-electron-profile.md) | [한국어](../ko/web-electron-profile.md) | [Français](../fr/web-electron-profile.md) | [Deutsch](../de/web-electron-profile.md) | [Español](web-electron-profile.md) | [Italiano](../it/web-electron-profile.md) | [Русский](../ru/web-electron-profile.md) | [العربية](../ar/web-electron-profile.md)

[← Índice de documentación](README.md)

# Manifiesto de Electron y evidencia de código fuente

> Esta página resume la [guía en inglés](../web-electron-profile.md); las reglas de las expresiones de ruta y la tabla completa de presupuestos permanecen allí.

Son consumidores de evidencia en C++ dentro del proceso para artefactos capturados elegidos de forma explícita y unidades de código fuente analizadas. Complementan el [lector ASAR](web-asar-profile.md); no autentican una distribución de Electron, no infieren su versión en ejecución, no ejecutan código de la aplicación y no establecen un grafo completo de la aplicación.

## Candidatos de entrada del manifiesto

`electron-40-package-entry-candidates-v1` lee JSON acotado de un archivo original o de un miembro ASAR disponible. Si `main` falta o es null, false, cero o una cadena vacía, se elige el valor alternativo documentado `index.js`; una cadena no vacía es una declaración y los demás tipos de valor siguen sin ser compatibles. `.mjs`, `.cjs` y el campo `type` proporcionan un candidato de tipo de fuente, nunca un modo de ejecución verificado.

El hash del manifiesto debe coincidir con su ocurrencia capturada. Una ruta de entrada solo se compara con miembros exactos y disponibles bajo el directorio del manifiesto en el mismo espacio de nombres capturado; los miembros ASAR usan el espacio de nombres virtual de la extracción, incluidos los archivos desempaquetados asociados. No hay búsqueda por extensión, índice o paquete, ni recurso al host, ni obtención remota, y las rutas con componentes padre, absolutas, de dispositivo o inseguras nunca autorizan otra lectura. Los campos de nombre, versión y nombre de producto solo se registran por su presencia, una dependencia de Electron declarada es un metadato y no prueba de que haya un entorno de ejecución instalado, y la selección informa `framework_evidence: caller_selected_profile`.

## Fronteras visibles en el código fuente

`electron-static-boundaries-v1` se apoya en los propietarios compartidos de sintaxis, enlaces, módulos y valores primitivos finitos, y `javascript-module-origin-candidates-v2` aporta la procedencia sintáctica desde importaciones ESM y candidatos literales de require, a través de inicializadores sin reescribir, desestructuración y acceso estático a miembros. Un alias nunca establece inicialización, alcanzabilidad, contenido de objetos, comportamiento de getters ni un valor de función en ejecución. Un require ensombrecido, enlaces reasignados, un posible eval directo, ciclos de alias, miembros calculados y la propagación interprocedimental no inventan orígenes, y los nombres del código fuente por sí solos no identifican una API de Electron.

El consumidor reconoce la sintaxis de módulo explícita `electron`, `electron/main` o `electron/renderer`, incluidas las importaciones renombradas y la desestructuración de require, en cuatro categorías fijas:

- construcción de `BrowserWindow`, opciones de preload declaradas de forma única y llamadas a `loadFile` / `loadURL` en ventanas construidas;
- candidatos de `webContents.send` / `postMessage` en ventanas construidas;
- candidatos de `ipcMain` (handle/listen/eliminación) e `ipcRenderer` (invoke/send/listen/eliminación);
- candidatos de `contextBridge.exposeInMainWorld` y `exposeInIsolatedWorld`.

Cada frontera conserva el nodo y el rango originales, el índice de solicitud de módulo, el ID de análisis y los nodos de construcción, valor y API, de modo que se puede enlazar con las páginas de módulos, la navegación, las anclas de almacenamiento de código fuente y las vistas de código revisadas. Los canales, URL, rutas y claves de API expuestas no forman parte de la salida ordinaria y los valores dinámicos permanecen explícitos. Cada resumen informa `analysis_status: partial` y `runtime_targets_verified: false`: un recuento de cero significa que no hay coincidencias con este perfil, no que no haya IPC, y no se emite ningún veredicto sobre permisos, valores de seguridad predeterminados, explotabilidad ni flujo de mensajes en ejecución.

## Interfaces y presupuestos

La API de C añade `neverd_web_electron_manifest_analyze_json`, `neverd_web_electron_source_analyze_json` y `neverd_web_electron_source_records_json`; las operaciones del worker usan los mismos nombres sin `neverd_` ni `_json`. Los campos desconocidos se rechazan, los resultados usan revisiones web exactas y la política compartida `metadata-only-v1`, y el análisis del manifiesto sigue disponible sin el analizador de JavaScript mientras que las operaciones sobre fuentes devuelven `capability_unavailable`.

```console
neverd web electron-manifest ./captured-app 2
neverd web electron-manifest ./package.json
neverd web electron-source ./main.js commonjs
neverd web asar-manifest ./app.asar 0 - 1
neverd web asar-electron ./app.asar 0 - 0 commonjs
neverd web bun-electron ./standalone 0 module
neverd web electron-ipc ./captured-app 2 1:commonjs 3:commonjs
neverd web asar-ipc ./app.asar 0 - 1 0:commonjs 2:commonjs
neverd web electron-entries ./captured-app 2 1:commonjs 3:commonjs
neverd web asar-entries ./app.asar 0 - 1 0:commonjs 2:commonjs
```

Los índices son ilustrativos: elija la posición real del artefacto capturado, del miembro o del módulo de Bun; `-` deja sin asociar los recursos desempaquetados de ASAR. No se crea ningún archivo JavaScript temporal, no se ejecuta ningún ejecutable externo ni se inicia el destino. Los presupuestos, como 1 MiB de bytes de manifiesto, 2000000 de pasos de análisis, 10000 registros de frontera y páginas de 1 a 512 entradas, son límites por análisis, no una garantía de memoria o tiempo para todo el proceso.

## Selección explícita de fuentes y correlación de canales

`electron-scoped-channel-candidates-v1` acepta un manifiesto analizado y de 1 a 16 pares fuente/evidencia elegidos explícitamente, cada uno un miembro capturado exacto bajo el directorio del manifiesto en un mismo espacio de nombres de ocurrencias. Un archivo desempaquetado y su ocurrencia ASAR siguen siendo identidades distintas aunque sus bytes coincidan, y el analizador nunca descubre ni importa fuentes. Los canales constantes privados se comparan por igualdad UTF-16 exacta, y sus identidades proceden de todo el ámbito seleccionado y del ordinal de la primera ocurrencia.

El resultado agrupa los candidatos IPC y cuenta los pares compatibles (renderer invoke y main handle, renderer send y main listen, webContents send y renderer listen) sin construir cada par. Los argumentos dinámicos, ausentes o que no son cadenas conservan extremos sin resolver, y las claves de ContextBridge no son nombres de canal IPC. Las opciones son `{"schema_version":1,"source_ids":[...]}` más el ID de artefacto del manifiesto, y se pasan a `neverd_web_electron_ipc_analyze_json` y `neverd_web_electron_ipc_records_json` o a `web_electron_ipc_analyze` / `web_electron_ipc_records` del worker.

Todos los resultados siguen siendo parciales: `scope_evidence` es `caller_selected_manifest_and_sources`, `selection_complete` es false y `runtime_routing_verified` / `process_roles_verified` son false. Que dos cadenas sean iguales no demuestra que las llamadas se ejecuten, que sus API estén sin modificar, que ambos extremos estén en procesos compatibles ni que los mensajes lleguen a un manejador activo.

## Candidatos capturados de entrada de preload y renderer

`electron-captured-entry-candidates-v1` reutiliza el mismo propietario de admisión. Necesita evidencia de manifiesto y de fuente en caché pero ningún análisis IPC, y solo compara miembros exactos y disponibles del espacio de nombres capturado: sin búsqueda por nombre base, recurso a la extensión, consulta del sistema de archivos, análisis HTML automático ni cierre de importaciones.

`javascript-captured-portable-path-candidates-v1` se ocupa de las expresiones de ruta privadas. Sus raíces son `__dirname`/`__filename` de CommonJS sin reescribir, `app.getAppPath()` e `import.meta.url`; los alias simples, la concatenación de cadenas, las plantillas, las llamadas nativas a join, resolve, normalize y dirname de `path`/`node:path`, y fileURLToPath y los constructores URL de `url`/`node:url` siguen reglas finitas en un espacio de nombres virtual de raíz capturada. Se rechazan los literales absolutos externos, los directorios de trabajo desconocidos, las salidas de la raíz, los componentes inseguros, la búsqueda dinámica, el eval directo y los resultados interprocedimentales, y las referencias con consulta, fragmento o URL absoluta quedan fuera del perfil.

Las entradas enlazan con la frontera, la raíz de ruta y la operación, y llevan un rechazo fijo o un estado de miembro exacto, pero las rutas y URL nunca aparecen en la salida. Las operaciones son `neverd_web_electron_entries_analyze_json`, `neverd_web_electron_entry_records_json`, `web_electron_entries_analyze` y `web_electron_entry_records`. Los resúmenes siguen siendo parciales, con `runtime_entries_verified`, `runtime_path_bases_verified` y `selection_complete` en false y `html_analysis: not_analyzed`.

## Fronteras y adaptadores relacionados

El [perfil HTML](web-html-profile.md) independiente inspecciona candidatos HTML y de scripts elegidos explícitamente, y la asociación de entradas no construye un cierre completo de HTML ni de importaciones. El enrutamiento de canales en ejecución, los envoltorios y flujos de datos generales, la autenticación de la distribución y la verificación de la versión en ejecución siguen sin calificar. NW.js/VSIX, Tauri/Wails y CEF/WebView tienen sus propios [perfiles de adaptadores de escritorio](../web-desktop-adapter-matrix.md); la calificación ejecutada corresponde al [registro](../web-analysis-implementation.md) y la aceptación de todo el issue a la [auditoría de aceptación](../web-epic-acceptance.md).
