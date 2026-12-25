# 100,000 questions put to another task one after another, each asked when
# the answer to the one before arrives. The question travels on a queue with
# a future for the answer.
import asyncio

ASKS = 100000


async def counter(inbox):
    count = 0
    while True:
        n, answer = await inbox.get()
        count += n
        answer.set_result(count)


async def main():
    loop = asyncio.get_running_loop()
    inbox = asyncio.Queue()
    server = asyncio.create_task(counter(inbox))
    for _ in range(ASKS):
        answer = loop.create_future()
        inbox.put_nowait((1, answer))
        await answer
    print("done")
    server.cancel()


asyncio.run(main())
