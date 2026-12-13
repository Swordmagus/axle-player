"""A single local, seekable fixture with exact byte-range handling."""
import sys, pathlib, time, http.server, re
fixture = pathlib.Path(sys.argv[1])
if fixture.name != "rec709.mp4" or not fixture.is_file() or fixture.stat().st_size>4_000_000: raise SystemExit("unexpected input")
blob=fixture.read_bytes()
class Serve(http.server.BaseHTTPRequestHandler):
    protocol_version="HTTP/1.1"
    def do_HEAD(self): self.send_clip(False)
    def do_GET(self): self.send_clip(True)
    def send_clip(self,write):
        if self.path != "/sample.mp4":
            self.send_error(404)
            return
        start,end=0,len(blob)-1
        r=self.headers.get("Range")
        if r:
            m=re.fullmatch(r"bytes=([0-9]{1,12})-([0-9]{0,12})",r)
            if not m:
                self.send_error(416)
                return
            start=int(m[1])
            if m[2]: end=min(end,int(m[2]))
            if start>end:
                self.send_error(416)
                return
        print(self.command,start,end,flush=True,file=sys.stderr)
        self.send_response(206 if r else 200)
        self.send_header("Accept-Ranges","bytes")
        if r:self.send_header("Content-Range",f"bytes {start}-{end}/{len(blob)}")
        self.send_header("Content-Type","video/mp4")
        self.send_header("Content-Length",str(end-start+1))
        self.send_header("Connection","close")
        self.end_headers()
        if write:
            try: self.wfile.write(blob[start:end+1])
            except (ConnectionResetError,BrokenPipeError,ConnectionAbortedError): pass
with http.server.ThreadingHTTPServer(("127.0.0.1",0),Serve) as s:
    s.timeout=.4
    deadline=time.monotonic()+60
    port=pathlib.Path(sys.argv[2])
    port.write_text(str(s.server_port))
    while time.monotonic()<deadline and not port.with_suffix(".stop").exists(): s.handle_request()
