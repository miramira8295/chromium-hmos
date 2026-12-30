// Copyright 2026. SPDX-License-Identifier: MPL-2.0
//! C ABI for Lumie's immutable adblock-rust snapshots. No IO, JavaScript or URL logging.
mod preprocess;
use adblock::{
    Engine, FilterSet,
    filters::cosmetic::CosmeticFilterMask,
    lists::{ParseOptions, ParsedLine, parse_filter},
    request::Request,
    resources::{InMemoryResourceStorage, PermissionMask, Resource},
};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::{
    collections::BTreeSet,
    ffi::{CString, c_char},
    fmt::Write as _,
    panic::{AssertUnwindSafe, catch_unwind},
    sync::OnceLock,
};

const MAX_SOURCE: usize = 16 * 1024 * 1024;
const MAX_TOTAL: usize = 64 * 1024 * 1024;
const MAX_RULES: usize = 500_000;
const CACHE_MAGIC: &[u8; 4] = b"LADC";
const CACHE_VERSION: u32 = 1;
const RESOURCE_VERSION: &str = "4dd37d9c";

const RESOURCES_JSON: &str = include_str!("../resources/resources.json");
const EASYLIST_TXT: &str = include_str!("../lists/easylist.txt");
const EASYLIST_CHINA_TXT: &str = include_str!("../lists/easylist-china.txt");
const EASYPRIVACY_TXT: &str = include_str!("../lists/easyprivacy.txt");
const BRAVE_SPECIFIC_TXT: &str = include_str!("../lists/brave-specific.txt");
const BRAVE_UNBREAK_TXT: &str = include_str!("../lists/brave-unbreak.txt");

fn sha256(data: &[u8]) -> [u8; 32] {
    const K: [u32; 64] = [
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
    ];
    let mut h: [u32; 8] = [
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    ];
    let bit_len = (data.len() as u64).wrapping_mul(8);
    let mut padded = Vec::with_capacity((data.len() + 9 + 63) & !63);
    padded.extend_from_slice(data);
    padded.push(0x80);
    while padded.len() % 64 != 56 {
        padded.push(0);
    }
    padded.extend_from_slice(&bit_len.to_be_bytes());
    for block in padded.chunks_exact(64) {
        let mut w = [0u32; 64];
        for (i, chunk) in block.chunks_exact(4).enumerate() {
            w[i] = u32::from_be_bytes([chunk[0], chunk[1], chunk[2], chunk[3]]);
        }
        for i in 16..64 {
            let s0 = w[i - 15].rotate_right(7) ^ w[i - 15].rotate_right(18) ^ (w[i - 15] >> 3);
            let s1 = w[i - 2].rotate_right(17) ^ w[i - 2].rotate_right(19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16].wrapping_add(s0).wrapping_add(w[i - 7]).wrapping_add(s1);
        }
        let [mut a, mut b, mut c, mut d, mut e, mut f, mut g, mut hh] = h;
        for i in 0..64 {
            let s1 = e.rotate_right(6) ^ e.rotate_right(11) ^ e.rotate_right(25);
            let ch = (e & f) ^ ((!e) & g);
            let t1 = hh.wrapping_add(s1).wrapping_add(ch).wrapping_add(K[i]).wrapping_add(w[i]);
            let s0 = a.rotate_right(2) ^ a.rotate_right(13) ^ a.rotate_right(22);
            let maj = (a & b) ^ (a & c) ^ (b & c);
            let t2 = s0.wrapping_add(maj);
            hh = g;
            g = f;
            f = e;
            e = d.wrapping_add(t1);
            d = c;
            c = b;
            b = a;
            a = t1.wrapping_add(t2);
        }
        for (slot, delta) in h.iter_mut().zip([a, b, c, d, e, f, g, hh]) {
            *slot = slot.wrapping_add(delta);
        }
    }
    let mut out = [0u8; 32];
    for (i, word) in h.iter().enumerate() {
        out[i * 4..i * 4 + 4].copy_from_slice(&word.to_be_bytes());
    }
    out
}

fn parse_hex32(hex: &str) -> Option<[u8; 32]> {
    let bytes = hex.as_bytes();
    if bytes.len() != 64 {
        return None;
    }
    let hex_val = |b: u8| -> Option<u8> {
        match b {
            b'0'..=b'9' => Some(b - b'0'),
            b'a'..=b'f' => Some(b - b'a' + 10),
            b'A'..=b'F' => Some(b - b'A' + 10),
            _ => None,
        }
    };
    let mut out = [0u8; 32];
    for i in 0..32 {
        out[i] = (hex_val(bytes[i * 2])? << 4) | hex_val(bytes[i * 2 + 1])?;
    }
    Some(out)
}

fn bundled_fingerprint() -> [u8; 32] {
    if let Some(hex) = option_env!("LUMIE_ADBLOCK_BUNDLED_SHA256")
        && let Some(digest) = parse_hex32(hex)
    {
        return digest;
    }
    static FINGERPRINT: OnceLock<[u8; 32]> = OnceLock::new();
    *FINGERPRINT.get_or_init(|| {
        let mut buf = Vec::with_capacity(64 + 6 * 32);
        buf.extend_from_slice(b"lumie-adblock-cache-v1");
        buf.extend_from_slice(&2u32.to_le_bytes());
        buf.extend_from_slice(RESOURCE_VERSION.as_bytes());
        for part in [
            RESOURCES_JSON.as_bytes(),
            EASYLIST_TXT.as_bytes(),
            EASYLIST_CHINA_TXT.as_bytes(),
            EASYPRIVACY_TXT.as_bytes(),
            BRAVE_SPECIFIC_TXT.as_bytes(),
            BRAVE_UNBREAK_TXT.as_bytes(),
        ] {
            buf.extend_from_slice(&sha256(part));
        }
        sha256(&buf)
    })
}

#[derive(Deserialize)]
struct Source {
    id: String,
    text: String,
    #[serde(default)]
    strict: bool,
    #[serde(default)]
    bundled: bool,
}
#[derive(Deserialize)]
struct Input {
    sources: Vec<Source>,
}
struct Snapshot {
    engine: Engine,
    ids: Vec<String>,
    generic: BTreeSet<String>,
    generic_css: String,
    counts: Vec<Value>,
}

#[derive(Serialize, Deserialize)]
struct CacheMeta {
    ids: Vec<String>,
    counts: Vec<Value>,
    generic: BTreeSet<String>,
}

fn build_resource_storage()
-> Result<(std::collections::HashMap<String, u8>, InMemoryResourceStorage), Value> {
    let resources: Vec<Resource> = serde_json::from_str(RESOURCES_JSON)
        .map_err(|_| json!({"ok":false,"reason":"invalidResources"}))?;
    let resource_permissions: std::collections::HashMap<String, u8> = resources
        .iter()
        .flat_map(|r| {
            std::iter::once(r.name.clone())
                .chain(r.aliases.clone())
                .map(move |name| (name, r.permission.to_bits()))
        })
        .collect();
    let mut storage = InMemoryResourceStorage::default();
    for resource in resources {
        storage
            .add_resource(resource)
            .map_err(|_| json!({"ok":false,"reason":"invalidResources"}))?;
    }
    Ok((resource_permissions, storage))
}

fn build_generic_css(generic: &BTreeSet<String>) -> String {
    let mut css = String::with_capacity(generic.len() * 32);
    for s in generic {
        if !s.contains(['{', '}']) && !s.contains("/*") {
            let _ = writeln!(css, "{s}{{display:none!important;}}");
        }
    }
    css
}

fn build(input: Input) -> Result<(Snapshot, Value), Value> {
    if input.sources.len() > 33
        || input.sources.iter().map(|s| s.text.len()).sum::<usize>() > MAX_TOTAL
    {
        return Err(json!({"ok":false,"reason":"limit"}));
    }
    let (resource_permissions, storage) = build_resource_storage()?;
    let mut filters = FilterSet::new(true);
    let mut ids = Vec::new();
    let mut counts = Vec::new();
    let mut generic = BTreeSet::new();
    let mut total = 0;
    for mut source in input.sources {
        let trusted_pair = source.bundled && source.id == "brave-compat" && source.text.is_empty();
        let permissions = if trusted_pair { 3 } else { 0 };
        let options = ParseOptions {
            permissions: PermissionMask::from_bits(permissions),
            ..ParseOptions::default()
        };
        if source.bundled && source.text.is_empty() {
            source.text = match source.id.as_str() {
                "easylist" => EASYLIST_TXT.to_owned(),
                "easylist-china" => EASYLIST_CHINA_TXT.to_owned(),
                "easyprivacy" => EASYPRIVACY_TXT.to_owned(),
                "brave-compat" => concat!(
                    include_str!("../lists/brave-specific.txt"),
                    "\n",
                    include_str!("../lists/brave-unbreak.txt")
                )
                .to_owned(),
                _ => String::new(),
            };
        }
        let head = source
            .text
            .chars()
            .take(256)
            .collect::<String>()
            .to_ascii_lowercase();
        if head.contains("<!doctype html") || head.contains("<html") {
            return Err(json!({"ok":false,"reason":"invalidRules","errorLine":1}));
        }
        if source.text.len() > MAX_SOURCE || source.text.contains('\0') {
            return Err(json!({"ok":false,"reason":"invalidRules","errorLine":1}));
        }
        let mut accepted = String::new();
        let mut count = 0;
        let mut unsupported = 0;
        let mut preprocessor = preprocess::Preprocessor::default();
        for (line_number, raw) in source.text.lines().enumerate() {
            let line = raw.trim().trim_start_matches('\u{feff}');
            let active = preprocessor.line(line).map_err(
                |_| json!({"ok":false,"reason":"invalidRules","errorLine":line_number+1}),
            )?;
            if active.is_none() {
                continue;
            }
            if line.starts_with("!#") {
                unsupported += 1;
                if source.strict {
                    return Err(
                        json!({"ok":false,"reason":"invalidRules","errorLine":line_number+1}),
                    );
                }
                continue;
            }
            if line.is_empty() || line.starts_with('!') || line.starts_with("[Adblock") {
                continue;
            }
            if active == Some(false) {
                if preprocessor.unknown() {
                    unsupported += 1;
                }
                continue;
            }
            total += 1;
            if total > MAX_RULES {
                return Err(json!({"ok":false,"reason":"limit"}));
            }
            let parsed = if line.len() <= 16384 && active == Some(true) {
                parse_filter(line, false, options).ok()
            } else {
                None
            };
            let supported = match parsed {
                Some(ParsedLine::Network(n)) => {
                    let _ = n;
                    true
                }
                Some(ParsedLine::Cosmetic(c)) => {
                    if c.mask.contains(CosmeticFilterMask::SCRIPT_INJECT) {
                        // The upstream parser has validated argument escaping.
                        // Resource names are a fixed ASCII allowlist; no script
                        // source or caller-provided permission can enter here.
                        let name = c
                            .plain_css_selector()
                            .unwrap_or("")
                            .split(',')
                            .next()
                            .unwrap_or("")
                            .trim()
                            .trim_matches(['\'', '"']);
                        let name = if name.ends_with(".js") {
                            name.to_owned()
                        } else {
                            format!("{name}.js")
                        };
                        c.mask.contains(CosmeticFilterMask::UNHIDE)
                            || resource_permissions
                                .get(&name)
                                .is_some_and(|mask| *mask & !permissions == 0)
                    } else if let Some(selector) = c.plain_css_selector() {
                        // Defence in depth: this is concatenated into a stylesheet, never code.
                        let safe = !selector.contains(['{', '}']) && !selector.contains("/*");
                        if safe
                            && c.action.is_none()
                            && !c.mask.contains(CosmeticFilterMask::UNHIDE)
                            && (!c.has_hostname_constraint() || c.hidden_generic_rule().is_some())
                        {
                            generic.insert(selector.to_owned());
                        }
                        safe
                    } else {
                        true
                    }
                }
                None => false,
            };
            if supported {
                accepted.push_str(line);
                accepted.push('\n');
                count += 1;
            } else {
                unsupported += 1;
                if source.strict {
                    return Err(
                        json!({"ok":false,"reason":"invalidRules","errorLine":line_number+1}),
                    );
                }
            }
        }
        if !preprocessor.complete() {
            return Err(
                json!({"ok":false,"reason":"invalidRules","errorLine":source.text.lines().count()}),
            );
        }
        counts.push(json!({"id":source.id,"ruleCount":count,"unsupportedCount":unsupported}));
        ids.push(source.id);
        filters.add_filter_list(accepted, options);
    }
    // Preserve source attribution; optimising can fuse rules from several lists.
    let mut engine = Engine::new_with_filter_set_no_optimize(filters);
    engine.use_resource_storage(storage);
    let generic_css = build_generic_css(&generic);
    Ok((
        Snapshot {
            engine,
            ids,
            generic,
            generic_css,
            counts: counts.clone(),
        },
        json!({"ok":true,"abiVersion":2,"counts":counts,"resourceVersion":RESOURCE_VERSION,"cacheHit":false}),
    ))
}

fn encode_cache(snapshot: &Snapshot, input_hash: &[u8; 32]) -> Option<Box<[u8]>> {
    let meta = serde_json::to_vec(&CacheMeta {
        ids: snapshot.ids.clone(),
        counts: snapshot.counts.clone(),
        generic: snapshot.generic.clone(),
    })
    .ok()?;
    let meta_len = u32::try_from(meta.len()).ok()?;
    let dat = snapshot.engine.serialize();
    let mut out = Vec::with_capacity(4 + 4 + 32 + 32 + 4 + meta.len() + dat.len());
    out.extend_from_slice(CACHE_MAGIC);
    out.extend_from_slice(&CACHE_VERSION.to_le_bytes());
    out.extend_from_slice(input_hash);
    out.extend_from_slice(&bundled_fingerprint());
    out.extend_from_slice(&meta_len.to_le_bytes());
    out.extend_from_slice(&meta);
    out.extend_from_slice(&dat);
    Some(out.into_boxed_slice())
}

fn try_load_cache(cache: &[u8], input_hash: &[u8; 32]) -> Option<(Snapshot, Value)> {
    const HEADER: usize = 4 + 4 + 32 + 32 + 4;
    if cache.len() <= HEADER || &cache[0..4] != CACHE_MAGIC {
        return None;
    }
    let version = u32::from_le_bytes(cache[4..8].try_into().ok()?);
    if version != CACHE_VERSION
        || &cache[8..40] != input_hash
        || &cache[40..72] != bundled_fingerprint()
    {
        return None;
    }
    let meta_len = u32::from_le_bytes(cache[72..76].try_into().ok()?) as usize;
    let meta_end = HEADER.checked_add(meta_len)?;
    if meta_end >= cache.len() {
        return None;
    }
    let meta: CacheMeta = serde_json::from_slice(&cache[HEADER..meta_end]).ok()?;
    let (_, storage) = build_resource_storage().ok()?;
    let mut engine = Engine::default();
    engine.deserialize(&cache[meta_end..]).ok()?;
    engine.use_resource_storage(storage);
    let generic_css = build_generic_css(&meta.generic);
    let info = json!({"ok":true,"abiVersion":2,"counts":meta.counts,"resourceVersion":RESOURCE_VERSION,"cacheHit":true});
    Some((
        Snapshot {
            engine,
            ids: meta.ids,
            generic: meta.generic,
            generic_css,
            counts: meta.counts,
        },
        info,
    ))
}

fn query(snapshot: &Snapshot, v: Value) -> Value {
    let get = |key| v.get(key).and_then(Value::as_str).unwrap_or("");
    let url = get("url");
    if get("op") == "cosmetic" {
        let r = snapshot.engine.url_cosmetic_resources(url);
        let has_generic_exception =
            !r.generichide && r.exceptions.iter().any(|s| snapshot.generic.contains(s));
        let css = if !r.generichide && !has_generic_exception {
            let mut css = String::with_capacity(snapshot.generic_css.len() + 512);
            css.push_str(&snapshot.generic_css);
            let mut extra = BTreeSet::new();
            for s in &r.hide_selectors {
                if !snapshot.generic.contains(s.as_str())
                    && !s.contains(['{', '}'])
                    && !s.contains("/*")
                {
                    extra.insert(s.as_str());
                }
            }
            for s in extra {
                let _ = writeln!(css, "{s}{{display:none!important;}}");
            }
            css
        } else {
            let mut selectors: BTreeSet<_> = r.hide_selectors.iter().cloned().collect();
            if !r.generichide {
                selectors.extend(
                    snapshot
                        .generic
                        .iter()
                        .filter(|s| !r.exceptions.contains(*s))
                        .cloned(),
                );
            }
            selectors
                .into_iter()
                .filter(|s| !s.contains(['{', '}']) && !s.contains("/*"))
                .map(|s| format!("{s}{{display:none!important;}}\n"))
                .collect()
        };
        if css.len() > 4 * 1024 * 1024 {
            return json!({"css":""});
        }
        return json!({"abiVersion":2,"css":css,"resources":r});
    }
    let req_type = get("type");
    let Ok(request) = Request::new(url, get("source"), req_type, get("method")) else {
        return json!({"blocked":false});
    };
    let result = snapshot.engine.check_network_request(&request);
    let source = result
        .filter
        .as_ref()
        .and_then(|f| f.source_location.as_ref())
        .and_then(|l| snapshot.ids.get(l.source_index as usize))
        .map(String::as_str)
        .unwrap_or("");
    let csp = if matches!(req_type, "document" | "subdocument" | "script") {
        snapshot.engine.get_csp_directives(&request)
    } else {
        None
    };
    json!({"abiVersion":2,"blocked":result.should_block(),"sourceId":source,
        "exception":result.exception.is_some(),"important":result.important,
        "redirect":result.redirect,"rewrittenUrl":result.rewritten_url,
        "csp":csp,
        "redirectMissing":result.should_block() && result.redirect.is_none() && result.filter.as_ref().and_then(|f| f.raw_line.as_ref()).is_some_and(|r| r.contains("redirect="))})
}

#[unsafe(no_mangle)]
pub extern "C" fn lumie_adblock_abi_version() -> u32 {
    2
}

fn output(value: Value) -> *mut c_char {
    let text = value.to_string();
    if text.len() > 8 * 1024 * 1024 {
        return CString::new(r#"{"error":"responseTooLarge"}"#)
            .unwrap()
            .into_raw();
    }
    CString::new(text).unwrap().into_raw()
}
unsafe fn input<'a>(data: *const u8, len: usize) -> Option<&'a [u8]> {
    if data.is_null() || len > MAX_TOTAL + 1024 * 1024 {
        return None;
    }
    Some(unsafe { std::slice::from_raw_parts(data, len) })
}

// All returned strings and snapshots belong to this library. The caller must use the
// corresponding free function, not Chromium's allocator. Calls may run on workers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn lumie_adblock_compile(
    data: *const u8,
    len: usize,
    info: *mut *mut c_char,
) -> *mut std::ffi::c_void {
    unsafe {
        lumie_adblock_compile_cached(
            data,
            len,
            std::ptr::null(),
            0,
            info,
            std::ptr::null_mut(),
            std::ptr::null_mut(),
        )
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn lumie_adblock_compile_cached(
    data: *const u8,
    len: usize,
    cache_data: *const u8,
    cache_len: usize,
    info: *mut *mut c_char,
    new_cache_data: *mut *mut u8,
    new_cache_len: *mut usize,
) -> *mut std::ffi::c_void {
    if !new_cache_data.is_null() {
        unsafe { *new_cache_data = std::ptr::null_mut() };
    }
    if !new_cache_len.is_null() {
        unsafe { *new_cache_len = 0 };
    }
    if info.is_null() {
        return std::ptr::null_mut();
    }
    let want_cache = !new_cache_data.is_null() && !new_cache_len.is_null();
    let result: Result<(Snapshot, Value, Option<Box<[u8]>>), Value> =
        catch_unwind(AssertUnwindSafe(|| {
            let bytes =
                unsafe { input(data, len) }.ok_or_else(|| json!({"ok":false,"reason":"limit"}))?;
            let input_hash = sha256(bytes);
            if !cache_data.is_null() && cache_len > 0 && cache_len <= MAX_TOTAL + 16 * 1024 * 1024
            {
                let cache_bytes = unsafe { std::slice::from_raw_parts(cache_data, cache_len) };
                if let Some((snapshot, meta)) = try_load_cache(cache_bytes, &input_hash) {
                    return Ok((snapshot, meta, None));
                }
            }
            let parsed = serde_json::from_slice(bytes)
                .map_err(|_| json!({"ok":false,"reason":"invalidRules","errorLine":1}))?;
            let (snapshot, meta) = build(parsed)?;
            let blob = if want_cache {
                encode_cache(&snapshot, &input_hash)
            } else {
                None
            };
            Ok((snapshot, meta, blob))
        }))
        .unwrap_or_else(|_| Err(json!({"ok":false,"reason":"compileFailed"})));
    match result {
        Ok((snapshot, meta, blob)) => {
            if let Some(blob) = blob {
                if want_cache {
                    let blob_len = blob.len();
                    let ptr = Box::into_raw(blob).cast::<u8>();
                    unsafe {
                        *new_cache_data = ptr;
                        *new_cache_len = blob_len;
                    }
                }
            }
            unsafe {
                *info = output(meta);
            }
            Box::into_raw(Box::new(snapshot)).cast()
        }
        Err(error) => {
            unsafe {
                *info = output(error);
            }
            std::ptr::null_mut()
        }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn lumie_adblock_free_bytes(data: *mut u8, len: usize) {
    if !data.is_null() && len > 0 {
        drop(unsafe { Box::from_raw(std::ptr::slice_from_raw_parts_mut(data, len)) });
    }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn lumie_adblock_query(
    handle: *const std::ffi::c_void,
    data: *const u8,
    len: usize,
) -> *mut c_char {
    let result = catch_unwind(AssertUnwindSafe(|| {
        if handle.is_null() {
            return json!({});
        }
        let Some(bytes) = (unsafe { input(data, len) }) else {
            return json!({});
        };
        let Ok(v) = serde_json::from_slice(bytes) else {
            return json!({});
        };
        query(unsafe { &*handle.cast::<Snapshot>() }, v)
    }))
    .unwrap_or_else(|_| json!({}));
    output(result)
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn lumie_adblock_free(handle: *mut std::ffi::c_void) {
    if !handle.is_null() {
        drop(unsafe { Box::from_raw(handle.cast::<Snapshot>()) });
    }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn lumie_adblock_free_string(s: *mut c_char) {
    if !s.is_null() {
        drop(unsafe { CString::from_raw(s) });
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn snapshot(rules: &str) -> Snapshot {
        build(Input {
            sources: vec![Source {
                id: "test".into(),
                text: rules.into(),
                strict: true,
                bundled: false,
            }],
        })
        .unwrap()
        .0
    }
    fn blocked(s: &Snapshot, url: &str, source: &str, kind: &str) -> bool {
        query(
            s,
            json!({"url":url,"source":source,"type":kind,"method":"GET"}),
        )["blocked"]
            .as_bool()
            .unwrap()
    }
    #[test]
    fn network_types_third_party_and_exceptions() {
        let s = snapshot("||ads.test^$script,third-party\n@@||ads.test/allowed.js$script");
        assert!(blocked(
            &s,
            "https://ads.test/ad.js",
            "https://site.test",
            "script"
        ));
        assert!(!blocked(
            &s,
            "https://ads.test/ad.js",
            "https://ads.test",
            "script"
        ));
        assert!(!blocked(
            &s,
            "https://ads.test/ad.js",
            "https://site.test",
            "image"
        ));
        assert!(!blocked(
            &s,
            "https://ads.test/allowed.js",
            "https://site.test",
            "script"
        ));
    }
    #[test]
    fn source_attribution_and_cross_source_allow() {
        let (s, _) = build(Input {
            sources: vec![
                Source {
                    id: "block".into(),
                    text: "||ads.test^".into(),
                    strict: true,
                    bundled: false,
                },
                Source {
                    id: "allow".into(),
                    text: "@@||ads.test/allowed".into(),
                    strict: true,
                    bundled: false,
                },
            ],
        })
        .unwrap();
        let v = query(
            &s,
            json!({"url":"https://ads.test/a","source":"https://site.test","type":"image","method":"get"}),
        );
        assert_eq!(v["sourceId"], "block");
        assert!(!blocked(
            &s,
            "https://ads.test/allowed",
            "https://site.test",
            "image"
        ));
    }
    #[test]
    fn cosmetics_generic_domain_exception_and_negation() {
        let s =
            snapshot("##.advert\nsite.test#@#.advert\n~except.test##.negated\nsite.test##.local");
        let css = |url| {
            query(&s, json!({"op":"cosmetic","url":url}))["css"]
                .as_str()
                .unwrap()
                .to_owned()
        };
        assert!(css("https://other.test").contains(".advert{"));
        assert!(!css("https://site.test").contains(".advert{"));
        assert!(css("https://site.test").contains(".local{"));
        assert!(!css("https://except.test").contains(".negated{"));
    }
    #[test]
    fn unsupported_cannot_turn_into_blocking_rules() {
        let (s,m)=build(Input{sources:vec![Source{id:"test".into(),text:"||ads.test^$replace=/a/b/\nsite.test##+js(nonexistent, ads)\nsite.test##^script:has-text(ad)\n||ads.test^$unknownoption".into(),strict:false,bundled:false}]}).unwrap();
        assert_eq!(m["counts"][0]["unsupportedCount"], 4);
        assert!(!blocked(
            &s,
            "https://ads.test/a",
            "https://site.test",
            "script"
        ));
    }
    #[test]
    fn invalid_user_line_is_reported() {
        let e = build(Input {
            sources: vec![Source {
                id: "user".into(),
                text: "! comment\n||ads.test^\nsite.test##+js(foo)".into(),
                strict: true,
                bundled: false,
            }],
        })
        .err()
        .unwrap();
        assert_eq!(e["errorLine"], 3);
    }
    #[test]
    fn snapshots_are_send_sync() {
        fn check<T: Send + Sync>() {}
        check::<Snapshot>();
    }
    #[test]
    fn offline_bundled_lists_compile_and_block() {
        let sources = ["easylist", "easylist-china"]
            .into_iter()
            .map(|id| Source {
                id: id.into(),
                text: String::new(),
                strict: false,
                bundled: true,
            })
            .collect();
        let (s, m) = build(Input { sources }).unwrap();
        assert!(m["counts"][0]["ruleCount"].as_u64().unwrap() > 10000);
        assert!(m["counts"][1]["ruleCount"].as_u64().unwrap() > 1000);
        assert!(blocked(
            &s,
            "https://pagead2.googlesyndication.com/pagead/js/adsbygoogle.js",
            "https://example.org",
            "script"
        ));
        assert!(!blocked(
            &s,
            "https://example.org/article",
            "https://example.org",
            "document"
        ));
    }
    #[test]
    fn html_error_pages_are_not_rules() {
        assert!(
            build(Input {
                sources: vec![Source {
                    id: "x".into(),
                    text: "<!DOCTYPE html><html>error</html>".into(),
                    strict: false,
                    bundled: false
                }]
            })
            .is_err()
        );
    }
    #[test]
    fn conditional_filters_are_not_unconditional() {
        let (s, m) = build(Input {
            sources: vec![Source {
                id: "x".into(),
                text: "!#if ext_ublock\n||example.org^\n!#endif".into(),
                strict: false,
                bundled: false,
            }],
        })
        .unwrap();
        assert_eq!(m["counts"][0]["unsupportedCount"], 0);
        assert!(!blocked(
            &s,
            "https://example.org/a",
            "https://site.test",
            "script"
        ));
    }
    #[test]
    fn old_snapshot_survives_new_invalid_rules() {
        let s = snapshot("||ads.test^");
        assert!(
            build(Input {
                sources: vec![Source {
                    id: "x".into(),
                    text: "site.test##+js(foo)".into(),
                    strict: true,
                    bundled: false
                }]
            })
            .is_err()
        );
        assert!(blocked(
            &s,
            "https://ads.test/a",
            "https://site.test",
            "image"
        ));
    }
    #[test]
    fn redirect_requires_block_and_preserves_aliases() {
        let s = snapshot("||ads.test^$redirect-rule=noopjs");
        let input = json!({"url":"https://ads.test/a.js","source":"https://site.test","type":"script","method":"GET"});
        let r = query(&s, input.clone());
        assert_eq!(r["blocked"], false);
        assert!(
            r["redirect"]
                .as_str()
                .unwrap()
                .starts_with("data:application/javascript")
        );
        let s = snapshot("||ads.test^$redirect=noopjs\n@@||ads.test/allow");
        assert_eq!(query(&s, input)["blocked"], true);
        assert!(!blocked(
            &s,
            "https://ads.test/allow",
            "https://site.test",
            "script"
        ));
        let s = snapshot("||ads.test^$redirect=missing-resource");
        let r = query(
            &s,
            json!({"url":"https://ads.test/x","source":"https://site.test","type":"script","method":"GET"}),
        );
        assert_eq!(r["blocked"], true);
        assert!(r["redirect"].is_null());
    }
    #[test]
    fn removeparam_csp_and_important_semantics() {
        let s = snapshot(
            "||site.test^$removeparam=utm_source\n||site.test^$csp=script-src 'none'\n@@||site.test/allow$csp\n||ads.test^$important\n@@||ads.test^",
        );
        let r = query(
            &s,
            json!({"url":"https://site.test/?a=%2F&utm_source=x&a=2#x","source":"https://site.test","type":"document","method":"GET"}),
        );
        assert_eq!(r["rewrittenUrl"], "https://site.test/?a=%2F&a=2#x");
        assert_eq!(r["csp"], "script-src 'none'");
        let r = query(
            &s,
            json!({"url":"https://site.test/allow","source":"https://site.test","type":"document","method":"GET"}),
        );
        assert!(r["csp"].is_null());
        let r = query(
            &s,
            json!({"url":"https://ads.test/a","source":"https://site.test","type":"script","method":"GET"}),
        );
        assert_eq!(r["important"], true);
        assert_eq!(r["blocked"], true);
    }
    #[test]
    fn resource_permissions_and_cosmetic_payload() {
        let s = snapshot(
            "site.test##+js(set-constant, lumieProbe, true)\nsite.test##.ad:has-text(Sponsored):remove()\nexcept.test#@#+js(set-constant, lumieProbe, true)",
        );
        let r = query(&s, json!({"op":"cosmetic","url":"https://site.test/"}));
        assert!(
            r["resources"]["injected_script"]
                .as_str()
                .unwrap()
                .contains("lumieProbe")
        );
        assert_eq!(
            r["resources"]["procedural_actions"]
                .as_array()
                .unwrap()
                .len(),
            1
        );
        let r = query(&s, json!({"op":"cosmetic","url":"https://other.test/"}));
        assert_eq!(r["resources"]["injected_script"], "");
        for name in ["trusted-set-constant", "brave-fix"] {
            assert!(
                build(Input {
                    sources: vec![Source {
                        id: "custom".into(),
                        text: format!("site.test##+js({name}, lumieProbe, true)"),
                        strict: true,
                        bundled: false
                    }]
                })
                .is_err()
            );
        }
    }
    #[test]
    fn websocket_and_worker_resource_decisions() {
        let s = snapshot(
            "||ads.test^$websocket\n@@||ads.test/allow$websocket\n||ads.test^$xmlhttprequest",
        );
        assert!(blocked(
            &s,
            "wss://ads.test/socket",
            "https://site.test",
            "websocket"
        ));
        assert!(!blocked(
            &s,
            "wss://ads.test/allow",
            "https://site.test",
            "websocket"
        ));
        assert!(blocked(
            &s,
            "https://ads.test/data",
            "https://worker.test",
            "xmlhttprequest"
        ));
        assert!(!blocked(
            &s,
            "https://good.test/data",
            "https://worker.test",
            "xmlhttprequest"
        ));
    }
    #[test]
    fn trusted_pair_is_bound_to_offline_bytes() {
        let (s, meta) = build(Input {
            sources: vec![Source {
                id: "brave-compat".into(),
                text: String::new(),
                strict: false,
                bundled: true,
            }],
        })
        .unwrap();
        assert!(meta["counts"][0]["ruleCount"].as_u64().unwrap() > 20);
        let r = query(&s, json!({"op":"cosmetic","url":"https://linkedin.com/"}));
        assert!(
            r["resources"]["injected_script"]
                .as_str()
                .unwrap()
                .contains("blocking-upsell")
        );
        let input:Input=serde_json::from_value(json!({"sources":[{"id":"brave-compat","text":"site.test##+js(trusted-set-constant, x, true)","bundled":true,"strict":true,"permissions":255}]})).unwrap();
        assert!(build(input).is_err());
    }
    #[test]
    fn scriptlet_exception_removes_matching_injection() {
        let s = snapshot(
            "site.test,except.test##+js(set-constant, lumieExcept, true)\nexcept.test#@#+js(set-constant, lumieExcept, true)",
        );
        let r = query(&s, json!({"op":"cosmetic","url":"https://site.test/"}));
        assert!(
            r["resources"]["injected_script"]
                .as_str()
                .unwrap()
                .contains("lumieExcept")
        );
        let r = query(&s, json!({"op":"cosmetic","url":"https://except.test/"}));
        assert_eq!(r["resources"]["injected_script"], "");
    }
    #[test]
    fn untrusted_scriptlet_exception_can_disable_trusted_injection() {
        let (s, _) = build(Input {
            sources: vec![
                Source {
                    id: "brave-compat".into(),
                    text: String::new(),
                    bundled: true,
                    strict: false,
                },
                Source {
                    id: "user".into(),
                    text: "linkedin.com#@#+js()".into(),
                    bundled: false,
                    strict: true,
                },
            ],
        })
        .unwrap();
        let r = query(&s, json!({"op":"cosmetic","url":"https://linkedin.com/"}));
        assert_eq!(r["resources"]["injected_script"], "");
    }
    #[test]
    fn sha256_matches_nist_vectors() {
        let empty = sha256(b"");
        let empty_hex: String = empty.iter().map(|b| format!("{b:02x}")).collect();
        assert_eq!(
            empty_hex,
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
        );
        let abc = sha256(b"abc");
        let abc_hex: String = abc.iter().map(|b| format!("{b:02x}")).collect();
        assert_eq!(
            abc_hex,
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
        );
    }
    #[test]
    fn cache_round_trip_preserves_resources_attribution_and_cosmetics() {
        let raw = serde_json::to_vec(&json!({
            "sources": [
                {"id": "custom", "text": "||ads.test^$redirect=noopjs\n##.generic-ad\n~ex.test##.neg-ad\nsite.test##.local-ad", "strict": false, "bundled": false},
                {"id": "user", "text": "site.test##+js(set-constant, cachedFlag, true)", "strict": true, "bundled": false}
            ]
        }))
        .unwrap();
        let hash = sha256(&raw);
        let parsed: Input = serde_json::from_slice(&raw).unwrap();
        let (built, meta_miss) = build(parsed).unwrap();
        assert_eq!(meta_miss["cacheHit"], false);
        let blob = encode_cache(&built, &hash).unwrap();
        let (loaded, meta_hit) = try_load_cache(&blob, &hash).expect("valid cache should load");
        assert_eq!(meta_hit["cacheHit"], true);
        let net = query(
            &loaded,
            json!({"url":"https://ads.test/a.js","source":"https://site.test","type":"script","method":"GET"}),
        );
        assert_eq!(net["blocked"], true);
        assert_eq!(net["sourceId"], "custom");
        assert!(net["redirect"].as_str().unwrap().starts_with("data:application/javascript"));
        let cos_site = query(&loaded, json!({"op":"cosmetic","url":"https://site.test/"}));
        assert!(cos_site["css"].as_str().unwrap().contains(".generic-ad{"));
        assert!(cos_site["css"].as_str().unwrap().contains(".local-ad{"));
        assert!(cos_site["css"].as_str().unwrap().contains(".neg-ad{"));
        assert!(cos_site["resources"]["injected_script"].as_str().unwrap().contains("cachedFlag"));
        let cos_ex = query(&loaded, json!({"op":"cosmetic","url":"https://ex.test/"}));
        assert!(cos_ex["css"].as_str().unwrap().contains(".generic-ad{"));
        assert!(!cos_ex["css"].as_str().unwrap().contains(".neg-ad{"));
        assert!(try_load_cache(&blob, &sha256(b"other")).is_none());
        let mut corrupt = blob.to_vec();
        corrupt[20] ^= 0xff;
        assert!(try_load_cache(&corrupt, &hash).is_none());
    }
    #[test]
    fn generic_css_fast_path_matches_exception_fallback() {
        let s = snapshot("##.ad-box\n##.promo\nexcept.test#@#.ad-box\nsite.test##.only-site");
        let normal = query(&s, json!({"op":"cosmetic","url":"https://site.test/"}))["css"]
            .as_str()
            .unwrap()
            .to_owned();
        assert!(normal.contains(".ad-box{display:none!important;}\n"));
        assert!(normal.contains(".promo{display:none!important;}\n"));
        assert!(normal.contains(".only-site{display:none!important;}\n"));
        let excepted = query(&s, json!({"op":"cosmetic","url":"https://except.test/"}))["css"]
            .as_str()
            .unwrap()
            .to_owned();
        assert!(!excepted.contains(".ad-box{"));
        assert!(excepted.contains(".promo{display:none!important;}\n"));
    }
}
