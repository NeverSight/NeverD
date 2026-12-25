// Conversation visit history is local to the window. It never stores or
// restores message contents and never executes a historical request.
.pragma library

function empty() {
    return { entries: [], cursor: -1 }
}

function matches(entry, projectId, sessionId) {
    return !!entry && entry.projectId === projectId && entry.sessionId === sessionId
}

// Only a successful change of the active conversation is a visit. Selecting
// the current entry again must not discard the forward history.
function visit(state, projectId, sessionId, destination) {
    if (!projectId) return state
    if (destination >= 0 && matches(state.entries[destination], projectId, sessionId))
        return { entries: state.entries, cursor: destination }
    if (matches(state.entries[state.cursor], projectId, sessionId))
        return state
    const entries = state.entries.slice(0, state.cursor + 1)
    entries.push({ projectId: projectId, sessionId: sessionId })
    const recent = entries.slice(-100)
    return { entries: recent, cursor: recent.length - 1 }
}

function neighbor(state, step, projects) {
    if (step !== -1 && step !== 1) return -1
    for (let index = state.cursor + step; index >= 0 && index < state.entries.length; index += step) {
        const entry = state.entries[index]
        const project = projects.find(p => p.id === entry.projectId)
        if (project && project.sessions.some(s => s.id === entry.sessionId))
            return index
    }
    return -1
}
