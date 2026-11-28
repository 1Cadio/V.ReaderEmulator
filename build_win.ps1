# Build VReaderEmu.exe natively on Windows with LLVM (clang + lld-link + llvm-dlltool).
# Install LLVM once with:  winget install LLVM.LLVM
# Then run:  powershell -ExecutionPolicy Bypass -File build_win.ps1
# Output: build\VReaderEmu.exe (put it next to the firmware folder to run it)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot

$llvm = Join-Path $env:ProgramFiles 'LLVM\bin'
foreach ($tool in 'clang.exe', 'lld-link.exe', 'llvm-dlltool.exe') {
    if (-not (Test-Path (Join-Path $llvm $tool))) {
        throw "$tool not found in $llvm. Install LLVM first:  winget install LLVM.LLVM"
    }
}

New-Item -ItemType Directory -Force build\obj, build\lib | Out-Null

# Import libraries generated from winlib\*.def (no Windows SDK needed)
foreach ($def in Get-ChildItem winlib\*.def) {
    & "$llvm\llvm-dlltool.exe" -m i386:x86-64 -d $def.FullName -l "build\lib\$($def.BaseName).lib"
    if ($LASTEXITCODE) { throw "llvm-dlltool failed on $($def.Name)" }
}

$cflags = @('--target=x86_64-pc-windows-msvc', '-O2', '-nostdinc', '-ffreestanding', '-fno-builtin-printf',
            '-mno-stack-arg-probe', '-fno-stack-protector', '-Wall', '-Wno-unused-function',
            '-Wno-builtin-requires-header', '-Wno-incompatible-library-redeclaration', '-D_WIN32')
foreach ($f in 'jmp', 'cart', 'arm', 'soc', 'fmi', 'apu', 'fatfs', 'install', 'machine', 'util', 'wfile', 'plat_win') {
    Write-Host "compiling src\$f.c"
    & "$llvm\clang.exe" @cflags -c "src\$f.c" -o "build\obj\$f.obj"
    if ($LASTEXITCODE) { throw "compile failed: src\$f.c" }
}

$objs = (Get-ChildItem build\obj\*.obj).FullName
$libs = (Get-ChildItem build\lib\*.lib).FullName
& "$llvm\lld-link.exe" /nologo /subsystem:windows /entry:WinMainCRTStartup /nodefaultlib /out:build\VReaderEmu.exe @objs @libs
if ($LASTEXITCODE) { throw 'link failed' }
Write-Host 'built build\VReaderEmu.exe'
