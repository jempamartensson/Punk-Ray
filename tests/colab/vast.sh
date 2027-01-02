#!/bin/bash
# Rent one machine on vast.ai, render a pack (pack.py) on it, fetch the results, destroy the machine.
#   vast.sh <gpu name, e.g. RTX_PRO_6000_WS> <highest $/h> <pack.tar.gz> <outdir> [render.py options]
# It takes the cheapest verified machine with one such GPU in a data centre, its power limit at least WATTS (590).
# SKIP: offers to pass over; SKIPGEO: countries ("KR CN").
# Needs the vastai tool with an API key, and ~/.ssh/vast_ed25519 on the account. The machine is destroyed when
# this ends in any way, and by a timer of systemd's after LIMIT (150 min) should this script itself be killed.
set -uo pipefail
gpu=$1 max=$2 pack=$3 out=$4; shift 4
KEY=~/.ssh/vast_ed25519; LIMIT=${LIMIT:-150m}; V=$(command -v vastai); mkdir -p "$out"
say() { echo "[$(date +%H:%M:%S)] $*"; }
field() { python3 -c "import json,sys; d=json.load(sys.stdin); print(d.get('$1') if d.get('$1') is not None else '')" 2>/dev/null; }
read -r offer price where < <($V search offers "gpu_name=$gpu num_gpus=1 verified=true rentable=true" --storage 40 -o dph --raw 2>/dev/null |
  W=${WATTS:-590} python3 -c "
import json,os,sys
for x in json.load(sys.stdin):
    if (x.get('gpu_max_power') or 0) >= int(os.environ['W']) and x['reliability2'] > .98 and x.get('hosting_type') == 1 and str(x['id']) not in os.environ.get('SKIP','').split() and (x.get('geolocation') or '')[-2:] not in os.environ.get('SKIPGEO','').split():
        print(x['id'], round(x['dph_total'], 3), x['geolocation']); break")
[ -n "${price:-}" ] || { say "no such machine now"; exit 2; }
say "offer $offer: \$$price/h, $where"
python3 -c "import sys; sys.exit(not $price <= $max)" || { say "price $price is over $max"; exit 2; }
credit=$($V show user --raw 2>/dev/null | field credit)
python3 -c "import sys; sys.exit(not float('${credit:-0}') >= ${MIN_CREDIT:-5})" || { say "credit $credit is under \$${MIN_CREDIT:-5}: ask first (MIN_CREDIT)"; exit 2; }
r=$($V create instance "$offer" --image ubuntu:24.04 --disk 40 --ssh --direct --cancel-unavail --label render \
      --env '-e NVIDIA_DRIVER_CAPABILITIES=all' --raw 2>&1)
id=$(echo "$r" | grep -oE '"new_contract": *[0-9]+' | grep -oE '[0-9]+$')
[ -n "$id" ] || { say "not rented: $(echo "$r" | tail -3 | cut -c1-300)"; $V show instances --raw | head -c 300; exit 2; }
say "rented $id at \$$price/h"; echo "$id" > "$out/instance.txt"
systemd-run --user --quiet --unit "vast-destroy-$id" --on-active="$LIMIT" "$V" destroy instance "$id" -y
gone() { $V show instances --raw 2>/dev/null | python3 -c "import json,sys; sys.exit(any(x['id']==$id for x in json.load(sys.stdin)))"; }
destroy() {
  for i in 1 2 3 4 5 6 7 8 9 10; do
    $V destroy instance "$id" -y >/dev/null 2>&1; sleep 6
    gone && { say "machine destroyed"; systemctl --user stop "vast-destroy-$id.timer" 2>/dev/null; return; }
    sleep 15
  done
  say "THE MACHINE MAY STILL RUN: vastai destroy instance $id"
}
trap destroy EXIT; trap 'exit 1' INT TERM
url=; for i in $(seq 80); do
  st=$($V show instance "$id" --raw 2>/dev/null); s=$(echo "$st" | field actual_status)
  [ "$s" = running ] && url=$($V ssh-url "$id" 2>/dev/null | grep -oE 'ssh://[^ ]+') && [ -n "$url" ] && break
  [ $((i % 8)) = 0 ] && say "status ${s:-?}: $(echo "$st" | field status_msg | head -1 | cut -c1-120)"; sleep 8
done
[ -n "$url" ] || { say "it never started"; exit 1; }
hp=${url#ssh://}; port=${hp##*:}; host=${hp%:*}
SSH=(ssh -i "$KEY" -p "$port" -o IdentitiesOnly=yes -o StrictHostKeyChecking=accept-new -o UserKnownHostsFile="$out/known_hosts"
     -o ConnectTimeout=15 -o ServerAliveInterval=15 -o ServerAliveCountMax=4 -o BatchMode=yes -o LogLevel=ERROR "$host")
vm() { "${SSH[@]}" "$@" < /dev/null; }
ok=; for i in $(seq 30); do vm true 2>"$out/ssh.err" && { ok=1; break; }; sleep 8; done
[ -n "$ok" ] || { say "no ssh: $(tail -1 "$out/ssh.err")"; exit 1; }
say "connected"; vm 'nvidia-smi --query-gpu=name,driver_version,memory.total,power.limit,clocks.max.sm --format=csv,noheader; nproc; df -h / | tail -1'
vm 'touch ~/.no_auto_tmux; export DEBIAN_FRONTEND=noninteractive; apt-get -qq update && apt-get -qq install -y python3 libopenexr-3-1-30 libopengl0 libglx0 libx11-6 libbsd0 >/dev/null 2>&1; echo "packages rc $?"' | tail -1
say "uploading $(du -h "$pack" | cut -f1)"
"${SSH[@]}" 'mkdir -p /content && cat > /content/pack.tar' < "$pack" || exit 1
vm "echo '$(sha256sum < "$pack" | cut -d' ' -f1)  /content/pack.tar' | sha256sum -c - && tar -xf /content/pack.tar -C / && echo /content/pr/lib > /etc/ld.so.conf.d/pr.conf && ldconfig" || exit 1
vm bash /content/pr/probe.sh 2>&1 | tee "$out/probe.txt"
grep -q 'all libraries found' "$out/probe.txt" && grep -q 'OptiX: .*nvoptix' "$out/probe.txt" || { say "a library is missing"; exit 1; }
# DIAG: a script to run there instead of the renders (its output in <outdir>/diag.txt).
if [ -n "${DIAG:-}" ]; then
  for k in 1 2 3 4 5; do "${SSH[@]}" 'mkdir -p /content; cat > /content/diag.sh' < "$DIAG" || true; [ "$(vm 'wc -c < /content/diag.sh' 2>/dev/null)" = "$(wc -c < "$DIAG")" ] && break; sleep 5; done; vm "timeout ${DIAGMAX:-1500} bash /content/diag.sh 2>&1" > "$out/diag.txt"; say "diagnosis rc $?"; exit 0
fi
# One scene first (TRY, a regex), with growing GPU stacks (STACKS, bytes); the run gets the step above the first that works.
stack=
if [ -n "${TRY:-}" ]; then
  works=
  for k in ${STACKS:-24576}; do
    [ -n "$works" ] && { stack=$k; break; }
    vm "PUNKRAY_GPU_STACK=$k python3 /content/pr/render.py --spp 16 --seeds 2 --timeout 120 --filter '$TRY' --out /content/try$k" 2>&1 | tail -5 > "$out/try$k.txt"
    vm "cat /content/try$k/gpu/*.log" > "$out/try$k.log" 2>&1
    if grep -q '^0 failed' "$out/try$k.txt"; then works=$k; stack=$k; say "stack $k: works"; else say "stack $k: fails"; fi
  done
  [ -n "$works" ] || { say "the first scene failed"; exit 1; }
  # (TRYMAX: seconds one trial render may take; one machine rendered 40 times slower than the next)
  slow=$(grep -hoE ' ok +[0-9.]+s' "$out"/try*.txt | grep -oE '[0-9.]+' | awk -v m=${TRYMAX:-1e9} '$1 > m' | head -1)
  [ -z "$slow" ] || { say "slow machine: a trial render took $slow s"; exit 1; }
fi
say "GPU stack ${stack:-default}"
say "rendering"
vm "nohup nvidia-smi --query-gpu=timestamp,power.draw,clocks.sm,utilization.gpu,memory.used,temperature.gpu --format=csv,noheader -l 2 > /content/gpu.csv 2>&1 < /dev/null & ${stack:+PUNKRAY_GPU_STACK=$stack }nohup python3 /content/pr/render.py $(printf '%q ' "$@") > /content/render.txt 2>&1 < /dev/null &"
t=$SECONDS; until grep -qE '^[0-9]+ failed|^Traceback' "$out/render.txt" 2>/dev/null; do
  [ $((SECONDS - t)) -gt 6000 ] && { say "100 min: fetching what there is"; break; }
  sleep 20; vm cat /content/render.txt > "$out/render.new" 2>/dev/null && mv "$out/render.new" "$out/render.txt"
done
say "rendered: $(tail -1 "$out/render.txt")"
vm cat /content/gpu.csv > "$out/gpu.csv"
for i in 1 2 3; do
  vm tar -czf /content/out.tar.gz -C /content/pr/out . && vm cat /content/out.tar.gz > "$out/out.tar.gz" &&
    vm "echo '$(sha256sum < "$out/out.tar.gz" | cut -d' ' -f1)  /content/out.tar.gz' | sha256sum -c -" && tar -xzf "$out/out.tar.gz" -C "$out" && { say "results fetched"; exit 0; }
  sleep 10
done
say "the results did not arrive"; exit 1
