import { layoutHost } from '../src/wire/hostLayout'
import './fetchTransport'
// UI-only tests replace the read-only host boundary, as they replace the core.
// Real placement and transaction behavior run against hostd in test_card_placement.py.
layoutHost.complete = async (_project, layout) => layout
// Agent recovery, images, references, approvals and compaction run through
// protocol/agent.fbs in tests/core/agent_rpc_test.cc. These are UI behaviors.

await import("./documentContract")
await import("./clientViewState")
await import("./serviceProtocol")
await import("./agentRequests")
await import("./agentEvents")
await import('./chatModelRefresh')
await import('./chatFailure')
await import('./scopedSkills')
await import("./guideRpc")
await import("./chatGPTSetup")
await import("./environmentHost")
await import("./startupGuidance")
await import("./chatStopped")
await import("./chatInterrupted")
await import("./folderAttachments")

await import("./artifactHTML")

await import("./draft")
await import("./comments")
await import("./draftWires")
await import("./freedName")
await import("./summary")
await import("./cardFace")
await import("./checkpoints")
await import("./viewWindows")
await import("./stagePipeline")
await import("./executionSettings")
await import("./executionLists")
await import("./historyInvocation")
await import("./versions")
await import("./wires")
await import("./wireDemos")

await import("./modelMenu")
await import('./agentRealCheck')
await import("./settings")
await import("./browserPreferences")
await import("./providerKeys")
await import('./thoughts')

await import("./chatFollow")
await import("./logWindow")

await import("./projectActions")
await import("./projectsFolder")

await import("./thumbnails")

await import("./liveCode")

await import("./helperBirds")
await import("./presence")
await import("./leaveProject")
await import("./terminalInput")

await import("./portGrid")

await import("./marquee")
await import("./junctions")


await import("./freeSpot")



await import("./liveViews")
await import("./viewPictures")
await import("./cardViewStates")
await import("./definitionErrors")

await import("./nixPath")
await import("./nixEvaluation")
await import("./cardDependencies")
await import("./cardTemplates")

await import("./sessionRestore")
await import("./sessionConnect")
await import("./projectTrust")

await import("./perchScale")
await import("./demoReplay")
await import("./evidence")





await import("./cacheSettings")
await import("./mcpConnections")
await import('./cardIdentity')
await import('./agentAppearance')





await import('./marimo')

await import('./projectOperations')
await import('./reviewOperations')
await import('./dawnImports')

await import('./artifactValues')
await import('./artifactArchive')
