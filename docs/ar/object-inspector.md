**اللغات**: [English](../object-inspector.md) | [简体中文](../zh-CN/object-inspector.md) | [繁體中文](../zh-TW/object-inspector.md) | [日本語](../ja/object-inspector.md) | [한국어](../ko/object-inspector.md) | [Français](../fr/object-inspector.md) | [Deutsch](../de/object-inspector.md) | [Español](../es/object-inspector.md) | [Italiano](../it/object-inspector.md) | [Русский](../ru/object-inspector.md) | [العربية](object-inspector.md)

[← فهرس التوثيق](README.md)

# فاحص الكائنات

> يشرح هذا الدليل الفحص اليومي والتحرير المضبوط. تتوفر مصفوفة الملفات التعريفية الكاملة والمواصفات المرجعية والقياسات التفصيلية في [الدليل الإنجليزي](../object-inspector.md).

يقرأ فاحص الكائنات البنية المخزّنة لملف أو حزمة محلية قبل بدء تحليل البرنامج. تشترك CLI وواجهة C بالإصدار 1 ومنضدة Qt في الاستعلامات ومعرّفات الحقول والإحداثيات والتشخيصات وخطط التحرير. (`neverd_object_inspector_json_v1`)

## فحص ملف أو حزمة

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

يسرد الملخص الجداول المتاحة. استخدم `--section` أو `--segment` لتضييق نطاق البنية، و`--range=KIND:START:SIZE` لمطابقة نطاقات التخزين أو الأهداف، و`--bytes=START:SIZE` لقراءة نطاق فعلي محدود. يمثّل JSON الإحداثيات بسلاسل ست عشرية تحافظ على الدقة الكاملة.

اختر **ملف → فحص ملف كائن…** أو **عرض → فتح العروض الفرعية → فاحص الكائنات**. رشّح الجداول، ثم اكتب مرشّح الحقول واضغط Enter، أو انقر رأس العمود للفرز. عند تطابق الأسماء دون تمييز بين الأحرف الكبيرة والصغيرة أو تساوي القيم العددية، تُرتَّب الصفوف المتعادلة حسب معرّفات الحقول بترتيب معجمي تصاعدي حتى لو كان الفرز الأساسي تنازليًا. يعرض **بايتات الحقل (سداسي عشري)** ترميز الحقل، ويعرض **بايتات الهدف (سداسي عشري)** بيانات الملف المشار إليها. يتطلب **التفكيك** موضع تعليمة محددًا بلا التباس في المدخل المحمّل.

عند تطبيق مرشّح الحقول، يمسح الفاحص الصفوف السابقة وتفاصيل الحقل. إذا طبّقت مرشّحًا آخر أثناء البحث، فلن تظهر سوى نتائج المرشّح الأخير. يعرض جزء التفاصيل أول حقل مطابق ويظل فارغًا إذا لم يتطابق أي حقل.

| الموضع | المعنى |
| --- | --- |
| ملف | البايتات الفعلية في المدخل أو في عنصر مسمّى ومخزّن بصورة مستقلة |
| شريحة، عنصر | إزاحة بالنسبة إلى البند المحدد داخل الحاوية |
| مفكوك الترميز | إزاحة داخل العنصر المفكوك أو تمثيل المصدر |
| RVA، VA، VM | عنوان نسبي إلى PE أو عنوان افتراضي أو عنوان افتراضي خاص بملف تعريفي |
| PC | إحداثي التعليمة في منطقة البايت كود المحددة |

لنطاق ELF المملوء بالأصفار موضع افتراضي. يقع ترميز مدخل دليل شهادات PE وبيانات الشهادة في نطاقين منفصلين من الملف. يمكن أن يكون للعنصر المضغوط نطاق تخزين فعلي وإزاحات مفكوكة الترميز لحقوله. تشير الإزاحة النسبية نفسها في شريحتين من Mach-O إلى موضعين مختلفين في الملف.

## خطط التحرير والتصدير

```sh
neverd objedit sample.o --new-plan > changes.json
neverd objedit sample.o --plan changes.json
neverd objedit sample.o --plan changes.json --apply -o sample.edited.o
neverd objdump library.a --member=0 --extract -o member.o --json
```

ترتبط خطة الإصدار 1 ببصمة SHA-256 للأصل والملف التعريفي وبالشريحة وعقد EVM والتفرّع المحدد عند انطباقها. تتضمن عملية الحقل ثابت العرض `field` الثابت والقيم السداسية العشرية `old_bytes` و`new_bytes`. تحدد عملية `mapped_bytes` عنوان `va` وتجتاز فحوص التعيين وإعادة التموضع في طبقة تعديلات البايتات الحالية.

أضف حقلًا مؤهلًا إلى خطة Qt، واستخدم التراجع والإعادة لتعديل العمليات المرحّلة. اعرض معاينة جديدة بعد استيراد الخطة وقبل التصدير إلى مسار جديد. يعيد المصدّر قراءة الناتج المؤقت ويحافظ على الأصل. يسرد `changes` الاختلافات الدقيقة، بما فيها مجموع تحقق PE غير صفري أُعيد حسابه. تنسخ الخطة الفارغة التي تحفظ البايتات الحشو والبيانات اللاحقة كاملة.

يدعم التحرير الأصلي المنظّم بيانات PE وMach-O الوصفية غير الموقّعة والمؤهلة، وقسم بيانات COFF الذي يمكن أن يزيله الرابط، وملاحظات ELF غير المحجوزة. يقارن تصدير ملاحظة SBF v0 صورة VM السابقة والمدخل والدوال وإعادات التموضع. تحافظ التعليقات المحلية المحدودة في EVM على بايت كود الإنشاء والتشغيل وحالة الالتزام التشفيري.

يستخدم GGUF المستقل `gguf_reconstruction` صراحة مع `keep` أو `remove` أو `replace`. يسجل تدقيق التخطيط الإزاحات قبل التعديل وبعده والحشو والنطاقات غير المشار إليها. يتحقق التصدير من بيانات المصفوفات الموترية الوصفية وبصمات حمولتها. تقرأ القائمة العادية البيانات الوصفية. يعيد JavaScript استخدام التحقق من إعادة الكتابة دون اتصال ويصدّر إلى دليل جديد.

## الإمكانات والحدود

يعرض `neverd objdump --capabilities` إمكانات الفحص والاستخراج والمعاينة والكتابة بحسب عائلة المدخل والحاوية والملف التعريفي والمعمارية ونوع الملف. تحدد مواصفات الملف التعريفي نطاق الكتابة المنظّمة. تبقى الملفات الأصلية الموقّعة وملفات GGUF المجزأة وإصدارات SBF v1–v4 للقراءة فقط بالنسبة إلى التعديلات المنظّمة.

تحتاج المدخلات الخام إلى تعيين صريح. اختر عنصرًا مضمنًا لا لبس فيه من الأرشيف، ويعرض الأرشيف الرقيق المراجع الخارجية. يمكن فحص DEX من APK أو Mach-O محدد من `.app` أو IPA مدعوم. تتطلب حزم Web ملف المنتج التعريفي الدقيق ودليلًا جديدًا للتصدير المدعوم. لجداول فك المكدّس والتنقيح وتصدير ذاكرة dyld المخبأة بصورة مستقلة والحاويات الخارجية للبرامج الثابتة وإعادة تخطيط الأقسام الأصلية بنود منفصلة.

[مصفوفة إمكانات الإصدار](../object-inspector.md#release-matrix-v1).

<a id="qualification"></a>

## التحقق من الإصدار

يستخدم بناء Release عملية Qt الفعلية للتحقق من الإحداثيات والتصدير المعاملي وتراجعات أدوات التحميل. نجح 125 اختبارًا على macOS ARM64. أُعيد تشغيل 18 خطة بين Qt وCLI في الاتجاهين وتحققت منها قارئات مستقلة. يبقى التحقق الأصلي على Windows وLinux وmacOS بمعالج Intel معلقًا.

```sh
python3 scripts/build.py build-release --config Release --parallel 4 \
  --target NeverDObjectInspectorTests neverd-gui-object-inspector-tests \
  neverd-gui-model-scan-tests NeverDBytePatchTests NeverDNativeBufferTests \
  NeverDPEHeaderMappingTests NeverDSBFLoaderTests
ctest --test-dir build-release -C Release --no-tests=error --output-on-failure \
  -L '^(NeverDObjectInspectorTests|ObjectInspector|NeverDBytePatchTests|NeverDNativeBufferTests|NeverDPEHeaderMappingTests|NeverDSBFLoaderTests|Model)$'
```

## قياس زمن الاستجابة

تتألف العينة الثابتة من PE وELF وMach-O، ولكل منها 24 ألف رمز. يقيس Qt خارج الشاشة بواسطة عملية العمل الفعلية زمن أول جدول وزمن الترشيح المستقر وذروة RSS. تعيد الأوامر التالية القياس. تتوفر بصمات المدخلات والنتائج السابقة في المرجع الإنجليزي. [خط أساس زمن الاستجابة](../object-inspector.md#responsiveness-baseline).

```sh
python3 tools/neverd-gui/benchmarks/object_inspector_bench.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --linker-directory /path/to/lld/bin \
  --corpus build-release/object-inspector-corpus \
  --output build-release/object-inspector-benchmark.json --revision "$(git rev-parse HEAD)"
python3 tools/neverd/tests/object_inspector_reference_test.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --llvm-directory /path/to/llvm/bin --corpus build-release/object-inspector-corpus
```
