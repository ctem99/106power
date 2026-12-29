# Mesa's RADV and its card-less amdgpu shim, Vulkan's validation layer and Rust, for linux/arm64: metal2vulkan's sweep against
# the GFX6 generation without a card (gfx6.sh).
FROM debian:sid-slim
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates curl git build-essential meson ninja-build \
    pkg-config python3-mako python3-yaml python3-packaging bison flex glslang-tools libdrm-dev libelf-dev libexpat1-dev \
    libzstd-dev zlib1g-dev libvulkan1 vulkan-validationlayers vulkan-tools spirv-tools llvm && rm -rf /var/lib/apt/lists/*
