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
  prefix="Slidal-dev-$GITHUB_RUN_NUMBER-$GITHUB_RUN_ATTEMPT"
fi

cd dist
mv Slidal-windows-x64.zip "$prefix-windows-x64.zip"
mv Slidal-windows-x64-setup.exe "$prefix-windows-x64-setup.exe"
assets=("$prefix-windows-x64.zip" "$prefix-windows-x64-setup.exe")
sha256sum "${assets[@]}" > "$prefix-SHA256SUMS"
assets+=("$prefix-SHA256SUMS")

release=$(gh api --paginate "$repo/releases?per_page=100" |
  jq -sc --arg tag "$tag" '[.[][] | select(.tag_name == $tag) | {_draft: .draft, prerelease, body, assets}][0]')

{
  printf 'Windows x64 build from [%s](%s).\n\n' "${GITHUB_SHA:0:12}" "$source_link"
  printf 'Download `%s` to extract and run, or `%s` to install for your Windows account.\n\n' "${assets[0]}" "${assets[1]}"
  printf '[Getting started and WebView2 requirements](%s)\n\n' "$readme_link"
} > ../release-notes.md

if [[ "$tag" != development ]]; then
  case "$(jq -r ._draft <<< "$release")" in
    false) echo "$tag is already published."; exit 0 ;;
    null) gh release create "$tag" --verify-tag --draft --title "$tag" --notes '' ;;
  esac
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
  previous=$(jq -r '(.body // "") | capture("<!-- run: (?<n>[0-9]+) -->") | .n' <<< "$release")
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

printf '<!-- run: %s -->\n' "$GITHUB_RUN_NUMBER" >> ../release-notes.md
gh release edit "$tag" --draft=false --prerelease --latest=false --notes-file ../release-notes.md

jq -r --arg prefix "$prefix-" '
  .assets[]?.name
  | select(test("^Slidal-dev-[0-9]+-[0-9]+-(windows-x64(\\.zip|-setup\\.exe)|SHA256SUMS)$"))
  | select(startswith($prefix) | not)
' <<< "$release" | while IFS= read -r old_asset; do
  gh release delete-asset "$tag" "$old_asset" --yes
done
