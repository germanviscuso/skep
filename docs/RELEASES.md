# Releases

Skep is in **alpha**. The current version is **1.0.0-alpha.1**. This document says how
versions are numbered, what each stage promises, and what has to be true before the next
stage begins.

`skep --version` and `environment version` answer the version. What changed in each is in
[`CHANGELOG.md`](../CHANGELOG.md).

## Version numbers

Skep follows [Semantic Versioning 2.0.0](https://semver.org). The number being worked
towards is 1.0.0, and what comes before it is numbered as its pre-releases:

```
1.0.0-alpha.1 < 1.0.0-alpha.2 < ... < 1.0.0-beta.1 < ... < 1.0.0-rc.1 < ... < 1.0.0
```

| Stage | Form | May change | Promise |
|---|---|---|---|
| **Alpha** (now) | `1.0.0-alpha.N` | Anything, the syntax included. Each change that breaks a program is in the changelog, with what to write instead | Every release passes the whole suite. Source is the durable form |
| **Beta** | `1.0.0-beta.N` | Libraries and tools grow. The language and its built-in messages change only to correct a mistake, and the old form works for one more beta | An environment saved by one beta opens in the next |
| **Release candidate** | `1.0.0-rc.N` | Corrections only | What is released as 1.0.0, unless something is found |
| **Stable** | `MAJOR.MINOR.PATCH` | By Semantic Versioning: PATCH corrects, MINOR adds, MAJOR may break | Programs, packages and environments of 1.x work in every later 1.x |

What the promises cover, from beta on: the syntax; the messages that
[`LANGUAGE.md`](LANGUAGE.md) documents; the manifest of a package; the command line; the
embedding API, `src/skep.h`; the format of images and journals; and what is said over a
link. Anything else, `_names` and primitives included, is internal.

A package has a version of its own, and states what it needs of others (`LANGUAGE.md`,
section 20).

## From alpha to beta

Beta begins when a person can keep an environment and a code base in Skep, and neither is lost
to an upgrade. In order of weight:

**Required**

- [ ] **1. Environments survive an upgrade.** An image can be opened only by the build that
      saved it. In a language whose programs are living environments, this is the gap that
      matters most: every new version strands what was built in the last. An image has to
      carry what is the program's own apart from what is built in, and be joined to the
      built-in objects of the new version, with a step for objects whose shape changed.
      (Roadmap 20.)
- [ ] **2. The language is settled.** What would break programs if it came later comes now:
      resend (16), objects that cross between vats as copies, and guards on what a method
      takes and answers (18), radix literals (17). Then each open decision of `SPEC.md`,
      section 10, is closed, names and notation first.
- [ ] **3. Time.** Timers, and a limit on how long a promise is waited for. An agent that
      waits for a model, a tool or another machine has to be able to give up, try again, or
      do something every hour. (Roadmap 4.)
- [ ] **4. Isolation holds against exhaustion.** Limits on how many vats a package may have
      and how many messages may wait for a vat, in addition to those on fuel and memory.

**Also**

- [ ] The suite runs by itself on every push, on Linux and on macOS, sanitizers included
      (`.github/workflows/test.yml`), and has been green for a month.
- [ ] Every version can be downloaded, built for both systems (below).
- [ ] Three programs by others than the author, and what they ran into.

## From beta to 1.0

- [ ] An independent review of the isolation between vats and of the encryption of links,
      with its findings resolved.
- [ ] Everything that reads bytes from outside is fuzzed: values from a link, images,
      journals, parts of methods.
- [ ] An environment that was begun in the first beta has been carried through every release
      since, in daily use, for three months.
- [ ] Built and measured on an edge board of the Linux class.
- [ ] Two betas in a row with no change that breaks a program.

Then a release candidate. If nothing that has to be corrected turns up in four weeks, it is
1.0.0.

Not conditions, and welcome at any stage: a compiled tier, types, Windows, WebAssembly, and
Skep making its own substrate on systems that have none.
[`ROADMAP.md`](../ROADMAP.md) has all that is planned.

## Making a release

1. `make test`, `make san` and `make tsan` pass.
2. The version is raised in one place, `version` in `kernel/environment.skep`. The tests name
   every expected output and example that shows the old one.
3. `CHANGELOG.md` has the version, its date, and what to change in programs.
4. That commit, on `main`, is tagged `v` and the version, and the tag is pushed:

   ```
   git tag -a v1.0.0-alpha.1 -m "Skep 1.0.0-alpha.1" && git push origin v1.0.0-alpha.1
   ```

GitHub does the rest (`.github/workflows/release.yml`). On each of four systems it builds the
program, runs the suite, and packs it with `make dist TAG=...`, which refuses a tag that is
not the program's own version. If all four succeed it publishes a release with the archives,
their SHA-256 sums, and that version's part of the changelog. A version with a dash in it is
marked as a pre-release.

| Archive | Built on |
|---|---|
| `skep-VERSION-macos-arm64.tgz` | macOS 15, for 13 and later |
| `skep-VERSION-macos-x86_64.tgz` | macOS 15 on Intel, for 13 and later |
| `skep-VERSION-linux-x86_64.tgz` | Ubuntu 22.04 (glibc 2.35) |
| `skep-VERSION-linux-arm64.tgz` | Ubuntu 22.04 (glibc 2.35) |

`make dist` makes the archive for the machine it is run on, in `build/dist`. The workflow can
also be started by hand, under *Actions* on GitHub: it then does everything but publish.
