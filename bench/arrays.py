def sieve(n):
    flags = [True] * (n + 1)
    count = 0
    for i in range(2, n + 1):
        if flags[i]:
            count += 1
            k = i + i
            while k <= n:
                flags[k] = False
                k += i
    return count
last = 0
for r in range(10):
    last = sieve(100000)
print(last)
