-- Needs build/native/effects.h, which PlayStation4.Setup.proj generates first.

local toolchain = os.getenv("OO_PS4_TOOLCHAIN")
if not toolchain then
	error("Set OO_PS4_TOOLCHAIN to the OpenOrbis PS4Toolchain folder")
end
toolchain = toolchain:gsub("\\", "/")
local monogame = path.getabsolute("..")
local opengnm = path.getabsolute("thirdparty/opengnm")

workspace "PlayStation4"
	location "build/premake"
	configurations { "Release" }
	toolset "clang"
	kind "StaticLib"
	targetdir "build/lib"
	targetprefix "lib"
	targetextension ".a"
	objdir "build/obj"
	optimize "On"
	pic "On"
	makesettings { "AR = llvm-ar" }

project "opengnm"
	language "C"
	cdialect "C11"
	buildoptions { "--target=x86_64-ps4-elf", "-g", "-isysroot " .. toolchain }
	externalincludedirs { toolchain .. "/include" }
	includedirs { opengnm .. "/include", opengnm .. "/src" }
	defines { "OPENGNM_ORBIS" }
	files
	{
		opengnm .. "/src/drawcommandbuffer.c", opengnm .. "/src/rendertarget.c", opengnm .. "/src/depthrendertarget.c",
		opengnm .. "/src/texture.c", opengnm .. "/src/shader.c", opengnm .. "/src/dataformat.c",
		opengnm .. "/src/commandbuffer.c", opengnm .. "/src/error.c", opengnm .. "/src/helpers.c",
		opengnm .. "/src/driver_orbis.c", opengnm .. "/src/platform_orbis.c",
		opengnm .. "/src/gpuaddr/*.c", opengnm .. "/src/gcn/*.c", opengnm .. "/src/pm4/*.c",
	}

project "monogame.native"
	language "C++"
	cppdialect "C++17"
	exceptionhandling "Off"
	rtti "Off"
	buildoptions { "--target=x86_64-pc-freebsd12-elf", "-funwind-tables", "--sysroot=" .. toolchain }
	-- libc++ before the C headers, so its math.h wrapper (float overloads of abs, fabs...) is the one found.
	externalincludedirs { toolchain .. "/include/c++/v1", toolchain .. "/include" }
	filter "files:**.cpp"
		buildoptions { "-nostdinc++" }
	filter {}
	includedirs
	{
		monogame .. "/native/monogame/include", monogame .. "/native/monogame/common", opengnm .. "/include",
		"build/native",
	}
	defines
	{
		"_GNU_SOURCE", "__PS4__", "__ORBIS__", "__OPENORBIS__", "_LIBCPP_DISABLE_EXTERN_TEMPLATE", "STBI_NO_THREAD_LOCALS",
	}
	files
	{
		"native/*.c", "native/*.cpp",
		monogame .. "/native/monogame/common/MGI.cpp", monogame .. "/native/monogame/common/MGM.cpp",
		monogame .. "/native/monogame/common/MG_Asset.cpp", monogame .. "/native/monogame/common/mg_hash.cpp",
	}
