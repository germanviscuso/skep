# Demos

Complete programs that combine the mechanisms of Skep. For one mechanism at a time, see
[docs/TOUR.md](../docs/TOUR.md).

## A benchmark, run by agents and watched in the editor

A crew of five agents evaluates a model of your choice on ten questions of MMLU. It
exercises concurrent model calls from isolated vats, a spending limit, live
inspection of a running system, a package that is handed the authority it asks for, and a
front end that is described as data. It needs `curl`, and a key for [OpenRouter](https://openrouter.ai) in
an environment variable:

```sh
make
OPENROUTER_API_KEY=sk-or-... build/skep demos/benchmark/start.skep
```

Your browser opens the editor, with the benchmark at the top of the page:

1. **Connect.** The address of the server and the *name* of the variable are
   written there already. What is left to spend with the key is shown, if the
   server says.
2. **Choose a model.** Write part of a name and press Enter, or list the cheapest
   first. What a run is going to cost, about, is said before you start.
3. **Start.** Five agents work concurrently, each in its own vat, listed on the left. The
   table shows what each is asked, and *Stop* ends the run. So does the budget, five
   cents unless you set another.
4. **The result**: how many were right, and what that says and does not say with so
   few questions; the same for each kind of subject; and each question that was
   answered wrong. Run another model and the two are side by side.
5. **Shut down**, at the top right, ends the environment, or saves it first:
   the results are in it when it is loaded again.

*On its own*, in the corner of the benchmark, opens it without the rest of the editor. In
the editor, the running benchmark can be inspected and modified: click `the benchmark` on
the left. It is a package, so a method changed there can be saved into its file.

Without a browser, with the name of a model, and how many questions if not ten:

```sh
OPENROUTER_API_KEY=sk-or-... build/skep demos/benchmark/start.skep openai/gpt-5-mini 57
```

Any endpoint with an OpenAI-compatible chat route works, a local one too:

```sh
build/skep demos/benchmark/start.skep --at http://localhost:11434/v1 --key ''
```

**What it costs.** Ten questions are about 1,300 tokens to read, and a letter each
to answer: with most small models a small part of a cent. All 57 are about 8,000.
A model that cannot leave out thinking writes more, a few hundred tokens for a
question, and what it writes is paid for: the page says so before you start.

**The key** never enters the environment, which has only the name of the variable: the
shell that runs `curl` substitutes the value. So it is in no image, no journal and no
page, and out of reach of any code or model.

**What the number means.** Ten questions show that it works, and say little of a
model: seven right means anything from four to nine. There are 57 here, of the
14,042 of MMLU, one of each subject, picked by a rule and not by anybody
([sample.skep](benchmark/sample.skep)). They are asked without the five examples
its authors put before each. So compare models with each other here, and not with
the numbers that are published. Some questions of MMLU are marked with a wrong
answer, and a few cannot be answered at all: they are left as they are.

### Structure

| | |
|---|---|
| [`start.skep`](benchmark/start.skep) | loads the package, starts the benchmark in a vat, and shows it in the editor or at the terminal |
| [`bench.skep`](benchmark/bench.skep) | the benchmark, an object that says what there is to see of it (`viewOn:`), and its run |
| [`provider.skep`](benchmark/provider.skep) | the server: which models there are, what they cost, what is left to spend |
| [`questions.skep`](benchmark/questions.skep) | the questions |
| [`package.skep`](benchmark/package.skep) | what it is called and what it asks for: a clock and the web, and nothing else |

An agent is a few lines: `solver:` in `bench.skep` makes an object with a model and a
description, and a crew (`traits crew`) copies it into a vat for each worker. There is no
HTML and no JavaScript: a view is data, which the editor renders
([docs/LANGUAGE.md](../docs/LANGUAGE.md), section 19, "Front ends").

The questions are from MMLU (Hendrycks and others, *Measuring Massive Multitask
Language Understanding*, ICLR 2021), under the MIT License:
[LICENSE-MMLU](benchmark/LICENSE-MMLU).
