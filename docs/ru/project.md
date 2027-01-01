**Языки**: [English](../../README.md) | [简体中文](../zh-CN/project.md) | [繁體中文](../zh-TW/project.md) | [日本語](../ja/project.md) | [한국어](../ko/project.md) | [Français](../fr/project.md) | [Deutsch](../de/project.md) | [Español](../es/project.md) | [Italiano](../it/project.md) | [Русский](project.md) | [العربية](../ar/project.md)

<!-- i18n-source: faac074c926667f452823577d0fa3021b940aed8d8d3f0be191ad06e7820f0a4 -->

<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/neverd-logo-dark.svg">
  <img src="../assets/neverd-logo-light.svg" width="72" alt="NeverD">
</picture>

# NeverD

**Удобный для ИИ движок анализа бинарных файлов и декомпиляции — 1:1-лифтинг на базе LLVM**

PE · ELF · Mach-O · EVM · Solana SBF &nbsp;|&nbsp; x86-64 · i386 · AArch64 · ARM32 · EVM256 · SBF &nbsp;|&nbsp; SDK для C и Python

[![AGPL-3.0](https://img.shields.io/badge/License-AGPL--3.0-blue.svg)](../../LICENSE)
[![C++20](https://img.shields.io/badge/Standard-C%2B%2B20-brightgreen.svg)](#сборка)
![Platform](https://img.shields.io/badge/Platform-macOS%20%7C%20Linux%20%7C%20Windows-informational.svg)
[![SDK](https://img.shields.io/badge/SDK-C%20%2B%20Python-orange.svg)](#sdk-и-плагины)

[Документация](README.md) · [Android](android.md) · [iOS](ios.md) · [Дорожная карта](roadmap.md) · [Участие в разработке](CONTRIBUTING.md)

</div>

---

<!-- i18n-section: acceptable-use -->

## Допустимое использование

Реверс-инжиниринг с помощью ИИ уже позволяет восстановить защиту клиентского ПО настолько точно, что можно опубликовать воспроизводимый обход, а это усложняет оборону тем, кто поддерживает такие клиенты. Чтобы защитить экосистему безопасности клиентского ПО, не используйте NeverD для публикации методов, кода или разборов, которые обходят, отключают или разрушают защиту клиентского ПО.

Для работы, связанной с безопасностью, используйте NeverD только для анализа вредоносного ПО или Claude Code. Не используйте его для проникновения в системы, нарушения работы или уничтожения сервисов, кражи данных или учётных данных, а также для иного причинения вреда сетевой безопасности. Вы обязаны соблюдать применимое к вам законодательство и самостоятельно отвечаете за последствия неправомерного использования; авторы и участники проекта ответственности не несут.

NeverD распространяется по лицензии [GNU AGPL версии 3](../../LICENSE). Это уведомление не изменяет данную лицензию, включая отказ от гарантий и ограничение ответственности.

<!-- i18n-section: overview -->

## Обзор

NeverD — движок анализа и декомпиляции нативного кода и смарт-контрактов, основанный на **1:1-лифтинге на уровне инструкций**: семантика написана вручную, поэтому каждая поддерживаемая инструкция сохраняет наблюдаемое поведение в выходных данных. Он загружает **PE**, **ELF**, **Mach-O**, классический байткод **EVM** и программы Solana **SBF** и выдаёт **LLVM IR**, **C**, **Rust** для SBF, **Solidity** для EVM или, для нативных целей, **перезаписанный бинарный файл**. Нативный код декодируется с помощью [Capstone](https://www.capstone-engine.org/); EVM и SBF используют собственные версионно-зависимые декодеры и поэтапное промежуточное представление (IR).

- **Ошибки не замалчиваются** — строгий режим включён по умолчанию: инструкция без реализации лифтинга выбрасывает исключение `UnliftedInstruction`; её никогда не пропускают, не угадывают и не заменяют молча инструкцией `NOP`.
- **Один конвейер, несколько результатов** — `lift` → LLVM IR · `decompile` → C / Solidity / Rust · `patch` → перезаписанный PE / ELF / Mach-O (трамплины в секциях или перезапись на месте).
- **Создан для ИИ и интеграторов** — CLI, интеграторы и агенты используют один движок, **`libneverd`**, через чистый C API с детерминированными ошибками и структурированным выводом в C, LLVM IR и JSON. Никто из них не линкуется напрямую с Capstone, LLVM или внутренним C++.
- **Набор инструментов анализа** — отладочная информация, сигнатуры, плагины и необязательные проходы обфускации.
- **Гостевое выполнение** — ограниченные процессы, нативные библиотеки Android, [функции и модули ядра Linux и Android](../linux-kernel.md) и драйверы Windows x64 работают на Unicorn (программное выполнение x64/ARM64) или, на подходящих хостах, на KVM (Linux), WHP (Windows) либо HVF (macOS). См. [Выполнение CPU и гостевые среды](emulation.md).

<!-- i18n-section: supported-targets -->

## Поддерживаемые цели

| | **x86-64** | **i386** | **AArch64** | **ARM32** |
|---|:---:|:---:|:---:|:---:|
| **PE** (Windows) | ✓ | ✓ | ✓ | ✓ |
| **ELF** (Linux / Android) | ✓ | ✓ | ✓ | ✓ |
| **Mach-O** (macOS / iOS) | ✓ | ✓ | ✓ | ✓ |

Все ячейки реализованы, хотя глубина интеграции различается; см. [матрицу покрытия архитектуры](architecture.md#support-and-test-depth). Mach-O i386 использует thin-объектные файлы (одна архитектура), потому что современные версии macOS не умеют линковать старые исполняемые файлы i386. Статическая библиотека (`.a` или `.lib`) загружается по одному объектному члену, выбранному через `--archive-member`. Незашифрованные программы и библиотеки PlayStation Vita (SELF или ELF) загружаются как код ARM32, а импортируемые ими системные функции получают опубликованные имена.

У остальных целей есть отдельные руководства:

| Цель | Охват | Руководство |
|------|-------|-------------|
| **MIPS** ELF | Дизассемблирование, восстановление CFG, вывод в C и LLVM. Допущенные функции перекомпилируются в перемещаемый ELF, а `neverd patch --relink` пересобирает исполняемые файлы с фиксированным адресом, PIE и разделяемые библиотеки. Файлы R5900 для PlayStation 2 (EABI, n32 и o32) декомпилируются вместе с целочисленным ядром, умножениями Emotion Engine и 128-битными загрузками и сохранениями. | [MIPS](mips.md) |
| **RISC-V** ELF, UEFI PE, образ приложения ESP | Экспериментально. ELF поддерживает little-endian RV32 (ILP32, ILP32D) и RV64 (LP64, LP64D) с расширениями M, A, C и отдельными возможностями Zba, Zbb, Zbs, Zbkb, Zcb, Zicond, Zicntr, Zihpm и Zicsr. Скомпонованные образы EFI для RV32 и RV64 используют целочисленный ABI с расширениями M, A, C и Zicsr. Образы приложений ESP32-C2, ESP32-C3, ESP32-C6 и ESP32-H2 загружаются как RV32IMC или RV32IMAC с целочисленным ABI. | [RISC-V и PowerPC](riscv-powerpc.md) |
| **PowerPC** ELF, модуль Wii U | Экспериментально. PPC32 System V и PPC64 ELFv1 / ELFv2, big-endian и little-endian: подмножество скалярных целочисленных инструкций, скалярная арифметика с плавающей точкой на PPC32, префиксные инструкции POWER10 и часть VMX. Программы и библиотеки Wii U (RPX, RPL) загружаются как PPC32. | [RISC-V и PowerPC](riscv-powerpc.md) |
| **SPARC** ELF | Экспериментально. SPARC32 (V8, V8+) и SPARC64 (V9), big-endian: подмножество целочисленных инструкций со слотами задержки, регистровыми окнами, импортом через PLT и позиционно-независимым кодом GCC. | [SPARC](../sparc.md) |
| **Xtensa** ELF, образ приложения ESP | Экспериментально. Little-endian-код ESP32 и ESP8266 с оконным ABI и ABI CALL0, а также образы приложений ESP32, ESP32-S2 и ESP32-S3: регистровые окна, пулы литералов, циклы без накладных расходов, вещественная арифметика одинарной точности, атомарные операции и собственные регистры процессора. | [Xtensa](../xtensa.md) |
| **AVR** ELF | Экспериментально. Исполняемые файлы 8-битных микроконтроллеров AVR с ядрами avr2–avr6 в том виде, в каком их компонуют avr-gcc и Clang: 16-битные операции над парами регистров, кадр стека, флаги, команды пропуска и память программ. | [AVR](../avr.md) |
| **Motorola 68000** ELF и плоские двоичные файлы | Экспериментальный перевод целочисленных инструкций в IR и вывод на C для объектных файлов с прямым порядком байтов, статически связанных программ и картриджей Mega Drive с линейной адресацией. Для плоских двоичных файлов можно также выбрать процессор 68010 или 68020. | [Анализ 68000](../architecture-details.md#motorola-68000) |
| **Cell SPU** ELF | Экспериментальная поддержка статически скомпонованных образов ELF32 с порядком байтов от старшего к младшему в локальной памяти. Вывод на C охватывает целочисленные операции и вычисления с плавающей точкой. Для доступа к устройствам нужны внешние функции. | [Cell SPU](architecture-details.md#cell-spu) |
| **EVM** | Все 150 назначенных опкодов вплоть до Fusaka → LLVM `i256`, C23 `_BitInt(256)` и Solidity. | [EVM](evm.md) |
| **Solana SBF** | Программы ELF v0–v4 → LLVM, переносимый C11 и безопасный Rust. | [Solana SBF](sbf.md) |
| **Android / iOS** | Экспериментальная команда `neverd mobile`: APK, DEX и smali → Java; IPA, `.app` и Mach-O → C, Objective-C и Swift; отчёты JSON. | [Обзор](mobile.md), [Android](android.md), [iOS](ios.md) |

RISC-V, PowerPC, SPARC, Xtensa и AVR поддерживают строгий лифтинг, восстановление CFG и вывод структурированного C и LLVM; нативная перезапись для них пока недоступна.

<!-- i18n-section: how-it-works -->

## Как это работает

```text
Бинарный файл (PE / ELF / Mach-O)
  → Загрузчик + DebugInfo
  → Декодирование Capstone
  → LowIR     NdOp, не зависящие от архитектуры · CFG
  → MedIR     типы · ABI · вызовы · память · SSA
       │
       ├─ lift        MedIR → LLVM IR
       ├─ decompile   MedIR → HighIR → C
       │              MedIR → LLVM IR → opt → C   (--llvm)
       └─ patch       MedIR → LLVM IR → codegen → бинарный файл

EVM (сырой / hex / артефакт компилятора)
  → нормализация рантайма + декодирование с учётом хардфорка
  → EVM LowIR → стековая SSA-форма EVM MedIR → восстановленный EVM HighIR
       ├─ lift        → проверенный LLVM i256/i512
       └─ decompile   → C23 _BitInt(256) или реконструкция Solidity

Solana SBF ELF (v0-v4)
  → загрузчик legacy/strict с учётом версии + верификатор
  → SBF LowIR → нормализованный MedIR → восстановленный SBF HighIR
       ├─ lift        → проверенный ABI рантайма LLVM i64
       └─ decompile   → переносимый C11 или безопасный стабильный Rust
```

| Этап | Роль |
|------|------|
| **LowIR** | Около 80 опкодов `NdOp` + CFG |
| **MedIR** | Типы, соглашения о вызовах, модель памяти, SSA |
| **HighIR** | Структурированный поток управления (`if` / `while` / `for`) |
| **LLVM** | Оптимизировать, выдать C или сгенерировать машинный код |

<!-- i18n-section: quick-start -->

## Быстрый старт

```bash
# Сборка (первая сборка также компилирует форк LLVM; см. «Сборка»)
git submodule update --init --recursive
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

# Лифтинг, декомпиляция, патч
./build/bin/neverd lift -o out.ll binary
./build/bin/neverd decompile -o out.c binary
./build/bin/neverd patch --hello -o patched binary

# EVM, Solana SBF, Android
./build/bin/neverd decompile --language=solidity contract.evm -o contract.sol
./build/bin/neverd decompile --language=rust program.so -o program.rs
./build/bin/neverd mobile app.apk -o recovered-android

# Просмотр
./build/bin/neverd info binary
./build/bin/neverd funcs binary
./build/bin/neverd disasm --func 0x401000 binary
```

<!-- i18n-section: cli-install -->

## Установка и обновление CLI

Установите или обновите автономный CLI в Linux или macOS:

```bash
curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh
```

Установите или обновите автономный CLI в Windows PowerShell:

```bash
irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex
```

В ZIP-архивах CLI и настольной версии для Windows каталог `bin/` находится в корне архива. При ручной установке распакуйте весь архив в отдельную пустую папку для NeverD. При обновлении эта папка заменяется целиком.

Канал по умолчанию — nightly. Закрепите канал или опубликованный тег через `NEVERD_CHANNEL=stable` или `NEVERD_VERSION=v3389.0.1`. После установки `neverd update` загружает CLI-архив для этой установки.

Пакет CLI также содержит терминальное рабочее пространство Harness и необходимые для него библиотеки. Чтобы открыть его, запустите `neverd-harness-tui` или используйте короткий псевдоним `ndh-tui`.

Начиная с nightly `v3389.0.1-nightly.20270101`, автономный CLI для macOS подписан с помощью Developer ID и нотаризован Apple. Установщик `curl ... | sh` использует `neverd-<version>-cli-macos-arm64.tar.xz`, а `neverd-<version>-cli-macos-arm64.zip` можно скачать вручную. После установки через `curl ... | sh` CLI работает сразу. Если вы скачали ZIP вручную через браузер, выполнять `xattr` больше не нужно: при первом запуске macOS проверит нотаризацию онлайн.

Пакеты CLI ни на одной платформе не содержат базу сигнатур; она скачивается по мере необходимости.

**Работа с ИИ-ассистентом:** скопируйте путь, указанный после `AI skill:`, и вставьте его в запрос, например:

> Прочитай `<path-to-SKILL.md>` и покажи, как с помощью NeverD определить формат и архитектуру двоичного файла.

Если вы распаковали архив вручную, используйте `bin/skills/neverd-cli/SKILL.md` в каталоге распаковки. Оставьте папку `references/` рядом с этим файлом. Установщик не регистрирует навык и не меняет настройки ассистента.

В интерактивном режиме `neverd update` выводит тот же путь в стандартный поток ошибок после успешной замены переносной установки. Если обновление выполнила старая версия CLI, первая интерактивная команда с текстовым выводом покажет путь один раз, пока соответствующий архив CLI хранится в кеше обновлений. При выводе JSON, перенаправлении потоков, в CI и при автоматическом обновлении (`--yes` или `--apply`) напоминание не выводится и не отмечается как показанное.

<!-- i18n-section: building -->

## Сборка

**Требования:** CMake ≥ 3.20 · Ninja · компилятор C++20 · подмодули Git (включая форк LLVM и Capstone)

При первой сборке NeverD форк LLVM также собирается из исходного кода, что часто занимает 30–60 минут; последующие сборки инкрементальные. В `CMakePresets.json` есть пресеты `release`, `relwithdebinfo` и `debug`.

| Результат | Описание |
|-----------|----------|
| `build/bin/neverd` | Единый CLI |
| `build/bin/libneverd.*` | Разделяемая библиотека движка |
| `build/bin/sdk/` | Каноничный корневой каталог заголовков C SDK; сохраняйте иерархию `neverd/sdk/`, как в `<neverd/sdk/NeverDCAPI.h>` |
| `build/bin/sdk/python/` | Типизированный пакет плагинов Python и примеры |
| `build/bin/signature/` | Входящие в комплект библиотеки сигнатур |
| `build/bin/skills/neverd-cli/SKILL.md` | Автономный навык CLI и локальные справочные материалы |

Запустите тесты так:

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --target check-neverd
```

`check-neverd` запускает все тесты; `check-neverd-semantic` — только семантические round-trip тесты на Unicorn. В руководстве [Тестирование NeverD](testing.md) описаны отдельные цели, метки CTest, требования к фикстурам и матрица перезаписи между форматами.

| Параметр CMake | По умолчанию | Описание |
|----------------|--------------|----------|
| `NEVERD_BUILD_SHARED` | `ON` | Собирать `libneverd` |
| `NEVERD_ENABLE_PYTHON_PLUGINS` | `ON` | Встроить поддержку плагинов CPython 3.10+ |
| `NEVERD_BUILD_PLUGINS` | `OFF` | Собирать примеры плагинов |
| `BUILD_TESTING` | `OFF` | Собирать модульные тесты |
| `NEVERD_ENABLE_SEMANTIC_TESTS` | `ON` | Семантические тесты, зависящие от Unicorn (при `BUILD_TESTING=ON`) |

Если Gatekeeper блокирует самостоятельно скомпилированную сборку для macOS из-за карантина, перед запуском выполните для этой сборки `xattr -dr com.apple.quarantine <path>`.

<!-- i18n-section: desktop-workbench -->

## Настольная рабочая среда

Необязательная [настольная рабочая среда](gui.md) повторяет компоновку и сочетания клавиш классических интерактивных дизассемблеров: представления дизассемблера, графа, псевдокода, IR, hex и списков, тема в духе Visual Studio Code, 11 языков интерфейса и базы данных проектов `.nddb`. Анализ выполняется в отдельном рабочем процессе (worker) без зависимости от Qt, поэтому сборки только с CLI остаются независимыми от Qt. В [отчёте о проверке](gui-qualification.md) перечислены поддерживаемые сценарии и проверки платформ, которые необходимо выполнить перед выпуском.

![Настольная рабочая среда NeverD в тёмной теме: список функций, дизассемблированный код AArch64, псевдокод и окно вывода](../assets/neverd-workbench.jpg)

**Установка настольной версии.** Скачайте пакеты настольной версии со страницы [GitHub Releases](https://github.com/NeverSight/NeverD/releases). Начиная с nightly `v3389.0.1-nightly.20270101`, для macOS доступны два пакета настольной версии:

- **Подписанный и нотаризованный (рекомендуется):** `neverd-<version>-macos-arm64.pkg` подписан с помощью Developer ID и нотаризован Apple. Устанавливайте его напрямую: предупреждений Gatekeeper не будет, а `xattr` выполнять не нужно. Большая база сигнатур в этот пакет не входит. При первом применении сигнатур настольная рабочая среда предложит скачать базу с GitHub в `~/Library/Application Support/NeverD/signature`; для этого требуется подключение к интернету. Если `NEVERD_SIGNATURE_DIR` указывает на каталог с существующей базой сигнатур, NeverD может читать её оттуда.
- **Неподписанный:** `neverd-<version>-macos-arm64.tar.xz` не подписан, но содержит базу сигнатур, поэтому работает без подключения к интернету. Перед первым запуском выполните `xattr -dr com.apple.quarantine <path>`.

В Linux и Windows полные пакеты настольной версии по-прежнему содержат базу сигнатур.

<!-- i18n-section: cli -->

## CLI

Команда `neverd --version` выводит версию NeverD и версию LLVM, использованную при сборке.

В [инспекторе объектов](object-inspector.md) команда `neverd objdump` показывает сохранённые поля, а `neverd objedit` позволяет просмотреть правки и экспортировать копию.

```text
neverd <command> [options] <binary>
```

`neverd --help` выводит список всех команд, а `neverd <command> --help` — их параметры.
`neverd --check-update` сообщает текущий идентификатор выпуска и наличие более новой версии. `neverd update` загружает и проверяет выпуск для этой установки.

<!-- i18n-section: pipeline -->

### Команды конвейера

| Команда | Результат | Описание |
|---------|-----------|----------|
| `lift` | `.ll` | Лифтинг в LLVM IR |
| `decompile` | `.c` / `.sol` / `.rs` | C, Solidity для EVM или Rust для SBF — выбирается параметром `--language` |
| `decompile --check-all` | счётчики | Обрабатывает каждую загруженную функцию в C по умолчанию; тело каждой функции отбрасывается после проверки |
| `decompile --llvm` | `.c` | Через LLVM IR и оптимизатор |
| `decompile --stack-layout` | `.c` | В коде на C показать полную разметку стека вместо компактных локальных переменных. Работает и с `--llvm` |
| `decompile --func ADDR --stack-offset-names` | `.c` | Именовать отдельные локальные переменные по [смещению относительно указателя стека (SP) на входе в функцию](../gui-stack-frame.md), например `local_C` для SP − 12 |
| `decompile --devirtualize` | `.c` + необязательный JSON | Экспериментальное восстановление интерпретаторов x64; требует `--func`; см. [контракт и примеры](interpreter-recovery.md) |
| `fast-decompile` | `.c` | Быстрый псевдокод для чтения; не перекомпилируется |
| `wasm` | `.c` / JSON | [Двоичные модули WebAssembly](../wasm.md) |
| `cil` | `.c` / JSON | [Управляемые сборки .NET](../cil.md) |
| `bytecode` / `bytecode-observe` | `.c` / JSON | [Внешние профили декодирования и наблюдения с ограничениями](../bytecode-profiles.md) |
| `web` | JSON | [Локальный анализ JavaScript, карт исходного кода, архивов и пакетов](web-analysis.md) |
| `java` | Java / IR JVM / байткод / JSON | [Файлы class и multi-release JAR](jvm-recovery.md) |
| `python` | `.py` / JSON / нативные компоненты | [Восстановление артефактов CPython и PyInstaller](python-recovery.md) |
| `lua` | `.lua` / `.luau` / JSON | [Восстановление исходного кода Lua, LuaJIT и Luau](lua-recovery.md) |
| `mobile` | `.java` / `.c` / `.m` / `.swift` + JSON | Экспериментально: [Android](android.md), [iOS](ios.md) |
| `patch` | бинарный файл | Перезапись машинного кода |

Если из-за одной инструкции не удаётся завершить лифтинг, `decompile --func` (по умолчанию C) и страницы C и LLVM в C в рабочей среде сохраняют частичное представление для просмотра. В нём показан псевдокод для отдельных инструкций, а места отказа отмечены ассемблерными вставками и адресами. Неизвестная длина инструкции останавливает только этот путь, не затрагивая другие известные блоки. Такой листинг нельзя перекомпилировать как C. `--check-all`, вывод всей единицы трансляции и нативный лифтинг по-прежнему сообщают об исходном отказе.

```bash
# Псевдокод на языке самой программы (C++, Rust, Go или C)
neverd decompile --language=source -o out.rs rust-binary
neverd decompile --language=cpp -o out.cpp cpp-binary
neverd decompile --language=go --func main.main go-binary

# Необязательные преобразования для одной нативной функции (обычный HighC их пропускает)
neverd decompile --func main --symbolic-simplify -o enhanced.c binary
neverd decompile --func main --llvm --llvm-opt=O3 -o optimized.c binary
neverd decompile --func main --llvm --llvm-opt=custom \
  --llvm-passes=instcombine,early-cse,simplifycfg,dce -o cleaned.c binary

# Восстановление интерпретатора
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

Патчи из исходного кода могут использовать Clang, обычный режим NeverC или GCC через [проверенные профили исходного кода и объектов](source-patching.md). Нативные объекты сохраняют исходный машинный код; совместимость компилятора и рантайма, а также распространение исключений проверяются для каждого профиля.

Если в 32-разрядном ARM-бинарном файле не указан режим ARM/Thumb для функции, задайте режим точки входа перед декомпиляцией. Для других точек входа повторите параметр, при необходимости используя `:arm`:

```bash
neverd decompile --arm-function-mode=0xADDRESS:thumb -o output.c binary
```

Указание режима, противоречащее проверенным метаданным бинарного файла, приводит к сбою загрузки; корректное указание влияет только на свою точку входа. C API предоставляет ту же настройку, применяемую перед загрузкой, — функцию `neverd_session_set_arm_function_mode()`.

<!-- i18n-section: analysis -->

### Команды анализа

| Команда | Назначение |
|---------|------------|
| `info` / `dashboard` / `headers` | Метаданные и обзор |
| `funcs` | Найденные функции |
| `disasm` | Дизассемблирует функцию по имени или адресу с `--func`; добавьте `--instruction` и шестнадцатеричный адрес, чтобы увидеть восстановленный LowIR |
| `sym-explore` | Ограниченное исследование путей нативного LowIR (`--func`; вывод JSON) |
| `scan --gguf` | [Проверка локальных моделей, сравнение тензоров и верификация отдельно пересобранного GGUF](model-scan.md) |
| `scan` | [Проверка времени жизни объектов, инициализации, границ и форматных строк (JSON)](memory-safety-scan.md) |
| `hex` | Шестнадцатеричный дамп по адресу |
| `cfg` / `callgraph` | CFG / граф вызовов (JSON; по желанию DOT или SVG) |
| `xrefs` | Перекрёстные ссылки |
| `switches` | Таблицы переходов switch из анализа всей программы |
| `strings` / `search` | Строки / поиск байтов или текста |
| `imports` / `exports` / `symbols` / `relocs` | Таблицы |
| `segments` / `sections` / `entrypoints` | Структура |
| `diff` | Сравнение двух бинарных файлов (`-a` / `-b`) |
| `bench` | Стенд для бенчмарков (замеры в JSON) |
| `sigmaker` / `sigmaker --verify` | Генератор `.pat` из статических библиотек |
| `emulate` | [Эмуляция гостевых процессов](process-emulation.md) |
| `sigs` | Шаблоны сигнатур (`--auto`) |
| `rename` / `annotate` / `bookmarks` | Аннотации сеанса |
| `export` | Экспорт результатов |
| `arch` | [Показать дизассемблированный код, граф потока управления или псевдокод с помощью плагина процессора на Python (примеры Tiny8 и Zenella)](architecture-plugins.md) |
| `plugins` | Список или запуск плагинов |

Большинство команд анализа принимают `--json`. `sigs --auto` выбирает входящий в комплект набор сигнатур, подходящий по формату, архитектуре и разрядности (см. [выбор сигнатур](signature-selection.md)). `sigs --fetch` устанавливает библиотеку в `signature/` рядом с программой или пакетом `.app`. Только подписанные сертификатом пакеты macOS используют папку Application Support пользователя. Крупные разобранные библиотеки кэшируются в пользовательском каталоге кэша; `NEVERD_SIGNATURE_CACHE` задаёт другой каталог, а значение `off` отключает кэш.

<!-- i18n-section: sdk-and-plugins -->

## SDK и плагины

Интеграторы используют **чистый C API** библиотеки `libneverd`:

| Заголовок | Роль |
|-----------|------|
| `NeverDCAPI.h` | Сеанс, лифтинг, декомпиляция, патчи, IR / CFG, аннотации |
| `NeverDPlugin.h` | ABI плагинов в виде динамической библиотеки |

```c
neverd_session_t s = neverd_session_create();
neverd_session_load(s, "binary.exe");
neverd_session_analyze(s);

const char *c = neverd_decompile(s, 0x401000);
neverd_free_string(c);
neverd_session_destroy(s);
```

Для EVM вызов `neverd_decompile_all_ex(..., NEVERD_OUTPUT_SOLIDITY, ...)` явно выбирает Solidity; прежняя функция `neverd_decompile_all` по-прежнему выдаёт C. См. [примеры C API для EVM](evm.md#c-api).

Нативные разделяемые библиотеки и файлы Python `.py` используют общий жизненный цикл плагина и обнаруживаются в `<neverd-dir>/plugins`, `~/.neverd/plugins` и `$NEVERD_PLUGIN_PATH`. Нативный пример собирается с `-DNEVERD_BUILD_PLUGINS=ON`; в [руководстве по нативным плагинам](plugins.md) описаны дескриптор, колбэки, шаги сборки и правила ABI. Поддержка Python включена по умолчанию и отключается параметром `-DNEVERD_ENABLE_PYTHON_PLUGINS=OFF`; [руководство по плагинам Python](python-plugins.md) описывает типизированный SDK и процесс упаковки.

Зарегистрируйте локальные MCP-серверы с транспортом stdio и процессные плагины один раз в [центре инструментов Harness](harness-tools.md). Выдайте права Harness и внешним клиентам по отдельности. Каждому клиенту нужна только одна запись для шлюза MCP.

<!-- i18n-section: contributing -->

## Участие в разработке

Вся разработка ведётся в ветке **`dev`**. В [CONTRIBUTING.md](CONTRIBUTING.md) описаны настройка окружения, сборки Release и Debug, стиль кода, точечные тесты и требования к pull request. Руководства по [архитектуре](architecture.md) и [тестированию](testing.md) сопоставляют типичные изменения с кодом и наборами тестов, которые за них отвечают.

<!-- i18n-section: license -->

## Лицензия

NeverD распространяется по лицензии [GNU AGPL версии 3 (только эта версия)](../../LICENSE). При распространении кода, подпадающего под эту лицензию, или его адаптаций (включая повторное использование с помощью ИИ/LLM и преобразования кода на основе LLVM) сохраняйте уведомления об авторских правах, лицензии и гарантиях, а также указание авторства проекта и источника в файле [NOTICE](../../NOTICE). Требования, область применения и примеры описаны в документе [Указание авторства и цитирование](ATTRIBUTION.md); для прослеживаемых ссылок указывайте исходный файл и точную версию или коммит. [CITATION.cff](../../CITATION.cff) содержит метаданные для цитирования программного обеспечения, но цитирование не заменяет соблюдение лицензии.

Компоненты LLVM сохраняют лицензию Apache-2.0 WITH LLVM-exception, а Capstone и другие [сторонние источники](../../third_party/README.md) сохраняют собственные лицензии.
