**اللغات**: [English](../testing.md) | [简体中文](../zh-CN/testing.md) | [繁體中文](../zh-TW/testing.md) | [日本語](../ja/testing.md) | [한국어](../ko/testing.md) | [Français](../fr/testing.md) | [Deutsch](../de/testing.md) | [Español](../es/testing.md) | [Italiano](../it/testing.md) | [Русский](../ru/testing.md) | [العربية](testing.md)

<!-- i18n-source: 44928f21b9887eb593524e8fa85ff7d0c77dfff0a9845ae57e96400b7000283a -->

[← فهرس التوثيق](README.md)

# اختبار NeverD

تتحقق اختبارات NeverD من ثلاثة أمور: أن للتمثيل الشكل المتوقع، وأن مسار الـ pipeline يعالج fixture ثنائيًا، وأن الشفرة المولَّدة تحفظ السلوك القابل للملاحظة. ابدأ بأصغر مجموعة تغطي تغييرك، واستخدم الأهداف المجمّعة للتغييرات المحفوفة بالمخاطر. التغطية التفصيلية لكل مجموعة في [تفاصيل الاختبار](testing-details.md).

<a id="contents"></a>
<!-- i18n-section: contents -->
## المحتويات

- [تهيئة بناء اختبار](#configure-a-test-build)
- [سير CTest التزايدي](#incremental-ctest-workflow)
- [أهداف الأمر الواحد](#one-shot-targets)
- [أي الاختبارات تتغير مع الشفرة؟](#which-tests-should-change-with-code)
- [تخطيط الاختبارات](#test-layout)
- [كيف تُنتج الـ fixtures](#how-fixtures-are-produced)
- [المجموعات المركّزة](#focused-suites)
- [التحقق من المخصّص](#allocator-validation)
- [مكتبات التسريع](#acceleration-libraries)
- [العلاقة مع CI](#ci-relationship)

<a id="configure-a-test-build"></a>
<!-- i18n-section: configure-a-test-build -->
## تهيئة بناء اختبار

الاختبارات متوقفة ما لم يُفعَّل `BUILD_TESTING`. استخدم Release للمجموعة الكاملة. يبقي Debug التأكيدات لكنه بطيء جدًا للمعايير.

```bash
cmake -S . -B build-release -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON
python scripts/build.py build-release --parallel 4
```

يحدّث `scripts/build.py` تبعيات NeverSight في كل تشغيل. احتفظ بـ `neverd-dependency-inputs.json` و`neverd-build-receipt.json` مع أدلة اختبارك. فشل التحديث ليس نجاحًا.

تحتاج الـ fixtures هذه الأدوات على `PATH`:

- `clang` للترجمة العابرة، مع `ld.lld` و`lld-link` لـ fixtures المرتبطة من ELF وPE.
- `rustc` لاختبارات مصدر SBF، و`rustc` و`go` لاختبارات لهجة المصدر.
- على Windows، تنزّل اختبارات الرفع وعقد الاستدعاء ترويسات Linux لـ x86_64. اضبط `NEVERD_TEST_LINUX_X64_SYSROOT` لبناء دون اتصال.
- على macOS، اضبط `SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"` إذا تعذّر على Clang المستقل العثور على `libSystem`.

الاختبار المتخطى تغطية غير منفَّذة. اقرأ سبب التخطي ولا تبلغ عنه كنجاح. راجع [المساهمة](CONTRIBUTING.md) لملفات البناء.

<a id="incremental-ctest-workflow"></a>
<!-- i18n-section: incremental-ctest-workflow -->
## سير CTest التزايدي

ابنِ الملف التنفيذي المالك، ثم شغّل وسمه:

```bash
# Lifter, loader, and format tests
cmake --build build-release --target NeverDLiftTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDLiftTests$' --output-on-failure --parallel 4

# Main semantic binary
cmake --build build-release --target NeverDSemanticTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDSemanticTests$' --output-on-failure --parallel 4

# A label-only focused transform binary
cmake --build build-release --target NeverDIndCallXformTests --parallel 4
ctest --test-dir build-release --build-config Release \
  -L '^NeverDIndCallXformTests$' --output-on-failure --parallel 4

# Every EVM case, after building the NeverDEVM*Tests targets
ctest --test-dir build-release --build-config Release \
  -R 'EVM' --output-on-failure --parallel 4
```

لتشغيل حالة واحدة، اسرد الأسماء ثم اخترها:

```bash
ctest --test-dir build-release --build-config Release -N \
  -L '^NeverDLiftTests$'
ctest --test-dir build-release --build-config Release \
  -R '^COFFARMPipeline\.ARM32ThumbLiftAndDecompile$' \
  --output-on-failure
```

| الخيار | الغرض |
|--------|---------|
| `-N` | سرد الحالات دون تشغيلها |
| `-L '<regex>'` | الاختيار بوسم ثنائي الاختبار |
| `-R '<regex>'` | الاختيار باسم الحالة |
| `--output-on-failure` | إظهار المخرج عند الفشل فقط |
| `--stop-on-failure` | التوقف بعد أول فشل |
| `--parallel 4` | تشغيل حتى أربع حالات معًا |

يكتشف CTest الحالات بـ `DISCOVERY_MODE PRE_TEST`، لذا يجب أن يوجد الثنائي أولًا. في شجرة بناء معاد استخدامها، قد يسجّل ملف تنفيذي قديم الحالات نفسها. تحقق من `ctest --show-only=json-v1`، ثم استخدم `ctest -I` أو شغّل الثنائي المعاد بناؤه مباشرة. المهل في `cmake/AddNeverD.cmake`.

<a id="one-shot-targets"></a>
<!-- i18n-section: one-shot-targets -->
## أهداف الأمر الواحد

تبني هذه الأهداف تبعياتها وتشغّل CTest، مثل `cmake --build build-release --target check-neverd`.

| هدف CMake | الاختيار |
|--------------|-----------|
| `check-neverd` | كل اختبار مسجّل |
| `check-neverd-semantic` | `NeverDSemanticTests` |
| `check-neverd-sbf` | كل هدف `NeverDSBF*Tests` |
| `check-neverd-mobile` | `NeverDMobileTests` |
| `check-neverd-patch-full` | `NeverDPatchFullTests` |
| `check-neverd-switch-xform` | `NeverDSwitchXformTests` |
| `check-neverd-cfgloop-xform` | `NeverDCFGLoopXformTests` |
| `check-neverd-twotable-xform` | `NeverDTwoTableXformTests` |

يستبعد `check-neverd-semantic` ثنائيات التحويل والتصحيح المنفصلة. لا يملك `NeverDIndCallXformTests` و`NeverDAvxUpperXformTests` هدف اختصار، فاخترهما بالوسم.

<a id="which-tests-should-change-with-code"></a>
<!-- i18n-section: which-tests-should-change-with-code -->
## أي الاختبارات تتغير مع الشفرة؟

| التغيير | ابدأ بـ | ثم فكّر في |
|--------|------------|---------------|
| lifter أو مفكك | حالة مسماة في `NeverDLiftTests` | الجولة الدلالية المطابقة |
| CFG واكتشاف الدوال وجداول القفز | حالات CFG وswitch في `NeverDLiftTests` | `NeverDSwitchXformTests` و`NeverDCFGLoopXformTests` و`NeverDTwoTableXformTests` |
| MedIR وABI والأعلام والأنواع وSSA | حالات MedIR واتفاقية الاستدعاء | حالات `NeverDSemanticTests` عبر ISA |
| HighIR أو C مهيكل | `NeverDHighControlFlowTests` | `NeverDCFGLoopXformTests` و`NeverDCSourcePresentationTests` |
| مخرج LLVM إلى C | `NeverDLLVMCPhiTests` | `NeverDCSourcePresentationTests` |
| محمّل أو إعادة تمركز للمدخل | fixture الصيغة المطابق في `unittests/lift` | اختبار تحميل وفك ترجمة كامل لتلك الصيغة |
| توليد شفرة إعادة الكتابة | `RewriteCodegenRTTests` | `NeverDPatchFullTests` |
| تحويل LLVM يستخدمه التصحيح | ثنائي التحويل المركّز | `NeverDPatchFullTests` |
| C API أو CLI | `NeverDSessionCAPITests` و`unittests/semantic/common/CLIEndToEndTests.cpp` و`tools/neverd/tests/unified_cli_test.py` | مجموعة الـ pipeline أو الصيغة ذات الصلة |
| EVM أو SBF | أصغر هدف مالك `NeverDEVM*Tests` أو `NeverDSBF*Tests` | كل أهداف تلك العائلة |
| Cell SPU | حالات `SPUDecoder` و`SPUImage` و`SPUInstruction` و`SPUInstructionShape` و`FastSPU` | `NeverDELFIntegerTargetTests` و`NeverDFastDecompileTests` |
| Motorola 68000 | `NeverDELFIntegerTargetTests` و`NeverDMedStackAlignmentTests` و`FastM68K.*` | `NeverDObjectInspectorTests` و`NeverDSessionCAPITests` عند تغيير تعيين صورة مسطحة |
| Game Boy Advance | `NeverDGameBoyAdvanceTests` وحالات `GameBoyAdvancePipeline` في `NeverDLiftTests` | `NeverDObjectInspectorTests` عند تغيّر فحص الخرطوشة |
| التعرّف على libc | `NeverDLibCTests` | حالات الاستدعاء الدلالي وABI |
| تحليل سلامة الذاكرة | `NeverDSafetyTests` | `NeverDSafetyIntegrationTests` |
| تنفيذ العمليات | `NeverDTestProcessTests` | حالة متأثرة واحدة على كل مضيف مدعوم |
| مجموعة الدوال دون اتصال | `scripts.tests.test_make_function_samples` و`scripts.tests.test_prepare_function_corpus` و`scripts.tests.test_export_function_views` و`scripts.tests.test_check_function_corpus` و`scripts.tests.test_fetch_open_function_sources` و`scripts.tests.test_make_open_function_samples` و`scripts.tests.test_function_corpus_source` و`scripts.tests.test_function_corpus_integer` | خط أنابيب [مجموعة الدوال](../function-corpus.md) |

اختبر عند أدنى حد مستقر. استخدم اختبار شكل LowIR لتثبيت lifter، وجولة عندما قد يسلك شكلان معقولان سلوكًا مختلفًا. فضّل تأكيدًا صغيرًا على تفريغ ذهبي لدالة كاملة.

<a id="test-layout"></a>
<!-- i18n-section: test-layout -->
## تخطيط الاختبارات

ينشئ `add_neverd_unittest` ملف GoogleTest تنفيذيًا واحدًا ويعطي كل حالة وسم CTest يساوي اسم الهدف. تعكس معظم المجلدات تحت `unittests/` مكوّنًا في `lib/`.

| المصدر | الهدف ووسم CTest | التغطية |
|--------|------------------------|----------|
| `unittests/lift` | `NeverDLiftTests` | الـ lifters ومراحل IR والمحمّلات وإعادات التمركز وفك الترجمة والتصحيح |
| `unittests/semantic` | `NeverDSemanticTests` | دلالات التعليمات وABI وتدفق التحكم وتعبيرات C |
| `unittests/semantic` | `NeverDPatchFullTests` | تكافؤ إعادة الكتابة عبر أربع ISA وثلاث صيغ |
| `unittests/semantic` | `NeverD*XformTests` | مجسات تحويل صغيرة تعيد الربط بسرعة |
| `unittests/loader` | `NeverDRawISATests` | تحديد مجموعة التعليمات من البايتات الخام |
| `unittests/libc` | `NeverDLibCTests` | أسماء libc المعروفة والتصنيف |
| `unittests/safety` | `NeverDSafetyTests`، `NeverDSafetyIntegrationTests` | تدقيق عمر الكومة وصيد فيض النسخ |
| `unittests/evm` | `NeverDEVM*Tests` | فك EVM والتحليل والدلالات والـ backends |
| `unittests/sbf` | `NeverDSBF*Tests` | تحميل SBF والتحقق والدلالات والـ backends |
| `unittests/plugin` | `NeverDPluginTests`، `NeverDPythonPluginTests` | إضافات أصلية وPython |
| `unittests/corpus` | `NeverD*EHCorpusTests` | بيانات الاستثناء من ملفات ثنائية حقيقية |
| `unittests/TestProcessTests.cpp` | `NeverDTestProcessTests` | العمليات الابنة والاقتباس وإعادة التوجيه ورموز الخروج |

[`unittests/CMakeLists.txt`](../../unittests/CMakeLists.txt) وملف `CMakeLists.txt` في كل مجلد هما مصدر الحقيقة للتسجيل.

<a id="pinned-binary-corpus"></a>
<!-- i18n-section: pinned-binary-corpus -->
### مجموعة ثنائيات مثبتة

`unittests/corpus` وحدة فرعية من ثنائيات بنتها سلاسل أدوات حقيقية، كل منها مثبت ببصمة مع حد أدنى لتوقعات الاستعادة. فعّلها عند التهيئة:

```bash
cmake -S . -B build-corpus -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON \
  -DNEVERD_ENABLE_BINARY_CORPUS_TESTS=ON
cmake --build build-corpus --target check-neverd-corpus --parallel 4
```

لكل عائلة أيضًا هدفها، مثل `check-neverd-windows-eh-corpus`.

<a id="how-fixtures-are-produced"></a>
<!-- i18n-section: how-fixtures-are-produced -->
## كيف تُنتج الـ fixtures

<a id="generated-and-checked-in-fixtures"></a>
<!-- i18n-section: generated-and-checked-in-fixtures -->
### fixtures مولَّدة ومضمَّنة في المستودع

يترجم `unittests/lift/CMakeLists.txt` fixtures من C والتجميع ترجمة عابرة أثناء البناء. بناء `NeverDLiftTests` يحدّثها عبر `lift-test-objects`. اضبط `NEVERD` لتوجيه هذه الاختبارات إلى CLI آخر لتجربة يدوية.

يحمل `unittests/safety/fixtures/binaries` صور PE وELF وMach-O المضمَّنة لـ x86-64 وAArch64. تفشل التهيئة إذا غاب أحدها. أعد توليدها بـ `make -C unittests/safety/fixtures matrix`.

<a id="unicorn-differential-roundtrips"></a>
<!-- i18n-section: unicorn-differential-roundtrips -->
### جولات Unicorn التفاضلية

1. اكتب حالة C أو تجميع صغيرة، أو ابنِ LLVM IR.
2. ترجمها للهدف بـ Clang أو LLVM.
3. شغّل شفرة الآلة الأصلية في Unicorn وسجّل النتيجة.
4. ارفعها بـ NeverD وترجم LLVM IR الصادر عائدًا إلى شفرة آلة.
5. شغّل الشفرة الجديدة بنفس ABI والمدخلات وتخطيط الذاكرة ونموذج CPU.
6. قارن النتائج.

المشغّل المشترك هو [`SemanticRoundTripFixture.cpp`](../../unittests/semantic/SemanticRoundTripFixture.cpp). اضبط `NEVERD_SEMANTIC_HIGHC=1` أو `NEVERD_SEMANTIC_LLVMC=1` لاختبار C المفكوك من ذلك المسار بدلًا من ذلك. قارن الحالات الفاشلة لتشغيلين من هذا النوع للحكم على تغيير. يجب أن يُفشل الفشل الدلالي الحتمي الاختبار؛ احجز التخطي لأدوات خارجية مفقودة.

<a id="evm-and-sbf-differential-tests"></a>
<!-- i18n-section: evm-and-sbf-differential-tests -->
### اختبارات EVM وSBF التفاضلية

تقارن مجموعات EVM وSBF الـ backends المولَّدة بمفسر مستقل. بعد تغيير أي من العائلتين، شغّل كل أهدافها. لـ EVM، شغّل أيضًا تدقيق المنبع الحي:

```bash
python3 scripts/audit_evm_opcode_metadata.py
python3 -m unittest -v scripts.tests.test_audit_evm_opcode_metadata
```

حالات SBF التي تحتاج الأوراكل أو المجموعة الرسمية تُتخطى محليًا ما لم يُضبط `NEVERD_SBPF_ORACLE` و`NEVERD_AGAVE_CONFORMANCE_ROOT`. راجع [تفكيك EVM](evm.md) و[تفكيك Solana SBF](sbf.md).

<a id="focused-suites"></a>
<!-- i18n-section: focused-suites -->
## المجموعات المركّزة

<a id="adversarial-elf"></a>
<!-- i18n-section: adversarial-elf -->
### مدخلات ELF غير اعتيادية

تجمع الاختبارات في الذاكرة بين 50,000 قفزة مباشرة وجدول تالف لترويسات الأقسام ومقطع متناثر حجمه 4 GiB. وتتحقق من تغطية التعليمات والقيمة المُعادة، لا من اكتمال التحليل فحسب.

عند تحليل `ET_EXEC` و`ET_DYN` يمكن الاعتماد على تعيينات `PT_LOAD` التي تم التحقق منها بشكل مستقل. يصدر التشخيص `elf.section_table_invalid` دون تغيير المدخلات. غياب الجدول بحد ذاته ليس خطأً. تظل الدالة `ELFLoader::validateBuffer` ترفض الجدول التالف. يواصل المحمّل التحقق من مجموعة تعليمات المنصة المستهدفة وواجهة ABI الخاصة بها.

يتطلب الاسترداد مقطع `PT_LOAD` واحدًا على الأقل يحتوي على بيانات من الملف. ولا يُغني عن جدول أقسام كائن `ET_REL`، ولا يستنتج عدد ترويسات البرنامج المخزّن في ترويسة القسم صفر (`PN_XNUM`). في اختبار 4 GiB يبقى نطاق العناوين الافتراضية كاملًا، لكن لا يمكن قراءة سوى الجزء الأول الموجود في الملف.

```sh
python3 scripts/build.py build-release --target NeverDAdversarialELFTests NeverDSourceImageBytesTests --parallel 4
ctest --test-dir build-release -C Release -L '^NeverD(AdversarialELF|SourceImageBytes)Tests$' --no-tests=error --output-on-failure
```

<a id="fast-decompile-checks"></a>
<!-- i18n-section: fast-decompile-checks -->
### فحوص فك الترجمة السريع

يشغّل `NeverDFastDecompileTests` المسار السريع على صور صغيرة مجمَّعة يدويًا لكل معمارية. عُدّ الدوال المحذوفة على حدة، لأن الحذف ليس تحسينًا.

<a id="gui-function-lists-and-navigation"></a>
<!-- i18n-section: gui-function-lists-and-navigation -->
### قوائم دوال الواجهة والتنقل

تغطي اختبارات المنضدة التصفح والإلغاء وإعادة محاولة المرشح والتنقل. راجع [منضدة سطح المكتب](gui.md).

```sh
cmake --build build-gui --target neverd-qt-tests neverd-qt-query-tests
ctest --test-dir build-gui -R '^NeverDGui' --output-on-failure
```

<a id="structural-binary-comparison"></a>
<!-- i18n-section: structural-binary-comparison -->
### المقارنة البنيوية للملفات الثنائية

```sh
ctest --test-dir build -L 'NeverDBinaryDiff' --output-on-failure
```

هذه الانحدارات لا تقيم ترتيبًا للأداء. راجع [المقارنة الثنائية](../binary-diff.md).

<a id="library-recognition"></a>
<!-- i18n-section: library-recognition -->
### التعرّف على المكتبات

```sh
cmake --build build-release --target NeverDLibraryRecognitionTests \
  NeverDSessionCAPITests NeverDSignatureTests --parallel 4
ctest --test-dir build-release \
  -L '^(NeverDLibraryRecognitionTests|NeverDSessionCAPITests|NeverDSignatureTests)$' \
  --output-on-failure
```

راجع [التعرّف على المكتبات](library-recognition.md).

<a id="mips-elf-analysis-and-source-roundtrips"></a>
<!-- i18n-section: mips-elf-analysis-and-source-roundtrips -->
### تحليل MIPS ELF وجولات المصدر

```sh
python3 scripts/build.py build-mips --target NeverDMIPSTests NeverDMIPSIntegerTests NeverDMIPSFlowTests NeverDMIPSSDKTests NeverDMIPSPipelineTests NeverDMIPSObjectTests neverd --parallel 4
ctest --test-dir build-mips --build-config Release -L '^NeverDMIPS.*Tests$' --output-on-failure --parallel 4
```

تحتاج الجولة الأصلية `unittests/lift/mips/native-object-roundtrip.py` إلى `qemu-user` وGNU binutils لـ MIPS على Linux. راجع [تحليل MIPS](mips.md).

<a id="source-and-native-object-replacement-tests"></a>
<!-- i18n-section: source-and-native-object-replacement-tests -->
### اختبارات استبدال المصدر والكائن الأصلي

يغطي `NeverDSourcePatchTests` واجهة C وCLI والنشر والاستثناءات. يغطي `NeverDSourcePatchMatrixTests` أربع معماريات وثلاث صيغ، ويتحقق `SourcePatchPE` من صفوف استئناف PE. وجّه `NEVERD_SOURCE_PATCH_TEST_CLANG_EXECUTABLE` إلى Clang متوافق. يحوّل `NEVERD_TEST_REQUIRE_WINDOWS_RUNTIME=1` مدخلات بيئة تشغيل Windows المفقودة إلى إخفاقات. راجع [تصحيحات المصدر والكائنات الأصلية](source-patching.md).

```sh
cmake --build build-source --target NeverDSourcePatchTests \
  NeverDNativeExceptionRewriteContractTests NeverDCOFFExceptionPatchTests --parallel 4
ctest --test-dir build-source -L \
  '^(NeverDSourcePatchTests|NeverDNativeExceptionRewriteContractTests|NeverDCOFFExceptionPatchTests)$' \
  --output-on-failure --parallel 4
```

<a id="cpu-process-and-driver-checks"></a>
<!-- i18n-section: cpu-process-and-driver-checks -->
### فحوص CPU والعمليات وبرامج التشغيل

```bash
cmake -S . -B build-cpu -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON -DNEVERD_ENABLE_CPU_EMULATION=ON \
  -DNEVERD_ENABLE_DRIVER_EMULATION=OFF
cmake --build build-cpu --target NeverDCPUEmulationTests --parallel 4
ctest --test-dir build-cpu -L '^NeverDCPUEmulationTests$' --output-on-failure
```

يحتاج `NeverDKvmCancellationTests` مضيف KVM لـ x64 صالحًا للاستخدام. يتحقق `NeverDThreadPointerTests` من الوصول إلى مؤشر الخيط على x64 وARM64. لبرامج التشغيل، هيّئ بـ `NEVERD_ENABLE_DRIVER_EMULATION=ON`:

```bash
cmake --build build-release --target \
  NeverDDriverEmulationTests NeverDDriverEmulationPublicTests --parallel 4
ctest --test-dir build-release -L '^NeverDDriverEmulation' --output-on-failure
```

يقارن `DriverBackendParityTests.cpp` كل backend متحقَّق بـ Unicorn. راجع [تنفيذ CPU](../architecture.md#cpu-execution) و[محاكاة عملية الضيف](process-emulation.md) و[محاكاة برامج تشغيل Windows](driver-emulation.md).

<a id="reproduce-checked-arm64-cpu-measurements"></a>
<!-- i18n-section: reproduce-checked-arm64-cpu-measurements -->
### إعادة إنتاج قياسات CPU لـ ARM64 المتحقَّقة

```bash
cmake --build build-cpu --target neverd-cpu-bench --parallel 4
build-cpu/bin/neverd-cpu-bench --backend hvf --samples 7 --warmup 1
build-cpu/bin/neverd-cpu-bench --backend unicorn --samples 7 --warmup 1
```

احفظ الملف التنفيذي الأساس قبل إعادة البناء، ثم قارن الاثنين:

```bash
python3 scripts/benchmark_cpu.py \
  --baseline /path/to/before --baseline-label BEFORE_COMMIT \
  --candidate /path/to/after --candidate-label AFTER_COMMIT \
  --pairs 15 --output /path/to/new-comparison.json
```

هذه معايير مصغّرة ولا تقيس إنتاجية نظام التشغيل الكاملة. راجع [macOS HVF](macos-hvf.md).

<a id="runtime-module-resources-and-persistent-buffers"></a>
<!-- i18n-section: runtime-module-resources-and-persistent-buffers -->
### موارد وحدات التشغيل والمخازن المستمرة

يسرد [وحدات تشغيل صريحة وتنفيذ مستمر](../runtime-modules.md#verification) المجموعات. اختبر أيضًا بناء التنفيذ على CPU فقط أعلاه وبناءً مع تعطيل التنفيذ، حيث يتحقق `NeverDExecutionSDKDisabledTests` من SDK.

<a id="android-class-inventory-performance"></a>
<!-- i18n-section: android-class-inventory-performance -->
### أداء جرد فئات Android

شغّل `check-neverd-mobile` قبل القياس. استخدم مجلد مخرجات جديدًا لكل تشغيل.

```sh
python3 -m unittest scripts.tests.test_benchmark_mobile_inventory -v
python3 scripts/benchmark_mobile_inventory.py \
  --output-dir /tmp/neverd-inventory-benchmark \
  --class-count 6000 --dex-count 3 --code-units 64 \
  --extra-string-bytes 8388608 --resource-bytes 16777216 \
  --repetitions 7 --neverd build-release/bin/neverd
```

<a id="allocator-validation"></a>
<!-- i18n-section: allocator-validation -->
## التحقق من المخصّص

يمكن تشغيل اختبارات المخصّص دون LLVM:

```bash
cmake -S unittests/allocator -B build-allocator -G Ninja \
  -DCMAKE_BUILD_TYPE=Release
python scripts/build.py build-allocator
ctest --test-dir build-allocator --output-on-failure
```

في بناء كامل، يتحقق `NeverDAllocatorTests` أيضًا من تخصيصات SDK:

```bash
python scripts/build.py build-release --target NeverDAllocatorTests
ctest --test-dir build-release/unittests/allocator --output-on-failure
```

أعد التشغيل المستقل مع `-DNEVERD_ENABLE_MIMALLOC=OFF` لتغطية مخصّص النظام. لمقارنة الأداء، ابنِ المراجعة نفسها مع الخيار معطّلًا ومفعّلًا، وبادل تشغيلات `neverd-bench` على مدخلات متطابقة، وتأكد أن البناءين ينتجان النتائج نفسها.

<a id="acceleration-libraries"></a>
<!-- i18n-section: acceleration-libraries -->
## مكتبات التسريع

```bash
cmake -S unittests/acceleration -B build-acceleration -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DNEVERD_TEST_EXPECT_ACCELERATION=ON
python scripts/build.py build-acceleration --parallel 4
ctest --test-dir build-acceleration --output-on-failure --no-tests=error
```

أعد التشغيل مع ضبط الخيارات الأربعة `NEVERD_ENABLE_{TBB,HIGHWAY,SIMDUTF,SIMDJSON}` على `OFF` لخط الأساس. تحقق أيضًا من `NEVERD_ENABLE_MIMALLOC=OFF` وDebug وASan/UBSan على Unix. مجدول oneTBB لا يدعم fork بعد أول استخدام ولا التفريغ الديناميكي لـ SDK؛ تحتاج مثل هذه المضيفات `NEVERD_ENABLE_TBB=OFF`. قِس بـ `neverd-acceleration-bench` أو `neverd-sorted-search-bench` وقارن كل المخرج.

<a id="ci-relationship"></a>
<!-- i18n-section: ci-relationship -->
## العلاقة مع CI

- يبني `CI` إصدار Release مع الاختبارات على Linux وmacOS وWindows. تعمل وظيفة `Repository and script checks` أولًا، وتعمل `Source provenance` إلى جانبها.
- يتحقق `scripts/audit_ci_test_inventory.py` من الاختبارات المكتشفة، ويطابق `scripts/audit_ci_test_results.py` كل اختبار مختار بنتيجته.
- يشغّل `LLVM Style` فحوص التوثيق. يشغّل `EVM Upstream Audit` تدقيق EVM. يملك `Desktop GUI` المسار `tools/neverd-qt/`.
- لا تشغّل شريحة CI واحدة كل مجموعة مكلفة، لذلك `check-neverd` المحلي مع كل أدوات الترجمة العابرة هو الإشارة الأكمل.
