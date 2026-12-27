# Homebrew Distribution Plan for `pluminate-ai`

Distribute `pluminate-ai` on macOS via a single command without requiring users to tap separately or exposing the private source repository:

```sh
brew install pluminate/tap/pluminate-ai
```

## Architecture

This follows the same 3-repository pattern used by `Pluminate/pluminate-ide` and `Pluminate/homebrew-tap`:

| Repository | Visibility | Purpose |
| --- | --- | --- |
| `Pluminate/pluminate-ai` | **Private** | Source code, CMake build, tests, and local macOS packaging script |
| `Pluminate/pluminate-ai-releases` | **Public** | Releases-only host for versioned macOS tarballs and `.sha256` checksums (no source code) |
| `Pluminate/homebrew-tap` | **Public** | Homebrew tap hosting `Formula/pluminate-ai.rb` alongside `Casks/pluminate.rb` |

## Progress

- [x] **Step 1:** Create the public releases-only repo `Pluminate/pluminate-ai-releases` via `gh` — https://github.com/Pluminate/pluminate-ai-releases
- [ ] **Step 2:** Add a macOS build and packaging script for `pluminate-ai`, `pluminate-voice`, and `scripts/verify_ui.py`
- [ ] **Step 3:** Publish a versioned tarball and SHA-256 checksum to `Pluminate/pluminate-ai-releases`
- [ ] **Step 4:** Add `Formula/pluminate-ai.rb` to `Pluminate/homebrew-tap`
- [ ] **Step 5:** Verify `brew install pluminate/tap/pluminate-ai` and `pluminate-ai --help` end-to-end

---

## Step 1: Create `Pluminate/pluminate-ai-releases` via `gh`

Create a dedicated public repository that holds only release metadata and binary artifacts (no private source files).

1. Verify GitHub connectivity and authentication (network/DNS was unavailable during initial inspection):
   ```sh
   gh auth status
   gh repo view Pluminate/homebrew-tap --json name,defaultBranchRef,visibility
   ```
2. Create the public releases-only repo:
   ```sh
   gh repo create Pluminate/pluminate-ai-releases \
     --public \
     --description "Public release binaries for pluminate-ai"
   ```
3. Initialize `main` with a minimal `README.md` explaining that the repo hosts release binaries for `pluminate-ai` and documenting the install command:
   ```sh
   brew install pluminate/tap/pluminate-ai
   ```
   (Do not push any code from `Pluminate/pluminate-ai` to this repo.)

**Done when:** `https://github.com/Pluminate/pluminate-ai-releases` exists publicly on `main` and is ready to receive `v<version>` GitHub Releases. *(Completed: https://github.com/Pluminate/pluminate-ai-releases)*

---

## Step 2: Add macOS Build and Packaging Script

Add a repeatable packaging script in `Pluminate/pluminate-ai`, e.g. `scripts/package_macos.sh`, that builds Release binaries and creates a versioned tarball + SHA-256 checksum in `dist/`.

### Runtime layout & linkage requirements

Inspection of `CMakeLists.txt`, `harness/SpeechToText.cpp`, `harness/HarnessOrchestrator.cpp`, and `otool -L build/pluminate-ai` highlights three constraints the package must preserve:

1. **Co-located helper & script:**
   - `pluminate-ai` looks up `pluminate-voice` beside its canonical executable path (`SpeechToText::nativeHelper()`).
   - `pluminate-ai` looks up `scripts/verify_ui.py` beside `QCoreApplication::applicationDirPath()` (`HarnessOrchestrator.cpp`).
   - Therefore the tarball must keep this exact relative layout:
     ```text
     pluminate-ai-<version>-macos-<arch>/
       pluminate-ai
       pluminate-voice
       scripts/
         verify_ui.py
     ```
2. **Qt 6 dynamic linkage:**
   - `pluminate-voice` links only against macOS system frameworks (`Foundation`, `Speech`, `AVFoundation`, `AudioToolbox`, etc.).
   - `pluminate-ai` links dynamically against Homebrew `qtbase` (`QtCore.framework`, `QtNetwork.framework`) plus macOS system frameworks and `/usr/lib/libedit.3.dylib`.
   - With `depends_on "qtbase"` in the Homebrew formula, verify `otool -L` on `pluminate-ai` so it does not hardcode machine-specific build paths; use `@rpath` (or rewrite with `install_name_tool` inside the formula for the target Homebrew prefix) and re-apply ad-hoc signing (`codesign --force --sign -`) if any Mach-O load commands are modified on Apple Silicon.
3. **Release build & tests:**
   - Configure a clean Release build (`-DCMAKE_BUILD_TYPE=Release`) with Ninja and `-DCMAKE_PREFIX_PATH="$(brew --prefix qtbase)"` (falling back to `brew --prefix qt`).
   - Run `ctest --test-dir build-release --output-on-failure` (tests already set `PL_AI_SPEECH_HELPER=off`).

### Script responsibilities (`scripts/package_macos.sh`)

- Accept a version argument (e.g. `./scripts/package_macos.sh 0.1.0`, stripping any leading `v`) and detect `ARCH` via `uname -m` (`arm64` on Apple Silicon; `x86_64` on Intel).
- Build `pluminate-ai` and `pluminate-voice` in `build-release` and run tests.
- Stage `pluminate-ai`, `pluminate-voice`, and `scripts/verify_ui.py` (preserving executable bits) into a staging directory `pluminate-ai-<version>-macos-<arch>/`.
- Verify `otool -L` output and smoke-test `<stage>/pluminate-ai --help`.
- Produce:
  - `dist/pluminate-ai-<version>-macos-<arch>.tar.gz`
  - `dist/pluminate-ai-<version>-macos-<arch>.tar.gz.sha256` (via `shasum -a 256`)
- Ensure `dist/` and `build-release/` are ignored in `.gitignore`.

**Done when:** Running `./scripts/package_macos.sh <version>` passes tests and produces the versioned `.tar.gz` and `.sha256` in `dist/`.

---

## Step 3: Publish Versioned Tarball and SHA-256 to `Pluminate/pluminate-ai-releases`

Upload the packaged artifacts as a tagged GitHub Release matching `Pluminate/pluminate-ide`'s `v<version>` convention.

1. Create (or update with `--clobber`) the release on `Pluminate/pluminate-ai-releases`:
   ```sh
   VERSION="0.1.0"
   ARCH="$(uname -m)"
   TARBALL="dist/pluminate-ai-${VERSION}-macos-${ARCH}.tar.gz"
   CHECKSUM="${TARBALL}.sha256"

   gh release create "v${VERSION}" \
     "${TARBALL}" "${CHECKSUM}" \
     --repo Pluminate/pluminate-ai-releases \
     --title "v${VERSION}" \
     --notes "Initial macOS (${ARCH}) release of pluminate-ai."
   ```
2. Record the SHA-256 hash from `${CHECKSUM}` and verify the public asset URL downloads without authentication:
   ```sh
   curl -fsIL "https://github.com/Pluminate/pluminate-ai-releases/releases/download/v${VERSION}/pluminate-ai-${VERSION}-macos-${ARCH}.tar.gz"
   ```

**Done when:** Release `v<version>` is live on `Pluminate/pluminate-ai-releases` with both the `.tar.gz` and `.tar.gz.sha256` publicly downloadable.

---

## Step 4: Add `Formula/pluminate-ai.rb` to `Pluminate/homebrew-tap`

Clone or update `Pluminate/homebrew-tap` (branch `main`), add `Formula/pluminate-ai.rb`, and update the tap's `README.md`.

### Formula design (`Formula/pluminate-ai.rb`)

Use `libexec` + `bin.write_exec_script` (instead of a raw symlink) so that both `QCoreApplication::applicationDirPath()` (used to locate `scripts/verify_ui.py`) and `canonicalFilePath()` (used to locate `pluminate-voice`) resolve inside `libexec/`:

```ruby
class PluminateAi < Formula
  desc "Pluminate's AI orchestrator and multi-agent chat in your terminal"
  homepage "https://github.com/Pluminate/pluminate-ai-releases"
  version "0.1.0"

  on_macos do
    on_arm do
      url "https://github.com/Pluminate/pluminate-ai-releases/releases/download/v#{version}/pluminate-ai-#{version}-macos-arm64.tar.gz"
      sha256 "<SHA256_FROM_STEP_3>"
    end
  end

  livecheck do
    url :stable
    strategy :github_latest
  end

  depends_on :macos
  depends_on "qtbase"

  def install
    libexec.install "pluminate-ai", "pluminate-voice"
    (libexec/"scripts").install "scripts/verify_ui.py"
    bin.write_exec_script libexec/"pluminate-ai"
  end

  test do
    assert_match "Usage:", shell_output("#{bin}/pluminate-ai --help")
    assert_predicate libexec/"pluminate-voice", :executable?
    assert_predicate libexec/"scripts/verify_ui.py", :exist?
  end
end
```

### Tap documentation updates

Update `Pluminate/homebrew-tap/README.md` alongside the existing `pluminate` cask instructions to document:
- `brew install pluminate/tap/pluminate-ai`
- `brew upgrade pluminate-ai`
- `brew uninstall pluminate-ai`

(Note: confirm `Formula/pluminate-ai.rb` conforms to current tap conventions when inspecting the live `Pluminate/homebrew-tap` repo.)

**Done when:** `Formula/pluminate-ai.rb` and updated `README.md` are pushed to `Pluminate/homebrew-tap` on `main`.

---

## Step 5: Verify End-to-End Installation

Validate the full user install flow on macOS:

1. Refresh Homebrew and test the single-command install (without requiring a separate `brew tap` step if testing on a clean environment):
   ```sh
   brew update
   HOMEBREW_NO_AUTOREMOVE=1 brew install pluminate/tap/pluminate-ai
   ```
2. Verify the CLI entry point and help output:
   ```sh
   which pluminate-ai
   pluminate-ai --help
   ```
3. Verify co-located runtime assets and Homebrew formula checks:
   ```sh
   brew test pluminate/tap/pluminate-ai
   brew audit --formula pluminate/tap/pluminate-ai
   ls -la "$(brew --prefix pluminate-ai)/libexec" "$(brew --prefix pluminate-ai)/libexec/scripts"
   ```
4. Verify uninstall/reinstall cleanly removes and restores the binary without leaving broken links.

**Done when:** `brew install pluminate/tap/pluminate-ai`, `pluminate-ai --help`, and `brew test pluminate/tap/pluminate-ai` all succeed cleanly.

---

## Future Improvements (Out of Scope for Initial Release)

- **Intel macOS (`x86_64`) support:** Build an `x86_64` tarball (via CI or Intel Mac) and add an `on_intel` block to `Formula/pluminate-ai.rb`.
- **Developer ID signing & notarization:** Sign `pluminate-ai` and `pluminate-voice` with a Developer ID Application certificate and notarize so other Macs do not hit Gatekeeper warnings on downloaded binaries.
- **Automated formula bumping:** Add a release/sync script mirroring `sync-release-docs.py` in `Pluminate/pluminate` to bump `version` and `sha256` in `Pluminate/homebrew-tap/Formula/pluminate-ai.rb` automatically after publishing.
