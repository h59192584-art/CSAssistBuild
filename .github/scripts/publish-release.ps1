param([Parameter(Mandatory)][string]$Tag, [Parameter(Mandatory)][string]$Directory)

$ErrorActionPreference = 'Stop'
$repo = $env:GITHUB_REPOSITORY
$sha = $env:GITHUB_SHA
$prefix = "CSAssist-V" + $Tag.TrimStart('v')
$names = @("$prefix-Complete-Build.zip", "$prefix-Source.zip", "$prefix-SHA256.txt")
$paths = @($names | ForEach-Object { (Get-Item -LiteralPath (Join-Path $Directory $_)).FullName })

function Get-GitHubJson([string]$endpoint) {
    $json = gh api $endpoint
    if ($LASTEXITCODE -ne 0) { throw "Cannot read $endpoint" }
    $json | ConvertFrom-Json
}
function Assert-PublishedTag {
    $commit = Get-GitHubJson "repos/$repo/commits/$Tag"
    if ($commit.sha -ne $sha) { throw "Release tag $Tag points to a different commit" }
}

# Recover an interrupted draft only for this exact commit. Never modify an existing public release.
$releases = @(Get-GitHubJson "repos/$repo/releases?per_page=100")
$release = $releases | Where-Object tag_name -ceq $Tag | Select-Object -First 1
$refs = @(Get-GitHubJson "repos/$repo/git/matching-refs/tags/$Tag")
if ($refs | Where-Object ref -ceq "refs/tags/$Tag") { Assert-PublishedTag }
if ($release -and !$release.draft) {
    Assert-PublishedTag
    foreach ($name in $names) {
        if (!($release.assets | Where-Object { $_.name -ceq $name -and $_.state -eq 'uploaded' -and $_.size -gt 0 })) {
            throw "Published release is missing $name"
        }
    }
    Write-Host "Release $Tag already exists at the requested commit."
    exit 0
}
if ($release -and $release.target_commitish -ne $sha) { throw "Existing draft has a different target" }
if (!$release) {
    $notes = "Windows 11 x64. Extract the Complete-Build ZIP and launch CSAssist.exe. Select your ONNX model. The source ZIP includes the build workflow, V3 algorithm and replay tests. See V2.1.2-Guide.md for the comparison data."
    gh release create $Tag --repo $repo --target $sha --draft --title "CSAssist V2.1.2" --notes $notes
    if ($LASTEXITCODE -ne 0) { throw "Draft release creation failed" }
}
gh release upload $Tag @paths --repo $repo --clobber
if ($LASTEXITCODE -ne 0) { throw "Draft asset upload failed" }

$releases = @(Get-GitHubJson "repos/$repo/releases?per_page=100")
$draft = $releases | Where-Object { $_.tag_name -ceq $Tag -and $_.draft -and $_.target_commitish -eq $sha } | Select-Object -First 1
if (!$draft) { throw "Draft release for $sha not found" }
$verifyDir = Join-Path $env:RUNNER_TEMP ([guid]::NewGuid().ToString())
foreach ($path in $paths) {
    $file = Get-Item -LiteralPath $path
    $asset = $draft.assets | Where-Object name -ceq $file.Name | Select-Object -First 1
    if (!$asset -or $asset.state -ne 'uploaded' -or $asset.size -ne $file.Length) { throw "Incomplete upload: $($file.Name)" }
    $expected = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($asset.digest) {
        if ($asset.digest -ne "sha256:$expected") { throw "Asset digest mismatch: $($file.Name)" }
    } else {
        New-Item -ItemType Directory -Force $verifyDir | Out-Null
        gh release download $Tag --repo $repo --pattern $file.Name --dir $verifyDir
        if ($LASTEXITCODE -ne 0 -or (Get-FileHash (Join-Path $verifyDir $file.Name)).Hash -ne $expected) {
            throw "Downloaded asset mismatch: $($file.Name)"
        }
    }
    Write-Host "$($file.Name) $($file.Length) bytes SHA256 $expected"
}
gh api --method PATCH "repos/$repo/releases/$($draft.id)" -F draft=false -f make_latest=true --silent
if ($LASTEXITCODE -ne 0) { throw "Publication failed" }
Assert-PublishedTag
