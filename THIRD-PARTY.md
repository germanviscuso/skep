# Licences of parts from elsewhere

Skep is under the MIT License (`LICENSE`), but for the parts listed here,
which keep the licence they came with.

| Part | From | Licence |
|---|---|---|
| `src/monocypher.c`, `src/monocypher.h` | [Monocypher](https://monocypher.org/) 4.0.2, Loup Vaillant, with what is not needed taken out | BSD-2-Clause or CC0-1.0, as you choose. The text is at the top of each file |
| `demos/benchmark/questions.skep` | 57 questions of [MMLU](https://github.com/hendrycks/test), Dan Hendrycks and others, picked by `demos/benchmark/sample.skep` and otherwise as they were published | MIT. The text is in `demos/benchmark/LICENSE-MMLU` |

Nothing else was copied or translated. The libraries that are written after
others' ideas (tests after SUnit, parsers after PetitParser, and so on) are
Skep's own code.

## What may come in

The rule is the one Pharo has: MIT, with parts under the Apache License 2.0.

- What is written for Skep comes in under the MIT License.
- What is ported from elsewhere may be under MIT, BSD, CC0 or the Apache
  License 2.0, and keeps that licence. Its file says at the top where it is
  from, whose it is and what was changed, and it gets a line in the table
  above. With the first part under the Apache License, its text comes into
  the repository too, and the notices that part has.
- Nothing under the GPL or another licence that would reach the rest.
