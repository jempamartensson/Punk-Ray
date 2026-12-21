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
mkdir -p "$out"
colab new -s $S --gpu "${GPU:-T4}" || exit 1
[ "${KEEP:-0}" = 1 ] || trap 'colab stop -s $S' EXIT
colab upload -s $S "$pack" /content/pack.tar.gz || exit 1
vm tar -xzf /content/pack.tar.gz -C / || exit 1
# (One argument is a shell line on the VM.)
vm 'dpkg -s libopenexr-3-1-30 libopengl0 libglx0 >/dev/null 2>&1 || { apt-get -qq update; apt-get -qq install -y libopenexr-3-1-30 libopengl0 libglx0; } >/dev/null 2>&1'
vm bash /content/pr/probe.sh | tee "$out/probe.txt"
if [ "${PROBE:-0}" != 1 ]; then
  vm python3 /content/pr/render.py "$@" | tee "$out/render.txt"
  vm tar -czf /content/out.tar.gz -C /content/pr/out gpu &&
    colab download -s $S /content/out.tar.gz "$out/out.tar.gz" &&
    tar -xzf "$out/out.tar.gz" -C "$out"
fi
colab usage
