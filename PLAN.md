# Homebrew distribution (private)

`Pluminate/homebrew-private` (private tap) holds `Formula/pluminate-ai.rb`, which builds
`Pluminate/pluminate-ai` (private) from a tag over the user's GitHub credentials. There are no
release binaries and no public repository. Install steps are in `README.md`.

## Releasing

1. Tag the commit: `git tag -a vX.Y.Z -m "pluminate-ai X.Y.Z" && git push origin vX.Y.Z`.
2. In `Pluminate/homebrew-private`, set `tag` and `revision` in `Formula/pluminate-ai.rb`, then push.

## Open

- `v0.1.0` (`e10d4e1`) was tagged with `harness_composer` and `harness` failing in ctest.
- Installation on a second Mac has not been tried.
