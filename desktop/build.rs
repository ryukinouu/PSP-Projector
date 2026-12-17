use std::path::{Path, PathBuf};

fn main() {
    edition();
    core();
    plugin();
    version();
}

/// The base version or the Pro version: the Pro version is built from a tree that has the
/// folder pro/ (not part of this repository: see README, Licence), with the feature `pro`.
/// The two have to agree, so that neither is ever built by mistake for the other.
/// RAVEN_BASE=1 builds the base version from a tree that has pro/, on purpose.
fn edition() {
    println!("cargo:rerun-if-env-changed=RAVEN_BASE");
    let folder = Path::new("../pro/desktop/src").is_dir();
    let feature = std::env::var_os("CARGO_FEATURE_PRO").is_some();
    let base_asked = std::env::var_os("RAVEN_BASE").is_some_and(|v| v == "1");
    let wrong = match (folder, feature, base_asked) {
        (true, false, false) => Some("the folder pro/ is here, so this is the Pro version: build it with `--features pro`, or set RAVEN_BASE=1 for the base version"),
        (false, true, _) => Some("the feature `pro` is on, but the folder pro/ is not here: the Pro version's files are not part of this repository"),
        (true, true, true) => Some("RAVEN_BASE=1 asks for the base version, but the feature `pro` is on"),
        _ => None,
    };
    if let Some(wrong) = wrong {
        eprintln!("PSP-Projector: {wrong}.");
        std::process::exit(1);
    }
}

/// The app's core, built for this computer from the Windows app's own files (../pc/src/core),
/// with the plain C interface this program calls it through (native/ppj_c.h) and the demo PSP.
fn core() {
    let core = Path::new("../pc/src/core");
    let files = ["parser.cpp", "pixels.cpp", "mixer.cpp", "util.cpp", "smooth.cpp", "presence.cpp"];
    let headers = ["parser.h", "pixels.h", "mixer.h", "util.h", "smooth.h", "presence.h"];
    let mut build = cc::Build::new();
    build.cpp(true).std("c++17").warnings(true).include("../protocol").include("../pc/src").include("native");
    for file in files {
        build.file(core.join(file));
        println!("cargo:rerun-if-changed=../pc/src/core/{file}");
    }
    for header in headers {
        println!("cargo:rerun-if-changed=../pc/src/core/{header}");
    }
    for file in ["ppj_c.cpp", "demo.cpp"] {
        build.file(Path::new("native").join(file));
        println!("cargo:rerun-if-changed=native/{file}");
    }
    println!("cargo:rerun-if-changed=native/ppj_c.h");
    println!("cargo:rerun-if-changed=../protocol/pspprojector_proto.h");
    // The Pro version: its part of the core, and of the C interface.
    if std::env::var_os("CARGO_FEATURE_PRO").is_some() {
        build.include("../pro/pc/src").include("../pro/desktop/native");
        for file in ["../pro/pc/src/core/ed25519.cpp", "../pro/pc/src/core/entitlement.cpp", "../pro/pc/src/core/pacing.cpp", "../pro/desktop/native/ppj_pro_c.cpp"] {
            build.file(file);
        }
        println!("cargo:rerun-if-changed=../pro");
    }
    build.compile("ppjcore");
}

/// Puts the PSP plugin (dist/psp-projector.prx, from build-plugin.sh; or the file PPJ_PLUGIN
/// names) where installer.rs takes it into the program. Without it the program is still built,
/// for the tests and for working on the window, and says that it has no plugin to install; a
/// build on GitHub (CI is set) must have it.
fn plugin() {
    let out = PathBuf::from(std::env::var_os("OUT_DIR").expect("cargo sets OUT_DIR"));
    let path = std::env::var_os("PPJ_PLUGIN").map(PathBuf::from).unwrap_or_else(|| Path::new("..").join("dist").join("psp-projector.prx"));
    println!("cargo:rerun-if-env-changed=PPJ_PLUGIN");
    println!("cargo:rerun-if-env-changed=CI");
    println!("cargo:rerun-if-changed={}", path.display());
    let bytes = std::fs::read(&path).unwrap_or_default();
    if bytes.is_empty() {
        if std::env::var_os("CI").is_some() {
            panic!("{} is not there: build the plugin first (build-plugin.sh)", path.display());
        }
        println!("cargo:warning={} is not there, so this build cannot install the plugin on a PSP (build the plugin first: see README)", path.display());
    }
    std::fs::write(out.join("psp-projector.prx"), bytes).expect("OUT_DIR can be written");
}

/// The version the About message shows: VERSION (the release workflow sets it from the tag,
/// v0.5.0 -> 0.5.0), or "dev". A build with the Pro features unlocked is never a release.
fn version() {
    println!("cargo:rerun-if-env-changed=VERSION");
    let version = std::env::var("VERSION").ok().filter(|v| !v.trim().is_empty()).unwrap_or_else(|| "dev".into());
    let usable = version.chars().all(|c| c.is_ascii_alphanumeric() || ".+ -".contains(c));
    assert!(usable, "unusable VERSION: {version}");
    let release = {
        let parts: Vec<&str> = version.split('.').collect();
        parts.len() == 3 && parts.iter().all(|p| !p.is_empty() && p.chars().all(|c| c.is_ascii_digit()))
    };
    if release && std::env::var_os("CARGO_FEATURE_PRO_UNLOCKED").is_some() {
        panic!("pro-unlocked is for test builds, not for version {version}");
    }
    if release {
        let package = std::env::var("CARGO_PKG_VERSION").expect("cargo sets CARGO_PKG_VERSION");
        assert!(package == version, "VERSION is {version}, but desktop/Cargo.toml says {package}");
    }
    // The Pro version says so after the number.
    let pro = if std::env::var_os("CARGO_FEATURE_PRO").is_some() { " Pro" } else { "" };
    println!("cargo:rustc-env=PPJ_APP_VERSION={version}{pro}");
}
