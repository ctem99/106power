#!/bin/bash
# linked.sh <work folder> <output>: RenderBox's fragment functions with linked functions (draw/, "linked") made by RADV for the
# card-less GFX6 device of gfx6.sh, which has built what this uses.
set -eu
W=$1
here=$(cd "$(dirname "$0")/.." && pwd)
docker run --rm --platform linux/arm64 --cpus 6 -v "$W:$W" -v "$here:$here:ro" -e W="$W" -e here="$here" 106power/p32-radv bash -euc '
  L=$W/linux
  export RUSTUP_HOME=$L/rustup CARGO_HOME=$L/cargo CARGO_TARGET_DIR=$L/target PATH=$L/cargo/bin:$PATH
  mkdir -p /tmp/draw && cp -r $here/draw/src /tmp/draw/ && cp $W/src/m2v/rust-toolchain.toml /tmp/draw/
  sed "s|M2V|$W/src/m2v|" $here/draw/Cargo.toml > /tmp/draw/Cargo.toml
  cd /tmp/draw && cargo build --release -j6 >&2
  export VK_DRIVER_FILES=$(ls $L/mesa/share/vulkan/icd.d/radeon_icd.*.json) AMDGPU_GPU_ID=pitcairn
  export LD_PRELOAD=$L/mesa/lib/libamdgpu_noop_drm_shim.so
  $L/target/release/p32-draw linked $W/lib/RenderBox.metallib
' > "$2" 2> "$2.err"
