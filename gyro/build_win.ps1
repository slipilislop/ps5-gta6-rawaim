# Build ps5-gta6-gyro.elf natively on Windows.
# Needs: LLVM for Windows (winget install LLVM.LLVM) and the prebuilt ps5-payload-sdk (v0.50 release zip).
# Mirrors the SDK's Linux bin/prospero-clang wrapper for clang >= 20 (the SDK's win\prospero-clang.cmd
# predates that and breaks when LLVM lives under "C:\Program Files" because prospero-lld.exe does not quote args).
param(
    [string]$Sdk  = 'C:/_Ps5-mod/ps5-payload-sdk',
    [string]$Llvm = 'C:\Program Files\LLVM\bin'
)
$ErrorActionPreference = 'Stop'
$Sdk = $Sdk -replace '\\', '/'
$env:PATH = "$($Sdk -replace '/', '\')\win;$Llvm;$env:PATH"   # prospero-lld.exe + clang/ld.lld
$env:SCE_PROSPERO_SDK_DIR = $Sdk                              # clang >= 20 adds PS5 crt objects itself
$env:PS5_PAYLOAD_SDK = $Sdk

Push-Location $PSScriptRoot
try {
    & clang --start-no-unused-arguments -target x86_64-sie-ps5 -fvisibility-nodllstorageclass=default `
        -isysroot $Sdk -isystem "$Sdk/target/include" `
        -L "$Sdk/target/lib" -L "$Sdk/target/user/homebrew/lib" `
        -fno-stack-protector -fno-plt -femulated-tls -lc --end-no-unused-arguments `
        -Wall -Wextra -O2 -o ps5-gta6-gyro.elf ps5_gta6_gyro.c -lpthread `
        --start-no-unused-arguments --sysroot $Sdk -lkernel_web -lSceLibcInternal -lSceNet --end-no-unused-arguments
    if ($LASTEXITCODE -ne 0) { throw "clang failed with exit code $LASTEXITCODE" }
    Get-Item ps5-gta6-gyro.elf | Select-Object FullName, Length, LastWriteTime
} finally {
    Pop-Location
}
