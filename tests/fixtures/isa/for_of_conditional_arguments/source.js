export function selected(receiver, items, flag, context) {
  for (const group of items) {
    for (const item of group) {
      receiver.observe(item.tag, context, flag ? item.yes : item.no);
    }
  }
}

export function guarded(receiver, items, flag, context) {
  for (const group of items) {
    for (const item of group) {
      receiver.observe(item.tag, context, flag && item.value > 0 ? item.value : 0);
    }
  }
}

export function caught(receiver, items, flag, context) {
  try {
    for (const group of items) {
      for (const item of group) {
        receiver.observe(item.tag, context, flag ? true : false);
      }
    }
  } catch (error) {
    return error;
  }
}
