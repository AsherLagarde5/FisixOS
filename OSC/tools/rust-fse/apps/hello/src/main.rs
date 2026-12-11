#![no_std]
#![no_main]
//! Hello world .fse, in Rust. Build with `../build.sh hello`.

use fisix::{Api, FisixApi};

#[no_mangle]
pub extern "C" fn fse_main(api: *const FisixApi) -> i32 {
    let api = unsafe { Api::new(api) };
    api.print("Hello from FisixOS, from Rust!");
    api.newline();
    api.print("Built with cargo, no_std, custom FisixOS target.");
    api.newline();
    0
}
