#!/bin/bash
# make_linux_release.sh <build dir> <out dir>: the native Linux release from a release build, the portable layout
#   Breakdown/Breakdown, README.txt, lib/, licenses/, resources/{game,settings,saves,logs,runtime/compiler}
# into <out>/Breakdown and <out>/Breakdown-linux.tar.gz. VKD3D_PROTON_LICENSE and VKD3D_LICENSE name the two
# libraries' licence files (their source folders' LICENSE / COPYING). The build: cmake -DXBE_LINUX_GAME_SO=ON
# -DXBE_LINUX_TOOLCHAIN=<static clang and ld.lld> (sdk/cmake/XbeRecompLinux.cmake). Ships no game code: the game code
# library in lib/ is the stand-in made of names only; the player's PC builds the real one.
set -e
B=$(realpath "$1"); O=$(realpath -m "$2"); R=$(cd "$(dirname "$0")/.." && pwd)
cache() { grep "^$1:" "$B/CMakeCache.txt" | cut -d= -f2-; }
VP=$(cache VKD3D_PROTON_DIR); VK=$(cache VKD3D_DIR)
grep -q "^XBE_LINUX_GAME_SO:BOOL=ON" "$B/CMakeCache.txt" || { echo "not a release build (XBE_LINUX_GAME_SO)"; exit 1; }
for f in "$B/Breakdown" "$B/lib/libBreakdown-code.so" "$B/compiler/clang" "$B/compiler/ld.lld" "$B/compiler/xbe_recomp"; do
    [ -f "$f" ] || { echo "$f missing"; exit 1; }
done

P=$O/Breakdown
rm -rf "$P"; mkdir -p "$P/lib" "$P/licenses" "$P/resources/game" "$P/resources/settings" "$P/resources/saves" \
    "$P/resources/logs" "$P/resources/runtime"
# the executable keeps its symbol table (crash call stacks), not its debug info
cp "$B/Breakdown" "$P/"
strip --strip-debug "$P/Breakdown"
cp "$B/lib/libBreakdown-code.so" "$P/lib/"
cp "$VP"/lib*/x86_64-linux-gnu/libvkd3d-proton-d3d12.so "$VP"/lib*/x86_64-linux-gnu/libvkd3d-proton-d3d12core.so "$P/lib/" 2>/dev/null ||
    cp "$VP"/lib*/libvkd3d-proton-d3d12.so "$VP"/lib*/libvkd3d-proton-d3d12core.so "$P/lib/"
cp -L "$VK/lib/libvkd3d-shader.so.1" "$P/lib/"
strip --strip-unneeded "$P"/lib/*.so*
# d3d12 loads d3d12core by name: from beside it
patchelf --set-rpath '$ORIGIN' "$P/lib/libvkd3d-proton-d3d12.so"
# the compiler without a work folder or anything built
rsync -a --exclude work "$B/compiler/" "$P/resources/runtime/compiler/"
strip "$P/resources/runtime/compiler/xbe_recomp"
[ -f "$R/config/pipelines.txt" ] && cp "$R/config/pipelines.txt" "$P/resources/runtime/"
cp "$R/res/breakdown.png" "$P/resources/"
cp "$R/docs/release/README-linux.txt" "$P/README.txt"
cp "$R/sdk/THIRD_PARTY.txt" "$P/licenses/"
cp "$R/sdk/LICENSE" "$P/licenses/XboxXBE-Recomp-LICENSE.txt"
cp "$R/sdk/tools/LLVM-LICENSE.txt" "$P/licenses/"
[ -n "$VKD3D_PROTON_LICENSE" ] && cp "$VKD3D_PROTON_LICENSE" "$P/licenses/vkd3d-proton-LICENSE.txt"
[ -n "$VKD3D_LICENSE" ] && cp "$VKD3D_LICENSE" "$P/licenses/vkd3d-LICENSE.txt"
[ -f "$B/_deps/sdl3-src/LICENSE.txt" ] && cp "$B/_deps/sdl3-src/LICENSE.txt" "$P/licenses/SDL3-LICENSE.txt"
[ -f "$B/_deps/imgui-src/LICENSE.txt" ] && cp "$B/_deps/imgui-src/LICENSE.txt" "$P/licenses/imgui-LICENSE.txt"
chmod 755 "$P/Breakdown" "$P/resources/runtime/compiler/clang" "$P/resources/runtime/compiler/ld.lld" \
    "$P/resources/runtime/compiler/xbe_recomp"

# nothing of the game, nor a path of the machine that built it
if find "$P" \( -name "*.xbe" -o -name "x86_recomp*" -o -name "*.iso" \) | grep -q .; then
    echo "game files in the package"; exit 1
fi
if grep -rl --binary-files=text "/home/" "$P/Breakdown" "$P/lib" >/dev/null 2>&1; then
    echo "warning: a build machine path is in the executable or libraries:"
    grep -rl --binary-files=text "/home/" "$P/Breakdown" "$P/lib"
fi
tar -C "$O" -czf "$O/Breakdown-linux.tar.gz" Breakdown
echo "$O/Breakdown-linux.tar.gz $(du -h "$O/Breakdown-linux.tar.gz" | cut -f1)"
