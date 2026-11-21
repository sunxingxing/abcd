import {probe} from "./dependency.mjs";

export function scan(items, visit) {
  for (const item of items) {
    try {
      visit(probe.read(item), item);
    } catch (error) {
      throw error;
    }
  }
}

export function nested(groups, visit) {
  try {
    for (const group of groups) {
      for (const item of group) {
        try {
          visit(probe.read(item), item);
        } catch (error) {
          throw error;
        }
      }
    }
  } catch (error) {
    return error;
  }
}

export function captured(items, visit) {
  for (const item of items) {
    let local = item;
    visit(() => local, probe.read(item));
  }
}
