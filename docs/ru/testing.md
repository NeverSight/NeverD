**Языки**: [English](../testing.md) | [简体中文](../zh-CN/testing.md) | [繁體中文](../zh-TW/testing.md) | [日本語](../ja/testing.md) | [한국어](../ko/testing.md) | [Français](../fr/testing.md) | [Deutsch](../de/testing.md) | [Español](../es/testing.md) | [Italiano](../it/testing.md) | [Русский](testing.md) | [العربية](../ar/testing.md)

<!-- i18n-source: 44928f21b9887eb593524e8fa85ff7d0c77dfff0a9845ae57e96400b7000283a -->

[← Указатель документации](README.md)

# Тестирование NeverD

Тесты NeverD проверяют три вещи: что представление имеет ожидаемую форму, что маршрут конвейера обрабатывает бинарную фикстуру и что сгенерированный код сохраняет наблюдаемое поведение. Начните с наименьшего набора, который покрывает ваше изменение, и используйте агрегирующие цели для рискованных изменений. Подробное покрытие каждого набора приведено в [подробностях тестирования](testing-details.md).

<a id="contents"></a>
<!-- i18n-section: contents -->
## Содержание

- [Настройка тестовой сборки](#configure-a-test-build)
- [Инкрементальный процесс CTest](#incremental-ctest-workflow)
- [Цели одного запуска](#one-shot-targets)
- [Какие тесты должны меняться вместе с кодом?](#which-tests-should-change-with-code)
- [Раскладка тестов](#test-layout)
- [Как производятся фикстуры](#how-fixtures-are-produced)
- [Узкие наборы](#focused-suites)
- [Проверка аллокатора](#allocator-validation)
- [Библиотеки ускорения](#acceleration-libraries)
- [Связь с CI](#ci-relationship)

<a id="configure-a-test-build"></a>
<!-- i18n-section: configure-a-test-build -->
## Настройка тестовой сборки

Тесты выключены, пока не включён `BUILD_TESTING`. Для полного набора используйте Release. Debug сохраняет утверждения, но слишком медленен для бенчмарков.

```bash
cmake -S . -B build-release -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON
python scripts/build.py build-release --parallel 4
```

`scripts/build.py` обновляет зависимости NeverSight при каждом запуске. Сохраняйте `neverd-dependency-inputs.json` и `neverd-build-receipt.json` вместе со свидетельствами тестов. Неудачное обновление не считается прохождением.

Фикстурам нужны эти инструменты в `PATH`:

- `clang` для кросс-компиляции, плюс `ld.lld` и `lld-link` для скомпонованных фикстур ELF и PE.
- `rustc` для тестов исходников SBF, а также `rustc` и `go` для тестов диалектов исходников.
- На Windows тесты лифтинга и контракта вызова загружают заголовки x86_64 Linux. Для автономной сборки задайте `NEVERD_TEST_LINUX_X64_SYSROOT`.
- На macOS задайте `SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"`, если отдельный Clang не находит `libSystem`.

Пропущенный тест — невыполненное покрытие. Прочитайте причину пропуска и не сообщайте о нём как о прохождении. Профили сборки см. в [CONTRIBUTING.md](CONTRIBUTING.md).

<a id="incremental-ctest-workflow"></a>
<!-- i18n-section: incremental-ctest-workflow -->
## Инкрементальный процесс CTest

Соберите исполняемый файл набора, затем запустите его метку:

```bash
# Lifter, loader, and format tests
cmake --build build-release --target NeverDLiftTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDLiftTests$' --output-on-failure --parallel 4

# Main semantic binary
cmake --build build-release --target NeverDSemanticTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDSemanticTests$' --output-on-failure --parallel 4

# A label-only focused transform binary
cmake --build build-release --target NeverDIndCallXformTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDIndCallXformTests$' --output-on-failure --parallel 4

# Every EVM case, after building the NeverDEVM*Tests targets
ctest --test-dir build-release --build-config Release \
  -R 'EVM' --output-on-failure --parallel 4
```

Чтобы запустить один случай, сначала перечислите имена, затем выберите его:

```bash
ctest --test-dir build-release --build-config Release -N \
  -L '^NeverDLiftTests$'
ctest --test-dir build-release --build-config Release \
  -R '^COFFARMPipeline\.ARM32ThumbLiftAndDecompile$' \
  --output-on-failure
```

| Опция | Назначение |
|--------|---------|
| `-N` | Перечислить случаи без запуска |
| `-L '<regex>'` | Выбрать по метке тестового бинарного файла |
| `-R '<regex>'` | Выбрать по имени случая |
| `--output-on-failure` | Показать вывод только для неудач |
| `--stop-on-failure` | Остановиться после первой неудачи |
| `--parallel 4` | Запустить до четырёх случаев одновременно |

CTest обнаруживает случаи с `DISCOVERY_MODE PRE_TEST`, поэтому бинарный файл должен существовать заранее. В повторно используемом дереве сборки устаревший исполняемый файл может зарегистрировать те же случаи. Проверьте `ctest --show-only=json-v1`, затем используйте `ctest -I` или запустите пересобранный бинарный файл напрямую. Тайм-ауты заданы в `cmake/AddNeverD.cmake`.

<a id="one-shot-targets"></a>
<!-- i18n-section: one-shot-targets -->
## Цели одного запуска

Эти цели собирают свои зависимости и запускают CTest, например `cmake --build build-release --target check-neverd`.

| Цель CMake | Выбор |
|--------------|-----------|
| `check-neverd` | Каждый зарегистрированный тест |
| `check-neverd-semantic` | `NeverDSemanticTests` |
| `check-neverd-sbf` | Каждая цель `NeverDSBF*Tests` |
| `check-neverd-mobile` | `NeverDMobileTests` |
| `check-neverd-patch-full` | `NeverDPatchFullTests` |
| `check-neverd-switch-xform` | `NeverDSwitchXformTests` |
| `check-neverd-cfgloop-xform` | `NeverDCFGLoopXformTests` |
| `check-neverd-twotable-xform` | `NeverDTwoTableXformTests` |

`check-neverd-semantic` исключает отдельные бинарные файлы преобразований и патча. У `NeverDIndCallXformTests` и `NeverDAvxUpperXformTests` нет сокращённой цели, поэтому выбирайте их по метке.

<a id="which-tests-should-change-with-code"></a>
<!-- i18n-section: which-tests-should-change-with-code -->
## Какие тесты должны меняться вместе с кодом?

| Изменение | Начните с | Затем рассмотрите |
|--------|------------|---------------|
| Лифтер или декодер | Именованный случай в `NeverDLiftTests` | Соответствующий семантический круговой прогон |
| CFG, обнаружение функций, таблицы переходов | Случаи CFG и switch в `NeverDLiftTests` | `NeverDSwitchXformTests`, `NeverDCFGLoopXformTests`, `NeverDTwoTableXformTests` |
| MedIR, ABI, флаги, типы, SSA | Случаи MedIR и соглашений о вызовах | Случаи `NeverDSemanticTests` между ISA |
| HighIR или структурированный C | `NeverDHighControlFlowTests` | `NeverDCFGLoopXformTests`, `NeverDCSourcePresentationTests` |
| Вывод LLVM-to-C | `NeverDLLVMCPhiTests` | `NeverDCSourcePresentationTests` |
| Загрузчик или входная релокация | Соответствующая фикстура формата в `unittests/lift` | Полный тест загрузки и декомпиляции для этого формата |
| Генерация кода перезаписи | `RewriteCodegenRTTests` | `NeverDPatchFullTests` |
| Преобразование LLVM, используемое патчем | Узкий бинарный файл преобразования | `NeverDPatchFullTests` |
| C API или CLI | `NeverDSessionCAPITests`, `unittests/semantic/common/CLIEndToEndTests.cpp`, `tools/neverd/tests/unified_cli_test.py` | Связанный набор конвейера или формата |
| EVM или SBF | Наименьшая владеющая цель `NeverDEVM*Tests` или `NeverDSBF*Tests` | Все цели этого семейства |
| Cell SPU | Случаи `SPUDecoder`, `SPUImage`, `SPUInstruction`, `SPUInstructionShape` и `FastSPU` | `NeverDELFIntegerTargetTests` и `NeverDFastDecompileTests` |
| Motorola 68000 | `NeverDELFIntegerTargetTests`, `NeverDMedStackAlignmentTests` и `FastM68K.*` | `NeverDObjectInspectorTests` и `NeverDSessionCAPITests` при изменении отображения плоского образа |
| Game Boy Advance | `NeverDGameBoyAdvanceTests` и случаи `GameBoyAdvancePipeline` в `NeverDLiftTests` | `NeverDObjectInspectorTests` при изменении проверки картриджа |
| Распознавание libc | `NeverDLibCTests` | Семантические случаи вызовов и ABI |
| Анализ безопасности памяти | `NeverDSafetyTests` | `NeverDSafetyIntegrationTests` |
| Исполнение процесса | `NeverDTestProcessTests` | Один затронутый случай на каждом поддерживаемом хосте |
| Офлайн-корпус функций | `scripts.tests.test_make_function_samples`, `scripts.tests.test_prepare_function_corpus`, `scripts.tests.test_export_function_views`, `scripts.tests.test_check_function_corpus`, `scripts.tests.test_fetch_open_function_sources`, `scripts.tests.test_make_open_function_samples`, `scripts.tests.test_function_corpus_source`, `scripts.tests.test_function_corpus_integer` | Конвейер [корпуса функций](../function-corpus.md) |

Тестируйте на самой низкой стабильной границе. Используйте тест формы LowIR, чтобы закрепить лифтер, и круговой прогон, когда две правдоподобные формы могут вести себя по-разному. Лучше короткая проверка, чем эталонный дамп всей функции.

<a id="test-layout"></a>
<!-- i18n-section: test-layout -->
## Раскладка тестов

`add_neverd_unittest` создаёт один исполняемый файл GoogleTest и даёт каждому случаю метку CTest, равную имени цели. Большинство каталогов в `unittests/` повторяют компонент в `lib/`.

| Исходник | Цель и метка CTest | Покрытие |
|--------|------------------------|----------|
| `unittests/lift` | `NeverDLiftTests` | Лифтеры, этапы IR, загрузчики, релокации, декомпиляция и патч |
| `unittests/semantic` | `NeverDSemanticTests` | Семантика инструкций, ABI, потока управления и выражений C |
| `unittests/semantic` | `NeverDPatchFullTests` | Эквивалентность перезаписи на четырёх ISA и трёх форматах |
| `unittests/semantic` | `NeverD*XformTests` | Небольшие зонды преобразований, которые быстро перекомпоновываются |
| `unittests/loader` | `NeverDRawISATests` | Определение набора инструкций по сырым байтам |
| `unittests/libc` | `NeverDLibCTests` | Известные имена libc и классификация |
| `unittests/safety` | `NeverDSafetyTests`, `NeverDSafetyIntegrationTests` | Аудит времени жизни кучи и поиск переполнения копирования |
| `unittests/evm` | `NeverDEVM*Tests` | Декодирование, анализ, семантика и бэкенды EVM |
| `unittests/sbf` | `NeverDSBF*Tests` | Загрузка, проверка, семантика и бэкенды SBF |
| `unittests/plugin` | `NeverDPluginTests`, `NeverDPythonPluginTests` | Нативные плагины и плагины Python |
| `unittests/corpus` | `NeverD*EHCorpusTests` | Метаданные исключений из реальных бинарных файлов |
| `unittests/TestProcessTests.cpp` | `NeverDTestProcessTests` | Дочерние процессы, экранирование, перенаправление и коды выхода |

[`unittests/CMakeLists.txt`](../../unittests/CMakeLists.txt) и `CMakeLists.txt` в каждом каталоге — источник истины для регистрации.

<a id="pinned-binary-corpus"></a>
<!-- i18n-section: pinned-binary-corpus -->
### Закреплённый корпус бинарных файлов

`unittests/corpus` — субмодуль бинарных файлов, собранных реальными цепочками инструментов; каждый закреплён дайджестом с минимальными ожиданиями восстановления. Включите его во время конфигурации:

```bash
cmake -S . -B build-corpus -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON \
  -DNEVERD_ENABLE_BINARY_CORPUS_TESTS=ON
cmake --build build-corpus --target check-neverd-corpus --parallel 4
```

У каждого семейства также есть своя цель, например `check-neverd-windows-eh-corpus`.

<a id="how-fixtures-are-produced"></a>
<!-- i18n-section: how-fixtures-are-produced -->
## Как производятся фикстуры

<a id="generated-and-checked-in-fixtures"></a>
<!-- i18n-section: generated-and-checked-in-fixtures -->
### Сгенерированные и закоммиченные фикстуры

`unittests/lift/CMakeLists.txt` кросс-компилирует фикстуры C и ассемблера во время сборки. Сборка `NeverDLiftTests` обновляет их через `lift-test-objects`. Задайте `NEVERD`, чтобы направить эти тесты на другой CLI для ручного эксперимента.

`unittests/safety/fixtures/binaries` хранит закоммиченные образы PE, ELF и Mach-O для x86-64 и AArch64. Конфигурация завершается ошибкой, если хотя бы один отсутствует. Перегенерируйте их командой `make -C unittests/safety/fixtures matrix`.

<a id="unicorn-differential-roundtrips"></a>
<!-- i18n-section: unicorn-differential-roundtrips -->
### Дифференциальные круговые прогоны Unicorn

1. Напишите небольшой случай C или ассемблера либо соберите LLVM IR.
2. Скомпилируйте его для цели с Clang или LLVM.
3. Запустите исходный машинный код в Unicorn и запишите результат.
4. Поднимите его с NeverD и скомпилируйте выданный LLVM IR обратно в машинный код.
5. Запустите новый код с тем же ABI, входами, раскладкой памяти и моделью CPU.
6. Сравните результаты.

Общий драйвер — [`SemanticRoundTripFixture.cpp`](../../unittests/semantic/SemanticRoundTripFixture.cpp). Задайте `NEVERD_SEMANTIC_HIGHC=1` или `NEVERD_SEMANTIC_LLVMC=1`, чтобы вместо этого тестировать декомпилированный C с этого маршрута. Сравнивайте неудачные случаи двух таких прогонов, чтобы оценить изменение. Детерминированная семантическая неудача должна провалить тест; пропуски оставляйте для отсутствующих внешних инструментов.

<a id="evm-and-sbf-differential-tests"></a>
<!-- i18n-section: evm-and-sbf-differential-tests -->
### Дифференциальные тесты EVM и SBF

Наборы EVM и SBF сравнивают сгенерированные бэкенды с независимым интерпретатором. После изменения любого семейства запустите все его цели. Для EVM также запустите живой аудит исходного проекта:

```bash
python3 scripts/audit_evm_opcode_metadata.py
python3 -m unittest -v scripts.tests.test_audit_evm_opcode_metadata
```

Случаи SBF, которым нужен официальный оракул или корпус, локально пропускаются, пока не заданы `NEVERD_SBPF_ORACLE` и `NEVERD_AGAVE_CONFORMANCE_ROOT`. См. [Декомпиляция EVM](evm.md) и [Декомпиляция Solana SBF](sbf.md).

<a id="focused-suites"></a>
<!-- i18n-section: focused-suites -->
## Узкие наборы

<a id="adversarial-elf"></a>
<!-- i18n-section: adversarial-elf -->
### Нестандартные входные данные ELF

Тесты в памяти сочетают 50 000 прямых переходов, повреждённую таблицу заголовков секций и разреженный сегмент размером 4 GiB. Проверяется не только завершение анализа, но и охват инструкций и возвращаемое значение.

Для `ET_EXEC` и `ET_DYN` анализ может использовать независимо проверенные отображения `PT_LOAD`. При этом выдаётся сообщение `elf.section_table_invalid`, а входные данные не меняются. Само по себе отсутствие таблицы не является ошибкой. `ELFLoader::validateBuffer` по-прежнему отклоняет повреждённую таблицу. Загрузчик по-прежнему проверяет набор команд и ABI целевой платформы.

Для восстановления нужен хотя бы один сегмент `PT_LOAD` с данными из файла. Оно не заменяет таблицу секций объекта `ET_REL` и не позволяет угадать число программных заголовков, записанное в заголовке нулевой секции (`PN_XNUM`). В тесте с сегментом на 4 ГиБ сохраняется весь виртуальный диапазон, но прочитать можно лишь начальную часть, присутствующую в файле.

```sh
python3 scripts/build.py build-release --target NeverDAdversarialELFTests NeverDSourceImageBytesTests --parallel 4
ctest --test-dir build-release -C Release -L '^NeverD(AdversarialELF|SourceImageBytes)Tests$' --no-tests=error --output-on-failure
```

<a id="fast-decompile-checks"></a>
<!-- i18n-section: fast-decompile-checks -->
### Проверки быстрой декомпиляции

`NeverDFastDecompileTests` запускает быстрый маршрут на небольших вручную собранных образах для каждой архитектуры. Считайте пропущенные функции отдельно: пропуск не является улучшением.

<a id="gui-function-lists-and-navigation"></a>
<!-- i18n-section: gui-function-lists-and-navigation -->
### Списки функций GUI и навигация

Тесты рабочего места покрывают постраничный вывод, отмену, повтор фильтра и навигацию. См. [настольное рабочее место](gui.md).

```sh
cmake --build build-gui --target neverd-qt-tests neverd-qt-query-tests
ctest --test-dir build-gui -R '^NeverDGui' --output-on-failure
```

<a id="structural-binary-comparison"></a>
<!-- i18n-section: structural-binary-comparison -->
### Структурное сравнение бинарных файлов

```sh
ctest --test-dir build -L 'NeverDBinaryDiff' --output-on-failure
```

Эти регрессии не устанавливают рейтинг производительности. См. [сравнение бинарных файлов](../binary-diff.md).

<a id="library-recognition"></a>
<!-- i18n-section: library-recognition -->
### Распознавание библиотек

```sh
cmake --build build-release --target NeverDLibraryRecognitionTests \
  NeverDSessionCAPITests NeverDSignatureTests --parallel 4
ctest --test-dir build-release \
  -L '^(NeverDLibraryRecognitionTests|NeverDSessionCAPITests|NeverDSignatureTests)$' \
  --output-on-failure
```

См. [распознавание библиотек](library-recognition.md).

<a id="mips-elf-analysis-and-source-roundtrips"></a>
<!-- i18n-section: mips-elf-analysis-and-source-roundtrips -->
### Анализ MIPS ELF и круговые прогоны исходников

```sh
python3 scripts/build.py build-mips --target NeverDMIPSTests NeverDMIPSIntegerTests NeverDMIPSFlowTests NeverDMIPSSDKTests NeverDMIPSPipelineTests NeverDMIPSObjectTests neverd --parallel 4
ctest --test-dir build-mips --build-config Release -L '^NeverDMIPS.*Tests$' --output-on-failure --parallel 4
```

Нативный круговой прогон `unittests/lift/mips/native-object-roundtrip.py` требует `qemu-user` и GNU binutils для MIPS на Linux. См. [анализ MIPS](mips.md).

<a id="source-and-native-object-replacement-tests"></a>
<!-- i18n-section: source-and-native-object-replacement-tests -->
### Тесты замены исходников и нативных объектов

`NeverDSourcePatchTests` покрывает C API, CLI, публикацию и исключения. `NeverDSourcePatchMatrixTests` покрывает четыре архитектуры и три формата, а `SourcePatchPE` проверяет строки unwind PE. Направьте `NEVERD_SOURCE_PATCH_TEST_CLANG_EXECUTABLE` на совместимый Clang. `NEVERD_TEST_REQUIRE_WINDOWS_RUNTIME=1` превращает отсутствующие входные данные среды Windows в неудачи. См. [патчи исходников и нативных объектов](source-patching.md).

```sh
cmake --build build-source --target NeverDSourcePatchTests \
  NeverDNativeExceptionRewriteContractTests NeverDCOFFExceptionPatchTests --parallel 4
ctest --test-dir build-source -L \
  '^(NeverDSourcePatchTests|NeverDNativeExceptionRewriteContractTests|NeverDCOFFExceptionPatchTests)$' \
  --output-on-failure --parallel 4
```

<a id="cpu-process-and-driver-checks"></a>
<!-- i18n-section: cpu-process-and-driver-checks -->
### Проверки CPU, процесса и драйвера

```bash
cmake -S . -B build-cpu -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON -DNEVERD_ENABLE_CPU_EMULATION=ON \
  -DNEVERD_ENABLE_DRIVER_EMULATION=OFF
cmake --build build-cpu --target NeverDCPUEmulationTests --parallel 4
ctest --test-dir build-cpu -L '^NeverDCPUEmulationTests$' --output-on-failure
```

`NeverDKvmCancellationTests` требует пригодный хост KVM x64. `NeverDThreadPointerTests` проверяет доступ к указателю потока на x64 и ARM64. Для драйверов сконфигурируйте с `NEVERD_ENABLE_DRIVER_EMULATION=ON`:

```bash
cmake --build build-release --target \
  NeverDDriverEmulationTests NeverDDriverEmulationPublicTests --parallel 4
ctest --test-dir build-release -L '^NeverDDriverEmulation' --output-on-failure
```

`DriverBackendParityTests.cpp` сравнивает каждый проверенный бэкенд с Unicorn. См. [исполнение CPU](../architecture.md#cpu-execution), [эмуляцию гостевого процесса](process-emulation.md) и [эмуляцию драйверов Windows](driver-emulation.md).

<a id="reproduce-checked-arm64-cpu-measurements"></a>
<!-- i18n-section: reproduce-checked-arm64-cpu-measurements -->
### Воспроизведение проверенных измерений CPU ARM64

```bash
cmake --build build-cpu --target neverd-cpu-bench --parallel 4
build-cpu/bin/neverd-cpu-bench --backend hvf --samples 7 --warmup 1
build-cpu/bin/neverd-cpu-bench --backend unicorn --samples 7 --warmup 1
```

Сохраните эталонный исполняемый файл перед пересборкой, затем сравните оба:

```bash
python3 scripts/benchmark_cpu.py \
  --baseline /path/to/before --baseline-label BEFORE_COMMIT \
  --candidate /path/to/after --candidate-label AFTER_COMMIT \
  --pairs 15 --output /path/to/new-comparison.json
```

Это микробенчмарки: они не измеряют полную пропускную способность ОС. См. [macOS HVF](macos-hvf.md).

<a id="runtime-module-resources-and-persistent-buffers"></a>
<!-- i18n-section: runtime-module-resources-and-persistent-buffers -->
### Ресурсы модулей среды выполнения и постоянные буферы

[Справочник модулей среды выполнения](../runtime-modules.md#verification) перечисляет наборы. Также проверьте указанную выше сборку только с CPU и сборку с отключённым исполнением, где `NeverDExecutionSDKDisabledTests` проверяет SDK.

<a id="android-class-inventory-performance"></a>
<!-- i18n-section: android-class-inventory-performance -->
### Производительность инвентаря классов Android

Запустите `check-neverd-mobile` перед измерением. Для каждого запуска используйте новый выходной каталог.

```sh
python3 -m unittest scripts.tests.test_benchmark_mobile_inventory -v
python3 scripts/benchmark_mobile_inventory.py \
  --output-dir /tmp/neverd-inventory-benchmark \
  --class-count 6000 --dex-count 3 --code-units 64 \
  --extra-string-bytes 8388608 --resource-bytes 16777216 \
  --repetitions 7 --neverd build-release/bin/neverd
```

<a id="allocator-validation"></a>
<!-- i18n-section: allocator-validation -->
## Проверка аллокатора

Тесты аллокатора можно запускать без LLVM:

```bash
cmake -S unittests/allocator -B build-allocator -G Ninja \
  -DCMAKE_BUILD_TYPE=Release
python scripts/build.py build-allocator
ctest --test-dir build-allocator --output-on-failure
```

В полной сборке `NeverDAllocatorTests` также проверяет выделения SDK:

```bash
python scripts/build.py build-release --target NeverDAllocatorTests
ctest --test-dir build-release/unittests/allocator --output-on-failure
```

Повторите автономный запуск с `-DNEVERD_ENABLE_MIMALLOC=OFF`, чтобы покрыть системный аллокатор. Чтобы сравнить производительность, соберите ту же ревизию с выключенной и включённой опцией, чередуйте запуски `neverd-bench` на одинаковых входах и подтвердите, что обе сборки дают одинаковые результаты.

<a id="acceleration-libraries"></a>
<!-- i18n-section: acceleration-libraries -->
## Библиотеки ускорения

```bash
cmake -S unittests/acceleration -B build-acceleration -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DNEVERD_TEST_EXPECT_ACCELERATION=ON
python scripts/build.py build-acceleration --parallel 4
ctest --test-dir build-acceleration --output-on-failure --no-tests=error
```

Повторите со всеми четырьмя опциями `NEVERD_ENABLE_{TBB,HIGHWAY,SIMDUTF,SIMDJSON}`, установленными в `OFF`, для эталона. Также проверьте `NEVERD_ENABLE_MIMALLOC=OFF`, Debug и ASan/UBSan на Unix. Планировщик oneTBB не поддерживает fork после первого использования и динамическую выгрузку SDK; таким хостам нужен `NEVERD_ENABLE_TBB=OFF`. Измеряйте с `neverd-acceleration-bench` или `neverd-sorted-search-bench` и сравнивайте весь вывод.

<a id="ci-relationship"></a>
<!-- i18n-section: ci-relationship -->
## Связь с CI

- `CI` собирает Release с тестами на Linux, macOS и Windows. Задание `Repository and script checks` запускается первым, а `Source provenance` — параллельно.
- `scripts/audit_ci_test_inventory.py` проверяет обнаруженные тесты, а `scripts/audit_ci_test_results.py` сопоставляет каждый выбранный тест с его результатом.
- `LLVM Style` запускает проверки документации. `EVM Upstream Audit` запускает аудит EVM. `Desktop GUI` владеет `tools/neverd-qt/`.
- Ни один отдельный шард CI не запускает каждый дорогой набор, поэтому локальный `check-neverd` со всеми кросс-инструментами — самый полный сигнал.
