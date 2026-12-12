[CmdletBinding()]
param([string]$EngineDirectory)

$ErrorActionPreference = 'Stop'
if (-not $EngineDirectory) {
    $music = [Environment]::GetFolderPath('MyMusic')
    if (-not $music) { throw 'Windows Music folder could not be located.' }
    $EngineDirectory = Join-Path (Join-Path $music 'BeatSampler') 'stems-engine'
}

$EngineDirectory = [IO.Path]::GetFullPath($EngineDirectory)
$enginePython = Join-Path $EngineDirectory 'Scripts\python.exe'
$versionCheck = 'import struct,sys; sys.exit(0 if (3,10) <= sys.version_info[:2] <= (3,12) and struct.calcsize(chr(80)) == 8 else 1)'
$env:PIP_DISABLE_PIP_VERSION_CHECK = '1'
$env:PIP_NO_CACHE_DIR = '1'
$env:PYTHONUTF8 = '1'

if (-not (Test-Path -LiteralPath $enginePython)) {
    if (Get-Command py.exe -ErrorAction SilentlyContinue) {
        & py.exe -3.12 -c $versionCheck
        if ($LASTEXITCODE -eq 0) {
            & py.exe -3.12 -m venv $EngineDirectory
            if ($LASTEXITCODE -ne 0) { throw 'Could not create the stem separation environment.' }
        }
    }
    if (-not (Test-Path -LiteralPath $enginePython)) {
        $python = Get-Command python.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
        if (-not $python) { throw 'Install Python 3.12 x64 from python.org and run this setup again.' }
        & $python.Source -c $versionCheck
        if ($LASTEXITCODE -ne 0) { throw 'Install Python 3.12 x64 from python.org and run this setup again.' }
        & $python.Source -m venv $EngineDirectory
        if ($LASTEXITCODE -ne 0) { throw 'Could not create the stem separation environment.' }
    }
}

& $enginePython -m pip install --retries 3 --timeout 30 --index-url https://download.pytorch.org/whl/cpu torch==2.5.1 torchaudio==2.5.1
if ($LASTEXITCODE -ne 0) { throw 'Could not install the PyTorch CPU runtime.' }
& $enginePython -m pip install --retries 3 --timeout 30 demucs==4.0.1 soundfile==0.13.1 numpy==1.26.4
if ($LASTEXITCODE -ne 0) { throw 'Could not install Demucs.' }

$modelDirectory = Join-Path $EngineDirectory 'models'
@'
import sys
import torch
from demucs.pretrained import get_model

torch.hub.set_dir(sys.argv[1])
model = get_model("htdemucs")
print("STEMS_MODEL_READY", ", ".join(model.sources))
'@ | & $enginePython - $modelDirectory
if ($LASTEXITCODE -ne 0) { throw 'Could not load the htdemucs model.' }
Write-Output 'Stem separation is ready. Open or reopen BeatSampler in FL Studio.'
