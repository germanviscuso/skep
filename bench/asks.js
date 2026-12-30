// 100,000 questions put to another async function one after another, each
// asked when the answer to the one before arrives. The question travels
// with the means to answer it, a promise's resolve.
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

const ASKS = 100000;
async function counter(inbox) {
  let count = 0;
  for (;;) {
    const [n, answer] = await inbox.get();
    count += n;
    answer(count);
  }
}
async function main() {
  const inbox = new Inbox();
  counter(inbox);
  for (let i = 0; i < ASKS; i++) {
    await new Promise((resolve) => inbox.put([1, resolve]));
  }
  console.log("done");
}
main();
