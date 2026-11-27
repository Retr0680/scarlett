#!/usr/bin/env fish
set -l out_file $argv[1]
set -l prompt $argv[2]
set -l ref_file $argv[3]

set -l ref_content ""
if test -n "$ref_file" -a -f "$ref_file"
    set ref_content (cat "$ref_file" | string collect)
end

set -l full_prompt "Task: $prompt

Reference file ($ref_file):
$ref_content

Output ONLY the raw file contents for $out_file. Do NOT include markdown code fences (\`\`\`) or any conversational text."

set -l payload (jq -n \
  --arg model "scarlett-dev:latest" \
  --arg prompt "$full_prompt" \
  '{model: $model, prompt:$prompt, stream: false, options: {num_ctx: 16384, temperature: 0.1}}')

set -l tmp_out (mktemp)
curl -s http://localhost:11434/api/generate -d "$payload" \
  | jq -r '.response' \
  | sed -E '/^```/d' > "$tmp_out"

set -l line_count (wc -l < "$tmp_out")
if test "$line_count" -lt 5
echo "Error: Model returned too few lines ($line_count). Leaving $out_file untouched."
cat "$tmp_out"
rm -f "$tmp_out"
exit 1
end

mkdir -p (dirname "$out_file")
mv "$tmp_out" "$out_file"
echo "Wrote $out_file ($line_count lines)"
