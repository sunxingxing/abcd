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

export function assignNamed(output, options, input, prefix) {
  for (const key in input) {
    const value = input[key];
    output.push(prefix + ('format' in options ? options.format(value, key, input, output) : value) + '!');
  }
}

export function assignComputed(output, options, input, prefix, method) {
  try {
    for (const key in input) {
      const value = input[key];
      output[method](prefix + ('format' in options ? options.format(value, key, input, output) : value) + '!');
    }
  } catch (error) { return error; }
}

export function lastOrMatch(input, initial, alternate) {
  let result = initial;
  for (const key in input) {
    if (input[key]) { result = alternate(key); break; }
    result = key;
  }
  return result;
}

export function lastOrFirst(input, initial, alternate, stop) {
  let result = initial;
  for (const key in input) {
    if (input[key]) { result = alternate(key); break; }
    result = key;
    if (stop(key)) break;
  }
  return result;
}

export function continueWithCarriedValue(groups, rounds, ready, select, visit) {
  let last = 0;
  let i = 0;
  outer: while (i < groups.length) {
    const group = groups[i];
    i++;
    for (const value of group) {
      if (select(value)) {
        last = value;
        continue outer;
      }
    }
    visit(last);
    if (last === rounds) break;
  }
  return last;
}

export function continueWithParallelCopies(values, limit, ready, select, visit) {
  let last = 0;
  let other = 1;
  outer: while (ready(last)) {
    for (const value of values) {
      if (select(value)) {
        const previous = last;
        last = other;
        other = previous + value;
        continue outer;
      }
    }
    visit(last);
    if (last === limit) break;
  }
  return [last, other];
}

export function continueWithSharedDestination(values, limit, ready, select, visit) {
  let last = 0;
  outer: while (ready(last)) {
    while (ready(1)) {
      for (const value of values) {
        const decision = select(value);
        if (decision === 1) { last = value; continue outer; }
        if (decision === 2) { last = 6; continue outer; }
        if (decision === 3) { last = limit; continue outer; }
      }
      break;
    }
    if (last === limit) break;
  }
  return last;
}
