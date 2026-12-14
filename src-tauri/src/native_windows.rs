use super::*;
use crate::provider::Reader;
use tauri::async_runtime::block_on;

extern "C" {
    fn win_pick(path: *mut u16, capacity: usize) -> i32;
    fn win_drag(data: *mut std::ffi::c_void) -> i32;
}

pub fn pick() -> Result<Option<String>> {
    let mut path = vec![0u16; 32768];
    let n = unsafe { win_pick(path.as_mut_ptr(), path.len()) };
    match n {
        0 => Ok(None),
        n if n > 0 => String::from_utf16(&path[..n as usize]).map(Some).map_err(err),
        _ => Err("无法打开文件夹选择器".into()),
    }
}

struct Export {
    state: Arc<AppState>,
    items: Vec<DragItem>,
    files: Vec<(Location, Vec<u16>, Entry)>,
    error: Arc<std::sync::Mutex<Option<String>>>,
}

pub async fn drag(_: tauri::WebviewWindow, state: Arc<AppState>, items: Vec<DragItem>) -> Result<()> {
    let (tx, rx) = tokio::sync::oneshot::channel();
    // A dedicated OLE apartment keeps Explorer's synchronous reads off the UI thread.
    std::thread::Builder::new().name("SMB drag".into()).spawn(move || {
        let error = Arc::new(std::sync::Mutex::new(None));
        let export = Box::new(Export { state, items, files: Vec::new(), error: error.clone() });
        // Ownership passes to IDataObject, including on cancellation.
        let status = unsafe { win_drag(Box::into_raw(export).cast()) };
        let result = match error.lock().unwrap().take() {
            Some(e) => Err(e),
            None if status < 0 => Err(format!("无法拖出文件 (0x{status:08X})")),
            None => Ok(()),
        };
        let _ = tx.send(result);
    }).map_err(err)?;
    rx.await.map_err(err)?
}

impl Export {
    async fn scan(&mut self) -> Result<()> {
        let mut files = Vec::new();
        for item in &self.items {
            let mut provider = self.state.provider(&item.source).await?;
            let root = provider.stat(&item.source.path).await?.ok_or("源文件不存在")?;
            if root.is_dir != item.directory { return Err("源文件在传输期间发生变化".into()); }
            let mut stack = vec![(item.source.clone(), item.name().to_owned(), root)];
            while let Some((location, path, entry)) = stack.pop() {
                if entry.is_link { return Err("不支持复制符号链接".into()); }
                let wide: Vec<_> = path.encode_utf16().chain([0]).collect();
                if wide.len() > 260 { return Err(format!("路径过长，请使用下载到…：{path}")); }
                if entry.is_dir {
                    for child in provider.list(&location.path).await? {
                        stack.push((location.child(&child.name)?, format!("{}\\{}", path, child.name), child));
                    }
                }
                files.push((location, wide, entry));
                if files.len() + stack.len() > 200_000 { return Err("单个任务超过 20 万项，请分批传输".into()); }
            }
        }
        self.files = files;
        Ok(())
    }
}

// All exported callbacks run on the drag STA. The descriptor array is frozen
// before the first stream is handed to the shell.
#[no_mangle]
unsafe extern "C" fn export_free(ptr: *mut Export) { drop(Box::from_raw(ptr)); }

#[no_mangle]
unsafe extern "C" fn export_count(ptr: *mut Export) -> usize {
    let data = &mut *ptr;
    if data.files.is_empty() {
        if let Err(e) = block_on(data.scan()) {
            *data.error.lock().unwrap() = Some(e);
            return 0;
        }
    }
    data.files.len()
}

#[no_mangle]
unsafe extern "C" fn export_entry(data: &Export, index: usize, dir: &mut bool, size: &mut u64) -> *const u16 {
    let (.., path, entry) = &data.files[index];
    *dir = entry.is_dir;
    *size = entry.size;
    path.as_ptr()
}

struct Stream {
    reader: Reader,
    offset: u64,
    bytes: Vec<u8>,
    error: Arc<std::sync::Mutex<Option<String>>>,
}
#[no_mangle]
unsafe extern "C" fn export_open(data: &Export, index: usize) -> *mut Stream {
    let (location, _, expected) = &data.files[index];
    match block_on(async {
        let mut provider = data.state.provider(location).await?;
        let current = provider.stat(&location.path).await?.ok_or("源文件不存在")?;
        if current.is_dir || current.is_link || current.size != expected.size || current.modified != expected.modified {
            return Err("源文件在传输期间发生变化".to_owned());
        }
        provider.read(&location.path).await
    }) {
        Ok(reader) => Box::into_raw(Box::new(Stream { reader, offset: 0, bytes: Vec::new(), error: data.error.clone() })),
        Err(e) => { *data.error.lock().unwrap() = Some(e); std::ptr::null_mut() }
    }
}

#[no_mangle]
unsafe extern "C" fn export_read(stream: &mut Stream, pos: u64, out: *mut u8, length: u32) -> bool {
    let mut written = 0;
    while written < length as usize {
        let offset = pos + written as u64;
        if offset < stream.offset || offset - stream.offset >= stream.bytes.len() as u64 {
            match block_on(stream.reader.read(offset)) {
                Ok(bytes) if !bytes.is_empty() => { stream.offset = offset; stream.bytes = bytes; }
                result => {
                    *stream.error.lock().unwrap() = Some(result.err().unwrap_or_else(|| "源文件提前结束".into()));
                    return false;
                }
            }
        }
        let rest = &stream.bytes[(offset - stream.offset) as usize..];
        let n = rest.len().min(length as usize - written);
        std::ptr::copy_nonoverlapping(rest.as_ptr(), out.add(written), n);
        written += n;
    }
    true
}

#[no_mangle]
unsafe extern "C" fn export_close(ptr: *mut Stream) {
    let stream = Box::from_raw(ptr);
    let _ = block_on(stream.reader.close());
}
