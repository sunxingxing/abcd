export function type(o,flag,x,y){const t=typeof flag;let v=0;try{v=o.q;return o.m(v+(t?x:y))}catch(e){return [v,e]}}
export function strict(o,flag,x,y){const t=flag===1;let v=0;try{v=o.q;return o.m(v+(t?x:y))}catch(e){return [v,e]}}
export function nested(o,flag,x,y){const t=flag===1;let v=0;try{v=o.q;return o.m(v+(t?x():y()))}catch(e){return [v,e]}}
export function retained(o,flag,x,y){const t=typeof flag;let v=0;try{v=o.q;return o.m(v+(t?x:y))}catch(e){return [v,e,t]}}
