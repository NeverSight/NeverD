**Idiomas**: [English](../../README.md) | [简体中文](../zh-CN/project.md) | [繁體中文](../zh-TW/project.md) | [日本語](../ja/project.md) | [한국어](../ko/project.md) | [Français](../fr/project.md) | [Deutsch](../de/project.md) | [Español](project.md) | [Italiano](../it/project.md) | [Русский](../ru/project.md) | [العربية](../ar/project.md)

<!-- i18n-source: 9337f96721bd3a2a8e7bc9c44574ab553e0012955d84d4e6dbc3e2a824b66302 -->

<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/neverd-logo-dark.svg">
  <img src="../assets/neverd-logo-light.svg" width="72" alt="NeverD">
</picture>

# NeverD

**Motor de análisis binario y descompilación pensado para la IA, con lifting 1:1 sobre LLVM**

PE · ELF · Mach-O · EVM · Solana SBF &nbsp;|&nbsp; x86-64 · i386 · AArch64 · ARM32 · EVM256 · SBF &nbsp;|&nbsp; SDK de C + Python

[![AGPL-3.0](https://img.shields.io/badge/License-AGPL--3.0-blue.svg)](../../LICENSE)
[![C++20](https://img.shields.io/badge/Standard-C%2B%2B20-brightgreen.svg)](#compilación)
![Platform](https://img.shields.io/badge/Platform-macOS%20%7C%20Linux%20%7C%20Windows-informational.svg)
[![SDK](https://img.shields.io/badge/SDK-C%20%2B%20Python-orange.svg)](#sdk-y-plugins)

[Documentación](README.md) · [Android](android.md) · [iOS](ios.md) · [Hoja de ruta](roadmap.md) · [Contribuir](CONTRIBUTING.md)

</div>

---

<!-- i18n-section: acceptable-use -->

## Uso aceptable

La ingeniería inversa asistida por IA ya permite reconstruir las protecciones de un software cliente con la fidelidad suficiente para publicar un método reproducible de elusión, lo que dificulta la defensa de quienes mantienen esos clientes. Para proteger el ecosistema de seguridad del software cliente, no uses NeverD para publicar métodos, código ni análisis que eludan, desactiven o destruyan esas protecciones.

En trabajos relacionados con la seguridad, usa NeverD únicamente para analizar malware o Claude Code. No lo uses para acceder sin autorización a un sistema, interrumpir o destruir un servicio, robar datos o credenciales, ni para comprometer de otro modo la seguridad de las redes. Debes cumplir las leyes que te sean aplicables y asumir las consecuencias de un uso indebido; los autores y colaboradores declinan toda responsabilidad.

NeverD se publica bajo la [GNU AGPL versión 3](../../LICENSE). Este aviso no modifica esa licencia ni su exención de garantía ni su limitación de responsabilidad.

<!-- i18n-section: overview -->

## Resumen

NeverD es un motor de análisis y descompilación de código nativo y contratos inteligentes basado en el **lifting 1:1 a nivel de instrucción**: la semántica está escrita a mano, de modo que cada instrucción admitida conserva su comportamiento observable en la salida. Carga **PE**, **ELF**, **Mach-O**, bytecode **EVM** heredado y programas Solana **SBF**, y produce **LLVM IR**, **C**, **Rust** para SBF, **Solidity** para EVM o, en objetivos nativos, un **binario reescrito**. El código nativo se decodifica con [Capstone](https://www.capstone-engine.org/); EVM y SBF usan decodificadores propios, específicos de cada versión, y un IR por etapas.

- **Fallos explícitos** — el modo estricto está activado por defecto: una instrucción sin implementación de lifting lanza la excepción `UnliftedInstruction`; nunca se omite, se adivina ni se sustituye en silencio por un `NOP`.
- **Un pipeline, varias salidas** — `lift` → LLVM IR · `decompile` → C / Solidity / Rust · `patch` → PE / ELF / Mach-O reescrito (trampolines de sección o sobrescritura in situ).
- **Pensado para la IA y los integradores** — la CLI, los integradores y los agentes comparten un único motor, **`libneverd`**, mediante una API C pura con errores deterministas y salida estructurada en C, LLVM IR y JSON. Ninguno se enlaza directamente con Capstone, LLVM ni el C++ interno.
- **Conjunto de herramientas de análisis** — información de depuración, firmas, plugins y pasadas de ofuscación opcionales.
- **Ejecución de invitados** — procesos acotados, bibliotecas nativas de Android, [funciones y módulos del núcleo de Linux y Android](../linux-kernel.md) y controladores x64 de Windows se ejecutan sobre Unicorn (ejecución por software x64/ARM64) o, en hosts compatibles, sobre KVM (Linux), WHP (Windows) o HVF (macOS). Consulta [Ejecución CPU y entornos invitados](emulation.md).

<!-- i18n-section: supported-targets -->

## Objetivos soportados

| | **x86-64** | **i386** | **AArch64** | **ARM32** |
|---|:---:|:---:|:---:|:---:|
| **PE** (Windows) | ✓ | ✓ | ✓ | ✓ |
| **ELF** (Linux / Android) | ✓ | ✓ | ✓ | ✓ |
| **Mach-O** (macOS / iOS) | ✓ | ✓ | ✓ | ✓ |

Todas las celdas están implementadas, aunque la profundidad de integración varía; consulta la [matriz de cobertura de la arquitectura](architecture.md#support-and-test-depth). Mach-O i386 usa objetos reubicables thin (de una sola arquitectura) porque el macOS actual no puede enlazar los ejecutables i386 históricos. Una biblioteca estática (`.a` o `.lib`) carga un miembro objeto cada vez, elegido con `--archive-member`. Los programas y bibliotecas de PlayStation Vita sin cifrar (SELF o ELF) se cargan como código ARM32, y las funciones del sistema que importan reciben sus nombres publicados.

Los demás objetivos tienen cada uno su propia guía:

| Objetivo | Alcance | Guía |
|----------|---------|------|
| **MIPS** ELF | Desensamblado, recuperación del CFG y salida en C y LLVM. Las funciones admitidas se recompilan a ELF reubicable, y `neverd patch --relink` reconstruye ejecutables de dirección fija, PIE y bibliotecas compartidas. Los archivos R5900 de PlayStation 2 (EABI, n32 y o32) se descompilan con su núcleo entero, las multiplicaciones del Emotion Engine y sus cargas y almacenamientos de 128 bits. | [MIPS](mips.md) |
| **RISC-V** ELF, UEFI PE, imagen de aplicación ESP | Experimental. ELF admite RV32 (ILP32, ILP32D) y RV64 (LP64, LP64D) little-endian con las extensiones M, A y C, más funciones seleccionadas de Zba, Zbb, Zbs, Zbkb, Zcb, Zicond, Zicntr, Zihpm y Zicsr. Las imágenes EFI enlazadas para RV32 y RV64 utilizan la ABI de enteros con M, A, C y Zicsr. Las imágenes de aplicación de ESP32-C2, ESP32-C3, ESP32-C6 y ESP32-H2 se cargan como RV32IMC o RV32IMAC con la ABI de enteros. | [RISC-V y PowerPC](riscv-powerpc.md) |
| **PowerPC** ELF, módulo de Wii U | Experimental. PPC32 System V y PPC64 ELFv1 / ELFv2, big-endian y little-endian: un subconjunto de instrucciones escalares de enteros, coma flotante escalar en PPC32, instrucciones con prefijo de POWER10 y parte de VMX. Los programas y bibliotecas de Wii U (RPX, RPL) se cargan como PPC32. | [RISC-V y PowerPC](riscv-powerpc.md) |
| **SPARC** ELF | Experimental. SPARC32 (V8, V8+) y SPARC64 (V9), big-endian: un subconjunto de instrucciones enteras con ranuras de retardo, ventanas de registros, importaciones PLT y código independiente de la posición de GCC. | [SPARC](../sparc.md) |
| **Xtensa** ELF, imagen de aplicación ESP | Experimental. Código little-endian de ESP32 y ESP8266 con las ABI de ventanas y CALL0, e imágenes de aplicación de ESP32, ESP32-S2 y ESP32-S3: ventanas de registros, pools de literales, bucles sin sobrecarga, coma flotante de precisión simple, operaciones atómicas y los registros propios del procesador. | [Xtensa](../xtensa.md) |
| **AVR** ELF | Experimental. Ejecutables para microcontroladores AVR de 8 bits con los núcleos avr2 a avr6, tal como los enlazan avr-gcc y Clang: operaciones de 16 bits sobre pares de registros, el marco de pila, las banderas, las instrucciones de salto condicional y la memoria de programa. | [AVR](../avr.md) |
| Cartucho de **Game Boy Advance** | Experimental. Detección de la cabecera, mapeo de la ROM y análisis del código ARM/Thumb alcanzable. | [Análisis de cartuchos](../game-boy-advance.md) |
| **Motorola 68000** ELF y binarios planos | Conversión experimental de instrucciones de enteros a la representación intermedia y salida en C para objetos big-endian, ejecutables estáticos y cartuchos de Mega Drive con mapeo lineal. Para los binarios planos también se puede elegir el 68010 o el 68020. | [Análisis del 68000](../architecture-details.md#motorola-68000) |
| **Cell SPU** ELF | Compatibilidad experimental con imágenes ELF32 de enlace estático en orden big-endian y en memoria local. La salida en C cubre operaciones enteras y de coma flotante. El acceso a dispositivos requiere funciones auxiliares externas. | [Cell SPU](architecture-details.md#cell-spu) |
| **EVM** | Los 150 opcodes asignados hasta Fusaka → LLVM `i256`, C23 `_BitInt(256)` y Solidity. | [EVM](evm.md) |
| **Solana SBF** | Programas ELF v0–v4 → LLVM, C11 portable y Rust seguro. | [Solana SBF](sbf.md) |
| **Android / iOS** | `neverd mobile` experimental: APK, DEX y smali → Java; IPA, `.app` y Mach-O → C, Objective-C y Swift; informes JSON. | [Resumen](mobile.md), [Android](android.md), [iOS](ios.md) |

RISC-V, PowerPC, SPARC, Xtensa y AVR admiten lifting estricto, recuperación del CFG y salida en C estructurado y LLVM; la reescritura nativa aún no está disponible para ellos.

<!-- i18n-section: how-it-works -->

## Cómo funciona

```text
Binario (PE / ELF / Mach-O)
  → Cargador + DebugInfo
  → Decodificación con Capstone
  → LowIR     NdOps independientes de la arquitectura · CFG
  → MedIR     tipos · ABI · llamadas · memoria · SSA
       │
       ├─ lift        MedIR → LLVM IR
       ├─ decompile   MedIR → HighIR → C
       │              MedIR → LLVM IR → opt → C   (--llvm)
       └─ patch       MedIR → LLVM IR → codegen → binario

EVM (en bruto / hex / artefacto del compilador)
  → normalización del runtime + decodificación según el hardfork
  → EVM LowIR → EVM MedIR SSA de pila → EVM HighIR recuperado
       ├─ lift        → LLVM i256/i512 verificado
       └─ decompile   → C23 _BitInt(256) o reconstrucción en Solidity

Solana SBF ELF (v0-v4)
  → cargador legacy/strict según la versión + verificador
  → SBF LowIR → MedIR normalizado → SBF HighIR recuperado
       ├─ lift        → ABI de runtime LLVM i64 verificada
       └─ decompile   → C11 portable o Rust estable seguro
```

| Etapa | Función |
|-------|---------|
| **LowIR** | Unos 80 opcodes `NdOp` + CFG |
| **MedIR** | Tipos, convenciones de llamada, modelo de memoria, SSA |
| **HighIR** | Flujo de control estructurado (`if` / `while` / `for`) |
| **LLVM** | Optimizar, emitir C o generar código máquina |

<!-- i18n-section: quick-start -->

## Inicio rápido

```bash
# Compilar (la primera compilación también compila el fork de LLVM; consulta «Compilación»)
git submodule update --init --recursive
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

# Lifting, descompilación y parcheo
./build/bin/neverd lift -o out.ll binary
./build/bin/neverd decompile -o out.c binary
./build/bin/neverd patch --hello -o patched binary

# EVM, Solana SBF, Android
./build/bin/neverd decompile --language=solidity contract.evm -o contract.sol
./build/bin/neverd decompile --language=rust program.so -o program.rs
./build/bin/neverd mobile app.apk -o recovered-android

# Inspeccionar
./build/bin/neverd info binary
./build/bin/neverd funcs binary
./build/bin/neverd disasm --func 0x401000 binary
```

<!-- i18n-section: cli-install -->

## Instalación y actualización de la CLI

Instale o actualice la CLI independiente en Linux o macOS:

```bash
curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh
```

Instale o actualice la CLI independiente en Windows PowerShell:

```bash
irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex
```

Los archivos ZIP de la CLI y de la versión de escritorio para Windows contienen `bin/` en la raíz. Para una instalación manual, extraiga todo el ZIP en una carpeta vacía exclusiva para NeverD. Las actualizaciones reemplazan esa carpeta.

El canal predeterminado es nightly. Fije un canal o una etiqueta publicada con `NEVERD_CHANNEL=stable` o `NEVERD_VERSION=v3389.0.1`. Tras la instalación, `neverd update` descarga el archivo CLI correspondiente a esta instalación.

El paquete CLI también incluye el espacio de trabajo de terminal de Harness y el entorno de ejecución que necesita. Ejecute `neverd-harness-tui` o su alias corto `ndh-tui` para abrirlo.

A partir de la versión nightly `v3389.0.1-nightly.20270101`, la CLI independiente para macOS está firmada con Developer ID y notarizada por Apple. El instalador `curl ... | sh` usa `neverd-<version>-cli-macos-arm64.tar.xz`, y `neverd-<version>-cli-macos-arm64.zip` está disponible para descarga manual. Las instalaciones con `curl ... | sh` funcionan directamente. Si descarga el ZIP manualmente con un navegador, ya no necesita ejecutar `xattr`: macOS verifica la notarización en línea durante la primera ejecución.

Los paquetes de la CLI no incluyen la base de datos de firmas en ninguna plataforma; se descarga cuando se necesita.

**Con un asistente de IA:** pegue la ruta que aparece después de `AI skill:` en una petición como esta:

> Lee `<path-to-SKILL.md>` y muéstrame cómo identificar el formato y la arquitectura de un binario con NeverD.

Si descomprimió el archivo manualmente, use `bin/skills/neverd-cli/SKILL.md` en el directorio de extracción. Mantenga `references/` junto a ese archivo. El instalador no registra la habilidad ni cambia la configuración del asistente.

En modo interactivo, `neverd update` muestra la misma ruta en la salida de error tras sustituir la instalación portátil. Si se actualizó con una versión anterior de la CLI, el primer comando de texto interactivo muestra la ruta una sola vez, siempre que el archivo de la CLI correspondiente siga en la caché de actualizaciones. La salida JSON, las redirecciones, la CI y las actualizaciones desatendidas (`--yes` o `--apply`) no muestran el aviso ni lo marcan como visto.

<!-- i18n-section: building -->

## Compilación

**Requisitos:** CMake ≥ 3.20 · Ninja · un compilador de C++20 · submódulos de Git (incluidos el fork de LLVM y Capstone)

La primera compilación de NeverD incluye el código fuente del fork de LLVM, lo que suele tardar entre 30 y 60 minutos; las compilaciones posteriores son incrementales. Los presets de `CMakePresets.json` son `release`, `relwithdebinfo` y `debug`.

| Salida | Descripción |
|--------|-------------|
| `build/bin/neverd` | CLI unificada |
| `build/bin/libneverd.*` | Biblioteca compartida del motor |
| `build/bin/sdk/` | Raíz de inclusión canónica del SDK de C; conserva la jerarquía `neverd/sdk/`, como en `<neverd/sdk/NeverDCAPI.h>` |
| `build/bin/sdk/python/` | Paquete de plugins de Python con tipos y ejemplos |
| `build/bin/signature/` | Bibliotecas de firmas incluidas |
| `build/bin/skills/neverd-cli/SKILL.md` | Skill sin conexión para la CLI y referencias locales |

Ejecuta las pruebas con:

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --target check-neverd
```

`check-neverd` ejecuta todas las pruebas; `check-neverd-semantic` solo ejecuta las pruebas semánticas de ida y vuelta con Unicorn. [Probar NeverD](testing.md) cubre los objetivos específicos, las etiquetas de CTest, los requisitos de los fixtures y la cuadrícula de reescritura entre formatos.

| Opción de CMake | Predeterminado | Descripción |
|-----------------|----------------|-------------|
| `NEVERD_BUILD_SHARED` | `ON` | Compilar `libneverd` |
| `NEVERD_ENABLE_PYTHON_PLUGINS` | `ON` | Incorporar compatibilidad con plugins de CPython 3.10+ |
| `NEVERD_BUILD_PLUGINS` | `OFF` | Compilar los plugins de ejemplo |
| `BUILD_TESTING` | `OFF` | Compilar las pruebas unitarias |
| `NEVERD_ENABLE_SEMANTIC_TESTS` | `ON` | Pruebas semánticas que dependen de Unicorn (con `BUILD_TESTING=ON`) |

Si Gatekeeper bloquea una compilación de macOS que realizó usted mismo debido a la cuarentena, ejecute `xattr -dr com.apple.quarantine <path>` sobre esa compilación antes de iniciarla.

<!-- i18n-section: desktop-workbench -->

## Banco de trabajo de escritorio

El [banco de trabajo de escritorio](gui.md) opcional sigue la disposición y los atajos de los desensambladores interactivos clásicos, con vistas de desensamblado, grafo, pseudocódigo, IR, hexadecimal y listas, un tema al estilo de Visual Studio Code, 11 idiomas de interfaz y bases de datos de proyecto `.nddb`. El análisis se ejecuta en un proceso worker independiente que no depende de Qt, de modo que las compilaciones solo con CLI siguen sin necesitarlo. El [registro de validación](gui-qualification.md) enumera los flujos de trabajo admitidos y las validaciones de plataforma que aún se requieren antes de publicar.

![Banco de trabajo de escritorio de NeverD con tema oscuro: lista de funciones, desensamblado AArch64, pseudocódigo y ventana Salida](../assets/neverd-workbench.jpg)

**Instalación de la versión de escritorio.** Descargue los paquetes de escritorio desde [GitHub Releases](https://github.com/NeverSight/NeverD/releases). A partir de la versión nightly `v3389.0.1-nightly.20270101`, macOS ofrece dos paquetes de escritorio:

- **Firmado y notarizado (recomendado):** `neverd-<version>-macos-arm64.pkg` está firmado con Developer ID y notarizado por Apple. Instálelo directamente, sin advertencias de Gatekeeper y sin ejecutar `xattr`. No incluye la extensa base de datos de firmas. La primera vez que aplique firmas, el banco de trabajo de escritorio ofrece descargar la base de datos desde GitHub en `~/Library/Application Support/NeverD/signature`; para ello se necesita conexión a Internet. Si `NEVERD_SIGNATURE_DIR` apunta a un directorio que contiene una base de datos de firmas existente, NeverD puede leerla desde allí.
- **Sin firmar:** `neverd-<version>-macos-arm64.tar.xz` no está firmado, pero incluye la base de datos de firmas, por lo que funciona sin conexión. Antes de iniciarlo por primera vez, ejecute `xattr -dr com.apple.quarantine <path>`.

En Linux y Windows, los paquetes completos de escritorio siguen incluyendo la base de datos de firmas.

**Instalación en Windows.** Elija `<arch>` = `x64` o `arm64` según su equipo. Ambos paquetes de escritorio incluyen la base de datos de firmas.

- **Instalador (recomendado):** Ejecute `neverd-<version>-windows-<arch>-setup.exe`. De forma predeterminada, solicita permisos de administrador e instala NeverD para todos los usuarios en `%ProgramFiles%\NeverD`. También puede instalarlo solo para el usuario actual en `%LOCALAPPDATA%\Programs\NeverD`. Crea accesos directos en el menú Inicio para NeverD y NeverD Harness y, de forma predeterminada, accesos directos en el escritorio y una entrada en PATH para las herramientas de línea de comandos. El actualizador integrado usa el paquete de instalación más reciente para actualizar automáticamente la versión instalada. También puede ejecutar el nuevo instalador manualmente para actualizar la instalación existente. Para desinstalar, use Configuración de Windows → Aplicaciones; se conservan los datos del usuario en AppData.
- **ZIP portátil:** Extraiga todo el contenido de `neverd-<version>-windows-<arch>.zip` en una carpeta vacía y ejecute `bin\neverd-gui.exe` o `bin\neverd-harness-gui.exe`. El ZIP no crea accesos directos.
- **CLI con PowerShell:** Instale únicamente las herramientas de línea de comandos independientes, incluido el espacio de trabajo del terminal, con `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`.

Los paquetes de Windows actualmente no están firmados. Al ejecutar por primera vez un instalador descargado desde un navegador, Windows SmartScreen puede mostrar una advertencia de editor desconocido. Seleccione una sola vez **Más información → Ejecutar de todas formas**. Las aplicaciones instaladas no vuelven a mostrar esta advertencia. La instalación de la CLI con el comando de PowerShell no activa SmartScreen.

<!-- i18n-section: cli -->

## CLI

`neverd --version` muestra la versión de NeverD y la de LLVM utilizada para compilarlo.

Usa el [inspector de objetos](object-inspector.md) para consultar campos en disco con `neverd objdump` o previsualizar cambios y exportar una copia con `neverd objedit`.

```text
neverd <command> [options] <binary>
```

`neverd --help` enumera todos los comandos y `neverd <command> --help`, sus opciones.
`neverd --check-update` indica la identidad de la versión actual y si hay una más reciente. `neverd update` descarga y verifica la versión correspondiente a esta instalación.

<!-- i18n-section: pipeline -->

### Comandos del pipeline

| Comando | Salida | Descripción |
|---------|--------|-------------|
| `lift` | `.ll` | Lifting a LLVM IR |
| `decompile` | `.c` / `.sol` / `.rs` | C, Solidity de EVM o Rust de SBF, según `--language` |
| `decompile --check-all` | contadores | Procesa cada función cargada con el C predeterminado; cada cuerpo se descarta tras comprobarlo |
| `decompile --llvm` | `.c` | A través de LLVM IR y el optimizador |
| `decompile --stack-layout` | `.c` | En el código C, muestra la disposición completa de la pila en lugar de la vista compacta de las variables locales, también con `--llvm` |
| `decompile --func ADDR --stack-offset-names` | `.c` | Nombra las variables locales independientes según su [desplazamiento respecto al puntero de pila (SP) al entrar en la función](../gui-stack-frame.md), por ejemplo, `local_C` para SP − 12 |
| `decompile --devirtualize` | `.c` + JSON opcional | Recuperación experimental de intérpretes x64; requiere `--func`; consulta el [contrato y los ejemplos](interpreter-recovery.md) |
| `fast-decompile` | `.c` | Pseudocódigo rápido para leer; no es recompilable |
| `decompile --inline-asm` | text / JSON | Listado de solo lectura dentro de la firma de la función; `--asm-syntax=auto|intel|att` en x86; `--language=c` fuerza el envoltorio C |
| `wasm` | `.c` / JSON | [Módulos binarios de WebAssembly](../wasm.md) |
| `cil` | `.c` / JSON | [Ensamblados administrados de .NET](../cil.md) |
| `bytecode` / `bytecode-observe` | `.c` / JSON | [Perfiles de decodificación externos y observaciones acotadas](../bytecode-profiles.md) |
| `web` | JSON | [Análisis sin conexión de JavaScript, mapas de fuentes, archivos y paquetes](web-analysis.md) |
| `java` | Java / IR de JVM / bytecode / JSON | [Archivos class y JAR multi-release](jvm-recovery.md) |
| `python` | `.py` / JSON / componentes nativos | [Recuperación de artefactos de CPython y PyInstaller](python-recovery.md) |
| `lua` | `.lua` / `.luau` / JSON | [Recuperación de código fuente de Lua, LuaJIT y Luau](lua-recovery.md) |
| `mobile` | `.java` / `.c` / `.m` / `.swift` + JSON | Experimental: [Android](android.md), [iOS](ios.md) |
| `patch` | binario | Reescribir el código máquina |
| `patch-bytes` | binario | Previsualizar, aplicar, revertir o exportar parches de bytes in situ |
| `ne` | listado / C | [Módulos NE de 16 bits](../ne.md) |
| `unpack` | binario | [Desempaquetado de ejecutables empaquetados](unpack.md) |

Para la inspección, `decompile --func` (salida C por defecto) y las páginas de C y de LLVM a C del entorno de trabajo conservan una vista parcial si una instrucción impide completar la elevación. Se muestra pseudocódigo por instrucción y se marcan los puntos rechazados con ensamblador en línea y sus direcciones. Una longitud desconocida detiene solo esa ruta, no los demás bloques conocidos. El listado no se puede recompilar como C. `--check-all`, la salida de la unidad completa y la elevación nativa siguen informando del rechazo original.

```bash
# Pseudocódigo en el propio lenguaje del programa (C++, Rust, Go o C)
neverd decompile --language=source -o out.rs rust-binary
neverd decompile --language=cpp -o out.cpp cpp-binary
neverd decompile --language=go --func main.main go-binary

# Transformaciones opcionales para una función nativa (el HighC ordinario las omite)
neverd decompile --func main --symbolic-simplify -o enhanced.c binary
neverd decompile --func main --llvm --llvm-opt=O3 -o optimized.c binary
neverd decompile --func main --llvm --llvm-opt=custom \
  --llvm-passes=instcombine,early-cse,simplifycfg,dce -o cleaned.c binary

# Instrucciones nativas de solo lectura dentro de la firma de la función
neverd decompile --func main --inline-asm --asm-syntax=intel -o main.asm binary

# Recuperación de intérpretes
neverd decompile program --func vm_entry --devirtualize --vm-control=r10 \
  --recovery-report recovery.json -o recovered.c
```

```bash
neverd patch --hello -o patched binary
neverd patch --from-ir repl.ll -o patched binary
neverd patch --from-source repl.c --entry replacement --func 0x401000 -o patched binary
neverd patch --mode inplace -o patched binary
neverd patch --subst --flatten --mba -o patched binary
```

Los parches de código fuente pueden usar Clang, el modo ordinario de NeverC o GCC mediante los [perfiles de código fuente/objeto verificados](source-patching.md). Los objetos nativos conservan el código máquina original; la compatibilidad con el compilador y el runtime y la propagación de excepciones se comprueban por perfil.

Si un binario ARM de 32 bits no indica el modo ARM/Thumb de una función, declara el modo del punto de entrada antes de descompilar. Repite la opción para otros puntos de entrada, usando `:arm` cuando corresponda:

```bash
neverd decompile --arm-function-mode=0xADDRESS:thumb -o output.c binary
```

Una declaración que contradiga los metadatos verificados del binario hace que la carga falle; una válida solo afecta a su propio punto de entrada. La API C expone el mismo ajuste previo a la carga mediante `neverd_session_set_arm_function_mode()`.

<!-- i18n-section: analysis -->

### Comandos de análisis

| Comando | Finalidad |
|---------|-----------|
| `info` / `dashboard` / `headers` | Metadatos y resumen |
| `funcs` | Funciones descubiertas |
| `identify` | Formas en que NeverD puede cargar un archivo, como en el diálogo de carga |
| `disasm` | Desensambla una función por nombre o dirección con `--func`; añade `--instruction` y una dirección hexadecimal para inspeccionar su LowIR recuperado |
| `objdump` / `objedit` | [Inspector de objetos](object-inspector.md) |
| `isa` | [Explicar instrucciones de máquina en los 11 idiomas de la interfaz](../instruction-reference.md) |
| `ir` | [Explicar operaciones LowIR y MedIR en los 11 idiomas de la interfaz](../ir-reference.md) |
| `sym-explore` | Exploración acotada de rutas del LowIR nativo (`--func`; salida JSON) |
| `concolic` | Semillas de ramas condicionales de LowIR verificadas por reproducción |
| `simplify` | [Simplificar una expresión de vector de bits](solver.md) |
| `optimize-ir` | Optimizar LLVM IR textual de forma transaccional |
| `scan --gguf` | [Inspeccionar modelos locales, comparar tensores y verificar una reconstrucción GGUF independiente](model-scan.md) |
| `scan` | [Comprobar la vida útil de los objetos, la inicialización, los límites y las cadenas de formato (JSON)](memory-safety-scan.md) |
| `hex` | Volcado hexadecimal a partir de una dirección |
| `cfg` / `callgraph` | CFG / grafo de llamadas (JSON; DOT o SVG opcionales) |
| `paths` | Rutas de llamadas entre funciones a través de puntos de paso |
| `calltree` | Llamadores y llamados de una función, hasta una profundidad elegida |
| `xrefs` | Referencias cruzadas |
| `switches` | Tablas de saltos de `switch` del análisis de programa completo |
| `types` | Tipos locales, disposición y representación de origen |
| `items` | Definir o listar elementos de datos |
| `operands` | Mostrar operandos en una base elegida, o listar esos formatos |
| `function-edits` | Crear, eliminar o listar ediciones de funciones |
| `analysis-sections` | [Listar, añadir o quitar secciones de imagen de análisis](analysis-sections.md) |
| `strings` / `search` | Cadenas / búsqueda de bytes o texto |
| `imports` / `exports` / `symbols` / `relocs` | Tablas |
| `segments` / `sections` / `entrypoints` | Estructura |
| `diff` | Comparar dos binarios (`-a` / `-b`) |
| `lineage` | [Seguir funciones a través de comparaciones de binarios conservadas](../binary-diff-lineage.md) |
| `bench` | Arnés de benchmarks (tiempos en JSON) |
| `sigmaker` / `sigmaker --verify` | Generador de `.pat` a partir de bibliotecas estáticas |
| `emulate` | [Emulación de procesos invitados](process-emulation.md) |
| `emulate-driver` | [Emulación de controladores de Windows](driver-emulation.md) |
| `execution` | [Controlar una carga persistente con líneas JSON](runtime-modules.md) |
| `cpu-capabilities` | [Consultar la configuración, las capacidades y los backends de CPU](cpu-execution.md) |
| `x87-capabilities` | [Informar las capacidades semánticas x87 acotadas](../x87-semantics.md) |
| `translate-object` | [Compilar un subconjunto acotado de x86-64 a un objeto AArch64 auditado](architecture-details.md) |
| `debug` | [Depuración remota](../remote-debugging.md) |
| `sigs` | Patrones de firmas (`--auto`) |
| `modules` | Inspeccionar o validar recursos explícitos de módulos en tiempo de ejecución |
| `rename` / `annotate` / `bookmarks` | Anotaciones de sesión |
| `export` | Exportar resultados |
| `arch` | [Mostrar el desensamblado, el grafo de flujo de control o el pseudocódigo con un plugin de procesador en Python (ejemplos de Tiny8 y Zenella)](architecture-plugins.md) |
| `plugins` | Listar o ejecutar plugins |
| `setup-git` / `merge-project` | Preparar el uso compartido de git y la fusión a tres vías de proyectos NeverD |

La mayoría de los comandos de análisis aceptan `--json`. `sigs --auto` elige el conjunto de firmas incluido que coincide con el formato, la arquitectura y el ancho en bits (consulta la [selección de firmas](signature-selection.md)). `sigs --fetch` instala la biblioteca en `signature/` junto al programa o la `.app`. Solo los paquetes de macOS firmados con certificado usan Application Support del usuario. En una terminal, `sigs --fetch` muestra el tamaño de la descarga y pide confirmación. Use `--yes` para descargar sin preguntar. Esta opción es obligatoria si la entrada estándar no es una terminal. Las bibliotecas grandes ya analizadas se almacenan en el directorio de caché del usuario; `NEVERD_SIGNATURE_CACHE` indica otro directorio y `off` desactiva la caché.

<!-- i18n-section: sdk-and-plugins -->

## SDK y plugins

Los integradores usan la **API C pura** de `libneverd`:

| Cabecera | Función |
|----------|---------|
| `NeverDCAPI.h` | Sesión, lift, descompilación, parches, IR / CFG, anotaciones |
| `NeverDPlugin.h` | ABI de plugins como biblioteca dinámica |

```c
neverd_session_t s = neverd_session_create();
neverd_session_load(s, "binary.exe");
neverd_session_analyze(s);

const char *c = neverd_decompile(s, 0x401000);
neverd_free_string(c);
neverd_session_destroy(s);
```

Para EVM, `neverd_decompile_all_ex(..., NEVERD_OUTPUT_SOLIDITY, ...)` selecciona Solidity de forma explícita; la función heredada `neverd_decompile_all` sigue emitiendo C. Consulta los [ejemplos de la API C para EVM](evm.md#c-api).

Las bibliotecas compartidas nativas y los archivos `.py` de Python comparten un mismo ciclo de vida de plugin y se detectan en `<neverd-dir>/plugins`, `~/.neverd/plugins` y `$NEVERD_PLUGIN_PATH`. Compila el ejemplo nativo con `-DNEVERD_BUILD_PLUGINS=ON`; la [guía de plugins nativos](plugins.md) cubre el descriptor, los callbacks, los pasos de compilación y las reglas de ABI. La compatibilidad con Python está activada por defecto y puede desactivarse con `-DNEVERD_ENABLE_PYTHON_PLUGINS=OFF`; la [guía de plugins de Python](python-plugins.md) describe el SDK con tipos y el flujo de empaquetado.

Registre los servidores MCP locales por stdio y los plugins de proceso una sola vez en el [centro de herramientas de Harness](harness-tools.md). Conceda acceso por separado a Harness y a los clientes externos. Cada cliente solo necesita una entrada para la pasarela MCP.

<!-- i18n-section: contributing -->

## Contribuir

Todo el desarrollo se integra en la rama **`dev`**. [CONTRIBUTING.md](CONTRIBUTING.md) cubre la preparación del entorno, las compilaciones Release y Debug, el estilo, las pruebas específicas y los requisitos de los pull requests. Las guías de [arquitectura](architecture.md), [detalles de arquitectura](architecture-details.md), [principios de implementación](../development-principles.md), [pruebas](testing.md) y [detalles de pruebas](testing-details.md) relacionan los cambios habituales con el código y las suites de pruebas responsables.

<!-- i18n-section: license -->

## Licencia

NeverD se distribuye bajo la [GNU AGPL versión 3 únicamente](../../LICENSE). Si redistribuyes código sujeto a esta licencia o adaptaciones del mismo (incluida la reutilización asistida por IA/LLM y las transformaciones de código basadas en LLVM), conserva sus avisos de copyright, licencia y garantía, así como la atribución del proyecto y la fuente indicadas en [NOTICE](../../NOTICE). [Atribución y citas](ATTRIBUTION.md) describe los requisitos, el alcance y ejemplos; para referencias trazables, cita el archivo fuente y la versión o el commit exactos. [CITATION.cff](../../CITATION.cff) aporta metadatos de cita de software, pero citar no sustituye el cumplimiento de la licencia.

Los componentes de LLVM conservan su licencia Apache-2.0 WITH LLVM-exception, y Capstone y las demás [fuentes de terceros](../../third_party/README.md) conservan sus propias licencias.
