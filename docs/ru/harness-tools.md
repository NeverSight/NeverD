**Языки**: [English](../harness-tools.md) | [简体中文](../zh-CN/harness-tools.md) | [繁體中文](../zh-TW/harness-tools.md) | [日本語](../ja/harness-tools.md) | [한국어](../ko/harness-tools.md) | [Français](../fr/harness-tools.md) | [Deutsch](../de/harness-tools.md) | [Español](../es/harness-tools.md) | [Italiano](../it/harness-tools.md) | [Русский](harness-tools.md) | [العربية](../ar/harness-tools.md)

[← К оглавлению документации](README.md)

# Центр инструментов Harness и шлюз MCP

> [Руководство на английском](../harness-tools.md)

Зарегистрируйте программу в Harness один раз. Для каждого внешнего CLI нужна одна запись MCP для шлюза, а не копии настроек всех серверов. **Общий только каталог, а не процессы или идентификаторы запросов.** Окно Qt можно закрыть.

## Регистрация источника

В `neverd-harness-qt` откройте **Настройки рабочего пространства → Общие → Центр инструментов** или запустите приложение с параметром `--show-tool-center`. Выберите локальный исполняемый файл и вводите каждый аргумент в отдельное поле без кавычек командной оболочки. Для плагина-процесса укажите манифест и [каталог инструментов](tools-layer.md). При регистрации пакеты не устанавливаются, а проект не сканируется.

Новый источник включён, но доступ изначально никому не предоставлен. Отметьте **NeverD Harness** (`agent`), **Внешние клиенты** (`external`) или оба варианта. Изменения сохраняются сразу. Подставьте свои пути в пример: сервер документации будет доступен обеим сторонам, а вычислительный плагин — только Harness.

```sh
neverd-harness tools add-mcp docs -- /opt/docs/bin/server --stdio
neverd-harness tools add-plugin /opt/math/plugin.json --catalog /opt/math/tools.json --id math
neverd-harness tools grant docs agent
neverd-harness tools grant docs external
neverd-harness tools grant math agent
neverd-harness tools list
```

В файле `tools.json` в каталоге данных Harness хранятся источники и разрешения. Это не каталог самого плагина. Для отдельной конфигурации укажите один и тот же `--data-dir` в окне, в CLI управления и в шлюзе. Разрешение распространяется на весь источник. Все внешние клиенты с этим каталогом данных получают одинаковый внешний доступ.

## Подключение внешнего клиента

Выберите **Подключить внешние клиенты → Копировать конфигурацию**. В созданной конфигурации указаны фактический путь к CLI и каталог данных. Пример для клиента в формате `mcpServers` с каталогом по умолчанию:

```json
{
  "mcpServers": {
    "neverd": {
      "command": "/opt/neverd/bin/neverd-harness",
      "args": ["gateway", "--stdio"]
    }
  }
}
```

Для других форматов используйте тот же исполняемый файл и массив аргументов. Не указывайте `serve --stdio`: это внутренний протокол настольного приложения. [`gateway --stdio`](../../tools/neverd-harness/gateway/Gateway.cpp) публикует только инструменты MCP. Шлюз не открывает доступ к переписке, действиям проекта, учётным данным модели или подключённому сеансу рабочей среды. Ресурсы, шаблоны запросов и HTTP не пересылаются.

## Как вызов доходит до поставщика

```text
neverd-harness-qt ── serve --stdio ── manageTools ─┐
neverd-harness tools ──────────────────────────────┴─ ToolCatalog → tools.json

HarnessLoop                 ── agent    ─┐
MCP client → gateway --stdio ── external ─┴─ ToolHub ← ToolCatalog
                                             │
                                    NphTools / ToolRegistry
                                             │
                                  ┌──────────┴──────────┐
                             StdioMcpClient       ProcessActions
                                  │                     │
                              MCP server           NPH plugin
```

1. Окно вызывает [`manageTools`](../../tools/neverd-harness-qt/ui/ToolCenter.qml) по существующему соединению. Общие с CLI компоненты [`ToolCommands`](../../tools/neverd-harness/ToolCommands.cpp) и [`ToolCatalog`](../../tools/neverd-harness/runtime/ToolCatalog.cpp) проверяют и атомарно сохраняют настройки. Просмотр списка не запускает программы и не показывает аргументы.

2. [`ToolHub`](../../tools/neverd-harness/runtime/ToolHub.cpp) выбирает включённые и разрешённые потребителю источники и регистрирует их в его экземпляре [`NphTools`](../../tools/neverd-harness/runtime/NphTools.cpp). [`ToolRegistry`](../../lib/tools/ToolRegistry.cpp) фиксирует конкретные регистрации на каждый шаг модели или соединение со шлюзом. Инструмент `search` сервера `docs` виден как `docs__search`. К длинным или несовместимым именам добавляется суффикс из хеша. Используйте имя из списка.

3. [`StdioMcpClient`](../../tools/neverd-harness/runtime/StdioMcpClient.cpp) инициализирует процесс, читает все страницы `tools/list` и пересылает `tools/call` с сохранением исходной схемы ввода. Аргументы проверяет поставщик. Инструменты, явно помеченные как разрушительные или допускающие запись, исключаются. Отдельный адаптер ND [`AnalysisSession`](../../tools/neverd-harness/runtime/AnalysisSession.cpp) по-прежнему проверяет идентичность файла и читает ресурсы.

4. Для [плагина-процесса](plugin-host.md) [`installProcessTools`](../../lib/tools/ProcessTools.cpp) связывает действия через [`ProcessActions`](../../lib/plugin/ProcessActions.cpp). Доступны только независимые действия `read` без графического интерфейса, с `context: "none"` и без обязательных служб хоста. Значение 9 возвращается как `{"data":9}`. Отмену обрабатывает NPH; отключение клиента завершает работу только его поставщиков.

## Разрешения и устранение неполадок

**Проверяйте саму программу, а не только её аннотации.** Программы работают с вашими правами вне песочницы. Инструмент MCP без аннотаций тоже может быть доступен. Аргументы сохраняются локально, поэтому не указывайте в них секреты. Результаты могут попасть во входные данные модели и историю.

```sh
neverd-harness tools doctor
neverd-harness tools revoke docs external
neverd-harness tools disable math
neverd-harness tools enable math
neverd-harness tools remove math
```

- **Инструмент отсутствует:** проверьте каталог данных, состояние источника и разрешения. После добавления источника или выдачи доступа запустите Harness заново для новой задачи или переподключите клиент. Отзыв доступа, отключение или изменение записи блокирует последующие вызовы при повторной проверке, даже если старый список ещё содержит имя. Начатая работа не откатывается.

- **Ошибка инициализации:** `doctor` проверяет локальные файлы и заголовки каталога, но не устанавливает соединение. Исправьте или отключите указанный источник и повторите попытку. `remove` удаляет только запись, не файлы.

- **Регрессионная проверка:** соберите CLI и вспомогательные программы с включёнными тестами и проверьте протокол, поставщиков и рабочую область локально. Платная модель не требуется.

```sh
ctest --test-dir build-harness -C Release --output-on-failure \
  -R '^NeverDHarness\.(gateway_protocol|tool_hub|Interactions)$'
```
