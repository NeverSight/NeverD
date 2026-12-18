**اللغات**: [English](../tools-layer.md) | [简体中文](../zh-CN/tools-layer.md) | [繁體中文](../zh-TW/tools-layer.md) | [日本語](../ja/tools-layer.md) | [한국어](../ko/tools-layer.md) | [Français](../fr/tools-layer.md) | [Deutsch](../de/tools-layer.md) | [Español](../es/tools-layer.md) | [Italiano](../it/tools-layer.md) | [Русский](../ru/tools-layer.md) | [العربية](tools-layer.md)

[← فهرس التوثيق](README.md)

# طبقة Tools: استدعاءات الإضافات المستقلة عن النماذج

> تلخّص هذه الصفحة [الدليل الإنجليزي](../tools-layer.md). وهي تحتفظ بالبنية وقواعد التسجيل والاستدعاء وسجل العمليات والبروتوكول بلا واجهة وأوامر التحقق؛ أما الدلالات التفصيلية للاستكمال والإلغاء والإيقاف فتبقى في الدليل الإنجليزي.

`neverd_tools` مكتبة C++20 تقع فوق NPH. تكتشف الأدوات، وتجمّد خطوة المستهلك، وتستدعي تسجيلات الإجراءات الدقيقة، وتحتفظ بسجلات العمليات، وتوجّه الاستدعاءات اللاحقة الصريحة. ولا تعتمد على Qt ولا على Harness ولا على عميل نماذج ولا على محرك التحليل، ويستخدم السجل كل من `neverd-plugin-host tools` و`neverd-harness`.

[مركز أدوات Harness وبوابة MCP](harness-tools.md) — دليل موحّد لخوادم MCP المحلية وإضافات العمليات، مع أذونات منفصلة لـ Harness والعملاء الخارجيين

```text
neverd-plugin-host tools / NeverD Harness / MCP gateway
                         ↓
                 neverd_tools
       frozen sets, policy, call IDs, continuations
                         ↓
              NPH Actions / ProcessActions
       owner registrations, leases, Tasks, Process, Protocol
                         ↓
           process plugin / MCP server / ND worker
```

## القدرات المنفَّذة

| القدرة | التنفيذ الحالي |
| --- | --- |
| تسجيل الأدوات | مورد مالك في NPH ورمز إجراء دقيق؛ ويؤدي التنشيط إلى نشر كل التسجيلات معًا |
| الاكتشاف | المخططات والقيم الافتراضية المحلولة والخدمات المطلوبة والأثر وصلاحية العمل بلا واجهة وسبب عدم التوفر |
| التنفيذ | إجراء متزامن أو غير متزامن، والتقدم، والفحص، والإلغاء التعاوني، والبيانات المتحقق منها والمخرجات |
| خطوات المستهلك المجمّدة | أجيال دقيقة للأداة والإجراء، والقيم الافتراضية، والإعدادات، وسياق المشروع |
| الاستكمالات | إجراء سابق صريح مع عملية أصل ناجحة محفوظة |
| إزالة التكرار | عملية حية واحدة لكل جلسة مستهلك وخطوة ومعرّف استدعاء |
| موفّر خارجي | فهرس `tools.json` اختياري يشير إلى إجراءات بيان عادية |
| مهيّئ المشروع | تقرأ CLI عبر العامل؛ وتستخدم أوامر إعادة التسمية المفعّلة صراحةً سجل المراجعات |

لا يكتشف جزء المهام في الواجهة الرسومية فهارس Tools بعد، وواجهات C++ العلوية هي واجهات مكتبة المضيف، وليست ABI أصلية مجمّدة للإضافات.

## التسجيل والتنفيذ

تتولى [plugin/Actions.h](../../include/neverd/plugin/Actions.h) و[plugin/ProcessActions.h](../../include/neverd/plugin/ProcessActions.h) و[tools/ToolRegistry.h](../../include/neverd/tools/ToolRegistry.h) و[tools/ProcessTools.h](../../include/neverd/tools/ProcessTools.h) على التوالي تصريحات الإجراءات، ومهيّئ الموفّرين، وسجل الأدوات، والتثبيت الذري للفهرس.

سجّل المعالجات بـ `Actions::add(owner, definition, handler, error)` والأدوات بـ `ToolRegistry::add({toolId, actionToken, continuationOf}, error)`. ولا يستطيع المستهلكون اكتشاف تعريف أو استدعاءه قبل تنشيط مكوّنه، ولا يسحب `failActivation` سوى تسجيلات ذلك المكوّن.

تلتقط `resolve(session, step, user, profile, error)` مجموعة أدوات واحدة غير قابلة للتغيير. ويطبّق محلّل NPH القيم الافتراضية، ثم تفضيلات المستخدم، ثم معاملات المشروع، ثم معاملات الاستدعاء الصريحة، ويتحقق من كل طبقة. وتكون مدخلات العمليات هي حقول v1 الحالية (منطقي وصحيح وسلسلة واختيار)، وتتسبب كلمات مخطط المخرجات المفتاحية غير المدعومة في فشل التسجيل.

تتحقق `call(set, exactToolToken, callId, parameters, parentOperation, error)` قبل استدعاء NPH من السياسة الحالية والخدمات المطلوبة والمالك والسياق الملتقط. والسياسة دالة يقدّمها المستهلك وتُفحص عند الحل ومرة أخرى عند القبول؛ ولا يستنتج المضيف أبدًا موافقة النموذج من نص الإضافة. وتتضمن الرموز هوية المضيف، فلا يمكن لاستبدال بالاسم نفسه أن يعيد توجيه مجموعة قديمة. وتعمل كل التعديلات والاستدعاءات الراجعة على تسلسل التحكم في NPH، وتنشر الخيوط الأخرى حالات الإكمال عبر مُرسِله.

## العمليات والإلغاء

- يُسجَّل المفتاح `(consumer session, step ID, call ID)` قبل تشغيل شيفرة الموفّر. وتكراره ببيانات مطابقة يعيد العملية الموجودة، وبيانات مختلفة تعيد `call_conflict`، ومفتاح جديد يبدأ عملية جديدة.
- تحمل معرّفات العمليات هوية تشغيل جديدة يجب أن يكررها كل طلب بلا واجهة، ويعيد السجل المفقود `outcome_unknown`. ولا تُعاد محاولة أي كتابة غير مؤكدة تلقائيًا.
- يحتاج الاستكمال إلى عملية أصل ناجحة من جلسة المستهلك نفسها، ويجب أن يظل السياق الأصلي مطابقًا؛ ولذلك يظل تقرير عند r0 قديمًا بعد تعديل عند r1.
- الإلغاء طلب: تبقى `cancelling` غير نهائية حتى ينتهي الموفّر وتصل ردود الأوامر المقبولة. وقد يكون لعملية ملغاة إيصال إعادة تسمية ناجح، ولا يُتراجع عن شيء.
- لكل مهمة عملية مؤشر أوامر خاص بها، ويظل العامل هو المرجع في تعارضات المراجعات والإيداعات الدائمة.
- `ProcessActions::shutdown(done)` غير متزامنة، فأبقِ مضيف NPH والمُرسِل ومهيّئ الخدمات حيّة إلى أن تكتمل.

## إضافة خارجية ومثال بلا واجهة

تفحص الحزمة المستقلة [Tool Roundtrip](../../pluginsdk/common/examples/tool-roundtrip/README.md) نافذة تعليمات نقطة الدخول، وتطبّق اسمًا جرت مراجعته عبر أمر إعادة التسمية الدائم في العامل، ثم تتحقق من الاسم المحفوظ بتقرير جديد.

```powershell
python pluginsdk/common/examples/tool-roundtrip/prepare.py E:/plugins/tool-roundtrip
python E:/plugins/tool-roundtrip/caller.py --host <bin>/neverd-plugin-host.exe `
  --worker <bin>/neverd-worker.exe --input E:/samples/test.exe `
  --function 0x140001000 --output E:/reports/tool-roundtrip-1
```

يفعّل المستدعي في المثال الكتابة في المشروع، فاستخدم نسخة قابلة للتخلص من المدخل: تتغير أسماء المشروع وسجله، بينما تبقى بايتات الآلة الأصلية كما هي. ولتضمين مستدعٍ آخر:

```text
neverd-plugin-host tools plugin.json tools.json --output <new-directory>
  [--worker <exe> --input <binary> --function <address> --address <address>]
  [--allow-project-writes]
```

السطر الأول من الخرج القياسي هو `event:ready` مع `runtime` و`context`. أرسل أسطر JSON إلى الدخل القياسي، في كل سطر `id` و`runtime` هذا و`op`:

| `op` | حقول الطلب الأخرى | النتيجة |
| --- | --- | --- |
| `resolve` | `session` و`step`، و`user` و`profile` اختياريان | `set` و`tools[]` و`context` |
| `plugins` | لا شيء | التصريحات المثبّتة والحالة المطلوبة والتشخيصات |
| `call` | `set` و`registration` و`call_id`، و`parameters` و`parent_operation` اختياريان | لقطة العملية في `value` |
| `inspect` | `operation` | لقطة محفوظة، أو غير معروفة |
| `cancel` | `operation` | الإلغاء مطلوب |
| `release` | `set` | المجموعة مُبطَلة؛ والعمليات محفوظة |

تستخدم الإشعارات `event:operation` و`value`، وتحتفظ الردود بالمعرّف `id` للطلب. ويوقف Ctrl+C أو EOF على الدخل القياسي المدخلات الجديدة ويلغي الموفّرين بينما تُستنزف الأوامر المقبولة. ويجب أن تكون أدلة الإخراج جديدة، وتحتوي أدلة العمليات على مخرجات متحقق منها وملف `receipt.json` ذري. وما زال الموفّرون يستخدمون البروتوكول v1 المؤطَّر؛ ولا يقبل نتيجة `data` أو رسائل `command` المعلنة سوى مهيّئ إجراءات العمليات، وتستخدم الردود `command_reply`.

## التحقق

استخدم [ملف NPH المستقل](plugin-host.md):

```text
python scripts/build.py build-nph --target neverd-plugin-host neverd-tools-tests neverd-tools-process-tests --parallel 4
ctest --test-dir build-nph --build-config Release -R "^(NeverDTools\.|NeverDPluginHost\.|NeverDPluginCLI$)" --output-on-failure --parallel 4
python tools/neverd-plugin-host/tests/tools_worker_test.py <host> <worker> <engine-library>
```

تستخدم `NeverDToolsWorker` المحرك الحقيقي وإضافة خارجية منسوخة وإيصالات إعادة تسمية فعلية وإعادة الفتح مع القراءة الراجعة، ويسجّلها CTest عند توفر عامل حقيقي. وWindows متحقق منه؛ أما مساري Linux وmacOS فما زالا بحاجة إلى تأهيل المنصة.
