export class C {static before=mark("before",1);static {let x=mark("outer",{});C.a=x;{let x=mark("inner",{});C.b=x;}C.c=x;}static after=mark("after",2);}
