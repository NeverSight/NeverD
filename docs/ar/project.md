**اللغات**: [English](../../README.md) | [简体中文](../zh-CN/project.md) | [繁體中文](../zh-TW/project.md) | [日本語](../ja/project.md) | [한국어](../ko/project.md) | [Français](../fr/project.md) | [Deutsch](../de/project.md) | [Español](../es/project.md) | [Italiano](../it/project.md) | [Русский](../ru/project.md) | [العربية](project.md)

<!-- i18n-source: 9337f96721bd3a2a8e7bc9c44574ab553e0012955d84d4e6dbc3e2a824b66302 -->

<div align="center" dir="rtl">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="../assets/neverd-logo-dark.svg">
  <img src="../assets/neverd-logo-light.svg" width="72" alt="NeverD">
</picture>

# NeverD

**محرك تحليل وفك ترجمة للملفات الثنائية صديق للذكاء الاصطناعي — رفع 1:1 مبني على LLVM**

PE · ELF · Mach-O · EVM · Solana SBF &nbsp;|&nbsp; x86-64 · i386 · AArch64 · ARM32 · EVM256 · SBF &nbsp;|&nbsp; حزمتا SDK للغتين C وPython

[![AGPL-3.0](https://img.shields.io/badge/License-AGPL--3.0-blue.svg)](../../LICENSE)
[![C++20](https://img.shields.io/badge/Standard-C%2B%2B20-brightgreen.svg)](#البناء)
![Platform](https://img.shields.io/badge/Platform-macOS%20%7C%20Linux%20%7C%20Windows-informational.svg)
[![SDK](https://img.shields.io/badge/SDK-C%20%2B%20Python-orange.svg)](#sdk-والإضافات)

[التوثيق](README.md) · [Android](android.md) · [iOS](ios.md) · [خارطة الطريق](roadmap.md) · [المساهمة](CONTRIBUTING.md)

</div>

---

<!-- i18n-section: acceptable-use -->

## الاستخدام المقبول

أصبح بإمكان الهندسة العكسية بمساعدة الذكاء الاصطناعي إعادة بناء حمايات برامج العميل بدقة تكفي لنشر اختراق قابل للتكرار، وهذا يجعل الدفاع أصعب على القائمين على صيانة تلك البرامج. حرصًا على منظومة أمن برامج العميل، لا تستخدم NeverD لنشر أساليب أو شيفرات أو شروحات تكسر هذه الحمايات أو تعطّلها أو تدمّرها.

في الأعمال المتعلقة بالأمن، استخدم NeverD فقط لتحليل البرمجيات الخبيثة أو Claude Code. لا تستخدمه لاختراق نظام، أو تعطيل خدمة أو تدميرها، أو سرقة بيانات أو بيانات اعتماد، أو الإضرار بأمن الشبكات بأي شكل آخر. يجب عليك الالتزام بالقوانين السارية عليك وتحمّل عواقب إساءة الاستخدام؛ ولا يتحمّلها المؤلفون والمساهمون.

يُنشر NeverD بموجب [GNU AGPL الإصدار 3](../../LICENSE). لا يغيّر هذا التنبيه الترخيص المذكور، بما في ذلك إخلاء الضمان وتحديد المسؤولية.

<!-- i18n-section: overview -->

## نظرة عامة

NeverD محرك لتحليل الشيفرة الأصلية والعقود الذكية وفك ترجمتها، يقوم على **الرفع 1:1 على مستوى التعليمات**: الدلالات مكتوبة يدويًا، فتحافظ كل تعليمة مدعومة على سلوكها المرصود في المخرجات. يحمّل **PE** و**ELF** و**Mach-O** وبايت كود **EVM** القديم وبرامج Solana بصيغة **SBF**، وينتج **LLVM IR** و**C** و**Rust** لـSBF و**Solidity** لـEVM، أو **ثنائيًا معاد كتابته** في الأهداف الأصلية. يُفكّ ترميز الشيفرة الأصلية بواسطة [Capstone](https://www.capstone-engine.org/)، بينما يستخدم EVM وSBF مفكّكات ترميز مخصصة واعية بالإصدار وتمثيلًا وسيطًا (IR) مرحليًا.

- **فشل صريح** — الوضع الصارم مفعّل افتراضيًا: التعليمة التي ليس لها رافع (lifter) ترمي الاستثناء `UnliftedInstruction`؛ فلا تُتخطّى ولا تُخمَّن ولا تُستبدل بصمت بتعليمة `NOP`.
- **خط أنابيب واحد ومخرجات متعددة** — `lift` → LLVM IR · `decompile` → C / Solidity / Rust · `patch` → PE / ELF / Mach-O معاد كتابته (trampolines في الأقسام أو كتابة فوق الشيفرة في موضعها).
- **مصمم للذكاء الاصطناعي وللمطورين الذين يدمجون المحرك** — يشترك سطر الأوامر (CLI) والمطورون الذين يدمجون المحرك ووكلاء الذكاء الاصطناعي في محرك واحد هو **`libneverd`**، عبر واجهة C خالصة بأخطاء حتمية ومخرجات منظمة بصيغ C وLLVM IR وJSON. ولا يرتبط أي منهم مباشرةً بـCapstone أو LLVM أو شيفرة C++ الداخلية.
- **أدوات تحليل** — معلومات التصحيح والتواقيع والإضافات ومراحل تعتيم اختيارية.
- **تنفيذ الضيف** — تعمل العمليات المحدودة ومكتبات Android الأصلية و[دوال نواة Linux وAndroid ووحداتها](../linux-kernel.md) وبرامج تشغيل Windows x64 على Unicorn (تنفيذ برمجي لمعماريتي x64/ARM64)، أو على KVM (Linux) أو WHP (Windows) أو HVF (macOS) في المضيفات المتوافقة. راجع [تنفيذ المعالج وبيئات الضيف](emulation.md).

<!-- i18n-section: supported-targets -->

## الأهداف المدعومة

| | **x86-64** | **i386** | **AArch64** | **ARM32** |
|---|:---:|:---:|:---:|:---:|
| **PE** (Windows) | ✓ | ✓ | ✓ | ✓ |
| **ELF** (Linux / Android) | ✓ | ✓ | ✓ | ✓ |
| **Mach-O** (macOS / iOS) | ✓ | ✓ | ✓ | ✓ |

كل خلية مُنفَّذة، مع اختلاف عمق التكامل؛ راجع [مصفوفة تغطية المعمارية](architecture.md#support-and-test-depth). يستخدم Mach-O i386 كائنات قابلة لإعادة التموضع أحادية المعمارية (thin) لأن إصدارات macOS الحالية لا تستطيع ربط ملفات i386 التنفيذية القديمة. تُحمَّل المكتبة الثابتة (`.a` أو `.lib`) عضوًا كائنيًا واحدًا في كل مرة، يُختار بـ `--archive-member`. تُحمَّل برامج PlayStation Vita ومكتباتها غير المشفَّرة (SELF أو ELF) كشيفرة ARM32، وتأخذ دوال النظام التي تستوردها أسماءها المنشورة.

لكل من الأهداف الأخرى دليل خاص به:

| الهدف | النطاق | الدليل |
|-------|--------|--------|
| **MIPS** ELF | التفكيك واستعادة CFG ومخرجات C وLLVM. تُعاد ترجمة الدوال المقبولة إلى ELF قابل لإعادة التموضع، ويعيد `neverd patch --relink` بناء الملفات التنفيذية ذات العنوان الثابت وملفات PIE والمكتبات المشتركة. تُفكَّك ملفات R5900 الخاصة بـ PlayStation 2 (EABI وn32 وo32) مع نواتها الصحيحة وعمليات الضرب في Emotion Engine وعمليات التحميل والتخزين بعرض 128 بت. | [MIPS](mips.md) |
| **RISC-V** ELF، UEFI PE، صورة تطبيق ESP | تجريبي. يدعم ELF كلاً من RV32 (ILP32 وILP32D) وRV64 (LP64 وLP64D) بترتيب بايتات صغير النهاية، مع امتدادات M وA وC وميزات مختارة هي Zba وZbb وZbs وZbkb وZcb وZicond وZicntr وZihpm وZicsr. تستخدم صور EFI المرتبطة لنمطي RV32 وRV64 واجهة ABI للأعداد الصحيحة مع امتدادات M وA وC وZicsr. تُحمَّل صور تطبيقات ESP32-C2 وESP32-C3 وESP32-C6 وESP32-H2 بوصفها RV32IMC أو RV32IMAC وفق واجهة ABI للأعداد الصحيحة. | [RISC-V وPowerPC](riscv-powerpc.md) |
| **PowerPC** ELF، ووحدة Wii U | تجريبي. PPC32 System V وPPC64 ELFv1 / ELFv2 بالترتيبين كبير النهاية وصغير النهاية: مجموعة جزئية من التعليمات الصحيحة العددية، والفاصلة العائمة العددية على PPC32، والتعليمات ذات البادئة في POWER10، وجزء من VMX. تُحمَّل برامج Wii U ومكتباتها (RPX وRPL) بوصفها PPC32. | [RISC-V وPowerPC](riscv-powerpc.md) |
| **SPARC** ELF | تجريبي. SPARC32 (V8 وV8+) وSPARC64 (V9) بالترتيب كبير النهاية: مجموعة جزئية من التعليمات الصحيحة مع فتحات التأخير ونوافذ السجلات والاستيراد عبر PLT والشيفرة المستقلة عن الموضع من GCC. | [SPARC](../sparc.md) |
| **Xtensa** ELF، صورة تطبيق ESP | تجريبي. شيفرة ESP32 وESP8266 بالترتيب صغير النهاية وفق واجهتي ABI ذات النوافذ وCALL0، وصور تطبيقات ESP32 وESP32-S2 وESP32-S3: نوافذ السجلات ومجمّعات الثوابت والحلقات العتادية بلا كلفة إضافية والفاصلة العائمة أحادية الدقة والعمليات الذرية وسجلات المعالج الخاصة. | [Xtensa](../xtensa.md) |
| **AVR** ELF | تجريبي. الملفات التنفيذية لمتحكمات AVR الدقيقة ذات 8 بتات لأنوية avr2 حتى avr6، كما يربطها avr-gcc وClang: عمليات 16 بت على أزواج المسجلات، وإطار المكدس، والأعلام، وتعليمات التخطي، وذاكرة البرنامج. | [AVR](../avr.md) |
| خرطوشة **Game Boy Advance** | دعم تجريبي لاكتشاف الترويسة وتعيين ذاكرة ROM وتحليل شيفرة ARM/Thumb التي يمكن الوصول إليها. | [تحليل الخرطوشة](../game-boy-advance.md) |
| **Motorola 68000** ملفات ELF والملفات الثنائية المسطحة | دعم تجريبي لرفع تعليمات الأعداد الصحيحة وتوليد شيفرة C للملفات الكائنية ذات ترتيب البايتات الكبير أولاً والبرامج المرتبطة ساكناً وخراطيش Mega Drive ذات التخطيط الخطي. عند تحميل ملف ثنائي مسطح، يمكن اختيار المعالج 68010 أو 68020. | [تحليل 68000](../architecture-details.md#motorola-68000) |
| **Cell SPU** ELF | دعم تجريبي لصور ELF32 المرتبطة ثابتًا بترتيب البايت الأعلى أولًا في الذاكرة المحلية. يغطي خرج C عمليات الأعداد الصحيحة والفاصلة العائمة. يتطلب الوصول إلى الأجهزة دوال مساعدة خارجية. | [Cell SPU](architecture-details.md#cell-spu) |
| **EVM** | كل رموز العمليات (opcodes) المخصصة وعددها 150 حتى Fusaka → LLVM `i256` وC23 `_BitInt(256)` وSolidity. | [EVM](evm.md) |
| **Solana SBF** | برامج ELF بالإصدارات v0–v4 → LLVM وC11 المحمول وRust الآمن. | [Solana SBF](sbf.md) |
| **Android / iOS** | الأمر التجريبي `neverd mobile`: من APK وDEX وsmali إلى Java؛ ومن IPA و`.app` وMach-O إلى C وObjective-C وSwift؛ مع تقارير JSON. | [نظرة عامة](mobile.md) و[Android](android.md) و[iOS](ios.md) |

يدعم RISC-V وPowerPC وSPARC وXtensa وAVR الرفع الصارم واستعادة CFG ومخرجات C المنظمة وLLVM؛ أما إعادة الكتابة الأصلية فغير متاحة لها بعد.

<!-- i18n-section: how-it-works -->

## كيف يعمل

```text
Binary (PE / ELF / Mach-O)
  → Loader + DebugInfo
  → Capstone decode
  → LowIR     architecture-neutral NdOps · CFG
  → MedIR     types · ABI · calls · memory · SSA
       │
       ├─ lift        MedIR → LLVM IR
       ├─ decompile   MedIR → HighIR → C
       │              MedIR → LLVM IR → opt → C   (--llvm)
       └─ patch       MedIR → LLVM IR → codegen → binary

EVM (raw / hex / compiler artifact)
  → runtime normalization + hardfork-aware decode
  → EVM LowIR → EVM stack-SSA MedIR → recovered EVM HighIR
       ├─ lift        → verified LLVM i256/i512
       └─ decompile   → C23 _BitInt(256) or Solidity reconstruction

Solana SBF ELF (v0-v4)
  → version-aware legacy/strict loader + verifier
  → SBF LowIR → normalized MedIR → recovered SBF HighIR
       ├─ lift        → verified LLVM i64 runtime ABI
       └─ decompile   → portable C11 or safe stable Rust
```

| المرحلة | الدور |
|---------|-------|
| **LowIR** | نحو 80 رمز عملية `NdOp` + CFG |
| **MedIR** | الأنواع واصطلاحات الاستدعاء ونموذج الذاكرة وSSA |
| **HighIR** | تدفق تحكم منظّم (`if` / `while` / `for`) |
| **LLVM** | التحسين أو إخراج C أو توليد شيفرة الآلة |

<!-- i18n-section: quick-start -->

## بداية سريعة

```bash
# البناء (يبني البناء الأول fork LLVM أيضًا؛ راجع قسم «البناء»)
git submodule update --init --recursive
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

# الرفع وفك الترجمة والترقيع
./build/bin/neverd lift -o out.ll binary
./build/bin/neverd decompile -o out.c binary
./build/bin/neverd patch --hello -o patched binary

# EVM وSolana SBF وAndroid
./build/bin/neverd decompile --language=solidity contract.evm -o contract.sol
./build/bin/neverd decompile --language=rust program.so -o program.rs
./build/bin/neverd mobile app.apk -o recovered-android

# الفحص
./build/bin/neverd info binary
./build/bin/neverd funcs binary
./build/bin/neverd disasm --func 0x401000 binary
```

<!-- i18n-section: cli-install -->

## تثبيت CLI وتحديثه

ثبّت واجهة CLI المستقلة أو حدّثها على Linux أو macOS:

```bash
curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh
```

ثبّت واجهة CLI المستقلة أو حدّثها في Windows PowerShell:

```bash
irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex
```

يوجد المجلد `bin/` في جذر أرشيفَي ZIP لإصدارَي سطر الأوامر وسطح المكتب على Windows. للتثبيت اليدوي، فكّ ضغط الأرشيف بالكامل في مجلد فارغ مخصّص لـ NeverD، إذ يُستبدل هذا المجلد بالكامل عند التحديث.

القناة الافتراضية هي nightly. ثبّت القناة أو وسمًا منشورًا عبر `NEVERD_CHANNEL=stable` أو `NEVERD_VERSION=v3389.0.1`. بعد التثبيت ينزّل `neverd update` أرشيف CLI المطابق لهذا التثبيت.

تتضمن حزمة CLI أيضًا مساحة عمل Harness في الطرفية وبيئة التشغيل اللازمة لها. افتحها بتشغيل `neverd-harness-tui` أو اسمها المختصر `ndh-tui`.

بدءًا من الإصدار الليلي `v3389.0.1-nightly.20270101`، أصبحت واجهة CLI المستقلة لنظام macOS موقّعة باستخدام Developer ID وموثّقة من Apple. يستخدم المثبّت `curl ... | sh` الحزمة `neverd-<version>-cli-macos-arm64.tar.xz`، ويمكن تنزيل `neverd-<version>-cli-macos-arm64.zip` يدويًا. تعمل عمليات التثبيت باستخدام `curl ... | sh` مباشرةً. إذا نزّلت ملف ZIP يدويًا عبر متصفح، فلم تعد بحاجة إلى تشغيل `xattr`، لأن macOS يتحقق من التوثيق عبر الإنترنت عند التشغيل الأول.

لا تتضمن حزم CLI قاعدة بيانات التوقيعات على أي منصة؛ بل تُنزّل عند الحاجة.

**استخدام مساعد الذكاء الاصطناعي:** انسخ المسار الذي يظهر بعد `AI skill:` والصقه في طلب مثل هذا:

> اقرأ `<path-to-SKILL.md>` واشرح لي كيف أحدد تنسيق ملف ثنائي ومعماريته باستخدام NeverD.

إذا فككت ضغط الأرشيف يدويًا، فاستخدم `bin/skills/neverd-cli/SKILL.md` في مجلد الاستخراج. أبقِ مجلد `references/` بجانب هذا الملف. لا يسجّل برنامج التثبيت المهارة تلقائيًا ولا يغيّر إعدادات المساعد.

في الوضع التفاعلي يعرض `neverd update` المسار نفسه في مخرجات الخطأ القياسية بعد نجاح استبدال النسخة المحمولة. إذا نفّذ التحديث إصدار قديم من CLI، يعرض أول أمر نصي تفاعلي المسار مرة واحدة ما دام أرشيف CLI المطابق موجودًا في ذاكرة التخزين المؤقت للتحديثات. لا يظهر التذكير عند إخراج JSON أو إعادة توجيه التدفقات أو في بيئات CI أو أثناء التحديث غير التفاعلي (`--yes` أو `--apply`)، ولا يُعدّ التذكير معروضًا في هذه الحالات.

<!-- i18n-section: building -->

## البناء

**المتطلبات:** CMake ≥ 3.20 · Ninja · مترجم يدعم C++20 · وحدات Git الفرعية (بما فيها fork LLVM وCapstone)

يبني NeverD فرع LLVM من المصدر أثناء البناء الأول، وغالبًا ما يستغرق ذلك 30–60 دقيقة؛ أما عمليات البناء اللاحقة فتزايدية. الإعدادات المسبقة في `CMakePresets.json` هي `release` و`relwithdebinfo` و`debug`.

| المخرج | الوصف |
|--------|-------|
| `build/bin/neverd` | واجهة CLI موحدة |
| `build/bin/libneverd.*` | المكتبة المشتركة للمحرك |
| `build/bin/sdk/` | جذر ملفات C SDK الرأسية المعتمد؛ أبقِ التسلسل الهرمي `neverd/sdk/` كما في `<neverd/sdk/NeverDCAPI.h>` |
| `build/bin/sdk/python/` | حزمة إضافات Python المنمّطة وأمثلتها |
| `build/bin/signature/` | مكتبات التواقيع المرفقة |
| `build/bin/skills/neverd-cli/SKILL.md` | مهارة سطر الأوامر دون اتصال ومراجع محلية |

شغّل الاختبارات بالأوامر التالية:

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --target check-neverd
```

يشغّل `check-neverd` كل الاختبارات، ويشغّل `check-neverd-semantic` اختبارات الذهاب والعودة الدلالية على Unicorn فقط. يغطي [دليل اختبار NeverD](testing.md) الأهداف المحددة ووسوم CTest ومتطلبات fixtures ومصفوفة إعادة الكتابة بين الصيغ.

| خيار CMake | الافتراضي | الوصف |
|------------|-----------|-------|
| `NEVERD_BUILD_SHARED` | `ON` | بناء `libneverd` |
| `NEVERD_ENABLE_PYTHON_PLUGINS` | `ON` | تضمين دعم إضافات CPython 3.10+ |
| `NEVERD_BUILD_PLUGINS` | `OFF` | بناء أمثلة الإضافات |
| `BUILD_TESTING` | `OFF` | بناء اختبارات الوحدات |
| `NEVERD_ENABLE_SEMANTIC_TESTS` | `ON` | الاختبارات الدلالية المعتمدة على Unicorn (عند `BUILD_TESTING=ON`) |

إذا منع Gatekeeper تشغيل إصدار macOS قمت بتجميعه بنفسك بسبب الحجر، فشغّل `xattr -dr com.apple.quarantine <path>` على ذلك الإصدار قبل تشغيله.

<!-- i18n-section: desktop-workbench -->

## بيئة العمل المكتبية

تتبع [بيئة العمل المكتبية](gui.md) الاختيارية تخطيط أدوات التفكيك التفاعلية الكلاسيكية واختصاراتها، مع عروض التفكيك والمخطط والشيفرة الزائفة وIR وhex والقوائم، وسمة بأسلوب Visual Studio Code، و11 لغة للواجهة، وقواعد بيانات المشاريع `.nddb`. يعمل التحليل في عملية عامل (worker) منفصلة لا تعتمد على Qt، فتظل عمليات البناء المقتصرة على CLI مستقلة عنها. ويسرد [سجل التحقق](gui-qualification.md) مسارات العمل المدعومة والتحقق من المنصات المطلوب قبل الإصدار.

![بيئة العمل المكتبية في NeverD بالسمة الداكنة: قائمة الدوال وتفكيك AArch64 والشيفرة الزائفة ونافذة المخرجات](../assets/neverd-workbench.jpg)

**تثبيت إصدار سطح المكتب.** نزّل حزم سطح المكتب من [GitHub Releases](https://github.com/NeverSight/NeverD/releases). بدءًا من الإصدار الليلي `v3389.0.1-nightly.20270101`، تتوفر لنظام macOS حزمتان لسطح المكتب:

- **موقّعة وموثّقة (موصى بها):** الحزمة `neverd-<version>-macos-arm64.pkg` موقّعة باستخدام Developer ID وموثّقة من Apple. ثبّتها مباشرةً دون تحذير من Gatekeeper ودون خطوة `xattr`. لا تتضمن هذه الحزمة قاعدة بيانات التوقيعات الكبيرة. عند تطبيق التوقيعات لأول مرة، تقترح بيئة العمل المكتبية تنزيل قاعدة البيانات من GitHub إلى `~/Library/Application Support/NeverD/signature`، ويتطلب ذلك اتصالًا بالإنترنت. إذا كان `NEVERD_SIGNATURE_DIR` يشير إلى مجلد يحتوي على قاعدة بيانات توقيعات موجودة، فيمكن لـ NeverD قراءتها من هناك.
- **غير موقّعة:** الحزمة `neverd-<version>-macos-arm64.tar.xz` غير موقّعة، لكنها تتضمن قاعدة بيانات التوقيعات، لذا تعمل دون اتصال بالإنترنت. قبل تشغيلها لأول مرة، شغّل `xattr -dr com.apple.quarantine <path>`.

على Linux وWindows، لا تزال حزم سطح المكتب الكاملة تتضمن قاعدة بيانات التوقيعات.

**التثبيت على Windows.** اختر `<arch>` بقيمة `x64` أو `arm64` وفقًا لجهاز الكمبيوتر لديك. تتضمن كلتا حزمتي سطح المكتب قاعدة بيانات التوقيعات.

- **برنامج التثبيت (موصى به):** شغّل `neverd-<version>-windows-<arch>-setup.exe`. يطلب افتراضيًا أذونات المسؤول ويثبّت NeverD لجميع المستخدمين في `%ProgramFiles%\NeverD`. يمكنك بدلًا من ذلك تثبيته للمستخدم الحالي فقط في `%LOCALAPPDATA%\Programs\NeverD`. ينشئ اختصارات في قائمة ابدأ لكل من NeverD وNeverD Harness، وينشئ افتراضيًا اختصارات على سطح المكتب ويضيف أدوات سطر الأوامر إلى PATH. تستخدم أداة التحديث المدمجة حزمة التثبيت الأحدث لترقية النسخة المثبّتة تلقائيًا. ويمكنك أيضًا تشغيل برنامج التثبيت الأحدث يدويًا للترقية في المكان نفسه. لإلغاء التثبيت، استخدم إعدادات Windows ← التطبيقات؛ ويُحتفظ ببيانات المستخدم في AppData.
- **حزمة ZIP المحمولة:** فك ضغط `neverd-<version>-windows-<arch>.zip` بالكامل في مجلد فارغ وشغّل `bin\neverd-gui.exe` أو `bin\neverd-harness-gui.exe`. لا تنشئ حزمة ZIP اختصارات.
- **واجهة CLI عبر PowerShell:** ثبّت أدوات سطر الأوامر المستقلة فقط، بما فيها مساحة عمل الطرفية، باستخدام `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`.

حزم Windows غير موقّعة حاليًا. عند تشغيل برنامج تثبيت نُزّل من متصفح لأول مرة، قد يعرض Windows SmartScreen تحذيرًا بشأن ناشر غير معروف. اختر **مزيد من المعلومات ← تشغيل على أي حال** مرة واحدة. لن تعرض التطبيقات المثبّتة هذا التحذير مرة أخرى. لا يؤدي تثبيت CLI باستخدام أمر PowerShell إلى ظهور تحذير SmartScreen.

<!-- i18n-section: cli -->

## CLI

يعرض الأمر `neverd --version` إصدار NeverD وإصدار LLVM المستخدم في بنائه.

استخدم [فاحص الكائنات](object-inspector.md) مع `neverd objdump` لفحص الحقول على القرص، أو مع `neverd objedit` لمعاينة التغييرات وتصدير نسخة.

```text
neverd <command> [options] <binary>
```

يسرد `neverd --help` كل الأوامر، ويعرض `neverd <command> --help` خياراتها.
يعرض `neverd --check-update` هوية الإصدار الحالي وما إذا كان هناك إصدار أحدث. ويقوم `neverd update` بتنزيل الإصدار المناسب لهذا التثبيت والتحقق منه.

<!-- i18n-section: pipeline -->

### أوامر خط الأنابيب

| الأمر | المخرج | الوصف |
|-------|--------|-------|
| `lift` | `.ll` | الرفع إلى LLVM IR |
| `decompile` | `.c` / `.sol` / `.rs` | C، أو Solidity لـEVM، أو Rust لـSBF، ويُحدَّد بالخيار `--language` |
| `decompile --check-all` | أعداد | معالجة كل دالة محمّلة بصيغة C الافتراضية؛ يُهمل متن كل دالة بعد فحصه |
| `decompile --llvm` | `.c` | عبر LLVM IR والمحسِّن |
| `decompile --stack-layout` | `.c` | عرض التخطيط الكامل للمكدس بدلاً من العرض المختصر للمتغيرات المحلية في نص C، ويعمل أيضاً مع `--llvm` |
| `decompile --func ADDR --stack-offset-names` | `.c` | تسمية المتغيرات المحلية المستقلة بحسب [الإزاحة عن مؤشر المكدس (SP) عند دخول الدالة](../gui-stack-frame.md)، مثل `local_C` عند SP − 12 |
| `decompile --devirtualize` | `.c` + JSON اختياري | استعادة تجريبية لمفسّرات x64؛ تتطلب `--func`؛ راجع [المواصفة والأمثلة](interpreter-recovery.md) |
| `fast-decompile` | `.c` | شيفرة زائفة سريعة للقراءة؛ غير قابلة لإعادة الترجمة |
| `decompile --inline-asm` | text / JSON | قائمة للقراءة فقط داخل توقيع الدالة؛ على x86 استخدم `--asm-syntax=auto|intel|att`؛ و`--language=c` يفرض غلاف C |
| `wasm` | `.c` / JSON | [وحدات WebAssembly الثنائية](../wasm.md) |
| `cil` | `.c` / JSON | [تجميعات ‎.NET المُدارة](../cil.md) |
| `bytecode` / `bytecode-observe` | `.c` / JSON | [ملفات تعريف خارجية لفك الترميز وملاحظات محدودة النطاق](../bytecode-profiles.md) |
| `web` | JSON | [تحليل JavaScript وخرائط المصدر والأرشيفات والحزم دون اتصال](web-analysis.md) |
| `java` | Java / IR لـJVM / بايت كود / JSON | [ملفات class وأرشيفات JAR متعددة الإصدارات](jvm-recovery.md) |
| `python` | `.py` / JSON / مكوّنات أصلية | [استعادة مخرجات CPython وPyInstaller](python-recovery.md) |
| `lua` | `.lua` / `.luau` / JSON | [استعادة مصدر Lua وLuaJIT وLuau](lua-recovery.md) |
| `mobile` | `.java` / `.c` / `.m` / `.swift` + JSON | تجريبي: [Android](android.md) و[iOS](ios.md) |
| `patch` | ثنائي | إعادة كتابة شيفرة الآلة |
| `patch-bytes` | ثنائي | معاينة تصحيحات البايت في موضعها أو تطبيقها أو التراجع عنها أو تصديرها |
| `ne` | قائمة / C | [وحدات NE ذات 16 بت](../ne.md) |
| `unpack` | ثنائي | [فك حزم الملفات التنفيذية المحزومة](unpack.md) |

لأغراض الفحص، يحتفظ `decompile --func` (خرج C الافتراضي) وصفحتا C والتحويل من LLVM إلى C في بيئة العمل بعرض جزئي إذا حالت تعليمة دون إتمام الرفع. يعرض الشيفرة الوصفية لكل تعليمة ويحدّد مواضع الرفض بتعليمات تجميع مضمّنة وعناوينها. إذا كان طول التعليمة مجهولًا يتوقف ذلك المسار وحده دون الكتل المعروفة الأخرى. لا يمكن إعادة ترجمة هذه القائمة بوصفها شيفرة C. يظل `--check-all` وإخراج الوحدة بأكملها والرفع الأصلي يبلّغون عن الرفض الأصلي.

```bash
# شيفرة زائفة بلغة البرنامج نفسه (C++ أو Rust أو Go أو C)
neverd decompile --language=source -o out.rs rust-binary
neverd decompile --language=cpp -o out.cpp cpp-binary
neverd decompile --language=go --func main.main go-binary

# تحويلات اختيارية لدالة أصلية واحدة (يتجاوزها HighC العادي)
neverd decompile --func main --symbolic-simplify -o enhanced.c binary
neverd decompile --func main --llvm --llvm-opt=O3 -o optimized.c binary
neverd decompile --func main --llvm --llvm-opt=custom \
  --llvm-passes=instcombine,early-cse,simplifycfg,dce -o cleaned.c binary

# تعليمات أصلية للقراءة فقط داخل توقيع الدالة
neverd decompile --func main --inline-asm --asm-syntax=intel -o main.asm binary

# استعادة المفسّر
neverd decompile program --func vm_entry --devirtualize --vm-control=r10 \
  --recovery-report recovery.json -o recovered.c
```

```bash
neverd patch --hello -o patched binary
neverd patch --from-ir repl.ll -o patched binary
neverd patch --from-source repl.c --entry replacement --func 0x401000 -o patched binary
neverd patch --mode inplace -o patched binary
neverd patch --subst --flatten --mba -o patched binary
```

يمكن لتصحيحات المصدر استخدام Clang أو الوضع العادي في NeverC أو GCC عبر [ملفات تعريف المصدر والكائنات المتحقق منها](source-patching.md). تحتفظ الكائنات الأصلية بشيفرة الآلة التي أنتجها المترجم؛ ويُفحص توافق المترجم ووقت التشغيل وانتشار الاستثناءات لكل ملف تعريف.

إذا كان ثنائي ARM بعرض 32 بت لا يحدد وضع ARM/Thumb للدالة، فأعلن وضع نقطة الدخول قبل فك الترجمة. كرّر الخيار لنقاط الدخول الأخرى، مستخدمًا `:arm` عند الحاجة:

```bash
neverd decompile --arm-function-mode=0xADDRESS:thumb -o output.c binary
```

الإعلان المتعارض مع البيانات الوصفية المتحقق منها للثنائي يُفشل التحميل؛ أما الإعلان الصالح فلا يؤثر إلا في نقطة دخوله. وتتيح واجهة C الإعداد نفسه قبل التحميل عبر `neverd_session_set_arm_function_mode()`.

<!-- i18n-section: analysis -->

### أوامر التحليل

| الأمر | الغرض |
|-------|-------|
| `info` / `dashboard` / `headers` | البيانات الوصفية ونظرة عامة |
| `funcs` | الدوال المكتشفة |
| `identify` | الطرق التي يستطيع NeverD بها تحميل ملف، كما في مربع التحميل |
| `disasm` | تفكيك دالة بالاسم أو العنوان عبر `--func`؛ أضف `--instruction` وعنوانًا سداسيًا عشريًا لفحص LowIR المستعاد |
| `objdump` / `objedit` | [فاحص الكائنات](object-inspector.md) |
| `isa` | [شرح تعليمات الآلة بلغات الواجهة الإحدى عشرة](../instruction-reference.md) |
| `ir` | [شرح عمليات LowIR وMedIR بلغات الواجهة الإحدى عشرة](../ir-reference.md) |
| `sym-explore` | استكشاف محدود لمسارات LowIR الأصلية (`--func`؛ مخرجات JSON) |
| `concolic` | بذور فروع LowIR الشرطية المتحققة بإعادة التشغيل |
| `simplify` | [تبسيط تعبير متجه بتات](solver.md) |
| `optimize-ir` | تحسين LLVM IR النصي بصورة معاملاتية |
| `scan --gguf` | [فحص النماذج المحلية ومقارنة الموترات والتحقق من إعادة بناء GGUF منفصلة](model-scan.md) |
| `scan` | [فحص عمر الكائنات والتهيئة والحدود وسلاسل التنسيق (JSON)](memory-safety-scan.md) |
| `hex` | تفريغ سداسي عشري عند عنوان |
| `cfg` / `callgraph` | CFG / مخطط الاستدعاءات (JSON؛ مع DOT أو SVG اختياريًا) |
| `paths` | مسارات الاستدعاء بين الدوال عبر نقاط عبور |
| `calltree` | مستدعو الدالة ومستدعاها حتى عمق مختار |
| `xrefs` | المراجع المتقاطعة |
| `switches` | جداول القفز لعبارات switch من تحليل البرنامج كاملًا |
| `types` | الأنواع المحلية والتخطيط وعرض المصدر |
| `items` | تعريف عناصر البيانات أو سردها |
| `operands` | عرض المعاملات بأساس مختار أو سرد تلك الصيغ |
| `function-edits` | إنشاء تعديلات الدوال أو حذفها أو سردها |
| `analysis-sections` | [سرد أقسام صورة التحليل أو إضافتها أو إزالتها](analysis-sections.md) |
| `strings` / `search` | السلاسل النصية / البحث عن بايتات أو نص |
| `imports` / `exports` / `symbols` / `relocs` | الجداول |
| `segments` / `sections` / `entrypoints` | التخطيط |
| `diff` | مقارنة ثنائيين (`-a` / `-b`) |
| `lineage` | [تتبع الدوال عبر مقارنات ثنائية محفوظة](../binary-diff-lineage.md) |
| `bench` | أداة قياس الأداء (أزمنة بصيغة JSON) |
| `sigmaker` / `sigmaker --verify` | مولّد `.pat` من المكتبات الثابتة |
| `emulate` | [محاكاة عمليات الضيف](process-emulation.md) |
| `emulate-driver` | [محاكاة برامج تشغيل Windows](driver-emulation.md) |
| `execution` | [التحكم في حمل عمل دائم بأسطر JSON](runtime-modules.md) |
| `cpu-capabilities` | [الاستعلام عن إعداد CPU وقدراته وخلفياته](cpu-execution.md) |
| `x87-capabilities` | [الإبلاغ عن قدرات x87 الدلالية المحدودة](../x87-semantics.md) |
| `translate-object` | [ترجمة مجموعة فرعية محدودة من x86-64 إلى كائن AArch64 مدقّق](architecture-details.md) |
| `debug` | [التصحيح عن بُعد](../remote-debugging.md) |
| `sigs` | أنماط التواقيع (`--auto`) |
| `modules` | فحص موارد وحدات التشغيل الصريحة أو التحقق منها |
| `rename` / `annotate` / `bookmarks` | تعليقات الجلسة وعلاماتها |
| `export` | تصدير النتائج |
| `arch` | [عرض التفكيك أو مخطط تدفق التحكم أو الشيفرة شبه البرمجية باستخدام إضافة معالج مكتوبة بلغة Python (مثالا Tiny8 وZenella)](architecture-plugins.md) |
| `plugins` | عرض الإضافات أو تشغيلها |
| `setup-git` / `merge-project` | إعداد مشاركة git والدمج ثلاثي الاتجاه لمشاريع NeverD |

تقبل معظم أوامر التحليل الخيار `--json`. يختار `sigs --auto` مجموعة التواقيع المرفقة التي تطابق الصيغة والمعمارية وعرض البت (راجع [اختيار التواقيع](signature-selection.md)). يثبّت `sigs --fetch` المكتبة في `signature/` بجانب البرنامج أو حزمة `.app`. وحدها حزم macOS الموقّعة بشهادة تستخدم دليل Application Support للمستخدم. على الطرفية، يعرض `sigs --fetch` حجم التنزيل ويطلب التأكيد. استخدم `--yes` للتنزيل دون سؤال. هذا الخيار إلزامي إذا لم يكن الإدخال القياسي متصلاً بطرفية. تُخزَّن المكتبات الكبيرة بعد تحليلها مؤقتًا في دليل ذاكرة التخزين المؤقت للمستخدم؛ ويحدّد `NEVERD_SIGNATURE_CACHE` دليلًا آخر، وتُعطّل القيمة `off` الذاكرة المؤقتة.

<!-- i18n-section: sdk-and-plugins -->

## SDK والإضافات

يستخدم المطورون الذين يدمجون المحرك **واجهة C الخالصة** في `libneverd`:

| الترويسة | الدور |
|----------|-------|
| `NeverDCAPI.h` | الجلسة والرفع وفك الترجمة وإعادة الكتابة وIR / CFG والتعليقات التوضيحية |
| `NeverDPlugin.h` | ABI الإضافات بصيغة مكتبة ديناميكية |

```c
neverd_session_t s = neverd_session_create();
neverd_session_load(s, "binary.exe");
neverd_session_analyze(s);

const char *c = neverd_decompile(s, 0x401000);
neverd_free_string(c);
neverd_session_destroy(s);
```

في EVM، يختار الاستدعاء `neverd_decompile_all_ex(..., NEVERD_OUTPUT_SOLIDITY, ...)` صيغة Solidity صراحةً؛ بينما ما زالت الدالة القديمة `neverd_decompile_all` تُخرج C. راجع [أمثلة C API لـEVM](evm.md#c-api).

تشترك المكتبات الأصلية المشتركة وملفات Python `.py` في دورة حياة واحدة للإضافات، وتُكتشف في `<neverd-dir>/plugins` و`~/.neverd/plugins` و`$NEVERD_PLUGIN_PATH`. ابنِ المثال الأصلي بالخيار `-DNEVERD_BUILD_PLUGINS=ON`؛ ويغطي [دليل الإضافات الأصلية](plugins.md) الواصف ودوال رد النداء وخطوات البناء وقواعد ABI. دعم Python مفعّل افتراضيًا ويمكن تعطيله بالخيار `-DNEVERD_ENABLE_PYTHON_PLUGINS=OFF`؛ ويغطي [دليل إضافات Python](python-plugins.md) حزمة SDK المنمّطة ومسار التغليف.

سجّل خوادم MCP المحلية التي تستخدم stdio وإضافات العمليات مرة واحدة في [مركز أدوات Harness](harness-tools.md). امنح صلاحيات الوصول لكلّ من Harness والعملاء الخارجيين على حدة. يكفي إدخال واحد لبوابة MCP في كل عميل.

<!-- i18n-section: contributing -->

## المساهمة

تُدمج جميع أعمال التطوير في الفرع **`dev`**. يغطي [CONTRIBUTING.md](CONTRIBUTING.md) الإعداد، والفرق بين بناءي Release وDebug، وأسلوب الكتابة، والاختبارات المستهدفة، ومتطلبات طلبات السحب (pull requests). وتربط [دليل العمارة](architecture.md) و[تفاصيل البنية](architecture-details.md) و[مبادئ التنفيذ](../development-principles.md) و[دليل الاختبارات](testing.md) و[تفاصيل الاختبارات](testing-details.md) التغييرات الشائعة بالشيفرة ومجموعات الاختبار المسؤولة عنها.

<!-- i18n-section: license -->

## الترخيص

يُرخَّص NeverD بموجب [GNU AGPL الإصدار 3 فقط](../../LICENSE). عند إعادة توزيع شيفرة خاضعة لهذا الترخيص أو تعديلات عليها، بما في ذلك إعادة الاستخدام بمساعدة الذكاء الاصطناعي/النماذج اللغوية الكبيرة (AI/LLM) وتحويلات الشيفرة المبنية على LLVM، احتفظ بإشعارات حقوق النشر والترخيص والضمان، وبنسبة العمل إلى المشروع ومصدره الواردين في [NOTICE](../../NOTICE). يصف دليل [نسبة العمل إلى أصحابه والاستشهاد](ATTRIBUTION.md) المتطلبات والنطاق والأمثلة؛ وللمراجع القابلة للتتبع، اذكر ملف المصدر والإصدار الدقيق أو الالتزام (commit). يوفّر [CITATION.cff](../../CITATION.cff) بيانات وصفية للاستشهاد بالبرمجيات، لكن الاستشهاد لا يغني عن الامتثال للترخيص.

تحتفظ مكونات LLVM بترخيص Apache-2.0 WITH LLVM-exception، وتحتفظ Capstone و[المصادر الخارجية الأخرى](../../third_party/README.md) بتراخيصها الخاصة.
