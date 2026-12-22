#!/bin/bash
# One T4 session on Colab: start, upload a pack.py archive, probe, render, download, stop.
#   run.sh ARCHIVE.tar.gz OUTDIR [render.py options]     e.g. run.sh small.tar.gz out --spp 64
# PROBE=1 only looks at the VM; KEEP=1 leaves it running (it uses compute units until
# `colab stop -s punkray`). GPU=T4. Sign in once before: colab usage
set -uo pipefail
[ $# -ge 2 ] || { sed -n 2,5p "$0"; exit 2; }
pack=$1 out=$2; shift 2
S=punkray KEY=$HOME/.ssh/colab_ed25519
command -v colab >/dev/null || { echo "uv tool install google-colab-cli"; exit 1; }
# A key of its own: colab sends the public key to the VM.
[ -f "$KEY" ] || ssh-keygen -q -t ed25519 -N '' -C punkray-colab -f "$KEY"
vm() { colab ssh -s $S -i "$KEY" -- "$@" < /dev/null; }
# Until the VM is really gone (the network may be down when the script ends).
stop() {
  for i in 1 2 3 4 5 6 7 8 9 10; do
    colab stop -s $S < /dev/null 2>&1 | tail -1
    colab sessions < /dev/null 2>&1 | grep -q 'No active sessions' && return
    sleep 30
  done
  echo "THE VM MAY STILL RUN: colab stop -s $S"
}
mkdir -p "$out"
# (NEW_OPTS=--high-mem: the high-memory machine, a pool of its own.)
colab new -s $S --gpu "${GPU:-T4}" ${NEW_OPTS:-} || exit 1
[ "${KEEP:-0}" = 1 ] || trap stop EXIT
# Through ssh: `colab upload` timed out on 170 MB.
echo "uploading $(du -h "$pack" | cut -f1)"; t=$SECONDS
colab ssh -s $S -i "$KEY" -- 'cat > /content/pack.tar' < "$pack" || exit 1
sum=$(sha256sum < "$pack" | cut -d' ' -f1)
vm "echo '$sum  /content/pack.tar' | sha256sum -c -" || exit 1
echo "uploaded in $((SECONDS - t)) s"
vm tar -xf /content/pack.tar -C / || exit 1
# (One argument is a shell line on the VM.)
vm 'dpkg -s libopenexr-3-1-30 libopengl0 libglx0 >/dev/null 2>&1 || { apt-get -qq update; apt-get -qq install -y libopenexr-3-1-30 libopengl0 libglx0; } >/dev/null 2>&1'
vm bash /content/pr/probe.sh | tee "$out/probe.txt"
if [ "${PROBE:-0}" != 1 ]; then
  # Detached on the VM, so a dropped connection doesn't end it.
  vm "nohup python3 /content/pr/render.py $(printf '%q ' "$@") > /content/render.txt 2>&1 < /dev/null &"
  until grep -qE '^[0-9]+ failed|^Traceback' "$out/render.txt" 2>/dev/null; do
    sleep 20
    vm cat /content/render.txt > "$out/render.new" && mv "$out/render.new" "$out/render.txt"
  done
  cat "$out/render.txt"
  vm tar -czf /content/out.tar.gz -C /content/pr/out . &&
    vm cat /content/out.tar.gz > "$out/out.tar.gz" &&
    vm "echo '$(sha256sum < "$out/out.tar.gz" | cut -d' ' -f1)  /content/out.tar.gz' | sha256sum -c -" &&
    tar -xzf "$out/out.tar.gz" -C "$out"
fi
colab usage
