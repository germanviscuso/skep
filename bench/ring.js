// A token goes round a ring of 64 async functions until it has made 300,000
// hops. Each has an inbox and waits on it, as the tasks of ring.py do.
// A queue one async function waits on, as an actor on its mailbox.
class Inbox {
  constructor() { this.items = []; this.head = 0; this.waiting = null; }
  put(item) {
    if (this.waiting) {
      const wake = this.waiting;
      this.waiting = null;
      wake(item);
    } else this.items.push(item);
  }
  get() {
    if (this.head < this.items.length) return Promise.resolve(this.items[this.head++]);
    return new Promise((resolve) => { this.waiting = resolve; });
  }
}

const N = 64, HOPS = 300000;
async function node(inbox, next) {
  let count = 0;
  for (;;) {
    const k = await inbox.get();
    count += 1;
    if (k === 0) return console.log("done");
    next.put(k - 1);
  }
}
const inboxes = Array.from({ length: N }, () => new Inbox());
inboxes.forEach((inbox, i) => node(inbox, inboxes[(i + 1) % N]));
inboxes[0].put(HOPS);
