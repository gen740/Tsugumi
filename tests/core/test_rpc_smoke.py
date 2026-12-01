
import pytest

from Tsugumi.Trace.Client import Client
from harness.document import document_fields, project_table
from tsugumi_client import change, new_id, text


@pytest.mark.parametrize("transport", ["unix", "websocket"])
def test_hello_open_save(daemon, transport):
    """A client can open an empty project and save its first change."""
    client = daemon.connect(websocket=transport == "websocket")
    snap_open = client.open()
    assert snap_open.seq == 1
    rev = snap_open.snapshot.rev
    assert rev == 0
    doc = document_fields(snap_open.snapshot.project)
    doc["name"] = "renamed"
    res = client.call("ProjectSaveRequest", baseRev=rev, opId=new_id(), origin="test",
                      changes=[change("SetProject", project=project_table(doc))])
    assert res.rev == 1 and res.delta.baseRev == 0


def test_several_uis_open_the_project(daemon):
    """Mac windows and Web tabs open one project together: they are one UI."""
    web = daemon.connect(websocket=True, client=Client.Web)
    mac = daemon.connect(client=Client.MacOS)
    other = daemon.connect(websocket=True, client=Client.Web)
    assert mac.open().seq == 1
    assert web.open().seq == 1
    assert other.open().seq == 1
    daemon.connect(client=Client.Host).open()
    assert mac.open().seq == 1
