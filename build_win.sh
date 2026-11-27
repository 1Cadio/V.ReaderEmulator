#!/bin/sh
# Cross-compile VReaderEmu.exe (x86-64 Windows) with clang + lld-link. No Windows SDK needed:
# import libraries are generated from winlib/*.def with llvm-dlltool.
set -e
cd "$(dirname "$0")"
mkdir -p build/obj build/lib
for d in winlib/*.def; do
  llvm-dlltool -m i386:x86-64 -d "$d" -l "build/lib/$(basename "$d" .def).lib"
done
CFLAGS="--target=x86_64-pc-windows-msvc -O2 -nostdinc -ffreestanding -fno-builtin-printf -mno-stack-arg-probe -fno-stack-protector -Wall -Wno-unused-function -Wno-builtin-requires-header -Wno-incompatible-library-redeclaration -D_WIN32"
for f in jmp cart arm soc fmi apu fatfs install machine util wfile plat_win; do
  clang $CFLAGS -c src/$f.c -o build/obj/$f.obj
done
lld-link /nologo /subsystem:windows /entry:WinMainCRTStartup /nodefaultlib /out:build/VReaderEmu.exe build/obj/*.obj build/lib/*.lib
echo "built build/VReaderEmu.exe"
