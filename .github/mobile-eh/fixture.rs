use std::panic;

#[inline(never)]
#[no_mangle]
pub extern "C" fn report_drop(value: i32) {
    println!("drop {value}");
}

struct Guard(i32);
impl Drop for Guard {
    fn drop(&mut self) { report_drop(self.0); }
}

#[inline(never)]
#[no_mangle]
pub extern "C-unwind" fn owned_raise(value: i32) -> i32 {
    if std::hint::black_box(value) < 0 { panic::panic_any(value); }
    value
}

#[cfg(not(translated))]
#[inline(never)]
#[no_mangle]
pub extern "C-unwind" fn owned_guarded(value: i32) -> i32 {
    let _guard = Guard(value);
    owned_raise(value) + 7
}

#[cfg(translated)]
extern "C-unwind" { fn owned_guarded(value: i32) -> i32; }

#[allow(unused_unsafe)]
fn main() {
    // Keep the compiler-owned callees linkable from either C projection.
    std::hint::black_box(owned_raise as extern "C-unwind" fn(i32) -> i32);
    std::hint::black_box(report_drop as extern "C" fn(i32));
    panic::set_hook(Box::new(|_| println!("hook")));
    let value = if std::env::args().nth(1).as_deref() == Some("panic") { -19 } else { 5 };
    match panic::catch_unwind(|| unsafe { owned_guarded(std::hint::black_box(value)) }) {
        Ok(v) => println!("return {v}"),
        Err(v) => println!("caught {}", *v.downcast::<i32>().unwrap()),
    }
}
