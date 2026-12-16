"""
ToonChat E2EE Relay Server (Privacy-by-Design)

- Stores only public keys, opt-in directory entries, blocklists, and
  ephemeral encrypted message envelopes until ACKed (or TTL expires).
- Verifies Ed25519 signatures on every mutating/inbox request.
- Never sees plaintext messages, contact lists, or private keys.
- Forgets users it has not seen for USER_TTL_DAYS (30): a Toon checks its inbox every few
  seconds, so a user that stays away that long is gone (reinstalled with a new id, or the
  Toon is off). Its waiting messages go too; senders then get "recipient not registered"
  and ToonChat shows the chat as no longer active. A Toon that comes back registers again
  with the same id. Blocks other users set against it are kept.
"""

from __future__ import annotations

import hashlib
import os
import re
import sqlite3
import time
from contextlib import contextmanager
from typing import Iterator

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey
from fastapi import FastAPI, HTTPException, Query
from pydantic import BaseModel, Field

DB_PATH = os.environ.get("TOONCHAT_DB", "/data/toonchat.db")
MAX_SKEW_S = 300
MSG_TTL_S = 7 * 86400
MAX_INBOX_PER_USER = 200
MAX_CT_HEX = 8192  # ~4 KB ciphertext
USER_TTL_S = int(os.environ.get("TOONCHAT_USER_TTL_DAYS", "30")) * 86400
SEEN_EVERY_S = 3600          # last_seen is written at most once an hour per user
PURGE_EVERY_S = 600          # inactive users are looked for at most every 10 minutes
_last_purge = 0

ID_RE = re.compile(r"^TC-[0-9A-F]{4}-[0-9A-F]{4}$")
HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
HEX128_RE = re.compile(r"^[0-9a-f]{128}$")
HEX48_RE = re.compile(r"^[0-9a-f]{48}$")
HEX32_RE = re.compile(r"^[0-9a-f]{32}$")
HEX_ANY_RE = re.compile(r"^[0-9a-f]+$")
MSG_ID_RE = re.compile(r"^[A-Za-z0-9_-]{8,64}$")

app = FastAPI(title="ToonChat E2EE Relay", version="1.0.0")


def init_db(db_path: str = DB_PATH) -> None:
    os.makedirs(os.path.dirname(db_path) or ".", exist_ok=True)
    with sqlite3.connect(db_path) as conn:
        conn.execute("PRAGMA journal_mode=WAL;")
        conn.execute(
            """
            CREATE TABLE IF NOT EXISTS users (
                id TEXT PRIMARY KEY,
                ed_pk TEXT NOT NULL,
                x_pk TEXT NOT NULL,
                discoverable INTEGER NOT NULL DEFAULT 0,
                nickname TEXT NOT NULL DEFAULT '',
                updated_at INTEGER NOT NULL
            )
            """
        )
        conn.execute(
            """
            CREATE TABLE IF NOT EXISTS messages (
                msg_id TEXT NOT NULL,
                recipient_id TEXT NOT NULL,
                sender_id TEXT NOT NULL,
                eph_pk TEXT NOT NULL,
                nonce TEXT NOT NULL,
                ct TEXT NOT NULL,
                mac TEXT NOT NULL,
                ts INTEGER NOT NULL,
                sig TEXT NOT NULL,
                created_at INTEGER NOT NULL,
                PRIMARY KEY (recipient_id, msg_id)
            )
            """
        )
        cols = [r[1] for r in conn.execute("PRAGMA table_info(users)")]
        if "last_seen" not in cols:
            # Older databases: the 30 days start now. Not from updated_at: a Toon only
            # registers on start, and one running for months would be removed at once.
            conn.execute("ALTER TABLE users ADD COLUMN last_seen INTEGER NOT NULL DEFAULT 0")
            conn.execute("UPDATE users SET last_seen = ?", (int(time.time()),))
        conn.execute(
            """
            CREATE TABLE IF NOT EXISTS blocks (
                owner_id TEXT NOT NULL,
                blocked_id TEXT NOT NULL,
                created_at INTEGER NOT NULL,
                PRIMARY KEY (owner_id, blocked_id)
            )
            """
        )
        conn.commit()


@contextmanager
def get_db() -> Iterator[sqlite3.Connection]:
    conn = sqlite3.connect(DB_PATH, timeout=10)
    conn.row_factory = sqlite3.Row
    try:
        yield conn
    finally:
        conn.close()


@app.on_event("startup")
def on_startup() -> None:
    init_db(DB_PATH)


def derive_id(ed_pk_hex: str) -> str:
    digest = hashlib.blake2b(bytes.fromhex(ed_pk_hex), digest_size=32).digest()
    h = digest[:4].hex().upper()
    return f"TC-{h[:4]}-{h[4:8]}"


def check_ts(ts: int) -> None:
    now = int(time.time())
    if abs(now - ts) > MAX_SKEW_S:
        raise HTTPException(status_code=401, detail="timestamp out of range")


def verify_sig(ed_pk_hex: str, sig_hex: str, message: str) -> None:
    if not HEX64_RE.match(ed_pk_hex) or not HEX128_RE.match(sig_hex):
        raise HTTPException(status_code=400, detail="invalid key or signature hex")
    try:
        pub = Ed25519PublicKey.from_public_bytes(bytes.fromhex(ed_pk_hex))
        pub.verify(bytes.fromhex(sig_hex), message.encode("utf-8"))
    except (InvalidSignature, ValueError):
        raise HTTPException(status_code=401, detail="invalid signature")


def purge_expired(conn: sqlite3.Connection) -> None:
    cutoff = int(time.time()) - MSG_TTL_S
    conn.execute("DELETE FROM messages WHERE created_at < ?", (cutoff,))
    purge_inactive(conn)


def delete_user(conn: sqlite3.Connection, user_id: str) -> None:
    """A user and what is waiting for or from it, and its own blocks (blocks against it stay)."""
    conn.execute("DELETE FROM messages WHERE recipient_id = ? OR sender_id = ?", (user_id, user_id))
    conn.execute("DELETE FROM blocks WHERE owner_id = ?", (user_id,))
    conn.execute("DELETE FROM users WHERE id = ?", (user_id,))


def purge_inactive(conn: sqlite3.Connection, force: bool = False) -> int:
    global _last_purge
    now = int(time.time())
    if not force and now - _last_purge < PURGE_EVERY_S:
        return 0
    _last_purge = now
    ids = [r[0] for r in conn.execute("SELECT id FROM users WHERE last_seen < ?", (now - USER_TTL_S,))]
    for uid in ids:
        delete_user(conn, uid)
    return len(ids)


def touch_seen(conn: sqlite3.Connection, user_id: str) -> None:
    now = int(time.time())
    conn.execute(
        "UPDATE users SET last_seen = ? WHERE id = ? AND last_seen < ?",
        (now, user_id, now - SEEN_EVERY_S),
    )


class RegisterReq(BaseModel):
    id: str
    ed_pk: str
    x_pk: str
    discoverable: int = 0
    nickname: str = Field(default="", max_length=32)
    ts: int
    sig: str


class SendReq(BaseModel):
    sender_id: str
    recipient_id: str
    msg_id: str
    eph_pk: str
    nonce: str
    ct: str
    mac: str
    ts: int
    sig: str


class SignedUserReq(BaseModel):
    id: str
    ts: int
    sig: str


class AckReq(BaseModel):
    id: str
    msg_id: str
    ts: int
    sig: str


class BlockReq(BaseModel):
    id: str
    target_id: str
    action: str
    ts: int
    sig: str


@app.get("/health")
def health() -> dict:
    return {"ok": True}


@app.post("/v1/register")
def register(req: RegisterReq) -> dict:
    check_ts(req.ts)
    if not ID_RE.match(req.id) or not HEX64_RE.match(req.ed_pk) or not HEX64_RE.match(req.x_pk):
        raise HTTPException(status_code=400, detail="invalid id or keys")
    if derive_id(req.ed_pk) != req.id:
        raise HTTPException(status_code=400, detail="id does not match ed_pk")

    disc = 1 if req.discoverable else 0
    nick = req.nickname.strip() if disc else ""
    if any(ch in nick for ch in "\r\n:"):
        raise HTTPException(status_code=400, detail="invalid nickname")

    msg = f"register:{req.id}:{req.ed_pk}:{req.x_pk}:{disc}:{nick}:{req.ts}"
    verify_sig(req.ed_pk, req.sig, msg)

    now = int(time.time())
    with get_db() as conn:
        conn.execute(
            """
            INSERT INTO users (id, ed_pk, x_pk, discoverable, nickname, updated_at, last_seen)
            VALUES (?, ?, ?, ?, ?, ?, ?)
            ON CONFLICT(id) DO UPDATE SET
                ed_pk = excluded.ed_pk,
                x_pk = excluded.x_pk,
                discoverable = excluded.discoverable,
                nickname = excluded.nickname,
                updated_at = excluded.updated_at,
                last_seen = excluded.last_seen
            """,
            (req.id, req.ed_pk, req.x_pk, disc, nick, now, now),
        )
        conn.commit()
    return {"ok": True, "id": req.id, "discoverable": disc}


@app.get("/v1/key/{user_id}")
def get_key(user_id: str) -> dict:
    if not ID_RE.match(user_id):
        raise HTTPException(status_code=400, detail="invalid user_id")
    with get_db() as conn:
        if purge_inactive(conn):
            conn.commit()
        row = conn.execute(
            "SELECT id, ed_pk, x_pk, discoverable, nickname FROM users WHERE id = ?",
            (user_id,),
        ).fetchone()
    if not row:
        raise HTTPException(status_code=404, detail="user not found")
    return {
        "id": row["id"],
        "ed_pk": row["ed_pk"],
        "x_pk": row["x_pk"],
        "nickname": row["nickname"] if row["discoverable"] else "",
    }


@app.get("/v1/directory")
def directory(q: str = Query(default="", max_length=32)) -> dict:
    term = f"%{q.strip()}%"
    with get_db() as conn:
        rows = conn.execute(
            """
            SELECT id, nickname, ed_pk, x_pk
            FROM users
            WHERE discoverable = 1
              AND nickname != ''
              AND (nickname LIKE ? COLLATE NOCASE OR id LIKE ? COLLATE NOCASE)
            ORDER BY updated_at DESC
            LIMIT 30
            """,
            (term, term),
        ).fetchall()
    return {
        "users": [
            {"id": r["id"], "nickname": r["nickname"], "ed_pk": r["ed_pk"], "x_pk": r["x_pk"]}
            for r in rows
        ]
    }


@app.post("/v1/send")
def send_message(req: SendReq) -> dict:
    check_ts(req.ts)
    if (
        not ID_RE.match(req.sender_id)
        or not ID_RE.match(req.recipient_id)
        or not MSG_ID_RE.match(req.msg_id)
        or not HEX64_RE.match(req.eph_pk)
        or not HEX48_RE.match(req.nonce)
        or not HEX32_RE.match(req.mac)
        or not req.ct
        or len(req.ct) > MAX_CT_HEX
        or len(req.ct) % 2 != 0
        or not HEX_ANY_RE.match(req.ct)
    ):
        raise HTTPException(status_code=400, detail="invalid envelope format")

    with get_db() as conn:
        purge_inactive(conn)          # a recipient gone for 30 days answers "not registered"
        sender = conn.execute("SELECT ed_pk FROM users WHERE id = ?", (req.sender_id,)).fetchone()
        if not sender:
            raise HTTPException(status_code=404, detail="sender not registered")
        recip = conn.execute("SELECT id FROM users WHERE id = ?", (req.recipient_id,)).fetchone()
        if not recip:
            raise HTTPException(status_code=404, detail="recipient not registered")

        canonical = (
            f"send:{req.sender_id}:{req.recipient_id}:{req.msg_id}:"
            f"{req.eph_pk}:{req.nonce}:{req.ct}:{req.mac}:{req.ts}"
        )
        verify_sig(sender["ed_pk"], req.sig, canonical)
        touch_seen(conn, req.sender_id)

        blocked = conn.execute(
            "SELECT 1 FROM blocks WHERE owner_id = ? AND blocked_id = ?",
            (req.recipient_id, req.sender_id),
        ).fetchone()
        if blocked:
            raise HTTPException(status_code=403, detail="blocked")

        purge_expired(conn)
        cnt = conn.execute(
            "SELECT COUNT(*) AS c FROM messages WHERE recipient_id = ?",
            (req.recipient_id,),
        ).fetchone()["c"]
        if cnt >= MAX_INBOX_PER_USER:
            raise HTTPException(status_code=429, detail="recipient inbox full")

        conn.execute(
            """
            INSERT OR IGNORE INTO messages
                (msg_id, recipient_id, sender_id, eph_pk, nonce, ct, mac, ts, sig, created_at)
            VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
            """,
            (
                req.msg_id,
                req.recipient_id,
                req.sender_id,
                req.eph_pk,
                req.nonce,
                req.ct,
                req.mac,
                req.ts,
                req.sig,
                int(time.time()),
            ),
        )
        conn.commit()
    return {"ok": True, "msg_id": req.msg_id}


@app.post("/v1/inbox")
def get_inbox(req: SignedUserReq) -> dict:
    check_ts(req.ts)
    if not ID_RE.match(req.id):
        raise HTTPException(status_code=400, detail="invalid id")
    with get_db() as conn:
        user = conn.execute("SELECT ed_pk FROM users WHERE id = ?", (req.id,)).fetchone()
        if not user:
            raise HTTPException(status_code=404, detail="user not registered")
        verify_sig(user["ed_pk"], req.sig, f"inbox:{req.id}:{req.ts}")
        touch_seen(conn, req.id)
        purge_expired(conn)
        conn.commit()
        rows = conn.execute(
            """
            SELECT m.msg_id, m.sender_id, m.eph_pk, m.nonce, m.ct, m.mac, m.ts, m.sig
            FROM messages m
            LEFT JOIN blocks b ON b.owner_id = m.recipient_id AND b.blocked_id = m.sender_id
            WHERE m.recipient_id = ? AND b.blocked_id IS NULL
            ORDER BY m.created_at ASC
            LIMIT 50
            """,
            (req.id,),
        ).fetchall()
    return {
        "messages": [
            {
                "msg_id": r["msg_id"],
                "sender_id": r["sender_id"],
                "eph_pk": r["eph_pk"],
                "nonce": r["nonce"],
                "ct": r["ct"],
                "mac": r["mac"],
                "ts": r["ts"],
                "sig": r["sig"],
            }
            for r in rows
        ]
    }


@app.post("/v1/ack")
def ack_message(req: AckReq) -> dict:
    check_ts(req.ts)
    if not ID_RE.match(req.id) or not MSG_ID_RE.match(req.msg_id):
        raise HTTPException(status_code=400, detail="invalid id or msg_id")
    with get_db() as conn:
        user = conn.execute("SELECT ed_pk FROM users WHERE id = ?", (req.id,)).fetchone()
        if not user:
            raise HTTPException(status_code=404, detail="user not registered")
        verify_sig(user["ed_pk"], req.sig, f"ack:{req.id}:{req.msg_id}:{req.ts}")
        touch_seen(conn, req.id)
        conn.execute(
            "DELETE FROM messages WHERE recipient_id = ? AND msg_id = ?",
            (req.id, req.msg_id),
        )
        conn.commit()
    return {"ok": True}


@app.post("/v1/block")
def block_user(req: BlockReq) -> dict:
    check_ts(req.ts)
    if not ID_RE.match(req.id) or not ID_RE.match(req.target_id) or req.action not in ("block", "unblock"):
        raise HTTPException(status_code=400, detail="invalid block request")
    with get_db() as conn:
        user = conn.execute("SELECT ed_pk FROM users WHERE id = ?", (req.id,)).fetchone()
        if not user:
            raise HTTPException(status_code=404, detail="user not registered")
        verify_sig(user["ed_pk"], req.sig, f"block:{req.id}:{req.target_id}:{req.action}:{req.ts}")
        touch_seen(conn, req.id)
        if req.action == "block":
            conn.execute(
                "INSERT OR IGNORE INTO blocks (owner_id, blocked_id, created_at) VALUES (?, ?, ?)",
                (req.id, req.target_id, int(time.time())),
            )
            conn.execute(
                "DELETE FROM messages WHERE recipient_id = ? AND sender_id = ?",
                (req.id, req.target_id),
            )
        else:
            conn.execute(
                "DELETE FROM blocks WHERE owner_id = ? AND blocked_id = ?",
                (req.id, req.target_id),
            )
        conn.commit()
    return {"ok": True}
