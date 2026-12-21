.pragma library

// A location always refers to the original file, never a visual wrap row.
function parse(value, count, length, document) {
    const match = /^(\d+)(?:-(\d+)|:(\d+))?$/.exec(String(value).trim())
    if (!match) return null
    const first = Number(match[1]), last = Number(match[2] || match[1])
    const column = Number(match[3] || 1)
    // Bound both coordinates before QML converts them to signed integers.
    if (first < 1 || first > last || last > count || column < 1 || column > length + 1) return null
    const start = document.sourcePosition(first, column)
    return start < 0 ? null : {first, last, start, hasColumn: !!match[3]}
}
