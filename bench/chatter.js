// Eight pairs, each passing one message back and forth 20,000 times, a
// message being a turn taken from a queue.
const queue = [];
let head = 0;
let done = 0;
function ping(pair, n) {
  if (n === 0) done += 1;
  else queue.push([pair, n - 1]);
}
for (let pair = 0; pair < 8; pair++) queue.push([pair, 20000]);
while (head < queue.length) {
  const [pair, n] = queue[head];
  head += 1;
  ping(pair, n);
}
console.log(done);
