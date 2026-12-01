# Using Tsugumi over HTTP

Tsugumi serves its external Agent tools over MCP Streamable HTTP. Each client obtains its own OAuth grant with your approval. The example connects Codex on a Linux host and a Mac to the same projects over a tailnet. Project paths, Card runs and pending decisions belong to the Linux host.

## Start Tsugumi on the Linux host

Use a Tsugumi build with HTTP MCP support. Start the Web UI and the MCP listener as the same Unix user, with the same host state directory. Open the keyed Web UI URL printed by the first command for approvals. To reach that UI from your Mac, see [Web UI over SSH](WebUI.md#running-it-on-another-machine-over-ssh).

```sh
tsugumi web --no-browser
```

In another terminal on the same host, start the listener.

```sh
TTL_DNS=$(tailscale status --json | jq -er '.Self.DNSName | rtrimstr(".")')
tsugumi mcp --http 8791 --public-base-url "https://${TTL_DNS}:8443"
```

Leave the listener running. In another terminal on the Linux host, dedicate an unused HTTPS port (8443 here) to MCP. Serve forwards the whole origin, including OAuth discovery, to the loopback listener. The Web UI stays on its own port. Limit network access to your devices with the tailnet policy. [Tailscale Serve](https://tailscale.com/docs/reference/tailscale-cli/serve)

```sh
tailscale serve --bg --https=8443 http://127.0.0.1:8791
```

For another deployment, terminate trusted HTTPS at a reverse proxy and set `--public-base-url` to the exact externally visible HTTPS base. Forward to the loopback listener and preserve request paths and the Authorization, Origin and MCP headers. For a base of `https://host.example/tsugumi`, route `/tsugumi/*`, `/.well-known/oauth-protected-resource/tsugumi/mcp` and `/.well-known/oauth-authorization-server/tsugumi`. Preserve the public Host header or set it to the loopback upstream authority. Keep the Web UI on its separate listener. Exclude credentials, cookies, callback queries and request bodies from proxy logs. OAuth protects MCP on every network.

## Register and approve each device

Run these commands on the Mac and on the Linux host, in the account used by Codex Desktop. Replace the example DNS name with the full name printed by Serve. Using the same HTTPS URL on both machines keeps the OAuth issuer and resource consistent.

```sh
MCP_URL=https://ttl.example-tailnet.ts.net:8443/mcp
codex mcp add tsugumi-ttl --url "$MCP_URL"
```

Codex can start OAuth during registration. To start the login separately, including after revocation, run:

```sh
codex mcp login tsugumi-ttl
```

Codex writes the server URL to `~/.codex/config.toml` and discovers its OAuth resource from the server.

```toml
[mcp_servers.tsugumi-ttl]
url = "https://ttl.example-tailnet.ts.net:8443/mcp"
```

Codex discovers the authorization server, registers its loopback callback and starts PKCE. In the browser opened on that device, read the confirmation code. Within five minutes, open **Settings → External Connections → Remote client connections** in Tsugumi on the Linux host and verify the callback belongs to the client you started and click **Allow** on the matching code. **Refuse** ends the request. Leave the browser tab open until it returns to Codex. [Codex MCP](https://developers.openai.com/codex/mcp) · [Codex configuration](https://developers.openai.com/codex/config-reference)

Tsugumi negotiates session-based Streamable HTTP through revision 2025-11-25. Other clients supporting this transport and OAuth dynamic registration use the same MCP URL, discovery and approval flow. Newer clients can use the [MCP initialization fallback](https://modelcontextprotocol.io/specification/2026-07-28/basic/transports/streamable-http#backward-compatibility). Hosted clients need an HTTPS route to that URL from their own network.

Ask Codex to open a project by its absolute Linux path. A tool that reports `decision_required` still needs the person's decision in Tsugumi.

## Revoke access

In the same Tsugumi settings pane, select **Revoke connection** for the client. Its access and refresh tokens stop working on subsequent requests. To remove the local configuration too, run `codex mcp remove tsugumi-ttl` on that device. To stop serving MCP throughout the tailnet, run `tailscale serve --https=8443 off` on the Linux host and stop the MCP listener.
