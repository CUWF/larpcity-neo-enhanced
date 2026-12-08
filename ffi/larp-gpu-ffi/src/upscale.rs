//! What the C++ run path's upscaler import hook needs beside the exports of
//! lib.rs (apps/larp imports.cpp, the Rust's run.rs `dlss`). Declared in
//! `include/larp/ffi/gpu_rust_runtime.h`.

/// `dlssfg::prepare`: each frame generator's line, joined by `\n`, into
/// `buf` (`cap` bytes, no terminator). Returns the text's whole length, of
/// which the first `min(length, cap)` bytes were written. The layer keeps
/// its answers, so a second call (for a larger buffer) asks nothing again.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn larp_rs_dlssfg_prepare(buf: *mut u8, cap: usize) -> usize {
    let text = larp_gpu::dlssfg::prepare().join("\n");
    let n = text.len().min(cap);
    if !buf.is_null() && n != 0 {
        // SAFETY: the caller gave `cap` writable bytes at `buf`.
        unsafe { std::ptr::copy_nonoverlapping(text.as_ptr(), buf, n) };
    }
    text.len()
}
