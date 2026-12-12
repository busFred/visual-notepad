//! The license texts shipped for merman and RaTeX (resources/licenses,
//! copied into packages by scripts/collect_licenses.py) cover the crates the
//! app is built with, at their versions in Cargo.lock.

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
