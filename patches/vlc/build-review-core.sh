#!/usr/bin/env bash
# Run in a Windows MSYS2 MINGW64 shell. Both arguments are MSYS-style paths.
set -euo pipefail
export PATH="/mingw64/bin:/usr/bin:$PATH"
release_lock=
if [[ ${1:-} == --expect-release-hashes ]]; then
    [[ $# -ge 3 ]] || { echo "Supply Dependencies.lock and the build arguments." >&2; exit 2; }
    release_lock=$(realpath -- "$2")
    shift 2
    [[ $# == 3 && ${VLC_REVIEW_TEST_RESIZE_PRESENT:-0} != 1 ]] ||
        { echo "Release verification requires production D3D11 with pinned AMF headers." >&2; exit 2; }
fi
output_hash() {
    local file=$1 entry=$2 expected actual
    actual=$(sha256sum < "$file"); actual=${actual%% *}
    if [[ -n $release_lock ]]; then
        expected=$(awk -F '\t' -v entry="$entry" '$2==entry {print $1; n++} END {if(n!=1) exit 1}' "$release_lock") ||
            { echo "Expected exactly one release pin for $entry" >&2; return 1; }
        [[ $expected == "$actual" ]] || { echo "Release hash mismatch for $entry (actual $actual)" >&2; return 1; }
    fi
    printf '%s  %s\n' "$actual" "$file"
}
if [[ $# -lt 2 || $# -gt 3 ]]; then
    echo "Usage: bash build-review-core.sh [--expect-release-hashes Dependencies.lock] PRISTINE_VLC_SOURCE NEW_BUILD_DIRECTORY [AMF_1.5.2_HEADERS_TAR_GZ]" >&2
    exit 2
fi
src=$(cd -- "$1" && pwd -P)
dest_parent=$(cd -- "$(dirname -- "$2")" && pwd -P)
dest="$dest_parent/$(basename -- "$2")"
patches=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
case "$dest/" in "$src/"*) echo "Choose a build directory outside the source." >&2; exit 2;; esac
if [[ -e "$dest" ]]; then echo "The build directory already exists." >&2; exit 2; fi
if [[ "${MSYSTEM:-}" != MINGW64 ]]; then echo "Use the MSYS2 MINGW64 shell." >&2; exit 2; fi
if [[ "${VLC_REVIEW_TEST_RESIZE_PRESENT:-0}" == 1 && $# != 3 ]]; then
    echo "The private resize test requires the D3D11 renderer build." >&2; exit 2
fi
# Keep VLC's help/build strings independent of wall clock, account and machine.
export SOURCE_DATE_EPOCH=0 VLC_COMPILE_BY=MediaPlayer VLC_COMPILE_HOST=review-x64
export PKG_CONFIG_PATH=/mingw64/lib/pkgconfig
export PKG_CONFIG_LIBDIR=/mingw64/lib/pkgconfig
git_exe=$(command -v git)
verify() {
    local actual
    actual=$(sha256sum < "$2")
    if [[ "${actual%% *}" != "$1" ]]; then echo "Unexpected source bytes in $2" >&2; exit 1; fi
}
base_patch="$patches/frame-seek.patch"
if [[ ! -f "$base_patch" ]]; then
    echo "Place frame-seek.patch and the numbered review patches beside this script." >&2
    exit 2
fi
verify c4e3693c0dd47f5393bc5d44337d129449115df8eb3f45fb1226743f351a5ee5 "$base_patch"
verify cf026a2da615c7af2ff596ab46e29114806f288ada4029732d1cc3a0be459c5f "$patches/0002-redraw-on-host-resize.patch"
verify e54da482eb928071f22bc97c2a8125f3e251d657fd66750f1ed3813b240e7659 "$patches/0004-frame-step-owner-lock.patch"
verify 718e3ed0d0cc2afb7e40fbad301688ed80597b2b2cddebe78d8ee8ca453a570a "$patches/0006-paused-video-preroll-pts.patch"
verify 7ce516189f19072d3a002002d765f62ebec54931d6975b5a1c15b69ed3c21955 "$patches/0001-mmdevice-destroy-init-semaphore.patch"
verify d1a5e6358d37696d06808897a1eb26d054f3a302be768dffae1006b997d9ddff "$patches/0010-retained-resize-and-preroll.patch"
if [[ $# == 3 ]]; then
    verify 479dac53abb7e0e38d59d1573a43ea4464dd3e4cbe7239b57a12fea17deef6e9 "$patches/0011-bounded-host-and-backbuffer.patch"
    amf=$(realpath -- "$3")
    amf_sha=b992d4a1f59f7b1c789d03e7bd9876417a569fb239bfe2e2178f2434ae18653bbacc912de2b8a5f8ff0a85fad28b0c1091c2a8d3417407a37c22c1e907e4c159
    actual=$(sha512sum < "$amf")
    [[ ${actual%% *} == "$amf_sha" ]] || { echo "Unexpected AMF archive" >&2; exit 1; }
    verify 06ed8f91ed216b575484d246177a55062fe4ac5d14e9501ed7a6fbb28dff3971 "$patches/0003-fit-embedded-host.patch"
    verify a21b18a1eff572d762dd9aa2bbc4ed54133eff3fefbfd0db996ca112757625c5 "$patches/0005-d3d11-recover-failed-preparation.patch"
    verify f888cb7f673d2dee5f23968d2ee11a14557bd90b0c33adfa40171704a722e66d "$patches/0007-d3d11-color-target.patch"
    verify 2f3ce65606f7f0e924960d1a9203cd5a03d8d2444ae64a257ec97384d594c534 "$patches/0008-fit-before-present.patch"
    verify d141457f4aa65da856ccf1cc78f1d871fb8682cb4acabdf6f2fdcdbede780259 "$patches/0009-composition-surface.patch"
    verify b54c97c9c59f959f2c487fde13bcc2c4c9839ada0fd142232f8c8591d5cabc93 "$src/modules/video_output/win32/events.c"
    verify 626362db67616a4bc25d517de024ef41244e10176bb825faa46a70251fdfef07 "$src/modules/video_output/win32/events.h"
    verify eb1217fb82f030dcca7a66ad162787295edbef85eb7bd56b4f01fbdccc54c6e2 "$src/modules/video_output/win32/common.c"
    verify 5f6227c9f076e72a2c9bae1c08e3ac2f842168cbe95b2596febac0f2b7ac238b "$src/modules/video_output/win32/direct3d11.c"
    verify cbeda1fd8e7814a3f21dae8e4efe69104a5339a5bf04dcc653d1b541f4595d69 "$src/modules/video_output/win32/d3d11_scaler.cpp"
    verify cf2ccfbc064bc39711b62457fdcefe29d90b8fd4b83a7e81bd15eb4cca453603 "$src/modules/video_chroma/d3d11_fmt.c"
fi
(cd -- "$src" && sha256sum -c - <<'SOURCE_HASHES'
c7bcaf177da5c08caf19fa11375de1b5a5fcd4ad4a351311ae5635f783fe51b4  src/input/es_out.c
bba206618dfaf18c95bd329f8255a622b6f221be581d69258d38eea3456ef29d  src/input/input.c
db43fa202b20d46d138e89ff851ee86cd0b920ff9b14e12813ff7b7d141dc292  src/video_output/video_output.c
2f63c0c231839395b32ec01e68b70a6c4ad24cfba7a51e689c23ba536fd2cc7e  src/video_output/vout_internal.h
b60f55b021ace44f67a0402297a1cbe7a8b3c0235fda0450e3cf1ab75a6a3258  src/input/decoder.c
606383f32ae66203ea84ad34204a39447da9be84ed27e6cb62a2752c784a77c2  src/input/decoder.h
1e9da502f2bf9cc46d2b30af7b2a0db3b2c61c3f33ae862d0cf8c9d6177a2b8b  src/video_output/control.h
43ecdecfa883213048278f232c874b9680a62149e343715a63505a3548c0c59b  src/video_output/vout_control.h
0b57d9cd5de1bbb5701858be3842b1bfee294b1bc68710cde0bc3bb6a49a9836  src/input/input_internal.h
c2f00923df9ae8f5a53754c27056e21032dedc33d2bc33f1b287995c2bc0d207  src/input/resource.c
1002e48e43243a2596e81dd08ea661b801d2ebdf150824c4c5fa9194a6bb99b3  src/input/resource.h
68258552be32558df816637358b2921a1e51e9f4ebbacd18beb3eec09def4eb8  src/input/var.c
e22d5b9ddd17afa002c2bd6069dd273acdb9905b76c97c0bea714a9e32ed91c4  src/misc/picture.c
df2f16bc8a9068d3426774b50dcaba6d460210abdcf7d5ecc2a46773cb95cb43  src/misc/picture.h
01a95f861bfa83b1cfbe6a4872a13102040a1eef0c33410edf6eb3a9e66b39b8  src/misc/variables.c
b1c77800f0102a2dfd58c873f35509c5d33af7e939244e5e5e59cbc93387cfac  src/misc/variables.h
SOURCE_HASHES
)
mkdir -- "$dest"
mkdir -- "$dest/source" "$dest/build"
cp -a -- "$src/." "$dest/source/"
cd -- "$dest/source"
# A fresh source directory may live inside someone else's repository.
export GIT_CEILING_DIRECTORIES="$dest"
"$git_exe" -c core.autocrlf=false apply --whitespace=nowarn "$base_patch"
verify 23edb237146dcae003850f06cf5522c2a690aebb00851ff9c901b33b6ea20018 src/video_output/video_output.c
"$git_exe" -c core.autocrlf=false apply --whitespace=nowarn "$patches/0002-redraw-on-host-resize.patch"
verify 3e5d333c1c92948ef0f407277d5bfb11bb8b594fe038d8a9aa8f45346e2dad35 src/video_output/video_output.c
verify 8986d2e1b13cd7e01e94b75cf276411de75e5eccdef959adbeb11e86539d66f7 src/video_output/host_resize_wait.h
"$git_exe" -c core.autocrlf=false apply --whitespace=nowarn "$patches/0004-frame-step-owner-lock.patch"
verify be17dd3686ec47c5b5f02dc70b47985da990944a611793e73d5b711582a175fc src/input/decoder.c
verify 90832e21c5bbc775a192f4603ae561fd42cff6eec7a9c4e6aaf7251d303d3ede src/video_output/video_output.c
"$git_exe" -c core.autocrlf=false apply --whitespace=nowarn "$patches/0006-paused-video-preroll-pts.patch"
verify d94df1842840aca7f48680ccfd7403fa0db33a20d16d4ba4e8483c4cb8eb18a1 src/input/decoder.h
verify da5206667ff333d050f005cf6f198142bb6afaa0228d785e066054cef1255e4e src/input/decoder.c
verify 13f3709786c4c0f72d0ff3e6f3909a56c60d5903ddb394f11a2b64916676faea src/input/es_out.c
verify fa7b27fe511c663eedb427ebd880a981eb00c154a791f96cfad5ae23806f7ec1 src/input/input.c
verify 910ee62793d0cc94ed145b3bdf8438e56dda46741b8846fc396db6cde8010a60 modules/audio_output/mmdevice.c
"$git_exe" -c core.autocrlf=false apply --whitespace=nowarn "$patches/0001-mmdevice-destroy-init-semaphore.patch"
verify b4c12e7a59bd2b93526c69bd9965bccf9e5e5c9c2d9b822e63f4b61a44298a4e modules/audio_output/mmdevice.c
"$git_exe" -c core.autocrlf=false apply --whitespace=nowarn "$patches/0010-retained-resize-and-preroll.patch"
verify f88012adc9291edc9d07cbb01ef64660c68093388a25bf28cf4558de454a58f5 src/video_output/video_output.c
verify be20c9f5c55d6b0c32b78da42f71e47a54bf3aabace6c66f28448125270944e4 src/input/decoder.c
verify 19c46f1a568d5e76369ab39393b28a5416c208227383b8d1fb8b7c25dd4aa0a9 src/video_output/vout_internal.h
verify 58e69083fd18884441d9203160f33d2e75f4033ff8a28115b30f0f9c929a36d9 src/video_output/control.h
verify c80066f0ccd1fe322dfb161f2af6b31863f62c61284cc036253107a0144cb34d src/video_output/vout_control.h
verify 256b3f1f0d3a0ed06c7c62ef3f90be325839ac858d3616ff8ad23c498cfbe981 src/input/input_internal.h
verify 7f9a49030114c417ef00971b310fdb8f181e076356704a7393616ae45b8677e5 src/input/resource.c
verify 5632a6f3e99c253867f04fe79c64b0df0716ecb4d551ffe90331ab83492745e0 src/input/resource.h
verify 1c43c7f6ed025934493566ceafc9b30d8cfefe7fce02fea97a3090a0cf1c4f93 src/input/var.c
verify 1cf5fda49f7bc0da28cd1c9856caedcc7b8e2de7e9912805ec9df05d48fcc681 src/misc/picture.c
verify 6113a346ee7f567cc3e8a2f5bc20724a8f765a2ec7361d886cd0ae42c627d618 src/misc/picture.h
verify 99b76e1491d0822695611607d692e326177dea39f86bb326fb6d5c35e0a4f198 src/misc/variables.c
verify f15fc3c0ccb5f768f10a39966bae3d6f9cd2f96c768d6e549aaa58dbe9f06a3d src/misc/variables.h
if [[ -n ${amf:-} ]]; then
    "$git_exe" -c core.autocrlf=false apply --whitespace=nowarn "$patches/0003-fit-embedded-host.patch"
    "$git_exe" -c core.autocrlf=false apply --whitespace=nowarn "$patches/0005-d3d11-recover-failed-preparation.patch"
    verify 181199044b0884c1fb61d7b11dd019915e2d007e755716c88c47609211350237 modules/video_output/win32/direct3d11.c
    "$git_exe" -c core.autocrlf=false apply --whitespace=nowarn "$patches/0007-d3d11-color-target.patch"
    verify e0e87940ac5225f798f4fde96bcdf5a63372f46ef1a887f11932a067250c5818 modules/video_output/win32/direct3d11.c
    "$git_exe" -c core.autocrlf=false apply --whitespace=nowarn "$patches/0008-fit-before-present.patch"
    verify 6f1e1a6b9a0e91972db8ff03b91c5a8ca871ff6fa58e7fa0a1556714d7539f79 modules/video_output/win32/common.c
    verify 4af13cbbef4f78233b3be5abda0bd31707e58dca5d5240eacb2c2bc50f7e6629 modules/video_output/win32/direct3d11.c
    "$git_exe" -c core.autocrlf=false apply --whitespace=nowarn "$patches/0009-composition-surface.patch"
    verify c0f0aab80e9868415e05d13c6d2e2668fe8c60be88d708740434324eb02d8416 modules/video_output/win32/common.c
    verify 405dd66ab32168cbaa8280aa12f4a3e55c202a0ad8cc64eaa62f521444853bfb modules/video_output/win32/direct3d11.c
    verify 6248b7690ff551aa8c8e8ac13a48212c2818e1a3262a2e4dae1f100db6a86339 modules/video_output/win32/events.c
    verify 6d09da7a483456bd42418aa7ab05a1d4105164420db89f3d31463ad36adccf02 modules/video_output/win32/events.h
    verify cbeda1fd8e7814a3f21dae8e4efe69104a5339a5bf04dcc653d1b541f4595d69 modules/video_output/win32/d3d11_scaler.cpp
    verify cf2ccfbc064bc39711b62457fdcefe29d90b8fd4b83a7e81bd15eb4cca453603 modules/video_chroma/d3d11_fmt.c
    "$git_exe" -c core.autocrlf=false apply --whitespace=nowarn "$patches/0011-bounded-host-and-backbuffer.patch"
    verify f3047f7e3744bef06415fbcf163d01b52b6955f798554109a55b38a30fb0df0f modules/video_output/win32/events.c
    verify 4a0db8747b331139de652e9b1beebf89e5937dc9dd51f7085c1715a438a662c5 modules/video_output/win32/direct3d11.c
    verify 22bda90d0e73b9dbd7dd1649ee1c2b3d861e355e00439ebd6e4e853bb340a50e "$patches/0012-renderer-format-and-host-status.patch"
    "$git_exe" -c core.autocrlf=false apply --whitespace=nowarn "$patches/0012-renderer-format-and-host-status.patch"
    verify d915fc80df09c314207da64232b622cda8ee94a2582a0dd02ed9a351b7057cbd modules/video_output/win32/events.c
    verify 213fa3cd6802c4ca22be95cd88b5775666c845580e3034be0906f724f9ef9fd4 modules/video_output/win32/events.h
    verify 6e4a1f88a703026a63831a30e5dd300d25ac650bf263f0e8ba80c114c4d2ffba modules/video_output/win32/common.c
    verify 9b81633c3e49594a4fb8d790853be6219a1f2808b431f247853bac499fb1b06b modules/video_output/win32/direct3d11.c
    if [[ "${VLC_REVIEW_TEST_RESIZE_PRESENT:-0}" == 1 ]]; then
        verify e904dcefd90ea9117eb6ce67c211170aa638188fd370c115bb862d1570c9d246 "$patches/tests/resize-present-test.patch"
        verify dc1ed34a4914ec33649e37c440a194dca7e9edb02a66575e2575e8a7d48562d5 "$patches/tests/resize_present_hooks.h"
        "$git_exe" -c core.autocrlf=false apply --whitespace=nowarn "$patches/tests/resize-present-test.patch"
        cp -- "$patches/tests/resize_present_hooks.h" modules/video_output/win32/
    fi
    tar -xzf "$amf" --strip-components=1 -C include amf-headers-v1.5.2/AMF
fi
if [[ ! -f configure ]]; then ./bootstrap; fi
cd -- "$dest/build"
CC=gcc CXX=g++ BUILDCC=gcc ../source/configure \
    --host=x86_64-w64-mingw32 --build=x86_64-pc-msys --disable-dependency-tracking \
    --disable-lua --disable-avcodec --disable-avformat --disable-swscale \
    --disable-postproc --disable-a52 --disable-qt --disable-skins2 \
    --disable-freetype --disable-fribidi --disable-libgcrypt --disable-update-check \
    --disable-dbus --disable-notify --disable-taglib --disable-live555 --disable-vdpau \
    --disable-libplacebo --disable-chromecast --disable-mad \
    CFLAGS='-O2 -fno-strict-aliasing' CXXFLAGS='-O2 -fno-strict-aliasing' LDFLAGS='-static-libgcc -Wl,--no-insert-timestamp,--nxcompat,--dynamicbase,--high-entropy-va'
jobs=${JOBS:-$(nproc)}
make "-j$jobs" -C compat
make "-j$jobs" -C src
output_hash src/.libs/libvlccore.dll runtimes/vlc-x64/libvlccore.dll
cd modules
make "-j$jobs" audio_output/mmdevice.lo module.rc.lo
printf '%s\n' EXPORTS vlc_entry__3_0_0f vlc_entry_copyright__3_0_0f vlc_entry_license__3_0_0f > .libs/mmdevice-review.def
gcc -shared -Wl,--no-insert-timestamp,--nxcompat,--dynamicbase,--high-entropy-va -static-libgcc \
    -o .libs/libmmdevice_plugin.dll .libs/mmdevice-review.def .libs/module.rc.o audio_output/.libs/mmdevice.o \
    ../compat/.libs/libcompat.a ../src/.libs/libvlccore.dll.a -Wl,-Bstatic -lssp -Wl,-Bdynamic -lole32 -luuid
output_hash .libs/libmmdevice_plugin.dll runtimes/vlc-x64/plugins/audio_output/libmmdevice_plugin.dll
if [[ -z ${amf:-} ]]; then exit 0; fi
parts=(direct3d11 d3d11_quad d3d11_shaders common d3d11_scaler d3d11_tonemap events sensors win32touch)
objects=()
targets=()
for part in "${parts[@]}"; do
    targets+=("video_output/win32/libdirect3d11_plugin_la-$part.lo")
    objects+=("video_output/win32/.libs/libdirect3d11_plugin_la-$part.o")
done
make "-j$jobs" 'CPPFLAGS=-I$(top_srcdir)/include -I$(top_builddir)/include -D__USE_MINGW_ANSI_STDIO=1 -DHAVE_AMF_SCALER=1 -DHAVE_ID3D11VIDEODECODER=1' \
    libchroma_copy.la libd3d11_common.la module.rc.lo "${targets[@]}" hw/amf/libdirect3d11_plugin_la-amf_helper.lo
printf '%s\n' EXPORTS vlc_entry__3_0_0f vlc_entry_copyright__3_0_0f vlc_entry_license__3_0_0f > .libs/direct3d11-review.def
# VLC 3's libtool expands absolute .la dependency paths at spaces. Link the same
# objects/import library directly so a review directory may contain spaces.
g++ -shared -Wl,--no-insert-timestamp,--nxcompat,--dynamicbase,--high-entropy-va -static-libgcc -static-libstdc++ \
    -o .libs/libdirect3d11_plugin.dll .libs/direct3d11-review.def .libs/module.rc.o "${objects[@]}" \
    hw/amf/.libs/libdirect3d11_plugin_la-amf_helper.o -Wl,--whole-archive .libs/libchroma_copy.a \
    .libs/libd3d11_common.a -Wl,--no-whole-archive ../compat/.libs/libcompat.a ../src/.libs/libvlccore.dll.a \
    -Wl,-Bstatic,--whole-archive -lwinpthread -Wl,--no-whole-archive -lssp -Wl,-Bdynamic -ladvapi32 -lole32 -luuid -lgdi32
output_hash .libs/libdirect3d11_plugin.dll runtimes/vlc-x64/plugins/video_output/libdirect3d11_plugin.dll
