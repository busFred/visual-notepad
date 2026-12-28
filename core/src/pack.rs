//! TextPacks (<https://textbundle.org/spec/>): a document, its pictures and
//! what goes with them in one ZIP file.
//!
//! A pack may come from anyone, so the reader is strict: nothing is written
//! but under names that are plain on every system, in the parts of a pack the
//! app knows, whole and with the right checksum; the limits are kept while
//! unpacking, whatever the headers say. All else in a pack is not looked at,
//! only kept as it is, for the next time it is written.
//!
//! Of ZIP only what packs use: entries stored or deflated, in one file, not
//! encrypted. (Its own reader rather than a crate: it is the refusing that
//! matters here - two entries of one name, entries over each other, a header
//! that says something else than the table - and the exact copy of what is
//! not known. Deflate and the checksum are flate2's and crc32fast's.)

use std::collections::HashSet;
use std::fs;
use std::io::{Read, Write};
use std::ops::Range;
use std::path::Path;

use flate2::Compression;
use flate2::read::DeflateDecoder;
use flate2::write::DeflateEncoder;

use crate::ffi::{PackPart, Unpacked};

/// How much a pack may hold.
#[derive(Clone, Copy)]
struct Limits {
    entries: usize,
    /// Bytes of one asset, unpacked.
    asset: u64,
    /// ... of the text.
    text: u64,
    /// ... of info.json and of each file in reading/ and printing/.
    small: u64,
    /// Files in reading/ and in printing/ (each).
    small_files: usize,
    /// All the bytes of both: they are read again whenever a pack is closed
    /// or written.
    small_total: u64,
    /// Of all that is unpacked together.
    total: u64,
    /// The same as so many times the size of the pack, over `slack`: deflate
    /// goes to a thousandfold, which no picture does.
    ratio: u64,
    slack: u64,
}

const LIMITS: Limits = Limits {
    entries: 10_000,
    asset: 512 << 20,
    text: 200 << 20,
    small: 4 << 20,
    small_files: 1000,
    small_total: 16 << 20,
    total: 2 << 30,
    ratio: 100,
    slack: 64 << 20,
};

const NOT_A_PACK: &str = "It is damaged, or not a TextPack.";
const ENCRYPTED: &str = "It is locked with a password, which Visual Notepad cannot open.";
const SPLIT: &str = "It is one part of a pack that was split into several files.";
const TOO_LARGE: &str = "It holds more than Visual Notepad unpacks.";
const NO_TEXT: &str = "There is no text in it.";
const MANY_TEXTS: &str = "It holds more than one document.";
const NO_ROOM: &str = "It could not be unpacked: ";

type Result<T> = std::result::Result<T, String>;

fn fail<T>(why: &str) -> Result<T> {
    Err(why.to_owned())
}

const LOCAL: u32 = 0x0403_4b50;
const CENTRAL: u32 = 0x0201_4b50;
const END: u32 = 0x0605_4b50;
const END_64: u32 = 0x0606_4b50;
const LOCATOR_64: u32 = 0x0706_4b50;
const STORED: u16 = 0;
const DEFLATED: u16 = 8;
const ENCRYPTED_FLAGS: u16 = 1 | 1 << 6 | 1 << 13;
const DESCRIPTOR_FLAG: u16 = 1 << 3;
const UTF8_FLAG: u16 = 1 << 11;

/// Reads little-endian numbers; None past the end.
#[derive(Clone, Copy)]
struct Reader<'a> {
    bytes: &'a [u8],
    at: usize,
}

impl<'a> Reader<'a> {
    fn new(bytes: &'a [u8], at: usize) -> Self {
        Reader { bytes, at }
    }

    fn take(&mut self, len: usize) -> Option<&'a [u8]> {
        let taken = self.bytes.get(self.at..self.at.checked_add(len)?)?;
        self.at += len;
        Some(taken)
    }

    fn u16(&mut self) -> Option<u16> {
        Some(u16::from_le_bytes(self.take(2)?.try_into().ok()?))
    }

    fn u32(&mut self) -> Option<u32> {
        Some(u32::from_le_bytes(self.take(4)?.try_into().ok()?))
    }

    fn u64(&mut self) -> Option<u64> {
        Some(u64::from_le_bytes(self.take(8)?.try_into().ok()?))
    }
}

/// An entry as the table at the pack's end (the central directory) has it.
#[derive(Clone, Debug)]
struct Entry<'a> {
    name: &'a [u8],
    made_by: u16,
    needs: u16,
    flags: u16,
    method: u16,
    time: u32,
    crc: u32,
    size: u64,
    /// Without its ZIP64 field, which only says the sizes again.
    extra: Vec<u8>,
    comment: &'a [u8],
    internal: u16,
    external: u32,
    /// Of its bytes, as they are packed.
    data: Range<usize>,
    /// The extra field in front of them, likewise.
    local_extra: Vec<u8>,
}

/// An extra field without the ZIP64 part of it, and that part.
fn without_64(extra: &[u8]) -> (Vec<u8>, Option<&[u8]>) {
    let mut kept = Vec::new();
    let mut found = None;
    let mut reader = Reader::new(extra, 0);
    loop {
        let start = reader.at;
        let part = (|| {
            let id = reader.u16()?;
            let len = reader.u16()?;
            Some((id, reader.take(usize::from(len))?))
        })();
        match part {
            Some((1, body)) => found = found.or(Some(body)),
            Some(_) => kept.extend_from_slice(&extra[start..reader.at]),
            None => {
                // (Padding, as some tools leave.)
                kept.extend_from_slice(&extra[start..]);
                return (kept, found);
            }
        }
    }
}

/// Where the table is: its place, its size and its number of entries.
fn table(zip: &[u8]) -> Result<(usize, usize, usize)> {
    const END_LEN: usize = 22;
    // The end record, with a comment after it that ends the file.
    let last = zip.len().checked_sub(END_LEN).ok_or(NOT_A_PACK)?;
    let at = (last.saturating_sub(usize::from(u16::MAX))..=last)
        .rev()
        .find(|&at| {
            zip[at..at + 4] == END.to_le_bytes()
                && usize::from(u16::from_le_bytes([zip[at + 20], zip[at + 21]])) == last - at
        })
        .ok_or(NOT_A_PACK)?;
    let mut end = Reader::new(zip, at + 4);
    let read = (|| Some((end.u16()?, end.u16()?, end.u16()?, end.u16()?, end.u32()?, end.u32()?)))();
    let (disk, table_disk, here, all, size, start) = read.ok_or(NOT_A_PACK)?;
    let mut here = u64::from(here);
    let mut all = u64::from(all);
    let mut size = u64::from(size);
    let mut start = u64::from(start);
    let mut disks = (u32::from(disk), u32::from(table_disk));
    let mut table_end = at;
    // A larger record in front of it, if there is one.
    if let Some(locator) = at.checked_sub(20)
        && zip[locator..locator + 4] == LOCATOR_64.to_le_bytes()
    {
        let mut reader = Reader::new(zip, locator + 4);
        let read = (|| Some((reader.u32()?, reader.u64()?, reader.u32()?)))();
        let (disk_64, at_64, count) = read.ok_or(NOT_A_PACK)?;
        if disk_64 != 0 || count > 1 {
            return fail(SPLIT);
        }
        let at_64 = usize::try_from(at_64).map_err(|_| NOT_A_PACK)?;
        let mut reader = Reader::new(zip, at_64);
        let read = (|| {
            (reader.u32()? == END_64).then_some(())?;
            let len = reader.u64()?;
            reader.take(4)?; // (Versions.)
            Some((len, reader.u32()?, reader.u32()?, reader.u64()?, reader.u64()?, reader.u64()?, reader.u64()?))
        })();
        let (len, disk, table_disk, here_64, all_64, size_64, start_64) = read.ok_or(NOT_A_PACK)?;
        if (at_64 as u64).checked_add(12).and_then(|v| v.checked_add(len)) != Some(locator as u64) {
            return fail(NOT_A_PACK);
        }
        (here, all, size, start) = (here_64, all_64, size_64, start_64);
        disks = (disk, table_disk);
        table_end = at_64;
    }
    if disks != (0, 0) || here != all {
        return fail(SPLIT);
    }
    // Nothing between the table and its end, so nothing in front of the pack.
    if start.checked_add(size) != Some(table_end as u64) {
        return fail(NOT_A_PACK);
    }
    // (Both are inside the file, now.)
    let all = usize::try_from(all).map_err(|_| TOO_LARGE)?;
    Ok((start as usize, size as usize, all))
}

fn read_entries<'a>(zip: &'a [u8], limits: &Limits) -> Result<Vec<Entry<'a>>> {
    let (start, size, count) = table(zip)?;
    if count > limits.entries {
        return fail(TOO_LARGE);
    }
    let table = &zip[..start + size];
    let mut reader = Reader::new(table, start);
    let mut entries = Vec::with_capacity(count);
    let mut names = HashSet::new();
    for _ in 0..count {
        entries.push(read_entry(zip, start, &mut reader)?);
    }
    if reader.at != table.len() {
        return fail(NOT_A_PACK);
    }
    // Two of one name (which one is it?), or one over another (a small pack
    // that unpacks to no end): not made by any honest program.
    let mut ranges: Vec<Range<usize>> = Vec::with_capacity(count);
    for entry in &entries {
        if !names.insert(entry.name) {
            return fail(NOT_A_PACK);
        }
        ranges.push(entry.data.clone());
    }
    ranges.sort_by_key(|r| (r.start, r.end));
    if ranges.windows(2).any(|pair| pair[0].end > pair[1].start) {
        return fail(NOT_A_PACK);
    }
    Ok(entries)
}

/// The next entry of the table, which starts at `table`.
fn read_entry<'a>(zip: &'a [u8], table: usize, reader: &mut Reader<'a>) -> Result<Entry<'a>> {
    let read = (|| {
        (reader.u32()? == CENTRAL).then_some(())?;
        let head = (reader.u16()?, reader.u16()?, reader.u16()?, reader.u16()?);
        let numbers = (reader.u32()?, reader.u32()?, reader.u32()?, reader.u32()?);
        let lens = (reader.u16()?, reader.u16()?, reader.u16()?);
        let rest = (reader.u16()?, reader.u16()?, reader.u32()?, reader.u32()?);
        let name = reader.take(usize::from(lens.0))?;
        let extra = reader.take(usize::from(lens.1))?;
        Some((head, numbers, rest, name, extra, reader.take(usize::from(lens.2))?))
    })();
    let (head, numbers, rest, name, extra, comment) = read.ok_or(NOT_A_PACK)?;
    let (made_by, needs, flags, method) = head;
    let (time, crc, packed, size) = numbers;
    let (disk, internal, external, offset) = rest;
    if flags & ENCRYPTED_FLAGS != 0 {
        return fail(ENCRYPTED);
    }
    // The numbers that do not fit are in the ZIP64 field, in this order.
    let (extra, large) = without_64(extra);
    let mut large = Reader::new(large.unwrap_or_default(), 0);
    let mut wide = |value: u32| {
        if value == u32::MAX { large.u64() } else { Some(u64::from(value)) }
    };
    let read = (|| Some((wide(size)?, wide(packed)?, wide(offset)?)))();
    let (size, packed, offset) = read.ok_or(NOT_A_PACK)?;
    if disk != 0 && !(disk == u16::MAX && large.u32() == Some(0)) {
        return fail(SPLIT);
    }
    // Its own header, in front of its bytes, must name the same file.
    let offset = usize::try_from(offset).map_err(|_| NOT_A_PACK)?;
    let mut local = Reader::new(&zip[..table], offset);
    let read = (|| {
        (local.u32()? == LOCAL).then_some(())?;
        local.take(2)?;
        let same = (local.u16()?, local.u16()?);
        local.take(16)?;
        let lens = (local.u16()?, local.u16()?);
        Some((same, local.take(usize::from(lens.0))?, local.take(usize::from(lens.1))?))
    })();
    let ((local_flags, local_method), local_name, local_extra) = read.ok_or(NOT_A_PACK)?;
    if local_flags & ENCRYPTED_FLAGS != 0 {
        return fail(ENCRYPTED);
    }
    if local_name != name || local_method != method {
        return fail(NOT_A_PACK);
    }
    let packed = usize::try_from(packed).map_err(|_| NOT_A_PACK)?;
    local.take(packed).ok_or(NOT_A_PACK)?;
    Ok(Entry {
        name,
        made_by,
        needs,
        flags,
        method,
        time,
        crc,
        size,
        extra,
        comment,
        internal,
        external,
        data: local.at - packed..local.at,
        local_extra: without_64(local_extra).0,
    })
}

impl Entry<'_> {
    fn is_folder(&self) -> bool {
        self.name.ends_with(b"/")
    }

    /// An ordinary file, by what it says of itself: not a link or a device.
    fn is_file(&self) -> bool {
        let kind = self.external >> 16 & 0o170_000;
        !self.is_folder() && (kind == 0 || kind == 0o100_000)
    }

    /// Unpacks it into `out`: no more than `limit` bytes, however many it
    /// says there are, and all of them right.
    fn unpack(&self, zip: &[u8], limit: u64, out: &mut dyn Write) -> Result<u64> {
        if self.size > limit {
            return fail(TOO_LARGE);
        }
        let packed = &zip[self.data.clone()];
        let mut stored;
        let mut deflated;
        let source: &mut dyn Read = match self.method {
            STORED => {
                stored = packed;
                &mut stored
            }
            DEFLATED => {
                deflated = DeflateDecoder::new(packed);
                &mut deflated
            }
            _ => return fail(NOT_A_PACK),
        };
        let mut crc = crc32fast::Hasher::new();
        let mut buffer = vec![0u8; 64 << 10];
        let mut size = 0u64;
        loop {
            let read = match source.read(&mut buffer) {
                Ok(0) => break,
                Ok(read) => read,
                Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
                Err(_) => return fail(NOT_A_PACK),
            };
            size += read as u64;
            if size > self.size {
                return fail(NOT_A_PACK);
            }
            crc.update(&buffer[..read]);
            out.write_all(&buffer[..read]).map_err(|e| format!("{NO_ROOM}{e}."))?;
        }
        if size != self.size || crc.finalize() != self.crc {
            return fail(NOT_A_PACK);
        }
        Ok(size)
    }
}

/// Names Windows keeps for devices, whatever follows a dot.
fn is_device(part: &str) -> bool {
    let stem = part.split('.').next().unwrap_or("").trim_end();
    let stem = stem.to_uppercase();
    if matches!(stem.as_str(), "CON" | "PRN" | "AUX" | "NUL" | "CONIN$" | "CONOUT$" | "CLOCK$") {
        return true;
    }
    let mut chars = stem.chars();
    let port: String = chars.by_ref().take(3).collect();
    (port == "COM" || port == "LPT")
        && matches!(chars.next(), Some('0'..='9' | '\u{b9}' | '\u{b2}' | '\u{b3}'))
        && chars.next().is_none()
}

/// One step of a path that is a plain name on Windows, macOS and Linux.
fn is_plain(part: &str) -> bool {
    !part.is_empty()
        && part.len() <= 200
        && !part.ends_with(['.', ' '])
        && !part.starts_with(' ')
        && !part.contains(|c: char| c.is_control() || "<>:\"/\\|?*".contains(c))
        // (What turns the text around would show another name.)
        && !part.contains(|c| matches!(c, '\u{202a}'..='\u{202e}' | '\u{2066}'..='\u{2069}'))
        && !is_device(part)
}

/// What a name in a pack (after its folder) is for.
#[derive(Clone, Copy, Debug, PartialEq)]
enum Kind {
    Info,
    Text,
    Asset,
    /// In reading/ (0) or printing/ (1).
    Small(usize),
    /// Anything else, or not a name to write a file under.
    Other,
}

const SMALL: [&str; 2] = ["reading/", "printing/"];

fn kind_of(name: &str) -> Kind {
    if name == "info.json" {
        return Kind::Info;
    }
    if let Some(asset) = name.strip_prefix("assets/") {
        let parts = asset.split('/').count();
        let plain = parts <= 8 && asset.len() <= 800 && asset.split('/').all(is_plain);
        return if plain { Kind::Asset } else { Kind::Other };
    }
    for (i, folder) in SMALL.iter().enumerate() {
        if let Some(file) = name.strip_prefix(folder)
            && file.ends_with(".json")
            && is_plain(file)
        {
            return Kind::Small(i);
        }
    }
    Kind::Other
}

fn is_text(name: &str) -> bool {
    name.len() > "text.".len() && name.starts_with("text.") && is_plain(name)
}

/// A folder a pack may be written with: not one like "../". (Any other name
/// a system allows: "What now?.textbundle/".)
fn is_root(folder: &str) -> bool {
    folder.is_empty()
        || folder.strip_suffix('/').is_some_and(|name| {
            !matches!(name, "" | ".") && !name.contains(|c: char| c.is_control() || "/\\".contains(c)) && !leads_out(folder.as_bytes())
        })
}

/// The folder in the ZIP the pack's files are in ("" or "Name.textbundle/")
/// and the name of its text.
fn find_text(entries: &[Entry]) -> Result<(String, String)> {
    let mut found: Vec<(&str, &str)> = Vec::new();
    for entry in entries.iter().filter(|e| e.is_file()) {
        let Ok(name) = std::str::from_utf8(entry.name) else {
            continue;
        };
        let (folder, file) = name.split_at(name.find('/').map_or(0, |at| at + 1));
        if is_text(file) && is_root(folder) && folder != "__MACOSX/" {
            found.push((folder, file));
        }
    }
    let named = |folder: &str| folder.to_ascii_lowercase().ends_with(".textbundle/");
    // At the top; else in a folder that says it is a bundle; else in any.
    let folder = if found.iter().any(|(folder, _)| folder.is_empty()) {
        ""
    } else {
        let bundles: HashSet<&str> = found.iter().map(|f| f.0).filter(|f| named(f)).collect();
        let folders = if bundles.is_empty() { found.iter().map(|f| f.0).collect() } else { bundles };
        let mut folders = folders.into_iter();
        match (folders.next(), folders.next()) {
            (Some(folder), None) => folder,
            (None, _) => return fail(NO_TEXT),
            _ => return fail(MANY_TEXTS),
        }
    };
    // Markdown, if there are texts of several kinds.
    let rank = |file: &str| match file {
        "text.md" => 0,
        "text.markdown" => 1,
        _ => 2,
    };
    let text = found.iter().filter(|f| f.0 == folder).map(|f| f.1).min_by_key(|file| (rank(file), *file));
    text.map(|file| (folder.to_owned(), file.to_owned())).ok_or(NO_TEXT.to_owned())
}

/// Unpacks a pack into `folder`, which is there and empty: the files of the
/// pack in "bundle", and in "kept.zip" the entries that are not used, as
/// they are. What fails leaves the folder half filled.
pub fn unpack(zip: &[u8], folder: &str) -> Result<Unpacked> {
    unpack_within(zip, folder, &LIMITS)
}

fn unpack_within(zip: &[u8], folder: &str, limits: &Limits) -> Result<Unpacked> {
    let entries = read_entries(zip, limits)?;
    let (root, text) = find_text(&entries)?;
    let bundle = Path::new(folder).join("bundle");
    let at_all = |e: std::io::Error| format!("{NO_ROOM}{e}.");
    fs::create_dir(&bundle).map_err(at_all)?;

    let mut left = limits.total.min((zip.len() as u64).saturating_mul(limits.ratio).saturating_add(limits.slack));
    let mut small_files = [0usize; 2];
    let mut small_left = limits.small_total;
    let mut names = HashSet::new();
    let mut kept = Writer::default();
    let mut unpacked = Unpacked {
        root: root.clone(),
        text: text.clone(),
        assets: Vec::new(),
        kept: 0,
        unsafe_names: 0,
    };
    for entry in &entries {
        let name = std::str::from_utf8(entry.name).ok().and_then(|name| name.strip_prefix(root.as_str()));
        let known = name.is_some_and(|name| {
            name.is_empty() || name == "assets/" || SMALL.contains(&name) || name.starts_with("assets/") && entry.is_folder()
        });
        if known && entry.is_folder() && entry.data.is_empty() {
            continue; // (Made again when there is something in it.)
        }
        let name = name.unwrap_or("");
        let kind = if !entry.is_file() {
            Kind::Other
        } else if name == text {
            Kind::Text
        } else {
            kind_of(name)
        };
        let limit = match kind {
            Kind::Text => limits.text,
            Kind::Asset => limits.asset,
            Kind::Small(i)
                if small_files[i] < limits.small_files && entry.size <= limits.small.min(small_left) =>
            {
                small_files[i] += 1;
                small_left -= entry.size;
                limits.small
            }
            Kind::Info => limits.small,
            _ => 0,
        };
        // One name to all of them, on a system where "A.png" is "a.png" too:
        // the first is the one, and each only ever makes a new file.
        let first = limit > 0 && names.insert(name.to_lowercase());
        let mut file = None;
        if first {
            let path = bundle.join(name);
            if let Some(parent) = path.parent() {
                // (A file may have the name of the folder: "a" and "a/b".)
                if fs::create_dir_all(parent).is_ok() || parent.is_dir() {
                    match fs::OpenOptions::new().write(true).create_new(true).open(&path) {
                        Ok(made) => file = Some(made),
                        Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {}
                        Err(e) => return Err(at_all(e)),
                    }
                }
            }
        }
        let Some(mut file) = file else {
            if name.starts_with("assets/") {
                unpacked.unsafe_names += 1;
            }
            unpacked.kept += 1;
            kept.copy(entry, zip)?;
            continue;
        };
        if entry.size > left {
            return fail(TOO_LARGE);
        }
        left -= entry.unpack(zip, limit.min(left), &mut file)?;
        if kind == Kind::Asset {
            unpacked.assets.push(name["assets/".len()..].to_owned());
        }
    }
    if unpacked.kept > 0 {
        fs::write(Path::new(folder).join("kept.zip"), kept.finish()?).map_err(at_all)?;
    }
    Ok(unpacked)
}

/// Whether a file of this name is packed already: deflate would only take time.
fn is_compressed(name: &str) -> bool {
    const PACKED: [&str; 20] = [
        "png", "jpg", "jpeg", "jpe", "jfif", "gif", "webp", "avif", "heic", "heif", "jxl", "jp2", "svgz", "zip", "gz",
        "7z", "pdf", "mp4", "mov", "webm",
    ];
    name.rsplit_once('.').is_some_and(|(_, suffix)| PACKED.contains(&suffix.to_ascii_lowercase().as_str()))
}

#[derive(Default)]
struct Writer {
    out: Vec<u8>,
    table: Vec<u8>,
    count: usize,
}

struct Header<'a> {
    made_by: u16,
    needs: u16,
    flags: u16,
    method: u16,
    time: u32,
    crc: u32,
    size: u32,
    extra: &'a [u8],
    local_extra: &'a [u8],
    comment: &'a [u8],
    internal: u16,
    external: u32,
}

impl Writer {
    fn entry(&mut self, name: &[u8], header: &Header, packed: &[u8]) -> Result<()> {
        let offset = u32::try_from(self.out.len()).map_err(|_| TOO_LARGE)?;
        let packed_size = u32::try_from(packed.len()).map_err(|_| TOO_LARGE)?;
        let len = |bytes: &[u8]| u16::try_from(bytes.len()).map_err(|_| NOT_A_PACK.to_owned());
        // What both headers have.
        let mut common = Vec::with_capacity(26);
        common.extend(header.needs.to_le_bytes());
        common.extend(header.flags.to_le_bytes());
        common.extend(header.method.to_le_bytes());
        common.extend(header.time.to_le_bytes());
        common.extend(header.crc.to_le_bytes());
        common.extend(packed_size.to_le_bytes());
        common.extend(header.size.to_le_bytes());
        common.extend(len(name)?.to_le_bytes());

        self.out.extend(LOCAL.to_le_bytes());
        self.out.extend(&common);
        self.out.extend(len(header.local_extra)?.to_le_bytes());
        self.out.extend(name);
        self.out.extend(header.local_extra);
        self.out.extend(packed);

        self.table.extend(CENTRAL.to_le_bytes());
        self.table.extend(header.made_by.to_le_bytes());
        self.table.extend(&common);
        self.table.extend(len(header.extra)?.to_le_bytes());
        self.table.extend(len(header.comment)?.to_le_bytes());
        self.table.extend(0u16.to_le_bytes()); // (Disk.)
        self.table.extend(header.internal.to_le_bytes());
        self.table.extend(header.external.to_le_bytes());
        self.table.extend(offset.to_le_bytes());
        self.table.extend(name);
        self.table.extend(header.extra);
        self.table.extend(header.comment);
        self.count += 1;
        Ok(())
    }

    fn add(&mut self, name: &str, bytes: &[u8], time: u32) -> Result<()> {
        let size = u32::try_from(bytes.len()).map_err(|_| TOO_LARGE)?;
        let mut deflated = None;
        if !is_compressed(name) && !bytes.is_empty() {
            let mut encoder = DeflateEncoder::new(Vec::new(), Compression::default());
            if encoder.write_all(bytes).is_ok()
                && let Ok(packed) = encoder.finish()
                // Not if that gains nothing, nor so much that reading it
                // would take it for a bomb (Limits::ratio).
                && packed.len() < bytes.len()
                && (bytes.len() < 4096 || bytes.len() as u64 <= packed.len() as u64 * (LIMITS.ratio - 10))
            {
                deflated = Some(packed);
            }
        }
        let header = Header {
            // Unix, an ordinary file others may read: what unpacking it gives.
            made_by: 3 << 8 | 20,
            needs: 20,
            flags: if name.is_ascii() { 0 } else { UTF8_FLAG },
            method: if deflated.is_some() { DEFLATED } else { STORED },
            time,
            crc: crc32fast::hash(bytes),
            size,
            extra: &[],
            local_extra: &[],
            comment: &[],
            internal: 0,
            external: 0o100_644 << 16,
        };
        self.entry(name.as_bytes(), &header, deflated.as_deref().unwrap_or(bytes))
    }

    /// Another ZIP's entry as it is there, packed bytes and all.
    fn copy(&mut self, entry: &Entry, zip: &[u8]) -> Result<()> {
        let header = Header {
            made_by: entry.made_by,
            needs: entry.needs,
            // (The sizes are in the header now, not after the bytes.)
            flags: entry.flags & !DESCRIPTOR_FLAG,
            method: entry.method,
            time: entry.time,
            crc: entry.crc,
            size: u32::try_from(entry.size).map_err(|_| TOO_LARGE)?,
            extra: &entry.extra,
            local_extra: &entry.local_extra,
            comment: entry.comment,
            internal: entry.internal,
            external: entry.external,
        };
        self.entry(entry.name, &header, &zip[entry.data.clone()])
    }

    fn finish(mut self) -> Result<Vec<u8>> {
        let count = u16::try_from(self.count).ok().filter(|&c| c < u16::MAX).ok_or(TOO_LARGE)?;
        let start = u32::try_from(self.out.len()).map_err(|_| TOO_LARGE)?;
        let size = u32::try_from(self.table.len()).map_err(|_| TOO_LARGE)?;
        self.out.append(&mut self.table);
        self.out.extend(END.to_le_bytes());
        self.out.extend([0; 4]);
        self.out.extend(count.to_le_bytes());
        self.out.extend(count.to_le_bytes());
        self.out.extend(size.to_le_bytes());
        self.out.extend(start.to_le_bytes());
        self.out.extend([0; 2]);
        Ok(self.out)
    }
}

/// Whether a program that unpacks a file or folder of this name could write
/// outside its own folder.
fn leads_out(name: &[u8]) -> bool {
    let slash = |c: &u8| matches!(c, b'/' | b'\\');
    let drive = name.len() > 1 && name[0].is_ascii_alphabetic() && name[1] == b':';
    drive || name.first().is_some_and(slash) || name.split(slash).any(|part| part == b"..")
}

/// A pack of these files, in this order, under the folder `root` in it, then
/// the entries of `kept` (the "kept.zip" of `unpack`, or nothing) as they
/// are, but for those that could do harm where they are unpacked next.
/// `time`: as ZIP has it. Fails rather than make a pack that `unpack` would
/// refuse.
pub fn build(root: &str, parts: &[PackPart], kept: &[u8], time: u32) -> Result<Vec<u8>> {
    let root = if is_root(root) { root } else { "" };
    let mut writer = Writer::default();
    let mut total = 0u64;
    let mut names = HashSet::new();
    for part in parts {
        let read;
        let bytes: &[u8] = if part.file.is_empty() {
            &part.bytes
        } else {
            read = fs::read(&part.file).map_err(|e| format!("{} could not be read: {e}.", part.name))?;
            &read
        };
        let limit = match kind_of(&part.name) {
            Kind::Asset => LIMITS.asset,
            Kind::Info | Kind::Small(_) => LIMITS.small,
            _ if is_text(&part.name) => LIMITS.text,
            _ => return fail(NOT_A_PACK),
        };
        total += bytes.len() as u64;
        if bytes.len() as u64 > limit || total > LIMITS.total {
            return fail("It is too large for one file.");
        }
        let name = format!("{root}{}", part.name);
        writer.add(&name, bytes, time)?;
        names.insert(name.into_bytes());
    }
    if !kept.is_empty() {
        for entry in read_entries(kept, &LIMITS)? {
            // (One we could not read, and made anew since: never two of a name.)
            if !names.contains(entry.name) && !leads_out(entry.name) && (entry.is_file() || entry.is_folder()) {
                writer.copy(&entry, kept)?;
            }
        }
    }
    if writer.count > LIMITS.entries {
        return fail("It is too large for one file.");
    }
    writer.finish()
}

#[cfg(test)]
#[path = "pack_tests.rs"]
mod tests;
