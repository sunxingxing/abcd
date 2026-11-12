export function direct(o,x) { try {return o.m("p"+(x.a?.b||"")+"");} catch(e) {return o.caught(e);} }
export function prefix(o,x) { try {return o.m("p"+(x.a?.b||""));} catch(e) {return o.caught(e);} }
export function suffix(o,x) { try {return o.m((x.a?.b||"")+"");} catch(e) {return o.caught(e);} }
export function nullish(o,x) { try {return o.m("p"+(x.a?.b??"")+"");} catch(e) {return o.caught(e);} }
export function chain(o,x) { try {return o.m("p"+((x.a?.b||x.next())&&x.last())+"");} catch(e) {return o.caught(e);} }
export function earlier(o,x) { const a=x.a?.b; try {return o.m(a,"p"+(a||"")+"");} catch(e) {return o.caught(e);} }
