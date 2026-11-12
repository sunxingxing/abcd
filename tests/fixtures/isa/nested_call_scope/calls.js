export function direct(o,x) { try { return o.m(x.info(),x.a?.b?.c(),x); } catch(e) { return o.caught(e); } }
export class C {
  direct(o) { try { return o.m(this.info(),this.a?.b?.c(),this); } catch(e) { return o.caught(e); } }
  closure(o) { return () => { try { return o.m(this.info(),this.a?.b?.c(),this); } catch(e) { return o.caught(e); } }; }
}
export function later(o,x) { try { return o.m(x.info(),x.a?.b?.c(),x.after()); } catch(e) { return o.caught(e); } }
export function earlier(o,x) { const a=x.a; try { return o.m(a,a?.b?.c(),x); } catch(e) { return o.caught(e); } }
