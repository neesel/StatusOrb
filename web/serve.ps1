$ErrorActionPreference = 'Stop'
$url = 'http://127.0.0.1:8000/officecoin.html'
Write-Host "Open $url"
if (Get-Command python -ErrorAction SilentlyContinue) {
    & python -m http.server 8000 --bind 127.0.0.1 --directory $PSScriptRoot
} elseif (Get-Command npx -ErrorAction SilentlyContinue) {
    & npx --yes http-server $PSScriptRoot -a 127.0.0.1 -p 8000 -c-1
} else {
    throw 'Install Python or Node.js (npx) to serve this page.'
}
