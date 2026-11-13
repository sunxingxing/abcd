export function direct(o, C) {
  return o.m({tag:'tag',params:new C([['state',o.flag?'1':'0']])});
}
export function normal(o, C) {
  return o.get()?.m({tag:'tag',params:new C([['state',o.flag?'1':'0']])});
}
export function siblings(o, C) {
  return o.m({first:new C([['first',o.flag?'1':'0']]),second:new C([['second',o.flag?'yes':'no']])});
}
export function wrapped(o, C) {
  return o.m({params:C({value:o.flag?'1':'0'})});
}
