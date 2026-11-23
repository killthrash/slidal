# Platform tooling

Platform-specific build and release scripts live here. Shared app code is in `src/` and `ui/`; each platform's tooling belongs in its own subdirectory.

## Windows

The Windows workflow in `.github/workflows/windows.yml` runs the build, packaging, and release steps.

## Linux

The Linux workflow only attaches packages if you run it on a tag with `upload_to_release` enabled and the GitHub Release already exists. [Linux packages workflow](../.github/workflows/linux.yml)
