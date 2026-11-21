export function switchJoin(mode, key, event) {
  if (mode) {
    switch (key) {
      case 'a': event('a'); break;
      case 'b': event('b');
      case 'c': event('c'); break;
      default: event('default');
    }
  } else if (event('branch')) {
    event('else');
  }
  return event('tail');
}

export function morePredecessors(mode, key, event) {
  if (mode) {
    switch (key) {
      case 'a': event('a'); break;
      case 'b': event('b');
      case 'c': event('c'); break;
      default: event('default');
    }
  } else if (key === 'other') {
    event('other');
  } else if (event('branch')) {
    event('else');
  }
  return event('tail');
}

export function joinValues(mode, key, event) {
  let result;
  if (mode) {
    switch (key) {
      case 'a': result = event('a'); break;
      case 'b': result = event('b');
      case 'c': result = event('c'); break;
      default: result = event('default');
    }
  } else if (event('branch')) {
    result = event('else');
  } else {
    result = event('other');
  }
  return event('tail', result);
}

export function nestedIf(mode, key, event) {
  if (mode === 0) {
    if (key === 'a') event('a');
    else event('zero');
  } else if (mode === 1) {
    event('one');
  } else if (mode === 2) {
    event('two');
  } else {
    event('other');
  }
  return event('tail');
}

export function guardedCases(mode, key, event) {
  if (mode) {
    switch (true) {
      case key === 'a': event('a'); break;
      case key === 'b': event('b');
      case key === 'c': event('c'); break;
      default: event('default');
    }
  } else if (event('branch')) {
    event('else');
  }
  return event('tail');
}

export function countedSwitch(mode, key, event) {
  for (let i = 0; i < 3; ++i) {
    if (mode === i) {
      switch (key) {
        case 'a': event('a'); break;
        case 'b': event('b');
        case 'c': event('c'); break;
        default: event('default');
      }
    } else if (event('branch', i)) {
      event('else', i);
    }
    event('iteration', i);
  }
  return event('tail');
}

export function loopTransfers(mode, key, event) {
  for (let i = 0; i < mode; ++i) {
    if (key === 'a' && i === 0) { event('skip'); continue; }
    if (key === 'b' && i === 1) { event('stop'); break; }
    if (i === 1) event('one');
    else if (i === 2) event('two');
    else event('other');
    event('iteration', i);
  }
  return event('tail');
}

export function abruptPaths(mode, key, event) {
  if (mode === 1) {
    switch (key) {
      case 'leave': return event('leave');
      case 'raise': throw event('raise');
      case 'a': event('a'); break;
      case 'b': event('b');
      case 'c': event('c'); break;
      default: event('default');
    }
  } else if (mode === 2) {
    event('two');
  } else {
    event('other');
  }
  return event('tail');
}

export function lazyCases(mode, key, event) {
  if (mode) {
    switch (key) {
      case event('test-a', 'a'): event('a'); break;
      default: event('default');
      case event('test-b', 'b'): event('b');
      case event('test-c', 'c'): event('c'); break;
    }
  } else if (event('branch')) {
    event('else');
  }
  return event('tail');
}

export function finallyJoin(mode, key, event) {
  try {
    if (mode === 0) return event('leave');
    if (mode === 1) event('a');
    else if (mode === 2) event('b');
    else event('other', key);
  } finally {
    event('finally');
  }
  return event('tail');
}

export function finallyOverrides(mode, key, event) {
  try {
    if (mode === 0) return event('leave');
    if (mode === 1) throw event('raise');
    event('other');
  } finally {
    event('finally');
    if (key === 'a') return event('override');
  }
  return event('tail');
}

export async function awaitJoin(mode, key, event) {
  let result;
  if (mode === 0) {
    result = await event('a');
  } else if (mode === 1) {
    result = await event('b');
  } else {
    result = await event('other', key);
  }
  return await event('tail', result);
}

export function closureSwitch(mode, key, event) {
  return () => {
    if (mode) {
      switch (key) {
        case 'a': event('a'); break;
        case 'b': event('b');
        case 'c': event('c'); break;
        default: event('default');
      }
    } else if (event('branch')) {
      event('else');
    }
    return event('tail');
  };
}

export function directCaseExit(mode, key, event) {
  if (!mode) { event('off'); return; }
  switch (key) {
    case 'a': event('a');
    case 'b': if (event('skip')) break; event('b'); break;
    case 'c': break;
    case 'e': break;
    case 'd': event('d'); break;
    default: event('default');
  }
  return event('tail');
}

export function caseExitValues(mode, key, event) {
  if (!mode) { event('off'); return; }
  let value = event('seed');
  switch (key) {
    case 'a': event('a');
    case 'b': if (event('skip')) break; value = event('b'); break;
    case 'c': break;
    case 'd': value = event('d'); break;
    default: event('default');
  }
  return event('tail', value);
}

export function loopCaseExit(mode, key, event) {
  for (let i = 0; i < mode; ++i) {
    switch (key) {
      case 'a': event('a', i);
      case 'b': if (event('skip', i)) break; event('b', i); break;
      case 'c': break;
      case 'd': event('d', i);
    }
    event('tail', i);
  }
}

export function makeArrow(probe, seed) {
  let value = seed;
  const retained = label => probe.read(label, value);
  return delta => {
    if (delta < 0) value = probe.left(value, delta);
    else if (delta === 0) value = probe.middle(value, delta);
    else value = probe.right(value, delta);
    probe.tail(value);
    return retained;
  };
}
export function makeFunction(probe, seed) {
  let value = seed;
  return function update(delta) {
    if (delta < 0) value = probe.left(value, delta);
    else if (delta === 0) value = probe.middle(value, delta);
    else value = probe.right(value, delta);
    probe.tail(value);
    return function retained(label) { return probe.read(label, value); };
  };
}
