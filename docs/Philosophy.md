# What to build so that we are not used by AI

"Research should use AI more." I have thought so for a long time.
At the same time, I have felt a strong unease about handing research over to AI as it is.
Isn't it people who should find the scientific meaning and take responsibility for the conclusions drawn?
Tsugumi connects these two concerns.

## Moving research forward, and giving it meaning

What I want is not research with AI as the protagonist, but research in which people ask the questions and the power of AI moves the trial and error forward.
Form a hypothesis. Test it. Change the conditions and try again.
It is the researcher who gives that process meaning, takes responsibility for the results and decides which question to open up next.

I would like to call research done this way **human-led, AI-driven science**.
If it became the norm, research would be more enjoyable and more creative than it is now.

## "Be the one who uses AI" is not easy

People often say: "Be the one who uses AI. Don't let AI use you." That is entirely right, but holding to it takes an enormous amount of effort.
It is the researcher who has to read the code the AI wrote, check its implicit assumptions and keep up with one long report after another.

Can the speed at which people understand the process and make decisions keep up with the speed at which AI runs its trials?

Why the process has to be kept, and not only a clean result, is in [Background](Background.md).

## Principles

1. **Independent trials.** A trial (a run) is an execution independent of every other. A trial exerts no action on any other trial.
2. **Where a trial starts.** A trial starts only from its definition and its inputs.
3. **Invocations.** A trial contains invocations, whose fine-grained causal relations and inputs and outputs can be drawn as a graph. An invocation's inputs are the definition and the inputs and outputs connected to it in the graph. An invocation has actions and side effects.
   - A pure action closes within the trial.
   - A side effect is an operation that interacts with the real world: what is taken in from it (the network, host files, the time, …) and what may leave a trace in it (the network, host files, the screen, …). Managing side effects is the user's responsibility. Random numbers are not a side effect: in computer science they are part of the action, since they follow from a seed.
4. **Reproducibility.**
   - Reproducibility is whether the same process can be followed and the same action described.
   - What a definition fixes (code and the environment it runs in) is the same wherever and whenever it is built; it can be built once, shared and reused.
   - A result is settled only by running the whole trial. Running part of it from saved inputs is for checking and trying.
   - Because side effects exist, reproducing how they act is the user's responsibility.
5. **Records.**
   - Records come after reproducibility: with reproducibility, records are in principle unnecessary.
   - Keep only what is needed: only what matters to the trial.
6. **People and AI.** AI is subordinate to people. The principle is that AI implements, or has implemented, what a person instructed, as the person intended. From the side of execution, AI and people must not be distinguished.
7. This philosophy has no exceptions.

## The name

**Tsugumi** carries several meanings, all connected to why the tool was made.

First, *tsugu*, *tsumu*, *kumu*: to carry on, to stack, to assemble. Carry small steps of processing on from one to the next, stack trial and error up one at a time, and assemble them into the experiment or analysis that tests your own question. Try, check, and pass it on to the next step: that is what research is.

Then, from *tsugumi* to *tsugumu*, and by swapping its sounds (a metathesis), to *tsumugu*, to spin. The tool should help you spin your own research out of fragments of trial and error. The temari (a traditional thread ball) and the thread that the thrush holds in its beak, in the icon and on screen, come from this: a single thread drawn from the temari becomes the wire that connects Card to Card.

The other origin is the bird, the dusky thrush (*tsugumi* in Japanese). It comes to Japan as a winter bird, about 24 cm long, and is known for hopping a few steps on the ground, stopping, and standing up straight to look around. It does not dash through; it moves, stops, checks where it is, and moves on. That is also how research with AI should move.

One account says the bird got its name because it does not sing in Japan during winter, as if keeping its beak shut, *tsugumu* ([Suntory, "Encyclopedia of Japanese birds"](https://www.suntory.co.jp/eco/birds/encyclopedia/detail/1359.html)). However eloquently AI reports, Tsugumi should not rely on explanation in words alone, but let the process itself, what was actually tried and checked, speak. By following each step, working on it and running it again, researchers can build up their own conviction. In an age that tells results with ever more words, the tool quietly offers the accumulated attempts. That is the bearing of the thrush with its beak shut.

## The author

A first-year PhD student at the University of Tokyo, researching AI for astrophysics. Tsugumi grew out of what they had been thinking about in that research.

[Back to the README](../README.md#the-flow-of-processing-as-a-common-language-for-people-and-ai)
