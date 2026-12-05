# Registra a camada PORTHEON Arc fix para o seu usuario (nao precisa de administrador).
$k = 'HKCU:\SOFTWARE\Khronos\Vulkan\ImplicitLayers'
if (-not (Test-Path $k)) { New-Item -Path $k -Force | Out-Null }
New-ItemProperty -Path $k -Name (Join-Path $PSScriptRoot 'portheon_arcfix.json') -PropertyType DWord -Value 0 -Force | Out-Null
Write-Host 'PORTHEON Arc fix instalado.'
