#!/usr/bin/env bash
# Fork-local (HelaFaye/FEX): install what the upstream self-hosted runners
# have preinstalled, on a GitHub-hosted Ubuntu 24.04 runner (x86-64 or ARM64).
# Called from .github/workflows/setup-env only when runner.environment is
# github-hosted; self-hosted runners are left untouched.
set -uo pipefail

packages=(
  cmake ninja-build pkgconf ccache git
  clang lld llvm llvm-dev libclang-dev
  libssl-dev python3 python3-setuptools python3-xxhash python3-clang squashfs-tools nasm
  qt6-base-dev qt6-declarative-dev
  libgl-dev libegl-dev libx11-dev libxrandr-dev libxcb1-dev libxshmfence-dev libasound2-dev
  libvulkan-dev libwayland-dev libdrm-dev
)

case "$(uname -m)" in
  aarch64)
    # x86 guest test programs are cross-compiled; -m32 needs the multilib cross packages.
    packages+=(
      gcc-x86-64-linux-gnu g++-x86-64-linux-gnu
      gcc-multilib-x86-64-linux-gnu g++-multilib-x86-64-linux-gnu
      libc6-dev-amd64-cross libc6-dev-i386-cross
      libgcc-13-dev-amd64-cross libstdc++-13-dev-amd64-cross
      libgcc-13-dev-i386-cross libstdc++-13-dev-i386-cross
    ) ;;
  x86_64)
    packages+=(gcc g++ gcc-multilib g++-multilib) ;;
  *)
    echo "unsupported host architecture: $(uname -m)" >&2
    exit 1 ;;
esac

sudo apt-get update || exit 1
sudo DEBIAN_FRONTEND=noninteractive apt-get install --yes --no-install-recommends "${packages[@]}" || exit 1

# The runner image also carries a partial LLVM 17 whose Clang CMake package
# lacks its static libraries. Point find_package at the LLVM that the system
# clang is from. Use /usr/bin/clang, not PATH: MinGW jobs put llvm-mingw's
# clang first on PATH.
llvm_prefix="$(dirname "$(dirname "$(readlink -f /usr/bin/clang)")")"
if [ ! -f "$llvm_prefix/lib/cmake/clang/ClangConfig.cmake" ]; then
  echo "no ClangConfig.cmake under $llvm_prefix" >&2
  exit 1
fi
/usr/bin/clang --version | head -n 1
echo "LLVM prefix: $llvm_prefix"
if [ -n "${GITHUB_ENV:-}" ]; then
  {
    echo "LLVM_ROOT=$llvm_prefix"
    echo "Clang_ROOT=$llvm_prefix"
  } >> "$GITHUB_ENV"
fi

# Socket buffer defaults. The pinned gVisor test binaries (RecvMsgTooLarge)
# size a Unix datagram from SO_RCVBUF alone; Linux limits it by SO_SNDBUF, and
# current gVisor uses min(SO_RCVBUF, SO_SNDBUF). Stock Linux has equal
# defaults; some hosted runner images raise rmem_default. Log the values and
# lower rmem_default to wmem_default so the runner matches stock Linux.
for key in net.core.rmem_default net.core.wmem_default net.core.rmem_max net.core.wmem_max; do
  printf '%s = %s\n' "$key" "$(sysctl -n "$key")"
done
rmem_default="$(sysctl -n net.core.rmem_default)"
wmem_default="$(sysctl -n net.core.wmem_default)"
if [ "$rmem_default" -gt "$wmem_default" ]; then
  sudo sysctl -w net.core.rmem_default="$wmem_default" || exit 1
fi

df -h / | tail -n 1
