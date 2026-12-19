**اللغات**: [English](../analysis-sections.md) | [简体中文](../zh-CN/analysis-sections.md) | [繁體中文](../zh-TW/analysis-sections.md) | [日本語](../ja/analysis-sections.md) | [한국어](../ko/analysis-sections.md) | [Français](../fr/analysis-sections.md) | [Deutsch](../de/analysis-sections.md) | [Español](../es/analysis-sections.md) | [Italiano](../it/analysis-sections.md) | [Русский](../ru/analysis-sections.md) | [العربية](analysis-sections.md)

[← فهرس التوثيق](README.md)

# إضافة شيفرة أو بيانات إلى صورة التحليل النشطة

> تلخّص هذه الصفحة [الدليل الإنجليزي](../analysis-sections.md). وهي تحتفظ بالنموذج وسير العمل في بيئة العمل وواجهة C ABI مع مثالها والحدود وعمليات العامل وCLI وأوامر التحقق؛ أما سرد انحدار القائمة والتفاصيل الدقيقة للذاكرات المؤقتة والحفظ فتبقى في الدليل الإنجليزي.

تربط أقسام التحليل بايتات يوفّرها المستدعي بصورة أصلية محمّلة. وهي تعيد استخدام مقاطع `BinaryImage` وأقسامها ورموزها، ثم فك الترميز الحالي وتحليل الدوال وخط LowIR → MedIR → HighIR → HighC، فتبقى الواردات والرموز والمتغيرات العامة الأصلية في الصورة نفسها. ولا يتدخل أي تحويل إلى LLVM IR ولا مفكك ترجمة جديد.

هذه عملية على قاعدة بيانات التحليل: فهي لا تعيد كتابة ترويسات PE/ELF/Mach-O ولا ترقّع الدوال الأصلية ولا تنقل الشيفرة الآلية المقدَّمة ولا تصدّر ملفًا ثنائيًا معدَّلًا قابلًا للتشغيل. ويجب على المنتِج ترميز بايتاته للعنوان الافتراضي المطلوب، بما في ذلك المراجع النسبية إلى PC؛ ويسجّل `source_address` المصدر المعلن، ولا يثبت التكافؤ مع الدالة المصدر.

## بيئة العمل

افتح ملفًا ثنائيًا أصليًا واختر **تحرير → إضافة قسم تحليل…**. حدّد ملفًا ثنائيًا خامًا، وأدخل عنوانًا افتراضيًا سداسيًا عشريًا غير مستخدم، واسم القسم، والأذونات (`r` أو `rw` أو `rx` أو `rwx`)، وصرّح اختياريًا بدالة واحدة تغطي البايتات. وعند النجاح تنتقل بيئة العمل إلى هناك، وتعمل العروض المعتادة لقائمة الدوال والتفكيك وCFG والشيفرة الزائفة بالمفتاح F5. وإذا فشل التحقق بقي الحوار مفتوحًا مع تشخيص المحرك؛ وتعطّل المحركات الأقدم الإجراء، ولا تستطيع المشاريع للقراءة فقط إضافة الأقسام أو إزالتها.

يكتب **حفظ** البايتات والتصريحات في `<input>.neverd/analysis-sections.json` مرتبطة بـ SHA-256 للمدخل الأصلي، ويضم **ملف → حزم قاعدة البيانات** هذا الملف المرافق إلى `.nddb`. وعند فتح المدخل أو المشروع تُستعاد الأقسام المحفوظة؛ ويؤدي تجزئة غريبة أو قسم مشوَّه إلى فشل الفتح دون استبدال الجلسة النشطة. وتبقى بايتات المدخل دون تغيير، وتتجاهل **إعادة تحميل ملف الإدخال** الإضافات غير المحفوظة.

## واجهة C ABI العامة

توجد التصريحات في `include/neverd/sdk/NeverDCAPISession.h` ويضمّنها `NeverDCAPI.h`:

```c
int neverd_analysis_section_add(neverd_session_t session,
                               const char *description_json,
                               const unsigned char *data, size_t data_size);
int neverd_analysis_section_remove(neverd_session_t session, const char *name);
const char *neverd_analysis_sections_json(neverd_session_t session,
                                        int include_data);
int neverd_analysis_sections_import_json(neverd_session_t session,
                                        const char *state_json);
```

تعيد الإضافة والإزالة **1 عند النجاح و0 عند الفشل**؛ اقرأ `neverd_last_error()` بعد أي فشل، وحرّر السلاسل المعادة بـ `neverd_free_string()`. ولا يُستعار مؤشر البايتات إلا أثناء الاستدعاء، ويجب تسلسل الاستدعاءات على الجلسة الواحدة مثل بقية تعديلات الصورة. وتصرّح إضافة واحدة بقسم وأي عدد من الدوال داخله بصورة ذرية. مثال لجلسة x64 محمّلة بالفعل:

```cpp
const unsigned char Code[] = {
    0xB8, 0x07, 0, 0, 0, 0xC3, // mov eax, 7; ret
    0xB8, 0x1F, 0, 0, 0, 0xC3  // mov eax, 31; ret
};
const char *Description = R"({
  "schema": "neverd.analysis-section.v1",
  "name": ".recovered",
  "address": "0x140100000",
  "permissions": "rx",
  "functions": [
    {"name": "restored_first", "offset": "0x0", "size": 6,
     "source_address": "0x140001000"},
    {"name": "restored_second", "offset": "0x6", "size": 6}
  ]
})";
if (neverd_analysis_section_add(Session, Description, Code, sizeof(Code))) {
  const char *C = neverd_decompile(Session, 0x140100000);
  // Display/use C, then release it. Normal disassembly and CFG APIs also work.
  neverd_free_string(C);
}
```

اختر عناوين لا تستخدمها الصورة الفعلية، واحذف `functions` في قسم البيانات. الأحجام أعداد بايتات موجبة، أما العناوين والإزاحات وعناوين المصدر فهي **سلاسل سداسية عشرية** تحفظ قيم 64 بت عبر JSON. ويجب أن تقع حدود الدوال ضمن البيانات المقدَّمة وألا تتداخل مع تصريحات أخرى.

يعيد الاستعلام `schema: "neverd.analysis-sections.v1"` ومصفوفة `sections`؛ ويكتسب كل قسم `size`، ويضيف `include_data` غير الصفري `data_hex` و`sample_sha256` في الجذر. أزل `size` و`data_hex` قبل تمرير وصف مصدَّر إلى الإضافة، ومرّر البايتات المفكوكة منفصلة. وتتحقق `neverd_analysis_sections_import_json()` من التصدير الكامل ومن SHA-256 لمصدره، ثم تستبدل الأقسام النشطة بصورة ذرية؛ وإذا كان قسم لاحق مشوَّهًا بقيت الصورة الحية دون تغيير. ولا تقرأ واجهة C ABI ملفات مرافقة ولا تكتبها أبدًا، فالحفظ صريح عند حدّ المستدعي أو العامل.

## التحقق والحدود

يشمل التحقق تعارضات الأسماء والنطاقات مع المقاطع والأقسام المعيَّنة، وفيض العناوين وعرض الهدف، وسلاسل الأذونات، وتعارضات الرموز، وحدود الدوال، وتعليمة أولى قابلة للفك؛ وتحتاج مداخل AArch64 إلى محاذاة أربعة بايتات. والبنى المدعومة هي **x86 وx64 وAArch64**، وتفشل البنى الأخرى صراحةً. وقد تصادف دالة اجتازت التحقق دلالات غير مدعومة لاحقًا، ويبلغ عنها التحليل العادي عبر أخطائه الحالية.

تسمح كل جلسة بما لا يزيد على 128 إضافة و64 MiB من البايتات المجسَّدة و4096 دالة معلنة، دون ملء ضمني بالأصفار ودون إزاحة في الملف الأصلي. ويقتصر الحذف على الأقسام المنشأة عبر واجهة API هذه. ويبلّغ استعلام الأقسام عن `materialized_sz` لهذه البايتات بمعزل عن `file_sz: 0`، فيميّز مستهلكو القائمة الشيفرة أو البيانات المضافة من التخزين غير المهيَّأ. وتُبطل التعديلات الناجحة الذاكرات المؤقتة لخط المعالجة والاكتشاف والسلاسل والبحث، ولا ينشر التحقق الفاشل أي تغيير في الصورة. ويُرفض ملف PDB أو DWARF أو MAP يتعارض مع قسم، وتبقى الجلسة دون تغيير.

## تكامل العامل والواجهة الرسومية

يعرض العامل ثلاث عمليات:

| العملية | الحمولة | النتيجة |
| --- | --- | --- |
| `analysis_sections` | `{}` | أوصاف أقسام مُرقَّمة الإصدار دون بايتات |
| `analysis_section_add` | وصف مع واحد بالضبط من `path` أو `data_hex` | بيانات وصفية محدَّثة |
| `analysis_section_remove` | `{"name":".recovered"}` | بيانات وصفية محدَّثة |

`path` مسار UTF-8 إلى البايتات الخام، حتى حدّ الجلسة وخارج IPC، بينما يظل السداسي العشري المضمَّن خاضعًا لحدّ الإطار الحالي البالغ 8 MiB. وتستخدم الدوال المجمّعة مصفوفة `functions` نفسها في C ABI. وتتطلب الإضافة والإزالة جلسة كتابة وتنشران مراجعة واحدة، وتُبقي الرفضات المراجعة كما هي. ويبلّغ `metadata.analysis_sections_supported` عن دعم المحرك، فتحتفظ المحركات الأقدم بعمليات التصفح لديها. ويستخدم المستدعون من جانب الواجهة الرسومية `Session::addAnalysisSection()` و`Session::removeAnalysisSection()`.

تحمل لقطات التحليل في الخلفية الإضافات النشطة، ومنها الشيفرة غير المحفوظة، إلى عامل التحليل للقراءة فقط بصيغة سداسية عشرية في إطار عامل واحد؛ وتتسبب الإضافات الأكبر من الإطار في فشل التحليل في الخلفية بالرمز `budget_exceeded` قبل ترميز أي بايت.

## CLI

تستخدم CLI المستقلة المكتبة نفسها والملف المرافق نفسه المستخدمين في بيئة العمل:

```powershell
neverd analysis-sections original.sys --json
neverd analysis-sections original.sys --add section.json --data restored.bin --json

# Each process restores saved sections before resolving names or addresses.
neverd sections original.sys --json
neverd funcs original.sys --json
neverd disasm original.sys --func restored_first --json
neverd decompile original.sys --func restored_first
neverd cfg original.sys --func restored_first --json

neverd analysis-sections original.sys --remove .recovered --json
```

`section.json` هو الوصف `neverd.analysis-section.v1` المعروض أعلاه. وبلا خيارات تعديل يسرد الأمر الإضافات؛ وتحتاج الإضافة إلى وصف وملف بايتات خام معًا، ولا يجتمع خيارا الإضافة والإزالة. وينشر التعديل الناجح الملف المرافق للمدخل بصورة ذرية، ويترك التعديل الفاشل الحالة المحفوظة دون مساس.

تحصل CLI على قفل كتابة المشروع **قبل** استعادة الحالة المحفوظة، فترفض التعديل ما دامت واجهة رسومية أو عامل يملك ذلك العقد؛ ولا تحتاج أوامر القراءة إلى عقد. ويبقى `.nddb` الموجود لقطته المحفوظة الخاصة، ولا ينشئه هذا الأمر ولا يعدّله.

## أوامر التحقق

تختبر `NeverDWorkerAnalysisSections` المكتبة المشتركة الحقيقية مباشرةً وعبر IPC، وتشغّل `NeverDGuiAnalysisSections` حوار إضافة القسم الإنتاجي على العامل الحقيقي، وتشغّل `NeverDAnalysisSectionsCLI` عمليات فرعية حقيقية للإضافة والسرد والإزالة على PE32 وPE64 وELF لمعماريتي x64 وAArch64.

```sh
python scripts/build.py build --target neverd-worker neverd-gui-analysis-section-tests
ctest --test-dir build -R 'NeverD(WorkerAnalysisSections|GuiAnalysisSections|GuiUnits|GuiQueries)$' --output-on-failure

python scripts/build.py build --target neverd neverd-worker
ctest --test-dir build -R '^NeverDAnalysisSectionsCLI$' --output-on-failure
```
