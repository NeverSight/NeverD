**Idiomas**: [English](../README.md) | [简体中文](../zh-CN/README.md) | [繁體中文](../zh-TW/README.md) | [日本語](../ja/README.md) | [한국어](../ko/README.md) | [Français](../fr/README.md) | [Deutsch](../de/README.md) | [Español](README.md) | [Italiano](../it/README.md) | [Русский](../ru/README.md) | [العربية](../ar/README.md)

<!-- i18n-source: fa8b1021d1267ce4066d9077b1f8311648a8824af25d3254295b93b9b1fec348 -->

[← Proyecto NeverD](project.md)

# Documentación de NeverD

La visión general, la compilación y el CLI están en el README del repositorio. Las referencias de diseño y pruebas para contribuidores se agrupan aquí.

Instale o actualice la CLI independiente en Linux o macOS con `curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh`. En Windows PowerShell use `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`. Fije `NEVERD_CHANNEL=stable` o `NEVERD_VERSION=v3389.0.1` y ejecute `neverd update`. A partir de la versión nightly `v3389.0.1-nightly.20270101`, la CLI independiente para macOS está firmada con Developer ID y notarizada por Apple. El instalador `curl ... | sh` usa `neverd-<version>-cli-macos-arm64.tar.xz`, y `neverd-<version>-cli-macos-arm64.zip` está disponible para descarga manual. Las instalaciones con `curl ... | sh` funcionan directamente, y un ZIP descargado manualmente con un navegador ya no requiere `xattr`, porque macOS verifica la notarización en línea durante la primera ejecución. Los paquetes de la CLI no incluyen la base de datos de firmas en ninguna plataforma; se descarga cuando se necesita. El paquete CLI también incluye el espacio de trabajo de terminal de Harness y el entorno de ejecución que necesita. Ejecute `neverd-harness-tui` o su alias corto `ndh-tui` para abrirlo.

**Instalación de la versión de escritorio.** Descargue los paquetes de escritorio desde [GitHub Releases](https://github.com/NeverSight/NeverD/releases). A partir de la versión nightly `v3389.0.1-nightly.20270101`, macOS ofrece dos paquetes de escritorio:

- **Firmado y notarizado (recomendado):** `neverd-<version>-macos-arm64.pkg` está firmado con Developer ID y notarizado por Apple. Instálelo directamente, sin advertencias de Gatekeeper y sin ejecutar `xattr`. No incluye la extensa base de datos de firmas. La primera vez que aplique firmas, el banco de trabajo de escritorio ofrece descargar la base de datos desde GitHub en `~/Library/Application Support/NeverD/signature`; para ello se necesita conexión a Internet. Si `NEVERD_SIGNATURE_DIR` apunta a un directorio que contiene una base de datos de firmas existente, NeverD puede leerla desde allí.
- **Sin firmar:** `neverd-<version>-macos-arm64.tar.xz` no está firmado, pero incluye la base de datos de firmas, por lo que funciona sin conexión. Antes de iniciarlo por primera vez, ejecute `xattr -dr com.apple.quarantine <path>`.

En Linux y Windows, los paquetes completos de escritorio siguen incluyendo la base de datos de firmas.

**Instalación en Windows.** Elija `<arch>` = `x64` o `arm64` según su equipo. Ambos paquetes de escritorio incluyen la base de datos de firmas.

- **Instalador (recomendado):** Ejecute `neverd-<version>-windows-<arch>-setup.exe`. De forma predeterminada, solicita permisos de administrador e instala NeverD para todos los usuarios en `%ProgramFiles%\NeverD`. También puede instalarlo solo para el usuario actual en `%LOCALAPPDATA%\Programs\NeverD`. Crea accesos directos en el menú Inicio para NeverD y NeverD Harness y, de forma predeterminada, accesos directos en el escritorio y una entrada en PATH para las herramientas de línea de comandos. El actualizador integrado usa el paquete de instalación más reciente para actualizar automáticamente la versión instalada. También puede ejecutar el nuevo instalador manualmente para actualizar la instalación existente. Para desinstalar, use Configuración de Windows → Aplicaciones; se conservan los datos del usuario en AppData.
- **ZIP portátil:** Extraiga todo el contenido de `neverd-<version>-windows-<arch>.zip` en una carpeta vacía y ejecute `bin\neverd-gui.exe` o `bin\neverd-harness-gui.exe`. El ZIP no crea accesos directos.
- **CLI con PowerShell:** Instale únicamente las herramientas de línea de comandos independientes, incluido el espacio de trabajo del terminal, con `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`.

Los paquetes de Windows actualmente no están firmados. Al ejecutar por primera vez un instalador descargado desde un navegador, Windows SmartScreen puede mostrar una advertencia de editor desconocido. Seleccione una sola vez **Más información → Ejecutar de todas formas**. Las aplicaciones instaladas no vuelven a mostrar esta advertencia. La instalación de la CLI con el comando de PowerShell no activa SmartScreen.

**Soporte móvil (CLI experimental):** `neverd mobile` recupera Java desde APK, DEX y smali de [Android](android.md), y C nativo y fuentes Objective-C/Swift admitidas desde IPA, `.app` y Mach-O de [iOS](ios.md). Los informes JSON describen resultados y cobertura. Consulte primero la [introducción móvil](mobile.md), luego las guías de plataforma para comandos y límites.

Las guías en inglés se encuentran directamente en `docs/`. Las traducciones se agrupan en `ar/`, `de/`, `es/`, `fr/`, `it/`, `ja/`, `ko/`, `ru/`, `zh-CN/` y `zh-TW/`. Cada directorio contiene el índice `README.md`, la presentación `project.md`, guías temáticas, `CONTRIBUTING.md`, `ATTRIBUTION.md` y `roadmap.md`. Las imágenes compartidas permanecen en `assets/`.

| Documento | Descripción |
|-----------|-------------|
| [README (español)](project.md) | Resumen, inicio rápido, compilación, SDK, CLI |
| [Contribución](CONTRIBUTING.md) | Entorno, perfiles de compilación, flujo, estilo y requisitos de PR |
| [Arquitectura](architecture.md) | Rutas IR, límites de componentes, lifting estricto, profundidad de soporte y puntos de edición |
| [Detalles de arquitectura](architecture-details.md) | Contratos de instrucciones, formatos y backends detrás de la guía de arquitectura |
| [Principios de implementación](../development-principles.md) | Validación, propiedad de errores y defensas especulativas para implementar y revisar |
| [Referencia de instrucciones](../instruction-reference.md) | Explicaciones locales, sin modelo, de instrucciones de máquina en los 11 idiomas de la interfaz |
| [Referencia de IR](../ir-reference.md) | Explicaciones locales, sin modelo, de las operaciones LowIR y MedIR |
| [Argumentos enteros anchos sin prototipo C](../neverd-highc-unprototyped-arguments.md) | Conservar el portador entero completo cuando HighC recurre a una llamada sin prototipo |
| [Continuaciones terminales comunes](../neverd-highir-common-terminal-continuations.md) | Compartir continuaciones terminales HighIR equivalentes tras un prefijo opcional |
| [Bases de dirección protegidas](../neverd-highir-guarded-address-bases.md) | Nombrar una base de dirección decodificada cuando una guarda ya la compara con cero |
| [Destinos de llamada indirecta compartidos](../neverd-highir-shared-indirect-call-targets.md) | Conservar un destino de llamada indirecta calculado que las guardas o los argumentos aún usan |
| [Igualdad XOR literal](../neverd-mba-literal-xor-equality.md) | Invertir un XOR literal en una igualdad de anchura fija, incluidos operandos aplanados |
| [Consumidores de indicadores observados](../neverd-mba-observed-flag-consumers.md) | Proyectar una sola ventana de indicadores observada en el simplificador MBA compartido |
| [Salidas estructuradas en HighC y LLVMC](../neverd-structured-exception-exits.md) | Leer guardas, bucles y salidas de ámbito de excepción en C estructurado |
| [Contratos semánticos x87](../x87-semantics.md) | Reconocimiento de instrucciones, representación, comportamiento numérico, consultas de capacidad y límites actuales |
| [Inventario de capacidades x87](../x87-capabilities.md) | Inventario generado de rutas x87 implementadas, precisión numérica y estado arquitectónico |
| [Inspector de objetos](object-inspector.md) | Campos en disco, rangos físicos y copias verificadas desde la CLI, el entorno de trabajo y el SDK |
| [Comparación de binarios](../binary-diff.md) | Comparación estructural de funciones, bloques e instrucciones nativas, e informes guardados |
| [Grafos de comparación de versiones](../binary-diff-lineage.md) | Combinar informes `.nddiff` guardados en un grafo de versiones sin los binarios originales |
| [Corpus de funciones sin conexión](../function-corpus.md) | Pares de funciones ELF con entrada conocida, vistas SDK de solo lectura y comprobaciones de ejecución independientes |
| [Parches de código fuente y objetos nativos](source-patching.md) | Compiladores, objetos nativos, enlaces, excepciones, transacciones y perfiles verificados |
| [Contratos de parches de código](../source-patching-details.md) | Historial de compilador, enlaces y validación detrás de la guía de parches de código |
| [Análisis de seguridad de modelos sin conexión](model-scan.md) | GGUF, fragmentos de Safetensors, plantillas adjuntas, estructura ONNX y referencias locales |
| [Análisis web sin conexión](web-analysis.md) | Inspección C++ de artefactos, fuentes, enlaces y mapas, política de metadatos, SDK y validación actual |
| [Reescrituras primitivas de JavaScript](web-source-rewrite-profile.md) | Pasadas explícitas, comprobaciones de sustitución local, inversa exacta y exportación local vinculada al comprobante |
| [Perfil de Bun autónomo](web-bun-profile.md) | Extracción delimitada de ELF, Mach-O de una arquitectura y PE para x64/ARM64, rangos originales y procedencia de muestras fijadas |
| [Perfil de extracción ASAR](web-asar-profile.md) | Asociación de capturas internas y externas, estados de integridad, consumidores de miembros y dependencia Unicode nativa |
| [Perfil de evidencia Electron](web-electron-profile.md) | Rutas de entrada capturadas, alcance de manifiestos y fuentes, evidencia de ventanas y puentes, canales IPC candidatos |
| [Perfil de fuentes HTML](web-html-profile.md) | Inventario acotado de scripts en C++, referencias locales capturadas y anclas originales de fuentes en línea |
| [Análisis MIPS](mips.md) | Perfiles ELF MIPS32/64, ranuras de retardo, ABI entero, validación y ejemplo de firmware TP-Link |
| [RISC-V y PowerPC](riscv-powerpc.md) | Perfiles ELF, EFI y módulos de RISC-V y PowerPC, validación y límites actuales |
| [SPARC](../sparc.md) | Subconjunto entero ELF de SPARC32 y SPARC64, ranuras de retardo y ventanas de registros |
| [Xtensa](../xtensa.md) | Imágenes ELF de Xtensa y aplicaciones ESP, ventanas de registros, grupos de literales y límites actuales |
| [AVR](../avr.md) | Ejecutables ELF AVR de 8 bits, pares de registros, marcos de pila y memoria de programa |
| [Cartuchos Game Boy Advance](../game-boy-advance.md) | Reconocimiento de cartucho lineal y multiboot explícito, E/S de cartucho que mantiene dinámicas las cargas GPIO, entrada ARM/Thumb, inspección de cabecera e identificadores de biblioteca de guardado |
| [Motorola 68000](architecture-details.md#motorola-68000) | Elevación entera experimental y salida C para objetos ELF 68000 de extremo grande, ejecutables estáticos y cartuchos lineales de Mega Drive. Las imágenes planas también permiten elegir explícitamente 68010 o 68020 |
| [Cell SPU](architecture-details.md#cell-spu) | Soporte experimental para imágenes ELF32 estáticas de extremo grande en almacenamiento local. La salida C cubre operaciones enteras y de coma flotante. El acceso al dispositivo requiere ayudas externas |
| [Módulos NE de 16 bits](../ne.md) | Listados NE segmentados, salida C de rutinas y límites actuales |
| [Pruebas](testing.md) | Suites, fixtures generadas, recorridos Unicorn y comandos incrementales |
| [Detalles de pruebas](testing-details.md) | Cobertura de suites, fixtures y evidencias de validación detrás de la guía de pruebas |
| [Banco de trabajo de escritorio](gui.md) | Disposición de desensamblador clásico, worker separado, bases de datos de proyecto, localización y conexiones MCP |
| [Correcciones del marco de pila](../gui-stack-frame.md) | Disposición compacta y completa de la pila, locales puntero, alineación y correcciones de marco del proyecto |
| [Arreglos, alineación y operandos de enumeración](../gui-data-presentation.md) | Ediciones de crear arreglo, crear alineación y operando de enumeración en el banco de trabajo |
| [Navegación por instrucciones](../gui-instruction-navigation.md) | Búsqueda de inmediatos y secuencias de instrucciones, inspección de una instrucción y navegación de registros físicos |
| [NeverD Harness](../../tools/neverd-harness/README.md) | Conversaciones de proyecto, protocolos de modelos, análisis delegado, memoria portátil y plugin de chat gráfico |
| [Centro de herramientas y pasarela MCP de Harness](harness-tools.md) | Catálogo común de servidores MCP locales y complementos de proceso con permisos separados para Harness y los clientes externos |
| [Arquitectura de Harness y del banco de trabajo](harness-architecture.md) | Investigación de varios objetos, verificación de pruebas y revisión de cambios en el proyecto activo |
| [Secciones de la imagen de análisis](analysis-sections.md) | Añadir código y datos materializados mediante la ABI C, el worker, la CLI y el entorno de trabajo; vistas nativas y persistencia del proyecto |
| [Reconocimiento de bibliotecas](library-recognition.md) | Identidades de STL, ATL/MFC, COM y libc con evidencias, perfiles y plegado reversible de código C |
| [Selección automática de firmas](signature-selection.md) | Selección de paquetes FLIRT incluidos para `sigs --auto`, el SDK y el banco de trabajo |
| [Bibliotecas de tipos de Microsoft Windows](../microsoft-windows-types.md) | Generar bibliotecas de tipos de usuario y núcleo de Windows desde el SDK/WDK conservando la prioridad de las declaraciones |
| [Fechas reproducibles de las bibliotecas de tipos](../type-generation-reproducibility.md) | `SOURCE_DATE_EPOCH` para las fechas de aviso de las bibliotecas de tipos generadas |
| [Validación del escritorio](gui-qualification.md) | Evidencia GUI medida, límites del empaquetado y validación de plataformas pendiente |
| [Recuperación de código fuente de intérpretes](interpreter-recovery.md) | Especialización experimental con `--devirtualize`, controles CLI, contrato de ejecución, evidencias y límites; propuestas de prueba para bucles anidados; presupuestos de descubrimiento explícitos y API C versionada; API de prueba exacta de código nativo a LLVM |
| [Reconstrucción de excepciones de Windows](windows-exception-reconstruction.md) | Matriz de soporte SEH/C++, contrato IR, reglas de patch nativo y validación PE |
| [Ejecución CPU y entornos invitados](emulation.md) | Selección del backend, entornos invitados, validación nativa y límites actuales |
| [Ejecución de CPU](cpu-execution.md) | Configuración, capacidades, disponibilidad de backends y resultados tipados |
| [Depuración remota](../remote-debugging.md) | Controlar un programa bajo un stub remoto GDB como gdbserver, lldb-server o QEMU |
| [Inspección sin conexión de guardados QEMU](../qemu-save-snapshot.md) | Leer un guardado libvirt completado para campos CPU/APIC capturados, estado de dispositivo seleccionado y lecturas RAM acotadas |
| [Pruebas de bitvectors](solver.md) | Pruebas Z3 opcionales, síntesis condicionada, tests independientes y exportación |
| [Imágenes y módulos del núcleo de Linux y Android](../linux-kernel.md) | Formatos de arranque, recuperación de símbolos, exportaciones del núcleo, enlace de módulos, llamadas escalares acotadas en i386 y llamadas acotadas en x86-64 y arm64 |
| [Kernels Android GKI publicados](android-gki-kernels.md) | Contratos de proceso, E/S y módulos de los GKI Android 5.10–6.18 publicados |
| [Emulación de procesos invitados](process-emulation.md) | Perfil Linux ELF, inicio, servicios, límites y pruebas |
| [Contratos de red Linux sin conexión](../linux-network-contracts.md) | Entradas explícitas de resolución, TCP/UDP, poll y epoll para cargas de procesos invitados |
| [Observaciones de procesos Linux en vivo](../linux-live-proc.md) | Vistas proc acotadas del proceso modelado, incluidos mapas, tareas y enlaces de descriptores en vivo |
| [Transacciones explícitas de dispositivos Linux](../linux-device-contracts.md) | Transacciones ioctl propias de un descriptor e instantáneas de asignación de solo lectura aportadas como entradas de análisis |
| [Emulación nativa de Android](../android-native-emulation.md) | Perfiles acotados de bibliotecas nativas API 28, entradas explícitas y fallos observables |
| [Instantáneas de aplicación Android](../android-application-runtime.md) | Entradas de aplicación, cargador de clases y tiempo de ejecución JNI para cargas nativas Android acotadas |
| [Lectores de registro de Android](../android-log-reader.md) | Instantáneas liblog explícitas, escrituras de texto y eventos, y transcripciones de aborto |
| [Creación de directorios Android](../android-directory-creation.md) | Proveedor acotado de directorios tmpfs noatime para instantáneas explícitas de padres |
| [Entornos de procesos macOS/iOS](darwin-emulation.md) | Inicio Mach-O, plataformas de dispositivo y simulador, servicios Darwin y reglas de páginas |
| [macOS HVF](macos-hvf.md) | Ejecución por hardware con la ISA del host, permisos de firma, empaquetado y validación |
| [Emulación de controladores de Windows](driver-emulation.md) | Ciclo WDM/KMDF x64 acotado, solicitudes, escenarios de hardware, SEH, subconjuntos PnP, selección del motor y límites |
| [Planificación con desalojo de controladores](driver-scheduling.md) | Desalojo determinista y tiempo virtual opcionales para controladores Windows x64 |
| [Análisis de seguridad de memoria](memory-safety.md) | Análisis de vida del montón y desbordamiento de copia: contrato de identidad por formato, catálogo de sumideros/fuentes, veredictos, presupuestos y esquema JSON |
| [Análisis de seguridad de memoria nativo](memory-safety-scan.md) | Comandos de la CLI y del banco de trabajo para vida, inicialización, límites y cadenas de formato |
| [SDK de plugins de proceso](process-plugin-sdk.md) | Ayudante Python autónomo, protocolo y ejemplos independientes |
| [Capa Tools](tools-layer.md) | Llamadas exactas, pasos congelados del consumidor y registros de operaciones |
| [Plugins de proceso GUI](gui-plugins.md) | Administrador, ubicación de menús, resultados y protocolo de proveedores |
| [Host NPH de plugins de proceso](plugin-host.md) | Propietarios compartidos, admisión de tareas, protocolo y duración de procesos |
| [Plugins nativos](plugins.md) | ABI de descriptor en C puro, callbacks y eventos, flujo de compilación/enlace, descubrimiento y reglas de compatibilidad |
| [Recuperación de artefactos Java](jvm-recovery.md) | Versiones de los archivos de clase, selección de JAR, IR tipada y reconstrucción de métodos Java |
| [Recuperación de artefactos de Python](python-recovery.md) | Versiones de CPython, componentes de PyInstaller, análisis nativo y validación del código fuente |
| [Recuperación de fuentes Lua](lua-recovery.md) | Recuperación de fuentes Lua, LuaJIT y Luau, y límites actuales |
| [WebAssembly](../wasm.md) | Descompilar módulos binarios de WebAssembly a C, con los límites actuales |
| [Ensamblados .NET](../cil.md) | Descompilar métodos de ensamblado CLI a C, con los límites actuales |
| [Perfiles de bytecode externos](../bytecode-profiles.md) | Lenguajes de instrucción indicados por el llamador, perfiles de codificación y observaciones acotadas |
| [Plugins de Python](python-plugins.md) | Autoría, API de sesión y eventos, aislamiento, pruebas y publicación |
| [Plugins de arquitectura](architecture-plugins.md) | Abra un archivo con Zenella incluido o registre Tiny8 para ver el desensamblado, el grafo de control y el pseudocódigo con F5 |
| [Resumen de mobile](mobile.md) | CLI experimental de Android/iOS, entradas, salidas, informes y límites |
| [Recuperación de Java para Android](android.md) | APK (incluido multidex), DEX, archivos/directorios smali → Java; motor nativo integrado en C++20, CLI, informes JSON, límites y verificación |
| [Recuperación de fuentes iOS](ios.md) | IPA/.app/Mach-O (arm64/x86_64) → C nativo y código Objective-C/Swift compatible; disposiciones, CLI/export, cobertura JSON, límites y pruebas ejecutables |
| [Descompilación EVM](evm.md) | Entradas, hardforks, IR por fases, ABI host C/LLVM, reconstrucción Solidity y límites |
| [Descompilación de Solana SBF](sbf.md) | SBF v0-v4, LLVM IR, salida C/Rust, verificación y límites conocidos |
| [Cualificación del corpus Solana SBF fijado](../sbf-corpus.md) | Inventario autenticado de programas, libro de evidencias CALLX y comandos de cualificación |
| [Hoja de ruta](roadmap.md) | Estado: formatos nativos, EVM y Solana SBF implementados |
| Documentación traducida | Los enlaces de idioma anteriores abren el índice y la presentación de cada idioma |
| [Desempaquetado de ejecutables empaquetados](unpack.md) | Recuperación de imágenes PE32+ empaquetadas mediante la observación de un proceso invitado acotado: reglas de entrada, imagen reconstruida, identificación y límites |
| [Módulos explícitos y ejecución persistente](runtime-modules.md) | Archivos binarios y de depuración aportados por el llamador, asignaciones invitadas transaccionales y ejecución por líneas JSON |
