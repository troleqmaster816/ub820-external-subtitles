"""A stand-in for the player's X server (gserver) on one Unix socket, for premain_loader_test's xlate case.

    python3 x_mock_server.py <socket path> <log file>

It returns once the socket listens (a child serves it and prints its pid: the caller needs no wait), accepts one
client, answers the connection setup the way gserver lays out its screens (18 screens; screens 0-7
960x540, 8-17 1920x1080; root window of screen n = 0x100 + n), answers the requests that expect a reply with an
empty reply carrying the right sequence number, and logs one line per step to the log file:

    MOCK SETUP byte-order=<l|B> bytes=<n>
    MOCK REQUEST <n> opcode=<op> bytes=<len>
    MOCK END requests=<n>

Its only purpose is to prove that a call through the presenter's table reached the player's own libX11 and that
libX11 spoke X to the socket: the closed table never connects. It is not a model of gserver's behaviour.
"""
import os, socket, struct, sys

SCREENS = 18
# requests whose reply the client waits for: QueryExtension, GetProperty, GetInputFocus, InternAtom
REPLY = {98: lambda s: struct.pack('<BBHIB23x', 1, 0, s, 0, 0),
         20: lambda s: struct.pack('<BBHIIII12x', 1, 0, s, 0, 0, 0, 0),
         43: lambda s: struct.pack('<BBHII20x', 1, 0, s, 0, 0),
         16: lambda s: struct.pack('<BBHII20x', 1, 0, s, 0, 1)}


def setup_reply():
    vendor = b'ub820-test-x'
    pixmap_format = struct.pack('<BBB5x', 32, 32, 32)
    screens = b''
    for i in range(SCREENS):
        visual = struct.pack('<IBBHIII4x', 0x21 + i, 4, 8, 256, 0x00ff0000, 0x0000ff00, 0x000000ff)
        depth = struct.pack('<BBH4x', 32, 0, 1) + visual
        w, h = (960, 540) if i < 8 else (1920, 1080)
        screens += struct.pack('<IIIIIHHHHHHIBBBB', 0x100 + i, 0x200 + i, 0xffffff, 0, 0, w, h, 300, 170, 1, 1,
                               0x21 + i, 0, 0, 32, 1) + depth
    body = (struct.pack('<IIIIHHBBBBBBBB4x', 11000000, 0x00400000, 0x001fffff, 256, len(vendor), 65535, SCREENS, 1,
                        0, 0, 32, 32, 8, 255) + vendor + b'\0' * (-len(vendor) & 3) + pixmap_format + screens)
    return struct.pack('<BBHHH', 1, 0, 11, 0, len(body) // 4) + body


def main():
    path, log = sys.argv[1], sys.argv[2]
    os.makedirs(os.path.dirname(path), exist_ok=True)
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.bind(path)
    s.listen(1)
    s.settimeout(60)
    child = os.fork()
    if child:
        print(child, flush=True)
        os._exit(0)
    fd = os.open(log, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    os.dup2(fd, 1)
    os.dup2(fd, 2)
    os.close(fd)
    try:
        conn, _ = s.accept()
    except socket.timeout:
        print('MOCK END no client', flush=True)
        return
    conn.settimeout(10)
    head = conn.recv(12)
    print('MOCK SETUP byte-order=%s bytes=%d' % (chr(head[0]) if head else '-', len(head)), flush=True)
    conn.sendall(setup_reply())
    seq, buf = 0, b''
    while True:
        try:
            data = conn.recv(4096)
        except socket.timeout:
            break
        if not data:
            break
        buf += data
        while len(buf) >= 4:
            n = struct.unpack_from('<H', buf, 2)[0] * 4
            if not n or len(buf) < n:
                break
            op, buf = buf[0], buf[n:]
            seq += 1
            print('MOCK REQUEST %d opcode=%d bytes=%d' % (seq, op, n), flush=True)
            if op in REPLY:
                conn.sendall(REPLY[op](seq & 0xffff))
    print('MOCK END requests=%d' % seq, flush=True)


if __name__ == '__main__':
    main()
