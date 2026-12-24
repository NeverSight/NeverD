.pragma library

// Both the switcher and the prompt editor use the sidebar's numbers.
// A qualifier is only for display, never part of a stored title or ID.
function title(session, count) {
    return session.title || (qsTranslate("ProjectSidebar", "New conversation")
                             + (count > 1 ? " " + session.number : ""))
}

function choices(sessions) {
    const byTitle = new Map()
    return sessions.map(session => {
        const label = title(session, sessions.length)
        const entry = {session: session, title: label, qualifier: ""}
        const first = byTitle.get(label)
        if (first) {
            first.qualifier = "  ·  #" + first.session.number
            entry.qualifier = "  ·  #" + session.number
        } else byTitle.set(label, entry)
        return entry
    })
}
