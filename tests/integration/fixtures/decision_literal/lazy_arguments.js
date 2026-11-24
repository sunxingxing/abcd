import lazy { config } from 'config';

export async function check(item, receive) {
  if (item && item.entries && item.entries.length && item.entries.find(value => value) &&
      receive([config.first, config.second]) && receive([config.third])) {
    return true;
  }
  return false;
}
