**اللغات**: [English](../harness-tools.md) | [简体中文](../zh-CN/harness-tools.md) | [繁體中文](../zh-TW/harness-tools.md) | [日本語](../ja/harness-tools.md) | [한국어](../ko/harness-tools.md) | [Français](../fr/harness-tools.md) | [Deutsch](../de/harness-tools.md) | [Español](../es/harness-tools.md) | [Italiano](../it/harness-tools.md) | [Русский](../ru/harness-tools.md) | [العربية](harness-tools.md)

[← فهرس التوثيق](README.md)

# مركز أدوات Harness وبوابة MCP

> [الدليل بالإنجليزية](../harness-tools.md)

سجّل كل برنامج مرة واحدة في Harness. يكفي إدخال MCP واحد للبوابة في كل واجهة أوامر خارجية بدلًا من نسخ إعدادات جميع الخوادم. **الدليل مشترك، أما العمليات الجارية ومعرّفات الطلبات فمستقلة.** لا حاجة إلى إبقاء نافذة Qt مفتوحة.

## تسجيل مصدر

افتح **إعدادات مساحة العمل ← عام ← مركز الأدوات** في `neverd-harness-qt` أو شغّل البرنامج بالخيار `--show-tool-center`. اختر ملفًا تنفيذيًا محليًا وأدخل كل وسيطة في حقل مستقل دون علامات اقتباس الصدفة. لإضافة تعمل في عملية منفصلة، اختر ملف البيان و[دليل الأدوات](tools-layer.md). لا يؤدي التسجيل إلى تثبيت حزم أو فحص المشروع.

يكون المصدر الجديد مفعّلًا لكن لا يملك أي طرف إذن استخدامه بعد. اختر **NeverD Harness** ‏(`agent`) أو **العملاء الخارجيون** ‏(`external`) أو كليهما. تُحفظ التغييرات فورًا. استبدل المسارات في المثال التالي بمساراتك. سيتاح خادم الوثائق للطرفين، بينما تقتصر إضافة الحساب على Harness.

```sh
neverd-harness tools add-mcp docs -- /opt/docs/bin/server --stdio
neverd-harness tools add-plugin /opt/math/plugin.json --catalog /opt/math/tools.json --id math
neverd-harness tools grant docs agent
neverd-harness tools grant docs external
neverd-harness tools grant math agent
neverd-harness tools list
```

يخزّن ملف `tools.json` في مجلد بيانات Harness المصادر والأذونات، وهو يختلف عن دليل الإضافة نفسها. لعزل الإعدادات، حدّد المجلد نفسه باستخدام `--data-dir` للنافذة وواجهة الإدارة والبوابة. يشمل الإذن المصدر بأكمله، ويتشارك كل العملاء الخارجيين الذين يستخدمون هذا المجلد إذن الوصول الخارجي.

## توصيل عميل خارجي

افتح **توصيل عملاء خارجيين** في مركز الأدوات. يعرض كل صف مسار ملف إعدادات المستخدم وحالة التسجيل، ولا يختبر الاتصال الفعلي. اضغط على **تحديث** للتحقق من التغييرات الخارجية.

انقر على **اتصال** بجانب العميل المطلوب ثم أعد تشغيل ذلك العميل. تُسجَّل بوابة `neverd` فقط لحسابك، من دون تثبيت واجهة الأوامر أو تشغيل الأدوات أو الموافقة على الاستدعاءات. مثلًا، قد يظل `codex exec` بحاجة إلى موافقة.

- Codex CLI: الملف `~/.codex/config.toml` (أو `$CODEX_HOME/config.toml`). للتحقق استخدم `codex mcp get neverd`.
- Claude Code: الملف `~/.claude.json` (أو `$CLAUDE_CONFIG_DIR/.claude.json`) دون تعديل ملف المشروع `.mcp.json`. للتحقق استخدم `claude mcp get neverd`.

ملفات إعدادات المستخدم الافتراضية الأخرى:

- OpenCode: `~/.config/opencode/opencode.json` (`$XDG_CONFIG_HOME`, `$OPENCODE_CONFIG`)
- Grok Build: `~/.grok/config.toml`
- OMP (Oh My Pi): `~/.omp/agent/mcp.json` (`$PI_CODING_AGENT_DIR/mcp.json`)
- Cursor: `~/.cursor/mcp.json`
- Gemini CLI: `~/.gemini/settings.json`
- GitHub Copilot CLI: `~/.copilot/mcp-config.json` (`$COPILOT_HOME/mcp-config.json`)
- Qwen Code: `~/.qwen/settings.json`
- Kiro: `~/.kiro/settings/mcp.json`
- Windsurf: `~/.codeium/windsurf/mcp_config.json`
- VS Code: `Code/User/mcp.json`
- Claude Desktop: `Claude/claude_desktop_config.json`

لا تُعدَّل ملفات JSON المحتوية على تعليقات ولا الملفات غير الصالحة. تحقّق من المسار المعروض.

استخدم متغيرات البيئة نفسها في Qt والعميل. لا يغيّر تكرار التسجيل الملف أو الأدوات المعطّلة أو قواعد الموافقة. إذا كان `neverd` يشير إلى خادم آخر أو كان الملف غير صالح أو رابطًا رمزيًا فلن تتم الكتابة فوقه. في حال تعارض الأسماء أضف البوابة يدويًا باسم آخر.

لا يظهر زر **قطع الاتصال** إلا لبوابة سجّلها مركز الأدوات ولم تُعدّل. قبل إزالتها يعيد Harness قراءة الملف ويتحقق من العلامة `NEVERD_HARNESS_REGISTRATION` والأمر ومجلد البيانات. لا يتغير العميل الآخر ولا الخوادم الأخرى ولا أذونات الأدوات. أعد تشغيل العميل المعني.

لا يدير المركز الإدخالات اليدوية أو القديمة التي لا تحمل العلامة حتى إن تطابقت. ويحمي أيضًا الإدخالات المخصّصة أو المعطّلة أو المتعارضة في الاسم. لا تستخدم `codex mcp remove neverd` أو `claude mcp remove --scope user neverd` إلا بعد التحقق من الإدخال الذي تريد إزالته يدويًا.

### اختبار الاتصال

اضغط على **اختبار الاتصال** في الصف المطابق للبوابة. يشغّل Harness بوابة جديدة ويجري مصافحة MCP ثم يقرأ `tools/list` لعرض الأسماء العامة ومصدر كل أداة (خادم MCP أو إضافة تعمل في عملية منفصلة). لا يبدأ إلا المصادر المفعّلة ذات الوصول الخارجي. لا يُرسَل أي طلب إلى النموذج أو استدعاء `tools/call`.

توضح النتيجة ما إذا كان العميل أو وحدة MCP التابعة له أو البوابة وحدها قد أكّد أسماء الأدوات. يبحث Harness عن العميل في `PATH` ويستخدم ملف إعدادات مؤقتًا لا يحتوي إلا على هذه البوابة. لا يثبّت حزمًا ولا ينسخ بيانات اعتمادك.

- تعرض **Codex CLI وClaude Code وGrok Build وCursor وGitHub Copilot CLI وQwen Code** أسماء الأدوات مباشرةً. يستخدم Copilot جلسة بلا اتصال، ويقرأ Qwen حدث التهيئة للأمر المحلي `/about`.
- يمرّر **OpenCode** تعريفات الأدوات إلى موفّر محلي مؤقت لا يعيد إلا الأسماء. إذا لم تتوفر أسماء، يتحقق Harness من الاتصال باستخدام `mcp list`.
- يستخدم **OMP (Oh My Pi)** وحدة MCP الرسمية. يجب توفر `bun` و`omp` في `PATH`، وأن يشير `omp` إلى حزمة `@oh-my-pi/pi-coding-agent` المثبّتة. إذا كان لديك الملف التنفيذي المستقل دون الوحدة، تظهر نتائج البوابة فقط.
- يستخدم **Gemini CLI** بيئة Node.js وحزمة `@google/gemini-cli-core` المثبّتة بجانب برنامج سطر الأوامر. بدون الوحدة، يتحقق `mcp list` من الاتصال فقط.
- يفتح **VS Code** نافذة مؤقتة بملف شخصي ومجلد إضافات منفصلين. يشغّل Harness خادم `neverd` فقط ويقرأ الأسماء التي تنشرها `vscode.lm.tools`. يلزم إصدار سطح مكتب متوافق (الأمر `code` في `PATH` أو التطبيق في موقعه الافتراضي على macOS).
- في **Kiro وWindsurf (Cascade) وClaude Desktop**، حدّث `neverd` في عميلك المعتاد أو أعد تشغيل العميل. أبقِ الاتصال مفتوحًا وأعِد الاختبار. بالنسبة إلى تسجيلات مركز الأدوات، يتحقق Harness مما إذا كان اتصال نشط قد طلب القائمة نفسها عبر `tools/list`. ويُستخدم هذا الفحص أيضًا إذا تعذّر جلب الأسماء من VS Code. لا تُقرأ بيانات تسجيل الدخول ولا تُنسخ. يؤكد الفحص القائمة التي أرسلتها البوابة، **وليس** الأدوات التي أبقاها العميل أو وافق عليها. عند عدم وجود تطابق، لا تظهر إلا نتيجة البوابة.

إذا تعذر التحقق من العميل أو فشل، توضح النافذة أن النتائج من البوابة. إذا نجح الاتصال وكانت القائمة فارغة فتحقق من صلاحيات الوصول الخارجي ثم أعد الاختبار. تظل سياسات المشروع ومتطلبات الموافقة سارية في الجلسات الفعلية.

### الإعداد اليدوي

اختر **توصيل عملاء خارجيين ← نسخ الإعدادات**. يتضمن الإعداد الناتج المسار الفعلي لواجهة الأوامر ومجلد البيانات. فيما يلي مثال لعميل يقبل صيغة `mcpServers` ويستخدم المجلد الافتراضي:

```json
{
  "mcpServers": {
    "neverd": {
      "command": "/opt/neverd/bin/neverd-harness",
      "args": ["gateway", "--stdio"]
    }
  }
}
```

استخدم الملف التنفيذي نفسه ومصفوفة الوسيطات نفسها للصيغ الأخرى. لا تستخدم `serve --stdio` فهو بروتوكول تطبيق سطح المكتب الخاص. لا يوفّر [`gateway --stdio`](../../tools/neverd-harness/gateway/Gateway.cpp) إلا أدوات MCP؛ فلا يتيح المحادثات أو إجراءات المشروع أو بيانات اعتماد النموذج أو جلسة بيئة العمل المتصلة. ولا يمرّر الموارد أو قوالب التوجيه أو حركة HTTP.

## مسار الاستدعاء إلى المزوّد

```text
neverd-harness-qt ── serve --stdio ── manageTools ─┐
neverd-harness tools ──────────────────────────────┴─ ToolCatalog → tools.json

HarnessLoop                 ── agent    ─┐
MCP client → gateway --stdio ── external ─┴─ ToolHub ← ToolCatalog
                                             │
                                    NphTools / ToolRegistry
                                             │
                                  ┌──────────┴──────────┐
                             StdioMcpClient       ProcessActions
                                  │                     │
                              MCP server           NPH plugin
```

1. تستدعي النافذة [`manageTools`](../../tools/neverd-harness-qt/ui/ToolCenter.qml) عبر الاتصال القائم. وتستخدم مع واجهة الأوامر المكوّنين [`ToolCommands`](../../tools/neverd-harness/ToolCommands.cpp) و[`ToolCatalog`](../../tools/neverd-harness/runtime/ToolCatalog.cpp) للتحقق من الإعدادات وحفظها في عملية ذرّية. لا يؤدي عرض المصادر إلى تشغيل البرامج أو كشف وسيطاتها.

2. يختار [`ToolHub`](../../tools/neverd-harness/runtime/ToolHub.cpp) المصادر المفعّلة والمصرّح بها للمستهلك ويسجلها في نسخة [`NphTools`](../../tools/neverd-harness/runtime/NphTools.cpp) الخاصة به. يثبّت [`ToolRegistry`](../../lib/tools/ToolRegistry.cpp) التسجيلات المحدّدة لكل خطوة للنموذج أو اتصال بالبوابة. تظهر أداة `search` في خادم `docs` باسم `docs__search`. تُضاف لاحقة مشتقة من بصمة الاسم إذا كان طويلًا أو غير متوافق. استخدم الاسم الظاهر في القائمة.

3. يهيّئ [`StdioMcpClient`](../../tools/neverd-harness/runtime/StdioMcpClient.cpp) العملية، ويتتبّع صفحات `tools/list` ويمرّر `tools/call` مع الحفاظ على مخطط المدخلات. يتحقق المزوّد من الوسيطات. تُستبعد الأدوات المعلّمة بأنها مدمّرة أو غير مقتصرة على القراءة. يظل محوّل ND المستقل [`AnalysisSession`](../../tools/neverd-harness/runtime/AnalysisSession.cpp) مسؤولًا عن التحقق من هوية الملف وقراءة الموارد.

4. في [إضافات العمليات](plugin-host.md)، يربط [`installProcessTools`](../../lib/tools/ProcessTools.cpp) الإجراءات عبر [`ProcessActions`](../../lib/plugin/ProcessActions.cpp). لا تتاح إلا إجراءات `read` المستقلة التي تعمل دون واجهة رسومية وتحدّد `context: "none"` ولا تحتاج إلى خدمات المضيف. تُعاد القيمة 9 بصيغة `{"data":9}`. يتولى NPH الإلغاء، ولا يؤدي إغلاق عميل إلى إيقاف مزوّدي العملاء الآخرين.

## الأذونات واستكشاف الأخطاء

**تحقق من موثوقية البرنامج نفسه ولا تعتمد على تصريحاته وحدها.** تعمل البرامج بصلاحياتك خارج أي بيئة معزولة. قد تتاح أداة MCP حتى لو لم تتضمن توصيفًا لسلوكها. تُحفظ الوسيطات محليًا، فلا تضع فيها أسرارًا. قد تدخل النتائج ضمن مدخلات النموذج وسجل المحادثة.

```sh
neverd-harness tools doctor
neverd-harness tools revoke docs external
neverd-harness tools disable math
neverd-harness tools enable math
neverd-harness tools remove math
```

- **الأداة غير ظاهرة:** تحقق من مجلد البيانات وحالة التفعيل والإذن. بعد إضافة مصدر أو منحه الإذن، ابدأ مهمة جديدة في Harness أو أعد توصيل العميل. يؤدي سحب الإذن أو تعطيل المصدر أو تغيير تسجيله إلى منع الاستدعاءات التالية عند إعادة التحقق حتى إن بقي الاسم في قائمة قديمة. لا يتراجع النظام عن عمل بدأ بالفعل.

- **فشلت التهيئة:** يفحص `doctor` الملفات المحلية وترويسات الدليل دون إجراء اتصال فعلي. أصلح المصدر المحدّد أو عطّله ثم أعد المحاولة. يحذف `remove` التسجيل فقط ويُبقي الملفات.

- **اختبار الانحدار:** بعد بناء واجهة الأوامر والبرامج المساعدة مع تفعيل الاختبارات، تحقّق محليًا من البروتوكول والمزوّدين ومساحة العمل. لا تحتاج إلى نموذج مدفوع.

```sh
ctest --test-dir build-harness -C Release --output-on-failure \
  -R '^NeverDHarness\.(gateway_protocol|tool_hub|client_registration|Interactions|Appearance)$'
```
