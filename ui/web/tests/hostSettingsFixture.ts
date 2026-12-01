import { CoreHost } from '../src/host/coreHost'
/** A typed Host settings reply for presentation tests without a daemon. */
export function mockHostSettings() {
  const original = CoreHost.prototype.getSettings
  CoreHost.prototype.getSettings = async () => ({ revision: 'host:0', values: Object.entries({
    'agent.provider': 'anthropic', 'agent.model': 'claude-sonnet-5-5', 'agent.model.openai': 'gpt-6.1-sol', 'agent.model.chatgpt': 'gpt-6.1-sol',
    'agent.guideModel': 'claude-haiku-5-5', 'agent.guideModel.openai': 'gpt-6.1-sol', 'agent.guideModel.chatgpt': 'gpt-6.1-luna',
    'agent.summaryModel': 'claude-haiku-5-5', 'agent.summaryModel.openai': 'gpt-6.1-sol', 'agent.summaryModel.chatgpt': 'gpt-6.1-luna',
    'agent.fixturePort': 8765, 'agent.effort': '', 'agent.fastModel': '', 'agent.webSearch': true, 'agent.webSearch.allowedDomains': [], 'agent.webSearch.blockedDomains': [],
    'agent.skillFolders': [], 'agent.trustedFolders': [], 'app.language': 'ja',
  }).map(([key, value]) => ({ key, value })) })
  return () => { CoreHost.prototype.getSettings = original }
}
