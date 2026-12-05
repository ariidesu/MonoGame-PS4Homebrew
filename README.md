# MonoGame PlayStation 4 Homebrew

PlayStation 4 platform for MonoGame 3.8.4.1, built with the OpenOrbis toolchain. It provides graphics, audio, media, input and
shader/content building, and compiles games with .NET 10 NativeAOT into an installable pkg.

Packages are fake signed and need a console running a homebrew enabler (GoldHEN). No Sony SDK files are used.

## Requirements

Windows, with these on `PATH`:

- .NET 10 SDK, Git, GNU make, premake5 (5.0 beta 8)
- Python 3 with `mako` and `pyyaml`
- LLVM 18
- `dxc` with the SPIR-V backend (Vulkan SDK)

Also:

- Visual Studio 2022 with the C++ workload
- [OpenOrbis PS4 Toolchain](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain/releases) v0.5.4, with `OO_PS4_TOOLCHAIN` set
  to its `PS4Toolchain` folder

## Setup

```
git clone -b v3.8.4.1 --recurse-submodules https://github.com/MonoGame/MonoGame
git -c core.longpaths=true clone --recurse-submodules https://github.com/ariidesu/MonoGame-PS4Homebrew MonoGame/PlayStation4
dotnet msbuild MonoGame/PlayStation4/PlayStation4.Setup.proj
```

## Build

Make the game's PS4 project a library that references
`MonoGame/Artifacts/MonoGame.Framework/Native/Release/MonoGame.Framework.dll`, and export its entry point:

```csharp
[UnmanagedCallersOnly(EntryPoint = "ps4_main")]
private static int Main() { using var game = new MyGame(); game.Run(); return 0; }
```

Describe the package and import the targets:

```xml
<PropertyGroup>
  <PS4Title>My Game</PS4Title>
  <PS4TitleId>ABCD00001</PS4TitleId>
  <PS4ContentId>IV0000-ABCD00001_00-MYGAME0000000000</PS4ContentId>
  <PS4Icon>$(MSBuildThisFileDirectory)icon0.png</PS4Icon>
  <PS4ContentProject>$(MSBuildThisFileDirectory)..\MyGame\Content\Content.mgcb</PS4ContentProject>
</PropertyGroup>
<Import Project="path\to\MonoGame\PlayStation4\PlayStation4.targets" />
```

`dotnet build -c Release` writes `obj/ps4/<PS4Title>.pkg`.
