#!/bin/bash
# build_all.sh - builds 4 ChampSim binaries

set -e
cd ~/PIM_Sri_Charan_Champsim

PTW_HEADER="inc/ptw.h"
NPROC=$(nproc)

cp "$PTW_HEADER" "$PTW_HEADER.bak"

if [ ! -f "Makefile" ]; then
  echo "ERROR: no Makefile."
  exit 1
fi

set_mode () {
  local mode=$1
  sed -i "s|static constexpr ptw_mode MODE\s*=.*|static constexpr ptw_mode MODE         = ptw_mode::${mode};|" "$PTW_HEADER"
  echo ">>> Set MODE = ${mode}"
  grep "static constexpr ptw_mode MODE" "$PTW_HEADER"
}

build_one () {
  local out_name=$1
  local extra_flags=$2
  echo "=========================================="
  echo "  Building: $out_name   flags: '$extra_flags'"
  echo "=========================================="
  make clean > /dev/null 2>&1
  if ! make $extra_flags -j${NPROC} 2>&1 | tail -5; then
    echo "BUILD FAILED for $out_name"
    cp "$PTW_HEADER.bak" "$PTW_HEADER"
    exit 1
  fi
  if [ ! -f bin/champsim ]; then
    echo "BUILD FAILED: bin/champsim not produced"
    cp "$PTW_HEADER.bak" "$PTW_HEADER"
    exit 1
  fi
  mv bin/champsim "bin/${out_name}"
  echo "  -> bin/${out_name} ($(stat -c%s bin/${out_name}) bytes)"
}

set_mode BASELINE
build_one champsim_base_builtin ""

set_mode BASELINE
build_one champsim_base_ramul "USE_RAMULATOR=1"

set_mode PIM
build_one champsim_pim_builtin ""

set_mode PIM
build_one champsim_pim_ramul "USE_RAMULATOR=1"

cp "$PTW_HEADER.bak" "$PTW_HEADER"
rm "$PTW_HEADER.bak"

echo ""
echo "=========================================="
echo "  All 4 binaries built:"
echo "=========================================="
ls -la bin/champsim_*
