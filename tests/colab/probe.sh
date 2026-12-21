#!/bin/bash
# What the VM has: GPU, driver, OptiX library, glibc, and what the binary misses.
nvidia-smi --query-gpu=name,driver_version,memory.total --format=csv,noheader
grep PRETTY /etc/os-release; ldd --version | head -1; nproc; free -g | sed -n 2p
nvcc --version 2>/dev/null | tail -1
echo "OptiX: $(ldconfig -p | grep nvoptix || find / -name 'libnvoptix*' -not -path '/proc/*' 2>/dev/null | head -3)"
b=$(dirname "$0")/bin/punkray-cuda
[ -x "$b" ] && { ldd "$b" | grep 'not found' || echo "punkray-cuda: all libraries found"; }
exit 0
