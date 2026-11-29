"""A run's views end as pictures: the presenting UIs freeze them at run end and
the first picture the core receives is recorded with the run."""

import hashlib
import time

import pytest

from harness.fixtures import mock_plan
from harness.native_card import native_card
from harness.scenario import Project, run
from harness.views import EMPTY_OUTPUTS, NATIVE_VIEW_SETTINGS, declaration, display, open_view
from projects import wait_run
from Tsugumi.Data.RunState import RunState
from Tsugumi.RPC.NotificationPayload import NotificationPayload
from Tsugumi.RPC.RunRecordCategory import RunRecordCategory
from Tsugumi.Trace.Client import Client
from tsugumi_client import RpcFailure, new_id, text

PNG = b"\x89PNG\r\n\x1a\n"
FIRST = PNG + b"first picture"
SECOND = PNG + b"second picture"

# Opens a window, draws once and returns: the run's end closes the window.
OPEN_AND_RETURN = r"""
int tsugumi_main(const tsugumi_call *call, tsugumi_bytes *result) {
    const tsugumi_effects *effects = call->effects;
    void *host = call->host;
    tsugumi_route route;
    tsugumi_view_session session;
    if (effects->view_open(host, "page", TSUGUMI_VIEW_WINDOW, 0, 800, 600, &route, &session) ||
        effects->send(host, &session, (const uint8_t *)"frame", 5))
        return 1;
    return write_result(call, result, result_bytes, sizeof(result_bytes));
}
"""

# Closes its own window before it returns.
OPEN_AND_CLOSE = r"""
int tsugumi_main(const tsugumi_call *call, tsugumi_bytes *result) {
    const tsugumi_effects *effects = call->effects;
    void *host = call->host;
    tsugumi_route route;
    tsugumi_view_session session;
    if (effects->view_open(host, "page", TSUGUMI_VIEW_PANEL, 0, 0, 0, &route, &session) ||
        effects->view_close(host, &session))
        return 1;
    return write_result(call, result, result_bytes, sizeof(result_bytes));
}
"""


def setup(core_factory, project, tmp_path, source, settings=None):
    store = tmp_path / "store"
    store.mkdir()
    blob = store / "page.html"
    blob.write_text("<p>picture</p>")
    package = native_card(tmp_path / "package", source)
    daemon = core_factory(mocked_builds=True, env={"TSUGUMI_MOCK_STORE": str(store)})
    mac = daemon.connect(client=Client.MacOS)
    web = daemon.connect(websocket=True, client=Client.Web)
    Project(project).card("work", {**NATIVE_VIEW_SETTINGS, **(settings or {})}, outputs=EMPTY_OUTPUTS,
                          plan=mock_plan([package], views=[declaration(blob)])).save(mac)
    subscriptions = text(mac.open().subscriptionId), text(web.open().subscriptionId)
    return daemon, mac, web, subscriptions


def closed(client, session):
    return client.wait_notification(lambda n: n.valueType == NotificationPayload.ViewClosed
                                    and text(n.value.session) == session, timeout=15).value


def picture(client, subscription, session, png):
    return client.call("ViewPictureRequest", subscriptionId=subscription, session=session, png=png)


def test_run_end_freezes_views_and_keeps_the_first_picture(project, tmp_path, core_factory):
    daemon, mac, web, (mac_sub, web_sub) = setup(core_factory, project, tmp_path, OPEN_AND_RETURN)
    run_id = run(mac)
    session = text(open_view(mac).session)
    assert text(open_view(web).session) == session
    assert bytes(display(mac, session).bytes) == b"frame"
    for ui in (mac, web):
        note = closed(ui, session)
        assert (note.freeze, note.record) == (True, True)
    assert wait_run(mac, run_id).state == RunState.succeeded

    # Only a presenting subscription sends a picture, and only a PNG.
    other = daemon.connect()
    other.open()
    with pytest.raises(RpcFailure) as exc:
        picture(other, mac_sub, session, FIRST)
    assert exc.value.kind == "permission_denied"
    with pytest.raises(RpcFailure) as exc:
        picture(mac, mac_sub, session, b"not a png")
    assert exc.value.kind == "invalid_request"

    # The first picture wins; the next one is acknowledged and ignored.
    picture(mac, mac_sub, session, FIRST)
    picture(web, web_sub, session, SECOND)
    recorded = web.wait_notification(lambda n: n.valueType == NotificationPayload.ViewPictureRecorded,
                                     timeout=15).value
    assert (text(recorded.runId), text(recorded.session)) == (run_id, session)
    listed, = mac.call("RunViewPicturesRequest", runId=run_id).pictures
    assert text(listed.session) == session
    assert listed.card.segments == [b"work"]
    assert text(listed.name) == "page"
    assert (listed.implementationIndex, listed.implementationLabel) == (1, None)
    assert (listed.mode, listed.width, listed.height, listed.sizeBytes) == (1, 800, 600, len(FIRST))
    content = web.call("RunViewPictureReadRequest", runId=run_id, session=session)
    assert bytes(content.bytes) == FIRST
    assert text(content.name) == "page"
    assert text(content.hash) == hashlib.sha256(FIRST).hexdigest()
    assert content.eof

    # The pictures survive a restart, and deleting the category removes only them.
    daemon.restart()
    client = daemon.connect()
    client.open()
    assert len(client.call("RunViewPicturesRequest", runId=run_id).pictures) == 1
    client.call("RunCategoryDeleteRequest", runId=run_id, category=RunRecordCategory.Views, opId=new_id())
    assert not client.call("RunViewPicturesRequest", runId=run_id).pictures
    with pytest.raises(RpcFailure) as exc:
        client.call("RunViewPictureReadRequest", runId=run_id, session=session)
    assert exc.value.kind == "not_found"
    assert client.call("RunHistoryRequest").runs


def test_a_card_that_closes_its_view_leaves_no_picture(project, tmp_path, core_factory):
    _, mac, web, (mac_sub, _) = setup(core_factory, project, tmp_path, OPEN_AND_CLOSE)
    run_id = run(mac)
    session = text(open_view(mac).session)
    for ui in (mac, web):
        note = closed(ui, session)
        assert (note.freeze, note.record) == (False, False)
    assert wait_run(mac, run_id).state == RunState.succeeded
    picture(mac, mac_sub, session, FIRST)
    assert not mac.call("RunViewPicturesRequest", runId=run_id).pictures


def test_a_card_that_does_not_record_views_freezes_without_a_record(project, tmp_path, core_factory):
    _, mac, _, (mac_sub, _) = setup(core_factory, project, tmp_path, OPEN_AND_RETURN,
                                    settings={"recordViews": "off"})
    run_id = run(mac)
    session = text(open_view(mac).session)
    note = closed(mac, session)
    assert (note.freeze, note.record) == (True, False)
    assert wait_run(mac, run_id).state == RunState.succeeded
    picture(mac, mac_sub, session, FIRST)
    time.sleep(0.2)
    assert not mac.call("RunViewPicturesRequest", runId=run_id).pictures
    assert not any(n.valueType == NotificationPayload.ViewPictureRecorded
                   for n in mac.notifications.copy())
