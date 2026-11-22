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
export function earlySuccess(input, options, skip) {
  for (const key in input) {
    if (!Object.prototype.hasOwnProperty.call(input, key)) continue;
    if (key === 'count' || key === 'space' || key === 'raw' || key === 'empty') return true;
    switch (key) {
      case 'text':
        if (options.text && !skip) return true;
        break;
      case 'cdata':
        if (options.cdata && !skip) return true;
        break;
      case 'instruction':
        if (options.instruction && !skip) return true;
        break;
    }
  }
  return false;
}
