// Gemini CLI Core exposes the same MCP discovery as the CLI, without
// initializing an interactive chat or a model.
import { readFileSync } from "node:fs";
import { pathToFileURL } from "node:url";

const { Config, McpClient } = await import(pathToFileURL(process.argv[2]));
const { mcpServers } = JSON.parse(readFileSync(process.argv[3], "utf8"));
const cwd = process.cwd();
const config = new Config({
    sessionId: "neverd", cwd, targetDir: cwd, debugMode: false,
    model: "local", trustedFolder: true, mcpServers
});
const client = new McpClient("neverd", mcpServers.neverd, config.getWorkspaceContext(),
                             config, false, "1.0.0");
await client.connect();
try {
    const tools = await client.discoverTools(config, config.getMessageBus());
    console.log(JSON.stringify({ neverd: tools.map(tool => tool.serverToolName) }));
} finally {
    await client.disconnect();
}
