**اللغات**: [English](../plugin-host.md) | [简体中文](../zh-CN/plugin-host.md) | [繁體中文](../zh-TW/plugin-host.md) | [日本語](../ja/plugin-host.md) | [한국어](../ko/plugin-host.md) | [Français](../fr/plugin-host.md) | [Deutsch](../de/plugin-host.md) | [Español](../es/plugin-host.md) | [Italiano](../it/plugin-host.md) | [Русский](../ru/plugin-host.md) | [العربية](plugin-host.md)

[← فهرس التوثيق](README.md)

# مضيف إضافات العمليات NPH

> تلخّص هذه الصفحة [الدليل الإنجليزي](../plugin-host.md). وهي تحتفظ بالحدود وأوامر البناء والاختبار وامتداد قدرات العمليات وسطر الأوامر والحدود الحالية؛ أما قواعد المالكين وعقود الاستدعاء والدلالات الكاملة للخدمات والأحداث وجرد الاختبارات الداخلية فتبقى في الدليل الإنجليزي.

NPH هو بيئة التشغيل المستقلة عن Qt للمالكين والمهام لإضافات العمليات الخارجية. وواجهات C++ في `include/neverd/plugin` واجهات داخلية للمضيف وليست واجهة ABI ثنائية مستقرة للإضافات، وتحتفظ إضافات المحرك الأصلية وإضافات Python المضمَّنة بمحمّلاتها الحالية.

## الحدود

| الهدف | المسؤولية | الاعتماديات |
| --- | --- | --- |
| `neverd_plugin_host` | شجرة المالكين، والتنشيط المرحلي، وهويات التسجيل الدقيقة، وعقود الاستدعاء، والمهام، وأنابيب العمليات، وإنهاء العمليات الفرعية | C++20 وThreads وواجهات العمليات في نظام التشغيل |
| `neverd_plugin_protocol` | التحقق من البيان والمعاملات، وتوزيع الإجراءات، والتأطير، والمخرجات، والإيصالات | NPH وnlohmann JSON وتشفير نظام التشغيل (OpenSSL Crypto على Linux) |

لا تحمّل أي من المكتبتين محرك التحليل ولا Qt ولا LLVM. وتبقى دلالات الملفات الثنائية وتعديلات المشروع من اختصاص SDK والعامل. ويقبل التحقق من البروتوكول العروض النصية والجدولية والبيانية، إضافة إلى المخرجات ومرشحي أقسام التحليل؛ لكنه لا يثبّت أي مرشح في صورة المدخل.

تلتقط المهام سياق مشروعها ومعاملاتها وإعداداتها عند القبول. ويطبّق المحلّل المشترك القيم الافتراضية للإضافة وتفضيلات المستخدم وملف تعريف المشروع والتجاوزات الصريحة للاستدعاء بهذا الترتيب، ثم يتحقق من الإعدادات الفعلية كاملة. ويتبادل موفّر العمليات إطارات JSON بترميز UTF-8 محدودة الحجم ومسبوقة بالطول، وتربط واصفات المخرجات المسارات النسبية وملخصات SHA-256 بدليل إخراج المهمة.

## البناء والتحقق

يختبر بناء مستقل صغير المالكين والمهام دون تحميل المحرك:

```sh
cmake -S lib/plugin -B build-plugin-host -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-plugin-host --parallel 4
ctest --test-dir build-plugin-host --output-on-failure
```

ولا يبحث بناء CLI المستقل عن Qt ولا يبني محرك التحليل:

```sh
cmake -S tools/neverd-plugin-host -B build-nph -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
python3 scripts/build.py build-nph --parallel 4
ctest --test-dir build-nph --build-config Release --output-on-failure
```

## الخدمات والأحداث

`Services` و`Events` سجلّان للمضيف مستقلان عن Qt، ويكيّف `HostServices` سياق المشروع وعمليات الاستعلام الحالية لمستدعي الواجهة الرسومية وCLI وTools. وللخدمة معرّف ثابت وإصدار رئيسي دقيق عدد صحيح موجب وسياسة اتساق: `none` أو `project` أو `revision`. وتتعايش الإصدارات، ولا يرجع الحل أبدًا إلى إصدار رئيسي آخر. وربط الاستعلامات المدمج هو `analysis.<query-name>@1`، مثل `analysis.functions` و`analysis.disasm`، أما `project.context@1` فهو قراءة صريحة للحالة الحالية تعمل حتى بلا مدخل محمَّل.

وللأحداث معرّف وإصدار رئيسي دقيق. والمصادر المدمجة، وكلها بالإصدار 1، هي `project.context_changed` و`project.revision_changed` و`selection.changed` و`task.changed` و`plugin.installation_changed`. وليس للإشعارات أي عقد للإدامة أو الإعادة أو تأكيد التسليم.

### امتداد قدرات العمليات

يقبل بيان v1 الحالي تصريحات اختيارية `services` و`events`:

```json
{
  "services": [{"id": "project.context", "version": 1}],
  "events": [{"id": "task.changed", "version": 1}]
}
```

وهي تمدّد بيانًا كاملًا، ويتطلب كل مدخل `id` و`version` فقط. وتتيح التصريحات الاستدعاءات والاشتراكات، لا أذونات صندوق الرمل في نظام التشغيل. ويرسل الموفّرون إطارات `type:host` تحمل معرّف المهمة أو الطلب وعملية وحمولة كائن، وتستخدم الردود `type:host_reply`. ويجوز أن تحتفظ كل مهمة بما لا يزيد على 32 اشتراكًا نشطًا في الأحداث.

| العملية | الحمولة | حمولة الرد الناجح |
| --- | --- | --- |
| `services.list` | `{}` | واصفات `services` والإصدارات المعلنة في `missing` |
| `services.call` | سلسلة `registration` وقيمة `payload` | حمولة نتيجة الخدمة |
| `events.list` | `{}` | واصفات `events` والإصدارات المعلنة في `missing` |
| `events.subscribe` | سلسلة `registration` | سلسلة `subscription` |
| `events.unsubscribe` | سلسلة `subscription` | معرّف الاشتراك و`active:false`؛ وهي عملية متساوية الأثر |

ويتيح `Task` في Python الدوال `services()` و`service(id, version=1, **payload)` و`events()` و`subscribe(id, version=1)` و`next_event()` و`unsubscribe(id)`. ويعرض [مثال Host Observer](../../pluginsdk/common/examples/host-observer/README.md) المستقل الاكتشاف وقراءة السياق وتسليم الأحداث وتقريرًا مصدَّرًا.

## سطر الأوامر

جهّز مثال Workbench Explorer، ثم اعرض إجراءاته وشغّلها:

```powershell
python pluginsdk/gui/examples/workbench-explorer/prepare.py E:/plugins/workbench-explorer
neverd-plugin-host list E:/plugins/workbench-explorer/plugin-developer.json
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json context
neverd-plugin-host run E:/plugins/workbench-explorer/plugin-developer.json background
```

يحمل الخرج القياسي سجل JSON واحدًا؛ ويذهب التقدم والتشخيصات ومسار الإيصال إلى stderr. ورموز الخروج هي 0 للنجاح و1 لمهمة موفّر فاشلة أو منتهية المهلة و2 لأخطاء الإعداد أو البدء و130 للإلغاء. ويجب أن يكون `--output` دليلًا جديدًا؛ وبدونه تنشئ CLI دليلًا تحت `neverd-plugin-results`. وبلا عامل ومدخل لا يمكن تشغيل إلا الإجراءات التي سياقها المطلوب `none`. ويعمل البيان نفسه في الواجهة الرسومية أيضًا، بمخطط الأوامر والمعاملات وقواعد الإكمال نفسها.

ويمكن إدارة فهرس التثبيت دون واجهة:

```powershell
neverd-plugin-host plugins E:/plugins/catalog.json import E:/plugins/workbench-explorer/plugin.json
neverd-plugin-host plugins E:/plugins/catalog.json list
neverd-plugin-host plugins E:/plugins/catalog.json explain workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json disable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json enable workbench-explorer
neverd-plugin-host plugins E:/plugins/catalog.json remove workbench-explorer
```

وقراءة الفهرس لا تبدأ أي موفّر، وتحفظ عملية تفعيل فاشلة النية المطلوبة مع تشخيصها، وتُبقي الإزالة ملفات الموفّر. ويقبل `neverd-plugin-host tools <plugin.json> <tools.json> --output <new-directory>` عمليات resolve وcall وinspect وcancel وrelease بصيغة JSON Lines (انظر [Tools](tools-layer.md))؛ وتتطلب الكتابة في المشروع `--allow-project-writes` وأوامر معلنة.

## الحدود الحالية

تنفّذ هذه السلسلة استضافة إضافات العمليات الخارجية ومكتبة Tools المستقلة عن النماذج. وتبقى مفاوضة الحزم الأصلية وتسجيل تمريرات LowIR وMedIR وHighIR وموفّرو المشاريع الدائمون أعمالًا منفصلة. وتدير بيئة العمل بيانات العمليات ([إضافات العمليات للواجهة](gui-plugins.md)) ولا تكتشف فهارس Tools بعد.

يستخدم كلّ من NeverD Harness و`neverd-harness gateway --stdio` مكتبة Tools نفسها. في [مركز الأدوات](harness-tools.md) في `neverd-harness-gui`، أضف ملحق عملية أو خادم MCP عبر stdio، ثم امنح حق الوصول إلى Harness والعملاء الخارجيين كلًّا على حدة. لا يفحص أيّ منهما المشاريع تلقائيًا ولا يستورد الإضافات من جزء المهام في بيئة العمل.
