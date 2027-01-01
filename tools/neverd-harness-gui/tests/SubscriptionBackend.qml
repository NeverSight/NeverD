import QtQuick

QtObject {
    property var api: ({
            protocol: "responses",
            url: "https://example.invalid/v1",
            model: "local",
            imageInput: "disabled",
            hasKey: true,
            contextTokens: 128000,
            outputTokens: 8192,
            timeoutSeconds: 120,
            maxAgents: 4,
            maxDepth: 3
        })
    property var modelSettings: api
    readonly property var savedApiSettings: modelSettings.subscription ? api : ({})
    property var savedSubscriptions: ({})
    property string provider: ""
    property var subscriptionLogin: ({
            status: "idle"
        })
    property bool credentialBusy: false
    property bool testingConnection: false
    property string credentialStatus: ""
    property string connectionStatus: ""
    property string mcpPath: "my-mcp"
    property int opened: 0
    property int saves: 0
    property var sent: ({})
    property var listed: ({})
    signal modelSettingsSaved
    signal credentialChanged
    signal modelListResolved(int id, var models, string error)
    signal modelContextResolved(int id, int tokens, string error, var caps)
    function modelDefaults(id, url, context, output) {
        return catalog.modelDefaults(id, url, context, output);
    }
    function cancelConnectionTest() {
    }
    function beginSubscriptionLogin(id) {
        provider = id;
        subscriptionLogin = {
            status: "requesting"
        };
    }
    function waiting() {
        subscriptionLogin = {
            status: "waiting",
            url: provider === "grok" ? "https://x.ai/activate" : "https://opencode.ai/console/device",
            code: "ABCD-EFGH"
        };
    }
    function openSubscriptionLogin() {
        ++opened;
    }
    function cancelSubscriptionLogin() {
        subscriptionLogin = {
            status: "idle"
        };
    }
    function approve() {
        subscriptionLogin = {
            status: "approved",
            settings: Object.assign({}, api, {
                subscription: provider,
                subscriptionDraft: true,
                imageInput: "auto",
                hasKey: false,
                protocol: provider === "grok" ? "responses" : "chat-completions",
                completionTokenField: provider === "grok" ? "auto" : "max_tokens",
                url: provider === "grok" ? "https://api.x.ai/v1" : "https://opencode.ai/inference/go",
                model: provider === "grok" ? "grok-4.7" : "kimi-k3",
                contextTokens: 500000,
                outputTokens: 128000,
                useModelDefaults: true
            })
        };
    }
    function requestModelList(id, settings, key, clear) {
        listed = {
            settings,
            key,
            clear
        };
        // A missing catalog need not block a manually selected model.
        modelListResolved(id, [], "Catalog unavailable");
    }
    function testConnection(settings, key, clear) {
        sent = {
            settings,
            key,
            clear
        };
    }
    function updateModelSettings(settings, key, clear, mcp) {
        sent = {
            settings,
            key,
            clear,
            mcp
        };
        ++saves;
        const saved = Object.assign({}, savedSubscriptions);
        if (modelSettings.subscription && modelSettings.subscription !== settings.subscription)
            saved[modelSettings.subscription] = modelSettings;
        delete saved[settings.subscription];
        savedSubscriptions = saved;
        modelSettings = Object.assign({}, settings, {
            subscriptionDraft: false
        });
        modelSettingsSaved();
    }
    function signOutSubscription(id) {
        if (id !== modelSettings.subscription) return;
        modelSettings = api;
        modelSettingsSaved();
    }
}
