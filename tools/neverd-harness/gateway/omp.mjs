// Use the MCP client shipped with the installed OMP package. Bun runs this
// with --no-install and an isolated PI_CODING_AGENT_DIR.
import { realpathSync } from "node:fs";
import { pathToFileURL } from "node:url";

const base = pathToFileURL(process.argv[2] + "/");
const { loadAllMCPConfigs } = await import(new URL("config.ts", base).href);
const { connectToServer, listTools, disconnectServer } = await import(new URL("client.ts", base).href);
const { configs, sources } = await loadAllMCPConfigs(process.cwd(), {
    enableProjectConfig: false, allowedServers: ["neverd"]
});
if (realpathSync(sources.neverd.path) !== realpathSync(process.argv[3]))
    throw new Error("Unexpected MCP configuration");

const session = await connectToServer("neverd", configs.neverd, { idleMs: 0 });
try {
    const tools = await listTools(session);
    console.log(JSON.stringify({ neverd: tools.map(tool => tool.name) }));
} finally {
    await disconnectServer(session);
}
