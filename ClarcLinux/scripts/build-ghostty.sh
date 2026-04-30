#!/usr/bin/env bash
set -euo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
linux_dir="$(cd -- "${script_dir}/.." && pwd)"
root="${1:-${GHOSTTY_ROOT:-${linux_dir}/third_party/ghostty}}"
url="${GHOSTTY_URL:-https://github.com/am-will/ghostty.git}"
ref="${GHOSTTY_REF:-81ab8ffa90185221782baf785e85387321e16f8d}"
update="${GHOSTTY_UPDATE:-0}"
flags_string="${GHOSTTY_BUILD_FLAGS:--Dapp-runtime=none -Doptimize=ReleaseFast -Dcpu=baseline}"

if ! command -v git >/dev/null 2>&1; then
    echo "error: git is required to fetch Ghostty" >&2
    exit 1
fi
if ! command -v zig >/dev/null 2>&1; then
    echo "error: zig is required to build Ghostty" >&2
    exit 1
fi

repo_root="$(git -C "${linux_dir}" rev-parse --show-toplevel 2>/dev/null || true)"
if [ -n "${repo_root}" ] && [ "${root}" = "${linux_dir}/third_party/ghostty" ] && [ ! -e "${root}/.git" ]; then
    echo "Initializing Ghostty submodule at ${root}"
    git -C "${repo_root}" submodule update --init --checkout -- "ClarcLinux/third_party/ghostty"
fi

mkdir -p "$(dirname -- "${root}")"
if [ ! -e "${root}/.git" ]; then
    if [ -e "${root}" ] && [ -n "$(find "${root}" -mindepth 1 -maxdepth 1 -print -quit 2>/dev/null)" ]; then
        echo "error: ${root} exists but is not a git checkout" >&2
        exit 1
    fi
    echo "Cloning Ghostty into ${root}"
    git clone --depth=1 "${url}" "${root}"
fi

cd "${root}"
current_url="$(git remote get-url origin 2>/dev/null || true)"
if [ "${update}" = "1" ] && [ -n "${url}" ] && [ "${current_url}" != "${url}" ]; then
    echo "Switching Ghostty origin from ${current_url:-<none>} to ${url}"
    git remote set-url origin "${url}"
fi
if [ "${update}" = "1" ]; then
    echo "Fetching Ghostty origin"
    git fetch --depth=1 origin
fi
if [ -n "${ref}" ]; then
    echo "Checking out Ghostty ref ${ref}"
    git fetch --depth=1 origin "${ref}"
    git checkout --detach FETCH_HEAD
fi

if ! grep -q "linux = 3" src/apprt/embedded.zig 2>/dev/null; then
    echo "error: ${root} does not include the Linux embedded Ghostty platform support required by ClarcLinux" >&2
    echo "hint: use GHOSTTY_URL=https://github.com/am-will/ghostty.git or set GHOSTTY_ROOT to a checkout with PlatformTag.linux" >&2
    exit 1
fi

# Intentionally split on spaces. The Makefile supplies simple Zig -D flags;
# callers that need complex quoting should invoke zig directly in GHOSTTY_ROOT.
read -r -a flags <<< "${flags_string}"
echo "Building Ghostty embedded library with: zig build ${flags[*]}"
zig build "${flags[@]}"

missing=0
for path in \
    "zig-out/include/ghostty.h" \
    "vendor/glad/src/gl.c"; do
    if [ ! -e "${path}" ]; then
        echo "error: missing ${root}/${path}" >&2
        missing=1
    fi
done

if [ -e "zig-out/lib/libghostty.so" ]; then
    library="libghostty.so"
elif [ -e "zig-out/lib/ghostty-internal.so" ]; then
    library="ghostty-internal.so"
    ln -sfn ghostty-internal.so zig-out/lib/libghostty.so
else
    echo "error: missing ${root}/zig-out/lib/libghostty.so or ${root}/zig-out/lib/ghostty-internal.so" >&2
    missing=1
fi

if [ "${missing}" -ne 0 ]; then
    exit 1
fi

echo "Ghostty embedded library is ready at ${root} (${library})"
