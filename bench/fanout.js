// Eight counters, 40,000 messages apiece, each message a turn of its own:
// a queue for each counter, worked through in order.
class Counter {
  constructor() { this.count = 0; this.queue = []; }
  tick() { this.count += 1; }
}
const counters = Array.from({ length: 8 }, () => new Counter());
for (let i = 0; i < 40000; i++) {
  for (const c of counters) c.queue.push(() => c.tick());
}
for (const c of counters) {
  for (const turn of c.queue) turn();
}
console.log(counters.reduce((a, c) => a + c.count, 0));
