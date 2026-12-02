"""Exercise session and route isolation through the native Card and project RPC."""

from concurrent.futures import ThreadPoolExecutor
import json
import time
import uuid

import pytest

from harness.daemon import write_project
from harness.fixtures import mock_plan
from harness.native_card import STATIC_RESULT_ENTRY, native_card
from harness.scenario import Project, run
from harness.views import (EMPTY_OUTPUTS, MESSAGE_MAX, NATIVE_VIEW_SETTINGS,
                           declaration, display, open_view, return_credit)
from projects import set_max_concurrency, wait_run, wait_run_notification
from Tsugumi.Data.FailureKind import FailureKind
from Tsugumi.Data.RunState import RunState
from Tsugumi.Data.ViewType import ViewType
from Tsugumi.RPC.NotificationPayload import NotificationPayload
from Tsugumi.RPC import ViewSendRequest
from Tsugumi.Trace.Client import Client
from tsugumi_client import RpcFailure, text

RESIDENT = r"""
#include <pthread.h>
#include <string.h>

static const tsugumi_effects *effects;
static void *host;
static tsugumi_view_session left, right;
static tsugumi_route opener, right_route, dead, extra;

static void *serve(void *unused) {
    (void)unused;
    tsugumi_view_event event;
    while (effects->recv(host, &event, 20000) == 0) {
        if (event.kind == 1) {
            if (event.data.size != 0 || memcmp(&event.session, &left, sizeof(left)))
                break;
            tsugumi_route unused_route;
            const uint8_t dropped = 42;
            if (effects->send(host, &left, &dropped, 1) ||
                effects->route_register(host, &left, &unused_route) != TSUGUMI_VIEW_WINDOW_CLOSED)
                break;
            effects->send(host, &right, event.route.bytes, sizeof(event.route.bytes));
            continue;
        }
        if (event.data.size == 1 && event.data.data[0] == 1) {
            if (effects->route_register(host, &left, &extra)) break;
            effects->send(host, &right, extra.bytes, sizeof(extra.bytes));
        } else if (event.data.size == 1 && event.data.data[0] == 2) {
            if (effects->route_unregister(host, &dead)) break;
            effects->send(host, &right, dead.bytes, sizeof(dead.bytes));
        } else if (event.data.size == 1 && event.data.data[0] == 3) {
            if (effects->view_close(host, &left) || effects->view_close(host, &left))
                break;
        } else if (event.data.size == 1 && event.data.data[0] == 4) {
            break;
        } else {
            uint8_t response[17];
            memcpy(response, event.route.bytes, 16);
            response[16] = event.data.size == 0 ? 0 : event.data.data[0];
            effects->send(host, &right, response, sizeof(response));
        }
    }
    return NULL;
}

int tsugumi_main(const tsugumi_call *call, tsugumi_bytes *result) {
    effects = call->effects;
    host = call->host;
    if (effects->view_open(host, "missing", &(tsugumi_view_options){0, 0, 0, 0, 0, 0}, &opener, &left) >= 0 ||
        effects->view_open(host, "page", &(tsugumi_view_options){3, 0, 0, 0, 0, 0}, &opener, &left) >= 0 ||
        effects->view_open(host, "page", &(tsugumi_view_options){1, TSUGUMI_VIEW_PLACE, 800, 600, 1.5f, 0}, &opener, &left) >= 0 ||
        effects->view_open(host, "page", &(tsugumi_view_options){1, 0, 800, 0, 0, 0}, &opener, &left) >= 0 ||
        effects->view_open(host, "page", &(tsugumi_view_options){1, 16, 800, 600, 0, 0}, &opener, &left) >= 0 ||
        effects->view_open(host, "page", &(tsugumi_view_options){1, TSUGUMI_VIEW_HIDE_CURSOR | TSUGUMI_VIEW_LOCK_POINTER, 800, 600, 0, 0}, &opener, &left) ||
        effects->view_open(host, "other", &(tsugumi_view_options){2, 0, 0, 0, 0, 0}, &right_route, &right) ||
        effects->route_register(host, &left, &dead))
        return 1;
    static const uint8_t oversized[TSUGUMI_MESSAGE_MAX + 1];
    if (effects->send(host, &left, oversized, sizeof(oversized)) >= 0 ||
        effects->send(host, &left, opener.bytes, sizeof(opener.bytes)) ||
        effects->send(host, &right, right_route.bytes, sizeof(right_route.bytes)))
        return 2;
    // The call waits for its serving thread: the run, and with it the
    // windows, ends after the thread stops.
    pthread_t thread;
    if (pthread_create(&thread, NULL, serve, NULL)) return 3;
    pthread_join(thread, NULL);
    return write_result(call, result, result_bytes, sizeof(result_bytes));
}
"""


def setup(core_factory, project, tmp_path, source, *, reuse=False, view_names=("page",)):
    store = tmp_path / "store"
    store.mkdir()
    blob = store / "page.html"
    blob.write_text("<p>view</p>")
    package = native_card(tmp_path / "package", source)
    daemon = core_factory(mocked_builds=True, env={"TSUGUMI_MOCK_STORE": str(store)})
    ui = daemon.connect(client=Client.Web)
    other = daemon.connect()
    other.open()
    graph = Project(project).card(
        "work", {**NATIVE_VIEW_SETTINGS, "reuseWorker": reuse},
        outputs=EMPTY_OUTPUTS,
        plan=mock_plan([package], views=[declaration(blob, name) for name in view_names]))
    graph.save(ui)
    subscription = text(ui.open().subscriptionId)
    return daemon, ui, other, subscription


class ByteViewSend(ViewSendRequest.ViewSendRequestT):
    def Pack(self, builder):
        session = builder.CreateString(self.session)
        to = builder.CreateString(self.to)
        payload = builder.CreateByteVector(self.bytes)
        ViewSendRequest.Start(builder)
        ViewSendRequest.AddSession(builder, session)
        ViewSendRequest.AddTo(builder, to)
        ViewSendRequest.AddBytes(builder, payload)
        return ViewSendRequest.End(builder)


def send(client, session, to="work", payload=b""):
    client.wait_reply(client.send("ViewSendRequest", ByteViewSend(session, to, payload)))


def route_from(data):
    return str(uuid.UUID(bytes=bytes(data)))


def test_headless_view_has_routes_and_drops_sends(project, tmp_path, core_factory):
    store = tmp_path / "store"
    store.mkdir()
    blob = store / "page.html"
    blob.write_text("<p>headless</p>")
    package = native_card(tmp_path / "headless", r"""
#include <string.h>

int tsugumi_main(const tsugumi_call *call, tsugumi_bytes *result) {
    const tsugumi_effects *effects = call->effects;
    void *host = call->host;
    tsugumi_route opener, second;
    tsugumi_view_session session;
    if (effects->view_open(host, "page", &(tsugumi_view_options){TSUGUMI_VIEW_PANEL, 0, 0, 0, 0, 0},
                           &opener, &session) ||
        effects->route_register(host, &session, &second) ||
        memcmp(&opener, &second, sizeof(opener)) == 0)
        return 1;
    static const uint8_t payload[TSUGUMI_MESSAGE_MAX];
    for (int i = 0; i < 5; ++i)
        if (effects->send(host, &session, payload, sizeof(payload))) return 2;
    tsugumi_view_event event;
    if (effects->recv(host, &event, 50) != 1 ||
        effects->route_unregister(host, &second))
        return 3;
    return write_result(call, result, result_bytes, sizeof(result_bytes));
}
""")
    daemon = core_factory(mocked_builds=True, env={"TSUGUMI_MOCK_STORE": str(store)})
    client = daemon.connect()
    Project(project).card("work", NATIVE_VIEW_SETTINGS, outputs=EMPTY_OUTPUTS,
                          plan=mock_plan([package], views=[declaration(blob)])).save(client)
    client.open()
    assert wait_run(client, run(client)).state == RunState.succeeded
    assert not any(note.valueType in {NotificationPayload.ViewOpened,
                                      NotificationPayload.DisplayUpdated}
                   for note in client.notifications.copy())


def test_headless_view_is_presented_on_reopen(project, tmp_path, core_factory):
    ready = tmp_path / "headless-ready"
    release = tmp_path / "present-now"
    source = (
        f"#define READY {json.dumps(str(ready))}\n"
        f"#define RELEASE {json.dumps(str(release))}\n"
    ) + r"""
#include <stdio.h>
#include <unistd.h>

int tsugumi_main(const tsugumi_call *call, tsugumi_bytes *result) {
    const tsugumi_effects *effects = call->effects;
    void *host = call->host;
    tsugumi_route first, second, third;
    tsugumi_view_session session, again;
    if (effects->view_open(host, "page", &(tsugumi_view_options){TSUGUMI_VIEW_WINDOW, TSUGUMI_VIEW_HIDE_CURSOR, 800, 600, 0, 0}, &first, &session) ||
        effects->send(host, &session, (const uint8_t *)"headless", 8))
        return 1;
    FILE *ready = fopen(READY, "w");
    if (!ready || fclose(ready)) return 2;
    while (access(RELEASE, F_OK)) {
        if (effects->cancelled(host)) return 2;
        usleep(1000);
    }
    if (effects->send(host, &session, (const uint8_t *)"still headless", 14) ||
        effects->view_open(host, "page", &(tsugumi_view_options){TSUGUMI_VIEW_FULLSCREEN, 0, 0, 0, 0, 0}, &second, &again) ||
        memcmp(&session, &again, sizeof(session)) || !memcmp(&first, &second, sizeof(first)) ||
        effects->view_open(host, "page", &(tsugumi_view_options){TSUGUMI_VIEW_PANEL, 0, 0, 0, 0, 0}, &third, &again) ||
        memcmp(&session, &again, sizeof(session)) ||
        effects->send(host, &session, (const uint8_t *)"presented", 9))
        return 3;
    tsugumi_view_event event;
    if (effects->recv(host, &event, 15000) || event.kind != 0 ||
        memcmp(&event.session, &session, sizeof(session)) ||
        event.data.size != 1 || event.data.data[0] != '!')
        return 4;
    return write_result(call, result, result_bytes, sizeof(result_bytes));
}
"""
    store = tmp_path / "store"
    store.mkdir()
    blob = store / "page.html"
    blob.write_bytes(b"<p>first view</p>")
    package = native_card(tmp_path / "package", source)
    daemon = core_factory(mocked_builds=True, env={"TSUGUMI_MOCK_STORE": str(store)})
    client = daemon.connect()
    graph = Project(project)
    graph.card("work", {**NATIVE_VIEW_SETTINGS, "timeoutSeconds": 45}, outputs=EMPTY_OUTPUTS,
               plan=mock_plan([package], views=[declaration(blob)])).save(client)
    client.open()
    run_id = run(client)
    deadline = time.monotonic() + 15
    while not ready.exists() and time.monotonic() < deadline:
        time.sleep(0.01)
    assert ready.exists()

    ui = daemon.connect(client=Client.Web)
    ui.open()
    blob.unlink()  # Presentation uses the blob pinned by the first open.
    release.touch()
    opening = open_view(ui)
    session = text(opening.session)
    assert (opening.mode, opening.flags, opening.width, opening.height) == (1, 1, 800, 600)
    ui.wait_notification(
        lambda note: note.valueType == NotificationPayload.ViewRecipientChanged
        and text(note.value.session) == session and text(note.value.path) == "work"
        and note.value.registered, timeout=15)
    assert bytes(display(ui, session).bytes) == b"presented"
    page = ui.call("CardViewReadRequest", session=session)
    assert bytes(page.bytes) == b"<p>first view</p>"
    send(ui, session, payload=b"!")
    assert wait_run(ui, run_id).state == RunState.succeeded
    assert not any(n.valueType in {NotificationPayload.ViewOpened, NotificationPayload.DisplayUpdated}
                   for n in ui.notifications.copy())


def denied(client, name, **fields):
    with pytest.raises(RpcFailure) as exc:
        client.call(name, **fields)
    assert exc.value.kind == "permission_denied"


def test_repeated_open_reuses_first_options_and_reopens_after_card_close(
        project, tmp_path, core_factory):
    source = r"""
int tsugumi_main(const tsugumi_call *call, tsugumi_bytes *result) {
    const tsugumi_effects *effects = call->effects;
    void *host = call->host;
    tsugumi_view_session first, again, reopened;
    tsugumi_route routes[2], new_route;
    if (effects->view_open(host, "page", &(tsugumi_view_options){TSUGUMI_VIEW_WINDOW, TSUGUMI_VIEW_HIDE_CURSOR | TSUGUMI_VIEW_UNDECORATED | TSUGUMI_VIEW_PLACE, 800, 600, 0.25f, 1}, &routes[0], &first) ||
        effects->view_open(host, "page", &(tsugumi_view_options){TSUGUMI_VIEW_FULLSCREEN, UINT32_MAX, 1, 0, 0, 0}, &routes[1], &again) ||
        memcmp(&first, &again, sizeof(first)) ||
        !memcmp(&routes[0], &routes[1], sizeof(routes[0])) ||
        effects->send(host, &again, (const uint8_t *)"ready", 5))
        return 1;
    tsugumi_view_event go;
    if (effects->recv(host, &go, 15000) || go.kind != 0 ||
        effects->send(host, &first, (const uint8_t *)"last", 4) || effects->view_close(host, &first))
        return 2;
    unsigned closed = 0;
    for (int i = 0; i < 2; ++i) {
        tsugumi_view_event event;
        if (effects->recv(host, &event, 15000) || event.kind != 1 ||
            memcmp(&event.session, &first, sizeof(first)))
            return 2;
        if (memcmp(&event.route, &routes[0], sizeof(event.route)) == 0) closed |= 1;
        if (memcmp(&event.route, &routes[1], sizeof(event.route)) == 0) closed |= 2;
    }
    if (closed != 3 ||
        effects->view_open(host, "page", &(tsugumi_view_options){TSUGUMI_VIEW_FULLSCREEN, TSUGUMI_VIEW_UNDECORATED | TSUGUMI_VIEW_PLACE | TSUGUMI_VIEW_LOCK_POINTER, 640, 480, 0.5f, 0.5f}, &new_route, &reopened) ||
        !memcmp(&first, &reopened, sizeof(first)) ||
        effects->send(host, &reopened, (const uint8_t *)"reopened", 8))
        return 3;
    return write_result(call, result, result_bytes, sizeof(result_bytes));
}
"""
    _, ui, _, _ = setup(core_factory, project, tmp_path, source)
    run_id = run(ui)
    first = open_view(ui)
    session = text(first.session)
    assert (first.mode, first.flags, first.width, first.height) == (1, 13, 800, 600)
    assert (first.x, first.y) == (0.25, 1)
    assert bytes(display(ui, session).bytes) == b"ready"
    send(ui, session, payload=b"close")
    final = ui.wait_notification(lambda n: n.valueType in {
        NotificationPayload.DisplayUpdated, NotificationPayload.ViewClosed}, timeout=15)
    assert final.valueType == NotificationPayload.DisplayUpdated
    assert bytes(final.value.display.bytes) == b"last"
    ui.wait_notification(lambda note: note.valueType == NotificationPayload.ViewClosed
                         and text(note.value.session) == session, timeout=15)
    reopened = open_view(ui)
    assert text(reopened.session) != session
    # FULLSCREEN ignores the size, the place and the decoration.
    assert (reopened.mode, reopened.flags, reopened.width, reopened.height) == (2, 2, 0, 0)
    assert (reopened.x, reopened.y) == (0, 0)
    assert bytes(display(ui, text(reopened.session)).bytes) == b"reopened"
    assert wait_run(ui, run_id).state == RunState.succeeded
    assert not any(n.valueType == NotificationPayload.ViewOpened for n in ui.notifications.copy())


def test_routes_are_private_to_the_window_and_close_once(project, tmp_path, core_factory):
    _, ui, other, subscription = setup(core_factory, project, tmp_path, RESIDENT,
                                       reuse=True, view_names=("page", "other"))
    run_id = run(ui)
    first_view_event = ui.wait_notification(
        lambda note: note.valueType in {NotificationPayload.ViewOpened, NotificationPayload.DisplayUpdated},
        timeout=15)
    assert first_view_event.valueType == NotificationPayload.ViewOpened
    left_note, right_note = first_view_event.value, open_view(ui)
    left, right = text(left_note.session), text(right_note.session)
    assert left != right
    assert left_note.card.segments == [b"work"]
    assert (text(left_note.name), left_note.type) == ("page", ViewType.html)
    assert (left_note.mode, left_note.width, left_note.height) == (1, 800, 600)
    assert left_note.flags == 3
    assert (right_note.mode, right_note.width, right_note.height) == (2, 0, 0)
    assert right_note.flags == 0
    first = display(ui, left)
    opener = route_from(first.bytes)
    other_route = route_from(display(ui, right).bytes)
    assert len({left, right, opener, other_route}) == 4

    denied(other, "ViewSendRequest", session=left, to="work", bytes=b"x")
    denied(other, "ViewCreditRequest", subscriptionId=subscription, session=left,
           bytes=16, creditId=first.creditId)
    with pytest.raises(RpcFailure) as exc:
        send(ui, left, "unknown/card", b"x")
    assert exc.value.kind == "invalid_request"
    with pytest.raises(RpcFailure) as exc:
        send(ui, left, payload=b"\0" * (MESSAGE_MAX + 1))
    assert exc.value.kind == "invalid_request"

    send(ui, left, payload=b"\1")
    extra = route_from(display(ui, right).bytes)
    send(ui, left, payload=b"\2")
    dead = route_from(display(ui, right).bytes)
    assert len({opener, other_route, extra, dead}) == 4
    send(ui, left)
    reply = bytes(display(ui, right).bytes)
    assert route_from(reply[:16]) in {opener, extra}
    assert reply[16:] == b"\0"

    send(ui, right, payload=b"\3")  # The opener closes from its idle thread.
    ui.wait_notification(lambda note: note.valueType == NotificationPayload.ViewClosed
                         and text(note.value.session) == left, timeout=15)
    seen = {route_from(display(ui, right).bytes) for _ in range(2)}
    assert seen == {opener, extra}
    send(ui, right, payload=b"\xff")
    assert bytes(display(ui, right).bytes) == uuid.UUID(other_route).bytes + b"\xff"
    assert not any(
        (note.valueType == NotificationPayload.ViewClosed and text(note.value.session) == left)
        or (note.valueType == NotificationPayload.DisplayUpdated and text(note.value.display.session) == left)
        for note in ui.notifications.copy())
    send(ui, right, payload=b"\4")  # The serving thread stops and the run ends.
    ui.wait_notification(lambda note: note.valueType == NotificationPayload.ViewClosed
                         and text(note.value.session) == right, timeout=15)
    assert wait_run(ui, run_id).state == RunState.succeeded
    assert wait_run_notification(other, run_id, timeout=15).state == RunState.succeeded
    assert not any(n.valueType in {NotificationPayload.ViewOpened, NotificationPayload.DisplayUpdated,
                                   NotificationPayload.ViewClosed}
                   for n in other.notifications.copy())


@pytest.mark.parametrize("disconnect", [False, True])
def test_display_waits_for_real_byte_credit_without_stalling_other_session(project, tmp_path, core_factory, disconnect):
    gate = tmp_path / "release"
    source = "#define RELEASE " + json.dumps(str(gate)) + r"""
#include <pthread.h>
#include <unistd.h>

static const tsugumi_effects *effects;
static void *host;
static tsugumi_view_session slow, fast;
static uint8_t bytes[TSUGUMI_MESSAGE_MAX];

static void *blast(void *unused) {
    (void)unused;
    for (uint8_t i = 1; i <= 12; ++i) {
        bytes[0] = i;
        if (effects->send(host, &slow, bytes, sizeof(bytes))) return NULL;
    }
    effects->send(host, &fast, (const uint8_t *)"drained", 7);
    return NULL;
}

int tsugumi_main(const tsugumi_call *call, tsugumi_bytes *result) {
    effects = call->effects;
    host = call->host;
    tsugumi_route route;
    if (effects->view_open(host, "page", &(tsugumi_view_options){0, 0, 0, 0, 0, 0}, &route, &slow) ||
        effects->view_open(host, "other", &(tsugumi_view_options){0, 0, 0, 0, 0, 0}, &route, &fast))
        return 1;
    pthread_t thread;
    if (pthread_create(&thread, NULL, blast, NULL)) return 2;
    while (access(RELEASE, F_OK)) usleep(1000);
    effects->send(host, &fast, (const uint8_t *)"ready", 5);
    pthread_join(thread, NULL);
    // Keep the views open until the presenters have consumed the burst.
    while (access(RELEASE, F_OK) == 0) usleep(1000);
    return write_result(call, result, result_bytes, sizeof(result_bytes));
}
"""
    daemon, ui, _, subscription = setup(core_factory, project, tmp_path, source,
                                        view_names=("page", "other"))
    peer = daemon.connect(client=Client.MacOS)
    peer_subscription = text(peer.open().subscriptionId)
    run_id = run(ui)
    slow, fast = (text(open_view(ui).session) for _ in range(2))
    assert [text(open_view(peer).session) for _ in range(2)] == [slow, fast]
    first, second = display(ui, slow), display(ui, slow)
    held = [display(peer, slow), display(peer, slow)]
    for expected, (update, copy) in enumerate(zip((first, second), held), 1):
        assert len(update.bytes) == len(copy.bytes) == MESSAGE_MAX
        assert update.bytes[0] == copy.bytes[0] == expected
        return_credit(ui, subscription, update)
    return_credit(ui, subscription, first)  # A credit ID can only be returned once.
    peer.call("ViewCreditRequest", subscriptionId=peer_subscription, session=fast,
              bytes=MESSAGE_MAX, creditId=held[0].creditId)
    peer.call("ViewCreditRequest", subscriptionId=peer_subscription, session=slow,
              bytes=1, creditId=held[0].creditId)
    # The fast presenter can consume frames already buffered by the relay.
    # The worker cannot finish its burst while the other presenter holds credit.
    third = display(ui, slow)
    assert len(third.bytes) == MESSAGE_MAX and third.bytes[0] == 3
    return_credit(ui, subscription, third)
    gate.touch()
    for presenter in (ui, peer):
        assert bytes(display(presenter, fast).bytes) == b"ready"

    def drain(presenter, sub, start):
        for expected in range(start, 13):
            update = display(presenter, slow)
            assert len(update.bytes) == MESSAGE_MAX and update.bytes[0] == expected
            return_credit(presenter, sub, update)
        assert bytes(display(presenter, fast).bytes) == b"drained"

    with ThreadPoolExecutor(max_workers=1) as executor:
        consuming = executor.submit(drain, ui, subscription, 4)
        with pytest.raises(TimeoutError):
            peer.wait_notification(lambda n: n.valueType == NotificationPayload.DisplayUpdated
                                   and text(n.value.display.session) in (slow, fast), timeout=0.5)
        if disconnect:
            peer.close()
        else:
            for update in held:
                return_credit(peer, peer_subscription, update)
            drain(peer, peer_subscription, 3)
        consuming.result(timeout=30)
    gate.unlink()
    assert wait_run(ui, run_id).state == RunState.succeeded


def test_another_process_of_the_run_can_take_over_a_window_after_its_opener_exits(
        project, tmp_path, core_factory):
    store = tmp_path / "store"
    store.mkdir()
    blob = store / "page.html"
    blob.write_text("<p>handoff</p>")
    capability = "#define CAPABILITY " + json.dumps(str(tmp_path / "session")) + "\n"
    opener = native_card(tmp_path / "opener", capability + r"""
#include <stdio.h>

int tsugumi_main(const tsugumi_call *call, tsugumi_bytes *result) {
    tsugumi_route route;
    tsugumi_view_session session;
    if (call->effects->view_open(call->host, "page", &(tsugumi_view_options){0, 0, 0, 0, 0, 0}, &route, &session))
        return 1;
    FILE *file = fopen(CAPABILITY, "wb");
    if (!file || fwrite(&session, sizeof(session), 1, file) != 1 || fclose(file))
        return 2;
    return write_result(call, result, result_bytes, sizeof(result_bytes));
}
""", [("out", b"opened")])
    successor_source = capability + r"""
#include <stdio.h>
#include <string.h>

int tsugumi_main(const tsugumi_call *call, tsugumi_bytes *result) {
    tsugumi_view_session session;
    FILE *file = fopen(CAPABILITY, "rb");
    if (!file || fread(&session, sizeof(session), 1, file) != 1 || fclose(file))
        return 1;
    tsugumi_route route;
    const int registered = call->effects->route_register(call->host, &session, &route);
#ifdef FOREIGN_PROJECT
    if (registered >= 0 || call->effects->send(call->host, &session, NULL, 0))
        return 2;
#else
    if (registered == TSUGUMI_VIEW_WINDOW_CLOSED)
        return write_result(call, result, result_bytes, sizeof(result_bytes));
    if (registered)
        return 2;
    if (call->effects->send(call->host, &session, (const uint8_t *)"registered", 10))
        return 3;
    tsugumi_view_event event;
    if (call->effects->recv(call->host, &event, 10000) || event.kind != 0 ||
        memcmp(&event.route, &route, sizeof(route)) ||
        memcmp(&event.session, &session, sizeof(session)) ||
        event.data.size != 1 || event.data.data[0] != 0xfe)
        return 4;
    if (call->effects->view_close(call->host, &session))
        return 5;
    if (call->effects->recv(call->host, &event, 10000) || event.kind != 1 ||
        memcmp(&event.route, &route, sizeof(route)))
        return 6;
#endif
    return write_result(call, result, result_bytes, sizeof(result_bytes));
}
"""
    successor = native_card(tmp_path / "successor", successor_source)
    remote_copy = native_card(tmp_path / "foreign-successor", "#define FOREIGN_PROJECT\n" + successor_source)
    env = {"TSUGUMI_MOCK_STORE": str(store)}
    ui = core_factory(mocked_builds=True, env=env).connect(client=Client.Web)
    graph = Project(project)
    settings = NATIVE_VIEW_SETTINGS
    graph.card("work", settings, outputs=NUMBER,
               plan=mock_plan([opener], views=[declaration(blob)]))
    graph.card("next", {**settings, "inputs": [{"name": "in"}]}, outputs=EMPTY_OUTPUTS,
               plan=mock_plan([successor]))
    graph.connect("work", "out", "next", "in").save(ui)
    ui.open()

    # The opener exits and the next Card of the same run takes the window over.
    run_id = run(ui, propagate=True)
    session = text(open_view(ui).session)
    ui.wait_notification(
        lambda note: note.valueType == NotificationPayload.ViewRecipientChanged
        and text(note.value.session) == session and text(note.value.path) == "work"
        and not note.value.registered, timeout=15)
    assert bytes(display(ui, session).bytes) == b"registered"

    # Another project's Card cannot use the session.
    foreign_project = tmp_path / "foreign"
    write_project(foreign_project)
    foreign_ui = core_factory(project_root=foreign_project, mocked_builds=True, env=env).connect(client=Client.Web)
    Project(foreign_project).card("work", settings, outputs=EMPTY_OUTPUTS,
                                  plan=mock_plan([remote_copy])).save(foreign_ui)
    foreign_ui.open()
    assert wait_run(foreign_ui, run(foreign_ui)).state == RunState.succeeded

    send(ui, session, "next", b"\xfe")
    ui.wait_notification(lambda note: note.valueType == NotificationPayload.ViewClosed
                         and text(note.value.session) == session, timeout=15)
    assert wait_run(ui, run_id).state == RunState.succeeded
    # A later Card can treat a closed session as a clean handoff end.
    graph.card("later", settings, outputs=EMPTY_OUTPUTS, plan=mock_plan([successor])).save(ui)
    assert wait_run(ui, run(ui, "later")).state == RunState.succeeded


def test_card_path_and_broadcast_reach_each_registered_process(project, tmp_path, core_factory):
    store = tmp_path / "store"
    store.mkdir()
    blob = store / "page.html"
    blob.write_text("<p>fanout</p>")
    capability = "#define SESSION_FILE " + json.dumps(str(tmp_path / "session")) + "\n"
    source = capability + r"""
#include <pthread.h>
#include <stdio.h>

#ifdef OPENER
static const tsugumi_effects *opener_effects;
static void *opener_host;
static tsugumi_view_session opener_session;

static void *receive_broadcast(void *unused) {
    (void)unused;
    tsugumi_view_event event;
    if (opener_effects->recv(opener_host, &event, 15000) == 0 && event.kind == 0 &&
        event.data.size == 1 && event.data.data[0] == '*')
        opener_effects->send(opener_host, &opener_session, (const uint8_t *)"o*", 2);
    return NULL;
}
#endif

int tsugumi_main(const tsugumi_call *call, tsugumi_bytes *result) {
    const tsugumi_effects *effects = call->effects;
    void *host = call->host;
    tsugumi_view_session session;
    tsugumi_route route;
#ifdef OPENER
    if (effects->view_open(host, "page", &(tsugumi_view_options){0, 0, 0, 0, 0, 0}, &route, &session))
        return 1;
    FILE *file = fopen(SESSION_FILE, "wb");
    if (!file || fwrite(&session, sizeof(session), 1, file) != 1 || fclose(file))
        return 2;
#else
    FILE *file = fopen(SESSION_FILE, "rb");
    if (!file || fread(&session, sizeof(session), 1, file) != 1 || fclose(file))
        return 2;
    if (effects->route_register(host, &session, &route))
        return 3;
#endif
    const uint8_t marker = MARKER;
    if (effects->send(host, &session, &marker, 1))
        return 4;
#ifdef OPENER
    opener_effects = effects;
    opener_host = host;
    opener_session = session;
    pthread_t thread;
    if (pthread_create(&thread, NULL, receive_broadcast, NULL)) return 5;
    pthread_detach(thread);
#else
    const char expected[] = EXPECTED;
    for (size_t i = 0; i < sizeof(expected) - 1; ++i) {
        tsugumi_view_event event;
        if (effects->recv(host, &event, 15000) || event.kind != 0 ||
            event.data.size != 1 || event.data.data[0] != expected[i])
            return 5;
        const uint8_t reply[] = {marker, event.data.data[0]};
        if (effects->send(host, &session, reply, sizeof(reply)))
            return 6;
    }
#endif
    return write_result(call, result, result_bytes, sizeof(result_bytes));
}
"""
    def package(marker, expected, *, opener=False):
        defines = f"#define MARKER '{marker}'\n#define EXPECTED \"{expected}\"\n"
        if opener:
            defines += "#define OPENER\n"
        return native_card(tmp_path / marker, defines + source, [("out", b"o")] if opener else ())

    daemon = core_factory(mocked_builds=True, env={"TSUGUMI_MOCK_STORE": str(store)})
    ui = daemon.connect(client=Client.Web)
    graph = Project(project)
    graph.card("owner", {**NATIVE_VIEW_SETTINGS, "reuseWorker": True}, outputs=NUMBER,
               plan=mock_plan([package("o", "*", opener=True)], views=[declaration(blob)]))
    graph.card("work", {**NATIVE_VIEW_SETTINGS, "inputs": [{"name": "in"}]}, outputs=EMPTY_OUTPUTS,
               plan=mock_plan([package("a", "p*"), package("b", "p*")], execution_list=True))
    graph.card("idle", {"type": "trigger"})
    graph.connect("owner", "out", "work", "in").save(ui)
    ui.open()

    # The owner's resident process stays registered after its call returns,
    # while the run goes on with the Cards that register on its window.
    set_max_concurrency(ui, 2)
    batch = run(ui, "owner", propagate=True)
    session = text(open_view(ui).session)
    assert bytes(display(ui, session).bytes) == b"o"
    with pytest.raises(RpcFailure) as exc:
        send(ui, session, "idle", b"!")
    assert exc.value.kind == "invalid_request"
    assert {bytes(display(ui, session).bytes) for _ in range(2)} == {b"a", b"b"}
    send(ui, session, "work", b"p")
    assert {bytes(display(ui, session).bytes) for _ in range(2)} == {b"ap", b"bp"}
    send(ui, session, "*", b"*")
    assert {bytes(display(ui, session).bytes) for _ in range(3)} == {b"o*", b"a*", b"b*"}
    assert wait_run(ui, batch).state == RunState.succeeded


REPORT_OPEN = r"""
int tsugumi_main(const tsugumi_call *call, tsugumi_bytes *result) {
    tsugumi_view_session session;
    tsugumi_route route;
    if (call->effects->view_open(call->host, "page", &(tsugumi_view_options){0, 0, 0, 0, 0, 0}, &route, &session))
        return 1;
    uint8_t report[17] = {MARKER};
    memcpy(report + 1, route.bytes, sizeof(route.bytes));
    if (call->effects->send(call->host, &session, report, sizeof(report)))
        return 2;
    return write_result(call, result, result_bytes, sizeof(result_bytes));
}
"""
NUMBER = "table Number { value:long; } table Outputs { out:Number; } root_type Outputs;"


@pytest.mark.parametrize("labels", [["a", "b"], ["", ""], ["2", ""]])
def test_views_reuse_within_each_card_and_variant_in_a_batch(project, tmp_path, core_factory, labels):
    store = tmp_path / "store"
    store.mkdir()
    blob = store / "page.html"
    blob.write_text("<p>batch</p>")
    seed = native_card(tmp_path / "seed", STATIC_RESULT_ENTRY, [("out", b"seed")])
    variants = [
        native_card(tmp_path / label, f"#define MARKER '{label}'\n" + REPORT_OPEN)
        for label in ("a", "b")
    ]
    daemon = core_factory(mocked_builds=True, env={"TSUGUMI_MOCK_STORE": str(store)})
    ui = daemon.connect(client=Client.Web)
    graph = Project(project)
    graph.card("seed", NATIVE_VIEW_SETTINGS, outputs=NUMBER,
               plan=mock_plan([seed, seed], execution_list=True))
    for card in ("left", "right"):
        graph.card(card, {**NATIVE_VIEW_SETTINGS, "inputs": [{"name": "in"}]},
                   outputs=EMPTY_OUTPUTS, plan=mock_plan(
                       variants, views=[declaration(blob)], execution_list=True, labels=labels))
        graph.connect("seed", "out", card, "in")
    graph.save(ui)
    ui.open()

    set_max_concurrency(ui, 8)
    run_id = run(ui, "seed", propagate=True)
    status = wait_run(ui, run_id)
    assert status.state == RunState.succeeded, status.failure
    sessions = {}
    routes = set()
    for _ in range(4):
        opening = open_view(ui)
        session = text(opening.session)
        first, second = (bytes(display(ui, session).bytes) for _ in range(2))
        assert first[:1] == second[:1]
        key = (tuple(opening.card.segments), first[:1])
        assert key not in sessions
        sessions[key] = session
        routes.update((route_from(first[1:]), route_from(second[1:])))
    assert set(sessions) == {((card,), label) for card in (b"left", b"right") for label in (b"a", b"b")}
    assert len(set(sessions.values())) == 4
    assert len(routes) == 8
    assert not any(n.valueType == NotificationPayload.ViewOpened for n in ui.notifications.copy())


def test_feedback_loop_reuses_view_until_a_new_run(project, tmp_path, core_factory):
    store = tmp_path / "store"
    store.mkdir()
    blob = store / "page.html"
    blob.write_text("<p>feedback</p>")
    seed = native_card(tmp_path / "seed", STATIC_RESULT_ENTRY, [("out", b"seed")])
    work = native_card(tmp_path / "work", "#define MARKER 'w'\n" + REPORT_OPEN, [("out", b"next")])
    daemon = core_factory(mocked_builds=True, env={"TSUGUMI_MOCK_STORE": str(store)})
    ui = daemon.connect(client=Client.Web)
    graph = Project(project)
    graph.card("seed", NATIVE_VIEW_SETTINGS, outputs=NUMBER, plan=mock_plan([seed]))
    graph.card("merge", {"type": "merge", "maxRuns": 2,
                         "inputs": [{"name": "seed"}, {"name": "feedback"}]})
    graph.card("work", {**NATIVE_VIEW_SETTINGS, "maxRuns": 2, "inputs": [{"name": "in"}]},
               outputs=NUMBER, plan=mock_plan([work], views=[declaration(blob)]))
    graph.connect("seed", "out", "merge", "seed").connect("merge", "out", "work", "in")
    graph.connect("work", "out", "merge", "feedback").save(ui)
    ui.open()

    sessions = set()
    routes = set()
    for _ in range(2):
        run_id = run(ui, "seed", propagate=True)
        status = wait_run(ui, run_id)
        assert status.state == RunState.failed and status.failure.kind == FailureKind.execution_limit
        session = text(open_view(ui).session)
        sessions.add(session)
        for _ in range(2):
            report = bytes(display(ui, session).bytes)
            assert report[:1] == b"w"
            routes.add(route_from(report[1:]))
        assert not any(n.valueType == NotificationPayload.ViewOpened for n in ui.notifications.copy())
    assert len(sessions) == 2
    assert len(routes) == 4


def test_ui_connections_share_a_window_and_a_late_one_joins_at_the_next_open(
        project, tmp_path, core_factory):
    ready = tmp_path / "presented"
    release = tmp_path / "open-again"
    source = (
        f"#define READY {json.dumps(str(ready))}\n"
        f"#define RELEASE {json.dumps(str(release))}\n"
    ) + r"""
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int tsugumi_main(const tsugumi_call *call, tsugumi_bytes *result) {
    const tsugumi_effects *effects = call->effects;
    void *host = call->host;
    tsugumi_route first, second;
    tsugumi_view_session session, again;
    if (effects->view_open(host, "page", &(tsugumi_view_options){TSUGUMI_VIEW_WINDOW, 0, 0, 0, 0, 0}, &first, &session) ||
        effects->send(host, &session, (const uint8_t *)"early", 5))
        return 1;
    FILE *ready = fopen(READY, "w");
    if (!ready || fclose(ready)) return 2;
    while (access(RELEASE, F_OK)) {
        if (effects->cancelled(host)) return 2;
        usleep(1000);
    }
    if (effects->view_open(host, "page", &(tsugumi_view_options){TSUGUMI_VIEW_WINDOW, 0, 0, 0, 0, 0}, &second, &again) ||
        memcmp(&session, &again, sizeof(session)) ||
        effects->send(host, &session, (const uint8_t *)"late", 4))
        return 3;
    tsugumi_view_event event;
    if (effects->recv(host, &event, 15000) || event.kind != 0 ||
        event.data.size != 1 || event.data.data[0] != '!' ||
        effects->send(host, &session, (const uint8_t *)"final", 5))
        return 4;
    return write_result(call, result, result_bytes, sizeof(result_bytes));
}
"""
    store = tmp_path / "store"
    store.mkdir()
    blob = store / "page.html"
    blob.write_text("<p>shared</p>")
    package = native_card(tmp_path / "package", source)
    daemon = core_factory(mocked_builds=True, env={"TSUGUMI_MOCK_STORE": str(store)})
    mac = daemon.connect(client=Client.MacOS)
    web = daemon.connect(websocket=True, client=Client.Web)
    Project(project).card("work", {**NATIVE_VIEW_SETTINGS, "timeoutSeconds": 45}, outputs=EMPTY_OUTPUTS,
                          plan=mock_plan([package], views=[declaration(blob)])).save(mac)
    mac.open()
    web.open()
    run_id = run(mac)

    # Every UI connection presents the window and receives its messages.
    session = text(open_view(mac).session)
    assert text(open_view(web).session) == session
    assert bytes(display(mac, session).bytes) == b"early"
    assert bytes(display(web, session).bytes) == b"early"
    deadline = time.monotonic() + 15
    while not ready.exists() and time.monotonic() < deadline:
        time.sleep(0.01)
    assert ready.exists()

    # A UI that opens the project later sees neither the window nor its
    # earlier messages until the next view_open, and a UI that leaves ends
    # nothing.
    late = daemon.connect(websocket=True, client=Client.Web)
    late.open()
    web.close()
    release.touch()
    assert text(open_view(late).session) == session
    assert bytes(display(late, session).bytes) == b"late"
    assert bytes(display(mac, session).bytes) == b"late"
    assert not any(n.valueType == NotificationPayload.DisplayUpdated
                   for n in late.notifications.copy())
    # Leaving ended nothing; the end of the run closes the window in every UI.
    assert not any(n.valueType == NotificationPayload.ViewClosed
                   for n in [*mac.notifications.copy(), *late.notifications.copy()])
    send(late, session, payload=b"!")
    for ui in (mac, late):
        first = ui.wait_notification(lambda note: note.valueType in (NotificationPayload.DisplayUpdated,
                                                                    NotificationPayload.ViewClosed), timeout=15)
        assert first.valueType == NotificationPayload.DisplayUpdated
        assert bytes(first.value.display.bytes) == b"final"
        ui.wait_notification(lambda note: note.valueType == NotificationPayload.ViewClosed
                             and text(note.value.session) == session, timeout=15)
    assert wait_run(mac, run_id).state == RunState.succeeded
    assert not any(n.valueType == NotificationPayload.ViewOpened
                   for n in [*mac.notifications.copy(), *late.notifications.copy()])
