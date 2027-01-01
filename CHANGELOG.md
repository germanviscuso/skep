# Changelog

What changed in each version, and what to change in programs because of it.
[`docs/RELEASES.md`](docs/RELEASES.md) says how versions are numbered.

## 1.0.0-alpha.1 (2 January 2027)

The first version with a number of this kind. Skep called itself 0.3 before.

**What it has**

- The language, its compiler written in itself, and a debugger that resumes
- Vats, promises, supervisors, limits, forks and transactions, on one thread or several
- Images, and journals for recovery and replay
- Methods written and repaired by a model; agents with tools, typed answers, code as
  action, memory, budgets and crews; MCP as a server and as a client
- Isolation between vats, and packages that run in a vat of their own
- Encrypted links between environments
- The editor in the browser, and front ends for programs in it
- Archives to download for macOS and Linux, on arm64 and x86_64

**What to change in programs written before it**

- A slot can no longer be read or set from another vat. Write a method for it:
  `_gold := 100. gold = ( ^ _gold ).`
- A built-in message is refused from another vat unless it was opened. Agents open `ask:`
  and `ask:as:`.
- `environment vats`, at the top level, in place of `traits environment vats`.
- `environment save:` and `environment exit:` in place of `image save:` and `image leave:`.
