#!/usr/bin/env bash
set -euo pipefail

repo="repos/$GITHUB_REPOSITORY"
source_link="$GITHUB_SERVER_URL/$GITHUB_REPOSITORY/tree/$GITHUB_SHA"
readme_link="$GITHUB_SERVER_URL/$GITHUB_REPOSITORY/blob/$GITHUB_SHA/README.md#getting-started"
tag="$GITHUB_REF_NAME"
create_flags=(--verify-tag)
release_flags=(--prerelease=false)
if [[ "$GITHUB_REF_TYPE" == branch ]]; then
  [[ "$tag" == main ]]
  tag="nightly-${GITHUB_SHA:0:7}"
  create_flags=(--target "$GITHUB_SHA")
fi
if [[ "$tag" == *-* ]]; then
  release_flags=(--prerelease --latest=false)
fi
prefix="Slidal-$tag"

cd dist
mv Slidal-windows-x64.zip "$prefix-windows-x64.zip"
mv Slidal-windows-x64-setup.exe "$prefix-windows-x64-setup.exe"
assets=("$prefix-windows-x64.zip" "$prefix-windows-x64-setup.exe")
sha256sum "${assets[@]}" > "$prefix-SHA256SUMS"
assets+=("$prefix-SHA256SUMS")

shopt -s nullglob
debs=(*.deb)
appimages=(*.AppImage)
flatpaks=(*.flatpak)
if [[ ${#debs[@]} != 1 || ${#appimages[@]} != 1 || ${#flatpaks[@]} != 1 ]]; then
  echo '::error::Expected one DEB, one AppImage, and one Flatpak.'
  exit 1
fi
linux_assets=("${debs[0]}" "${appimages[0]}" "${flatpaks[0]}")
linux_checksums=Slidal-linux-SHA256SUMS
if [[ "$GITHUB_REF_TYPE" == branch ]]; then
  linux_assets=("$prefix-linux-x86_64.deb" "$prefix-linux-x86_64.AppImage" "$prefix-linux-x86_64.flatpak")
  mv -- "${debs[0]}" "${linux_assets[0]}"
  mv -- "${appimages[0]}" "${linux_assets[1]}"
  mv -- "${flatpaks[0]}" "${linux_assets[2]}"
  linux_checksums="$prefix-linux-SHA256SUMS"
fi
sha256sum "${linux_assets[@]}" > "$linux_checksums"
assets+=("${linux_assets[@]}" "$linux_checksums")

release=$(gh api --paginate "$repo/releases?per_page=100" |
  jq -sc --arg tag "$tag" '[.[][] | select(.tag_name == $tag) | .draft][0]')

{
  printf 'Windows and Linux x64 build from [%s](%s).\n\n' "${GITHUB_SHA:0:12}" "$source_link"
  printf 'Download `%s` to extract and run, or `%s` to install for your Windows account.\n\n' "${assets[0]}" "${assets[1]}"
  printf 'Linux packages are available as DEB, AppImage, and Flatpak downloads.\n\n'
  printf '[Getting started and WebView2 requirements](%s)\n\n' "$readme_link"
} > ../release-notes.md

if [[ "$release" == false ]]; then
  echo "$tag is already published."
else
  if [[ "$release" == null ]]; then
    gh release create "$tag" "${create_flags[@]}" --draft --title "$tag" --notes '' "${release_flags[@]}"
  fi
  if [[ "$GITHUB_REF_TYPE" == tag ]]; then
    gh api "$repo/releases/generate-notes" -f tag_name="$tag" --jq .body >> ../release-notes.md
  fi
  gh release upload "$tag" "${assets[@]}" --clobber
  gh release edit "$tag" --draft=false --notes-file ../release-notes.md "${release_flags[@]}"
fi

if [[ "$GITHUB_REF_TYPE" == branch ]]; then
  gh api --paginate "$repo/releases?per_page=100" |
    jq -rs '
      [.[][] | select(.draft == false and .prerelease == true and
        (.tag_name | test("^nightly-[0-9a-f]{7}$")))]
      | sort_by(.published_at, .id) | reverse | .[3:][].tag_name
    ' | while IFS= read -r old_tag; do
      gh release delete "$old_tag" --cleanup-tag --yes
    done
fi
