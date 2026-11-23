use std::{cell::RefCell, ffi::c_int, panic, slice, str};

use arboard::Clipboard;

thread_local! {
    // Keep the selection owned by the UI thread after the copy call returns.
    static CLIPBOARD: RefCell<Option<Clipboard>> = const { RefCell::new(None) };
}

#[unsafe(no_mangle)]
extern "C" fn slidal_clipboard_set_text(text: *const u8, size: usize) -> c_int {
    if text.is_null() || size == 0 || size > isize::MAX as usize {
        return 0;
    }

    panic::catch_unwind(|| {
        // The C++ caller keeps its string view readable for the duration of the call.
        let bytes = unsafe { slice::from_raw_parts(text, size) };
        let Ok(text) = str::from_utf8(bytes) else {
            return false;
        };

        CLIPBOARD.with(|clipboard| {
            let mut clipboard = clipboard.borrow_mut();
            if let Some(clipboard) = clipboard.as_mut() {
                return clipboard.set_text(text).is_ok();
            }

            let Ok(mut new_clipboard) = Clipboard::new() else {
                return false;
            };
            if new_clipboard.set_text(text).is_err() {
                return false;
            }
            *clipboard = Some(new_clipboard);
            true
        })
    })
    .unwrap_or(false)
    .into()
}
