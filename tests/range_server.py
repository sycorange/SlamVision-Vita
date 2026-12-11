import http.server, os, re, sys, time
DATA = open(sys.argv[2],'rb').read()
COUNT = {}
class H(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def log_message(self,*a): pass
    def do_GET(self):
        if self.path.startswith('/redirA') or self.path.startswith('/redirB'):   # a download address with two mirrors
            n = COUNT.get(self.path, 0); COUNT[self.path] = n + 1
            first, later = ('/crawl.mp4', '/file.mp4') if 'redirA' in self.path else ('/trickle.mp4', '/crawl.mp4')
            loc = ('http://127.0.0.1:%s' % sys.argv[1] + first) if n == 0 else ('http://localhost:%s' % sys.argv[1] + later)
            self.send_response(302); self.send_header('Location', loc); self.send_header('Content-Length','0'); self.end_headers(); return
        if self.path.startswith('/redirect'):
            self.send_response(302); self.send_header('Location','/file.mp4'); self.send_header('Content-Length','0'); self.end_headers(); return
        r = self.headers.get('Range'); m = re.match(r'bytes=(\d+)-(\d+)', r or '')
        if not m:
            self.send_response(200); self.send_header('Content-Length',str(len(DATA))); self.end_headers(); self.wfile.write(DATA); return
        if "err" in self.path:                      # a server that has gone bad
            self.send_response(500); self.send_header('Content-Length','0'); self.end_headers(); return
        if "stall" in self.path:                    # a server that accepts the request and then says nothing
            time.sleep(20)
        a,b = int(m[1]), min(int(m[2]), len(DATA)-1)
        time.sleep(3.0 if ("slow" in self.path and b > 0) else 0.01)
        self.send_response(206); self.send_header('Content-Range',f'bytes {a}-{b}/{len(DATA)}'); self.send_header('Content-Length',str(b-a+1)); self.end_headers()
        if ("trickle" in self.path or "crawl" in self.path) and b > 0:   # a slow connection: 16 KB every 20 ms (crawl: 100 ms)
            for o in range(a, b+1, 16384):
                self.wfile.write(DATA[o:min(o+16384, b+1)]); self.wfile.flush(); time.sleep(0.1 if "crawl" in self.path else 0.02)
        else:
            self.wfile.write(DATA[a:b+1])
http.server.ThreadingHTTPServer(('',int(sys.argv[1])),H).serve_forever()
