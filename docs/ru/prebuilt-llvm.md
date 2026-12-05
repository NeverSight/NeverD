**Языки**: [English](../prebuilt-llvm.md) | [简体中文](../zh-CN/prebuilt-llvm.md) | [繁體中文](../zh-TW/prebuilt-llvm.md) | [日本語](../ja/prebuilt-llvm.md) | [한국어](../ko/prebuilt-llvm.md) | [Français](../fr/prebuilt-llvm.md) | [Deutsch](../de/prebuilt-llvm.md) | [Español](../es/prebuilt-llvm.md) | [Italiano](../it/prebuilt-llvm.md) | [Русский](prebuilt-llvm.md) | [العربية](../ar/prebuilt-llvm.md)

[← К оглавлению документации](README.md)

# Предсобранные пакеты LLVM

> Эта страница кратко пересказывает [английское руководство](../prebuilt-llvm.md). Здесь сохранены параметры CMake, ресурсы релиза, проверка и кеши, правила ревизий и команда публикации.

По умолчанию NeverD собирает свой форк LLVM (`third_party/llvm-project`) из исходников, и первая конфигурация часто занимает 30–60 минут. Предсобранный пакет позволяет пропустить этот шаг. Краткое описание есть в [обзоре проекта](project.md).

## Использование пакета

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DNEVERD_LLVM_PREBUILT=ON \
  -DNEVERD_LLVM_PREBUILT_TAG=neverd-llvm-v23.0.0-r26
cmake --build build
```

CMake выбирает ресурс релиза для хоста, на котором запущен:

| Хост | Ресурс релиза |
| --- | --- |
| macOS arm64 | `neverd-llvm-macos-arm64.tar.xz` |
| Linux x86_64 | `neverd-llvm-linux-x86_64.tar.xz` |
| Windows x64 | `neverd-llvm-windows-x64.zip` |

Ручной workflow `CI` собирает подмодуль LLVM из исходников; чтобы вместо этого проверить опубликованные пакеты, задайте `use_prebuilt_llvm` значение `true`.

## Проверка и кеши

- Перед распаковкой каждый архив сверяется с дайджестом, зафиксированным в `cmake/NeverDLLVMPrebuilt.cmake`, а для тега, не охваченного этими значениями, — с опубликованным файлом `.sha256`. Затем он распаковывается в `~/.cache/neverd-llvm/<tag>/<arch>/` или в путь, заданный `NEVERD_LLVM_PREBUILT_CACHE_DIR`.
- Для зафиксированной версии по умолчанию `BUILDINFO.txt` в пакете также должен указывать точный коммит подмодуля LLVM. Устаревший или повторно опубликованный архив отклоняется до распаковки.
- Релизные сборки используют ccache на macOS и Linux, а сборки Windows с clang-cl — sccache с бэкендом кеша GitHub Actions. Кеши компилятора лишь ускоряют пересборку и никогда не публикуются как ресурсы релиза.

## Ревизии пакета

- По умолчанию используется `neverd-llvm-v23.0.0-r26`. Его тег Git, цель релиза, исходный коммит и три дайджеста архивов образуют единую неизменяемую зафиксированную ревизию исходников; у каждой ревизии свой каталог кеша.
- Каталоги сборки, в кеше которых остался прежний базовый тег или любой из тегов от `neverd-llvm-v23.0.0-r1` до `neverd-llvm-v23.0.0-r25`, автоматически переходят на `r26`, если в них дополнительно не задан явный `NEVERD_LLVM_PREBUILT_SHA256`.

## Публикация новой ревизии

Если форк LLVM изменился, а LLVM по-прежнему сообщает `23.0.0`, опубликуйте следующую ревизию (`neverd-llvm-v23.0.0-r27`, затем `-r28`), а не перезаписывайте существующий релиз и не выдумывайте версию LLVM `23.0.1`:

```bash
gh workflow run neverd-release.yml \
  --repo NeverSight/llvm-project \
  --ref main \
  -f release_tag=neverd-llvm-v23.0.0-r27 \
  -f overwrite_existing_assets=false
```

После успешного завершения workflow обновите вместе тег по умолчанию, зафиксированный коммит и все три дайджеста в `cmake/NeverDLLVMPrebuilt.cmake`. `overwrite_existing_assets` нужен только для восстановления старых релизов и в обычном порядке остаётся выключенным.

## Аудит

Чтобы проверить ревизию, вручную запустите workflow `Prebuilt LLVM Audit`. Он выполняет `scripts/audit_prebuilt_llvm_release.py`, который сравнивает зафиксированные значения с реальным релизом GitHub и каждым опубликованным файлом контрольной суммы.
