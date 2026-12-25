from functools import reduce
def run():
    data = list(range(1, 1001))
    total = 0
    for r in range(300):
        total += reduce(lambda a, x: a + x, list(map(lambda x: x * 2, data)), 0)
    return total
print(run())
