export function literalNumber(visit, items) {
  for (const key of items) {
    if (key === 'b') {
      return 1;
    }
    visit(key);
  }
  return 3;
}

export function literalBoolean(visit, items) {
  for (const key of items) {
    if (key === 'b') {
      return true;
    }
    visit(key);
  }
  return false;
}

export function literalString(visit, items) {
  for (const key of items) {
    if (key === 'b') {
      return 'found';
    }
  }
  return null;
}

export function breakInCatch(visit, items) {
  for (const key of items) {
    try {
      visit(key);
    } catch (error) {
      break;
    }
  }
  return 1;
}

export function returnCaught(visit, items) {
  for (const key of items) {
    try {
      visit(key);
    } catch (error) {
      return error;
    }
  }
  return 2;
}

export function returnLiteralInCatch(visit, items) {
  for (const key of items) {
    try {
      visit(key);
    } catch (error) {
      return 1;
    }
    visit('after');
  }
  return 3;
}

export function conditionalInCatch(visit, items) {
  for (const key of items) {
    try {
      visit(key);
    } catch (error) {
      if (error.message === 'stop') {
        return error;
      }
      visit('handled');
    }
    visit('next');
  }
}
