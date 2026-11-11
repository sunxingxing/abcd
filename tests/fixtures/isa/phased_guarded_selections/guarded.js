export function holder() {
  let ev = null;
  return {
    on(L) {
      try {
        return L.e("T", ev?.n);
      } catch (e) {
        return "caught " + e.constructor.name;
      }
    },
    async later(L) {
      await 0;
      return L.e(ev?.n);
    },
    set(v) {
      ev = v;
    },
  };
}

export function tagged(L) {
  const TAG = "T";
  return {
    on(ev) {
      try {
        return L.error(TAG, "x" + ev?.n);
      } catch (e) {
        return "caught " + e.constructor.name;
      }
    },
  };
}

export function direct(L) {
  const TAG = "T";
  return {
    on(ev) {
      try {
        return L.error(TAG, ev?.n);
      } catch (e) {
        return "caught " + e.constructor.name;
      }
    },
    async later(ev) {
      await 0;
      return L.error(TAG, ev?.n);
    },
  };
}
