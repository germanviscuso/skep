# The same work eight times over, gathered. Python does it in turn.
def fib(n):
    return n if n < 2 else fib(n - 1) + fib(n - 2)

print(sum(fib(25) for _ in range(8)))
