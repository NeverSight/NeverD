**Языки**: [English](../object-inspector.md) | [简体中文](../zh-CN/object-inspector.md) | [繁體中文](../zh-TW/object-inspector.md) | [日本語](../ja/object-inspector.md) | [한국어](../ko/object-inspector.md) | [Français](../fr/object-inspector.md) | [Deutsch](../de/object-inspector.md) | [Español](../es/object-inspector.md) | [Italiano](../it/object-inspector.md) | [Русский](object-inspector.md) | [العربية](../ar/object-inspector.md)

[← Оглавление документации](README.md)

# Инспектор объектов

> Здесь описаны проверка и контролируемое редактирование. Полная матрица профилей, спецификации и подробные результаты измерений приведены в [руководстве на английском](../object-inspector.md).

Инспектор объектов читает сохранённую структуру локального артефакта до начала анализа программы. CLI, C API версии 1 и рабочая среда Qt используют общие запросы, идентификаторы полей, координаты, диагностику и планы правок. (`neverd_object_inspector_json_v1`)

## Проверка артефакта

```sh
neverd objdump program.exe --headers --sections --table=directories
neverd objdump universal --slice=1 --table=load_commands --json
neverd objdump library.a --member=0 --headers --json
neverd objdump program.elf --symbols --filter=entry --limit=50 --offset=0 --json
neverd objdump image.bin --raw-arch=x86_64 --raw-map=0x10000:0:0x1000 --segments
neverd objdump contract.json --input-kind=evm --profile=compiler-json --table=regions
neverd objdump weights.gguf --table=tensors --limit=20 --json
neverd objdump --capabilities
```

В сводке перечислены доступные таблицы. `--section` и `--segment` сужают выбор структур, `--range=KIND:START:SIZE` сопоставляет диапазоны хранения и цели, а `--bytes=START:SIZE` читает заданный физический диапазон. JSON сохраняет полную точность координат в шестнадцатеричных строках.

В рабочей среде выберите **Файл → Исследовать объектный файл…** или **Вид → Открыть подокна → Инспектор объектов**. Отфильтруйте таблицы, введите фильтр полей и нажмите Enter либо выберите заголовок столбца для сортировки. При совпадении имён без учёта регистра или равенстве числовых значений строки упорядочиваются по идентификаторам полей в лексикографическом порядке по возрастанию, даже если основная сортировка идёт по убыванию. **Байты поля (hex)** показывает представление поля, **Целевые байты (hex)** — данные файла, на которые оно ссылается. Для окна **Дизассемблированный код** требуется однозначное положение инструкции в загруженном файле.

| Положение | Значение |
| --- | --- |
| Файл | Физические байты входных данных или указанного отдельно хранимого элемента |
| Срез, элемент | Смещение относительно выбранного элемента в контейнере |
| Декодировано | Смещение в декодированном элементе или представлении исходных данных |
| RVA, VA, VM | Адрес относительно PE, виртуальный или профильный виртуальный адрес |
| PC | Координата инструкции в выбранной области байткода |

Обнуляемый диапазон ELF имеет виртуальное положение. Запись каталога сертификатов PE и сам сертификат занимают отдельные диапазоны файла. Сжатый элемент имеет физический диапазон хранения, а его поля — смещения в декодированных данных. Одинаковое относительное смещение в двух срезах Mach-O соответствует разным положениям в файле.

## Планы правок и экспорт

```sh
neverd objedit sample.o --new-plan > changes.json
neverd objedit sample.o --plan changes.json
neverd objedit sample.o --plan changes.json --apply -o sample.edited.o
neverd objdump library.a --member=0 --extract -o member.o --json
```

План версии 1 связан с SHA-256 оригинала и профилем, а также с выбранным срезом, контрактом EVM и хардфорком, если они применимы. Операция над полем фиксированной ширины содержит стабильный `field` и шестнадцатеричные `old_bytes` и `new_bytes`. Операция `mapped_bytes` задаёт `va` и проходит проверки отображения и релокаций существующего слоя байтовых правок.

В Qt подготовьте допустимое поле. Отмена и повтор меняют подготовленные операции. Для импортированного плана обновите предварительный просмотр и экспортируйте в новый путь. Программа повторно читает временный результат и сохраняет оригинал. `changes` перечисляет точные различия, включая пересчитанную ненулевую контрольную сумму PE. Пустой план с сохранением байтов полностью копирует заполнение и данные в конце файла.

Структурные правки действуют для квалифицированных метаданных неподписанных PE и Mach-O, удаляемой компоновщиком секции метаданных COFF и невыделенной заметки ELF. Экспорт заметки SBF v0 сверяет прежний образ VM, точку входа, функции и релокации. Ограниченные локальные аннотации EVM сохраняют байткод создания и выполнения, а также состояние криптографической фиксации.

Для отдельного GGUF явно укажите `gguf_reconstruction` и выберите `keep`, `remove` или `replace`. Отчёт о компоновке показывает старые и новые смещения, заполнение и диапазоны без ссылок. Экспорт проверяет метаданные тензоров и хеши их полезной нагрузки. Обычный список тензоров читает метаданные. JavaScript использует существующую автономную проверку переписывания и экспортирует в новый каталог.

## Возможности и ограничения

`neverd objdump --capabilities` показывает поддержку проверки, извлечения, предварительного просмотра и записи по семейству входных данных, контейнеру, профилю, архитектуре и виду файла. Структурные правки ограничены профилем. Подписанные нативные артефакты, разделённые GGUF и SBF v1–v4 остаются доступными только для чтения при структурных правках.

Для необработанных данных требуется явное отображение. В архиве выбирается однозначный встроенный элемент, а thin-архив показывает внешние ссылки. Можно проверить DEX из APK и выбранный Mach-O из `.app` или поддерживаемого IPA. Для упакованного Web требуется точный профиль производителя и новый каталог для поддерживаемого экспорта. Таблицы раскрутки стека и отладки, автономный экспорт кэша dyld, внешние контейнеры прошивок и перекомпоновка нативных секций отмечены отдельными строками.

[Матрица возможностей выпуска](../object-inspector.md#release-matrix-v1).

<a id="qualification"></a>

## Проверка выпуска

Проверка Release использует настоящий рабочий процесс Qt и охватывает координаты, транзакционный экспорт и регрессии загрузчиков. На macOS ARM64 прошли 125 тестов. Восемнадцать планов выполнены в Qt и CLI в обоих направлениях с повторным чтением независимыми средствами. Нативные проверки Windows, Linux и macOS на Intel ещё предстоят.

```sh
python3 scripts/build.py build-release --config Release --parallel 4 \
  --target NeverDObjectInspectorTests neverd-qt-object-inspector-tests \
  neverd-qt-model-scan-tests NeverDBytePatchTests NeverDNativeBufferTests \
  NeverDPEHeaderMappingTests NeverDSBFLoaderTests
ctest --test-dir build-release -C Release --no-tests=error --output-on-failure \
  -L '^(NeverDObjectInspectorTests|ObjectInspector|NeverDBytePatchTests|NeverDNativeBufferTests|NeverDPEHeaderMappingTests|NeverDSBFLoaderTests|Model)$'
```

## Измерение времени отклика

Фиксированный набор состоит из PE, ELF и Mach-O по 24 000 символов. Qt в закадровом режиме через реальный рабочий процесс измеряет первую таблицу, установившуюся задержку фильтра и пиковый RSS. Следующие команды воспроизводят замер. Хеши входных файлов и исторические результаты приведены в английской базовой линии. [Базовые показатели времени отклика](../object-inspector.md#responsiveness-baseline).

```sh
python3 tools/neverd-qt/benchmarks/object_inspector_bench.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-qt-object-inspector-tests \
  --linker-directory /path/to/lld/bin \
  --corpus build-release/object-inspector-corpus \
  --output build-release/object-inspector-benchmark.json --revision "$(git rev-parse HEAD)"
python3 tools/neverd/tests/object_inspector_reference_test.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-qt-object-inspector-tests \
  --llvm-directory /path/to/llvm/bin --corpus build-release/object-inspector-corpus
```
