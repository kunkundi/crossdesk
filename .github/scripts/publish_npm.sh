#!/usr/bin/env bash
# Run the existing trusted publisher for this client release and wait for it.
set -euo pipefail

component=${1:?Expected cli or mcp}
[[ "$component" == cli || "$component" == mcp ]] || exit 1
tag="${component}-v${NPM_VERSION:?}"
title="Publish $tag on npm"
actions="repos/${GITHUB_REPOSITORY:?}/actions"
workflow="$actions/workflows/release-$component.yml"

# Reuse the original artifacts on retries. In particular, do not rebuild an
# already published CLI when the client workflow is retried after MCP failed.
# The release workflows give dry runs a distinct "Preview" run-name.
previous=$(gh api --method GET "$workflow/runs" -f branch="$tag" -f head_sha="$GITHUB_SHA" -f per_page=100 |
  jq -c --arg title "$title" 'first(.workflow_runs[] | select(.display_title == $title)) // empty')
attempt=1
if [[ -n "$previous" ]]; then
  run_id=$(jq -er '.id' <<< "$previous")
  if jq -e '.status == "completed" and .conclusion != "success"' <<< "$previous" >/dev/null; then
    attempt=$(jq -er '.run_attempt + 1' <<< "$previous")
    gh api --method POST "$actions/runs/$run_id/rerun-failed-jobs"
  fi
else
  # This API version returns the exact run ID, even with concurrent releases.
  run_id=$(gh api --method POST "$workflow/dispatches" -H 'X-GitHub-Api-Version: 2026-03-10' \
    -f ref="$tag" -f 'inputs[dry_run]=false' | jq -er '.workflow_run_id')
fi

url="$GITHUB_SERVER_URL/$GITHUB_REPOSITORY/actions/runs/$run_id"
echo "Waiting for $tag at $url"
echo "[$tag]($url)" >> "$GITHUB_STEP_SUMMARY"
while true; do
  # A newly dispatched run can take a moment to become readable. Retry
  # status reads only, never the dispatch itself.
  if ! run=$(gh api "$actions/runs/$run_id"); then
    sleep 5
    run=$(gh api "$actions/runs/$run_id")
  fi
  if ! jq -e --arg sha "$GITHUB_SHA" --arg tag "$tag" --arg title "$title" \
      '.head_sha == $sha and .head_branch == $tag and .display_title == $title' <<< "$run" >/dev/null; then
    echo "::error::Expected a real publish of $tag at $GITHUB_SHA, got $url"
    exit 1
  fi
  # A rerun can briefly return the previous attempt's completion status.
  if jq -e --argjson attempt "$attempt" \
      '.run_attempt >= $attempt and .status == "completed"' <<< "$run" >/dev/null; then
    conclusion=$(jq -r '.conclusion' <<< "$run")
    if [[ "$conclusion" != success ]]; then
      echo "::error::$tag finished with $conclusion at $url"
      exit 1
    fi
    echo "$tag published and verified"
    break
  fi
  sleep 20
done
