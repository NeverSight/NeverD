
use std::panic;

#[no_mangle]
#[inline(never)]
pub extern "C" fn noisy_dropped(id: i32) {
    println!("drop {}", id);
}

pub struct Noisy(pub i32);
impl Drop for Noisy {
    #[inline(always)]
    fn drop(&mut self) {
        noisy_dropped(self.0);
    }
}

#[no_mangle]
#[inline(never)]
pub extern "C-unwind" fn rust_raise(value: i32) -> i32 {
    if value != 0 {
        panic::panic_any(value);
    }
    value
}

#[cfg(not(translated))]
#[no_mangle]
#[inline(never)]
pub extern "C-unwind" fn inner(fail: i32) -> i32 {
    let _a = Noisy(1);
    rust_raise(fail) + 7
}

#[cfg(not(full_translation))]
#[no_mangle]
#[inline(never)]
pub extern "C-unwind" fn outer(fail: i32) -> i32 {
    let _b = Noisy(2);
    match panic::catch_unwind(|| call_inner(fail)) {
        Ok(v) => v,
        Err(payload) => match payload.downcast::<i32>() {
            Ok(v) => -*v,
            Err(_) => -1000,
        },
    }
}

#[cfg(translated)]
extern "C-unwind" {
    fn inner(fail: i32) -> i32;
    #[cfg(full_translation)]
    fn outer(fail: i32) -> i32;
}

#[allow(unused_unsafe)]
fn call_outer(v: i32) -> i32 {
    unsafe { outer(v) }
}

#[allow(unused_unsafe)]
fn call_inner(v: i32) -> i32 {
    unsafe { inner(v) }
}

fn main() {
    std::hint::black_box(std::ptr::drop_in_place::<Noisy> as unsafe fn(*mut Noisy));
    std::hint::black_box(
        std::ptr::drop_in_place::<Box<dyn std::any::Any + Send>>
            as unsafe fn(*mut Box<dyn std::any::Any + Send>),
    );
    panic::set_hook(Box::new(|_| println!("hook")));
    {
        let _first = Noisy(0);
    }
    println!("normal = {}", call_outer(0));
    println!("panic = {}", call_outer(3));
    match panic::catch_unwind(|| call_inner(5)) {
        Ok(v) => println!("returned {}", v),
        Err(payload) => match payload.downcast::<i32>() {
            Ok(v) => println!("main caught {}", *v),
            Err(_) => println!("main caught something else"),
        },
    }
}

#[cfg(full_translation)]
#[export_name = "core::ptr::drop_in_place<alloc::boxed::Box<dyn$<core::any::Any,core::marker::Send>,alloc::alloc::Global> >"]
pub unsafe extern "C-unwind" fn drop_box_at(p: *mut Box<dyn std::any::Any + Send>) {
    std::ptr::drop_in_place(p);
}
