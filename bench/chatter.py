# Eight pairs, each passing one message back and forth 20,000 times, a
# message being a turn taken from a queue.
from collections import deque

queue = deque()
done = 0


def ping(pair, n):
    global done
    if n == 0:
        done += 1
    else:
        queue.append((pair, n - 1))


for pair in range(8):
    queue.append((pair, 20000))
while queue:
    ping(*queue.popleft())
print(done)
