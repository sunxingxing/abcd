export class Scene {
  render(owner) {
    outer: {
      if (owner.check(owner.list[0]?.name) && !owner.view) {
        owner.add(owner.list[0].name);
        if (owner.flag) break outer;
      } else if (!owner.visible) {
        break outer;
      }
      owner.refresh(owner.view);
    }
    return owner.view;
  }

  withNeighbors(owner) {
    outer: {
      if (owner.check(owner.prefix, owner.list[0]?.name, owner.list[1]?.name, owner.suffix) && !owner.view) {
        owner.add(owner.list[0].name);
        if (owner.flag) break outer;
      } else if (!owner.visible) {
        break outer;
      }
      owner.refresh(owner.view);
    }
    return owner.view;
  }
}
