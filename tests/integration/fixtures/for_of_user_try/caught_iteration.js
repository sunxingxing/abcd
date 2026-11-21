export function swallow(items, visit) {
  for (const value of items) {
    try { visit(value); } catch (error) {}
  }
  return 17;
}

export function branchCatch(items, visit, stop) {
  for (const value of items) {
    try { visit(value); } catch (error) {
      if (stop) continue;
    }
  }
  return 17;
}

export function captured(items, visit) {
  return () => {
    for (const value of items) {
      try { visit(value); } catch (error) {}
    }
    return 17;
  };
}

export function mixed(items, visit) {
  for (const value of items) {
    try { visit(value); } catch (error) {}
  }
  for (const value of items) visit(value);
  return 17;
}

export function rethrow(items, visit) {
  for (const value of items) {
    try { visit(value); } catch (error) { throw error; }
  }
  return 17;
}
