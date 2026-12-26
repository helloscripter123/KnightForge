#!/bin/bash
export MSYSTEM=CLANG64
export PATH=/clang64/bin:/usr/bin:$PATH
export PYTHONUTF8=1
export PYTHONIOENCODING=utf-8
export LANG=C
export LC_ALL=C
cd /d/KimiData/build/qemu
ninja -j 12 qemu-system-arm.exe "$@"
