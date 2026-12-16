import hashlib
import os
import time

import pytest
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat
from fastapi.testclient import TestClient

import app as srv


def make_identity():
    ed_sk = Ed25519PrivateKey.generate()
    ed_pk = ed_sk.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)
    x_sk = X25519PrivateKey.generate()
    x_pk = x_sk.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)
    uid = srv.derive_id(ed_pk.hex())
    return uid, ed_sk, ed_pk.hex(), x_sk, x_pk.hex()


@pytest.fixture()
def client(tmp_path, monkeypatch):
    db = str(tmp_path / "test.db")
    monkeypatch.setattr(srv, "DB_PATH", db)
    srv.init_db(db)
    return TestClient(srv.app)


def test_register_directory_send_ack_and_block(client):
    uid1, ed1, ed1_hex, x1, x1_hex = make_identity()
    uid2, ed2, ed2_hex, x2, x2_hex = make_identity()
    ts = int(time.time())

    # Register user 1 (private: discoverable=0)
    sig1 = ed1.sign(f"register:{uid1}:{ed1_hex}:{x1_hex}:0::{ts}".encode()).hex()
    r = client.post("/v1/register", json={
        "id": uid1, "ed_pk": ed1_hex, "x_pk": x1_hex,
        "discoverable": 0, "nickname": "Secret", "ts": ts, "sig": sig1,
    })
    assert r.status_code == 200

    # Register user 2 (opt-in directory: discoverable=1)
    sig2 = ed2.sign(f"register:{uid2}:{ed2_hex}:{x2_hex}:1:Woonkamer:{ts}".encode()).hex()
    r = client.post("/v1/register", json={
        "id": uid2, "ed_pk": ed2_hex, "x_pk": x2_hex,
        "discoverable": 1, "nickname": "Woonkamer", "ts": ts, "sig": sig2,
    })
    assert r.status_code == 200

    # Directory only lists discoverable users
    d = client.get("/v1/directory?q=").json()
    assert len(d["users"]) == 1
    assert d["users"][0]["id"] == uid2
    assert d["users"][0]["nickname"] == "Woonkamer"

    # User 1 sends E2EE message to User 2
    eph_sk = X25519PrivateKey.generate()
    eph_pk = eph_sk.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)
    shared = eph_sk.exchange(X25519PrivateKey.from_private_bytes(x2.private_bytes_raw()).public_key())
    key = hashlib.blake2b(shared + eph_pk + bytes.fromhex(x2_hex), digest_size=32).digest()
    nonce = os.urandom(24)
    msg_id = "msg_00000001"
    # Note: test uses standard ChaCha20-Poly1305 or opaque hex; relay only checks hex format & sig
    ct_hex = "deadbeef"
    mac_hex = "00" * 16
    s_sig = ed1.sign(
        f"send:{uid1}:{uid2}:{msg_id}:{eph_pk.hex()}:{nonce.hex()}:{ct_hex}:{mac_hex}:{ts}".encode()
    ).hex()
    r = client.post("/v1/send", json={
        "sender_id": uid1, "recipient_id": uid2, "msg_id": msg_id,
        "eph_pk": eph_pk.hex(), "nonce": nonce.hex(), "ct": ct_hex, "mac": mac_hex,
        "ts": ts, "sig": s_sig,
    })
    assert r.status_code == 200

    # User 2 fetches inbox and acks
    in_sig = ed2.sign(f"inbox:{uid2}:{ts}".encode()).hex()
    inbox = client.post("/v1/inbox", json={"id": uid2, "ts": ts, "sig": in_sig}).json()
    assert len(inbox["messages"]) == 1
    assert inbox["messages"][0]["ct"] == ct_hex

    ack_sig = ed2.sign(f"ack:{uid2}:{msg_id}:{ts}".encode()).hex()
    assert client.post("/v1/ack", json={"id": uid2, "msg_id": msg_id, "ts": ts, "sig": ack_sig}).status_code == 200
    assert client.post("/v1/inbox", json={"id": uid2, "ts": ts, "sig": in_sig}).json()["messages"] == []

    # User 2 blocks User 1 -> subsequent send returns 403
    blk_sig = ed2.sign(f"block:{uid2}:{uid1}:block:{ts}".encode()).hex()
    assert client.post("/v1/block", json={"id": uid2, "target_id": uid1, "action": "block", "ts": ts, "sig": blk_sig}).status_code == 200
    s_sig2 = ed1.sign(
        f"send:{uid1}:{uid2}:msg_00000002:{eph_pk.hex()}:{nonce.hex()}:{ct_hex}:{mac_hex}:{ts}".encode()
    ).hex()
    r = client.post("/v1/send", json={
        "sender_id": uid1, "recipient_id": uid2, "msg_id": "msg_00000002",
        "eph_pk": eph_pk.hex(), "nonce": nonce.hex(), "ct": ct_hex, "mac": mac_hex,
        "ts": ts, "sig": s_sig2,
    })
    assert r.status_code == 403


def _register(client, uid, ed, ed_hex, x_hex, ts):
    sig = ed.sign(f"register:{uid}:{ed_hex}:{x_hex}:0::{ts}".encode()).hex()
    r = client.post("/v1/register", json={
        "id": uid, "ed_pk": ed_hex, "x_pk": x_hex, "discoverable": 0, "nickname": "",
        "ts": ts, "sig": sig})
    assert r.status_code == 200


def test_inactive_user_is_removed_and_comes_back(client, monkeypatch):
    uid1, ed1, ed1_hex, _, x1_hex = make_identity()
    uid2, ed2, ed2_hex, _, x2_hex = make_identity()
    ts = int(time.time())
    _register(client, uid1, ed1, ed1_hex, x1_hex, ts)
    _register(client, uid2, ed2, ed2_hex, x2_hex, ts)

    # user 2 not seen for 31 days
    import sqlite3
    with sqlite3.connect(srv.DB_PATH) as conn:
        conn.execute("UPDATE users SET last_seen = ? WHERE id = ?", (ts - 31 * 86400, uid2))
    monkeypatch.setattr(srv, "_last_purge", 0)

    assert client.get(f"/v1/key/{uid2}").json()["detail"] == "user not found"
    assert client.get(f"/v1/key/{uid1}").status_code == 200

    # sending to it: "recipient not registered" (ToonChat shows the chat as no longer active)
    s_sig = ed1.sign(f"send:{uid1}:{uid2}:msg_00000009:{'a'*64}:{'b'*48}:abcd:{'c'*32}:{ts}".encode()).hex()
    r = client.post("/v1/send", json={
        "sender_id": uid1, "recipient_id": uid2, "msg_id": "msg_00000009",
        "eph_pk": "a" * 64, "nonce": "b" * 48, "ct": "abcd", "mac": "c" * 32, "ts": ts, "sig": s_sig})
    assert r.status_code == 404 and r.json()["detail"] == "recipient not registered"

    # its own inbox poll: "user not registered" -> the Toon registers again, same id
    in_sig = ed2.sign(f"inbox:{uid2}:{ts}".encode()).hex()
    assert client.post("/v1/inbox", json={"id": uid2, "ts": ts, "sig": in_sig}).json()["detail"] == "user not registered"
    _register(client, uid2, ed2, ed2_hex, x2_hex, ts)
    assert client.get(f"/v1/key/{uid2}").status_code == 200


def test_active_user_is_kept(client, monkeypatch):
    uid1, ed1, ed1_hex, _, x1_hex = make_identity()
    ts = int(time.time())
    _register(client, uid1, ed1, ed1_hex, x1_hex, ts)
    import sqlite3
    with sqlite3.connect(srv.DB_PATH) as conn:
        conn.execute("UPDATE users SET last_seen = ? WHERE id = ?", (ts - 29 * 86400, uid1))
    # an inbox poll refreshes last_seen (it is older than an hour)
    in_sig = ed1.sign(f"inbox:{uid1}:{ts}".encode()).hex()
    assert client.post("/v1/inbox", json={"id": uid1, "ts": ts, "sig": in_sig}).status_code == 200
    with sqlite3.connect(srv.DB_PATH) as conn:
        seen = conn.execute("SELECT last_seen FROM users WHERE id = ?", (uid1,)).fetchone()[0]
    assert seen >= ts
    monkeypatch.setattr(srv, "_last_purge", 0)
    assert client.get(f"/v1/key/{uid1}").status_code == 200


def test_old_database_gets_last_seen(tmp_path):
    import sqlite3
    db = str(tmp_path / "old.db")
    with sqlite3.connect(db) as conn:
        conn.execute("CREATE TABLE users (id TEXT PRIMARY KEY, ed_pk TEXT NOT NULL, x_pk TEXT NOT NULL, "
                     "discoverable INTEGER NOT NULL DEFAULT 0, nickname TEXT NOT NULL DEFAULT '', "
                     "updated_at INTEGER NOT NULL)")
        conn.execute("INSERT INTO users VALUES ('TC-0000-0001', 'a', 'b', 0, '', 1234)")
    srv.init_db(db)
    srv.init_db(db)   # twice: no error
    with sqlite3.connect(db) as conn:
        assert conn.execute("SELECT last_seen FROM users").fetchone()[0] >= int(time.time()) - 5
