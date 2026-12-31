**اللغات**: [English](../architecture-plugins.md) | [简体中文](../zh-CN/architecture-plugins.md) | [繁體中文](../zh-TW/architecture-plugins.md) | [日本語](../ja/architecture-plugins.md) | [한국어](../ko/architecture-plugins.md) | [Français](../fr/architecture-plugins.md) | [Deutsch](../de/architecture-plugins.md) | [Español](../es/architecture-plugins.md) | [Italiano](../it/architecture-plugins.md) | [Русский](../ru/architecture-plugins.md) | [العربية](architecture-plugins.md)

[← فهرس التوثيق](README.md) · [Python SDK](python-plugins.md)

# كتابة إضافة لمعمارية جديدة

تستطيع إضافة المعالج تحديد تنسيق الملف ومجموعة السجلات وحدود التعليمات ونص التفكيك
ودلالة كل تعليمة في LowIR. لا تحتاج إلى إضافة معمارية إلى نواة NeverD. سجّل الإضافة
مرة واحدة، ثم افتح الملف في بيئة العمل المعتادة. من عرض التفكيك اضغط مفتاح المسافة
لعرض مخطط تدفق التحكم، أو F5 للحصول على الشيفرة شبه البرمجية.

في سطر الأوامر يحمّل `neverd arch` ملف Python الذي تحدده صراحةً عبر `--plugin` فقط.
لا يبحث في مجلد الإضافات ولا يفتح البيانات كملف تنفيذي أصلي. **راجع الشيفرة ولا تستخدم
إلا إضافات تثق بها**، فحتى الخيار `--list` يستورد الوحدة بصلاحيات المستخدم الحالي.

<!-- i18n-section: examples -->
## تجربة المثالين

جهّز [بناء Release](../../CONTRIBUTING.md#choose-a-build-profile) مع تفعيل
`NEVERD_BUILD_SHARED=ON` و`NEVERD_ENABLE_PYTHON_PLUGINS=ON` وتثبيت ملفات التطوير
لإصدار CPython 3.10 أو أحدث. لواجهة العمل الرسومية فعّل أيضًا `NEVERD_BUILD_GUI=ON`.
يمكنك حذف هدفي البناء `neverd-gui` و`neverd-worker` إن كنت تستخدم سطر الأوامر فقط.
نفّذ الأوامر من جذر المستودع بعد التأكد من أن أسماء ملفات الخرج غير مستخدمة.
إذا كانت لديك حزمة مثبّتة فتجاوز البناء واضبط `nd` و`sdk` على مساري البرنامج
وحزمة تطوير Python من التوزيعة نفسها.

```sh
python3 scripts/build.py build-release --target neverd neverd-gui neverd-worker --parallel 4
nd=build-release/bin/neverd
sdk=build-release/bin/sdk/python

python3 -c 'open("tiny8.bin", "xb").write(bytes.fromhex("10 29 20 01 ff"))'
"$nd" arch --plugin "$sdk/examples/tiny_arch.py" tiny8.bin

python3 "$sdk/fixtures/architecture_demo.py" zen2-demo.bin
zen="$sdk/examples/zenella.py"
"$nd" arch --plugin "$zen" --list
"$nd" arch --plugin "$zen" --view disasm zen2-demo.bin
"$nd" arch --plugin "$zen" --view lowir zen2-demo.bin
"$nd" arch --plugin "$zen" --view cfg zen2-demo.bin
"$nd" arch --plugin "$zen" zen2-demo.bin
"$nd" arch --plugin "$zen" --view report --json -o report.json zen2-demo.bin
```

يضع [Tiny8](../../pluginsdk/python/examples/tiny_arch.py) العدد 41 في `acc` ثم يضيف 1 ويعود.
أما [المثال الثاني](../../pluginsdk/python/fixtures/architecture_demo.py) فهو
**بيانات اصطناعية لاختبار المحلّل، وليس تحديثًا للمعالج**. عند `uc_1fc0` تُحسب
`rdx = rax - 42` ويسجّل `uc_zf` ما إذا كانت النتيجة صفرًا. إذا كانت صفرًا تصبح
`rcx = rax ^ 0x55`، وإلا تصبح `rcx = rax + 1`. تحتفظ العمليات بأقل 64 بت من النتيجة.
قيمة الإرجاع هي حالة الإتمام حسب واجهة ABI للاستعادة، وليست قيمة `rcx`.

تضم القائمة الخطية 320 سجلًا بما فيها الخانات غير المستخدمة. يمكن الوصول إلى 72 بايت
من أصل 2304 بايت معيّنة، موزّعة على ثلاث كتل أساسية وعشر تعليمات تشمل كلمتي تسلسل.

```text
[0x380, 0x398) -> 0x3a4, 0x398
[0x398, 0x3a4) -> exit
[0x3a4, 0x3c8) -> exit
```

<!-- i18n-section: workbench -->
## فتح المثال في بيئة العمل

1. شغّل النسخة نفسها من NeverD. من قائمة **الإضافات** افتح **مدير الإضافات…**
   ثم اختر **تسجيل معالج…**. حدّد `sdk/python/examples/zenella.py` وتحقق من المسار
   ثم أكّد ثقتك بالملف. هذا ليس ملف تعريف لعملية تابعة للواجهة الرسومية.
   يكفي ملف العينة الذي أنشأته، ولا يلزم تقرير من سطر الأوامر أو عارض مستقل.
2. من قائمة **ملف** اختر **فتح** وحدّد `zen2-demo.bin`. يختار البرنامج
   **Zenella — amd_zen2_ucode** من ترويسة الملف. اترك الإزاحة ونقطة الدخول
   على القيم الافتراضية. في قائمة «الدوال» افتح `uc_1fc0` وابحث عن
   `mov.q rcx, rax` عند العنوان `0x380`.
3. اضغط **مفتاح المسافة** في عرض التفكيك. تتفرع الكتلة التي تضم `0x390` إلى
   `0x398` و`0x3a4`. اضغط **F5** للدالة الحالية. تحقق من إضافة واحد في أحد المسارين
   وإجراء XOR مع `0x55` في الآخر. يعتمد المخطط والشيفرة شبه البرمجية على العمليات
   التي تم التحقق منها، لا على تحليل نص التفكيك. ضع المؤشر على عبارة XOR واضغط
   **Tab** للعودة إلى التعليمة عند `0x3a4`.
4. سجّل كذلك `examples/tiny_arch.py`. عند فتح `tiny8.bin` اختر **Tiny8 — tiny8** يدويًا.
   العنوان `0x0` صالح لعداد البرنامج. يعرض F5 أن قيمة `state->acc` أصبحت `0x2A`.

يحفظ التسجيل **مسارًا محليًا**. قد يعمل النص البرمجي المفعّل داخل عملية التحليل منذ
مرحلة التعرّف على الملف، من دون بيئة معزولة. يمكنك تعطيله أو إلغاء تسجيله من المدير
من دون حذف الملف. بعد تعديل الإضافة أعد فتح ملف الإدخال. لا يحفظ `load.json` في المشروع
مسار Python، بل اسم الإضافة ومعرّف المعمارية وإزاحة الحاوية ونقطة الدخول المنطقية
الاختيارية. على جهاز آخر سجّل أولًا نسخة محلية تثق بها. تحدد الإزاحة موضع الحاوية،
أما نقطة الدخول فهي عنوان منطقي، مثل `0x3a4` للحزمة الثانية، ولا تُضاف إليها إزاحة الملف.

تتيح بيئة العمل قائمة التعليمات ومخطط الكتل التي يمكن الوصول إليها وLowIR وعرض المصدر.
لا تفترض اتفاقية ABI أصلية ولا تتيح فك الترجمة السريع للمعماريات المدمجة أو ترقيع لغة
التجميع. لا يمكن لمعالج يوفّر التفكيك وحده توليد مخطط أو شيفرة شبه برمجية. إذا توقّف
فك الترميز تبقى التعليمات السابقة ويظهر سبب التوقّف، من دون تخمين الدلالات المفقودة.
عند نقل إضافة أعد تنفيذ تعيين الملف وفك الترميز والدلالات بدلًا من استيراد وحدات
Binary Ninja. لا يستخدم المثالان سوى حزمة تطوير NeverD ومكتبة Python القياسية.

<!-- i18n-section: authoring -->
## إنشاء معالج خاص بك

انسخ [Tiny8](../../pluginsdk/python/examples/tiny_arch.py) إلى جذر المستودع باسم `mine.py`.
غيّر اسم الإضافة من `Tiny8` إلى `TinySub` ومعرّف المعمارية من `tiny8` إلى `tiny_sub`.
لإضافة تعليمة طرح أدرج `0x21` ضمن الصف الذي يلي `if opcode not in` في `decode`،
ثم أدرج السطرين التاليين مباشرة بعد `n = data[1]` مع الحفاظ على المسافات الأربع في البداية.

```python
    if opcode == 0x21:
        return Instruction(2, f"sub acc, {n}", (op("INT_SUB", ACC, const(n, 1), out=ACC),))
```

```sh
python3 -c 'open("tiny-sub.bin", "xb").write(bytes.fromhex("10 29 21 01 ff"))'
"$nd" arch --plugin ./mine.py tiny-sub.bin
```

تمثّل هذه البايتات العملية `41 - 1`. سجّل `mine.py` وافتح `tiny-sub.bin` باستخدام
**TinySub — tiny_sub**. يجب أن ترى `0x28` في `state->acc` في سطر الأوامر وعند الضغط
على F5. عدّل بعدها `load` و`decode` بما يلائم تنسيق الملف ومجموعة تعليماتك.
لا حاجة إلى إعادة البناء أو تثبيت Binary Ninja.

1. أنشئ صنفًا مشتقًا من `ArchitecturePlugin` وضع عليه المزخرف
   `@Plugin(name=..., version=..., type=PluginType.PROCESSOR)`. اجعل `architectures`
   صفًا من واصفات `Architecture` بمعرّفات فريدة. يمكن أن يقدّم ملف واحد عدة معماريات.
   يمكنك إغفال السجلات إذا أردت التفكيك فقط. لا تنفّذ `probe(data)` إلا إذا أمكن تمييز
   المعمارية بثقة من المحتوى. أعد المعرّف المسجّل أو `None`. يظل الاختيار اليدوي متاحًا
   حتى في غياب دالة التعرّف.
2. عرّف حقول `Register(name, offset, size)` بترتيب تصاعدي لإزاحات البايت ومن دون تداخل.
   اختر أسماء فريدة صالحة كمعرّفات بلغة C وليست كلمات محجوزة. الأحجام المتاحة 1 أو 2
   أو 4 أو 8 بايت. نهاية الحقل الأخير تحدد نهاية حيز السجلات. يقتصر `reg.view(2, 1)`
   على البايتين 1 و2. إذا كانت المعمارية تصفّر البايتات العليا فأصدر عملية تمديد صريحة.
3. تستقبل `load(data, architecture)` البايتات بدءًا من الإزاحة المحددة ومعرّفًا اختياريًا.
   تحقّق من الحاوية وارفض الاختيارات الملتبسة ثم أعد
   `ArchitectureImage(isa, code, decode, base=..., labels=..., metadata=...)`.
   تمثل `base` العنوان المنطقي للبايت `code[0]` وترتبط التسميات أيضًا بعناوين منطقية.
   إذا كان الكود شريحة مطابقة من `data` فحدّد بدايتها النسبية عبر `file_offset=...`.
   تتحقق الحزمة من البايتات وتستنتج الإزاحة صفرًا إذا كانت المدخلات كاملة ولم تتغير.
   لا تحدد هذا الحقل للكود المحوّل. استخدم بيانات وصفية متوافقة مع JSON.
   يصف `regions=(FileRegion(name, offset, size, kind), ...)` نطاقات مرتبة وغير متداخلة
   نسبة إلى `data`. يضيف عرض `info` إزاحة الحاوية لإظهار المواضع المطلقة في الملف.
4. تستقبل `decode(window, pc)` ما يصل إلى 4096 بايت ضمن النطاق الحالي وتعيد
   `Instruction(size, text, (op(...), ...))`. قد تأتي الاستدعاءات بغير ترتيب العناوين.
   لفحص التعليمات المجاورة استخدم البايتات المعيّنة وعداد البرنامج لا حالة الاستدعاء السابق.
   اقرأ حقول التعليمات بترتيب بايتات المعمارية، أما حيز الحالة فيبدأ دائمًا بالبايت الأقل أهمية.
5. تحدد `const(value, size)` نمط بتات بلا إشارة، وتمثل `temp(byte_offset, size)` قيمة مؤقتة
   محلية للتعليمة. يحتاج الفرع المباشر `COND_BR` إلى هدف من ثمانية بايتات وشرط من بايت واحد.
   تنهي `RETURN` المسار. راجع [عقود العمليات](../bytecode-profiles.md#semantic-contract).
   إن عرفت الطول فقط فأعد `Instruction(size, text, unsupported=reason)`. إن جهلت الطول
   أيضًا فأثر الاستثناء `ValueError`. لا تستبدل التعليمة المجهولة بتعليمة NOP.
6. تمتد الدالة افتراضيًا من نقطة الدخول إلى نهاية التعيين. لعدة دوال حدّد نطاقات لا تتداخل
   ولا تشمل عناوين النهاية عبر `functions=(FunctionRange(entry, end, name), ...)`.
   سمّ أهداف الاستدعاءات الخارجية المباشرة عبر `bindings={pc: name}`. عند اختيار نقطة
   دخول واحدة تصبح الدوال المعلنة الأخرى أهداف استدعاء ذات أسماء.

تستخدم الحزمة مفكك الترميز نفسه الذي تستخدمه [ملفات تعريف الشيفرة البايتية الخارجية](../bytecode-profiles.md).
يتحقق NeverD من العروض وتدفق القيم المؤقتة وأهداف الفروع وتداخل التعليمات وربط الاستدعاءات.
يبني كتل LowIR التي يمكن الوصول إليها قبل تحويل عمليات السجلات إلى واجهة ABI للحالة.
تعبّر النتيجة عن دلالات الإضافة ولا تثبت مطابقتها للعتاد.

<!-- i18n-section: interfaces -->
## طرق العرض والواجهات

| الخيار | النتيجة |
| --- | --- |
| `--list` | المعرّفات وترتيب البايتات ودعم التفكيك والتحويل الدلالي، دون ملف إدخال |
| `--view info` | مناطق الملف والتعيين والحقول والتسميات ونطاقات الدوال والبيانات الوصفية |
| `--view disasm` | تفكيك خطي مع أسباب رفض السجلات ذات الطول المعروف |
| `--view check` | تحقق وإحصاء للعناصر التي يمكن الوصول إليها دون تنفيذ |
| `--view lowir` | التعليمات المتحقق منها والتي يمكن الوصول إليها وعمليات الإضافة القياسية على القيم المفردة |
| `--view cfg` | نطاقات الكتل نصف المفتوحة وعناوين خلفائها المنطقية قبل التحويل إلى ABI |
| `--view xrefs` | القفزات والاستدعاءات المباشرة حسب عنوان المصدر دون الانتقال الضمني للتعليمة التالية |
| `--view pseudocode` (الافتراضي) | شيفرة HighC بحقول السجلات للقراءة لا للترجمة |
| `--view report --json` | الشيفرة شبه البرمجية والمخطط والمراجع المباشرة والتفكيك القابل للوصول في مرور واحد |
| `--view highc` / `--view llvmc` | شيفرة C بحيز بايتات يوفّره المستدعي؛ الخيار `--optimize` متاح فقط مع `llvmc` |

يحدد `--arch ID` المعمارية، و`--offset N` موضع الحاوية، و`--entry PC` نقطة الدخول المنطقية
بالنظام العشري أو ببادئة `0x`. مثلًا يختار `--entry 0x3a4` الحزمة الثانية وحدها.
يوفّر `--json` حقولًا منظّمة، وينشئ `-o PATH` ملفًا جديدًا فقط. إذا أمكن الوصول إلى عملية
غير مدعومة تفشل الاستعادة كاملة من دون شيفرة جزئية. حد الإدخال 64 MiB. لا تُنفّذ التعليمات
ولا شيفرة C المولّدة. تستخدم `LOAD` و`STORE` في C **عناوين المضيف** التي يوفّرها المستدعي
لا ذاكرة الضيف المعيّنة. راجع [دلالات الحالة](../bytecode-profiles.md#semantic-contract).

في Python تعيد `plugin.analyze(data, view="report", ...)` قاموسًا. تكفي حزمة التطوير
للخيارات `list` و`probe` و`info` و`disasm`. للاستعادة استخدم المضيف المضمّن أو استورد
`HostAPI` من `neverd_plugin.ffi` ومرّر `api=HostAPI(ctypes.CDLL(path_to_matching_libneverd))`.
في [واجهة C](../../include/neverd/sdk/NeverDCAPIPlugin.h) استدعِ `neverd_plugins_architecture_json_v1`
بعد `neverd_plugins_load_file` و`neverd_plugins_init`. أرسل `{"schemaVersion":1,"view":"report"}`
مع الحقول الاختيارية `architecture` و`entry` و`offset` و`optimize`. يشير المؤشر الفارغ إلى خطأ
في المضيف، فاقرأ `neverd_last_error`. وإلا اقرأ `ok` و`text` أو `error` من JSON.
حرّر السلسلة باستخدام `neverd_free_string` وأنهِ عمل الإضافات.

لاستخدام **جلسة الملف** نفسها كما في الواجهة حمّل الإضافة وهيّئها في تلك الجلسة.
مرّر `{"loader":"plugin","plugin":"Zenella","processor":"amd_zen2_ucode"}` إلى
`neverd_session_set_load_options` ثم استدعِ `neverd_session_load`. استخدم عناوين منطقية مع
`neverd_function_disasm_json` و`neverd_cfg_json` و`neverd_decompile`. أبقِ الإضافة مهيّأة
إلى أن تنتهي جميع الاستعلامات.

<!-- i18n-section: zenella -->
## مثال Zenella وحدوده

يستخدم المحوّل [zenella.py](../../pluginsdk/python/examples/zenella.py) مفكك الترميز المرفق من [Kaya Ercihan · Zenella v2.2.0](https://github.com/amd-zenith/zenella/tree/687d821f7670761a7512ee3bbe2d5e51b849a8d5) ‏(GPL-3.0-only). أبقِ المجلد [neverd_zenella](../../pluginsdk/python/neverd_zenella/NOTICE) بجوار `examples` في حزمة Python SDK. سجّل المحوّل فقط، فلا حاجة إلى Binary Ninja.

افتح الأمثلة عبر **ملف ← فتح**. للتحديث المضمّن أدخل إزاحة الترويسة داخل الملف. افتح تقارير الجلسة للقراءة فقط من **الإضافات ← Zenella**. تُعرض الجداول كبيانات ويُمسح التقرير عند تغيير الملف.

- `amd_zen1_ucode` و`amd_zen2_ucode`: اختر أي حزمة من الحزم الـ 64 في قائمة الدوال. يتتبع مفتاح المسافة وF5 القفزات إلى الحزم السابقة أيضًا. يعرض `listing` توجيهات ZenUtils وسجلات المطابقة المنطقية الـ 44. تتضمن الحالة البالغة 392 بايت 32 سجلًا و16 عنوان أساس للمقاطع ومجموعتين من الأعلام. يُحوّل MOVXY الشرطي والإزاحة والدوران بمقدار متغير إلى LowIR. يتوقف الاسترجاع عند الآثار المجهولة أو SCL/SCR أو القفز إلى ROM خارجي.
- `amd_prezen_ucode`: في K8/K10 قارن الثلاثيات المخزنة عند `0x40` بالنسخة المفكوكة عند `0x15000`. يعرض مفتاح المسافة التفرعات ومسارات المعالجات. تأثير العمليات في البيانات مجهول فلا يتوفر F5.
- `amd_zen5_ucode`: يعرض `layout` و`structure` معرّف CPUID وجداول المطابقة والأقنعة والمعاملات المستنتجة وسلاسل NOP وقسم الإنهاء. يقدّم `flow` و`flow-detail` تقارير تجريبية عن الترتيب، وليسا مخطط تحكم أو شيفرة زائفة. يظل المحتوى المشفّر بلا تفسير.

اترك خيارات المعالج فارغة لاستخدام تخطيط المحمّل (0x8015: ‏31+31 كلمة ويبدأ المتن عند 0x420، و0x8010: البحث عن قسمين متساويين). للمقارنة أعد الفتح بأحد الخيارات أدناه. في سطر الأوامر ضع النص نفسه بعد معرّف المعمارية والنقطتين. لا تثبّت الأمثلة الاصطناعية أي تحديث ولا تشغّله.

`layout=auto|loader|exact|scan|tail|sample-420|zentool|raw` ·
`layout=manual,split=31:31` · `base=auto|none|0x1f00` · `diagnostics=off`

```sh
python3 "$sdk/fixtures/architecture_demo.py" --profile zen1 zen1-demo.bin
python3 "$sdk/fixtures/architecture_demo.py" --profile prezen prezen-demo.bin
python3 "$sdk/fixtures/architecture_demo.py" --profile zen5 zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:listing zen1-demo.bin
"$nd" arch --plugin "$zen" --view cfg prezen-demo.bin
"$nd" arch --plugin "$zen" --view plugin:structure --json -o zen5.json zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:scan-boundary zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:flow zen5-demo.bin
"$nd" arch --plugin "$zen" --arch amd_zen5_ucode:layout=manual,split=31:31,base=none --view plugin:flow-detail zen5-demo.bin
```

في إضافتك تحدّد `roots` المداخل المسمّاة في نطاق مشترك و`data_base` أساس البيانات المخزّنة و`reports` النصوص. عند `graph_only=True` يعني غياب المدخل في `transfers` الاستمرار، وتعني `()` التوقف، ويحدّد الزوج هدف القفزة ثم عنوان المتابعة. يفعّل التلميح `configuration` الدالة `load_configured`.
