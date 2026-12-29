#!/bin/bash
# gfx6.sh <work folder> <corpus> <output> [<device>]: the pipelines of sweep.sh made by RADV for a GFX6 card, with no card there:
# Mesa's amdgpu_noop_drm_shim answers for the kernel driver as <device> (pitcairn: the one GFX6 card it knows; Oland, the R7 430,
# is the same generation). ACO, RADV's compiler, makes the machine code when the pipeline is made. Everything is built in the
# container of radv/Dockerfile, from the sources of <work folder>/src, into <work folder>/linux.
set -eu
W=$1; corpus=$2; out=$3; device=${4:-pitcairn}
here=$(cd "$(dirname "$0")" && pwd)
docker build -q --platform linux/arm64 -t 106power/p32-radv "$here" > /dev/null
rm -f "$out".sets.*
"$W/venv/bin/python" -I "$here/../sweep.py" sets "$corpus" "$out.sets"
docker run --rm --platform linux/arm64 --cpus 6 -v "$W:$W" -e W="$W" -e corpus="$corpus" -e out="$out" -e device="$device" \
  106power/p32-radv bash -euc '
  L=$W/linux
  if [ ! -e $L/mesa/lib/libvulkan_radeon.so ]; then
    meson setup $L/build-mesa $W/src/mesa-26.2.4 --prefix=$L/mesa --libdir=lib -Dbuildtype=release -Dvulkan-drivers=amd \
      -Dgallium-drivers= -Dplatforms= -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dopengl=false -Dgles1=disabled \
      -Dgles2=disabled -Dllvm=disabled -Dtools=drm-shim
    ninja -C $L/build-mesa -j6 install
  fi > $L/mesa.txt 2>&1
  export RUSTUP_HOME=$L/rustup CARGO_HOME=$L/cargo CARGO_TARGET_DIR=$L/target RUSTC_WRAPPER=
  if [ ! -x $L/cargo/bin/cargo ]; then
    curl -sSf https://sh.rustup.rs | sh -s -- -y --no-modify-path --profile minimal --default-toolchain nightly-2026-11-03
  fi > $L/rust.txt 2>&1
  export PATH=$L/cargo/bin:$PATH
  cd $W/src/m2v
  cargo build --release -j6 -p metal2vulkan-validation --bin corpus-pipeline --bin corpus-triage > $L/m2v.txt 2>&1
  export VK_DRIVER_FILES=$(ls $L/mesa/share/vulkan/icd.d/radeon_icd.*.json) AMDGPU_GPU_ID=$device
  export LD_PRELOAD=$L/mesa/lib/libamdgpu_noop_drm_shim.so
  vulkaninfo --summary 2>&1 | grep -i "deviceName\|driverInfo\|apiVersion" | tee $L/device.txt
  vulkaninfo --json=0 -o $L/device.json > /dev/null 2>&1 || true
'
