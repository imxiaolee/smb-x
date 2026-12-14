//! Platform drag sources. Only remote locations are accepted; the shell
//! supplies the destination. Never hand credentials or SMB URLs to the shell.
use crate::{model::*, state::AppState};
use std::sync::Arc;
use tauri::State;

#[derive(serde::Deserialize)]
pub struct DragItem {
    source: Location,
    directory: bool,
}
impl DragItem {
    fn name(&self) -> &str { self.source.path.rsplit('/').next().unwrap_or("") }
}

#[tauri::command]
pub async fn drag_remote(items: Vec<DragItem>, state: State<'_, Arc<AppState>>, window: tauri::WebviewWindow) -> Result<()> {
    if items.is_empty() || items.len() > 1000 { return Err("每批请选择 1–1000 项".into()); }
    for item in &items {
        crate::guard_mutation(&item.source)?;
        validate_name(item.name())?;
        state.server(item.source.connection.as_deref().ok_or("缺少 SMB 连接")?)?;
    }
    platform::drag(window, state.inner().clone(), items).await
}

#[tauri::command]
pub async fn pick_folder(window: tauri::WebviewWindow) -> Result<Option<String>> {
    let (tx, rx) = tokio::sync::oneshot::channel();
    window.run_on_main_thread(move || { let _ = tx.send(platform::pick()); }).map_err(err)?;
    rx.await.map_err(err)?
}

#[cfg(target_os = "windows")]
#[path = "native_windows.rs"]
mod platform;

#[cfg(target_os = "macos")]
mod platform {
    use super::*;
    use crate::transfer::Task;
    use std::ffi::{c_char, CStr, CString};
    extern "C" {
        fn mac_pick() -> *mut c_char;
        fn mac_free(path: *mut c_char);
        fn mac_drag(ctx: *const std::ffi::c_void, count: usize) -> bool;
    }
    pub fn pick() -> Result<Option<String>> {
        unsafe {
            let path = mac_pick();
            if path.is_null() { return Ok(None); }
            let value = CStr::from_ptr(path).to_str().map(str::to_owned).map_err(err);
            mac_free(path);
            value.map(Some)
        }
    }
    struct Export {
        state: Arc<AppState>,
        items: Vec<DragItem>,
        names: Vec<CString>,
        batch: Arc<std::sync::Mutex<Option<String>>>,
    }

    pub async fn drag(window: tauri::WebviewWindow, state: Arc<AppState>, items: Vec<DragItem>) -> Result<()> {
        let names = items.iter().map(|i| CString::new(i.name()).map_err(err)).collect::<Result<_>>()?;
        let ctx = Arc::new(Export { state, items, names, batch: Default::default() });
        let (tx, rx) = tokio::sync::oneshot::channel();
        window.run_on_main_thread(move || {
            let ok = unsafe { mac_drag(Arc::as_ptr(&ctx).cast(), ctx.items.len()) };
            let _ = tx.send(ok);
        }).map_err(err)?;
        if rx.await.map_err(err)? { Ok(()) } else { Err("无法启动拖放，请重试".into()) }
    }

    // Each promise delegate owns a strong reference until AppKit releases it.
    #[no_mangle]
    unsafe extern "C" fn promise_retain(ctx: *const Export, index: usize, dir: *mut bool) -> *const c_char {
        Arc::increment_strong_count(ctx);
        let export = &*ctx;
        *dir = export.items[index].directory;
        export.names[index].as_ptr()
    }
    #[no_mangle]
    unsafe extern "C" fn promise_release(ctx: *const Export) { Arc::decrement_strong_count(ctx); }

    #[no_mangle]
    unsafe extern "C" fn promise_write(ctx: *const Export, index: usize, path: *const c_char) -> bool {
        let ctx = &*ctx;
        let Ok(raw) = CStr::from_ptr(path).to_str() else { return false };
        let path = std::path::Path::new(raw);
        let Some(parent) = path.parent() else { return false };
        let Some(name) = path.file_name().and_then(|v| v.to_str()) else { return false };
        if !path.is_absolute() || validate_name(name).is_err() { return false; }
        let dest = Location { connection: None, path: parent.to_string_lossy().into_owned() };
        let task = Task::in_batch(ctx.items[index].source.clone(), dest, name.to_owned(), false, ctx.batch.clone());
        {
            let mut tasks = ctx.state.tasks.lock().unwrap();
            if tasks.iter().filter(|t| !crate::terminal(&t.progress.lock().unwrap().status)).count() >= 1000 {
                return false;
            }
            if ctx.state.queue.send(task.clone()).is_err() { return false; }
            tasks.push(task.clone());
        }
        // AppKit invokes this on the delegate's background operation queue.
        loop {
            let status = task.progress.lock().unwrap().status.clone();
            if crate::terminal(&status) { return status == "success"; }
            std::thread::sleep(std::time::Duration::from_millis(100));
        }
    }
}

#[cfg(not(any(target_os = "windows", target_os = "macos")))]
mod platform {
    use super::*;
    pub fn pick() -> Result<Option<String>> { Err("当前版本仅支持 macOS 和 Windows".into()) }
    pub async fn drag(_: tauri::WebviewWindow, _: Arc<AppState>, _: Vec<DragItem>) -> Result<()> {
        Err("当前版本仅支持 macOS 和 Windows".into())
    }
}
