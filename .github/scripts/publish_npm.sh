#!/usr/bin/env bash
# Run the existing trusted publisher for this client release and wait for it.
set -euo pipefail

component=${1:?Expected cli or mcp}
[[ "$component" == cli || "$component" == mcp ]] || exit 1
tag="${component}-v${NPM_VERSION:?}"
actions="repos/${GITHUB_REPOSITORY:?}/actions"
workflow="$actions/workflows/release-$component.yml"
workflow_path=".github/workflows/release-$component.yml"

# Only retry reads. A lost response to a dispatch or rerun may still mean
# GitHub accepted it, so never repeat those requests automatically.
read_github() {
  local delay output
  for delay in 2 5 10 20 30; do
    if output=$(gh "$@"); then
      printf '%s\n' "$output"
      return
    fi
    sleep "$delay"
  done
  gh "$@"
}

# A preview can use the same tag and commit. The prepare job records its mode
# before building, independently of the human-readable run title.
previous_runs=$(read_github api --method GET "$workflow/runs" -f branch="$tag" \
  -f head_sha="$GITHUB_SHA" -f per_page=100 --paginate --slurp |
  jq -c --arg sha "$GITHUB_SHA" --arg tag "$tag" --arg path "$workflow_path" '
    .[].workflow_runs[] | select(.head_sha == $sha and .head_branch == $tag and .path == $path
      and (.event == "workflow_dispatch" or .event == "push"))')

run_id=
attempt=1
while IFS= read -r previous; do
  [[ -n "$previous" ]] || continue
  id=$(jq -er '.id' <<< "$previous")
  while true; do
    mode=$(read_github api "$actions/runs/$id/artifacts?per_page=100" |
      jq -r 'first(.artifacts[].name | select(. == "release-plan-publish" or . == "release-plan-preview")) // empty')
    if [[ -n "$mode" ]]; then break; fi
    # Do not start a second release while the first one is still preparing.
    if jq -e '.status == "completed"' <<< "$previous" >/dev/null; then
      # A failed automatic dispatch can have stopped before uploading its plan.
      if jq -e '.conclusion != "success" and (.event == "push" or .actor.login == "github-actions[bot]")' <<< "$previous" >/dev/null; then
        break
      fi
      echo "::error::Cannot determine the release mode of $tag run $id. Check the prepare job and artifacts."
      exit 1
    fi
    sleep 5
    previous=$(read_github api "$actions/runs/$id")
  done
  [[ "$mode" != release-plan-preview ]] || continue
  run_id=$id
  attempt=$(jq -er '.run_attempt' <<< "$previous")
  if jq -e '.status == "completed" and .conclusion != "success"' <<< "$previous" >/dev/null; then
    attempt=$((attempt + 1))
    gh api --method POST "$actions/runs/$run_id/rerun-failed-jobs"
  fi
  break
done <<< "$previous_runs"

if [[ -z "$run_id" ]]; then
  run_id=$(gh api --method POST "$workflow/dispatches" -H 'X-GitHub-Api-Version: 2026-03-10' \
    -f ref="$tag" -f 'inputs[dry_run]=false' | jq -er '.workflow_run_id')
fi

url="$GITHUB_SERVER_URL/$GITHUB_REPOSITORY/actions/runs/$run_id"
echo "Waiting for $tag at $url"
echo "[$tag]($url)" >> "$GITHUB_STEP_SUMMARY"
while true; do
  run=$(read_github api "$actions/runs/$run_id")
  # A newly queued run may not have all its metadata yet. A rerun can briefly
  # return the previous attempt's completion status.
  if jq -e '.status != "completed" and ([.head_sha, .head_branch, .path, .event] | any(. == null or . == ""))' <<< "$run" >/dev/null; then
    sleep 5
    continue
  fi
  if ! jq -e --argjson id "$run_id" --arg sha "$GITHUB_SHA" --arg tag "$tag" --arg path "$workflow_path" \
      '.id == $id and .head_sha == $sha and .head_branch == $tag and .path == $path
       and (.event == "workflow_dispatch" or .event == "push")' <<< "$run" >/dev/null; then
    echo "::error::Expected $workflow_path for $tag at $GITHUB_SHA, got $(jq -c '{id,path,head_sha,head_branch,event}' <<< "$run")"
    exit 1
  fi
  if jq -e --argjson attempt "$attempt" \
      '.run_attempt >= $attempt and .status == "completed"' <<< "$run" >/dev/null; then
    conclusion=$(jq -r '.conclusion' <<< "$run")
    if [[ "$conclusion" != success ]]; then
      echo "::error::$tag finished with $conclusion at $url"
      exit 1
    fi
    attempt=$(jq -er '.run_attempt' <<< "$run")
    break
  fi
  sleep 20
done

# The publish job uploads one result per successful, non-preview attempt.
result_dir=$(mktemp -d)
trap 'rm -rf "$result_dir"' EXIT
read_github run download "$run_id" --repo "$GITHUB_REPOSITORY" \
  --name "release-result-$attempt" --dir "$result_dir"
node .github/scripts/verify_npm.cjs "$component" "$run_id" "$attempt" "$result_dir/release-result.json"
echo "$tag published and verified"
