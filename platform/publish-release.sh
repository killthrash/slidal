#!/usr/bin/env bash
set -euo pipefail

repo="repos/$GITHUB_REPOSITORY"
source_link="$GITHUB_SERVER_URL/$GITHUB_REPOSITORY/tree/$GITHUB_SHA"
readme_link="$GITHUB_SERVER_URL/$GITHUB_REPOSITORY/blob/$GITHUB_SHA/README.md#getting-started"
tag="$GITHUB_REF_NAME"
prefix="Slidal-$tag"
if [[ "$GITHUB_REF_TYPE" == branch ]]; then
  [[ "$tag" == main ]]
  tag=development
  prefix="Slidal-dev-$GITHUB_RUN_ID-$GITHUB_RUN_ATTEMPT"
fi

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
if [[ "$tag" == development ]]; then
  linux_assets=("$prefix-linux-x86_64.deb" "$prefix-linux-x86_64.AppImage" "$prefix-linux-x86_64.flatpak")
  mv -- "${debs[0]}" "${linux_assets[0]}"
  mv -- "${appimages[0]}" "${linux_assets[1]}"
  mv -- "${flatpaks[0]}" "${linux_assets[2]}"
  linux_checksums="$prefix-linux-SHA256SUMS"
fi
sha256sum "${linux_assets[@]}" > "$linux_checksums"
assets+=("${linux_assets[@]}" "$linux_checksums")

release=$(gh api --paginate "$repo/releases?per_page=100" |
  jq -sc --arg tag "$tag" '[.[][] | select(.tag_name == $tag) | {_draft: .draft, prerelease, body, assets}][0]')

{
  printf 'Windows and Linux x64 build from [%s](%s).\n\n' "${GITHUB_SHA:0:12}" "$source_link"
  printf 'Download `%s` to extract and run, or `%s` to install for your Windows account.\n\n' "${assets[0]}" "${assets[1]}"
  printf 'Linux packages are available as DEB, AppImage, and Flatpak downloads.\n\n'
  printf '[Getting started and WebView2 requirements](%s)\n\n' "$readme_link"
} > ../release-notes.md

if [[ "$tag" != development ]]; then
  if [[ "$(jq -r ._draft <<< "$release")" == false ]]; then
    echo "$tag is already published."
    exit 0
  fi
  if [[ "$release" == null ]]; then
    gh release create "$tag" --verify-tag --draft --title "$tag" --notes ''
  fi
  gh api "$repo/releases/generate-notes" -f tag_name="$tag" --jq .body >> ../release-notes.md
  gh release upload "$tag" "${assets[@]}" --clobber
  gh release edit "$tag" --draft=false --notes-file ../release-notes.md
  exit 0
fi

if [[ "$release" == null ]]; then
  gh release create "$tag" --target "$GITHUB_SHA" --draft --prerelease --title 'Development build' --notes ''
else
  if [[ $(jq -r .prerelease <<< "$release") != true ]]; then
    echo "::error::The reserved $tag release must be a prerelease."
    exit 1
  fi
  previous=$(jq -r '(.body // "") | capture("<!-- preview-run: (?<n>[0-9]+) -->") | .n' <<< "$release")
  if (( ${previous:-0} > GITHUB_RUN_NUMBER )); then
    echo 'A newer development build is already published.'
    exit 0
  fi
fi

ref=$(gh api "$repo/git/matching-refs/tags/$tag" --jq '.[] | select(.ref == "refs/tags/development") | .object.sha')
gh release upload "$tag" "${assets[@]}"
if [[ -z "$ref" ]]; then
  gh api --method POST "$repo/git/refs" -f ref="refs/tags/$tag" -f sha="$GITHUB_SHA" --silent
elif [[ "$ref" != "$GITHUB_SHA" ]]; then
  gh api --method PATCH "$repo/git/refs/tags/$tag" -f sha="$GITHUB_SHA" -F force=true --silent
fi

printf '<!-- preview-run: %s -->\n' "$GITHUB_RUN_NUMBER" >> ../release-notes.md
gh release edit "$tag" --draft=false --prerelease --latest=false --notes-file ../release-notes.md

jq -r --arg prefix "$prefix-" '
  .assets[]?.name
  | select(test("^Slidal-dev-[0-9]+-[0-9]+-(windows-x64([.]zip|-setup[.]exe)|linux-x86_64[.](deb|AppImage|flatpak)|linux-SHA256SUMS|SHA256SUMS)$"))
  | select(startswith($prefix) | not)
' <<< "$release" | while IFS= read -r old_asset; do
  gh release delete-asset "$tag" "$old_asset" --yes
done
