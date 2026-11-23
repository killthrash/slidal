# Platform tooling

Platform-specific build and release scripts live here. Shared app code is in `src/` and `ui/`; each platform's tooling belongs in its own subdirectory.

## Windows

The Windows workflow in `.github/workflows/windows.yml` runs the build, packaging, and release steps.

## Linux

The Linux workflow builds DEB, AppImage, and Flatpak packages on pull requests targeting `main`, pushes to `main`, and version tag pushes.
