// Runs only in a disposable VS Code extension test host. The workbench
// command is version-dependent: never start all servers or prompt for trust.
const vscode = require("vscode");
const fs = require("node:fs");
const path = require("node:path");

async function discover() {
    const start = "workbench.mcp.startServer";
    const server = "mcp.config.usrlocal.neverd";
    if (!(await vscode.commands.getCommands(true)).includes(start))
        throw new Error("MCP start command unavailable");

    // Discovery of User/mcp.json and publication to the extension host are
    // asynchronous. An empty registry during startup is not proof of absence.
    for (let attempt = 0; attempt < 20; ++attempt) {
        await vscode.commands.executeCommand(start, server, {
            waitForLiveTools: true, promptType: "never"
        });
        await new Promise(resolve => setTimeout(resolve, 250));
        const names = [];
        for (const tool of vscode.lm.tools) {
            // VS Code uses either the configured label or the first 13
            // characters of serverInfo.name. Preserve the entire tool suffix.
            if (!tool.tags.includes("mcp")) continue;
            const match = /^mcp_(?:neverd-harnes|neverd)_(.+)$/.exec(tool.name);
            if (match) names.push(match[1]);
        }
        if (!names.length) continue;
        await vscode.commands.executeCommand("workbench.mcp.stopServer", server);
        return names;
    }
    throw new Error("No gateway tools published");
}

exports.run = async function () {
    // The host may keep running even if the runner throws. Publish failure
    // explicitly rather than leaving Tool Center waiting for its deadline.
    const names = await discover().catch(() => null);
    const result = path.join(__dirname, "result.json");
    fs.writeFileSync(result + ".tmp", JSON.stringify(names), { flag: "wx" });
    fs.renameSync(result + ".tmp", result);
};
