//! WaveStem: tiny C interface around DeepFilterNet3 (libDF) with the default model
//! compiled into the library, so the plugin needs no model file for denoising.
use df::tract::{DfParams, DfTract, RuntimeParams};
use ndarray::{ArrayView2, ArrayViewMut2};
use std::os::raw::c_float;
use std::panic::{catch_unwind, AssertUnwindSafe};

pub struct WsDf(DfTract);

/// Creates a mono DeepFilterNet3 state (48 kHz). Returns NULL on failure.
#[no_mangle]
pub extern "C" fn wsdf_create(atten_lim_db: c_float, post_filter_beta: c_float) -> *mut WsDf {
    let r = catch_unwind(|| {
        let mut rp = RuntimeParams::default_with_ch(1).with_atten_lim(atten_lim_db);
        if post_filter_beta > 0.0 {
            rp = rp.with_post_filter(post_filter_beta);
        }
        let m = DfTract::new(DfParams::default(), &rp).ok()?;
        Some(Box::into_raw(Box::new(WsDf(m))))
    });
    match r {
        Ok(Some(p)) => p,
        _ => std::ptr::null_mut(),
    }
}

/// Hop size in samples (480 at 48 kHz).
#[no_mangle]
pub extern "C" fn wsdf_frame_length(st: *mut WsDf) -> usize {
    match unsafe { st.as_ref() } {
        Some(s) => s.0.hop_size,
        None => 0,
    }
}

/// Processes one hop. Returns the local SNR, or -1000 on error (output then copies the input).
#[no_mangle]
pub extern "C" fn wsdf_process(st: *mut WsDf, input: *const c_float, output: *mut c_float) -> c_float {
    let s = match unsafe { st.as_mut() } {
        Some(s) => s,
        None => return -1000.0,
    };
    let n = s.0.hop_size;
    let r = catch_unwind(AssertUnwindSafe(|| {
        let i = unsafe { ArrayView2::from_shape_ptr((1, n), input) };
        let o = unsafe { ArrayViewMut2::from_shape_ptr((1, n), output) };
        s.0.process(i, o).ok()
    }));
    match r {
        Ok(Some(v)) => v,
        _ => {
            unsafe { std::ptr::copy_nonoverlapping(input, output, n) };
            -1000.0
        }
    }
}

#[no_mangle]
pub extern "C" fn wsdf_free(st: *mut WsDf) {
    if !st.is_null() {
        unsafe { drop(Box::from_raw(st)) };
    }
}
