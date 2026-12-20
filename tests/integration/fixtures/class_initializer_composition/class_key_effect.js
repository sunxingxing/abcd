export function create(key, base) { return {[key]: class extends base {}}; }
