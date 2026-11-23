import lazy { util } from './module.mjs';

export function make(visitor, value) {
  async function run(source) {
    try {
      const input = await source.get();
      return util.check(input?.pick(config.flag), 'tag');
    } catch (error) {
      return error;
    }
  }
  visitor(run);
  let config = value;
  return run;
}

export function makeSync(visitor, value) {
  function run(source) {
    try {
      const input = source.get();
      return input?.pick(config.flag, 'tag') || '';
    } catch (error) {
      return error;
    }
  }
  visitor(run);
  let config = value;
  return run;
}
