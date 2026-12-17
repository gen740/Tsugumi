"""Independent Python/OpenSSL TLS clients for the black-box worker scenarios."""
import base64
import os
import socket
import ssl
import subprocess
import threading
from pathlib import Path


def identity(directory, name="client"):
    directory = Path(directory)
    directory.mkdir(mode=0o700, parents=True, exist_ok=True)
    key, cert = directory / (name + ".key"), directory / (name + ".crt")
    env = {**os.environ, "OPENSSL_CONF": "/dev/null"}
    subprocess.run(["openssl", "req", "-x509", "-newkey", "ED25519", "-nodes", "-days", "3650",
                    "-subj", "/CN=Tsugumi test peer", "-keyout", str(key), "-out", str(cert)],
                   env=env, check=True, capture_output=True)
    pem = directory / (name + ".pem")
    pem.write_bytes(key.read_bytes() + cert.read_bytes())
    pem.chmod(0o600)
    key.unlink()
    cert.unlink()
    return pem


def public_key(pem):
    der = subprocess.check_output(["openssl", "pkey", "-in", str(pem), "-pubout", "-outform", "DER"],
                                  stderr=subprocess.DEVNULL)
    return "ed25519:" + base64.b64encode(der).decode("ascii")


def client_context(client_pem, worker_pem):
    # Python has no SPKI verification callback. This independent test client
    # trusts only the fixture's exact self-signed certificate, not a CA bundle.
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    context.check_hostname = False
    context.verify_mode = ssl.CERT_REQUIRED
    context.minimum_version = ssl.TLSVersion.TLSv1_3
    context.maximum_version = ssl.TLSVersion.TLSv1_3
    context.load_verify_locations(cafile=str(worker_pem))
    context.load_cert_chain(str(client_pem))
    return context


class OldWorker:
    """A worker that advertises a different contract in its probe reply."""

    revision = "0ld0rev"

    def __init__(self, root):
        self.identity = identity(root, "old-worker")
        self.public_key = public_key(self.identity)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.minimum_version = context.maximum_version = ssl.TLSVersion.TLSv1_3
        context.load_cert_chain(str(self.identity))
        self.stopping = threading.Event()
        self.listener = socket.create_server(("127.0.0.1", 0))
        self.port = self.listener.getsockname()[1]
        self.thread = threading.Thread(target=self.serve, args=(context,), daemon=True)
        self.thread.start()

    def serve(self, context):
        from harness import remote_worker as R

        while True:
            try:
                peer, _ = self.listener.accept()
            except OSError:
                return
            with peer:
                if self.stopping.is_set():
                    return
                try:
                    with context.wrap_socket(peer, server_side=True) as secure, secure.makefile("rwb") as stream:
                        assert R.read(stream).payload.bodyType == R.RequestBody.ProbeRequest
                        caps = R.CapabilitiesT(serverId="f" * 64, nativeSystem="x86_64-linux",
                                               systems=["x86_64-linux"], maxJobs=1,
                                               workerContract=R.WORKER_CONTRACT + 1, revision=self.revision)
                        stream.write(R.frame(R.reply(R.ReplyBody.Capabilities, caps)))
                        stream.flush()
                except (OSError, EOFError, AssertionError):
                    pass

    def close(self):
        # Wake accept portably. macOS rejects shutdown on a listening socket.
        self.stopping.set()
        with socket.create_connection(self.listener.getsockname()):
            self.thread.join()
        self.listener.close()
