[CmdletBinding()]
param(
    [Alias("D")][switch]$NoDeps,
    [Alias("s")][switch]$CompileShaders,
    [Alias("E")][switch]$RebuildEngine,
    [switch]$Release,
    [switch]$EnableSlangApi,
    [switch]$EnableTracy
)

$ErrorActionPreference = "Stop"

if (-not $env:VULKAN_SDK) {
    throw "VULKAN_SDK environment variable is not set. Please install the LunarG Vulkan SDK."
}

$Config   = if ($Release) { "Release" } else { "Debug" }
$CC       = "cl"

$BuildPath  = [System.IO.Path]::GetFullPath((Join-Path (Get-Location) "build"))
$Src        = (Resolve-Path "./src/").Path
$EnginePath = (Resolve-Path "./v2d/").Path
$Assets     = (Resolve-Path "./assets/").Path
$ExtPath    = (Resolve-Path "./external/").Path

$ExeName         = "paint.exe"
$BoxesEntryPoint = Join-Path $Src "main.c"

$BacePath   = Join-Path $ExtPath "bace/"
$CimguiPath = Join-Path $ExtPath "cimgui/"
$LogcPath   = Join-Path $ExtPath "log.c/src/"
$StbPath    = Join-Path $ExtPath "stb/"
$KbPath     = Join-Path $ExtPath "kb/"
$TracyPath  = Join-Path $ExtPath "tracy/"
$VkSdk      = $env:VULKAN_SDK

$EngineLib      = "engine.lib"
$BaceObj        = "bace.obj"
$VmaImplObj     = "vma_impl.obj"
$ImGuiSdlObj    = "imgui_impl_sdl3.obj"
$ImGuiVkObj     = "imgui_impl_vulkan.obj"
$FontHelpersObj = "font_helpers.obj"
$StbVorbisObj   = "stb_vorbis.obj"
$TracyImplObj   = "tracy_impl.obj"

$OptFlags = if ($Release) { @("/O2", "/DNDEBUG") } else { @("/Od") }
$SlangApiFlag = if ($EnableSlangApi) { @("/DV2D_ENABLE_SLANG_API=1") } else { @() }
$TracyFlags = if ($EnableTracy) { @("/DTRACY_ENABLE") } else { @() }

$ImGuiDefines = @(
    "/DCIMGUI_USE_SDL3"
    "/DCIMGUI_USE_VULKAN"
    "/DIMGUI_IMPL_VULKAN_NO_PROTOTYPES",
    "/DIMGUI_DISABLE_OBSOLETE_FUNCTIONS=1"
    "/DLOG_USE_COLOR"
)

$IncludeFlags = @(
    "/I$Src"
    "/I$EnginePath\include"
    "/I$BacePath\include"
    "/I$StbPath"
    "/I$KbPath"
    "/I$CimguiPath"
    "/I$CimguiPath\imgui"
    "/I$CimguiPath\imgui\backends"
    "/I$LogcPath"
    "/I$TracyPath\public"
    "/I$VkSdk\Include"
)

$CompFlags = $IncludeFlags + $ImGuiDefines + $TracyFlags + @(
    "/W4", "/WX", "/D_CRT_SECURE_NO_WARNINGS",
    "/std:c11", "/experimental:c11atomics"
    "/nologo", "/Wv:18", "/Z7", "/FS"
) + $OptFlags

$CppFlags = $IncludeFlags + $ImGuiDefines + $SlangApiFlag + $TracyFlags + @(
    "/W4", "/wd4100", "/wd4127", "/wd4189", "/wd4324", "/wd4505", "/wd4996"
    "/std:c++17", "/EHsc"
    "/nologo", "/Z7", "/FS"
) + $OptFlags

$Libs = @(
    "/LIBPATH:$BuildPath"
    "/LIBPATH:$BuildPath\cimgui\$Config"
    "/LIBPATH:$VkSdk\Lib"
    $EngineLib, $BaceObj, $VmaImplObj, $ImGuiSdlObj, $ImGuiVkObj, $FontHelpersObj, $TracyImplObj, $StbVorbisObj,
    "SDL3.lib", "cimgui.lib"
    "ole32.lib", "winmm.lib", "advapi32.lib", "gdi32.lib", "user32.lib", "shell32.lib"
)
if ($EnableTracy) {
    $Libs += @("ws2_32.lib", "dbghelp.lib", "secur32.lib")
}
if ($EnableSlangApi -and (Test-Path "$VkSdk\Lib\slang.lib")) {
    $Libs += "slang.lib"
}

function Invoke-Native {
    param([Parameter(Mandatory)][scriptblock]$Command)
    $global:LASTEXITCODE = 0
    & $Command | Out-Host
    if ($LASTEXITCODE -ne 0) {
        throw "command failed (exit $LASTEXITCODE): $Command"
    }
}

function Build-Bace {
    Write-Host "== building bace =="
    Push-Location $BacePath
    $oldBPath = $env:BUILD_PATH
    $oldBType = $env:BUILD_TYPE
    $env:BUILD_PATH = $BuildPath
    $env:BUILD_TYPE = $Config
    try {
        Invoke-Native { .\build.ps1 }
    } finally {
        $env:BUILD_PATH = $oldBPath
        $env:BUILD_TYPE = $oldBType
        Pop-Location
    }
}

function Build-Cimgui {
    Write-Host "== building cimgui (static) =="
    Invoke-Native {
        cmake -S "$CimguiPath" -B "$BuildPath/cimgui" `
            -DIMGUI_STATIC=ON `
            -DBUILD_SHARED_LIBS=OFF `
            -DCMAKE_CXX_FLAGS="/DCIMGUI_USE_SDL3 /DCIMGUI_USE_VULKAN /DIMGUI_IMPL_VULKAN_NO_PROTOTYPES /DVK_NO_PROTOTYPES" `
            -DCMAKE_MSVC_RUNTIME_LIBRARY="MultiThreaded"
    }
    Invoke-Native { cmake --build "$BuildPath/cimgui" --config $Config }
}

function Build-FontHelpers {
    Write-Host "== building font helpers (stb_truetype, kb_text_shape) =="
    Invoke-Native {
        & $CC $OptFlags /I"$StbPath" /I"$KbPath" /nologo /c "$ExtPath\font_helpers.c" /Fo"$BuildPath\$FontHelpersObj"
    }
}

function Build-StbVorbis {
    Write-Host "== building font helpers (stb_truetype, kb_text_shape) =="
    Invoke-Native {
        & $CC $OptFlags /I"$StbPath" /nologo /c "$ExtPath\stb_vorbis_impl.c" /Fo"$BuildPath\$StbVorbisObj"
    }

}

function Build-ExternalBackends {
    Write-Host "== building tracy, VMA, & ImGui SDL3/Vulkan backends =="
    Invoke-Native {
        & $CC @CppFlags /c "$ExtPath\vma_impl.cpp" /Fo"$BuildPath\$VmaImplObj"
    }
    Invoke-Native {
        & $CC @CppFlags /c "$ExtPath\tracy_impl.cpp" /Fo"$BuildPath\$TracyImplObj"
    }
    Invoke-Native {
        & $CC @CppFlags /c "$CimguiPath\imgui\backends\imgui_impl_sdl3.cpp" /Fo"$BuildPath\$ImGuiSdlObj"
    }
    Invoke-Native {
        & $CC @CppFlags /c "$CimguiPath\imgui\backends\imgui_impl_vulkan.cpp" /Fo"$BuildPath\$ImGuiVkObj"
    }
}

function Invoke-SlangShader {
    param(
        [string]$Slangc,
        [string]$SourcePath,
        [string]$SpvPath,
        [string]$VsEntry,
        [string]$FsEntry,
        [string]$CommonPath
    )
    $need = $CompileShaders -or (-not (Test-Path $SpvPath))
    if (-not $need -and (Test-Path $SourcePath)) {
        $spvTime = (Get-Item $SpvPath).LastWriteTimeUtc
        if ((Get-Item $SourcePath).LastWriteTimeUtc -gt $spvTime -or
            ($CommonPath -and (Test-Path $CommonPath) -and (Get-Item $CommonPath).LastWriteTimeUtc -gt $spvTime)) {
            $need = $true
        }
    }
    if ($need -and (Test-Path $SourcePath)) {
        Write-Host "=== compiling shader ($(Split-Path $SourcePath -Leaf) -> $(Split-Path $SpvPath -Leaf)) ==="
        $EngineShadersDir = Join-Path $EnginePath "shaders"
        Invoke-Native {
            & $Slangc "$SourcePath" `
                -I "$EngineShadersDir" `
                -o "$SpvPath" `
                -target spirv `
                -emit-spirv-directly `
                -matrix-layout-row-major `
                -entry $VsEntry -entry $FsEntry
        }
    }
}

function Compile-Shaders {
    $Slangc = Join-Path $VkSdk "Bin\slangc.exe"
    if (-not (Test-Path $Slangc)) {
        $Slangc = "slangc"
    }
    $CommonSlang = Join-Path $EnginePath "shaders\v2d_common.slang"

    # Invoke-SlangShader -Slangc $Slangc `
    #     -SourcePath (Join-Path $Src "boxes\boxes_fx.slang") `
    #     -SpvPath (Join-Path $BuildPath "boxes_fx.spv") `
    #     -VsEntry "vs_fullscreen" -FsEntry "fs_boxes_fx" -CommonPath ""
}

function Build-Engine {
    Write-Host "=== building engine ($Config) ==="
    Push-Location $EnginePath
    $oldBPath = $env:BUILD_PATH
    $oldBType = $env:BUILD_TYPE
    $env:BUILD_PATH = $BuildPath
    $env:BUILD_TYPE = $Config
    try {
        Invoke-Native {
            & .\build.ps1 -Release:$Release -CompileShaders:$true -EnableTracy:$EnableTracy
        }
    } finally {
        $env:BUILD_PATH = $oldBPath
        $env:BUILD_TYPE = $oldBType
        Pop-Location
    }
}

if (-not (Test-Path $BuildPath)) {
    New-Item -ItemType Directory -Path $BuildPath | Out-Null
}

if (-not $NoDeps) {
    Write-Host "=== building deps ($Config) ==="
    Build-Bace
    Build-Cimgui
    Build-ExternalBackends
    Build-FontHelpers
    Build-StbVorbis
}
if ($RebuildEngine) {
    Build-Engine
}

Compile-Shaders

Write-Host "=== building $ExeName ($Config) ==="
$BoxesArgs = $CompFlags + @(
    "/Fe$BuildPath\$ExeName"
    "/Fo$BuildPath\boxes.obj"
    "$BoxesEntryPoint"
    "/link", "/incremental:no", "/subsystem:console"
) + $Libs
Invoke-Native { & $CC @BoxesArgs }

if (Test-Path "$VkSdk\Bin\SDL3.dll") {
    Copy-Item "$VkSdk\Bin\SDL3.dll" "$BuildPath\SDL3.dll" -Force
}
if ($EnableSlangApi -and (Test-Path "$VkSdk\Bin\slang.dll")) {
    Copy-Item "$VkSdk\Bin\slang.dll" "$BuildPath\slang.dll" -Force
} else {
    Remove-Item "$BuildPath\slang.dll" -Force -ErrorAction SilentlyContinue
}
Write-Host "=== build succeeded ==="
