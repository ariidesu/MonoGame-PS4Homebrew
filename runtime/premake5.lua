local toolchain = os.getenv("OO_PS4_TOOLCHAIN")
if not toolchain then
	error("Set OO_PS4_TOOLCHAIN to the OpenOrbis PS4Toolchain folder")
end
toolchain = toolchain:gsub("\\", "/")
local ps4 = path.getabsolute(".")
local rt = path.getabsolute("../thirdparty/runtime")
local coreclr = rt .. "/src/coreclr"
local native = rt .. "/src/native"
local nativeaot = coreclr .. "/nativeaot/Runtime"
local generated = path.getabsolute("../build/runtime/generated")

local commonDefines =
{
	"NDEBUG", "URTBLDENV_FRIENDLY=Retail", "HOST_AMD64", "HOST_64BIT", "HOST_UNIX", "_FILE_OFFSET_BITS=64", "_TIME_BITS=64",
	"TARGET_AMD64", "TARGET_64BIT", "TARGET_UNIX", "TARGET_FREEBSD", "DISABLE_CONTRACTS", "COMPILER_SUPPORTS_W_RESERVED_IDENTIFIER",
}
local commonOptions =
{
	"--target=x86_64-pc-freebsd12-elf", "--sysroot=" .. toolchain, "-fPIC", "-Wall", "-Wno-null-conversion", "-glldb",
	"-fno-omit-frame-pointer", "-fno-strict-overflow", "-fno-strict-aliasing", "-fstack-protector-strong", "-Wno-unused-variable",
	"-Wno-unused-value", "-Wno-unused-function", "-Wno-tautological-compare", "-Wno-unknown-pragmas", "-Wimplicit-fallthrough",
	"-Wno-unused-but-set-variable", "-ffp-contract=off", "-Wno-unknown-warning-option", "-ferror-limit=4096",
	"-Wno-unused-private-field", "-Wno-constant-logical-operand", "-Wno-pragma-pack", "-Wno-incompatible-ms-struct",
	"-Wno-reserved-identifier", "-Wno-unsafe-buffer-usage", "-Wno-single-bit-bitfield-constant-conversion",
	"-Wno-cast-function-type-strict", "-Wno-switch-default", "-fsigned-char", "-fvisibility=hidden", "-ffunction-sections",
}
local cxxOptions = { "-Wvla", "-Wno-invalid-offsetof", "-Wno-nontrivial-memaccess" }
local nativeaotOptions = { "-fno-exceptions", "-fno-asynchronous-unwind-tables", "-nostdlib", "-mcx16" }
local runtimeDefines =
{
	"_LIBUNWIND_DISABLE_ZERO_COST_APIS=1", "_LIBUNWIND_IS_NATIVE_ONLY", "FEATURE_PERFTRACING", "FEATURE_EVENT_TRACE",
	"FEATURE_HIJACK", "FEATURE_BASICFREEZE", "FEATURE_CONSERVATIVE_GC", "FEATURE_USE_SOFTWARE_WRITE_WATCH_FOR_GC_HEAP",
	"FEATURE_MANUALLY_MANAGED_CARD_BUNDLES", "FEATURE_CUSTOM_IMPORTS", "FEATURE_DYNAMIC_CODE", "FEATURE_NATIVEAOT",
	"VERIFY_HEAP", "NATIVEAOT", "FEATURE_CACHED_INTERFACE_DISPATCH", "_LIB", "FEATURE_READONLY_GS_COOKIE", "UNIX_AMD64_ABI",
}
local runtimeIncludes =
{
	generated .. "/Runtime", ps4 .. "/config/nativeaot", nativeaot .. "/Full", native .. "/external/llvm-libunwind/include",
	native, native .. "/inc", coreclr .. "/pal/prebuilt/inc", rt .. "/eng/native/version", nativeaot .. "/inc", nativeaot,
	coreclr .. "/gc", coreclr .. "/gc/env", generated .. "/eventpipe", coreclr .. "/runtime", nativeaot .. "/unix",
	coreclr .. "/pal/inc/rt", nativeaot .. "/amd64",
}

if _ACTION then
	local function Run(command)
		if not os.execute(command) then
			error("failed: " .. command)
		end
	end
	os.mkdir(generated .. "/Runtime")
	os.mkdir(generated .. "/eventpipe")
	local asmDefines = table.join(commonDefines, runtimeDefines, { "FEATURE_RX_THUNKS" })
	Run("clang++ --target=x86_64-pc-freebsd12-elf -D" .. table.concat(asmDefines, " -D") .. " -E -P -I" .. nativeaot .. " -I" ..
		nativeaot .. "/amd64 " .. nativeaot .. "/unix/AsmOffsets.cpp -o " .. generated .. "/Runtime/AsmOffsets.inc")
	Run("python " .. coreclr .. "/scripts/genEventing.py --man " .. coreclr .. "/vm/ClrEtwAll.man --incdir " .. generated ..
		"/eventpipe --inc " .. nativeaot .. "/eventpipe/gen-eventing-event-inc.lst --targetos freebsd --dummy " .. generated ..
		"/eventpipe/etmdummy.h --runtimeflavor nativeaot --nonextern --noxplatheader")
end

workspace "PS4Runtime"
	location "../build/premake-runtime"
	configurations { "Release" }
	toolset "clang"
	kind "StaticLib"
	targetdir "../build/runtime"
	targetprefix "lib"
	targetextension ".a"
	objdir "../build/runtime/obj"
	makesettings { "AR = llvm-ar" }
	defines(commonDefines)
	buildoptions(commonOptions)
	buildoptions { "-O3" }
	filter "files:**.c"
		buildoptions { "-std=gnu11" }
	filter "files:**.cpp"
		buildoptions { "-std=gnu++11", "-fno-rtti" }
		buildoptions(cxxOptions)
	filter "files:**.S"
		buildoptions { "-Wa,--noexecstack" }
	filter {}

-- The runtime's C++: libc++ headers before the C ones, and __FreeBSD__ back after libc++ dropped it (include/ps4_freebsd.h).
local function RuntimeCxx()
	externalincludedirs { ps4 .. "/include", toolchain .. "/include/c++/v1", toolchain .. "/include" }
	filter "files:**.cpp"
		buildoptions { "-include " .. ps4 .. "/include/ps4_freebsd.h" }
	filter {}
end

project "Runtime.WorkstationGC"
	language "C++"
	defines(runtimeDefines)
	defines { "FEATURE_RX_THUNKS" }
	buildoptions(nativeaotOptions)
	includedirs(runtimeIncludes)
	RuntimeCxx()
	files
	{
		nativeaot .. "/allocheap.cpp", nativeaot .. "/rhassert.cpp", coreclr .. "/runtime/CachedInterfaceDispatch.cpp",
		nativeaot .. "/CachedInterfaceDispatch_Aot.cpp", nativeaot .. "/Crst.cpp", nativeaot .. "/DebugHeader.cpp",
		nativeaot .. "/MethodTable.cpp", nativeaot .. "/EHHelpers.cpp", nativeaot .. "/event.cpp", nativeaot .. "/FinalizerHelpers.cpp",
		nativeaot .. "/GcEnum.cpp", nativeaot .. "/GCHelpers.cpp", nativeaot .. "/gctoclreventsink.cpp",
		nativeaot .. "/gcheaputilities.cpp", nativeaot .. "/GCMemoryHelpers.cpp", nativeaot .. "/gcenv.ee.cpp",
		nativeaot .. "/GcStressControl.cpp", nativeaot .. "/HandleTableHelpers.cpp", nativeaot .. "/interoplibinterface_java.cpp",
		nativeaot .. "/MathHelpers.cpp", nativeaot .. "/MiscHelpers.cpp", nativeaot .. "/TypeManager.cpp",
		nativeaot .. "/ObjectLayout.cpp", nativeaot .. "/portable.cpp", nativeaot .. "/RestrictedCallouts.cpp",
		nativeaot .. "/RhConfig.cpp", nativeaot .. "/RuntimeInstance.cpp", nativeaot .. "/StackFrameIterator.cpp",
		nativeaot .. "/startup.cpp", nativeaot .. "/stressLog.cpp", nativeaot .. "/SyncClean.cpp", nativeaot .. "/thread.cpp",
		nativeaot .. "/threadstore.cpp", nativeaot .. "/UniversalTransitionHelpers.cpp", nativeaot .. "/yieldprocessornormalized.cpp",
		coreclr .. "/gc/gceventstatus.cpp", coreclr .. "/gc/gcbridge.cpp", coreclr .. "/gc/gcload.cpp", coreclr .. "/gc/gcconfig.cpp",
		coreclr .. "/gc/gchandletable.cpp", coreclr .. "/gc/gccommon.cpp", coreclr .. "/gc/gceewks.cpp", coreclr .. "/gc/gcwks.cpp",
		coreclr .. "/gc/gcscan.cpp", coreclr .. "/gc/handletable.cpp", coreclr .. "/gc/handletablecache.cpp",
		coreclr .. "/gc/handletablecore.cpp", coreclr .. "/gc/handletablescan.cpp", coreclr .. "/gc/objecthandle.cpp",
		coreclr .. "/gc/softwarewritewatch.cpp", native .. "/minipal/xoshiro128pp.c", coreclr .. "/runtime/asyncsafethreadmap.cpp",
		nativeaot .. "/unix/PalUnix.cpp", nativeaot .. "/unix/PalCreateDump.cpp", coreclr .. "/gc/unix/gcenv.unix.cpp",
		coreclr .. "/gc/unix/numasupport.cpp", coreclr .. "/gc/unix/events.cpp", coreclr .. "/gc/unix/cgroup.cpp",
		nativeaot .. "/AsmOffsetsVerify.cpp", nativeaot .. "/ThunksMapping.cpp", nativeaot .. "/unix/cgroupcpu.cpp",
		nativeaot .. "/unix/HardwareExceptions.cpp", nativeaot .. "/unix/NativeContext.cpp", nativeaot .. "/unix/UnixSignals.cpp",
		nativeaot .. "/unix/UnwindHelpers.cpp", nativeaot .. "/unix/UnixNativeCodeManager.cpp",
		native .. "/external/llvm-libunwind/src/Unwind-EHABI.cpp", native .. "/external/llvm-libunwind/src/libunwind.cpp",
		native .. "/external/llvm-libunwind/src/UnwindRegistersRestore.S", native .. "/external/llvm-libunwind/src/UnwindRegistersSave.S",
		coreclr .. "/runtime/amd64/AllocFast.S", nativeaot .. "/amd64/ExceptionHandling.S", nativeaot .. "/amd64/GcProbe.S",
		nativeaot .. "/amd64/MiscStubs.S", nativeaot .. "/amd64/PInvoke.S", nativeaot .. "/amd64/InteropThunksHelpers.S",
		coreclr .. "/runtime/amd64/StubDispatch.S", nativeaot .. "/amd64/UniversalTransition.S",
		coreclr .. "/runtime/amd64/WriteBarriers.S", nativeaot .. "/amd64/CachedInterfaceDispatchAot.S",
	}

project "eventpipe-disabled"
	language "C++"
	defines(runtimeDefines)
	buildoptions(nativeaotOptions)
	includedirs(runtimeIncludes)
	RuntimeCxx()
	files
	{
		nativeaot .. "/DisabledEventPipeInterface.cpp", nativeaot .. "/disabledeventpipeinternal.cpp",
		nativeaot .. "/disabledeventtrace.cpp", nativeaot .. "/disabledruntimeeventinternal.cpp",
		generated .. "/eventpipe/disabledclretwallmain.cpp",
	}

project "standalonegc-disabled"
	language "C++"
	defines(runtimeDefines)
	defines { "FEATURE_RX_THUNKS" }
	buildoptions(nativeaotOptions)
	includedirs(runtimeIncludes)
	RuntimeCxx()
	files { nativeaot .. "/clrgc.disabled.cpp" }

project "Runtime.VxsortDisabled"
	language "C++"
	defines(runtimeDefines)
	defines { "FEATURE_RX_THUNKS" }
	buildoptions(nativeaotOptions)
	includedirs(runtimeIncludes)
	RuntimeCxx()
	files { coreclr .. "/gc/vxsort/dummy.cpp" }

project "bootstrapperdll"
	language "C++"
	defines { "NATIVEAOT_DLL" }
	buildoptions(nativeaotOptions)
	includedirs { native, native .. "/inc", coreclr .. "/pal/prebuilt/inc", rt .. "/eng/native/version" }
	RuntimeCxx()
	files { coreclr .. "/nativeaot/Bootstrap/main.cpp" }

-- Stands in for the C++ standard library: declares its own std::nothrow_t, so no libc++ headers.
project "stdc++compat"
	language "C++"
	buildoptions(nativeaotOptions)
	externalincludedirs { ps4 .. "/include", toolchain .. "/include" }
	includedirs { native, native .. "/inc", coreclr .. "/pal/prebuilt/inc", rt .. "/eng/native/version" }
	files { coreclr .. "/nativeaot/Bootstrap/stdcppshim.cpp" }

project "aotminipal"
	language "C"
	externalincludedirs { ps4 .. "/include", toolchain .. "/include" }
	includedirs { native, native .. "/inc", ps4 .. "/config/minipal" }
	files
	{
		native .. "/minipal/cpufeatures.c", native .. "/minipal/mutex.c", native .. "/minipal/guid.c", native .. "/minipal/random.c",
		native .. "/minipal/debugger.c", native .. "/minipal/strings.c", native .. "/minipal/time.c", native .. "/minipal/unicodedata.c",
		native .. "/minipal/utf8.c", native .. "/minipal/xoshiro128pp.c", native .. "/minipal/log.c",
	}

project "System.Native"
	language "C"
	defines { "HAS_CONSOLE_SIGNALS", "PALEXPORT=EXTERN_C" }
	buildoptions
	{
		"-Weverything", "-Wno-format-nonliteral", "-Wno-disabled-macro-expansion", "-Wno-padded", "-Wno-empty-translation-unit",
		"-Wno-cast-align", "-Wno-typedef-redefinition", "-Wno-thread-safety-analysis", "-Wno-c11-extensions",
		"-Wno-declaration-after-statement",
	}
	externalincludedirs { ps4 .. "/include", toolchain .. "/include" }
	includedirs
	{
		native .. "/libs/System.Native", native, native .. "/inc", native .. "/libs/Common", ps4 .. "/config/libs",
	}
	files
	{
		native .. "/libs/System.Native/pal_errno.c", native .. "/libs/System.Native/pal_interfaceaddresses.c",
		native .. "/libs/System.Native/pal_io.c", native .. "/libs/System.Native/pal_maphardwaretype.c",
		native .. "/libs/System.Native/pal_memory.c", native .. "/libs/System.Native/pal_networking.c",
		native .. "/libs/System.Native/pal_networkstatistics.c", native .. "/libs/System.Native/pal_random.c",
		native .. "/libs/System.Native/pal_runtimeinformation.c", native .. "/libs/System.Native/pal_string.c",
		native .. "/libs/System.Native/pal_tcpstate.c", native .. "/libs/System.Native/pal_time.c",
		native .. "/libs/System.Native/pal_datetime.c", native .. "/libs/System.Native/pal_sysctl.c",
		native .. "/libs/System.Native/pal_dynamicload.c", native .. "/libs/System.Native/pal_mount.c",
		native .. "/libs/System.Native/pal_process.c", native .. "/libs/System.Native/pal_signal.c",
		native .. "/libs/System.Native/pal_threading.c", native .. "/libs/System.Native/pal_uid.c",
		native .. "/libs/System.Native/pal_autoreleasepool.c", native .. "/libs/System.Native/pal_environment.c",
		native .. "/libs/System.Native/pal_searchpath.c", native .. "/libs/System.Native/pal_log.c",
		native .. "/libs/System.Native/pal_iossupportversion.c", native .. "/libs/System.Native/pal_console.c",
		native .. "/libs/System.Native/pal_networkchange.c", native .. "/libs/System.Native/entrypoints.c",
	}
