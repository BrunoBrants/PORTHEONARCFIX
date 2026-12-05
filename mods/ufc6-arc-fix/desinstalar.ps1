# Remove a camada PORTHEON Arc fix.
Remove-ItemProperty -Path 'HKCU:\SOFTWARE\Khronos\Vulkan\ImplicitLayers' -Name (Join-Path $PSScriptRoot 'portheon_arcfix.json') -ErrorAction SilentlyContinue
Write-Host 'PORTHEON Arc fix removido.'
