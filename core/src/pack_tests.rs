use super::*;

use std::path::PathBuf;

/// A folder of the test's own, gone with it.
struct Dir(PathBuf);

impl Dir {
    fn new(name: &str) -> Self {
        let path = std::env::temp_dir().join(format!("vn-pack-{}-{name}", std::process::id()));
        let _ = fs::remove_dir_all(&path);
        fs::create_dir_all(path.join("in")).unwrap();
        Dir(path)
    }

    /// Where packs are unpacked: a folder in it, to see what lands beside.
    fn folder(&self) -> String {
        self.0.join("in").to_str().unwrap().to_owned()
    }

    fn file(&self, name: &str) -> Vec<u8> {
        fs::read(self.0.join("in").join(name)).unwrap_or_else(|e| panic!("{name}: {e}"))
    }

    fn has(&self, name: &str) -> bool {
        self.0.join("in").join(name).symlink_metadata().is_ok()
    }

    fn clear(&self) {
        fs::remove_dir_all(self.0.join("in")).unwrap();
        fs::create_dir(self.0.join("in")).unwrap();
    }

    /// Every file and folder in it, from "in/" on.
    fn all(&self) -> Vec<String> {
        fn walk(path: &Path, name: &str, out: &mut Vec<String>) {
            for entry in fs::read_dir(path).unwrap().flatten() {
                let name = format!("{name}{}", entry.file_name().to_string_lossy());
                let kind = entry.file_type().unwrap();
                assert!(kind.is_dir() || kind.is_file(), "{name} is neither a file nor a folder");
                if kind.is_dir() {
                    walk(&entry.path(), &format!("{name}/"), out);
                }
                out.push(name);
            }
        }
        let mut out = Vec::new();
        walk(&self.0, "", &mut out);
        out.sort();
        out
    }
}

impl Drop for Dir {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

/// A ZIP with these entries, whatever their names.
fn zip(entries: &[(&str, &[u8])]) -> Vec<u8> {
    let mut writer = Writer::default();
    for (name, bytes) in entries {
        writer.add(name, bytes, 0).unwrap();
    }
    writer.finish().unwrap()
}

fn error(zip: &[u8]) -> String {
    let dir = Dir::new(&format!("error-{:x}", crc32fast::hash(zip)));
    let error = unpack(zip, &dir.folder()).err().expect("it was unpacked");
    assert!(dir.all().iter().all(|f| f.starts_with("in")), "{:?}", dir.all());
    error
}

fn part(name: &str, bytes: &[u8]) -> PackPart {
    PackPart {
        name: name.to_owned(),
        file: String::new(),
        bytes: bytes.to_vec(),
    }
}

/// The place of a number in the header of the table's first entry.
fn table_at(zip: &[u8], field: usize) -> usize {
    let end = zip.len() - 22;
    u32::from_le_bytes(zip[end + 16..end + 20].try_into().unwrap()) as usize + field
}

#[test]
fn a_pack_comes_back_as_it_was_built() {
    let dir = Dir::new("round");
    let picture: Vec<u8> = (0..100_000u64).map(|i| (i * i >> 7) as u8).collect();
    fs::write(dir.0.join("p.png"), &picture).unwrap();
    let parts = [
        part("info.json", b"{\"version\": 2}"),
        part("text.md", "# Caf\u{e9}\n".repeat(500).as_bytes()),
        PackPart {
            name: "assets/a b.png".into(),
            file: dir.0.join("p.png").to_str().unwrap().into(),
            bytes: Vec::new(),
        },
        part("assets/sub/d.svg", &b"<svg/>".repeat(50)),
        part("reading/2 columns.json", b"{}"),
        part("printing/2026-12-28 03.15.json", b"{}"),
    ];
    let pack = build("notes.textbundle/", &parts, &[], 0x5b9c_1234).unwrap();
    let found = unpack(&pack, &dir.folder()).unwrap();
    assert_eq!((found.root.as_str(), found.text.as_str()), ("notes.textbundle/", "text.md"));
    assert_eq!(found.assets, ["a b.png", "sub/d.svg"]);
    assert_eq!((found.kept, found.unsafe_names), (0, 0));
    assert!(!dir.has("kept.zip"));
    assert_eq!(dir.file("bundle/assets/a b.png"), picture);
    for p in parts.iter().filter(|p| p.file.is_empty()) {
        assert_eq!(dir.file(&format!("bundle/{}", p.name)), p.bytes);
    }
    // The text is packed; the picture is as it is.
    let entries = read_entries(&pack, &LIMITS).unwrap();
    let method = |name: &str| entries.iter().find(|e| e.name.ends_with(name.as_bytes())).unwrap().method;
    assert_eq!((method("text.md"), method("a b.png"), method("d.svg")), (DEFLATED, STORED, DEFLATED));
    assert_eq!(entries[0].name, b"notes.textbundle/info.json");
}

#[test]
fn what_is_not_known_is_kept_byte_for_byte() {
    // Packed by another program: extra fields, a comment, a method of its
    // own, sizes after the bytes, names that are not UTF-8.
    let mut writer = Writer::default();
    writer.add("info.json", b"{}", 7).unwrap();
    let odd = Header {
        made_by: 19 << 8 | 63,
        needs: 63,
        flags: DESCRIPTOR_FLAG,
        method: 93,
        time: 0x1234_5678,
        crc: 0xdead_beef,
        size: 12345,
        extra: b"\x55\x54\x01\x00x",
        local_extra: b"\x55\x54\x02\x00yz",
        comment: b"a note",
        internal: 1,
        external: 0o100_600 << 16,
    };
    writer.entry(b"QuickLook/\xff\xfe.bin", &odd, b"not deflate at all").unwrap();
    writer.add("text.md", b"text", 7).unwrap();
    writer.add("other/", b"", 7).unwrap();
    writer.add("text.html", b"<p>text", 7).unwrap();
    let theirs = writer.finish().unwrap();

    let dir = Dir::new("kept");
    let found = unpack(&theirs, &dir.folder()).unwrap();
    assert_eq!((found.kept, found.unsafe_names, found.text.as_str()), (3, 0, "text.md"));
    assert_eq!(dir.all(), ["in", "in/bundle", "in/bundle/info.json", "in/bundle/text.md", "in/kept.zip"]);

    // Twice over, as by two saves.
    let mut ours = build("", &[part("text.md", b"new")], &dir.file("kept.zip"), 0).unwrap();
    dir.clear();
    unpack(&ours, &dir.folder()).unwrap();
    ours = build("", &[part("text.md", b"newer")], &dir.file("kept.zip"), 0).unwrap();
    let entries = read_entries(&ours, &LIMITS).unwrap();
    let entry = entries.iter().find(|e| e.name.starts_with(b"QuickLook")).unwrap();
    assert_eq!(&ours[entry.data.clone()], b"not deflate at all");
    assert_eq!((entry.method, entry.time, entry.crc, entry.size), (93, 0x1234_5678, 0xdead_beef, 12345));
    assert_eq!((entry.extra.as_slice(), entry.comment), (odd.extra, odd.comment));
    assert_eq!(entry.local_extra, odd.local_extra);
    assert_eq!((entry.made_by, entry.internal, entry.external), (odd.made_by, 1, odd.external));
    assert_eq!(entries.len(), 4);
}

#[test]
fn never_two_entries_of_one_name() {
    // A layout too large to be read stays aside; one made in its place wins.
    let kept = zip(&[("reading/scroll.json", b"theirs"), ("x", b"x")]);
    let pack = build("", &[part("text.md", b""), part("reading/scroll.json", b"ours")], &kept, 0).unwrap();
    assert_eq!(read_entries(&pack, &LIMITS).unwrap().len(), 3);
    let dir = Dir::new("two");
    unpack(&pack, &dir.folder()).unwrap();
    assert_eq!(dir.file("bundle/reading/scroll.json"), b"ours");
}

#[test]
fn names_that_lead_elsewhere_are_not_unpacked() {
    let bad = [
        "/etc/passwd",
        "../up.png",
        "assets/../../up.png",
        "assets/../text.md",
        "assets//a.png",
        "assets/./a.png",
        "assets/..",
        "assets/...",
        "C:/a.png",
        "assets/C:/a.png",
        "assets/a.png:stream",
        "assets\\..\\..\\up.png",
        "assets/..\\..\\up.png",
        "assets/CON",
        "assets/con.png",
        "assets/Lpt1.tar.gz",
        "assets/COM\u{b9}.png",
        "assets/nul .png",
        "assets/a.png.",
        "assets/a.png ",
        "assets/a\0.png",
        "assets/a\n.png",
        "assets/gnp.\u{202e}a.exe",
        "reading/../info.json",
        "reading/sub/a.json",
        "reading/a.exe",
        "printing/aux.json",
        "INFO.JSON/../../x",
        "assets/1/2/3/4/5/6/7/8/9.png",
    ];
    let mut entries: Vec<(&str, &[u8])> = vec![("text.md", b"good"), ("assets/good.png", b"good")];
    entries.extend(bad.iter().map(|name| (*name, b"bad".as_slice())));
    let dir = Dir::new("names");
    let found = unpack(&zip(&entries), &dir.folder()).unwrap();
    assert_eq!(found.assets, ["good.png"]);
    assert_eq!(found.kept, bad.len());
    assert_eq!(
        dir.all(),
        ["in", "in/bundle", "in/bundle/assets", "in/bundle/assets/good.png", "in/bundle/text.md", "in/kept.zip"]
    );
    assert_eq!(dir.file("bundle/text.md"), b"good");
}

#[test]
fn names_that_lead_elsewhere_are_not_written_again() {
    let harmful = ["/etc/passwd", "\\x", "../up.png", "a/../../up.png", "assets\\..\\..\\up.png", "..", "C:/a.png", "c:a"];
    let harmless = ["other/notes: 1.txt", "a..b", "..c/d", "aux.txt", "folder/", "assets/a.png."];
    let mut entries: Vec<(&str, &[u8])> = vec![("text.md", b"good")];
    entries.extend(harmful.iter().chain(&harmless).map(|name| (*name, b"".as_slice())));
    let dir = Dir::new("again");
    unpack(&zip(&entries), &dir.folder()).unwrap();
    let pack = build("", &[part("text.md", b"good")], &dir.file("kept.zip"), 0).unwrap();
    let names: Vec<_> = read_entries(&pack, &LIMITS).unwrap().iter().map(|e| String::from_utf8_lossy(e.name).into_owned()).collect();
    assert_eq!(names, [&["text.md"], harmless.as_slice()].concat());
    // Nor its own folder, whoever says so.
    let pack = build("../", &[part("text.md", b"good")], &[], 0).unwrap();
    assert_eq!(read_entries(&pack, &LIMITS).unwrap()[0].name, b"text.md");
}

#[test]
fn one_file_for_names_that_differ_only_in_case() {
    let dir = Dir::new("case");
    let pack = zip(&[
        ("text.md", b""),
        ("assets/A.png", b"first"),
        ("assets/a.PNG", b"second"),
        ("assets/dir", b"a file"),
        ("assets/dir/x.png", b"in it"),
    ]);
    let found = unpack(&pack, &dir.folder()).unwrap();
    assert_eq!(found.assets, ["A.png", "dir"]);
    assert_eq!((found.kept, found.unsafe_names), (2, 2));
    assert_eq!(dir.file("bundle/assets/A.png"), b"first");
}

#[test]
fn links_and_devices_are_not_files() {
    for kind in [0o120_000u32, 0o020_000, 0o010_000, 0o140_000, 0o040_000] {
        let mut writer = Writer::default();
        writer.add("text.md", b"", 0).unwrap();
        writer.add("assets/a.png", b"/etc/passwd", 0).unwrap();
        let mut pack = writer.finish().unwrap();
        let at = table_at(&pack, 46 + "text.md".len() + 38);
        pack[at..at + 4].copy_from_slice(&(kind << 16 | 0o777 << 16).to_le_bytes());
        let dir = Dir::new(&format!("link-{kind:o}"));
        let found = unpack(&pack, &dir.folder()).unwrap();
        assert_eq!((found.assets.len(), found.unsafe_names), (0, 1), "{kind:o}");
        assert!(!dir.has("bundle/assets"));
    }
}

#[test]
fn a_bomb_is_refused_while_it_unpacks() {
    // 300 MB in a pack of 300 kB: more than a pack of its size may hold.
    let zeros = vec![0u8; 300 << 20];
    let mut encoder = DeflateEncoder::new(Vec::new(), Compression::fast());
    encoder.write_all(&zeros).unwrap();
    let packed = encoder.finish().unwrap();
    let make = |said: u32| {
        let mut writer = Writer::default();
        writer.add("text.md", b"", 0).unwrap();
        let header = Header {
            made_by: 20,
            needs: 20,
            flags: 0,
            method: DEFLATED,
            time: 0,
            crc: crc32fast::hash(&zeros),
            size: said,
            extra: &[],
            local_extra: &[],
            comment: &[],
            internal: 0,
            external: 0,
        };
        writer.entry(b"assets/a.bmp", &header, &packed).unwrap();
        writer.finish().unwrap()
    };
    assert_eq!(error(&make(zeros.len() as u32)), TOO_LARGE);
    // It says it is small: no more than that is written.
    let dir = Dir::new("liar");
    assert_eq!(unpack(&make(1000), &dir.folder()).err().unwrap(), NOT_A_PACK);
    assert!(dir.file("bundle/assets/a.bmp").len() <= 1000);
}

#[test]
fn each_limit_holds() {
    let pack = zip(&[
        ("text.md", b"12345"),
        ("assets/a.png", b"12345"),
        ("assets/b.png", b"12345"),
        ("reading/a.json", b"12345"),
        ("reading/b.json", b"12345"),
    ]);
    let run = |name: &str, change: &dyn Fn(&mut Limits)| {
        let mut limits = LIMITS;
        change(&mut limits);
        let dir = Dir::new(&format!("limit-{name}"));
        unpack_within(&pack, &dir.folder(), &limits).map(|found| found.kept)
    };
    assert_eq!(run("none", &|_| {}), Ok(0));
    assert_eq!(run("entries", &|l| l.entries = 4), fail(TOO_LARGE));
    assert_eq!(run("text", &|l| l.text = 4), fail(TOO_LARGE));
    assert_eq!(run("asset", &|l| l.asset = 4), fail(TOO_LARGE));
    assert_eq!(run("total", &|l| l.total = 24), fail(TOO_LARGE));
    assert_eq!(run("exact", &|l| l.total = 25), Ok(0));
    assert_eq!(run("ratio", &|l| (l.ratio, l.slack) = (0, 24)), fail(TOO_LARGE));
    // Layouts beyond theirs are left aside.
    assert_eq!(run("small", &|l| l.small = 4), Ok(2));
    assert_eq!(run("files", &|l| l.small_files = 1), Ok(1));
    assert_eq!(run("small-total", &|l| l.small_total = 9), Ok(1));
    assert_eq!(run("small-exact", &|l| l.small_total = 10), Ok(0));
}

#[test]
fn a_pack_built_here_opens_here() {
    // Text that deflates a thousandfold is stored: it is no bomb.
    let long = vec![b' '; 100 << 20];
    let pack = build("", &[part("text.md", &long)], &[], 0).unwrap();
    let dir = Dir::new("long");
    unpack(&pack, &dir.folder()).unwrap();
    assert_eq!(dir.file("bundle/text.md").len(), long.len());
}

#[test]
fn locked_split_and_damaged_packs_are_refused() {
    let good = zip(&[("text.md", b"some text, some text, some text"), ("assets/a.png", b"png")]);
    unpack(&good, &Dir::new("good").folder()).unwrap();
    let with = |at: usize, value: u8| {
        let mut bad = good.clone();
        bad[at] = value;
        bad
    };
    assert_eq!(error(&with(table_at(&good, 8), 1)), ENCRYPTED);
    assert_eq!(error(&with(6, 1)), ENCRYPTED); // (In its own header only.)
    let end = good.len() - 22;
    assert_eq!(error(&with(end + 4, 1)), SPLIT);
    assert_eq!(error(&with(end + 10, 9)), SPLIT);
    assert_eq!(error(&with(table_at(&good, 34), 1)), SPLIT);
    assert_eq!(error(&with(table_at(&good, 16), !good[table_at(&good, 16)])), NOT_A_PACK); // Checksum.
    assert_eq!(error(&with(30, b'T')), NOT_A_PACK); // Another name in its own header.
    assert_eq!(error(&with(38, 0xff)), NOT_A_PACK); // Its bytes.
    assert_eq!(error(&good[..good.len() - 1]), NOT_A_PACK);
    assert_eq!(error(&[b"MZ".as_slice(), &good].concat()), NOT_A_PACK);
    assert_eq!(error(b"# Only text\n"), NOT_A_PACK);
    assert_eq!(error(b""), NOT_A_PACK);
    assert_eq!(error(&zip(&[])), NO_TEXT);
    assert_eq!(error(&zip(&[("info.json", b"{}"), ("notes.md", b"")])), NO_TEXT);
    assert_eq!(error(&zip(&[("a.textbundle/text.md", b""), ("b.textbundle/text.md", b"")])), MANY_TEXTS);
}

#[test]
fn two_entries_of_one_name_or_place_are_refused() {
    assert_eq!(error(&zip(&[("text.md", b"one"), ("text.md", b"two")])), NOT_A_PACK);
    // The second entry of the table with the bytes of the first.
    let mut pack = zip(&[("assets/a", b"one"), ("text.md", b"two")]);
    let second = table_at(&pack, 0) + 46 + 8;
    let first: Vec<u8> = pack[second - 54..second].to_vec();
    let end = pack.len() - 22;
    let mut same = pack[..second].to_vec();
    same.extend(&first);
    let size = (same.len() - table_at(&pack, 0)) as u32;
    let mut tail = pack.split_off(end);
    tail[12..16].copy_from_slice(&size.to_le_bytes());
    same.extend(tail);
    assert_eq!(error(&same), NOT_A_PACK);
}

#[test]
fn packs_of_other_programs() {
    let text = |entries: &[(&str, &[u8])]| {
        let pack = zip(entries);
        find_text(&read_entries(&pack, &LIMITS).unwrap()).map(|(root, text)| root + "|" + &text)
    };
    // In a folder of the bundle's name (the standard's example, Bear), or not.
    assert_eq!(text(&[("N.textbundle/", b""), ("N.textbundle/text.markdown", b"")]).unwrap(), "N.textbundle/|text.markdown");
    assert_eq!(text(&[("text.txt", b""), ("assets/text.md", b"")]).unwrap(), "|text.txt");
    assert_eq!(text(&[("__MACOSX/text.md", b""), ("x/text.md", b"")]).unwrap(), "x/|text.md");
    assert_eq!(text(&[("y/text.md", b""), ("x.textbundle/text.md", b"")]).unwrap(), "x.textbundle/|text.md");
    // Not in one that leads elsewhere when another program unpacks it.
    for root in ["../", "/", "C:/", "./", "a\\b/", "a\n/"] {
        assert!(text(&[(&format!("{root}text.md"), b"")]).is_err(), "{root}");
    }
    // Any other name a system allows, also when it is written again.
    for root in ["What now?.textbundle/", "Plan: 2026.textbundle/", "A \"B\".textbundle/", "con/", "..a./"] {
        assert_eq!(text(&[(&format!("{root}text.md"), b"")]).unwrap(), format!("{root}|text.md"));
        let pack = build(root, &[part("text.md", b"")], &[], 0).unwrap();
        assert_eq!(text(&[]).err(), Some(NO_TEXT.into()));
        assert_eq!(find_text(&read_entries(&pack, &LIMITS).unwrap()).unwrap().0, root);
    }
    // Of several texts, the Markdown one.
    assert_eq!(text(&[("text.html", b""), ("text.markdown", b"")]).unwrap(), "|text.markdown");
}

/// Large numbers in the fields for them, as streaming programs write.
#[test]
fn a_zip64_pack_is_read() {
    let small = zip(&[("text.md", b"text")]);
    let table = table_at(&small, 0);
    let end = small.len() - 22;
    let mut pack = small[..table].to_vec();
    let mut entry = small[table..end].to_vec();
    let size = u32::from_le_bytes(entry[24..28].try_into().unwrap());
    entry[20..28].fill(0xff);
    entry[42..46].fill(0xff);
    entry[30..32].copy_from_slice(&28u16.to_le_bytes());
    entry.extend([1, 0, 24, 0]);
    entry.extend(u64::from(size).to_le_bytes());
    entry.extend(u64::from(size).to_le_bytes());
    entry.extend(0u64.to_le_bytes());
    pack.extend(&entry);
    let end_64 = pack.len();
    pack.extend(END_64.to_le_bytes());
    pack.extend(44u64.to_le_bytes());
    pack.extend([45, 0, 45, 0, 0, 0, 0, 0, 0, 0, 0, 0]);
    pack.extend(1u64.to_le_bytes());
    pack.extend(1u64.to_le_bytes());
    pack.extend((entry.len() as u64).to_le_bytes());
    pack.extend((table as u64).to_le_bytes());
    pack.extend(LOCATOR_64.to_le_bytes());
    pack.extend([0; 4]);
    pack.extend((end_64 as u64).to_le_bytes());
    pack.extend(1u32.to_le_bytes());
    pack.extend(END.to_le_bytes());
    pack.extend([0, 0, 0, 0]);
    pack.extend([0xff; 12]);
    pack.extend([0, 0]);
    let dir = Dir::new("zip64");
    unpack(&pack, &dir.folder()).unwrap();
    assert_eq!(dir.file("bundle/text.md"), b"text");
}

/// Small random numbers, the same in every run.
struct Random(u64);

impl Random {
    fn below(&mut self, n: usize) -> usize {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        (self.0 % n.max(1) as u64) as usize
    }
}

/// Bytes changed, cut out, doubled: never a panic, never a file outside,
/// and what does open can be built and opened again.
#[test]
fn damaged_at_random() {
    let dir = Dir::new("fuzz");
    let mut good = zip(&[
        ("n.textbundle/info.json", b"{\"version\": 2}"),
        ("n.textbundle/text.md", &b"![](assets/a.png) ".repeat(20)),
        ("n.textbundle/assets/a.png", b"a picture"),
        ("n.textbundle/assets/b/c.svg", &b"<svg></svg>".repeat(20)),
        ("n.textbundle/reading/scroll.json", b"{}"),
        ("n.textbundle/other/x", b"kept"),
    ]);
    // A second kind of end, so that the larger records are read too.
    good.splice(good.len() - 22..good.len() - 22, [0x50, 0x4b, 6, 7].into_iter().chain([0; 16]));
    let plain = zip(&[("text.md", b"text"), ("assets/a.png", b"a"), ("x", b"kept")]);
    let mut random = Random(0x9e37_79b9_7f4a_7c15);
    let mut opened = 0;
    for round in 0..6000 {
        let mut bytes = if round % 2 == 0 { plain.clone() } else { good.clone() };
        for _ in 0..1 + random.below(3) {
            let at = random.below(bytes.len());
            match random.below(6) {
                0 => bytes[at] = random.below(256) as u8,
                1 => bytes[at] ^= 1 << random.below(8),
                2 => bytes.truncate(at),
                3 => {
                    let to = (at + random.below(40)).min(bytes.len());
                    bytes.drain(at..to);
                }
                4 => {
                    let to = (at + random.below(40)).min(bytes.len());
                    let piece = bytes[at..to].to_vec();
                    let to = random.below(bytes.len());
                    bytes.splice(to..to, piece);
                }
                _ => {
                    // The numbers most likely to go wrong.
                    let value = [0, 1, u32::MAX, u32::MAX - 1, 1 << 31, bytes.len() as u32][random.below(6)];
                    let to = (at + 4).min(bytes.len());
                    bytes[at..to].copy_from_slice(&value.to_le_bytes()[..to - at]);
                }
            }
            if bytes.is_empty() {
                break;
            }
        }
        dir.clear();
        let Ok(found) = unpack(&bytes, &dir.folder()) else {
            assert!(dir.all().iter().all(|f| f.starts_with("in")));
            continue;
        };
        opened += 1;
        for name in dir.all() {
            assert!(
                name == "in" || name == "in/kept.zip" || name == "in/bundle" || name.starts_with("in/bundle/"),
                "{name}"
            );
        }
        let kept = if found.kept > 0 { dir.file("kept.zip") } else { Vec::new() };
        let mut parts = vec![part(&found.text, &dir.file(&format!("bundle/{}", found.text)))];
        for asset in &found.assets {
            parts.push(part(&format!("assets/{asset}"), &dir.file(&format!("bundle/assets/{asset}"))));
        }
        let again = build(&found.root, &parts, &kept, 0).unwrap();
        dir.clear();
        let second = unpack(&again, &dir.folder()).unwrap();
        assert_eq!((second.text, second.assets), (found.text, found.assets), "round {round}");
    }
    assert!(opened > 200, "only {opened} opened");
}

/// Any bytes with an end record: the reader alone, many times over.
#[test]
fn random_tables_never_panic() {
    let mut random = Random(0x2545_f491_4f6c_dd1d);
    for _ in 0..100_000 {
        let len = random.below(200);
        let mut bytes: Vec<u8> = (0..len).map(|_| [0, 0, 1, 2, 0x50, 0x4b, 0xff][random.below(7)]).collect();
        if random.below(2) == 0 {
            bytes.extend(CENTRAL.to_le_bytes());
            bytes.extend((0..42 + random.below(30)).map(|_| [0u8, 0, 0, 1, 0xff][random.below(5)]));
        }
        let size = bytes.len() as u32;
        bytes.extend(END.to_le_bytes());
        bytes.extend([0, 0, 0, 0, 1, 0, 1, 0]);
        let start = random.below(size as usize + 1) as u32;
        bytes.extend((size - start).to_le_bytes());
        bytes.extend(start.to_le_bytes());
        bytes.extend([0, 0]);
        let _ = read_entries(&bytes, &LIMITS);
    }
}
