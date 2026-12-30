**اللغات**: [English](../runtime-modules.md) | [简体中文](../zh-CN/runtime-modules.md) | [繁體中文](../zh-TW/runtime-modules.md) | [日本語](../ja/runtime-modules.md) | [한국어](../ko/runtime-modules.md) | [Français](../fr/runtime-modules.md) | [Deutsch](../de/runtime-modules.md) | [Español](../es/runtime-modules.md) | [Italiano](../it/runtime-modules.md) | [Русский](../ru/runtime-modules.md) | [العربية](runtime-modules.md)

[← فهرس التوثيق](README.md)

# وحدات ثنائية صريحة ومعلومات التنقيح

> تلخّص هذه الصفحة [الدليل الإنجليزي](../runtime-modules.md)؛ وتبقى فيه العقود الكاملة والحدود وكل العمليات.

يدير `NeverDModules` فهرسًا مستقلًا عن الصيغة للملفات الثنائية وملفات التنقيح التي يقدّمها المستدعي، وتستخدم ملفات النظام والوحدات المبنية بشكل خاص الواجهة نفسها. والتجهيز فوري أو مؤجل، ويُتحقق من هوية التنقيح بصرامة، وتعيينات الضيف معاملاتية، ويمكن إصلاح الموارد عند إيقافات CPU الموثَّقة. تستخدم C SDK وواجهة Python وواجهة سطر الأوامر JSON Lines سياق تنفيذ دائمًا مشتركًا يدعم `buffer` و`linux-kernel`. وتبقى محوّلات برامج تشغيل Windows وRing3 منفصلة.

## إعلان المدخلات وتجهيزها

```json
{
  "base_directory": "D:/analysis-inputs",
  "module_defaults": {"load": "eager"},
  "modules": [
    {
      "id": "kernel",
      "image": "ntoskrnl.exe",
      "debug": {"kind": "pdb", "path": "ntkrnlmp.pdb"}
    },
    {
      "id": "support",
      "image": "support.sys",
      "load": "lazy"
    }
  ]
}
```

يحكم [مخطط الإعداد](../../resources/modules/schema/modules.schema.json) هذا الملف. ويحلّ مجلد أساسي مطلق صريح المسارات النسبية. ولا يصل التسجيل إلى أي ملف، فيمكن تقديم الملفات لاحقًا، وتفشل الحقول المجهولة والمعرّفات المكررة والسياسات غير الصالحة والإعلانات المفرطة قبل قراءة أي ملف.

`prepareEager()` يجهّز كل الإعلانات الفورية بوصفها تحديثًا واحدًا للفهرس ولا ينشر أيًّا منها إن فشل أي مدخل. ويتجاوز `load` الخاص بالوحدة القيمة الافتراضية `eager`، ويجهّز `lookupSymbol(id, name)` وحدته عند الطلب؛ ولا يعيّن أي من ذلك فضاء عناوين الضيف ولا يشغّل تهيئة. ويصحّح `reviseUnprepared(id, image, optionalDebug)` إعلانًا لم يُصدر مدخله أي رصد قط، ويضيف `attachDebug` معلومات تنقيح إلى رصد قائم، ويقرأ `moduleOptionsFromFile(path)` ملف JSON محدودًا يحلّ `base_directory` فيه المسارات النسبية، أو مجلده الأصل إن غاب.

## C SDK وواجهة CLI للوحدات

ضمّن [`NeverDCAPIModules.h`](../../include/neverd/sdk/NeverDCAPIModules.h). و`neverd_module_set_t` هوية معتمة بعرض 64 بتًا محلية للعملية (الصفر غير صالح ولا يُعاد استخدامها) ولا تحتاج جلسة مفكّك ولا محاكاة CPU. ويقبل `neverd_module_set_create_v1` بنية مرقّمة بحجم دقيق، ويقرأ `neverd_module_set_from_file` إعدادًا مسمًّى، وتحمل العمليات الأخرى (`add_json` و`revise_unprepared_json` و`prepare` و`prepare_eager` و`attach_debug_json` و`inspect_json` و`lookup_symbol_json` و`destroy`) كلها البادئة `neverd_module_set_`. ويعيد الفشل صفرًا أو NULL مع تشخيص UTF-8 يملكه المستدعي (بحد أقصى 64 KiB)، وتعود نتائج JSON أيضًا إلى المستدعي (بحد أقصى 64 MiB)، ويحرّر `neverd_free_string` كليهما. وتبلّغ العمليات المتزامنة على فهرس واحد بأنه «مشغول».

```sh
neverd modules inspect /path/to/modules.json
neverd modules validate /path/to/modules.json
neverd modules lookup /path/to/modules.json --module=kernel --symbol=KdDebuggerDataBlock
```

لا تفعل واجهة CLI سوى استدعاء هذه الدوال: يبلّغ `inspect` عن الإعلانات دون تجهيز المدخلات، ويجهّز `validate` المدخلات الفورية، ويجهّز `lookup` المصدر المستعلَم عنه فقط. ويعني رمز الخروج 0 النجاح أو العثور، و1 إعدادًا غير صالح أو عملية فاشلة، و2 استعلامًا ناجحًا بلا تطابق؛ ويذهب JSON إلى stdout والتشخيصات إلى stderr.

## هوية الملفات وعمرها

يقرأ التجهيز بايتات مصدر محدودة ويحتفظ بنسخ خاصة للقراءة فقط، فيتشارك التحليل وقراءات الرموز المؤجلة والتنفيذ المستقبلي لقطة واحدة. ولا يغيّر استبدال ملفات المستدعي أي رصد جرى تجهيزه، وتُحذف النسخ مع آخر رصد. ويوفّر `ModuleImage` البايتات الأصلية و`BinaryImage` غير القابلة للتغيير وهويات SHA-256 ومزوّد التنقيح، ولا يملك أي كائن للضيف أو العملية أو الجلسة أو CPU أو نظام التشغيل، بينما يوفّر `ModuleInstance` الارتباطات الخاصة بالتنفيذ. وعلى المستدعين تسلسل العمليات؛ ولا تُنفَّذ أي مكتبة للمضيف ولا يُنزَّل أي ملف.

## ملفات التنقيح الصريحة

يختار `debug.kind` أحد `pdb` أو `dwarf` أو `map`. وبلا إعلان تكون الوحدة صورة فقط، ولا تُبحث مسارات البناء ولا الملفات المجاورة أبدًا. والملف المرافق المُعلَن مرجعي ولا يتراجع أبدًا إلى صيغة أخرى: يستخدم PDB محمّل هوية PE/PDB المشترك، ويحتفظ DWARF المنفصل بالثقة في الملف المرافق، ويقدّم MAP أسماء دون ادعاءات موثَّقة عن ABI أو التخطيط. وينشر `attachDebug(id, input)` رصدًا جديدًا يتشارك اللقطة الثنائية، ولا يغيّر الإلحاق الفاشل شيئًا. ويعيد `lookupSymbol()` عنوان صورة أصلية ونوع الرمز، لا عنوان ضيف مختارًا ضمنًا، وتفشل الأسماء الملتبسة. ولا تجيز أسماء الرموز ولا وجود التنقيح التنفيذ الأصلي أبدًا.

## الفحص والحدود

لا يجسّد `inspect()` و`moduleSetJSON()` المدخلات المؤجلة أبدًا، ويبلّغان عن المسارات وسياسة التحميل وحالة التجهيز والأحجام والتجزئات والصيغة والأساس الأصلي وهوية CodeView وقدرات المزوّد. ويعني `debug_loaded` أن المزوّد حُمِّل، بينما ينطبق `debug_identity_verified` حاليًا على PDB مطابق فقط. والقيم الافتراضية 256 وحدة، و256 MiB لكل صورة، و512 MiB لكل ملف تنقيح، و1 GiB من بايتات المصدر المحتفظ بها، و1000000 رصد رموز لكل استعلام؛ ويمكن لـ `limits` ضبط حدود منتهية حتى سقوف المخطط، ويُحدَّد JSON الإعداد بـ 2 MiB.

## نُسخ وحدات التنفيذ

توفّر `NeverDEmulationModules` الكائنات `ModuleBindings` و`ModuleBinding` و`ModuleInstance` ومسار طلبات الموارد المشترك، دون اعتماد على Windows. ويسمّي الارتباط موردًا واحدًا ومعرّف نسخة واسم ضيف ونطاقًا وفضاء عناوين وأساسًا ومدى اختياريين؛ والإعلان عنه لا يقرأ أي ملف. ويجهّز `materialize(batch, builder)` كل رصد وكل خطة تعيين قبل نشر RAM وحالة النسخ والتصديرات معًا، ويتيح `adopt(batch, validator)` لبيئة تثبيت أرصاد فوق تعيينات تملكها أصلًا. ولا يوجد محمّل نظام تشغيل افتراضي: فإعادة التوطين والاستيرادات والامتيازات ومعرفة بيانات وقت التشغيل على عاتق باني المستدعي. وعنوان التصدير الناتج عن `lookupSymbol(instance, name)` أو `lookupExport` بيانات وصفية فقط ولا يمنح إذن قراءة أو تنفيذ.

## طلبات الموارد والنشر

تنشئ `requestModule` و`requestDependency` و`requestAddress` طلبًا معلّقًا واحدًا لكل مالك ارتباطات. ولا يسمّي معرّف الوحدة إلا نطاق مُعلَن غير معيَّن يغطي الوصول، ويبقى العنوان المجهول `UnmappedCandidate` دون اسم ملف مخمَّن، ولا تُعاد تسمية الذاكرة المعيَّنة بالكامل، بما فيها إخفاقات الحماية، وحدةً مفقودة أبدًا. ويتحقق `supply(token, batch, builder)` من المالك والإصدار والتسلسل قبل أي إدخال أو إخراج للملفات؛ ويحتفظ التوريد الفاشل بالطلب والحالة، ويستهلك الناجح الرمز مرة واحدة، ولا تُستبدل النسخ المعيَّنة أبدًا. ويشغّل `resolveModuleRequest` مُحلِّلًا مرة واحدة عند حدّ إيقاف ولا يبدأ تنفيذًا ولا ينزّل ملفات ولا يبحث في مجلدات المضيف. ويتيح `ModulePublicationPreparer` و`ModuleMappingFinalizer` للمحوّل تجهيز البيانات الوصفية وربط الدفعة كلها، ويعلّم `ModuleExport::Forwarded` هدفًا خارجيًا تحلّه البيئة، وينشر `AddressSpace::prepareMappings` الحقوق النهائية دون تعيين مؤقت قابل للكتابة، بينما لا ينشر أي تجهيز فاشل للمصدر أو الربط أو الرقعة شيئًا.

## إيقافات CPU الموثَّقة للموارد

`BackendHooks::ResourcePause` سياسة قبول اختيارية ونقية لا يجوز أن تجري إدخالًا أو إخراجًا للملفات ولا أن تحلّ الوحدات ولا أن تنفّذ CPU. ولا ينشر التحقق النهائي للواجهة الخلفية إلا `ExecutionExitKind::ResourcePause` مصنَّف يأتي لاحقًا، ويسجّل `ResourcePause` العطل والوصول و`ResumePC` الفعلي ونوع إعادة التشغيل وقناع الأذونات المطلوبة كاملًا. ويقبل المحوّل البرمجي Unicorn x64 حدود جلب التعليمات وتحميلات الأعداد الصحيحة القياسية MOV/MOVZX/MOVSX/MOVSXD وتكرارات `REP MOVSB` الدقيقة، وتحتفظ الصيغ الأخرى بسلوكها الحالي. وما دام الإيقاف المؤقت معلّقًا تُرفض تعديلات CPU واللقطات، ويحتفظ `ExecutionSession::acknowledgeResourcePause()` بعدّاد برنامج متابعة إلزامي يجب أن يستخدمه التشغيل التالي. ويُنهي `ExecutionEnvironment::prepareExecution` بيانات المحوّل الوصفية، ويحدّث `ExecutionEnvironment::prepareCPUEntry` إسقاطات نظام التشغيل لذاكرة RAM المثبَّتة قبل كل دخول إلى CPU، ويضيف `SessionModelHooks` حدّ قبول مستقلًا لنظام التشغيل عبر `Stop` و`Emulate` و`Defer`.

يدعم Unicorn على ARM64 استئناف جلب تعليمات محاذاة أو إعادة تحميل عدد صحيح واحد بمحاذاة طبيعية من عائلتي LDR وLDUR من دون تحديث سجل العنوان الأساسي.

## سياسة الوقت عبر الإيقافات المؤقتة

يحتفظ `ExecutionBudget::create()` بسياسة الموعد النهائي المطلق، ويحتسب `createWithTimePolicy(..., ExecutionTimePolicy::ActiveWork)` العمل الفعلي التراكمي عبر نطاقات `enterWork()`، فلا تكلّف الفترات الموقوفة شيئًا. وتستمر أرصدة التعليمات والأحداث ولا تُعاد تعبئتها أبدًا. وهذا ليس حدًّا صارمًا بساعة الحائط لاستدعاءات المضيف الاعتباطية.

## واجهة C API للتنفيذ المستمر

يوفّر [`NeverDCAPIExecution.h`](../../include/neverd/sdk/NeverDCAPIExecution.h) خمسة عشر تصديرًا للتنفيذ مستقلة عن جلسات التحليل. وتحتوي البنية `neverd_execution_options_v1` بحجمها الدقيق على `struct_size` ومقبض `module_set` صالح و`configuration_json` الإلزامي، ويحتفظ التنفيذ بحالة مصدره بعد أن يدمّر المستدعي ذلك المقبض. وللإعداد كائن `environment` صريح إضافة إلى عناصر تحكم `run` و`bindings` الاختيارية. ويقبل النوع `buffer` بايتات تعليمات وبيانات يقدّمها المستدعي دون محمّل نظام تشغيل. يفعّل [`linux-kernel`](../linux-kernel.md) تشغيل دوال النواة والوحدات. يؤدي اختيار نوع غير معروف إلى خطأ.

```json
{
  "environment": {
    "kind": "buffer",
    "cpu": {"backend": "unicorn", "architecture": "x86_64"},
    "memory_limit": 1048576,
    "entry": "0x10000",
    "stop_pc": "0x10001",
    "stack_pointer": "0x80f00",
    "regions": [
      {"address": "0x10000", "size": 4096, "permissions": "rx", "bytes_hex": "9090"},
      {"address": "0x11000", "size": 4096, "permissions": "rx", "bytes_hex": "4889c84801d0c3"},
      {"address": "0x80000", "size": 4096, "permissions": "rw"},
      {"address": "0xa0000", "size": 4096, "permissions": "rw"}
    ],
    "invocation": {"stack_base": "0xa0000", "stack_size": 4096, "return_pc": "0x10001"}
  },
  "run": {"pause_stages": ["stopped"]}
}
```

المناطق نطاقات RAM غير فارغة ومحاذاة للصفحات ومنفصلة داخل حدّ الذاكرة، وتحتوي `permissions` فيها على أحرف `r/w/x/u` غير مكررة، ويهيّئ `bytes_hex` بادئة محدودة. ويعيّن الإنشاء ذاكرة RAM الأولية لكنه لا ينفّذ شيئًا. ويُنتج بلوغ `stop_pc` المرحلة `stopped` إن كانت مختارة، وتحتاج الخطة الاختيارية للاستدعاء المنتهي إلى `stack_base` و`stack_size` و`return_pc`.

| العمليات | العقد |
|---|---|
| `create_v1` و`destroy` | الاحتفاظ بحمل عمل واحد أو تحريره؛ وتفشل الهويات القديمة أو من نوع خاطئ |
| `run_json` | دفع التشغيل إلى حدثه التالي؛ والضيف الفاشل تقرير صالح، أما فشل API فيعيد NULL |
| `state_json` و`request_pause` | يمكن استدعاؤهما أثناء التشغيل؛ والإيقاف المؤقت تعاوني |
| `resume` | من Paused إلى Ready دون تنفيذ ودون إعادة تعبئة الحصة |
| `inspect_json` و`instances_json` | لقطات في حالة الإيقاف للحالة وللنسخ المنشورة |
| `declare_binding_json` و`supply_json` | إعلان نسخة واحدة أو توريد الرمز المحتفظ به |
| `invoke_json` | تثبيت استدعاء محدود بـ ABI صريح |
| `read_memory` و`write_memory` | مخازن محدودة يملكها المستدعي؛ وترفض عمليات التشغيل المنتهية الكتابة |
| `lookup_symbol_json` | إعادة عنوان الضيف لنسخة معيَّنة؛ وعدم وجود تطابق يبقى نجاحًا |
| `command_json` | التحقق من مغلف أمر واحد وتمريره عبر الأوليات نفسها |

تحمل كل أسماء العمليات البادئة `neverd_execution_`. وتُستعار المدخلات أثناء الاستدعاء، وتكون الأخطاء ونتائج JSON سلاسل يملكها المستدعي يحرّرها `neverd_free_string`. وتعيد العمليات المتزامنة الأخرى، ومنها destroy أثناء استدعاء، «مشغول»، بينما يتجاوز `state_json` و`request_pause` حارس الانشغال. ولا تغيّر إضافة مصدر عبر واجهة الوحدات أي نسخة ضيف ولا تستأنف أي CPU. ولا يقبل معيِّن المخزن إلا صورًا بعنوان ربط ثابت دون استيرادات أو إعادة توطين أو طلبات إعادة تأسيس، وتعود سياسة نظام التشغيل لإعادة التوطين والاستيراد والنماذج إلى محوّلات تُسجَّل على حدة. وعند تعطيل محاكاة CPU تبقى التصديرات قابلة للربط وتبلّغ بأن التنفيذ معطّل (انظر [تعليمات البناء مع تعطيل الميزة](../testing.md#runtime-module-resources-and-persistent-buffers)).

## واجهة CLI للتنفيذ التفاعلي

```powershell
neverd execution E:\lab\execution.json --modules=E:\lab\modules.json
```

تُصدر واجهة CLI سجلًّا `created` بلقطتها الأولية الموقوفة، ثم تقرأ أمر JSON واحدًا لكل سطر من stdin؛ و`--modules` اختياري. ويحتاج كل أمر إلى `id` غير فارغ و`op`، وتحمل الاستجابة ذلك المعرّف و`schema_version: 1` و`ok: true` وكائن `result`. ولا تُستخدم المعرّفات إلا لمطابقة الاستجابات ولا تحلّ أبدًا محل رمز طلب المورد. وتُصدر العملية الفاشلة `ok: false` وسلسلة `error` وتُبقي حمل العمل. وتمرّر واجهة CLI البايتات الأصلية إلى `neverd_execution_command_json`، فلا يتولى القبول والتوزيع إلا SDK.

| `op` | الحقول الإضافية |
|---|---|
| `state` و`pause` و`resume` و`run` و`inspect` و`instances` و`modules` و`quit` | لا شيء |
| `declare` | `binding`: كائن نسخة وحدة واحد |
| `supply` | `supply`: `token` المحتفظ به ودفعة `bindings` |
| `invoke` | `invocation`: كائن الاستدعاء المنتهي الموصوف أدناه |
| `read` | `address` و`size` |
| `write` | `address` و`bytes_hex` |
| `lookup` | `instance_id` و`symbol` |
| `module_add` و`module_revise` | `module`: مدخل المصدر نفسه في C API للوحدات |
| `module_debug` | `module_id` و`debug`: واصف الملف المرافق الصريح |

أرسل كل أمر تابع بعد استلام الاستجابة السابقة:

```json
{"id":"run-1","op":"run"}
{"id":"inspect-1","op":"inspect"}
{"id":"call-1","op":"invoke","invocation":{"entry":"0x11000","abi":"win64","arguments":[{"value":40},{"value":2}]}}
{"id":"call-run-1","op":"run"}
{"id":"quit-1","op":"quit"}
```

مع الإعداد أعلاه تجمع دالة Win64 القياسية الخام وسيطيها وتعيد 42. وعند حدث `awaiting_resource` أضف المصدر أو صحّحه، وأرسل `supply` بالرمز الدقيق للحدث وبارتباطات صريحة، ثم أرسل `run` آخر.

يُنفَّذ `run` واحد على عامل حتى يبقى `state` و`pause` متاحين، ما يعني أن الاستجابات قد تصل بغير ترتيبها ويجب مطابقتها بالمعرّف. ويطلب `quit` أو EOF إيقافًا مؤقتًا تعاونيًا ويحرّر المقبضين، دون استئناف أو إعادة محاولة ضمنيين. ويعني رمز الخروج 0 جلسة نقل ناجحة، فاقرأ نتيجة الضيف من `result.state`؛ وتنتهي أخطاء البدء أو الإدخال والإخراج بالرمز 1، وتجعل أخطاء الأوامر القابلة للاستدراك الجلسة تنتهي بالرمز 2 عند انتهائها.

## بروتوكول JSON المشترك للتنفيذ

مرمِّز C++ [`ExecutionRunJSON`](../../include/neverd/emulation/ExecutionRunJSON.h) في `NeverDEmulationWorkload` هو حدّ البروتوكول المشترك بين C API المستمرة وواجهة CLI، ولا يفكّ `executionRunOptionsFromJSON` إلا خيارات التحكم.

```json
{
  "limits": {
    "instructions": "200000000",
    "events": "1000000",
    "timeout_microseconds": "10000000"
  },
  "time_policy": "active_work",
  "instruction_quantum": 100000,
  "pause_stages": ["after-entry"],
  "memory_transfer_limit": 1048576,
  "enable_resource_pauses": true,
  "pause_unknown_addresses": true
}
```

سياسة الوقت هي `active_work` أو `absolute_deadline`، ولا يُنشئ فكّها ميزانية ولا يعيد ضبطها. ويقبل `executionSupplyFromJSON` الحقلين `token` و`bindings` بالضبط، ويتألف الرمز من `owner` و`version` و`sequence`. ويتطلب `guestInvocationFromJSON` نقطة دخول صريحة وABI قياسية، هي `win64` أو `linux_kernel_i386`، `sysv_amd64` أو `aapcs64`: فـ `instance_id` الفارغ يختار عنوان ضيف مطلقًا، والقيمة غير الفارغة تجعل `entry` عنوانًا نسبيًا RVA، وتستخدم مؤشرات المخازن `buffer` مع `offset` اختياري. وكل المدخلات لا تتجاوز 2 MiB؛ وتفشل الحقول المجهولة أو المكررة والأعداد الكسرية وفيض uint64 صراحةً، وتقبل الحقول غير الموقَّعة أعدادًا صحيحة JSON أو سلاسل عشرية/`0x`. وتعيد المرمِّزات `schema_version: 1` وتكتب كل قيمة uint64 سلسلةً سداسية عشرية.

## حمل العمل المستمر والبيئة

يحتفظ [`ExecutionRun`](../../include/neverd/emulation/ExecutionRun.h) بوحدة CPU واحدة و`ExecutionSession` والميزانية وجدول نسخ الوحدات و[`ExecutionEnvironment`](../../include/neverd/emulation/ExecutionEnvironment.h). وتملك البيئة كائنات نظام التشغيل القانونية وحالة الطور، ولا ينفّذ CPU إلا كائن التشغيل، فلا يجوز للبيئة استبدال الخطّافات ولا تشغيل حلقة CPU أخرى ولا الإقرار بإيقافات الموارد. ويتحقق كائن التشغيل عند الإنشاء من جرد المراحل ومن `PauseStages` الخاصة بالمستدعي، ولا يُوقِف `StageBoundary` مؤقتًا إلا إذا اختير. ودورة الحياة المتزامنة كما يلي:

- ينشئ `create` البيئة مرة واحدة ويعيد `Ready`.
- يتطلب `run` الحالة `Ready` ويعيد حدثًا من `Paused` أو `AwaitingResource` أو `Completed` أو `Failed`.
- يحوّل `resume` الحالة `Paused` إلى `Ready`.
- يحوّل `supply(token, bindings)` أو `resolve` الناجح الحالة `AwaitingResource` إلى `Ready` دون تنفيذ تعليمات الضيف.
- ترفض `Completed` و`Failed` الاستئناف والتوريد وتعديل ذاكرة الضيف.

يحتفظ تجهيز الملف الفاشل بالإجراء المعلّق وبالطلب، فلا يكرّر تصحيح المدخل عملًا مكتملًا. ويُقرّ الإصلاح الناجح بالإيقاف ويتابع من `ResumePC`، ويُبقي المدخل أو الرمز غير الصالح الطلب لإعادة المحاولة، وتُنهي الإخفاقات غير القابلة للاسترداد والميزانيات المستنفدة التشغيل. و`state` و`requestPause` آمنان للخيوط، ويتطلب أي استدعاء آخر تسلسلًا من المستدعي.

## استدعاءات الضيف المنتهية في مرحلة مختارة

يبدأ `ExecutionRun::invoke(GuestInvocationRequest)` استدعاءً أثناء التوقف المؤقت في مرحلة مختارة ويعيد `Ready` دون تنفيذ تعليمات؛ ثم تدفعه `run` وتوريد الموارد وإيقاف المستخدم المؤقت و`resume`. ويحدّد الطلب `IntegerCallingConvention` صريحة، و`Entry` ضيف مطلقة أو `InstanceID` مع RVA، ووسائط قياسية، ومخازن محدودة، وحدودًا منتهية، ولا يُخمَّن أي عنوان ملف ولا ABI. ويوفّر `planInvocation` في البيئة مكدّس RAM خاصًا معيَّنًا مسبقًا وحدّ عودة قابلًا للتنفيذ، ويدخل `beginInvocation` إطارًا متداخلًا، وعند العودة المحجوزة يستعيد `finishInvocation` الملكية. ثم يعيد كائن التشغيل `Paused` مع `InvocationComplete` و`GuestInvocationResult` الذي يحوي القيمة القياسية المعادة والمخازن والمحاسبة. ويُنهي الفشل بعد التثبيت أو العودة غير المتوازنة أو الحد المستنفد أو عطل الضيف النهائي حمل العمل بدل استعادة لقطة CPU أقدم.

## التحقق

ابنِ بـ `NEVERD_ENABLE_CPU_EMULATION=ON` و`NEVERD_ENABLE_DRIVER_EMULATION=OFF` لاختبار حدّ CPU المستقل. وتغطي `NeverDModuleTests` و`NeverDModuleCAPITests` موارد الملفات وحدّ C النقي، وتغطي `NeverDExecutionRunTests` و`NeverDExecutionRunJSONTests` و`NeverDExecutionCAPITests` الاستئناف والاستدعاءات المنتهية والقبول الصارم لـ JSON، وتغطي `NeverDExecutionCAPIDisabledTests` و`NeverDExecutionSDKDisabledTests` البنى المعطّلة. ولا تثبت هذه الفحوص وجود بيئة نظام تشغيل ولا بيئة تشغيل Ring3.
