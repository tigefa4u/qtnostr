.pragma library

// Theme token numbers, matching omarchy-task-manager's Theme.js so shell.toml
// sizes and control alphas clamp the same way in every Omarchy app.
function number(tokens, key, fallback, low, high) {
    var raw = tokens[key];
    var value = Number(raw);
    if (raw === undefined || raw === null || raw === "" || !isFinite(value))
        value = fallback;
    return Math.max(low, Math.min(high, value));
}
