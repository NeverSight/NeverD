**Языки**: [English](../../README.md) | [简体中文](../zh-CN/project.md) | [繁體中文](../zh-TW/project.md) | [日本語](../ja/project.md) | [한국어](../ko/project.md) | [Français](../fr/project.md) | [Deutsch](../de/project.md) | [Español](../es/project.md) | [Italiano](../it/project.md) | [Русский](project.md) | [العربية](../ar/project.md)

<!-- i18n-source: 7da3d8ab6a75b738b0ded89c27171bac91b401973f742ded4f772f6bf4cbbab7 -->

<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/neverd-logo-dark.svg">
  <img src="../assets/neverd-logo-light.svg" width="72" alt="NeverD">
</picture>

# NeverD

**AI-дружественный движок анализа и декомпиляции — 1:1 подъём на LLVM**

PE · ELF · Mach-O · EVM · Solana SBF &nbsp;|&nbsp; x86-64 · i386 · AArch64 · ARM32 · EVM256 · SBF &nbsp;|&nbsp; SDK для C и Python

[![AGPL-3.0](https://img.shields.io/badge/License-AGPL--3.0-blue.svg)](../../LICENSE)
[![C++20](https://img.shields.io/badge/Standard-C%2B%2B20-brightgreen.svg)](#сборка)
![Platform](https://img.shields.io/badge/Platform-macOS%20%7C%20Linux%20%7C%20Windows-informational.svg)
[![SDK](https://img.shields.io/badge/SDK-C%20%2B%20Python-orange.svg)](#sdk-и-плагины)

[Документация](README.md) · [Android](android.md) · [iOS](ios.md) · [Дорожная карта](roadmap.md) · [Участие](CONTRIBUTING.md)

</div>

---

> GitHub всегда показывает английский `README.md` на главной странице репозитория. Используйте языковые ссылки выше для локализованных версий.

<!-- i18n-section: acceptable-use -->

## Допустимое использование

Обратная разработка с помощью ИИ уже может восстановить защиту клиента настолько подробно, чтобы обход можно было опубликовать и повторить. Когда этот материал становится публичным, тем, кто всё ещё сопровождает такие клиенты, труднее их защищать. Ради экосистемы клиентской безопасности не используйте NeverD для публикации методов, кода или описаний, которые ломают, отключают или уничтожают защиту клиента.

Если работа касается безопасности, используйте NeverD только для анализа вредоносного ПО. Не используйте его для взлома системы, нарушения или уничтожения сервиса, кражи данных или учётных данных и для иных действий, вредящих безопасности сети. Вы обязаны соблюдать применимое право и сами нести последствия неправомерного использования. Авторы и участники этих последствий не несут.

NeverD выпускается на условиях [GNU AGPL версии 3](../../LICENSE). Эта лицензия отказывается от гарантий и ограничивает ответственность. Настоящее уведомление её не изменяет.

<!-- i18n-section: overview -->

## Обзор

NeverD — движок нативного и smart-contract анализа/декомпиляции с **1:1-поднятием инструкций**. Он загружает **PE**, **ELF**, **Mach-O**, legacy-байткод **EVM** и программы Solana **SBF ELF**. Нативные цели используют [Capstone](https://www.capstone-engine.org/); EVM и SBF имеют отдельные version-aware decoders и staged IR. Все пути используют рукописную семантику. Инструкции сохраняют поведение в **LLVM IR**, **C**, **Rust для SBF**, **Solidity-реконструкции для EVM** или **перезаписанном нативном бинарнике**.

Strict-режим **включён по умолчанию**. Инструкция без lifter’а бросает `UnliftedInstruction` — без пропуска, угадывания или тихого `NOP`.

CLI, интеграторы и ИИ-агенты используют один движок — **`libneverd`** — через **чистый C API**. Они не линкуют Capstone, LLVM или внутренний C++ напрямую.

Использование, поддерживаемые контракты и ограничения описаны в руководствах по [EVM](evm.md), [Solana SBF](sbf.md), [восстановлению мобильных исходников](mobile.md) и экспериментальному [восстановлению исходников интерпретаторов](interpreter-recovery.md).

<!-- i18n-section: why-neverd -->

## Почему NeverD?

- **Семантика 1:1** — рукописные lifter’ы; неподдерживаемые опкоды бросают исключение в strict по умолчанию
- **Дружественный к LLM** — структурированный C, LLVM IR и JSON-анализ через чистый C API с детерминированными ошибками
- **Один конвейер, несколько выходов** — `lift` → LLVM IR · `decompile` → C/Solidity/Rust · `patch` → перезаписанный нативный бинарник
- **Перезапись бинарников** — PE / ELF / Mach-O, section-трамплины или inplace
- **Набор средств анализа** — CLI, отладочная информация, сигнатуры, плагины и опциональные обфускационные проходы

<!-- i18n-section: supported-targets -->

## Поддерживаемые цели

| | **x86-64** | **i386** | **AArch64** | **ARM32** |
|---|:---:|:---:|:---:|:---:|
| **PE** (Windows) | ✓ | ✓ | ✓ | ✓ |
| **ELF** (Linux / Android) | ✓ | ✓ | ✓ | ✓ |
| **Mach-O** (macOS / iOS) | ✓ | ✓ | ✓ | ✓ |

> Каждая ячейка матрицы реализована, но глубина интеграционного тестирования различается. См. [матрицу покрытия архитектуры](architecture.md#support-and-test-depth). Mach-O i386 использует релокируемые `thin`-объекты, поскольку современная macOS не может линковать устаревшие исполняемые файлы i386.

**Для MIPS ELF** доступны дизассемблирование, восстановление потока управления и вывод в C и LLVM. SDK перекомпилирует поддерживаемые функции в перемещаемые объектные файлы ELF с помощью бэкенда Mips из форка LLVM проекта NeverSight. Порядок байтов и соглашение о вызовах o32, n32 или n64 сохраняются. При наличии исходных объектных файлов, библиотек и сценария компоновки для исполняемого файла с фиксированным адресом загрузки или PIE со статической либо динамической компоновкой команда `neverd patch --relink` помещает обновлённую функцию в отдельную секцию или сохраняет её адрес в пределах исходного размера. Для обновления разделяемой библиотеки укажите в манифесте `"shared": true`. [Профили MIPS и генерация машинного кода (англ.)](../mips.md)

Экспериментальные целочисленные профили ELF поддерживают строгий подъём инструкций в IR, восстановление графа потока управления и вывод структурированного C, LLVM IR и кода C на основе LLVM IR.

| Архитектура | Проверенные профили ELF |
|---|---|
| RISC-V | RV32 (ILP32, ILP32D) и RV64 (LP64, LP64D) с порядком байтов от младшего к старшему. Сведения из ELF определяют расширения M, A и целочисленную часть C либо отдельные расширения Zmmul, Zaamo, Zalrsc и Zca. Атрибут ISA в ELF также включает Zba 1.0, Zbb 1.0, Zbs 1.0 и Zicond 1.0. Zicntr 2.0 поддерживает `rdcycle`, `rdtime` и `rdinstret`. На RV32 можно также прочитать старшие 32 бита каждого счётчика. Zbkb 1.0 включает поддержку `pack`, `packh`, а на RV64 также `packw`. На обеих разрядностях доступна `brev8`, а на RV32 также `zip` и `unzip`. Zbkb также поддерживает общие с Zbb логические операции и циклические сдвиги, включая `andn`, `orn`, `xnor`, `rev8` и циклические сдвиги слов на RV64. Zcb 1.0 добавляет сжатые инструкции загрузки, сохранения и целочисленной арифметики. Zihpm 2.0 позволяет читать счётчики от `hpmcounter3` до `hpmcounter31`, а на RV32 также их старшие 32 бита. Zicsr поддерживает чтение информационных CSR машинного режима от `mvendorid` до `mconfigptr`. Также поддерживаются чтение и запись `misa`. Доступно чтение `mcycle` и `minstret`, а на RV32 также `mcycleh` и `minstreth`. |
| PowerPC | PPC32 System V и PPC64 ELFv1/ELFv2 с обоими порядками байтов. PPC32 поддерживает межмодульные вызовы через secure PLT и классическую BSS-PLT. Оба ABI PPC64 поддерживают межмодульные вызовы через PLT и переключение TOC. ELFv1 использует дескрипторы функций, а ELFv2 поддерживает глобальные и локальные точки входа. Проверены деление со знаком и без знака, умножение с выдачей старшего слова произведения и умножение с контролем переполнения, а также влияние этих операций на CR0 и XER. На PPC64 также поддерживаются префиксные инструкции POWER10 для сложения, загрузки и сохранения целых чисел. Инструкции VMX `vaddubm`, `vadduhm` и `vadduwm` складывают беззнаковые элементы шириной 8, 16 и 32 бита соответственно, отбрасывая перенос за границу каждого элемента. Вычитание по модулю для тех же размеров элементов выполняют `vsububm`, `vsubuhm` и `vsubuwm`. `vaddcuw` и `vsubcuw` возвращают бит переноса сложения и вычитания для каждого беззнакового слова. Логические инструкции VMX включают `vand`, `vandc`, `vor`, `vxor`, `vnor`. VMX также вычисляет поэлементные минимумы и максимумы для знаковых и беззнаковых байтов, полуслов и слов. POWER8 VMX поддерживает `vaddudm`, `vsubudm`, `vminud`, `vmaxud`, `vminsd` и `vmaxsd` для 64-битных элементов. VMX также вычисляет среднее с округлением вверх по элементам размером в байт, полуслово и слово для знаковых и беззнаковых значений. `vaddubs`, `vadduhs` и `vadduws` складывают беззнаковые байты, полуслова и слова с насыщением и обновляют VSCR[SAT]. Соответствующие команды вычитания `vsububs`, `vsubuhs` и `vsubuws` устанавливают SAT при насыщении. |

Перезапись машинного кода для этих профилей ещё не реализована. [Поддержка RISC-V и PowerPC (на английском)](../riscv-powerpc.md)

Legacy-байткод EVM поддерживается независимо от нативных контейнеров: все 150
назначенных opcodes от Frontier до Fusaka проходят через Low/Med/High IR,
проверенный LLVM `i256`, C23 `_BitInt(256)` и Solidity. См.
[декомпиляцию EVM](evm.md).

Программы Solana SBF v0-v4 ELF используют отдельный strict loader, полные
версионированные metadata ISA, Low/Med/High IR, проверенный LLVM, переносимый
C11 и безопасный стабильный Rust. См. [декомпиляцию Solana SBF](sbf.md).

<!-- i18n-section: mobile-source-recovery -->

### Восстановление мобильных исходников

Экспериментальная команда `neverd mobile` поддерживает следующие мобильные входы и форматы исходников.

| Платформа | Вход | Выход |
|-----------|------|-------|
| [Android](android.md) | APK (включая multidex), DEX, файл или каталог smali | Java и отчёт JSON |
| [iOS](ios.md) | IPA, `.app`, Mach-O (arm64 / x86_64) | Нативный C, поддерживаемые исходники Objective-C / Swift и отчёт о покрытии JSON |

Восстановление зависит от поддерживаемых шаблонов кода; охват и ограничения описаны в [обзоре мобильных платформ (английский)](../mobile.md) и руководствах платформ.

<!-- i18n-section: cpu-workloads -->

### Выполнение CPU и гостевые среды

NeverD отделяет CPU-бэкенды от моделей гостевой ОС для ограниченных процессов, нативных библиотек Android и драйверов Windows x64. Unicorn выполняет x64/ARM64 программно; хосты с той же ISA могут использовать KVM (Linux), WHP (Windows) или HVF (macOS). Среды, проверки и ограничения описаны в [руководстве по выполнению CPU и гостевых задач](emulation.md).

<!-- i18n-section: how-it-works -->

## Как это работает

```text
Binary (PE / ELF / Mach-O)
  → Loader + DebugInfo
  → Capstone decode
  → LowIR     architecture-neutral NdOps · CFG
  → MedIR     types · ABI · calls · memory · SSA
       │
       ├─ lift        MedIR → LLVM IR
       ├─ decompile   MedIR → HighIR → C
       │              MedIR → LLVM IR → opt → C   (-llvm)
       └─ patch       MedIR → LLVM IR → codegen → binary

EVM (raw / hex / compiler artifact)
  → нормализация runtime + hardfork-aware decode
  → EVM LowIR → EVM stack-SSA MedIR → восстановленный EVM HighIR
       ├─ lift        → проверенный LLVM i256/i512
       └─ decompile   → C23 _BitInt(256) или Solidity-реконструкция

Solana SBF ELF (v0-v4)
  → учитывающий версию legacy/strict loader + verifier
  → SBF LowIR → нормализованный MedIR → восстановленный SBF HighIR
       ├─ lift        → проверенный LLVM i64 runtime ABI
       └─ decompile   → переносимый C11 или безопасный стабильный Rust
```

| Ступень | Роль |
|---------|------|
| **LowIR** | ~77 опкодов `NdOp` + CFG |
| **MedIR** | Типы, соглашения о вызовах, модель памяти, SSA |
| **HighIR** | Структурированный control flow (`if` / `while` / `for`) |
| **LLVM** | Оптимизация, вывод C или генерация машинного кода |

<!-- i18n-section: quick-start -->

## Быстрый старт

```bash
git submodule update --init --recursive
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

# Конвейер
./build/bin/neverd lift -o out.ll binary
./build/bin/neverd decompile -o out.c binary
./build/bin/neverd patch -hello -o patched binary

# Псевдокод на языке самой программы (C++, Rust, Go или C)
./build/bin/neverd decompile --language=source -o out.rs rust-binary
./build/bin/neverd decompile --language=cpp -o out.cpp cpp-binary
./build/bin/neverd decompile --language=go --func main.main go-binary

# Быстрый псевдокод для чтения (отдельная команда: не перекомпилируется)
./build/bin/neverd fast-decompile -o fast.c binary

# Необязательные преобразования одной нативной функции (обычный HighC их пропускает)
./build/bin/neverd decompile --func main --symbolic-simplify -o enhanced.c binary
./build/bin/neverd decompile --func main --llvm --llvm-opt=O3 -o optimized.c binary
./build/bin/neverd decompile --func main --llvm --llvm-opt=custom \
  --llvm-passes=instcombine,early-cse,simplifycfg,dce -o cleaned.c binary

# EVM
./build/bin/neverd lift contract.evm -o contract.ll
./build/bin/neverd decompile --language=c contract.evm -o contract.c
./build/bin/neverd decompile --language=solidity contract.evm -o contract.sol

# Solana SBF
./build/bin/neverd info program.so
./build/bin/neverd lift program.so -o program.ll
./build/bin/neverd decompile --language=c program.so -o program.c
./build/bin/neverd decompile --language=rust program.so -o program.rs

# Восстановление исходников Android / iOS (экспериментально)
./build/bin/neverd mobile app.apk -o recovered-android
./build/bin/neverd mobile App.ipa -o recovered-ios

# Анализ
./build/bin/neverd funcs binary
./build/bin/neverd disasm --func 0x401000 binary
./build/bin/neverd sym-explore --func 0x401000 --expressions binary
./build/bin/neverd scan binary
./build/bin/neverd sigs --auto binary
```

Сигнатурные библиотеки устанавливаются в `build/bin/signatures/` при сборке. `sigs --auto` выбирает набор по формату, архитектуре и разрядности. Если заголовок Rich PE-файла указывает выпуск Visual Studio его компоновщика, загружается только `vs<year>.pat` этого выпуска и файлы, не относящиеся ни к одному выпуску. `--sig-base <dir>` выбирает так же из другого дерева сигнатур. Файл шаблонов размером от 1 МиБ разбирается один раз: его модули сохраняются в `neverd/signatures` в каталоге кэша пользователя и при последующих загрузках отображаются в память. `NEVERD_SIGNATURE_CACHE` задаёт другой каталог, а значение `off` отключает кэш.

<!-- i18n-section: building -->

## Сборка

**Требования:** CMake ≥ 3.20 · Ninja · компилятор C++20 · Git submodule (LLVM fork + Capstone)

```bash
git submodule update --init --recursive
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Первая конфигурация собирает LLVM fork локально (часто 30–60 минут). Последующие сборки инкрементальны. Пресеты: `CMakePresets.json` → `release` / `relwithdebinfo` / `debug`.

<details>
<summary><strong>Готовый LLVM · артефакты · тесты · опции CMake</strong></summary>

<br>

**Готовый LLVM**

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DNEVERD_LLVM_PREBUILT=ON \
  -DNEVERD_LLVM_PREBUILT_TAG=neverd-llvm-v23.0.0-r25
cmake --build build
```

При ручном запуске процесс `CI` по умолчанию собирает подмодуль LLVM из исходников. Чтобы проверить опубликованные пакеты, задайте `use_prebuilt_llvm` значение `true`.

Опубликованный пакет выбирается по хосту, на котором работает CMake:

| Хост | Артефакт релиза |
|------|-----------------|
| macOS arm64 | `neverd-llvm-macos-arm64.tar.xz` |
| Linux x86_64 | `neverd-llvm-linux-x86_64.tar.xz` |
| Windows x64 | `neverd-llvm-windows-x64.zip` |

Каждый архив перед распаковкой в `~/.cache/neverd-llvm/<tag>/<arch>/` или `NEVERD_LLVM_PREBUILT_CACHE_DIR` проверяется по дайджесту из `cmake/NeverDLLVMPrebuilt.cmake`. Для тегов вне зафиксированных значений используется опубликованный `.sha256`. Для версии по умолчанию `BUILDINFO.txt` должен также указывать точный коммит подмодуля LLVM. Релизные сборки используют ccache в macOS/Linux и sccache с кешем GitHub Actions для Windows clang-cl. Кеши лишь ускоряют повторные сборки и не публикуются как артефакты релиза.

По умолчанию используется ревизия пакета `neverd-llvm-v23.0.0-r25`. Git-тег, цель релиза, коммит исходников и дайджесты трёх архивов образуют неизменяемую версионную привязку. Каталоги сборки со старым базовым тегом, `neverd-llvm-v23.0.0-r1`, `neverd-llvm-v23.0.0-r2`, `neverd-llvm-v23.0.0-r3`, `neverd-llvm-v23.0.0-r4`, `neverd-llvm-v23.0.0-r5`, `neverd-llvm-v23.0.0-r6`, `neverd-llvm-v23.0.0-r7`, `neverd-llvm-v23.0.0-r8`, `neverd-llvm-v23.0.0-r9`, `neverd-llvm-v23.0.0-r10`, `neverd-llvm-v23.0.0-r11`, `neverd-llvm-v23.0.0-r12`, `neverd-llvm-v23.0.0-r13`, `neverd-llvm-v23.0.0-r14`, `neverd-llvm-v23.0.0-r15`, `neverd-llvm-v23.0.0-r16`, `neverd-llvm-v23.0.0-r17`, `neverd-llvm-v23.0.0-r18`, `neverd-llvm-v23.0.0-r19`, `neverd-llvm-v23.0.0-r20`, `neverd-llvm-v23.0.0-r21`, `neverd-llvm-v23.0.0-r22`, `neverd-llvm-v23.0.0-r23` или `neverd-llvm-v23.0.0-r24` автоматически переходят на `r25`, если явно не задан `NEVERD_LLVM_PREBUILT_SHA256`. `Prebuilt LLVM Audit` запускается вручную. Он вызывает `scripts/audit_prebuilt_llvm_release.py`, сопоставляя привязку с текущим релизом GitHub и каждым опубликованным файлом контрольной суммы.

Если fork LLVM изменился, но LLVM по-прежнему сообщает `23.0.0`, выпускайте следующую ревизию пакета — `neverd-llvm-v23.0.0-r26`, затем `-r27`. Не перезаписывайте существующий релиз и не придумывайте версию LLVM `23.0.1`:

```bash
gh workflow run neverd-release.yml \
  --repo NeverSight/llvm-project \
  --ref main \
  -f release_tag=neverd-llvm-v23.0.0-r26 \
  -f overwrite_existing_assets=false
```

После успешного workflow одновременно обновите тег по умолчанию, коммит и три дайджеста в `cmake/NeverDLLVMPrebuilt.cmake`. Каждая ревизия пакета использует собственный каталог кеша; текущая ревизия по умолчанию находится в `.cache/neverd-llvm/neverd-llvm-v23.0.0-r25`. Устаревший или повторно опубликованный архив отклоняется до распаковки. `overwrite_existing_assets` предназначен только для исторического восстановления и в обычном процессе выключен.

**Артефакты**

| Путь | Описание |
|------|----------|
| `build/bin/neverd` | Единый CLI |
| `build/bin/neverd-bench` | Бенчмарки (JSON) |
| `build/bin/neverd-sigmaker` | Генератор `.pat` из статических библиотек |
| `build/bin/libneverd.*` | Разделяемая библиотека движка |
| `build/bin/sdk/` | Канонический корень include для C SDK; используйте `<neverd/sdk/NeverDCAPI.h>` или `<neverd/sdk/NeverDPlugin.h>` с сохранённой иерархией `neverd/sdk/` |
| `build/bin/sdk/python/` | Типизированный пакет плагинов Python и примеры |
| `build/bin/signatures/` | Встроенные сигнатурные библиотеки |

**Тесты**

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --target check-neverd
```

| Цель | Описание |
|------|----------|
| `check-neverd` | Все тесты |
| `check-neverd-semantic` | Только семантический roundtrip (Unicorn) |

Целевые сборочные цели, метки CTest, требования к fixtures и межформатная матрица перезаписи описаны в разделе [Тестирование NeverD](testing.md).

**Опции CMake**

| Опция | По умолчанию | Описание |
|-------|--------------|----------|
| `NEVERD_LLVM_PREBUILT` | `OFF` | Готовый LLVM для CI |
| `NEVERD_BUILD_SHARED` | `ON` | Собрать `libneverd` |
| `NEVERD_ENABLE_PYTHON_PLUGINS` | `ON` | Встроенная поддержка плагинов CPython 3.10+ |
| `NEVERD_BUILD_PLUGINS` | `OFF` | Пример плагинов |
| `BUILD_TESTING` | `OFF` | Юнит-тесты |
| `NEVERD_ENABLE_SEMANTIC_TESTS` | `ON` | Группа семантических тестов с зависимостью от Unicorn (при `BUILD_TESTING=ON`) |

</details>

<!-- i18n-section: desktop-workbench -->

## Настольная рабочая среда

Необязательная [настольная среда (английский)](../gui.md) повторяет компоновку и сочетания клавиш классического интерактивного дизассемблера: представления дизассемблирования, графа, псевдокода, IR, шестнадцатеричных данных и списков, тема в стиле Visual Studio Code, все 11 языков интерфейса и базы данных проекта `.nddb`. Анализ выполняется в отдельном процессе без Qt; сборки только с CLI остаются независимыми. Поддерживаемые сценарии и необходимые до выпуска проверки платформ перечислены в [протоколе квалификации (английский)](../gui-qualification.md).

<!-- i18n-section: cli -->

## CLI

```text
neverd <command> [options] <binary>
```

<!-- i18n-section: pipeline -->

### Конвейер

| Команда | Вывод | Описание |
|---------|-------|----------|
| `lift` | `.ll` | Подъём в LLVM IR |
| `decompile` | `.c` / `.sol` / `.rs` | C, EVM Solidity или SBF Rust через `--language` |
| `decompile --check-all` | счётчики | C по умолчанию для каждой загруженной функции; тело освобождается после проверки |
| `decompile -llvm` | `.c` | Через LLVM IR + оптимизатор |
| `decompile --devirtualize` | `.c` + необязательный JSON | Экспериментальное восстановление интерпретаторов x64; нужен `--func`; [контракт и примеры](interpreter-recovery.md) |
| `java` | Java / IR JVM / байт-код / JSON | [Файлы классов и мультиверсионные JAR](../jvm-recovery.md) |
| `python` | `.py` / JSON / нативные компоненты | [Восстановление артефактов CPython и PyInstaller](../python-recovery.md) |
| `lua` | `.lua` / `.luau` / JSON | [Восстановление исходного кода Lua, LuaJIT и Luau](../lua-recovery.md) |
| `mobile` | `.java` / `.c` / `.m` / `.swift` + JSON | Экспериментально: [Android](android.md), [iOS](ios.md) |
| `patch` | бинарник | Перезапись машинного кода |

```bash
neverd decompile program --func vm_entry --devirtualize --vm-control=r10 \
  --recovery-report recovery.json -o recovered.c
neverd patch -hello -o patched binary
neverd patch --from-ir repl.ll -o patched binary
neverd patch --from-source repl.c --entry replacement --func 0x401000 -o patched binary
neverd patch --mode inplace -o patched binary
neverd patch --subst --flatten --mba -o patched binary
```

Для патчей исходного кода можно выбрать Clang, обычный режим NeverC или GCC согласно [проверенным профилям source/object](../source-patching.md). Нативные объектные файлы сохраняют машинный код компилятора; совместимость компилятора и среды выполнения, а также распространение исключений проверяются для каждого профиля.

Если 32-битный ARM-бинарник не содержит метаданных режима ARM/Thumb функции, задайте режим входа перед декомпиляцией:

```bash
neverd decompile --arm-function-mode=0xADDRESS:thumb -o output.c binary
```

Повторите параметр для других неоднозначных входов, при необходимости используя `:arm`. Указания, противоречащие проверенным метаданным, приводят к отказу загрузки; допустимые указания действуют только на точный вход. C API предоставляет такую же настройку до загрузки через `neverd_session_set_arm_function_mode()`.

<details>
<summary><strong>Команды анализа</strong></summary>

<br>

| Команда | Назначение |
|---------|------------|
| `info` / `dashboard` / `headers` | Метаданные и обзор |
| `funcs` | Найденные функции |
| `disasm` | Дизассемблирует функцию по имени или адресу с помощью `--func`. Параметр `--instruction` с шестнадцатеричным адресом показывает восстановленный LowIR инструкции. |
| `sym-explore` | Ограниченное исследование путей нативного LowIR (`--func`; вывод JSON) |
| `scan --gguf` | [Анализ локальных моделей, сравнение тензоров и проверка отдельно пересобранного файла GGUF](../model-scan.md) |
| `scan` | [Проверка времени жизни и инициализации объектов, границ и строк формата (JSON)](../memory-safety-scan.md) |
| `hex` | Hex dump по адресу |
| `cfg` / `callgraph` | CFG / граф вызовов (JSON; опционально DOT/SVG) |
| `xrefs` | Перекрёстные ссылки |
| `switches` | Таблицы переходов switch из анализа всей программы |
| `strings` / `search` | Строки / поиск байт или текста |
| `imports` / `exports` / `symbols` / `relocs` | Таблицы |
| `segments` / `sections` / `entrypoints` | Раскладка |
| `diff` | Сравнение двух бинарников (`-a` / `-b`) |
| `sigs` | Сигнатуры (`--auto`) |
| `rename` / `annotate` / `bookmarks` | Разметка сессии |
| `export` | Экспорт результатов |
| `plugins` | Список или запуск плагинов |

Большинство команд анализа принимают `--json`.

</details>

<!-- i18n-section: sdk-and-plugins -->

## SDK и плагины

Интеграторы используют **чистый C API** из `libneverd`:

| Заголовок | Роль |
|-----------|------|
| `NeverDCAPI.h` | Сессия, подъём, декомпиляция, patch, IR / CFG, аннотации |
| `NeverDPlugin.h` | ABI плагинов как динамических библиотек |

```c
neverd_session_t s = neverd_session_create();
neverd_session_load(s, "binary.exe");
neverd_session_analyze(s);

const char *c = neverd_decompile(s, 0x401000);
neverd_free_string(c);
neverd_session_destroy(s);
```

Для EVM `neverd_decompile_all_ex(..., NEVERD_OUTPUT_SOLIDITY, ...)` явно выбирает
Solidity; `neverd_decompile_all` по-прежнему выводит C. См.
[примеры API C для EVM](evm.md#c-api).

Нативные разделяемые библиотеки и файлы Python `.py` используют один жизненный
цикл плагинов. Нативный пример собирается с `-DNEVERD_BUILD_PLUGINS=ON`;
[руководство по нативным плагинам](plugins.md) описывает чистый дескриптор
C, callbacks, сборку и линковку, обнаружение, работу CLI и ограничения ABI.
Поддержка Python включена по умолчанию и полностью удаляется параметром
`-DNEVERD_ENABLE_PYTHON_PLUGINS=OFF`; typed SDK и package workflow описаны в
[руководстве по плагинам Python](python-plugins.md). Оба вида используют
`<neverd-dir>/plugins`, `~/.neverd/plugins` и `$NEVERD_PLUGIN_PATH`.

<!-- i18n-section: dependencies -->

## Зависимости

| Компонент | Роль | Источник |
|-----------|------|----------|
| **LLVM** (fork) | IR, оптимизация, codegen, диагностика | `third_party/llvm-project` или готовый |
| **Capstone** | Декодирование | `third_party/capstone` |

Сторонние компоненты сохраняют свои лицензии.

<!-- i18n-section: contributing -->

## Участие

Изменения интегрируются в ветку **`dev`**. Настройка окружения, инструкции Release/Debug, стиль, целевые тесты и требования к pull request описаны в [руководстве для участников](CONTRIBUTING.md). Руководства по [архитектуре](architecture.md) и [тестированию](testing.md) сопоставляют типовые изменения с соответствующим кодом и наборами проверок.

<!-- i18n-section: license -->

## Лицензия

[GNU AGPL только версии 3](../../LICENSE). При распространении охватываемого кода NeverD или его адаптаций сохраняйте уведомления об авторских правах, лицензии и отсутствии гарантий, включая атрибуцию проекта и источник из [NOTICE](../../NOTICE). Это относится и к повторному использованию с помощью ИИ/LLM, и к преобразованиям кода на базе LLVM.

Требования, область применения и примеры приведены в разделе [Атрибуция и цитирование](ATTRIBUTION.md). Для прослеживаемости рекомендуем указывать исходный файл и точную версию или коммит. [CITATION.cff](../../CITATION.cff) содержит метаданные цитирования ПО; цитирование само по себе не заменяет соблюдение лицензии.

Компоненты LLVM сохраняют лицензию Apache-2.0 WITH LLVM-exception. Capstone сохраняет свою лицензию.
