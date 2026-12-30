# Agent reference identifiers

The Agent addresses the same project records as the clients. Short, stable
references let a reader follow a cited result without carrying a separate
identifier map. Authorization follows the project's grants and the caller's
scope on every read or operation.

| Record | Identity and scope |
| --- | --- |
| Project | Six lower-case characters from `23456789abcdefghjkmnpqrstuvwxyz`. Host-managed projects reserve the ID before startup. A direct core can allocate its own ID in `.tsugumi/project-id`. |
| Card | Its definition ID, or a slash-joined path such as `outer/step` for a nested Card. [Project files](../Reference.md#card-ids-and-port-names) defines the syntax. |
| Run and invocation | The core assigns a random UUIDv4 to each accepted run. A Card path and invocation index address a record within it, for example `run:b8f65325-3c3c-4415-bd77-0bea910f4b27/outer/step#2`. Always use the full lowercase UUID for lookup. |
| Log and saved value | Run, Card and invocation, with a stream and byte offset for a log, or an input/output port name for a value. [Evidence links](../RunHistory.md#follow-evidence-from-mcp) open the associated record. |
| Artifact | A 16-byte UUID carried in the value envelope. The project resolves it to a sealed tree. [Artifact access](SandboxContract.md#artifact-access) defines the scope. |
| MCP session | The host binds external tools to a project and isolates scoped helpers by session. |
| Tool calls and Tasks | The host identifies a call within its session. An MCP Task has its own opaque ID and refers to one Run UUID. |
| Git version | A Git object ID. The host presents an abbreviation that Git resolves if unambiguous. |
| View session | A UUID identifying the open window. The core uses separate route UUIDs to address Card mailboxes. [Display messages](CardABI.md#display-messages) defines the lifetimes. |

The host uses the session and call identity when constructing operation
receipt keys. The core accepts bounded, filename-safe opaque keys. Transport
credentials, authorization grants and remote job identities have their own
scope and lifetime.
