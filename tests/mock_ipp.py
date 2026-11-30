#!/usr/bin/env python3
"""Mock IPP 1.1 printer for iw-pico end-to-end tests.

Accepts Print-Job / Validate-Job / Get-Printer-Attributes over HTTP/1.1 with
chunked bodies, decodes the PWG raster document (RaS2 sync, 1796-byte page
headers, modified PackBits with row-repeat prefixes) and validates it
strictly. Prints a report to stdout; exits non-zero on any protocol or
raster violation.

Usage: mock_ipp.py [--port N] [--expect-pages N] [--once]
  --expect-pages N  exit successfully only after N pages of raster have
                    been received across all jobs (then stop serving).
"""
import argparse
import socket
import socketserver
import struct
import sys
import threading

K_HEADER_LEN = 1796
SYNC = b"RaS2"

# Offsets within cups_page_header2_t (network byte order ints).
OFF_MEDIA_CLASS, OFF_MEDIA_TYPE, OFF_OUTPUT_TYPE = 0, 128, 192
OFF_DUPLEX, OFF_XRES, OFF_YRES = 272, 276, 280
OFF_LEADING_EDGE, OFF_MARGINS = 308, 312
OFF_PAGE_SIZE, OFF_NUM_COPIES = 352, 340
OFF_WIDTH, OFF_HEIGHT = 372, 376
OFF_BPC, OFF_BPP, OFF_BPL = 384, 388, 392
OFF_COLOR_ORDER, OFF_COLOR_SPACE = 396, 400
OFF_COMPRESSION, OFF_CUPS_NUM_COLORS = 404, 420
OFF_PAGE_NAME = 1732


class Violation(Exception):
    pass


def be32(b, o):
    return struct.unpack_from(">I", b, o)[0]


def decode_row(data, pos, bpl, bpp):
    """One PackBits-encoded row (no row-repeat prefix). Returns (rowbytes,pos)."""
    row = bytearray(bpl)
    px = 0
    row_bytes_per_px = bpp // 8 if bpp >= 8 else 1
    stride = max(1, bpp // 8)  # per-pixel stride for repeat tokens
    while px < bpl:
        if pos >= len(data):
            raise Violation("row truncated")
        tok = data[pos]
        pos += 1
        if tok < 0x80:
            n = tok + 1  # token 0 encodes a single pixel (257-256 wrap)
            if pos + row_bytes_per_px > len(data):
                raise Violation("repeat value truncated")
            val = data[pos:pos + row_bytes_per_px]
            pos += row_bytes_per_px
            for _ in range(n):
                if px >= bpl:
                    break
                row[px:px + row_bytes_per_px] = val
                px += row_bytes_per_px
        elif tok > 0x80:
            n = 257 - tok
            need = n * row_bytes_per_px if row_bytes_per_px == 1 else n * row_bytes_per_px
            need = n if row_bytes_per_px == 3 else n * row_bytes_per_px
            # literal runs are byte-exact at pixel granularity:
            need = n * (1 if row_bytes_per_px == 1 else row_bytes_per_px)
            if row_bytes_per_px == 3:  # srgb24: literal n counts bytes
                need = n
            if pos + need > len(data):
                raise Violation("literal truncated")
            chunk = data[pos:pos + need]
            pos += need
            row[px:px + need] = chunk[:bpl - px]
            px += need
        else:
            raise Violation("clear-to-EOL token 0x80 emitted")
    return bytes(row), pos


def decode_document(body, stats):
    """Validate a full PWG stream and accumulate per-page stats."""
    if len(body) < 4 or body[:4] != SYNC:
        raise Violation("missing RaS2 sync at body start")
    pos = 4
    pages = 0
    while pos < len(body):
        if len(body) - pos < K_HEADER_LEN:
            raise Violation("truncated page header")
        h = body[pos:pos + K_HEADER_LEN]
        pos += K_HEADER_LEN
        if not h.startswith(b"PwgRaster"):
            raise Violation("MediaClass != PwgRaster")
        if h[OFF_PAGE_NAME:OFF_PAGE_NAME + 3].rstrip(b"\0") not in (b"na_", b"iso"):
            raise Violation(f"unexpected PageSizeName {h[OFF_PAGE_NAME:OFF_PAGE_NAME+24]!r}")
        if be32(h, OFF_COMPRESSION) != 0:
            raise Violation("cupsCompression != 0 (rows carry PackBits; the "
                            "PWG wire container stays uncompressed)")
        if be32(h, OFF_COLOR_ORDER) != 0:
            raise Violation("ColorOrder != chunked")
        if be32(h, OFF_DUPLEX) != 0 or be32(h, OFF_NUM_COPIES) != 1:
            raise Violation("duplex/copies")
        w, hpx = be32(h, OFF_WIDTH), be32(h, OFF_HEIGHT)
        bpl, bpp, bpc = be32(h, OFF_BPL), be32(h, OFF_BPP), be32(h, OFF_BPC)
        space, res = be32(h, OFF_COLOR_SPACE), be32(h, OFF_XRES)
        if (w * bpp + 7) // 8 != bpl:
            raise Violation(f"BytesPerLine {bpl} inconsistent with {w}x{bpp}")
        if res == 0 or be32(h, OFF_YRES) != res:
            raise Violation("HWResolution")
        if bpp == 1:
            raise Violation("black_1 stream — EPSON inkjets advertise "
                            "pwg-raster-document-type-supported = "
                            "{sgray_8, srgb_8} only")
        elif bpp == 8:
            if bpc != 8 or space != 18 or be32(h, OFF_CUPS_NUM_COLORS) != 1:
                raise Violation("sgray_8 fields (bpc/space/NumColors)")
        elif bpp == 24:
            if bpc != 8 or space != 19:
                raise Violation("srgb24 fields")
        else:
            raise Violation(f"bpp {bpp}")
        row_len = bpl
        row = 0
        while row < hpx:
            if pos >= len(body):
                raise Violation("raster ended mid-page")
            repeats = body[pos] + 1
            pos += 1
            line, pos = decode_row(body, pos, row_len, bpp)
            for _ in range(repeats):
                if row >= hpx:
                    raise Violation("row repeat overran page height")
                if bpp == 8:  # sgray_8: 0x00 = ink, 0xFF = paper
                    stats["black_px"] += sum(1 for x in line if x == 0x00)
                else:
                    pxv = [line[i:i + 3] for i in range(0, row_len, 3)]
                    stats["nonwhite_px"] += sum(1 for p in pxv if p != b"\xff\xff\xff")
                    stats["black_px"] += sum(1 for p in pxv if p == b"\x00\x00\x00")
                    stats["cmy_px"] += sum(
                        1 for p in pxv if p in (b"\xff\xff\x00", b"\xff\x00\xff",
                                                b"\x00\xff\xff"))
                row += 1
        if row != hpx:
            raise Violation(f"page {pages}: got {row} rows, header says {hpx}")
        pages += 1
        stats["pages"] = stats.get("pages", 0) + pages
    return pages


# ---- IPP codec (RFC 8010) -------------------------------------------------

TAG_BEGIN = {0x01: "operation-attributes", 0x02: "job-attributes",
             0x03: "end-of-attributes", 0x04: "printer-attributes",
             0x05: "unsupported", 0x06: "subscription", 0x07: "event",
             0x08: "resource"}


def parse_ipp(body):
    """Return (version, op, reqid, groups, doc) with groups as
    {tag: [attr,...]} where attr = (tag, name, [(vtag, value), ...])."""
    if len(body) < 8:
        raise Violation("short IPP request")
    ver = body[0:2]
    op, reqid = struct.unpack_from(">HH", body, 2)
    pos = 8
    groups = {}
    cur = None
    doc = b""
    while pos < len(body):
        t = body[pos]
        if t in TAG_BEGIN:
            if t == 0x03:
                doc = body[pos + 1:]
                break
            cur = t
            groups.setdefault(cur, [])
            pos += 1
            continue
        if t in (0x10, 0x11, 0x12, 0x13, 0x21, 0x22, 0x23, 0x30, 0x31, 0x32,
                 0x33, 0x34, 0x35, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46,
                 0x47, 0x48, 0x49):
            nl = struct.unpack_from(">H", body, pos + 1)[0]
            name = body[pos + 3:pos + 3 + nl]
            pos2 = pos + 3 + nl

            def read_value(p):
                # RFC 8010 4.2: after the name comes value-length + value
                # ONLY -- a tag byte here means a double-tagged (broken)
                # request; the huge bogus length truncates and is rejected.
                if p + 2 > len(body):
                    raise Violation("attr value truncated")
                vl = struct.unpack_from(">H", body, p)[0]
                v = body[p + 2:p + 2 + vl]
                if len(v) != vl:
                    raise Violation("value truncated")
                return v, p + 2 + vl

            vals = []
            v, pos2 = read_value(pos2)
            vals.append(v)
            while pos2 < len(body):
                # 1setOf continuation = same syntax tag + name-length 0
                if body[pos2] != t:
                    break
                nl2 = struct.unpack_from(">H", body, pos2 + 1)[0]
                if nl2 != 0:
                    break
                v, pos2 = read_value(pos2 + 3)
                vals.append(v)
            groups[cur].append((t, name.decode("latin1"), vals))
            pos = pos2
            continue
        raise Violation(f"bad tag 0x{t:02x} at {pos}")
    return ver, op, reqid, groups, doc


def build_reply(op, reqid, job_id=1):
    # RFC 8010 3.1.1 response: version-number (2 x u8), status-code (u16),
    # request-id (u32).  0x0000 = successful-ok.
    body = struct.pack(">BBHI", 1, 1, 0x0000, reqid)
    body += struct.pack(">B", 0x01)       # operation-attributes-tag
    for tag, name, val in ((0x47, b"attributes-charset", b"utf-8"),
                           (0x48, b"attributes-natural-language", b"en")):
        body += struct.pack(">BH", tag, len(name)) + name
        body += struct.pack(">H", len(val)) + val
    body += struct.pack(">B", 0x03)       # end-of-attributes
    return body


class Handler:
    def __init__(self, conn, stats, lock, expect_pages):
        self.conn, self.stats, self.lock, self.expect = conn, stats, lock, expect_pages

    def handle(self):
        data = b""
        while b"\r\n\r\n" not in data:
            chunk = self.conn.recv(65536)
            if not chunk:
                return
            data += chunk
        head, rest = data.split(b"\r\n\r\n", 1)
        lines = head.split(b"\r\n")
        method, path, _ = lines[0].split(b" ", 2)
        headers = {}
        for ln in lines[1:]:
            if b":" in ln:
                k, v = ln.split(b":", 1)
                headers[k.strip().lower()] = v.strip()
        if method != b"POST":
            self.send(405, b"text/plain", b"POST only\n")
            return
        if b"chunked" in headers.get(b"transfer-encoding", b"").lower():
            body = self.read_chunked(rest)
        else:
            n = int(headers.get(b"content-length", b"0"))
            body = rest
            while len(body) < n:
                c = self.conn.recv(65536)
                if not c:
                    break
                body += c
            body = body[:n]
        if headers.get(b"content-type") != b"application/ipp":
            self.send(415, b"text/plain", b"unsupported content type\n")
            return
        ver, op, reqid, groups, doc = parse_ipp(body)
        attrs = dict((n, v) for (_, n, v) in groups.get(0x01, []))
        # RFC 8011 4.1.7: charset/language are mandatory on every request;
        # Print-Job additionally requires printer-uri + requesting-user-name.
        for req in ("attributes-charset", "attributes-natural-language"):
            if req not in attrs:
                raise Violation(f"missing operation attribute {req}")
        if attrs["attributes-charset"][0] != b"utf-8":
            raise Violation("attributes-charset != utf-8")
        if op in (0x0002, 0x0004, 0x000B):
            for req in ("printer-uri",):
                if req not in attrs:
                    raise Violation(f"missing operation attribute {req}")
        if op == 0x0002 and "requesting-user-name" not in attrs:
            raise Violation("missing operation attribute requesting-user-name")
        opname = {0x0002: "Print-Job", 0x0004: "Validate-Job",
                  0x000B: "Get-Printer-Attributes"}.get(op, f"0x{op:04x}")
        with self.lock:
            self.stats["requests"] = self.stats.get("requests", 0) + 1
        doc_bytes = 0
        if op == 0x0002:
            if b"compression" in attrs and attrs["compression"][0] != b"none":
                raise Violation("compression != none")
            if attrs.get("document-format", [b""])[0] not in (
                    b"image/pwg-raster", b"application/octet-stream"):
                raise Violation(f"document-format {attrs.get('document-format')}")
            doc_bytes = len(doc)
            if doc:
                with self.lock:
                    decode_document(doc, self.stats)
        reply = build_reply(op, reqid)
        self.send(200, b"application/ipp", reply,
                  job_created=(op == 0x0002))
        print(f"IPP {opname} path={path.decode()} attrs={len(groups.get(0x01, []))} "
              f"doc={doc_bytes}B", flush=True)

    def read_chunked(self, buf):
        out = b""
        while True:
            while b"\r\n" not in buf:
                c = self.conn.recv(65536)
                if not c:
                    raise Violation("chunked EOF")
                buf += c
            ln, buf = buf.split(b"\r\n", 1)
            n = int(ln.split(b";")[0], 16)
            if n == 0:
                # trailers + final CRLF (assume none)
                break
            while len(buf) < n + 2:
                c = self.conn.recv(65536)
                if not c:
                    raise Violation("chunk EOF")
                buf += c
            out += buf[:n]
            buf = buf[n + 2:]
        return out

    def send(self, code, ctype, body, job_created=False):
        reason = {200: "OK", 405: "Method Not Allowed",
                  415: "Unsupported Media Type", 500: "Internal Server Error"}[code]
        extra = b""
        if job_created:
            extra = b'Job-ID: 1\r\n'
        self.conn.sendall(
            b"HTTP/1.1 " + str(code).encode() + (" " + reason + "\r\n").encode() +
            b"Content-Type: " + ctype + b"\r\nContent-Length: " +
            str(len(body)).encode() + b"\r\n" + extra + b"Connection: close\r\n\r\n" +
            body)


class Server(socketserver.TCPServer):
    # Synchronous on purpose: the main loop must only re-check the page
    # count AFTER a handler fully returns (ThreadingTCPServer would block
    # in accept() waiting for a request that never comes).
    allow_reuse_address = True
    daemon_threads = True

    def __init__(self, port, stats, expect_pages):
        super().__init__(("127.0.0.1", port), self._make_handler(stats, expect_pages))
        self.stats, self.expect = stats, expect_pages

    @staticmethod
    def _make_handler(stats, expect_pages):
        lock = threading.Lock()

        class H(socketserver.BaseRequestHandler):
            timeout = 60  # a stalled client must not freeze the sync server
            def handle(self_inner):
                try:
                    Handler(self_inner.request, stats, lock, expect_pages).handle()
                except Violation as e:
                    print(f"VIOLATION: {e}", flush=True)
                    stats["violations"] = stats.get("violations", 0) + 1
                    try:
                        self_inner.request.sendall(b"HTTP/1.1 500 Internal Server Error\r\n"
                                             b"Content-Length: 0\r\nConnection: close\r\n\r\n")
                    except OSError:
                        pass
                except (ConnectionResetError, BrokenPipeError):
                    pass
        return H



def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8631)
    ap.add_argument("--expect-pages", type=int, default=0)
    args = ap.parse_args()
    stats = {"pages": 0, "requests": 0, "black_px": 0, "nonwhite_px": 0,
             "cmy_px": 0, "violations": 0}
    srv = Server(args.port, stats, args.expect_pages)
    print(f"mock-ipp listening on 127.0.0.1:{args.port}", flush=True)
    try:
        while True:
            if args.expect_pages and stats.get("pages", 0) >= args.expect_pages:
                break
            srv.handle_request()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()
    v = stats.get("violations", 0)
    print(f"report: requests={stats.get('requests', 0)} pages={stats.get('pages', 0)} "
          f"black_px={stats.get('black_px', 0)} nonwhite_px={stats.get('nonwhite_px', 0)} "
          f"cmy_px={stats.get('cmy_px', 0)} "
          f"violations={v}", flush=True)
    if v or (args.expect_pages and stats.get("pages", 0) < args.expect_pages):
        sys.exit(1)


if __name__ == "__main__":
    main()
