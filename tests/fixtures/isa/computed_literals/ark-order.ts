export function direct(box, rhs) { return { [box.key]: rhs.value }; }
export function call(target, box, rhs) { return target.receive(box.first, { [box.key]: rhs.value }); }
export function caught(box, rhs) { try { return { [box.key]: rhs.value }; } catch (error) { return error; } }
export function repeated(box, rhs) { return { [box.first]: rhs.first, [box.second]: rhs.second }; }
