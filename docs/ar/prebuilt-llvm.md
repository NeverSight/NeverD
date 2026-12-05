**اللغات**: [English](../prebuilt-llvm.md) | [简体中文](../zh-CN/prebuilt-llvm.md) | [繁體中文](../zh-TW/prebuilt-llvm.md) | [日本語](../ja/prebuilt-llvm.md) | [한국어](../ko/prebuilt-llvm.md) | [Français](../fr/prebuilt-llvm.md) | [Deutsch](../de/prebuilt-llvm.md) | [Español](../es/prebuilt-llvm.md) | [Italiano](../it/prebuilt-llvm.md) | [Русский](../ru/prebuilt-llvm.md) | [العربية](prebuilt-llvm.md)

[← فهرس التوثيق](README.md)

# حزم LLVM المبنية مسبقًا

> تلخّص هذه الصفحة [الدليل الإنجليزي](../prebuilt-llvm.md). وهي تحتفظ بخيارات CMake وأصول الإصدار والتحقق وذاكرات التخزين المؤقت وقواعد المراجعات وأمر النشر.

يبني NeverD افتراضيًا fork LLVM الخاص به (`third_party/llvm-project`) من الشيفرة المصدرية، وغالبًا ما يستغرق أول تكوين 30–60 دقيقة. وتتجاوز الحزمة المبنية مسبقًا هذه الخطوة. وتجد النسخة المختصرة في [نظرة عامة على المشروع](project.md).

## استخدام الحزمة

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DNEVERD_LLVM_PREBUILT=ON \
  -DNEVERD_LLVM_PREBUILT_TAG=neverd-llvm-v23.0.0-r25
cmake --build build
```

يختار CMake الأصل المناسب للمضيف الذي يعمل عليه:

| المضيف | أصل الإصدار |
| --- | --- |
| macOS arm64 | `neverd-llvm-macos-arm64.tar.xz` |
| Linux x86_64 | `neverd-llvm-linux-x86_64.tar.xz` |
| Windows x64 | `neverd-llvm-windows-x64.zip` |

يبني سير العمل اليدوي `CI` الوحدة الفرعية LLVM من الشيفرة المصدرية؛ اضبط `use_prebuilt_llvm` على `true` للتحقق من الحزم المنشورة بدلًا من ذلك.

## التحقق وذاكرات التخزين المؤقت

- يُتحقَّق من كل أرشيف قبل فك ضغطه مقابل الملخص المثبَّت في `cmake/NeverDLLVMPrebuilt.cmake`، أو مقابل ملف `.sha256` المنشور لوسم لا تغطيه تلك القيم المثبَّتة. ثم يُفكّ ضغطه ضمن `~/.cache/neverd-llvm/<tag>/<arch>/` أو المسار الذي يحدده `NEVERD_LLVM_PREBUILT_CACHE_DIR`.
- وفي الإصدار الافتراضي المثبَّت يجب أن يذكر الملف `BUILDINFO.txt` داخل الحزمة التزام الوحدة الفرعية LLVM بدقة. ويفشل الأرشيف القديم أو المعاد نشره قبل فك الضغط.
- تستخدم عمليات بناء الإصدار ccache على macOS وLinux، وsccache مع واجهة ذاكرة GitHub Actions المؤقتة الخلفية في عمليات بناء Windows بـclang-cl. ولا تُسرّع ذاكرات المترجم المؤقتة سوى إعادة البناء، ولا تُنشر أبدًا كأصول إصدار.

## مراجعات الحزمة

- الافتراضي هو `neverd-llvm-v23.0.0-r25`. ويشكّل وسم Git وهدف الإصدار والتزام المصدر وملخصات الأرشيفات الثلاثة تثبيتًا واحدًا غير قابل للتغيير للمصدر برقم مراجعة؛ ولكل مراجعة دليل ذاكرة مؤقتة خاص بها.
- تنتقل أدلة البناء التي تخزّن الوسم الأساسي القديم، أو أيًّا من `neverd-llvm-v23.0.0-r1` إلى `neverd-llvm-v23.0.0-r24`، إلى `r25` تلقائيًا ما لم تحدد أيضًا قيمة `NEVERD_LLVM_PREBUILT_SHA256` صراحةً.

## نشر مراجعة جديدة

إذا تغيّر fork LLVM بينما لا يزال LLVM يُبلغ عن `23.0.0`، فانشر المراجعة التالية (`neverd-llvm-v23.0.0-r26` ثم `-r27`) بدلًا من الكتابة فوق إصدار موجود أو اختلاق إصدار LLVM `23.0.1`:

```bash
gh workflow run neverd-release.yml \
  --repo NeverSight/llvm-project \
  --ref main \
  -f release_tag=neverd-llvm-v23.0.0-r26 \
  -f overwrite_existing_assets=false
```

عند نجاح سير العمل حدّث معًا الوسم الافتراضي والالتزام المثبَّت والملخصات الثلاثة في `cmake/NeverDLLVMPrebuilt.cmake`. ولا يوجد `overwrite_existing_assets` إلا للاسترداد القديم، ويبقى معطَّلًا في المسار العادي.

## التدقيق

شغّل سير العمل `Prebuilt LLVM Audit` يدويًا لفحص مراجعة. وهو يشغّل `scripts/audit_prebuilt_llvm_release.py` الذي يقارن التثبيت المصدري بإصدار GitHub الحي وبكل ملف مجموع اختباري منشور.
