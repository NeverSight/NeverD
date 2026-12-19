**Языки**: [English](../plugin-host.md) | [简体中文](../zh-CN/plugin-host.md) | [繁體中文](../zh-TW/plugin-host.md) | [日本語](../ja/plugin-host.md) | [한국어](../ko/plugin-host.md) | [Français](../fr/plugin-host.md) | [Deutsch](../de/plugin-host.md) | [Español](../es/plugin-host.md) | [Italiano](../it/plugin-host.md) | [Русский](plugin-host.md) | [العربية](../ar/plugin-host.md)

[← К оглавлению документации](README.md)

# Хост процессных плагинов NPH

> Эта страница кратко пересказывает [английское руководство](../plugin-host.md). Здесь сохранены границы, команды сборки и тестирования, расширение возможностей процесса, командная строка и текущие ограничения; правила владельцев и аренд, полная семантика служб и событий и перечень внутренних тестов остаются в английском руководстве.

NPH — это не зависящая от Qt среда выполнения владельцев и задач для внешних процессных плагинов. Интерфейсы C++ в `include/neverd/plugin` — внутренние интерфейсы хоста, а не стабильный двоичный ABI плагинов, а существующие нативные плагины и встроенные плагины Python для движка сохраняют свои нынешние загрузчики.

## Границы

| Цель | Ответственность | Зависимости |
| --- | --- | --- |
| `neverd_plugin_host` | Дерево владельцев, поэтапная активация, точные идентификаторы регистраций, аренды вызовов, задачи, каналы процессов и завершение дочерних процессов | C++20, Threads и API процессов ОС |
| `neverd_plugin_protocol` | Проверка манифеста и параметров, диспетчеризация действий, кадрирование, артефакты и квитанции | NPH, nlohmann JSON, криптография ОС (OpenSSL Crypto в Linux) |

Ни одна из двух библиотек не загружает движок анализа, Qt или LLVM. Семантика двоичных файлов и изменения проекта по-прежнему остаются за SDK и worker. Проверка протокола принимает текстовые, табличные и графовые представления, а также артефакты и кандидатов в секции анализа; она не устанавливает кандидата во входной образ.

Задачи фиксируют контекст проекта, параметры и конфигурацию при приёме. Общий резолвер последовательно применяет значения плагина по умолчанию, пользовательские настройки, профиль проекта и явные переопределения вызова, после чего проверяет полную действующую конфигурацию. Процессный провайдер обменивается ограниченными по размеру кадрами JSON в UTF-8 с префиксом длины, а дескрипторы артефактов привязывают относительные пути и дайджесты SHA-256 к каталогу вывода задачи.

## Сборка и проверка

Небольшая автономная сборка проверяет владельцев и задачи, не загружая движок:

```sh
cmake -S lib/plugin -B build-plugin-host -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-plugin-host --parallel 4
ctest --test-dir build-plugin-host --output-on-failure
```

Автономная сборка CLI не ищет Qt и не собирает движок анализа:

```sh
cmake -S tools/neverd-plugin-host -B build-nph -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-nph --parallel 4
ctest --test-dir build-nph --build-config Release --output-on-failure
```

## Службы и события

`Services` и `Events` — не зависящие от Qt реестры хоста, а `HostServices` приспосабливает контекст проекта и существующие операции запросов для вызывающих сторон GUI, CLI и Tools. У службы есть стабильный ID, точная положительная целая основная версия и политика согласованности: `none`, `project` или `revision`. Версии существуют одновременно, а разрешение никогда не переходит на другую основную версию. Встроенное сопоставление запросов — `analysis.<query-name>@1`, например `analysis.functions` и `analysis.disasm`, а `project.context@1` — явное чтение текущего состояния, которое работает даже без загруженного входного файла.

У событий есть ID и точная основная версия. Встроенные источники, все версии 1, — `project.context_changed`, `project.revision_changed`, `selection.changed`, `task.changed` и `plugin.installation_changed`. Для уведомлений нет гарантий сохранения, повторного воспроизведения и подтверждения доставки.

### Расширение возможностей процесса

Существующий манифест v1 принимает необязательные объявления `services` и `events`:

```json
{
  "services": [{"id": "project.context", "version": 1}],
  "events": [{"id": "task.changed", "version": 1}]
}
```

Они расширяют полный манифест, и каждая запись должна содержать ровно `id` и `version`. Объявления разрешают вызовы и подписки, но не права песочницы ОС. Провайдеры отправляют кадры `type:host` с ID задачи или запроса, операцией и объектной полезной нагрузкой, а ответы используют `type:host_reply`. Одна задача может удерживать не более 32 активных подписок на события.

| Операция | Полезная нагрузка | Полезная нагрузка успешного ответа |
| --- | --- | --- |
| `services.list` | `{}` | Дескрипторы `services` и объявленные версии в `missing` |
| `services.call` | Строка `registration`, значение `payload` | Полезная нагрузка результата службы |
| `events.list` | `{}` | Дескрипторы `events` и объявленные версии в `missing` |
| `events.subscribe` | Строка `registration` | Строка `subscription` |
| `events.unsubscribe` | Строка `subscription` | ID подписки и `active:false`; идемпотентно |

`Task` в Python предоставляет `services()`, `service(id, version=1, **payload)`, `events()`, `subscribe(id, version=1)`, `next_event()` и `unsubscribe(id)`. Автономный [пример Host Observer](../../pluginsdk/common/examples/host-observer/README.md) показывает обнаружение, чтение контекста, доставку событий и экспортированный отчёт.

## Командная строка

Подготовьте пример Workbench Explorer, затем выведите список его действий и запустите их:

```powershell
python pluginsdk/gui/examples/workbench-explorer/prepare.py E:/plugins/workbench-explorer
neverd-plugin-host list E:/plugins/workbench-explorer/plugin-developer.json
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json context
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json background
```

Стандартный вывод содержит одну запись JSON; прогресс, диагностика и путь к квитанции выводятся в stderr. Коды завершения: 0 — успех, 1 — задача провайдера завершилась ошибкой или по тайм-ауту, 2 — ошибка конфигурации или запуска, 130 — отмена. `--output` должен указывать на новый каталог; без него CLI создаёт каталог в `neverd-plugin-results`. Без worker и входного файла можно запускать только действия, для которых требуемый контекст — `none`. Тот же манифест работает и в GUI, причём схема команды, параметры и правила завершения одинаковы.

Каталогом установки можно управлять без интерфейса:

```powershell
neverd-plugin-host plugins E:/plugins/catalog.json import E:/plugins/workbench-explorer/plugin.json
neverd-plugin-host plugins E:/plugins/catalog.json list
neverd-plugin-host plugins E:/plugins/catalog.json explain workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json disable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json enable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json remove workbench-explorer
```

Чтение каталога не запускает провайдеров, неудачное включение сохраняет запрошенное намерение вместе с диагностикой, а удаление оставляет файлы провайдера. `neverd-plugin-host tools <plugin.json> <tools.json> --output <new-directory>` принимает операции resolve, call, inspect, cancel и release в формате JSON Lines (см. [Tools](tools-layer.md)); запись в проект требует `--allow-project-writes` и объявленных команд.

## Текущие ограничения

В этой серии реализованы хостинг внешних процессных плагинов и не зависящая от моделей библиотека Tools. Согласование нативных пакетов, регистрация проходов LowIR, MedIR и HighIR и постоянные провайдеры проекта остаются отдельной работой. Рабочая среда управляет манифестами процессов ([процессные плагины GUI](gui-plugins.md)) и пока не находит каталоги Tools.

NeverD Harness и `neverd-harness gateway --stdio` используют одну и ту же библиотеку Tools. В [центре инструментов](harness-tools.md) приложения `neverd-harness-gui` добавьте процессный плагин или сервер MCP с транспортом stdio и отдельно разрешите доступ для Harness и для внешних клиентов. Ни один из этих потребителей не сканирует проекты автоматически и не импортирует плагины из панели задач рабочей среды.
