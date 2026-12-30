"""The authenticated HTTP transport and its separate, user-authenticated Host settings."""
import base64
import hashlib
import http.client
import json
import socket
import sqlite3
import subprocess
import time
from contextlib import closing
from urllib.parse import parse_qs, urlencode, urlsplit

import pytest

from conftest import CLI
from harness.control import read_host_ready
from harness.host import HostConnection, HostFailure
from test_claude_code_plugin import isolated_environment, stop_resident_services

BASE = "https://fixture.example:8443/tsugumi"
RESOURCE = BASE + "/mcp"
CALLBACK = "http://127.0.0.1:49152/callback"
VERIFIER = "v" * 64


@pytest.fixture
def edge(tmp_path):
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    env = isolated_environment(tmp_path)
    process = subprocess.Popen([CLI, "mcp", "--http", str(port), "--public-base-url", BASE], env=env)
    def request(method, url, *, fields=None, data=None, headers=None):
        parts = urlsplit(url)
        path = parts.path + ("?" + parts.query if parts.query else "")
        h = {"Host": urlsplit(BASE).netloc, **(headers or {})}
        body = None
        if fields is not None:
            body = urlencode(fields)
            h["Content-Type"] = "application/x-www-form-urlencoded"
        if data is not None:
            body = json.dumps(data)
            h["Content-Type"] = "application/json"
        with closing(http.client.HTTPConnection("127.0.0.1", port, timeout=30)) as conn:
            conn.request(method, path, body, h)
            resp = conn.getresponse()
            payload = resp.read()
            if payload and resp.getheader("Content-Type") == "application/json":
                payload = json.loads(payload)
            return resp, payload
    try:
        deadline = time.monotonic() + 45
        while True:
            assert process.poll() is None, "MCP listener exited at startup"
            try:
                request("GET", RESOURCE)
                break
            except ConnectionRefusedError:
                assert time.monotonic() < deadline
                time.sleep(.05)
        ready = read_host_ready(tmp_path / "host-core/host.ready")
        with pytest.raises(HostFailure):
            HostConnection(dict(ready, user_token=ready["external_token"]))
        with closing(HostConnection(ready)) as person:
            yield request, person, tmp_path
    finally:
        process.terminate()
        process.wait(timeout=15)
        stop_resident_services(tmp_path)


def test_remote_authorization_and_dispatch(edge):
    request, person, root = edge
    response, _ = request("GET", RESOURCE)
    assert response.status == 401
    metadata = urlsplit(BASE)._replace(path="/.well-known/oauth-protected-resource/tsugumi/mcp").geturl()
    assert metadata in response.getheader("WWW-Authenticate")
    assert request("GET", metadata)[1]["resource"] == RESOURCE
    assert request("GET", "/api/host/connect")[0].status == 404
    assert request("GET", RESOURCE, headers={"Origin": "https://other.example"})[0].status == 403
    assert request("GET", RESOURCE, headers={"Host": "other.example"})[0].status == 403
    discovery = request("GET", "/.well-known/oauth-authorization-server/tsugumi")[1]
    assert discovery["issuer"] == BASE and discovery["code_challenge_methods_supported"] == ["S256"]
    reg = discovery["registration_endpoint"]
    for callback in ("https://example.org/callback#fragment", "https://user@client.example/cb",
                     "file:///callback", "http://other.example:9090/callback", "http://localhost:65536/callback",
                     "http://localhost:49152@other.example/callback"):
        assert request("POST", reg, data={"redirect_uris": [callback]})[0].status == 400
    registered, client = request("POST", reg, data={"redirect_uris": ["http://127.0.0.1/callback", "https://client.example/oauth"], "token_endpoint_auth_method": "none"})
    assert registered.status == 201
    client_id = client["client_id"]
    auth = {"client_id": client_id, "response_type": "code", "redirect_uri": CALLBACK, "resource": RESOURCE,
            "scope": "tsugumi.external", "state": "fixture state", "code_challenge_method": "S256",
            "code_challenge": base64.urlsafe_b64encode(hashlib.sha256(VERIFIER.encode()).digest()).decode().rstrip("=")}
    exchange = {"grant_type": "authorization_code", "resource": RESOURCE, "client_id": client_id,
                "redirect_uri": CALLBACK, "code_verifier": VERIFIER}
    def redeem(**overrides):
        return request("POST", discovery["token_endpoint"], fields=exchange | overrides)

    wrong_redirect = auth | {"redirect_uri": "https://different.example/oauth"}
    assert request("GET", discovery["authorization_endpoint"] + "?" + urlencode(wrong_redirect))[0].status == 400

    assert request("GET", discovery["authorization_endpoint"] + "?" + urlencode(auth) +
                   "&" + urlencode({"resource": BASE}))[0].status == 400

    def begin():
        response, _ = request("GET", discovery["authorization_endpoint"] + "?" + urlencode(auth) +
                              "&" + urlencode({"resource": RESOURCE}))
        assert response.status == 303
        wait = response.getheader("Location")
        cookie = {"Cookie": response.getheader("Set-Cookie").split(";")[0]}
        view, page = request("GET", wait, headers=cookie)
        assert view.status == 200
        row, = [r for r in person.call("McpConnectionsRequest").connections if r.pending]
        assert row.matchCode in page
        assert request("GET", wait)[0].status == 400
        assert redeem(code=row.matchCode.decode())[0].status == 400
        return wait, cookie, row.id

    wait, cookie, row_id = begin()
    person.call("McpConnectionActionRequest", id=row_id, action=0)
    response, _ = request("GET", wait, headers=cookie)
    assert parse_qs(urlsplit(response.getheader("Location")).query)["error"] == ["access_denied"]

    def approve():
        wait, cookie, row_id = begin()
        person.call("McpConnectionActionRequest", id=row_id, action=1)
        response, _ = request("GET", wait, headers=cookie)
        location = response.getheader("Location")
        assert response.status == 303 and location.startswith(CALLBACK + "?")
        query = parse_qs(urlsplit(location).query)
        assert query["iss"] == [BASE] and query["state"] == ["fixture state"]
        assert request("GET", wait, headers=cookie)[0].status == 400
        code, = query["code"]
        for extra in ({"code_verifier": "w"*64}, {"resource": BASE}, {"redirect_uri": BASE}):
            assert redeem(code=code, **extra)[0].status == 400
        resp, tokens = redeem(code=code)
        assert resp.status == 200 and redeem(code=code)[0].status == 400
        return row_id, tokens

    row_id, tokens = approve()
    access = {"Authorization": "Bearer " + tokens["access_token"], "Accept": "application/json, text/event-stream"}
    def rpc(method, params, headers):
        return request("POST", RESOURCE, headers=headers, data={"jsonrpc":"2.0", "id":1, "method":method, "params":params})
    assert rpc("tools/list", {}, access)[0].status == 400
    init, result = rpc("initialize", {"protocolVersion":"2025-11-25","capabilities":{},"clientInfo":{"name":"fixture","version":"1"}}, access)
    assert init.status == 200 and result["result"]["protocolVersion"] == "2025-11-25"
    session = access | {"Mcp-Session-Id": init.getheader("Mcp-Session-Id"), "MCP-Protocol-Version": "2025-11-25"}
    assert request("POST", RESOURCE, headers=session, data={"jsonrpc":"2.0","method":"notifications/initialized"})[0].status == 202
    assert "cancel" in result["result"]["capabilities"]["tasks"]
    events = rpc("events/list", {}, session)[1]["result"]["events"]
    assert len(events) == 2 and all(item["delivery"] == ["poll"] for item in events)
    assert rpc("events/stream", {"name": "tsugumi.handoff.requested"}, session)[1]["error"]["code"] == -32026
    catalog = rpc("tools/list", {}, session)[1]["result"]["tools"]
    assert {"tsugumi_open","tsugumi_close","project_inspect","agent_decision_list"} <= {t["name"] for t in catalog}
    assert "agent_decision_resolve" not in {t["name"] for t in catalog}
    hints = {t["name"]: t["annotations"] for t in catalog}
    assert hints["read"]["readOnlyHint"] and hints["run"]["destructiveHint"]
    for name in ("tsugumi_workers", "tsugumi_worker_put"):
        assert name not in {t["name"] for t in catalog}
        assert rpc("tools/call", {"name":name,"arguments":{}}, session)[1]["result"]["isError"]
    assert rpc("tools/call", {"name":"tsugumi_close","arguments":{}}, session)[1]["result"]["content"]
    denied = rpc("tools/call", {"name":"agent_decision_resolve","arguments":{"request_id":"any","allow":True}}, session)
    assert denied[1]["result"]["isError"]
    assert rpc("ping", {}, session | {"MCP-Protocol-Version":"unknown"})[0].status == 400
    other_id, other = approve()
    assert rpc("ping", {}, session | {"Authorization":"Bearer "+other["access_token"]})[0].status == 404
    assert request("DELETE", RESOURCE, headers=session)[0].status == 200
    assert rpc("ping", {}, session)[0].status == 404

    db = root / "host-core/host.sqlite"
    assert db.stat().st_mode & 0o077 == 0
    with closing(sqlite3.connect(db)) as store:
        digests = store.execute("SELECT access, refresh FROM mcp_grants WHERE id=?", (row_id.decode(),)).fetchone()
        assert digests == tuple(hashlib.sha256(tokens[k].encode()).hexdigest() for k in ("access_token","refresh_token"))
        store.execute("UPDATE mcp_grants SET access_until=unixepoch()-1 WHERE id=?", (row_id.decode(),))
        store.commit()
    assert rpc("ping", {}, session)[0].status == 401
    refresh = {"grant_type":"refresh_token","client_id":client_id,"resource":RESOURCE,"refresh_token":tokens["refresh_token"]}
    resp, rotated = request("POST", discovery["token_endpoint"], fields=refresh)
    assert resp.status == 200 and rotated["refresh_token"] != tokens["refresh_token"]
    assert request("POST", discovery["token_endpoint"], fields=refresh)[0].status == 400
    assert request("GET", RESOURCE, headers={"Authorization":"Bearer "+rotated["access_token"]})[0].status == 401
    person.call("McpConnectionActionRequest", id=other_id, action=2)
    assert request("GET", RESOURCE, headers={"Authorization":"Bearer "+other["access_token"]})[0].status == 401
    assert request("POST", discovery["token_endpoint"], fields=refresh | {"refresh_token":other["refresh_token"]})[0].status == 400


@pytest.mark.parametrize("method", ["client_secret_basic", "client_secret_post"])
def test_registered_secret_and_expiry(edge, method):
    request, person, root = edge
    callback = "https://client.example/oauth/callback?region=eu"
    registration, client = request("POST", BASE + "/register", data={
        "redirect_uris": [callback], "token_endpoint_auth_method": method,
    })
    assert registration.status == 201
    query = {"client_id": client["client_id"], "resource": RESOURCE, "redirect_uri": callback,
             "response_type": "code", "code_challenge_method": "S256",
             "code_challenge": base64.urlsafe_b64encode(hashlib.sha256(VERIFIER.encode()).digest()).decode().rstrip("=")}
    with closing(sqlite3.connect(root / "host-core/host.sqlite")) as store:
        def approve_code(expired=False):
            start, _ = request("GET", BASE + "/authorize?" + urlencode(query))
            row, = [c for c in person.call("McpConnectionsRequest").connections if c.pending]
            def expire():
                store.execute("UPDATE mcp_grants SET expires=0 WHERE id=?", (row.id.decode(),))
                store.commit()
            if expired:
                expire()
            person.call("McpConnectionActionRequest", id=row.id, action=1)
            response, _ = request("GET", start.getheader("Location"), headers={
                "Cookie": start.getheader("Set-Cookie").split(";")[0],
            })
            if expired:
                assert response.status == 400
                return
            location = response.getheader("Location")
            assert location.startswith(callback + "&") and response.status == 303
            return parse_qs(urlsplit(location).query)["code"][0], expire

        approve_code(expired=True)
        def exchange(code, secret):
            fields = {"grant_type": "authorization_code", "resource": RESOURCE,
                      "redirect_uri": callback, "code": code, "code_verifier": VERIFIER}
            headers = {}
            if method == "client_secret_basic":
                pair = (client["client_id"] + ":" + secret).encode()
                headers["Authorization"] = "Basic " + base64.b64encode(pair).decode()
            else:
                fields.update(client_id=client["client_id"], client_secret=secret)
            return request("POST", BASE + "/token", fields=fields, headers=headers)
        code, expire = approve_code()
        expire()
        assert exchange(code, client["client_secret"])[0].status == 400
        code, expire = approve_code()
        assert exchange(code, "wrong")[0].status == 401
        issued, tokens = exchange(code, client["client_secret"])
        assert issued.status == 200
        expire()
        assert request("GET", RESOURCE, headers={"Authorization": "Bearer " + tokens["access_token"]})[0].status == 401
        fields = {"grant_type": "refresh_token", "resource": RESOURCE, "refresh_token": tokens["refresh_token"]}
        if method == "client_secret_post":
            fields.update(client_id=client["client_id"], client_secret=client["client_secret"])
            headers = {}
        else:
            pair = (client["client_id"] + ":" + client["client_secret"]).encode()
            headers = {"Authorization": "Basic " + base64.b64encode(pair).decode()}
        assert request("POST", BASE + "/token", fields=fields, headers=headers)[1]["error"] == "invalid_grant"
