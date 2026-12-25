# A token goes round a ring of 64 tasks until it has made 300,000 hops.
# Each task owns a queue and waits on it, which is how asyncio expresses
# one independent activity sending to another.
import asyncio

N, HOPS = 64, 300000


async def node(inbox, nxt, done):
    count = 0
    while True:
        k = await inbox.get()
        count += 1
        if k == 0:
            done.set_result(count)
            return
        nxt.put_nowait(k - 1)


async def main():
    queues = [asyncio.Queue() for _ in range(N)]
    done = asyncio.get_running_loop().create_future()
    tasks = [
        asyncio.create_task(node(queues[i], queues[(i + 1) % N], done))
        for i in range(N)
    ]
    queues[0].put_nowait(HOPS)
    await done
    print("done")
    for t in tasks:
        t.cancel()


asyncio.run(main())
