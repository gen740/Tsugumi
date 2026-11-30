# Why keep the process

The background to [the philosophy](Philosophy.md): why Tsugumi keeps the process, and not only a clean result.

## After handing over, can people come back to judging?

Research on automated driving says something important about this question.
Driving automation is divided into six levels, from Level 0 to Level 5, and the roles of person and system change at each level ([NHTSA's classification](https://www.nhtsa.gov/vehicle-safety/automated-vehicle-safety)).

The hardest is **Level 3**. Most of the time the system drives, and a person takes over only when asked to.
It has been hypothesised that the load on situation awareness at the moment of takeover is highest at Level 3 ([Li et al., §2.2 and Figure 2.2](https://rosap.ntl.bts.gov/view/dot/73650/dot_73650_DS1.pdf#page=14)).

A person who has been away from driving for a while, suddenly told in an emergency "from here on, you decide", cannot immediately grasp what is going on.

Simulator experiments, too, found little difference in the time until drivers were physically ready to operate, and argued that what decided whether a takeover succeeded was mainly the cognitive process ([Zeeb, Buchner & Schrauf, 2015](https://pubmed.ncbi.nlm.nih.gov/25794922/)).
**Being able to hold the steering wheel is not the same as understanding the situation well enough to drive.**

I feel that using AI in research has exactly the same structure.
Even if we decide that "a person checks the final conclusion", how much does that check mean if we have lost sight of the process that led there?

## A clean result alone cannot be checked

What if only the samples that showed a strong correlation had been conveniently chosen? What if the conditions that did not work had quietly dropped out of the report?
A beautiful final graph and a smooth explanation give you no way to notice that distortion.

Check how the samples were chosen. Change the random seed. Compare with another model.
That unglamorous checking is the researcher's job, and it is also the soil from which the next new question grows.

That is why I want the process of trial and error, and the steps of checking, kept in a form people can return to and check at any time.
Each step of processing split into a size you can see through, so you can follow what went in, what was done and what came out.
The conditions of a step you were curious about changed, and run again by your own hand.
Connecting AI and researchers in this way is where Tsugumi starts.

## A laboratory notebook

The closest thing I know is the laboratory notebook.
At the bench you write down what you used, what you did and what came out, as it happens. The notebook is not the clean account written afterwards.
Computation lost that habit somewhere. Tsugumi is meant to be that notebook for analysis: one you can open at any step, and run again.

[Back to the philosophy](Philosophy.md)
