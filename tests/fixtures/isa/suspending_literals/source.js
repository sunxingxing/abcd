export async function build(read, log) {
  try {
    return [{key: 'a', value: await read('a')}, {key: 'b', value: await read('b')}];
  } catch (error) {
    log.push(error.message);
    return 'caught';
  }
}
export async function scalar(read) {
  return {value: await read('scalar')};
}
