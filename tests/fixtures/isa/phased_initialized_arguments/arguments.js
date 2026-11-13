export function factory(o, x, y) {
  const a = x;
  const b = y;
  return async function(flag = false) {
    const result = {};
    try {
      const value = await o.m(flag ? a : b);
      if (value) result.value = value;
      return result;
    } catch (error) { return {error}; }
  };
}
export function mutable(o, x, y, install) {
  let a = x;
  let b = y;
  install(function(left, right) { a = left; b = right; });
  return function(flag) {
    try { return {value: o.m(flag ? a : b)}; }
    catch (error) { return {error, a, b}; }
  };
}
export function retained(o, x, y, install) {
  let saved = x;
  install(function(value) { saved = value; });
  return function(flag) {
    try {
      const early = flag ?? saved;
      return {value: o.m(y ?? '', early)};
    } catch (error) { return {error, saved}; }
  };
}
export function pureRetained(o) {
  return function(flag) {
    try {
      const early = flag ? 1 : 2;
      return {value: o.m(flag ? 3 : 4, early)};
    } catch (error) { return {error}; }
  };
}
export function update(items, Item, add) {
  try {
    for (let i=0;i<items.length;++i) {
      const data=items[i];
      if (data && data.kn != null) {
        const key=data.kn;
        if (key !== 'a') {
          const item=new Item();
          const value=data.v || '';
          const fixed=!value ? '${'+key+'}' : value;
          const type=data.ty || Item.TYPE_FAR;
          item.setKname(key);
          item.setKvalue(fixed);
          item.setType(type);
          add(item);
        }
      }
    }
  } catch(error) { return error; }
}
