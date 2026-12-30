// The same work eight times over, gathered. JavaScript does it in turn.
function fib(n) {
  return n < 2 ? n : fib(n - 1) + fib(n - 2);
}
let sum = 0;
for (let i = 0; i < 8; i++) sum += fib(25);
console.log(sum);
