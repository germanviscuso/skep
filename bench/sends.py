class Counter:
    def __init__(self): self.count = 0
    def bump(self): self.count += 1
    def get(self): return self.count
class Child(Counter): pass
def run(c):
    for i in range(1000000):
        c.bump(); c.bump()
    return c.get()
print(run(Child()))
