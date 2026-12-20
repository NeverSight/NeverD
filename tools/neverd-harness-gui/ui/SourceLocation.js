.pragma library

// A location always refers to the original file, never a visual wrap row.
function parse(value, count) {
    const match = /^(\d+)(?:-(\d+))?$/.exec(String(value).trim())
    if (!match) return null
    const first = Number(match[1]), last = Number(match[2] || match[1])
    return first > 0 && first <= last && last <= count ? {first, last} : null
}
