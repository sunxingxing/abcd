export class C extends Base {static before=mark("before",1);static {let v=mark("local",{});C.left=v;C.right=v;}static after=mark("after",2);}
