# Before relying on a result

Use these checks when deciding whether a Workflow answers your question.

- Choose seeds and specify how changing external data, arrival order and retained worker state should affect the computation. [Reproducibility](design/Rationale.md#reproducibility) · [Worker state](CardGuide.md#worker-state)
- After experimenting with partial runs, run the whole Workflow before judging its result. [Workflow and experiment modes](Usage.md#workflow-and-experiment-modes)
- Enable recording on the Cards whose input and output values you need to inspect, and return files you need as artifacts. [Run history and artifacts](RunHistory.md)
- Review the project author's permissions and any model or remote host receiving data. [Security boundaries](design/security.md#summary) · [Remote execution](RemoteExecution.md)
- Check the evaluator's fetch and build restrictions when choosing dependencies for a Julia Card. [Nix evaluation limits](design/security.md#5-limits-on-nix-evaluation) · [Julia SDK](https://github.com/gen740/tsugumi-kit/blob/main/docs/julia-sdk.md)

People judge scientific correctness. [Background](Background.md#a-clean-result-alone-cannot-be-checked) explains the responsibility behind these checks.
