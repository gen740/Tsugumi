# What to build so that we are not used by AI

"Research should use AI more." I have thought so for a long time.
At the same time, handing research over to AI as it is leaves me deeply uneasy.
Finding scientific meaning and answering for the conclusions belong to people.
Tsugumi connects these two concerns.

## Moving research forward, and giving it meaning

What I want is not research with AI at the centre, but research where people ask the questions and AI drives the trial and error forward.
Form a hypothesis. Test it. Change the conditions and try again.
The researcher gives that process meaning, stands behind the results, and chooses the next question.

This is **human-led, AI-driven science**—research that is both more enjoyable and more creative than it is today.

## "Be the one who uses AI" is not easy

People often say, "Use AI; don't let AI use you." That is true, but living by it takes enormous effort.
The researcher still has to read the code AI wrote, uncover its implicit assumptions, and keep up with one long report after another.

Can human understanding and judgment keep pace with the speed at which AI runs trials?

Why the process itself must be kept, and not only a clean result, is in [Background](Background.md).

## Principles

1. **Independent trials.** A trial (a run) is independent of every other and exerts no action on any other trial.
2. **Where a trial starts.** A trial starts only from its definition and its inputs.
3. **Invocations.** A trial consists of invocations whose causal relations, inputs, and outputs form a graph. An invocation's inputs are its definition and the inputs and outputs wired to it. Each invocation has actions and side effects.
   - A pure action closes within the trial.
   - A side effect interacts with the real world: what it takes in (network, host files, wall-clock time, …) and what it leaves behind (network, host files, the screen, …). Managing side effects—and any coupling they create across trials—is the user's responsibility. Random numbers are not a side effect: they follow from a seed, so they belong to the action.
4. **Reproducibility.**
   - Reproducibility means the same process can be followed and the same action described.
   - Whatever a definition fixes (code and its runtime environment) builds the same anywhere and anytime; it can be built once, shared, and reused.
   - A result is settled only by running the whole trial. Running part of it from saved inputs is for checking and exploration.
   - Because side effects exist, reproducing how they act is the user's responsibility.
5. **Records.**
   - Records come after reproducibility: anything that can be rebuilt from the definition needs no record, so with reproducibility, records are in principle unnecessary.
   - Keep only what is needed—only what matters to the trial.
6. **Explicitness.** A trial's structure, dependencies, and transformations are explicit: nothing that matters to its meaning happens implicitly or out of sight. What runs stays readable so a person can trace and check it.
7. **People and AI.** AI is subordinate to people: it implements what a person instructed, as intended. From the side of execution, AI and people are not distinguished.
8. **No exceptions.** This philosophy has no exceptions.

## The name

**Tsugumi** carries several meanings, all tied to why the tool exists.

First, *tsugu*, *tsumu*, *kumu*: to carry on, to stack, to assemble. Pass small steps of processing from one to the next, stack trial and error one layer at a time, and assemble them into the analysis that tests your own question. Try, check, and hand on to the next step—that is what research is.

Then, from *tsugumi* to *tsugumu*, and by swapping its sounds, to *tsumugu*—to spin. The tool helps you spin your own research out of fragments of trial and error. The *temari* thread ball and the thread in the bird's beak, on the icon and on screen, come from this: a single thread drawn from the *temari* becomes the wire connecting Card to Card.

The other origin is the bird, the dusky thrush (*tsugumi* in Japanese). A winter visitor to Japan about 24 cm long, it hops a few steps on the ground, stops, and stands upright to look around. It does not dash blindly ahead; it moves, pauses to take its bearings, and moves on. That is how research with AI should move.

One account says the bird was named because it stays silent in Japan during winter, as if keeping its beak shut—*tsugumu* ([Suntory, "Encyclopedia of Japanese birds"](https://www.suntory.co.jp/eco/birds/encyclopedia/detail/1359.html)). However eloquently AI may report, Tsugumi does not rely on words alone; it lets the process itself—what was actually tried and checked—speak. By following each step, working on it, and running it again, researchers build their own conviction. In an age that tells results with ever more words, the tool quietly offers the accumulated attempts. That is the bearing of the thrush with its beak shut.

## The author

Started by a PhD student at the University of Tokyo researching AI for astrophysics, out of questions raised in that work.

[Back to the README](../README.md#the-flow-of-processing-as-a-common-language-for-people-and-ai)
