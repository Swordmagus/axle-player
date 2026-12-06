use std::{env, path::PathBuf};

fn main() {
    println!("cargo:rerun-if-env-changed=MEDIA_PLAYER_BRIDGE_DIR");
    let dir = PathBuf::from(env::var_os("MEDIA_PLAYER_BRIDGE_DIR").expect(
        "Build the C++ playback bridge first and set MEDIA_PLAYER_BRIDGE_DIR to its import library directory",
    ));
    println!("cargo:rustc-link-search=native={}", dir.display());
    println!("cargo:rustc-link-lib=dylib=MediaPlayer.PlaybackBridge");
}
