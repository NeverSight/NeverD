**اللغات**: [English](../architecture.md) | [简体中文](../zh-CN/architecture.md) | [繁體中文](../zh-TW/architecture.md) | [日本語](../ja/architecture.md) | [한국어](../ko/architecture.md) | [Français](../fr/architecture.md) | [Deutsch](../de/architecture.md) | [Español](../es/architecture.md) | [Italiano](../it/architecture.md) | [Русский](../ru/architecture.md) | [العربية](architecture.md)

<!-- i18n-source: b3d2add07fb9650a7085a7d2cb75c6fb48b40734914d71ec4ed89ae64c0caf3f -->

[← فهرس التوثيق](README.md)

# بنية NeverD

يرسم هذا الدليل خريطة الشفرة التي يملكها NeverD: كيف يمر الملف الثنائي عبر المحرك، وأي مكوّن يملك كل قرار، وأين يُجرى التغيير. تحتفظ LLVM وCapstone وUnicorn ببنية خاصة بكل منها. العقود التفصيلية لكل تعليمة وصيغة وbackend موجودة في [تفاصيل البنية](architecture-details.md).

<a id="contents"></a>
<!-- i18n-section: contents -->
## المحتويات

- [حدود النظام](#system-boundary)
- [تمثيلات IR والمسارات](#ir-representations-and-routes)
- [خريطة المكوّنات](#component-map)
- [عقد الرفع الصارم](#strict-lifting-contract)
- [ملكية الصيغة وISA](#format-and-isa-ownership)
- [عمق الدعم والاختبار](#support-and-test-depth)
- [أين تعدّل](#where-to-edit)
- [تخطيط المجلدات](#directory-layout)
- [استبدال المصدر والكائن](#source-and-object-replacement)
- [تنفيذ CPU](#cpu-execution)

<a id="system-boundary"></a>
<!-- i18n-section: system-boundary -->
## حدود النظام

```mermaid
flowchart LR
  CLI["tools/neverd CLI"] --> CAPI["libneverd C API"]
  SDKUser["SDK user or plugin"] --> CAPI
  CAPI --> Session["sdk::Session"]
  Session --> Loader["format loader"]
  Loader --> Image["BinaryImage"]
  Image --> Pipeline["Pipeline"]
  Pipeline --> Low["LowIR"]
  Low --> Med["MedIR"]
  Med --> High["HighIR"]
  High --> HighC["structured C"]
  Med --> LLVM["LLVM IR"]
  LLVM --> LLVMOut["LLVM IR or LLVM-derived C"]
  LLVM --> Codegen["target codegen"]
  Codegen --> Rewriter["PE / ELF / Mach-O rewriter"]
  Rewriter --> Patched["patched binary"]
```

يصل كل عميل إلى المحرك عبر واجهة C العامة في `include/neverd/sdk/NeverDCAPI.h`. يحلّل CLI في `tools/neverd` الأوامر وينشئ `neverd_session_t`. توجد حالة المحرك في `lib/sdk/capi/SessionImpl.h`. يختار `neverd_session_load` محمّلاً ويبني `BinaryImage`، وتشغّل عمليات IR الملف `lib/pipeline/Pipeline.cpp` عند الطلب. يربط الملف التنفيذي `neverd` المكتبة `neverd_shared`، التي تُبقي أرشيفات المكوّنات وتبعيات LLVM وCapstone خاصة.

ترسل منضدة Qt كتابات المشروع والتصفح إلى `neverd-worker` واحد، وتشغّل قراءات المصدر وIR والرسم في عاملين للقراءة فقط كحد أقصى يمكن التخلص منهما. يستخدم جميع العمال واجهة C نفسها، فلا يضيف هذا الفصل دلالات محرك منفصلة. راجع [منضدة سطح المكتب](gui.md).

تقع سياسة وقت البناء عند حد الملف التنفيذي:

- يختار `cmake/NeverDMimalloc.cmake` مخصّص العملية. تستخدم `libneverd` والإضافات وأرشيفات المكوّنات مخصّص المضيف، وتحتفظ التطبيقات التي تضمّن SDK بمخصّصها.
- يملك `cmake/NeverDPerformance.cmake` مزوّدي التسريع. تصل المكوّنات إلى مجدول oneTBB المشترك عبر `neverd_task_scheduler`.
- يحلّ `cmake/NeverDForks.cmake` فروع تبعيات NeverSight عبر `scripts/build.py` قبل كل بناء ويجمّد لقطة مصدر واحدة للتجميع.

<a id="ir-representations-and-routes"></a>
<!-- i18n-section: ir-representations-and-routes -->
## تمثيلات IR والمسارات

| المرحلة | الغرض | المالك |
|-------|---------|-------|
| **LowIR** | عمليات `NdOp` محايدة للمعمارية، والكتل الأساسية، وCFG وجداول القفز | `lib/ir/low` |
| **MedIR** | الأنواع واتفاقيات الاستدعاء ونموذج الذاكرة والمكدس والأعلام وتدفق بيانات شبيه بـ SSA | `lib/ir/med` |
| **HighIR** | تعبيرات مهيكلة وتدفق تحكم لشفرة C مقروءة | `lib/ir/high` |
| **LLVM IR** | التحسين وC المشتق من LLVM وتوليد الشفرة وإعادة كتابة الملف الثنائي | `lib/backend/llvm` |

`LowIR -> MedIR` مشترك. بعد ذلك يعتمد المسار على الأمر:

- يستخدم فك الترجمة الافتراضي `MedIR -> HighIR -> C`، ويطبعه `lib/backend/c/HighC`.
- تستخدم `lift` و`decompile --llvm` و`patch` المسار `MedIR -> LLVM IR` وتتخطى HighIR. يطبع `lib/backend/c/LLVMC` لغة C من LLVM IR.
- `neverd fast-decompile` هو مسار منفصل في `lib/fast`. يعيد استخدام المحمّل والمفكك والـ lifters، لكنه لا يبني MedIR ولا HighIR. مخرجه للقراءة فقط.
- تخصّص مرحلة [استعادة مصدر المفسر](interpreter-recovery.md) التجريبية LowIR المرفوع بصرامة قبل MedIR. تبقى أدلتها منفصلة عن التعليمات الأصلية وشهادات التصحيح.

قد يمرّر البحث عن ترجمة سلسلةً واردة لتكون سلسلة التنسيق في استدعاء ذي عدد متغيّر من الوسائط. وعند استعادة معاملات الشيفرة المصدرية، يُسند إلى السلسلة دور الرسالة المحدّد في الدالة المستوردة. ولا يُستنتج نوع مستقل لوسيطة الاستبدال إلا في موضع الاستدعاء المطابق، إذا اتفقت سلاسل التنسيق المخصّصة للقراءة فقط التي يقدّمها المستدعون المباشرون ولم يكن هناك استخدام متعارض. وعند حفظ قيمة مؤقتًا في خانة خاصة على المكدّس، تُنسب استخداماتها إلى المعامل الأصلي من دون نقل ملكية التخزين إليه. ولا تثبت هذه الملاحظات صحة واجهة ABI الأصلية ولا تغيّر تصريح الدالة ذات العدد المتغيّر من الوسائط.

إذا كان من المحتمل أن المستدعي لم يوسّع البايت الأقل أهمية، يحتفظ HighIR عادةً بالعدد الصحيح بعد ترقيته عند مدخل الدالة. في دالة ELF غير مُصدّرة لمعمارية x86-64، يمكن تحديد نوع المعامل في المصدر بدقة أكبر إذا اقتصر اختبار التساوي على ذلك البايت ومرّرت الاستدعاءات المباشرة وسائط مختلفة وُسّعت بالطريقة نفسها. وقد يعكس متغير محلي بحجم بايت نتيجة تحميل وُسّعت بالإشارة أو بالأصفار. ولا يجوز للمقارنات أن تقرأ المتغير المحلي الأعرض بدلاً منه إلا بعد التحقق الكامل من حيوية القيم. تبقى قراءة الذاكرة الأصلية ولا تُضاف قراءة أخرى.

يفصل `PipelineOptions::allowsAnalysisRecovery` استعادة العرض عن المخرج الثنائي. قد تحتفظ مسارات العرض بأجسام مؤقتة، وتعلّمها LowIR وMedIR وHighIR بـ `AnalysisOnly`. يبقى التصحيح ورفع LLVM وتخصيص المفسر صارمين، فنجاح العرض لا يؤهّل دالة للتصحيح أو لمعالجة الاستثناءات الأصلية.

<a id="component-map"></a>
<!-- i18n-section: component-map -->
## خريطة المكوّنات

كل مكوّن أرشيف ساكن ينشئه `add_neverd_component_library`. تعكس الترويسات العامة هذه المجلدات تحت `include/neverd`.

<a id="core-pipeline"></a>
<!-- i18n-section: core-pipeline -->
### pipeline الأساسي

| المجلد | المسؤولية |
|-----------|----------------|
| `lib/loader` | اكتشاف الصيغة، وتحميل PE/COFF وELF وMach-O، و`BinaryImage` واكتشاف الدوال |
| `lib/decode` | فك Capstone والفك الأصلي، والتوجيه إلى الـ lifters |
| `lib/lift` | دلالات تعليمات مكتوبة يدويًا لكل ISA |
| `lib/ir` | الأنواع المشتركة وLowIR وMedIR وHighIR والـ intrinsics |
| `lib/pipeline` | اكتشاف الدوال وتنسيق كل مسار IR |
| `lib/backend/c` | عرض HighC وLLVMC، إضافة إلى صياغات C++ وRust وGo |
| `lib/backend/llvm` | خفض MedIR إلى LLVM |
| `lib/backend/codegen` | توليد الشفرة، وتصحيح PE/ELF/Mach-O وإعادة الكتابة في المكان |
| `lib/pass` | تمريرات تحويل LLVM IR والتبسيط والإخفاء |
| `lib/fast` | نموذج قيم فك الترجمة السريع والعارض |
| `lib/sdk` | واجهة ABI العامة بلغة C والجلسات والاستعلامات والاستمرار والإضافات؛ يجمع المحرك في `libneverd` |
| `lib/support` | مساعدات مشتركة وSHA-256 |

<a id="types-symbols-and-libraries"></a>
<!-- i18n-section: types-symbols-and-libraries -->
### الأنواع والرموز والمكتبات

| المجلد | المسؤولية |
|-----------|----------------|
| `lib/debug` | معلومات تنقيح DWARF وPDB وخريطة الرابط |
| `lib/types` | مكتبة الأنواع المحلية واستيراد أنواع PDB وعرض الأنواع |
| `lib/sigs` | تحليل التواقيع وقواعد البيانات والمطابقة |
| `lib/libc` | نماذج استدعاء إجراءات مكتبة C |

راجع [حد الأنواع المحلية](../architecture-details.md#local-types-boundary) و[مكتبات أنواع Microsoft Windows](../microsoft-windows-types.md) و[تواريخ مكتبات الأنواع القابلة لإعادة الإنتاج](../type-generation-reproducibility.md).

<a id="analysis-and-proofs"></a>
<!-- i18n-section: analysis-and-proofs -->
### التحليل والبراهين

| المجلد | المسؤولية |
|-----------|----------------|
| `lib/analysis/core` | التحليل المشترك والنطاقات المنتهية وتنسيق البراهين |
| `lib/analysis/llvm` | استيراد LLVM والتكافؤ العددي واستعادة الحلقات |
| `lib/analysis/arch` | محولات استعادة خاصة بـ ISA؛ استعادة المفسر الأصلية منفّذة لـ x64 فقط |
| `lib/analysis/bytecode` | التحقق من البايت كود الخارجي وخفضه، بما في ذلك JVM وLua وPython |
| `lib/symbolic` | التنفيذ الرمزي واستكشاف المسارات المحدود وتبسيط MBA |
| `lib/solver` | ترميز المتجهات البتية وحل SAT، بما في ذلك backend الاختياري Z3 |
| `lib/concolic` | قلب فروع concolic مع إعادة التشغيل |
| `lib/safety` | تدقيق عمر الكومة وصيد فيض النسخ |
| `lib/diff` | مقارنة بنيوية للملفات الثنائية |

نتيجة المحلّل غير الحاسمة لا تسمح أبدًا بإعادة الكتابة. راجع [خلفيات إثبات المتجهات البتية](solver.md).

<a id="execution-and-other-inputs"></a>
<!-- i18n-section: execution-and-other-inputs -->
### التنفيذ والمدخلات الأخرى

| المجلد | المسؤولية |
|-----------|----------------|
| `lib/emulation` | تنفيذ CPU اختياري ونماذج نظام تشغيل الضيف |
| `lib/translate` | ترجمة تجريبية من x86-64 إلى AArch64 |
| `lib/modules` | وحدات تشغيل يعلنها المستدعي |
| `lib/unpack` | استعادة الملفات التنفيذية المحزومة |
| `lib/patch` | تصحيحات بايت تفاعلية وتجميع وتصدير |
| `lib/evm` | تحليل EVM وإصداره |
| `lib/sbf` | تحليل Solana SBF وإصداره |
| `lib/dalvik` | فك DEX مشترك وتنفيذ محدود |
| `lib/model` | فحص النماذج دون اتصال |
| `lib/web` | تحليل مصنوعات الويب دون اتصال |
| `lib/plugin` | مضيف إضافات العمليات |
| `lib/tools` | استدعاءات الأدوات فوق مضيف الإضافات |

<a id="strict-lifting-contract"></a>
<!-- i18n-section: strict-lifting-contract -->
## عقد الرفع الصارم

يبدأ المفككون والـ lifters في الوضع الصارم. إذا فُكّت تعليمة بلا lifter، يرمي الـ lifter الاستثناء `UnliftedInstruction` مع عنوانها واسمها المختصر ومعاملاتها. لا تتخطّ تعليمة من هذا النوع ولا تخمّنها ولا تستبدلها بـ `NOP`، ولا تلتقط الاستثناء لمجرد المتابعة. تفشل الترميزات غير القانونية في الفك حتى مع إيقاف الرفع الصارم.

للفحص، يبقي `decompile --func` والمنضدة عرض C جزئيًا حول تعليمة مرفوضة ويعلّمان عنوانها. الطول المجهول يوقف ذلك المسار وحده. هذا العرض لا يصلح لإعادة التحويل البرمجي، وما زال `--check-all` ومخرج الوحدة الكاملة والرفع الأصلي يبلّغان عن الرفض.

قبول الدالة يتطلب دليل تعليمة مفكوكة وتدفق تحكم. غياب بيانات الاستئناف لا يستبعد مدخلًا، وقبول الشفرة لا يمنح سلطة لإعادة كتابة الاستثناءات.

لإصلاح رفض:

1. أعد إنتاجه بأصغر fixture لتلك المعمارية.
2. أضف الدلالات في `lib/lift/<ISA>`.
3. تحقق من شكل LowIR في `unittests/lift`.
4. أضف جولة Unicorn في `unittests/semantic` عندما يكون للتعليمة سلوك قابل للملاحظة.

<a id="format-and-isa-ownership"></a>
<!-- i18n-section: format-and-isa-ownership -->
## ملكية الصيغة وISA

يقع التحميل وإعادة الكتابة في مواضع منفصلة:

| الصيغة | التحميل وإعادات التمركز للمدخل | التصحيح وإعادات التمركز للمخرج |
|--------|-------------------------------|---------------------------------|
| PE/COFF | `lib/loader/COFF` | `lib/backend/codegen/COFF` |
| ELF | `lib/loader/ELF` | `lib/backend/codegen/ELF` |
| Mach-O | `lib/loader/MachO` | `lib/backend/codegen/MachO` |

توجد الـ lifters في `lib/lift/<ISA>` لـ X86 وAArch64 وARM وMIPS وRISCV وPowerPC وSPARC وXtensa وAVR وM68K وSPU، مع التصريحات في `include/neverd/lift`. إصدار LLVM الخاص بالهدف في `lib/backend/llvm/<ISA>` وتوليد الشفرة في `lib/backend/codegen/<ISA>`.

ضع قواعد جديدة خاصة بالهدف للتمريرات المشتركة في جداول لكل هدف بدل فحوص معمارية مضمّنة:

- حقائق ISA هي سمات `TargetRegInfo` في `lib/ir/<ISA>/TargetRegInfo<ISA>.cpp`.
- قواعد اتفاقية الاستدعاء إدخالات `CallArgumentConvention` في `lib/ir/med/abi/<ISA>/MedCallConvention<Name>.cpp`، ومسجّلة في `MedCallConvention.cpp`.
- الدوال التي لا تعود أبدًا مدرجة لكل بيئة تشغيل تحت `include/neverd/libc`.

للأهداف الأخرى أدلتها: [تحليل MIPS](mips.md) و[تحليل ELF لـRISC-V وPowerPC](riscv-powerpc.md) و[SPARC](../sparc.md) و[Xtensa](../xtensa.md) و[AVR](../avr.md) و[Game Boy Advance](../game-boy-advance.md) و[NE ذات 16 بت](../ne.md) و[تفكيك EVM](evm.md) و[تفكيك Solana SBF](sbf.md). وللمدخلات المُدارة ومدخلات البايت كود أدلة خاصة أيضًا: [استعادة ملفات Java](jvm-recovery.md) و[استعادة ملفات Python](python-recovery.md) و[استعادة مصادر Lua](lua-recovery.md) و[WebAssembly](../wasm.md) و[تجميعات ‎.NET](../cil.md). عقود Motorola 68000 وبقية قواعد التعليمات موجودة في [تفاصيل البنية](architecture-details.md#motorola-68000). راجع أيضًا [Cell SPU](architecture-details.md#cell-spu). وشروح التعليمات وعمليات IR الموجهة للمستخدم موجودة في [مرجع التعليمات](../instruction-reference.md) و[مرجع IR](../ir-reference.md). راجع [عقود x87 الدلالية](../x87-semantics.md) لملكية الاستعلامات والحدود الحالية.

<a id="support-and-test-depth"></a>
<!-- i18n-section: support-and-test-depth -->
## عمق الدعم والاختبار

كل خلية في مصفوفة دعم README منفّذة، لكن لا خلية تملك تغطية شاملة لكل opcode أو حالة ABI حدية أو سلسلة أدوات. يغطي `unittests/semantic/probe/patchfull/PatchFullSubstRTTests.cpp` backend إعادة الكتابة لكل الخلايا الاثنتي عشرة. عمق التكامل يتفاوت:

| الصيغة | x86-64 | i386 | AArch64 | ARM32 |
|--------|--------|------|---------|-------|
| PE/COFF | fixture مرتبط | شبكة الـ backend | fixture مرتبط | fixture Thumb مرتبط |
| ELF | fixture مرتبط + جولة | pipeline الكائن + جولة | fixture مرتبط + جولة | fixture مرتبط + جولة |
| Mach-O | fixture مرتبط\* | pipeline كائن PIC/no-PIC\* | fixture مرتبط\* | شبكة الـ backend |

- **fixture مرتبط**: يمر ملف تنفيذي مرتبط بالمحمّل والـ pipeline والتصحيح.
- **pipeline الكائن**: يمر كائن قابل لإعادة التمركز بالتحميل وكل مرحلة IR وفك الترجمة، دون ربط ملف ثنائي مصحّح أو تشغيله.
- **شبكة الـ backend**: يمر IR تمثيلي بمولّد شفرة إعادة الكتابة ويُقارن في Unicorn، دون محمّل تلك الصيغة.
- `*`: تحتاج fixtures الخاصة بـ Mach-O سلسلة أدوات مضيف للهدف. يعجز macOS الحديث عن ربط ملفات i386 التنفيذية، لذلك يستخدم i386 كائنات رقيقة.

راجع [دليل الاختبار](testing.md) للأوامر.

<a id="where-to-edit"></a>
<!-- i18n-section: where-to-edit -->
## أين تعدّل

| التغيير | ابدأ هنا | تحقق بـ |
|--------|------------|-------------|
| إضافة تعليمة أو إصلاحها | `lib/lift/<ISA>`؛ وترويسة الـ lifter العامة إذا تغيّر التوجيه | `unittests/lift` وجولة في `unittests/semantic` |
| إضافة `NdOp` | `include/neverd/ir/NdOps.h`، ثم كل مستهلك للعملية | `NeverDLiftTests` وحالات `NeverDSemanticTests` ذات الصلة |
| تغيير CFG أو اكتشاف الدوال | `lib/ir/low` و`lib/loader/discovery` و`lib/pipeline/PipelineFuncDetect.cpp` | اختبارات رفع CFG وجداول القفز، ومجموعات التحويل المركّزة |
| إضافة إعادة تمركز مدخل PE أو قاعدة استئناف | `lib/loader/COFF` | `COFFARMFormatTests` أو fixture محمّل جديد |
| إضافة إعادة تمركز مخرج PE أو قاعدة تصحيح | `lib/backend/codegen/COFF` | `PatchFormatTests` و`RewriteCodegenRTTests` وشبكة backend لـ PE |
| تغيير سلوك ELF أو Mach-O | `lib/loader/<Format>` أو `lib/backend/codegen/<Format>` | اختبارات الصيغة المطابقة وشبكة إعادة الكتابة |
| تغيير MedIR أو استعادة ABI | `lib/ir/med` | اختبارات رفع اتفاقية الاستدعاء وجولات عبر ISA |
| تغيير تدفق التحكم المهيكل | `lib/ir/high` | `NeverDCFGLoopXformTests` واختبارات C المهيكلة |
| إضافة تحويل LLVM | `lib/pass/ir` و`include/neverd/pass/ir` | مجموعة التحويل المركّزة، مع `NeverDPatchFullTests` إذا تغيّر مخرج التصحيح |
| إضافة عملية C API | `include/neverd/sdk/NeverDCAPI.h` و`lib/sdk/capi/NeverDCAPI*.cpp`؛ و`SessionImpl.h` للحالة فقط | اختبارات SDK وCLI؛ أبقِ `neverd_last_error` وأعراف التخصيص |
| إضافة أمر CLI | `tools/neverd/NeverDCLIOptions.cpp` و`NeverDCLI.h` و`tools/neverd/cmd/NeverDCmd*.cpp` والتوجيه في `neverd.cpp` | `unittests/semantic/common/CLIEndToEndTests.cpp`, `tools/neverd/tests/unified_cli_test.py` |
| تغيير تحليل سلامة الذاكرة | `lib/safety` و`include/neverd/safety` و`include/neverd/sdk/NeverDCAPISafety.h` | `NeverDSafetyTests` و`NeverDSafetyIntegrationTests` |
| إضافة انحدار دلالي | ملف مركّز في `unittests/semantic`، مسجّل في `unittests/semantic/CMakeLists.txt` | ابنِ ثنائي الاختبار ثم شغّل `ctest -R` |

أبقِ التعديلات ضيقة. لا تلمس محمّلات أو lifters أو backends غير ذات صلة لمجرد التوحيد.

<a id="directory-layout"></a>
<!-- i18n-section: directory-layout -->
## تخطيط المجلدات

- ضع التنفيذ الخاص بالمعمارية تحت مكوّنه في `X86/` أو `ARM/` أو `AArch64/`. يغطي `X86/` كلاً من i386 وx64 وx87. أبقِ الموزّعات والواجهات المشتركة على مستوى المكوّن.
- يُبقي عارض C مساعدات المعمارية في `render/<architecture>/` والواجهات المشتركة في `render/HighC/` و`render/LLVMC/`.
- تستخدم شفرة التنفيذ والتحليل وفك الحزم `arch/<target>/`.
- جمّع شفرة الصيغة حسب ELF وCOFF وMach-O، بما في ذلك الترميزات وسجلات الاستئناف التي تملكها الصيغة.
- ضع الاختبارات الخاصة بالمعمارية في `x86/` أو `x86_64/` أو `x86_32/` أو `arm32/` أو `aarch64/`.

نقل الملفات لا يغيّر أهداف المكوّنات ولا الرموز المصدَّرة ولا دلالات التعليمات.

<a id="source-and-object-replacement"></a>
<!-- i18n-section: source-and-object-replacement -->
## استبدال المصدر والكائن

يملك `SourcePatchCompiler` هوية المترجم واختيار المصنوع. يقبل `validateSourcePatchTarget` المصدر وIR المقدَّم، ويصادق `bindSourcePatch` على تعيينات مدخل IR. يملك `PatchObject` الأقسام الأصلية وإعادات التمركز ونطاقات FDE. يثبّت `COFFSourceImage` مخرج PE الذي ينتجه المترجم. ينشر المساران عبر معاملة `publishSourcePatch`. راجع [تصحيحات المصدر والكائنات الأصلية](source-patching.md)، ولاستئناف SEH وC++ راجع [إعادة بناء استثناءات Windows](windows-exception-reconstruction.md).

<a id="cpu-execution"></a>
<!-- i18n-section: cpu-execution -->
## تنفيذ CPU

يشغّل `lib/emulation` شفرة الضيف بمعزل عن أي نظام تشغيل ضيف. ابنِه وحده مع `NEVERD_ENABLE_CPU_EMULATION`، أو مع `NEVERD_ENABLE_DRIVER_EMULATION` لإضافة بيئة برنامج تشغيل Windows لـ x64.

| المجلد | المسؤولية |
|-----------|----------------|
| `core/` | الذاكرة والأعطال والسجلات وقواعد التنفيذ المشتركة |
| `arch/` | حالة x64 وARM64 وقبول التعليمات وجداول الصفحات |
| `backends/` | Unicorn وKVM (Linux) وWHP (Windows) وHVF (macOS) |
| `abi/` | اتفاقيات استدعاء الضيف |
| `runtime/` | جلسات CPU وميزانيات حمل العمل |
| `os/` | نماذج Windows وLinux وAndroid وDarwin |

للعقود المتحقَّقة، يختار `auto` backend العتاد للمضيف عندما تطابق ISA، وإلا Unicorn. العتاد غير المتاح خطأ، والتنفيذ لا يبدّل backends بعد وقوع تأثير. ما زالت Linux ARM64 KVM وWindows ARM64 WHP فيها فجوات تحقق.

راجع [تنفيذ CPU](cpu-execution.md) و[تنفيذ CPU وأحمال الضيف](emulation.md) و[محاكاة عملية الضيف](process-emulation.md) و[بيئات عمليات macOS/iOS](darwin-emulation.md) و[macOS HVF](macos-hvf.md) و[محاكاة برامج تشغيل Windows](driver-emulation.md). راجع أيضاً [التصحيح عن بُعد](../remote-debugging.md) و[محاكاة Android الأصلية](../android-native-emulation.md) و[أنوية Android GKI الصادرة](android-gki-kernels.md) و[صور نواة Linux وAndroid ووحداتها](../linux-kernel.md) و[وحدات وقت التشغيل](runtime-modules.md) و[فك الحزم](unpack.md) و[جدولة برامج التشغيل](driver-scheduling.md) و[فحص حفظ QEMU دون اتصال](../qemu-save-snapshot.md).
