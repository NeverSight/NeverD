**Языки**: [English](../architecture.md) | [简体中文](../zh-CN/architecture.md) | [繁體中文](../zh-TW/architecture.md) | [日本語](../ja/architecture.md) | [한국어](../ko/architecture.md) | [Français](../fr/architecture.md) | [Deutsch](../de/architecture.md) | [Español](../es/architecture.md) | [Italiano](../it/architecture.md) | [Русский](architecture.md) | [العربية](../ar/architecture.md)

<!-- i18n-source: b0646283fb8311a92b0e0576fed8b9a0c6f648d09c5b99a4ecefebed510ef11f -->

[← Индекс документации](README.md)

# Архитектура NeverD

Это руководство описывает код, которым владеет NeverD: как бинарный файл проходит через движок, какой компонент отвечает за каждое решение и где вносить правку. LLVM, Capstone и Unicorn сохраняют собственную архитектуру. Подробные контракты отдельных инструкций, форматов и бэкендов приведены в [подробностях архитектуры](architecture-details.md).

<a id="contents"></a>
<!-- i18n-section: contents -->
## Содержание

- [Граница системы](#system-boundary)
- [Представления IR и маршруты](#ir-representations-and-routes)
- [Карта компонентов](#component-map)
- [Контракт строгого лифтинга](#strict-lifting-contract)
- [Владение форматом и ISA](#format-and-isa-ownership)
- [Глубина поддержки и тестов](#support-and-test-depth)
- [Где править](#where-to-edit)
- [Раскладка каталогов](#directory-layout)
- [Замена исходников и объектов](#source-and-object-replacement)
- [Исполнение CPU](#cpu-execution)

<a id="system-boundary"></a>
<!-- i18n-section: system-boundary -->
## Граница системы

```mermaid
flowchart LR
  CLI["tools/neverd CLI"] --> CAPI["libneverd C API"]
  SDKUser["SDK user or plugin"] --> CAPI
  CAPI --> Session["sdk::Session"]
  Session --> Loader["format loader"]
  Loader --> Image["BinaryImage"]
  Image --> Pipeline["Pipeline"]
  Pipeline --> Low["LowIR"]
  Low --> Med["MedIR"]
  Med --> High["HighIR"]
  High --> HighC["structured C"]
  Med --> LLVM["LLVM IR"]
  LLVM --> LLVMOut["LLVM IR or LLVM-derived C"]
  LLVM --> Codegen["target codegen"]
  Codegen --> Rewriter["PE / ELF / Mach-O rewriter"]
  Rewriter --> Patched["patched binary"]
```

Каждый клиент обращается к движку через публичный C API в `include/neverd/sdk/NeverDCAPI.h`. CLI в `tools/neverd` разбирает команды и создаёт `neverd_session_t`. Состояние движка хранится в `lib/sdk/capi/SessionImpl.h`. `neverd_session_load` выбирает загрузчик и строит `BinaryImage`, а операции IR по запросу запускают `lib/pipeline/Pipeline.cpp`. Исполняемый файл `neverd` компонуется с `neverd_shared`, который оставляет архивы компонентов и их зависимости LLVM и Capstone внутренними.

Настольное рабочее место Qt отправляет запись проекта и просмотр одному `neverd-worker`, а чтение исходников, IR и графов выполняет не более чем в двух одноразовых worker только для чтения. Все worker используют один и тот же C API, поэтому это разделение не добавляет отдельной семантики движка. См. [настольное рабочее место](gui.md).

Политика времени сборки задаётся на границе исполняемого файла:

- `cmake/NeverDMimalloc.cmake` выбирает аллокатор процесса. `libneverd`, плагины и архивы компонентов используют аллокатор хоста, а приложения, встраивающие SDK, сохраняют свой.
- `cmake/NeverDPerformance.cmake` владеет поставщиками ускорения. Компоненты пользуются общим планировщиком oneTBB через `neverd_task_scheduler`.
- `cmake/NeverDForks.cmake` перед каждой сборкой разрешает ветки зависимостей NeverSight через `scripts/build.py` и фиксирует один снимок исходников для компиляции.

<a id="ir-representations-and-routes"></a>
<!-- i18n-section: ir-representations-and-routes -->
## Представления IR и маршруты

| Этап | Назначение | Владелец |
|-------|---------|-------|
| **LowIR** | Архитектурно нейтральные операции `NdOp`, базовые блоки, CFG и таблицы переходов | `lib/ir/low` |
| **MedIR** | Типы, соглашения о вызовах, модель памяти и стека, флаги и поток данных, подобный SSA | `lib/ir/med` |
| **HighIR** | Структурированные выражения и поток управления для читаемого C | `lib/ir/high` |
| **LLVM IR** | Оптимизация, C на основе LLVM, генерация кода и перезапись бинарных файлов | `lib/backend/llvm` |

Маршрут `LowIR -> MedIR` общий. Дальше путь зависит от команды:

- Декомпиляция по умолчанию идёт по `MedIR -> HighIR -> C`; C печатает `lib/backend/c/HighC`.
- `lift`, `decompile --llvm` и `patch` используют `MedIR -> LLVM IR` и пропускают HighIR. `lib/backend/c/LLVMC` печатает C из LLVM IR.
- `neverd fast-decompile` — отдельный маршрут в `lib/fast`. Он повторно использует загрузчик, декодер и лифтеры, но не строит MedIR и HighIR. Его вывод предназначен только для чтения.
- Экспериментальный этап [восстановления исходников интерпретатора](interpreter-recovery.md) специализирует строго поднятый LowIR до MedIR. Его свидетельства остаются отдельными от нативных инструкций и сертификатов патча.

`PipelineOptions::allowsAnalysisRecovery` отделяет восстановление для отображения от бинарного вывода. Маршруты отображения могут сохранять пробные тела, которые LowIR, MedIR и HighIR помечают `AnalysisOnly`. Патч, подъём в LLVM и специализация интерпретатора остаются строгими, поэтому успешное отображение не делает функцию пригодной для патча или нативной обработки исключений.

<a id="component-map"></a>
<!-- i18n-section: component-map -->
## Карта компонентов

Каждый компонент — статический архив, создаваемый `add_neverd_component_library`. Публичные заголовки повторяют эти каталоги в `include/neverd`.

<a id="core-pipeline"></a>
<!-- i18n-section: core-pipeline -->
### Основной конвейер

| Каталог | Ответственность |
|-----------|----------------|
| `lib/loader` | Определение формата, загрузка PE/COFF, ELF и Mach-O, `BinaryImage` и обнаружение функций |
| `lib/decode` | Декодирование Capstone и нативное декодирование, диспетчеризация к лифтерам |
| `lib/lift` | Написанная вручную семантика инструкций для каждой ISA |
| `lib/ir` | Общие типы, LowIR, MedIR, HighIR и интринсики |
| `lib/pipeline` | Обнаружение функций и оркестрация каждого маршрута IR |
| `lib/backend/c` | Печать HighC и LLVMC, а также написания C++, Rust и Go |
| `lib/backend/llvm` | Понижение MedIR в LLVM |
| `lib/backend/codegen` | Генерация кода, патч PE/ELF/Mach-O и перезапись на месте |
| `lib/pass` | Преобразования, упрощение и обфускация LLVM IR |
| `lib/fast` | Модель значений и печать быстрой декомпиляции |
| `lib/sdk` | Публичный C ABI, сессии, запросы, сохранение и плагины; собирает движок в `libneverd` |
| `lib/support` | Общие вспомогательные функции и SHA-256 |

<a id="types-symbols-and-libraries"></a>
<!-- i18n-section: types-symbols-and-libraries -->
### Типы, символы и библиотеки

| Каталог | Ответственность |
|-----------|----------------|
| `lib/debug` | Отладочная информация DWARF, PDB и карт компоновщика |
| `lib/types` | Локальная библиотека типов, импорт типов PDB и отрисовка типов |
| `lib/sigs` | Разбор сигнатур, базы данных и сопоставление |
| `lib/libc` | Модели вызовов процедур библиотеки C |

<a id="analysis-and-proofs"></a>
<!-- i18n-section: analysis-and-proofs -->
### Анализ и доказательства

| Каталог | Ответственность |
|-----------|----------------|
| `lib/analysis/core` | Общий анализ, конечные домены и оркестрация доказательств |
| `lib/analysis/llvm` | Импорт LLVM, скалярная эквивалентность и восстановление циклов |
| `lib/analysis/arch` | Адаптеры восстановления, зависящие от ISA; нативное восстановление интерпретатора реализовано только для x64 |
| `lib/analysis/bytecode` | Проверка и понижение внешнего байткода, включая JVM, Lua и Python |
| `lib/symbolic` | Символьное исполнение, ограниченный обход путей и упрощение MBA |
| `lib/solver` | Кодирование битовых векторов и решение SAT, включая необязательный бэкенд Z3 |
| `lib/concolic` | Инверсии ветвей в concolic-исполнении с повторным прогоном |
| `lib/safety` | Аудит времени жизни кучи и поиск переполнения копирования |
| `lib/diff` | Структурное сравнение бинарных файлов |

Неубедительный результат решателя не разрешает перезапись. См. [движки доказательств битовых векторов](solver.md).

<a id="execution-and-other-inputs"></a>
<!-- i18n-section: execution-and-other-inputs -->
### Исполнение и прочие входы

| Каталог | Ответственность |
|-----------|----------------|
| `lib/emulation` | Необязательное исполнение CPU и модели гостевой ОС |
| `lib/translate` | Экспериментальный перевод x86-64 в AArch64 |
| `lib/modules` | Модули среды выполнения, объявленные вызывающим |
| `lib/unpack` | Восстановление упакованных исполняемых файлов |
| `lib/patch` | Интерактивные байтовые патчи, сборка и экспорт |
| `lib/evm` | Анализ и генерация EVM |
| `lib/sbf` | Анализ и генерация Solana SBF |
| `lib/dalvik` | Общее декодирование DEX и ограниченное исполнение |
| `lib/model` | Автономная проверка моделей |
| `lib/web` | Автономный анализ веб-артефактов |
| `lib/plugin` | Хост процессных плагинов |
| `lib/tools` | Вызовы инструментов над хостом плагинов |

<a id="strict-lifting-contract"></a>
<!-- i18n-section: strict-lifting-contract -->
## Контракт строгого лифтинга

Декодеры и лифтеры начинают работу в строгом режиме. Если инструкция декодируется, но лифтера нет, лифтер выбрасывает `UnliftedInstruction` с её адресом, мнемоникой и операндами. Такую инструкцию нельзя пропускать, угадывать или заменять на `NOP`; исключение нельзя перехватывать только ради продолжения. Недопустимые кодировки не проходят декодирование даже при выключенном строгом лифтинге.

Для просмотра `decompile --func` и рабочее место сохраняют частичное представление C вокруг отказанной инструкции и отмечают её адрес. Неизвестная длина останавливает только этот путь. Это представление нельзя перекомпилировать, а `--check-all`, вывод всей единицы и нативный подъём по-прежнему сообщают об отказе.

Допуск функции требует свидетельств декодированных инструкций и потока управления. Отсутствие метаданных unwind не исключает точку входа, а допуск кода не даёт права переписывать исключения.

Чтобы исправить отказ:

1. Воспроизведите его наименьшей фикстурой для этой архитектуры.
2. Добавьте семантику в `lib/lift/<ISA>`.
3. Проверьте форму LowIR в `unittests/lift`.
4. Добавьте круговой прогон Unicorn в `unittests/semantic`, если у инструкции есть наблюдаемое поведение.

<a id="format-and-isa-ownership"></a>
<!-- i18n-section: format-and-isa-ownership -->
## Владение форматом и ISA

Загрузка и перезапись живут отдельно:

| Формат | Загрузка и входные релокации | Патч и выходные релокации |
|--------|-------------------------------|---------------------------------|
| PE/COFF | `lib/loader/COFF` | `lib/backend/codegen/COFF` |
| ELF | `lib/loader/ELF` | `lib/backend/codegen/ELF` |
| Mach-O | `lib/loader/MachO` | `lib/backend/codegen/MachO` |

Лифтеры лежат в `lib/lift/<ISA>` для X86, AArch64, ARM, MIPS, RISCV и PowerPC, с объявлениями в `include/neverd/lift`. Генерация LLVM, зависящая от цели, находится в `lib/backend/llvm/<ISA>`, а генерация кода — в `lib/backend/codegen/<ISA>`.

Новые правила общих проходов, зависящие от цели, кладите в таблицы по целям, а не во встроенные проверки архитектуры:

- Факты ISA — признаки `TargetRegInfo` в `lib/ir/<ISA>/TargetRegInfo<ISA>.cpp`.
- Правила соглашений о вызовах — записи `CallArgumentConvention` в `lib/ir/med/abi/<ISA>/MedCallConvention<Name>.cpp`, зарегистрированные в `MedCallConvention.cpp`.
- Функции, которые никогда не возвращаются, перечислены по среде выполнения в `include/neverd/libc`.

У других целей свои руководства: [Анализ MIPS](mips.md), [Анализ ELF для RISC-V и PowerPC](riscv-powerpc.md), [Декомпиляция EVM](evm.md) и [Декомпиляция Solana SBF](sbf.md). Контракты Motorola 68000, AVR и 16-разрядного NE, а также остальные правила инструкций приведены в [подробностях архитектуры](architecture-details.md).

<a id="support-and-test-depth"></a>
<!-- i18n-section: support-and-test-depth -->
## Глубина поддержки и тестов

Каждая ячейка матрицы поддержки в README реализована, но ни одна ячейка не имеет исчерпывающего покрытия каждого кода операции, краевого случая ABI или цепочки инструментов. `unittests/semantic/probe/patchfull/PatchFullSubstRTTests.cpp` покрывает бэкенд перезаписи для всех 12 ячеек. Глубина интеграции различается:

| Формат | x86-64 | i386 | AArch64 | ARM32 |
|--------|--------|------|---------|-------|
| PE/COFF | Скомпонованная фикстура | Сетка бэкенда | Скомпонованная фикстура | Скомпонованная фикстура Thumb |
| ELF | Скомпонованная фикстура + круговой прогон | Конвейер объекта + круговой прогон | Скомпонованная фикстура + круговой прогон | Скомпонованная фикстура + круговой прогон |
| Mach-O | Скомпонованная фикстура\* | Конвейер объекта PIC/без PIC\* | Скомпонованная фикстура\* | Сетка бэкенда |

- **Скомпонованная фикстура**: скомпонованный исполняемый файл проходит через загрузчик, конвейер и патч.
- **Конвейер объекта**: перемещаемый объект проходит загрузку, каждый этап IR и декомпиляцию без компоновки и без запуска пропатченного бинарного файла.
- **Сетка бэкенда**: репрезентативный IR проходит через генератор кода перезаписи и сравнивается в Unicorn без загрузчика этого формата.
- `*`: фикстуры Mach-O требуют цепочку инструментов хоста для цели. Современный macOS не компонует исполняемые файлы i386, поэтому i386 использует thin-объекты.

Команды см. в [руководстве по тестированию](testing.md).

<a id="where-to-edit"></a>
<!-- i18n-section: where-to-edit -->
## Где править

| Изменение | Начните здесь | Проверьте с помощью |
|--------|------------|-------------|
| Добавить или исправить инструкцию | `lib/lift/<ISA>`; публичный заголовок лифтера, если меняется диспетчеризация | `unittests/lift` и круговой прогон в `unittests/semantic` |
| Добавить `NdOp` | `include/neverd/ir/NdOps.h`, затем каждый потребитель операции | `NeverDLiftTests` и соответствующие случаи `NeverDSemanticTests` |
| Изменить CFG или обнаружение функций | `lib/ir/low`, `lib/loader/discovery`, `lib/pipeline/PipelineFuncDetect.cpp` | Тесты лифтинга CFG и таблиц переходов, узкие наборы преобразований |
| Добавить входную релокацию PE или правило unwind | `lib/loader/COFF` | `COFFARMFormatTests` или новая фикстура загрузчика |
| Добавить выходную релокацию PE или правило патча | `lib/backend/codegen/COFF` | `PatchFormatTests`, `RewriteCodegenRTTests` и сетка бэкенда PE |
| Изменить поведение ELF или Mach-O | `lib/loader/<Format>` или `lib/backend/codegen/<Format>` | Соответствующие тесты формата и сетка перезаписи |
| Изменить MedIR или восстановление ABI | `lib/ir/med` | Тесты лифтинга соглашений о вызовах и круговые прогоны между ISA |
| Изменить структурированный поток управления | `lib/ir/high` | `NeverDCFGLoopXformTests` и тесты структурированного C |
| Добавить преобразование LLVM | `lib/pass/ir` и `include/neverd/pass/ir` | Узкий набор преобразований, плюс `NeverDPatchFullTests`, если меняется вывод патча |
| Добавить операцию C API | `include/neverd/sdk/NeverDCAPI.h` и `lib/sdk/capi/NeverDCAPI*.cpp`; `SessionImpl.h` только для состояния | Тесты SDK и CLI; сохраните `neverd_last_error` и соглашения о выделении |
| Добавить команду CLI | `tools/neverd/NeverDCLIOptions.cpp`, `NeverDCLI.h`, `tools/neverd/cmd/NeverDCmd*.cpp` и диспетчеризацию в `neverd.cpp` | `unittests/semantic/common/CLIEndToEndTests.cpp` |
| Изменить анализ безопасности памяти | `lib/safety`, `include/neverd/safety`, `include/neverd/sdk/NeverDCAPISafety.h` | `NeverDSafetyTests` и `NeverDSafetyIntegrationTests` |
| Добавить семантическую регрессию | Узкий файл в `unittests/semantic`, зарегистрированный в `unittests/semantic/CMakeLists.txt` | Соберите его тестовый бинарный файл, затем запустите `ctest -R` |

Держите правки узкими. Не трогайте несвязанные загрузчики, лифтеры или бэкенды только ради единообразия.

<a id="directory-layout"></a>
<!-- i18n-section: directory-layout -->
## Раскладка каталогов

- Кладите реализацию, зависящую от архитектуры, в каталог компонента `X86/`, `ARM/` или `AArch64/`. `X86/` покрывает i386, x64 и x87. Общие диспетчеры и интерфейсы оставляйте на уровне компонента.
- C-рендерер держит архитектурные вспомогательные функции в `render/<architecture>/` и общие интерфейсы в `render/HighC/` и `render/LLVMC/`.
- Код исполнения, анализа и распаковки использует `arch/<target>/`.
- Группируйте код формата по ELF, COFF и Mach-O, включая принадлежащие формату кодировки и записи unwind.
- Кладите тесты, зависящие от архитектуры, в `x86/`, `x86_64/`, `x86_32/`, `arm32/` или `aarch64/`.

Перемещение файлов не меняет цели компонентов, экспортируемые символы и семантику инструкций.

<a id="source-and-object-replacement"></a>
<!-- i18n-section: source-and-object-replacement -->
## Замена исходников и объектов

`SourcePatchCompiler` владеет идентичностью компилятора и выбором артефактов. `validateSourcePatchTarget` допускает исходники и предоставленный IR, а `bindSourcePatch` проверяет подлинность отображений точек входа IR. `PatchObject` владеет нативными секциями, релокациями и диапазонами FDE. `COFFSourceImage` устанавливает вывод PE, произведённый компилятором. Оба пути публикуются через транзакцию `publishSourcePatch`. См. [патчи исходников и нативных объектов](source-patching.md) и, для SEH и раскрутки C++, [восстановление исключений Windows](windows-exception-reconstruction.md).

<a id="cpu-execution"></a>
<!-- i18n-section: cpu-execution -->
## Исполнение CPU

`lib/emulation` исполняет гостевой код независимо от гостевой ОС. Соберите его отдельно с `NEVERD_ENABLE_CPU_EMULATION` или с `NEVERD_ENABLE_DRIVER_EMULATION`, чтобы добавить среду драйвера Windows x64.

| Каталог | Ответственность |
|-----------|----------------|
| `core/` | Память, сбои, регистры и общие правила исполнения |
| `arch/` | Состояние x64 и ARM64, допуск инструкций и таблицы страниц |
| `backends/` | Unicorn, KVM (Linux), WHP (Windows) и HVF (macOS) |
| `abi/` | Гостевые соглашения о вызовах |
| `runtime/` | Сессии CPU и бюджеты нагрузки |
| `os/` | Модели Windows, Linux, Android и Darwin |

Для проверенных контрактов `auto` выбирает аппаратный бэкенд хоста, если ISA совпадает, и Unicorn в остальных случаях. Недоступное оборудование считается ошибкой, и исполнение не переключает бэкенд после наблюдаемого эффекта. У Linux ARM64 KVM и Windows ARM64 WHP всё ещё есть пробелы проверки.

См. [исполнение CPU](cpu-execution.md), [исполнение CPU и гостевые нагрузки](emulation.md), [эмуляцию гостевого процесса](process-emulation.md), [среды процессов macOS/iOS](darwin-emulation.md), [macOS HVF](macos-hvf.md) и [эмуляцию драйверов Windows](driver-emulation.md).
