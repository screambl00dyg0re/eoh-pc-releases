#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Checks that our patched shadNet (shadnet-eoh.patch) withstands what a stranger can send it. For a TRIAL server only
(it makes accounts and uses up the limits): deploy.sh starts one on its own ports, next to the live one.
  test-server-safety.py PORT UDP_PORT LOG IP1 IP2 [--old | --tls]
IP1 and IP2 are two addresses of this machine (not 127.x, which has no limits). --old: only shows which holes are open.
--tls: everything through the encrypted ports (PORT + 4, web PORT + 5), and what only those must withstand."""
import glob, http.client, json, os, socket, ssl, struct, subprocess, sys, time

PORT, UDP, LOG, IP1, IP2 = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3], sys.argv[4], sys.argv[5]
OLD, TLS = "--old" in sys.argv, "--tls" in sys.argv
LOGIN, TERMINATE, CREATE, RECORD_SCORE, SCORE_RANGE, SCORE_NPIDS, TOKEN = 0, 1, 2, 31, 34, 36, 39
CONTEXT, CREATE_ROOM, JOIN_ROOM, SEARCH_ROOM, SIGNALING, CONTEXT_STOP, SAVE = 100, 101, 102, 104, 105, 106, 201
OK, MALFORMED, INVALID_INPUT, TOO_SOON, ALREADY, NOT_FOUND = 0, 1, 3, 4, 6, 26
GAME, OTHER_GAME = b"NPWR09694_00", b"NPWR12997_00"
WEB = PORT + (5 if TLS else 2)
SIGN_IN = PORT + (4 if TLS else 0)
failures = 0


def check(name, good):
    global failures
    print(("PASS" if good else "OPEN" if OLD else "FAIL") + ": " + name, flush=True)
    failures += not good


def varint(n):
    out = b""
    while n > 127:
        out, n = out + bytes([n & 127 | 128]), n >> 7
    return out + bytes([n])


def message(**fields):  # f1="text" or bytes, a number, or a list of these: protobuf, with the server's size in front
    body = b""
    for k, values in fields.items():
        for v in values if isinstance(values, list) else [values]:
            v = v.encode() if isinstance(v, str) else v
            number = int(k[1:]) << 3
            body += varint(number) + varint(v) if isinstance(v, int) else varint(number | 2) + varint(len(v)) + v
    return struct.pack("<I", len(body)) + body


def fields(blob):  # {field number: [bytes values]} of a protobuf message
    out, i = {}, 0

    def number():
        nonlocal i
        value = shift = 0
        while True:
            b = blob[i]
            i += 1
            value |= (b & 127) << shift
            shift += 7
            if b < 128:
                return value

    while i < len(blob):
        key = number()
        value = number()
        if key & 7 == 2:
            value, i = blob[i:i + value], i + value
        out.setdefault(key >> 3, []).append(value)
    return out


def tls_context(newest=ssl.TLSVersion.TLSv1_3):
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    context.check_hostname, context.verify_mode = False, ssl.CERT_NONE  # the game checks the key: channel-test
    context.minimum_version = context.maximum_version = newest
    return context


def connect(port, ip):
    return socket.create_connection((IP1, port), 5, (ip, 0))


class Client:
    def __init__(self, ip=IP1):
        self.s = connect(SIGN_IN, ip)
        self.s.settimeout(5)
        if TLS:
            self.s = tls_context().wrap_socket(self.s)
        self.packet()  # ServerInfo

    def exactly(self, n):
        out = b""
        while len(out) < n:
            part = self.s.recv(n - len(out))
            if not part:
                raise ConnectionError("closed")
            out += part
        return out

    def packet(self):
        kind, command, size, number = struct.unpack("<BHIQ", self.exactly(15))
        return kind, command, self.exactly(size - 15)

    def send(self, command, payload):
        self.s.sendall(struct.pack("<BHIQ", 0, command, 15 + len(payload), 1) + payload)

    def ask(self, command, payload):
        self.send(command, payload)
        while True:
            kind, answered, body = self.packet()
            if kind == 1 and answered == command:
                return body[0], body[5:]

    def closed(self, within):
        self.s.settimeout(within)
        try:
            while self.s.recv(4096):
                pass
            return True
        except socket.timeout:
            return False
        except OSError:
            return True


def create(name, ip=IP1):
    return Client(ip).ask(CREATE, message(f1=name, f2="password-" + name, f4=name + "@eoh-pc.local"))[0]


def login(name, ip=IP1, password=None):
    c = Client(ip)
    c.error, reply = c.ask(LOGIN, message(f1=name, f2=password or "password-" + name))
    c.token = fields(reply).get(1000, [b""])[0] if c.error == OK else b""
    return c


def busy():
    """How much of one processor the server uses now, 0 to 1."""
    exe = os.path.join(os.path.dirname(LOG), "shadnet")
    def program(p):
        try:
            return os.readlink(p)
        except OSError:
            return ""
    pid = next((p.split("/")[2] for p in glob.glob("/proc/[0-9]*/exe") if program(p) == exe), None)

    def used():
        if os.name == "nt":  # trial-pc.sh
            return float(subprocess.check_output(["powershell", "-NoProfile", "-Command", "(Get-Process shadnet-trial-%d).CPU" % PORT]))
        return sum(map(int, open("/proc/%s/stat" % pid).read().rsplit(")", 1)[1].split()[11:13])) / os.sysconf("SC_CLK_TCK")
    before = used()
    time.sleep(1.5)
    return (used() - before) / 1.5


def alive_from(ip):
    try:
        start = time.time()
        Client(ip)
        return time.time() - start < 2
    except OSError:
        return False


def alive():
    return alive_from(IP2)


SIGNALING_HEADER = b"\xff\x83\xff\xff\xff\xff"


def ping(name, ip, token=b"", home=bytes(6)):
    """Sends an address message for name; True when the server kept that address (from its log)."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind((ip, 0))
    port = s.getsockname()[1]
    s.sendto(SIGNALING_HEADER + b"\x01" + name.encode().ljust(16, b"\0") + home + token, (IP1, UDP))
    time.sleep(0.3)
    line = 'STUN ping: npid= "%s" ext= "%s" : %d' % (name, ip, port)
    return line in open(LOG, errors="replace").read()


run = "%x" % (int(time.time()) & 0xFFFFFF)
a, b = "ta" + run, "tb" + run
check("make two accounts", create(a) == OK and create(b) == OK)
ca, cb = login(a), login(b)
check("sign in", ca.error == OK and cb.error == OK)

# The address hole.
check("address: an older game's message from its own address counts", ping(a, IP1))
check("address: a stranger's message for that player is refused", not ping(a, IP2))
check("address: a name nobody is signed in with is refused", not ping("nobody" + run, IP2))
if not OLD:
    check("address: the server gives a 16-byte proof", len(ca.token) == 16 and ca.token != cb.token)
    check("address: a wrong proof is refused", not ping(a, IP1, bytes(16)) and not ping(a, IP2, cb.token))
    check("address: the right proof counts, also from another address", ping(a, IP2, ca.token))
    check("address: after that a message without proof is refused", not ping(a, IP1))
check("address: the other player has one too", ping(b, IP1))
check("address: only players in one room can ask for it", ca.ask(SIGNALING, message(f1=b))[0] == NOT_FOUND)
if not OLD:
    check("a second sign-in on one connection is refused",
          ca.ask(LOGIN, message(f1=b, f2="password-" + b))[0] == ALREADY)

# Things a player with an account could do to everyone else (2026-12-21, second round).
def room(c, **more):
    error, reply = c.ask(CREATE_ROOM, message(f1=1, f2=4, f4=1, **more))
    return error, (fields(reply).get(1, [0])[0] if error == OK else 0)


def rooms_open(c):
    return fields(c.ask(SEARCH_ROOM, message(f1=1, f3=1, f4=50))[1]).get(3, [0])[0]


for c in (ca, cb):
    c.ask(CONTEXT, message(f1=1))
ping(a, IP2, ca.token, b"\xc0\xa8\x01\x07\x0e\x4a")   # 192.168.1.7:3658
ping(b, IP1, cb.token, b"\x0a\x00\x00\x09\x0e\x4a")   # 10.0.0.9:3658
error, first = room(cb)
check("a normal room works", error == OK and first > 0 and rooms_open(cb) == 1)
error, second = room(cb)
check("a second room closes the first one", error == OK and second != first and rooms_open(cb) == 1)

# Home-network addresses go only to players in the same home.
error, joined = ca.ask(JOIN_ROOM, message(f1=second, f2=1))
check("another player can join it", error == OK)
error, there = ca.ask(SIGNALING, message(f1=b))
check("players in one room get each other's outside address", error == OK and fields(there).get(2) == [IP1.encode()])
check("but not the home-network address", error == OK and not fields(there).get(5) and b"10.0.0.9" not in joined)
ping(a, IP1, ca.token, b"\xc0\xa8\x01\x07\x0e\x4a")
check("in the same home they do", fields(ca.ask(SIGNALING, message(f1=b))[1]).get(5) == [b"10.0.0.9"])

# Numbers that used up the memory or read outside a list.
check("a score is kept", ca.ask(RECORD_SCORE, GAME + message(f1=1, f3=500))[0] == OK)
if OLD:
    check("a room with 300 groups is refused", room(cb, f7=300)[0] == MALFORMED)
error, _ = cb.ask(SCORE_RANGE, GAME + message(f1=1, f2=1, f3=10))
check("the ranking can be read", error == OK)
try:
    error, answer = cb.ask(SCORE_RANGE, GAME + message(f1=1, f2=0x90000000, f3=10))
    check("a rank above 2 billion gives an empty list", error == OK and not fields(answer).get(1))
except OSError:
    check("a rank above 2 billion gives an empty list", False)
time.sleep(1)
check("the server still answers", alive())
if OLD:
    sys.exit(0)
check("asking for 300 players' scores at once is refused",
      cb.ask(SCORE_NPIDS, GAME + message(f1=1, f2=[b"\x0a\x01x"] * 300))[0] == INVALID_INPUT)

# Nobody can fill the disk.
check("this game's saved data works", ca.ask(SAVE, GAME + message(f2=1, f3=bytes(36)))[0] == OK)
check("other games' data is refused", ca.ask(SAVE, OTHER_GAME + message(f2=1, f3=bytes(36)))[0] == NOT_FOUND)
check("large saved data is refused", ca.ask(SAVE, GAME + message(f2=1, f3=bytes(20000)))[0] == INVALID_INPUT)
check("a slot above 63 is refused", ca.ask(SAVE, GAME + message(f2=64, f3=bytes(36)))[0] == INVALID_INPUT)
answers = [ca.ask(SAVE, GAME + message(f2=1, f3=bytes(8), f6="v%d" % i))[0] for i in range(65)]
check("64 shared names, then no more", answers == [OK] * 64 + [INVALID_INPUT])
check("a ranking number above 255 is refused", ca.ask(RECORD_SCORE, GAME + message(f1=256, f3=1))[0] == INVALID_INPUT)

# Invitations (the web part).
def web(method, path, token, body=b"", kind="application/json"):
    c = (http.client.HTTPSConnection(IP1, WEB, timeout=5, source_address=(IP2, 0), context=tls_context()) if TLS else
         http.client.HTTPConnection(IP1, WEB, timeout=5, source_address=(IP2, 0)))
    try:
        c.request(method, path, body, {"Authorization": "Bearer " + token, "Content-Type": kind})
        answer = c.getresponse()
        return answer.status, answer.read()
    except OSError:
        return 0, b""
    finally:
        c.close()


def parts(**named):
    out = b""
    for name, data in named.items():
        out += (b"--x\r\nContent-Description: " + name.replace("_", "-").encode() +
                b"\r\nContent-Type: application/json\r\nContent-Length: %d\r\n\r\n" % len(data) + data + b"\r\n")
    return out + b"--x--\r\n"


def web_token(c):
    return fields(c.ask(TOKEN, b"")[1])[1][0].decode()


MIXED = "multipart/mixed; boundary=x"
token = web_token(ca)
request = json.dumps({"sessionType": "owner-bind", "sessionMaxUser": 4, "availablePlatforms": ["PS4"]}).encode()
status, answer = web("POST", "/v1/sessions", token, parts(session_request=request), MIXED)
check("an invitation session can be made (%d)" % status, status == 200)
session = json.loads(answer)["sessionId"] if status == 200 else "none"
invite = parts(invitation_request=json.dumps({"to": [b], "message": "hi"}).encode())
sent = [web("POST", "/v1/sessions/%s/invitations" % session, token, invite, MIXED)[0] for _ in range(40)]
check("40 invitations are taken", sent == [204] * 40)
other = web_token(cb)
time.sleep(1)
kept = json.loads(web("GET", "/v1/users/me/invitations?limit=100", other)[1] or b"{}").get("invitations", [])
check("but only the newest 32 are kept (%d)" % len(kept), len(kept) == 32)
status = web("POST", "/v1/sessions", token, bytes(3 << 20), MIXED)[0]
check("a web request of 3 MB is refused (%d)" % status, status in (0, 413))
check("the server still answers", alive())

# Last with these two: both connections end here.
cb.send(CONTEXT_STOP, message(f1=1))
time.sleep(0.3)
cb.send(TERMINATE, b"")
check("signing out closes the connection", cb.closed(3))
time.sleep(0.5)
ca.ask(CONTEXT, message(f1=1))
c = login(b)
check("and its place in the room is free", c.error == OK and c.ask(CONTEXT, message(f1=1))[0] == OK and
      c.ask(SIGNALING, message(f1=a))[0] == NOT_FOUND)
c.send(CREATE_ROOM, message(f1=1, f2=4, f7=4000000000))
check("a room with 4 billion groups is refused", c.closed(3))
check("the server still answers", alive())
ca.ask(CREATE_ROOM, message(f1=1, f2=4))

# Packets that used to stop the server.
c = Client()
c.s.sendall(struct.pack("<BHIQ", 0, CREATE, 0, 1))
check("a packet of size 0 closes the connection", c.closed(3))
load = busy()
check("and the server is not left busy with it (%d%% of a processor)" % (load * 100), load < 0.3)
check("the server still answers", alive())
try:
    check("a text length of 4 GB is refused", Client().ask(CREATE, b"\xff\xff\xff\xff" + bytes(40))[0] == MALFORMED)
except OSError:
    check("a text length of 4 GB is refused", False)
time.sleep(1)
check("the server still answers", alive())
if OLD:
    sys.exit(0)
c = Client()
c.s.sendall(struct.pack("<BHIQ", 0, CREATE, 0x700000, 1))
check("a huge packet before signing in closes the connection", c.closed(3))

if TLS:
    ours = ssl.PEM_cert_to_DER_cert(open(os.path.join(os.path.dirname(LOG), "tls", "server.crt")).read())
    for name, port in ("sign-in", SIGN_IN), ("web", WEB):
        with tls_context().wrap_socket(connect(port, IP1)) as s:
            check("%s: TLS 1.3 with our key" % name, s.version() == "TLSv1.3" and s.getpeercert(True) == ours)
        try:
            tls_context(ssl.TLSVersion.TLSv1_2).wrap_socket(connect(port, IP1))
            check("%s: TLS 1.2 is refused" % name, False)
        except OSError:
            check("%s: TLS 1.2 is refused" % name, True)
        s = connect(port, IP1)
        s.sendall(b"GET /status HTTP/1.1\r\nHost: x\r\n\r\n")
        s.settimeout(3)
        try:
            answer = s.recv(4096)
        except OSError:
            answer = b""
        check("%s: nothing is answered unencrypted" % name, b"HTTP" not in answer and b"shadnet" not in answer)
    # Strangers that connect and stay silent must not keep others out.
    silent = [connect(port, IP2) for port in (WEB, SIGN_IN) for _ in range(40)]
    time.sleep(1)
    check("40 silent strangers on each port: players still get in", alive_from(IP1))
    c = http.client.HTTPSConnection(IP1, WEB, timeout=3, source_address=(IP1, 0), context=tls_context())
    try:
        c.request("GET", "/status")
        check("and the web part answers", c.getresponse().status == 200)
    except OSError:
        check("and the web part answers", False)
    time.sleep(21)
    gone = 0
    for s in silent:
        s.settimeout(0.05)
        try:
            gone += s.recv(1) == b""
        except socket.timeout:
            pass
        except OSError:
            gone += 1
        s.close()
    check("all of them are closed after 20 s (%d of 80)" % gone, gone == 80)
    check("and their places are free again", alive())

# Limits.
answers = [create("t%d%s" % (i, run)) for i in range(5)]
check("five accounts an hour, then no more", answers == [OK, OK, OK, TOO_SOON, TOO_SOON])
check("another home can still make one", create("tz" + run, IP2) == OK)
answers = [login(b, IP2, "wrong").error for _ in range(22)]
check("after 20 wrong passwords no more tries", answers[0] != TOO_SOON and answers[-1] == TOO_SOON)
time.sleep(1)
many, refused = [], 0
for _ in range(30):
    try:
        many.append(Client(IP2))
    except OSError:
        refused += 1
check("at most 8 connections from one address that did not sign in (%d, refused %d)" % (len(many), refused), len(many) == 8)
check("another address still gets in", bool(Client(IP1)))
start = time.time()
check("connections that never sign in are closed after 20 s", many[-1].closed(25) and time.time() - start > 15)
time.sleep(1)
check("and their places are free again", alive())
check("the signed-in player is still connected", ca.ask(SIGNALING, message(f1=b))[0] == NOT_FOUND)
sys.exit(1 if failures else 0)
