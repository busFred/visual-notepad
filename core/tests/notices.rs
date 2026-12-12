//! The license texts shipped for the Rust crates (resources/licenses,
//! copied into packages by scripts/collect_licenses.py) cover the crates the
//! app is built with, at their versions in Cargo.lock: merman's and RaTeX's
//! in their own folders, and every crate's in `rust` (written by
//! scripts/rust_licenses.py).

use std::path::Path;

/// merman crates in Cargo.lock for features the app leaves off (ASCII
/// output, editor support, analysis): not built.
const NOT_BUILT: &[&str] = &[
    "merman-analysis",
    "merman-ascii",
    "merman-ascii-core",
    "merman-ascii-graph",
    "merman-ascii-sequence",
    "merman-ascii-structured",
    "merman-editor-core",
];

#[test]
fn merman_notices_cover_every_crate_at_its_version() {
    let core = Path::new(env!("CARGO_MANIFEST_DIR"));
    let kept = core.join("../resources/licenses/merman");
    let readme = std::fs::read_to_string(kept.join("README.md")).expect("README.md");
    let lock = std::fs::read_to_string(core.join("Cargo.lock")).expect("Cargo.lock");
    let ratex = std::fs::read_to_string(core.join("../resources/licenses/ratex/README.md")).expect("ratex README.md");
    let (mut checked, mut ratex_checked) = (0, 0);
    for package in lock.split("[[package]]").skip(1) {
        let field = |name: &str| {
            package.lines().find_map(|line| line.strip_prefix(&format!("{name} = \"")).and_then(|v| v.strip_suffix('"')))
        };
        let (Some(name), Some(version)) = (field("name"), field("version")) else { continue };
        let merman = name.starts_with("merman") || name.starts_with("dugong") || name == "manatee" || name == "roughr-merman";
        if name.starts_with("ratex") {
            assert!(ratex.contains(&format!("| {name} | {version} |")), "{name} {version} is not in resources/licenses/ratex/README.md");
            ratex_checked += 1;
        }
        if !merman || NOT_BUILT.contains(&name) {
            continue;
        }
        assert!(readme.contains(&format!("| {name} | {version} |")), "{name} {version} is not in resources/licenses/merman/README.md");
        checked += 1;
    }
    assert!(ratex_checked >= 9, "{ratex_checked} RaTeX crates");
    for text in ["LICENSE", "KaTeX-fonts-NOTICE.txt", "KaTeX-fonts-OFL.txt", "KaTeX-fonts-FONT_NOTICE.txt"] {
        assert!(core.join("../resources/licenses/ratex").join(text).is_file(), "ratex/{text} is missing");
    }
    assert!(checked >= 20, "{checked} crates");
    // Every text the README names is there.
    for text in readme.split('`').filter(|part| part.starts_with("third-party/") || part.starts_with("LICENSE-") || part.ends_with("-LICENSE")) {
        assert!(kept.join(text).exists(), "{text} is missing");
    }
}

/// The packages of Cargo.lock: name and version.
fn lock_packages(lock: &str) -> Vec<(&str, &str)> {
    lock.split("[[package]]")
        .skip(1)
        .filter_map(|package| {
            let field = |name: &str| {
                package.lines().find_map(|line| line.strip_prefix(&format!("{name} = \"")).and_then(|v| v.strip_suffix('"')))
            };
            Some((field("name")?, field("version")?))
        })
        .collect()
}

/// Every crate in Cargo.lock is in resources/licenses/rust/README.md at its
/// version: built into the app, with license texts that are there, or not
/// built (and why). A crate added or updated without running
/// scripts/rust_licenses.py fails here.
#[test]
fn every_rust_crate_has_its_license_texts() {
    let core = Path::new(env!("CARGO_MANIFEST_DIR"));
    let kept = core.join("../resources/licenses/rust");
    let readme = std::fs::read_to_string(kept.join("README.md")).expect("resources/licenses/rust/README.md");
    let lock = std::fs::read_to_string(core.join("Cargo.lock")).expect("Cargo.lock");
    let (built, others) = readme.split_once("## In `core/Cargo.lock`, not built into the app").expect("both tables");
    let rows = |table: &str| -> Vec<String> {
        table.lines().filter(|line| line.starts_with("| ") && !line.starts_with("| Crate |")).map(str::to_owned).collect()
    };
    let (built, others) = (rows(built), rows(others));
    let packages = lock_packages(&lock);
    let mut linked = 0;
    for (name, version) in &packages {
        let row = format!("| {name} | {version} |");
        if let Some(line) = built.iter().find(|line| line.starts_with(&row)) {
            let texts: Vec<&str> = line.split('`').skip(1).step_by(2).collect();
            assert!(!texts.is_empty(), "{name} {version}: no license text");
            for text in texts {
                let size = std::fs::metadata(kept.join(text)).map(|m| m.len()).unwrap_or(0);
                assert!(size > 0, "{name} {version}: {text} is missing");
            }
            linked += 1;
        } else {
            assert!(
                others.iter().any(|line| line.starts_with(&row)),
                "{name} {version} is not in resources/licenses/rust/README.md: run scripts/rust_licenses.py"
            );
        }
    }
    // No row for a crate that is gone (or at another version).
    for line in built.iter().chain(&others) {
        assert!(packages.iter().any(|(name, version)| line.starts_with(&format!("| {name} | {version} |"))), "{line}: not in Cargo.lock");
    }
    // The crates core names itself are built in, of course.
    let manifest = std::fs::read_to_string(core.join("Cargo.toml")).expect("Cargo.toml");
    let dependencies = manifest.split("[dependencies]").nth(1).and_then(|rest| rest.split("\n[").next()).expect("[dependencies]");
    for name in dependencies.lines().filter_map(|line| line.split_once(" = ")).map(|(name, _)| name.trim()) {
        assert!(built.iter().any(|line| line.starts_with(&format!("| {name} |"))), "{name}: a dependency of core, not listed as built");
    }
    assert!(linked >= 200, "{linked} crates");
}
