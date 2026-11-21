# Platform tooling

Platform-specific build and release scripts live here. Shared app code is in `src/` and `ui/`; each platform's tooling belongs in its own subdirectory.

## Windows

- `windows/build.bat` configures and builds the app.
- `windows/package-windows.ps1` creates the portable ZIP and installer.
- `windows/test-windows-package.ps1` smoke-tests both packages.
- `windows/publish-windows.sh` publishes a GitHub release.
- `windows/windows-installer.iss` defines the installer.

The Windows workflow in `.github/workflows/windows.yml` runs the build, packaging, smoke test, and release steps. Linux tooling can go in a `linux/` directory when Linux support is added.
