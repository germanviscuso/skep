# Eight counters, 40,000 messages apiece, each message a turn of its own:
# a queue for each counter, worked through in order.
from collections import deque


class Counter:
    def __init__(self):
        self.count = 0
        self.queue = deque()

    def tick(self):
        self.count += 1


counters = [Counter() for _ in range(8)]
for _ in range(40000):
    for c in counters:
        c.queue.append(c.tick)
for c in counters:
    while c.queue:
        c.queue.popleft()()
print(sum(c.count for c in counters))
