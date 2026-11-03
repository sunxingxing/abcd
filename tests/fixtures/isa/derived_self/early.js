// A static field that constructs its own derived class at initialization.
class Base { constructor(...args) { this.args = args; } }
export class Early extends Base { static inst = new Early(1); static get() { return Early.inst; } }
