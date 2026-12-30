class Counter {
  constructor() { this.count = 0; }
  bump() { this.count += 1; }
  get() { return this.count; }
}
class Child extends Counter {}
function run(c) {
  for (let i = 0; i < 1000000; i++) {
    c.bump(); c.bump();
  }
  return c.get();
}
console.log(run(new Child()));
