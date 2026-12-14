fn main() {
    println!("cargo:rerun-if-changed=native");
    match std::env::var("CARGO_CFG_TARGET_OS").unwrap().as_str() {
        "macos" => {
            cc::Build::new().file("native/mac.m").flag("-fobjc-arc").compile("smbx_native");
            println!("cargo:rustc-link-lib=framework=AppKit");
        }
        "windows" => {
            cc::Build::new().cpp(true).file("native/windows.cpp").flag_if_supported("/EHsc")
                .compile("smbx_native");
            for lib in ["ole32", "shell32", "uuid", "user32"] {
                println!("cargo:rustc-link-lib={lib}");
            }
        }
        _ => {}
    }
    tauri_build::build()
}
