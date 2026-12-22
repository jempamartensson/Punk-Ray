"""Run a pack (pack.py) on a Colab session that is already open, for instance one made in the browser, where
Colab sometimes gives a card it refuses to `colab new`. Such a session has no ssh: files go through the
runtime's contents API in checked parts, commands through a kernel of our own.

  PY=~/.local/share/uv/tools/google-colab-cli/bin/python
  $PY adopt.py list
  $PY adopt.py run <GPU name, e.g. G4, or NONE> <pack.tar.gz> <outdir> [--probe] [--keep] [render.py options]
  $PY adopt.py stop <endpoint>

run ends the session when done (not with --keep). Only the session it took is ever ended."""
import base64, concurrent.futures, datetime, hashlib, os, re, subprocess, sys, time
import requests
from colab_cli.common import state
from colab_cli.runtime import ColabRuntime

PART = 16 << 20


def sessions():
    return {a.endpoint: a for a in state.client.list_assignments()}


def gpu(a):
    return getattr(a.accelerator, "value", str(a.accelerator))


class VM:
    def __init__(self, endpoint):
        self.endpoint, self.info, self.kernel, self.session = endpoint, None, None, None

    def proxy(self):
        now = datetime.datetime.now(datetime.timezone.utc)
        if not self.info or not self.info.expires_at() or (self.info.expires_at() - now).total_seconds() < 300:
            s = sessions()
            if self.endpoint not in s:
                raise SystemExit("the session is gone")
            self.info = s[self.endpoint].runtime_proxy_info
        return self.info

    def api(self, method, path, tries=6, **kw):
        for i in range(tries):
            try:
                p = self.proxy()
                r = requests.request(method, p.url.rstrip("/") + "/api/contents/" + path.strip("/"), json=kw.get("json"),
                                     params={"authuser": "0", "colab-runtime-proxy-token": p.token, **kw.get("params", {})},
                                     timeout=180)
                if r.status_code == 404:
                    return None
                r.raise_for_status()
                return r.json() if r.content else {}
            except (requests.RequestException, ValueError) as e:
                if i == tries - 1:
                    raise SystemExit("contents API: %s" % type(e).__name__)  # (the message holds the token)
                self.info = None
                time.sleep(3 * (i + 1))

    def put(self, path, data):
        self.api("PUT", path, json={"name": path.split("/")[-1], "path": path, "type": "file", "format": "base64",
                                    "content": base64.b64encode(data).decode(), "chunk": 1})

    def get(self, path):
        d = self.api("GET", path, params={"content": "1"})
        if d is None:
            return None
        c = d.get("content") or ""
        return base64.b64decode(c) if d.get("format") == "base64" else c.encode()

    def sh(self, line, timeout=600):
        """A shell line on the VM: (exit status, output)."""
        p = self.proxy()
        rt = ColabRuntime(p.url, p.token, kernel_id=self.kernel, session_id=self.session,
                          on_kernel_started=lambda k: setattr(self, "kernel", k),
                          on_session_started=lambda s: setattr(self, "session", s))
        code = ("import subprocess as _s\n_r=_s.run(['bash','-c',%r],capture_output=True,text=True)\n"
                "print(_r.stdout+_r.stderr+'\\n@rc=%%d'%%_r.returncode)" % line)
        try:
            out = "".join(o.get("text", "") for o in rt.execute_code(code, timeout=timeout) if isinstance(o.get("text"), str))
        finally:
            rt.stop()
        m = re.search(r"\n@rc=(\d+)", out)
        return (int(m[1]) if m else -1), out[:m.start()] if m else out

    def need(self, line, **kw):
        rc, out = self.sh(line, **kw)
        if rc:
            raise SystemExit("failed on the VM (%d): %s\n%s" % (rc, line[:100], out[-500:]))
        return out


def run(name, pack, out, opts):
    probe, keep = "--probe" in opts, "--keep" in opts
    opts = [o for o in opts if o not in ("--probe", "--keep")]
    found = [e for e, a in sessions().items() if gpu(a) == name]
    if len(found) != 1:
        raise SystemExit("%d open sessions with %s" % (len(found), name))
    vm = VM(found[0]); os.makedirs(out, exist_ok=True)
    print("session", vm.endpoint, flush=True)
    try:
        print(vm.need("nvidia-smi --query-gpu=name,driver_version,memory.total,power.limit --format=csv,noheader || true; nproc; free -g | sed -n 2p; df -h /content | tail -1"), flush=True)
        vm.need("rm -rf /content/parts && mkdir -p /content/parts")
        data = open(pack, "rb").read(); parts = [data[i:i + PART] for i in range(0, len(data), PART)]; t = time.time()
        vm.proxy()
        with concurrent.futures.ThreadPoolExecutor(4) as ex:
            for i, _ in enumerate(ex.map(lambda p: vm.put("content/parts/p%04d" % p[0], p[1]), enumerate(parts))):
                if i % 10 == 9:
                    print("  %d of %d parts, %.0f s" % (i + 1, len(parts), time.time() - t), flush=True)
        vm.need("cd /content && cat parts/p* > pack.tar && rm -r parts && echo '%s  pack.tar' | sha256sum -c -" % hashlib.sha256(data).hexdigest())
        print("uploaded %d MB in %.0f s" % (len(data) >> 20, time.time() - t), flush=True)
        vm.need("tar -xf /content/pack.tar -C /")
        vm.need("dpkg -s libopenexr-3-1-30 libopengl0 libglx0 >/dev/null 2>&1 || { apt-get -qq update; apt-get -qq install -y libopenexr-3-1-30 libopengl0 libglx0; } >/dev/null 2>&1")
        text = vm.sh("bash /content/pr/probe.sh 2>&1")[1]; open(out + "/probe.txt", "w").write(text); print(text[-1500:], flush=True)
        if not probe:
            import shlex
            vm.need("rm -f /content/render.txt; nohup setsid python3 /content/pr/render.py %s > /content/render.txt 2>&1 < /dev/null &" % " ".join(map(shlex.quote, opts)))
            n = 0
            while True:
                time.sleep(20)
                text = (vm.get("content/render.txt") or b"").decode(errors="replace"); open(out + "/render.txt", "w").write(text)
                if text.count("\n") >= n + 20:
                    n = text.count("\n"); print("  render.txt: %d lines" % n, flush=True)
                if re.search(r"^[0-9]+ failed|^Traceback", text, re.M):
                    break
            print(text[-1500:], flush=True)
            sums = vm.need("cd /content && tar -czf out.tar.gz -C pr/out . && rm -rf oparts && mkdir oparts && split -b %d -d -a 4 out.tar.gz oparts/o && sha256sum out.tar.gz && ls oparts" % PART).split()
            names = [s for s in sums if re.fullmatch(r"o\d{4}", s)]
            with concurrent.futures.ThreadPoolExecutor(4) as ex:
                blob = b"".join(ex.map(lambda f: vm.get("content/oparts/" + f), names))
            open(out + "/out.tar.gz", "wb").write(blob)
            if hashlib.sha256(blob).hexdigest() != sums[0]:
                keep = True
                raise SystemExit("the results arrived damaged: the session is kept, " + vm.endpoint)
            subprocess.run(["tar", "-xzf", out + "/out.tar.gz", "-C", out], check=True)
            print("results: %d MB" % (len(blob) >> 20), flush=True)
    finally:
        if not keep:
            stop(vm.endpoint)


def stop(endpoint):
    for _ in range(10):
        try:
            if endpoint not in sessions():
                print("session ended", flush=True); return
            state.client.unassign(endpoint)
        except Exception as e:
            print("stop:", type(e).__name__, flush=True)
        time.sleep(10)
    print("THE VM MAY STILL RUN:", endpoint, flush=True)


if __name__ == "__main__":
    a = sys.argv[1:]
    if a[:1] == ["list"]:
        for e, s in sessions().items():
            print(e, gpu(s))
    elif a[:1] == ["stop"] and len(a) == 2:
        stop(a[1])
    elif a[:1] == ["run"] and len(a) >= 4:
        run(a[1], a[2], a[3], a[4:])
    else:
        raise SystemExit(__doc__)
