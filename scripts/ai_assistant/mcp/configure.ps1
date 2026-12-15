# Run from the project directory for Claude Code's local (per-project) scope.
[CmdletBinding(SupportsShouldProcess)]
param(
    [Parameter(Mandatory)][ValidateSet('Codex','Claude')][string]$Client,
    [string]$NodePath = 'node',
    [string]$BridgePath,
    [switch]$Launch,
    [switch]$PermissionsOnly,
    [ValidatePattern('\A[a-zA-Z0-9_-]+\z')][string]$Name = 'snapmaker-orca'
)
$ErrorActionPreference = 'Stop'
if ($env:OS -ne 'Windows_NT') { throw 'The Snapmaker Orca MCP bridge requires Windows.' }
# Keep these fragments in sync with AIMcpClientPolicy.hpp. Use the catalog
# actually served by the selected transport, including custom server names.
$folder = if ($BridgePath) { Split-Path -Parent (Get-Item -LiteralPath $BridgePath -ErrorAction Stop).FullName } else { $PSScriptRoot }
$catalog = Join-Path $folder 'tools.json'
if (!(Test-Path -LiteralPath $catalog -PathType Leaf)) { throw 'Keep tools.json beside the selected MCP server.' }
$tools = Get-Content -LiteralPath $catalog -Raw -Encoding UTF8 | ConvertFrom-Json
if (!$tools) { throw 'The MCP catalog is empty.' }
[string[]]$prompts = @(
    foreach ($tool in $tools) {
        if ($tool.name -cnotmatch '\A[a-zA-Z0-9_-]+\z') { throw 'Invalid MCP tool name.' }
        if ($tool._meta.'com.snapmaker/riskLevel' -cnotin @('low', 'medium')) { $tool.name }
    }
)
[Array]::Sort($prompts, [StringComparer]::Ordinal)
$rules = if ($Client -eq 'Codex') {
    'default_tools_approval_mode = "writes"'
    foreach ($tool in $prompts) { 'tools.' + $tool + '.approval_mode = "prompt"' }
} else {
    $ask = @(foreach ($tool in $prompts) { 'mcp__' + $Name + '__' + $tool })
    @{permissions=@{ask=$ask}} | ConvertTo-Json -Depth 4
}
if ($PermissionsOnly) { $rules; return }

if ($BridgePath) {
    $exe = (Get-Item -LiteralPath $BridgePath -ErrorAction Stop).FullName
    $transport = @($exe, '--stdio')
    if ($Launch) { $transport += '--launch' }
} else {
    if ($Launch) { throw 'Automatic startup requires -BridgePath.' }
    $node = (Get-Command -Name $NodePath -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
    $server = Join-Path $PSScriptRoot 'server.cjs'
    if (!(Test-Path -LiteralPath $server -PathType Leaf)) {
        throw 'Keep server.cjs and tools.json next to this setup script.'
    }
    $version = & $node -p 'process.versions.node'
    if ($LASTEXITCODE -ne 0 -or [version]$version -lt [version]'20.0.0') { throw 'Install Node.js 20 or later.' }
    $transport = @($node, $server)
}
$cli = $Client.ToLowerInvariant()
$null = Get-Command -Name $cli -ErrorAction Stop
$arguments = if ($Client -eq 'Codex') {
    @('mcp','add',$Name,'--') + $transport
} else {
    @('mcp','add','--transport','stdio','--scope','local',$Name,'--') + $transport
}
if (!$PSCmdlet.ShouldProcess($cli, "Register MCP server $Name using $($transport -join ' ')")) { return }
# Codex can update existing registrations. Claude Code checks for duplicates on add.
if ($Client -eq 'Codex') {
    $existing = & $cli mcp list --json
    if ($LASTEXITCODE -ne 0) { throw 'Cannot inspect Codex MCP servers. No changes made.' }
    if ($existing | ConvertFrom-Json | Where-Object { $_.name -eq $Name }) {
        throw "An MCP entry named $Name already exists in Codex. Check its configuration first."
    }
}
& $cli @arguments
if ($LASTEXITCODE -ne 0) { throw "$cli could not register the MCP server." }
Write-Output 'In Snapmaker Orca, open Assistant, click the Assistant settings gear and select Enable MCP before the first tool call.'
if ($Client -eq 'Codex') {
    Write-Output "Review and merge the following recommended keys inside [mcp_servers.$Name] in the Codex config.toml."
} else {
    Write-Output 'Review and merge these recommended rules into permissions.ask in .claude/settings.local.json for this project.'
}
Write-Output 'Keep existing restrictions. Auto mode may review requests without asking you.'
$rules
