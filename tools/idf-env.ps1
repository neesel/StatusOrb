# Loads the ESP-IDF environment into the current PowerShell session.
# Usage:  . .\tools\idf-env.ps1   (then: cd firmware; idf.py build flash monitor)
param(
    [string]$IdfPath = "$env:USERPROFILE\esp\v5.4\esp-idf",
    [string]$ToolsPath = "D:\NowPlaying\ESP",
    [string]$PythonEnv = "D:\NowPlaying\ESP\python_env\idf5.4_py3.11_env"
)
$env:IDF_TOOLS_PATH = $ToolsPath
$env:IDF_PYTHON_ENV_PATH = $PythonEnv
$script = & "$PythonEnv\Scripts\python.exe" "$IdfPath\tools\activate.py" --export | Select-Object -Last 1
. $script
