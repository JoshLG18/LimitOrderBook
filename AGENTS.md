# Instructions for coding agents

`docs/SPEC.md` is the source of truth for the mini exchange. Read the sections for the part you are changing before you start. If the design has to change, update the spec in the same branch.

## Rules

- Never weaken, skip or delete a test to make it pass. If a test looks wrong, stop and explain why.
- Do not change matching behaviour unless the task says so.
- No floating point, I/O, clocks or threads in `Exchange` or anything below it. Those belong in the daemon.
- Ask before adding a dependency.
- Run `scripts/check.sh` before saying a task is done, and report failures as they are. If something cannot be tested, say so.
- Rerun the benchmark (`build/benchmark`) after any `OrderBook` change and report before and after.
- Touch only what the task needs. Match the existing style of the files you edit.

## Workflow for a milestone

1. Write the headers and stop for review before any implementation.
2. Write tests first, from the spec and not from the implementation.
3. Implement in small commits until the tests pass.
4. Update the spec if the design changed.

`submit`, `settle` and `Balance` get the closest human review, because every money bug would be there.

## Commands

```
scripts/check.sh          build and test: plain, then address + undefined-behaviour sanitizers
scripts/check.sh --tsan   also the thread sanitizer (once the daemon exists)
```

Catch2 3 is needed for the tests (`brew install catch2` on macOS).

## Conventions

- C++20, header-only engine in `include/`. Money and prices are integers (ticks), never floating point.
- Every header uses `#pragma once`, never `#ifndef` include guards.
- Every C++ file (and shell script) starts with a banner, and its major sections are separated by dashed lines. Copy the style of `include/types.h`:

```
// ----- <short title> -------------------------------------------------------------
// ---------------------------------------------------------------------------------
// Used by:  where it is included, called or run
//
// Function: what it does, in plain terms
// ---------------------------------------------------------------------------------

#pragma once
...

// ---------------------------------------------------------------------------------
// Section name
```

  Lines are 84 columns wide. Inside a class, indent the divider and put "Public:" or "Private:" in its name. Keep `Used by` accurate when a file gains a new user, and say "will be used by" only for things the spec has planned.
- Commit messages: short, imperative ("Add X", "Fix Y"), explaining why more than what.
