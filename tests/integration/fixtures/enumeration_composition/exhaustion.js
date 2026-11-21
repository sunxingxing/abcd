export function nested(groups, visit) {
  while (groups.length) {
    const group = groups.shift();
    if (!group) continue;
    for (const key in group) {
      if (visit(key) === 'break') break;
    }
  }
}

export function nestedEnumeration(groups, visit) {
  for (const index in groups) {
    const group = groups[index];
    if (!group) continue;
    for (const key in group) {
      if (visit(key) !== 'skip') visit('kept:' + key);
    }
  }
}

export function tail(groups, visit) {
  for (let i = 0; i < groups.length; i++) {
    const group = groups[i];
    if (!group) continue;
    for (const key in group) {
      if (visit(key) === 'break') break;
    }
    visit('tail:' + i);
  }
}

export function iterator(groups, visit) {
  while (groups.length) {
    const group = groups.shift();
    if (!group) continue;
    for (const key of group) {
      if (visit(key) === 'skip') continue;
    }
  }
}
