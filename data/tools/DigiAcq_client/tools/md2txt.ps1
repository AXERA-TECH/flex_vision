<#
  Render a Markdown file as plain text.

  Why: the customer's operator opens the deployment notes in Notepad, where
  "#", "**" and ``` show up literally and the document looks unfinished.  This
  keeps DEPLOY.md as the single source and derives a readable .txt from it at
  packaging time, so the two can never drift apart.

  Conversion rules (deliberately minimal - this is not a Markdown engine):
    - fenced code blocks   : dropped delimiters, contents indented by 4 spaces
    - ATX headings         : "## Title" -> "Title" on its own line
    - emphasis / code span : "**x**", "`x`" -> "x"
    - links                : "[text](url)" -> "text (url)"
    - table separator rows : dropped ("|---|---|")
    - everything else      : kept verbatim

  Usage:  powershell -NoProfile -ExecutionPolicy Bypass -File md2txt.ps1 <in.md> <out.txt>
#>
param(
    [Parameter(Mandatory = $true)][string]$InPath,
    [Parameter(Mandatory = $true)][string]$OutPath
)

$ErrorActionPreference = 'Stop'

if (-not (Test-Path -LiteralPath $InPath)) {
    Write-Error "input not found: $InPath"
    exit 1
}

$lines = Get-Content -LiteralPath $InPath -Encoding UTF8
$out = New-Object System.Collections.Generic.List[string]
$inFence = $false

foreach ($line in $lines) {
    # Fenced code block: keep the code, drop the ``` delimiters.
    if ($line -match '^\s*```') {
        $inFence = -not $inFence
        if (-not $inFence) { $out.Add('') }
        continue
    }
    if ($inFence) {
        # Indent so code is still visually distinct from prose.
        $out.Add('    ' + $line)
        continue
    }

    # Table separator row: |---|---|
    if ($line -match '^\s*\|?[\s:|-]*-{2,}[\s:|-]*\|?\s*$') {
        continue
    }

    $text = $line

    # Headings -> plain line, with a rule under top-level ones.
    if ($text -match '^(#{1,6})\s+(.*)$') {
        $level = $Matches[1].Length
        $title = $Matches[2].Trim()
        if ($level -eq 1) {
            $out.Add('=' * 60)
            $out.Add($title)
            $out.Add('=' * 60)
        } else {
            $out.Add('')
            $out.Add($title)
            if ($level -eq 2) { $out.Add('-' * 60) }
        }
        continue
    }

    # Horizontal rule.
    if ($text -match '^\s*(---+|\*\*\*+)\s*$') {
        $out.Add('-' * 60)
        continue
    }

    # Links, then emphasis and inline code.
    $text = [regex]::Replace($text, '\[([^\]]+)\]\(([^)]+)\)', '$1 ($2)')
    $text = $text -replace '\*\*([^*]+)\*\*', '$1'
    $text = $text -replace '__([^_]+)__', '$1'
    $text = $text -replace '`([^`]+)`', '$1'
    $text = $text -replace '^\s*>\s?', '    '

    $out.Add($text)
}

# Collapse runs of 3+ blank lines down to one.
$final = New-Object System.Collections.Generic.List[string]
$blank = 0
foreach ($line in $out) {
    if ($line -eq '') {
        $blank++
        if ($blank -gt 1) { continue }
    } else {
        $blank = 0
    }
    $final.Add($line)
}

# -Encoding UTF8 in PowerShell 5.1 writes a BOM, which Notepad needs to detect
# UTF-8 on older builds.  Windows PowerShell only; PS7 defaults to UTF-8 anyway.
$final | Set-Content -LiteralPath $OutPath -Encoding UTF8

Write-Host ("  rendered {0} -> {1} ({2} lines)" -f (Split-Path -Leaf $InPath),
            (Split-Path -Leaf $OutPath), $final.Count)
