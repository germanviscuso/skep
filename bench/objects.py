class P:
    __slots__ = ("x", "y")
    def __init__(self, x, y): self.x = x; self.y = y
    def sum(self): return self.x + self.y
def run():
    total = 0
    for i in range(1, 600001):
        o = P(i, 1)
        total += o.sum()
    return total
print(run())
