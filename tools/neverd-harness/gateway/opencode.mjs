// Offline OpenCode provider. Only the tool names supplied by OpenCode
// reach stdout (via the CLI's own JSON text event). No inference or fetch.
export function createProbe() {
    return { languageModel: modelId => ({
        specificationVersion: "v3",
        provider: "toolcenter",
        modelId,
        supportedUrls: {},
        async doStream({ tools }) {
            const names = tools.map(tool => tool.name).filter(name => name.startsWith("neverd_"));
            const stream = new ReadableStream({
                start(controller) {
                    controller.enqueue({ type: "text-start", id: "0" });
                    controller.enqueue({ type: "text-delta", id: "0", delta: JSON.stringify(names) });
                    controller.enqueue({ type: "text-end", id: "0" });
                    controller.enqueue({
                        type: "finish", finishReason: { unified: "stop" },
                        usage: { inputTokens: { total: 0 }, outputTokens: { total: 0 } }
                    });
                    controller.close();
                }
            });
            return { stream };
        }
    }) };
}
