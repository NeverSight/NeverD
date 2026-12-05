**اللغات**: [English](../web-electron-profile.md) | [简体中文](../zh-CN/web-electron-profile.md) | [繁體中文](../zh-TW/web-electron-profile.md) | [日本語](../ja/web-electron-profile.md) | [한국어](../ko/web-electron-profile.md) | [Français](../fr/web-electron-profile.md) | [Deutsch](../de/web-electron-profile.md) | [Español](../es/web-electron-profile.md) | [Italiano](../it/web-electron-profile.md) | [Русский](../ru/web-electron-profile.md) | [العربية](web-electron-profile.md)

[← فهرس التوثيق](README.md)

# بيان Electron وأدلة المصدر

> تلخّص هذه الصفحة [الدليل الإنجليزي](../web-electron-profile.md)؛ وتبقى قواعد تعبيرات المسار وجدول الميزانيات الكامل في الدليل الإنجليزي.

تستهلك هذه المكوّنات المكتوبة بلغة C++ داخل العملية أدلةَ مخرجات ملتقطة محدَّدة صراحةً ووحدات مصدرية محلَّلة. وهي تكمل [قارئ ASAR](web-asar-profile.md)؛ فلا تصادق على توزيعة Electron، ولا تستنتج إصدارها وقت التشغيل، ولا تنفّذ شيفرة التطبيق، ولا تبني رسمًا كاملًا للتطبيق.

## مرشحو نقاط الدخول من البيان

يقرأ `electron-40-package-entry-candidates-v1` ملف JSON محدود الحجم من ملف أصلي أو من عنصر ASAR متاح. إذا كان `main` غائبًا أو null أو false أو صفرًا أو سلسلة فارغة فيُختار البديل الموثَّق `index.js`، وتُعدّ السلسلة غير الفارغة تصريحًا، وتبقى القيم من الأنواع الأخرى غير مدعومة. وتعطي `.mjs` و`.cjs` والحقل `type` مرشَّح نوع مصدر، لا وضع تشغيل مُتحقَّقًا منه أبدًا.

يجب أن تطابق تجزئةُ البيان ظهورَه الملتقط. ولا يقارن مسار الدخول إلا بالعناصر المتاحة المطابقة تمامًا تحت مجلد البيان في فضاء الأسماء الملتقط نفسه، وتستخدم عناصر ASAR فضاء الأسماء الافتراضي للاستخراج، بما في ذلك الملفات غير المحزَّمة المرتبطة. ولا بحث بالامتداد أو الفهرس أو الحزمة، ولا رجوع إلى المضيف، ولا جلب عن بُعد، والمسارات ذات مكوّنات الأب أو المطلقة أو مسارات الأجهزة أو غير الآمنة لا تجيز أبدًا قراءة أخرى. وتُسجَّل حقول الاسم والإصدار واسم المنتج بوجودها فقط، والاعتماد المعلَن على Electron بيانات وصفية لا دليل على تثبيت بيئة تشغيل بعينها، ويُبلغ الاختيار عن `framework_evidence: caller_selected_profile`.

## الحدود المرئية في المصدر

يعتمد `electron-static-boundaries-v1` على المالكين المشتركين للصياغة والارتباطات والوحدات والقيم الأولية المنتهية، ويوفّر `javascript-module-origin-candidates-v2` الأصل النحوي انطلاقًا من استيرادات ESM ومرشحي require الحرفيين عبر مُهيِّئات لا يُكتب فوقها والتفكيك والوصول الساكن إلى الأعضاء. ولا تثبت الأسماء المستعارة التهيئة أو إمكان الوصول أو محتوى الكائن أو سلوك getter أو قيمة دالة وقت التشغيل. ولا يختلق require المحجوب أو الارتباطات المعاد إسنادها أو eval المباشر المحتمل أو دورات الأسماء المستعارة أو الأعضاء المحسوبة أو الانتشار بين الإجراءات أي أصل، ولا تكفي أسماء المصدر وحدها لتحديد واجهة Electron.

يطابق المستهلك صياغة الوحدات الصريحة `electron` أو `electron/main` أو `electron/renderer`، بما فيها الاستيرادات المعاد تسميتها وتفكيك require، في أربع فئات ثابتة:

- إنشاء `BrowserWindow`، وخيارات preload المعلَنة بصورة فريدة، واستدعاءات `loadFile` / `loadURL` على النوافذ المنشأة؛
- مرشحو `webContents.send` / `postMessage` على النوافذ المنشأة؛
- مرشحو `ipcMain` (handle/listen/الإزالة) و`ipcRenderer` (invoke/send/listen/الإزالة)؛
- مرشحو `contextBridge.exposeInMainWorld` و`exposeInIsolatedWorld`.

يحتفظ كل حدّ بالعقدة والنطاق الأصليين وفهرس طلب الوحدة ومعرّف التحليل وعقد الإنشاء والقيمة والواجهة، فيمكن ربطه بصفحات الوحدات والتنقل ومراسي تخزين المصدر وعروض المصدر المراجَعة. ولا تدخل القنوات وعناوين URL والمسارات ومفاتيح الواجهات المكشوفة في الإخراج العادي، وتبقى القيم الديناميكية صريحة. وتبلغ كل خلاصة عن `analysis_status: partial` و`runtime_targets_verified: false`: فالعدد صفر يعني عدم وجود تطابق وفق هذا الملف لا غياب IPC، ولا يصدر أي حكم بشأن الأذونات أو الإعدادات الأمنية الافتراضية أو قابلية الاستغلال أو تدفق الرسائل وقت التشغيل.

## الواجهات والميزانيات

تضيف واجهة C API الدوال `neverd_web_electron_manifest_analyze_json` و`neverd_web_electron_source_analyze_json` و`neverd_web_electron_source_records_json`؛ وتحمل عمليات العامل الأسماء نفسها دون `neverd_` و`_json`. وتُرفض الحقول المجهولة، وتستخدم النتائج مراجعات ويب دقيقة وسياسة `metadata-only-v1` المشتركة، ويبقى تحليل البيان متاحًا دون محلّل JavaScript بينما تُرجع عمليات المصدر `capability_unavailable`.

```console
neverd web electron-manifest ./captured-app 2
neverd web electron-manifest ./package.json
neverd web electron-source ./main.js commonjs
neverd web asar-manifest ./app.asar 0 - 1
neverd web asar-electron ./app.asar 0 - 0 commonjs
neverd web bun-electron ./standalone 0 module
neverd web electron-ipc ./captured-app 2 1:commonjs 3:commonjs
neverd web asar-ipc ./app.asar 0 - 1 0:commonjs 2:commonjs
neverd web electron-entries ./captured-app 2 1:commonjs 3:commonjs
neverd web asar-entries ./app.asar 0 - 1 0:commonjs 2:commonjs
```

الفهارس توضيحية: اختر الموضع الفعلي للمخرَج الملتقط أو العنصر أو وحدة Bun؛ و`-` تترك موارد ASAR غير المحزَّمة بلا ربط. ولا يُنشأ أي ملف JavaScript مؤقت ولا يُشغَّل أي ملف تنفيذي خارجي ولا يُطلق الهدف. والميزانيات، مثل 1 MiB من بايتات البيان و2000000 خطوة تحليل و10000 سجل حدود وصفحات من 1 إلى 512 مدخلًا، حدود لكل تحليل لا ضمانًا للذاكرة أو الزمن لكامل العملية.

## الاختيار الصريح للمصادر وربط القنوات

يقبل `electron-scoped-channel-candidates-v1` بيانًا محلَّلًا ومن 1 إلى 16 زوجًا من المصدر/الدليل محدَّدة صراحةً، كل منها عنصر ملتقط مطابق تمامًا تحت مجلد البيان في فضاء أسماء الظهور نفسه. ويبقى الملف غير المحزَّم وظهوره في ASAR هويتين مختلفتين وإن تطابقت بايتاتهما، ولا يكتشف المحلّل مصادر ولا يستوردها أبدًا. وتُقارَن القنوات الثابتة الخاصة بتساوٍ دقيق في UTF-16، وتأتي هوياتها من النطاق المختار كله ومن الرقم الترتيبي للظهور الأول.

تجمّع النتيجة مرشحي IPC وتعدّ الأزواج المتوافقة (renderer invoke مع main handle، وrenderer send مع main listen، وwebContents send مع renderer listen) دون بناء كل زوج. وتبقى الوسائط الديناميكية أو الغائبة أو غير النصية بنقاط طرفية غير محلولة، ومفاتيح ContextBridge ليست أسماء قنوات IPC. والخيارات هي `{"schema_version":1,"source_ids":[...]}` مضافًا إليها معرّف مخرَج البيان، وتُمرَّر إلى `neverd_web_electron_ipc_analyze_json` و`neverd_web_electron_ipc_records_json` أو إلى `web_electron_ipc_analyze` / `web_electron_ipc_records` لدى العامل.

تبقى كل النتائج جزئية: `scope_evidence` هو `caller_selected_manifest_and_sources`، و`selection_complete` هو false، و`runtime_routing_verified` / `process_roles_verified` هما false. وتساوي السلاسل لا يثبت أن الاستدعاءات تعمل أو أن واجهاتها لم تُعدَّل أو أن الطرفين في عمليتين متوافقتين أو أن الرسائل تصل إلى معالج نشط.

## مرشحو نقاط الدخول الملتقطة لـ preload وعملية العرض

يعيد `electron-captured-entry-candidates-v1` استخدام مالك القبول نفسه. ويحتاج إلى أدلة البيان والمصدر المخزَّنة مؤقتًا دون تحليل IPC، ولا يقارن إلا بالعناصر المتاحة المطابقة تمامًا في فضاء الأسماء الملتقط: دون بحث بالاسم الأساسي أو رجوع إلى الامتداد أو استعلام عن نظام الملفات أو تحليل HTML تلقائي أو إغلاق للاستيرادات.

`javascript-captured-portable-path-candidates-v1` مسؤول عن تعبيرات المسار الخاصة. وجذوره هي `__dirname`/`__filename` في CommonJS دون كتابة لاحقة و`app.getAppPath()` و`import.meta.url`؛ وتخضع الأسماء المستعارة البسيطة وضمّ السلاسل والقوالب واستدعاءات join وresolve وnormalize وdirname الأصلية من `path`/`node:path` وfileURLToPath ومُنشئات URL من `url`/`node:url` لقواعد منتهية في فضاء أسماء افتراضي للجذر الملتقط. وتُرفض القيم الحرفية المطلقة الخارجية ومجلدات العمل المجهولة والخروج من الجذر والمكوّنات غير الآمنة والبحث الديناميكي وeval المباشر والنتائج بين الإجراءات، وتقع مراجع الاستعلام والجزء والعناوين المطلقة خارج الملف.

تربط المدخلات بالحد وجذر المسار والعملية، وتحمل رفضًا ثابتًا أو حالة عنصر مطابق تمامًا، لكن المسارات وعناوين URL لا تظهر في الإخراج أبدًا. والعمليات هي `neverd_web_electron_entries_analyze_json` و`neverd_web_electron_entry_records_json` و`web_electron_entries_analyze` و`web_electron_entry_records`. وتبقى الخلاصات جزئية، مع `runtime_entries_verified` و`runtime_path_bases_verified` و`selection_complete` بالقيمة false، و`html_analysis: not_analyzed`.

## الحدود والمحوّلات ذات الصلة

يفحص [ملف HTML](web-html-profile.md) المنفصل مرشحي HTML والنصوص البرمجية المحدَّدة صراحةً، ولا يبني ربط نقاط الدخول إغلاقًا كاملًا لـ HTML أو الاستيرادات. ويبقى توجيه القنوات وقت التشغيل والأغلفة وتدفق البيانات العامان ومصادقة التوزيعة والتحقق من إصدار وقت التشغيل غير مؤهَّلة. ولكل من NW.js/VSIX وTauri/Wails وCEF/WebView [ملفات محوّلات سطح مكتب](../web-desktop-adapter-matrix.md) خاصة به؛ ويُسجَّل التأهيل المنفَّذ في [السجل](../web-analysis-implementation.md)، ويُسجَّل قبول المسألة كلها في [تدقيق القبول](../web-epic-acceptance.md).
