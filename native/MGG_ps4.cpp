#include "api_MGG.h"

#include "mg_common.h"
#include "mgps4.h"

#include <string.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <atomic>
#include <orbis/libkernel.h>
#include <gnm.h>
#include <pm4/sid.h>

#include "effects.h"

#define PS4_SHADER_PROFILE 40
#define PS4_WIDTH 1920
#define PS4_HEIGHT 1080
#define MAX_TEXTURE_SLOTS 16
#define MAX_TARGETS 4
#define MAX_CONSTANT_SLOTS 4
#define MAX_VERTEX_BUFFERS 8
#define MAX_ATTRIBUTES 16
#define FRAME_COUNT 3
#define BINDING_STRIDE 64
// Shaders take the high 32 bits of descriptor table addresses from here (DescriptorAddressHigh in ShaderProfile.PlayStation4).
#define DESCRIPTOR_ADDRESS_HIGH 6ull
#define RING_BYTES (32u << 20)
#define CHUNK_BYTES (1u << 20)
#define CHUNK_RESERVE_DWORDS 4096
#define POOL_BLOCK_BYTES (64ull << 20)

#define ORBIS_MAP_FIXED 0x10
#define ORBIS_MAP_NO_OVERWRITE 0x80

static thread_local bool t_renderThread;

// Frees wait until the frames that may still read the memory are done.
struct GpuMemory
{
	uint8_t* address = nullptr;
	size_t size = 0;
};

struct PoolBlock
{
	uint8_t* base;
	size_t size;
	std::map<size_t, size_t> free;
	GnmDirectMemory direct;
};

static pthread_mutex_t s_poolLock = PTHREAD_MUTEX_INITIALIZER;
static std::vector<PoolBlock> s_blocks;
static std::vector<std::pair<GpuMemory, uint64_t>> s_freeLater;
static std::atomic<uint64_t> s_frame;

static bool TakeFromBlock(PoolBlock& block, size_t size, size_t align, GpuMemory& memory)
{
	for (auto it = block.free.begin(); it != block.free.end(); ++it)
	{
		size_t start = (it->first + align - 1) & ~(align - 1);
		size_t end = it->first + it->second;
		if (start + size > end)
			continue;
		size_t offset = it->first;
		block.free.erase(it);
		if (start > offset)
			block.free[offset] = start - offset;
		if (start + size < end)
			block.free[start + size] = end - start - size;
		memory.address = block.base + start;
		memory.size = size;
		return true;
	}
	return false;
}

static GpuMemory GpuAlloc(size_t size, size_t align)
{
	GpuMemory memory;
	size = (size + 255) & ~(size_t)255;
	align = std::max<size_t>(align, 256);
	pthread_mutex_lock(&s_poolLock);
	for (auto& block : s_blocks)
		if (TakeFromBlock(block, size, align, memory))
			break;
	if (memory.address == nullptr)
	{
		GnmDirectMemory direct;
		size_t blockSize = std::max<size_t>(POOL_BLOCK_BYTES, (size + align + 0xFFFF) & ~(size_t)0xFFFF);
		if (sceGnmDirectMemoryAllocate(&direct, blockSize, 64 * 1024, GNM_DIRECT_MEMORY_TYPE_WC_GARLIC, GNM_PROT_CPU_GPU_RW) == GNM_ERROR_OK)
		{
			PoolBlock block = { (uint8_t*)direct.mapped, blockSize, {}, direct };
			block.free[0] = blockSize;
			s_blocks.push_back(block);
			TakeFromBlock(s_blocks.back(), size, align, memory);
		}
		else
			mgps4_log("MGG: out of GPU memory allocating %zu bytes\n", size);
	}
	pthread_mutex_unlock(&s_poolLock);
	return memory;
}

static void GpuFreeLocked(const GpuMemory& memory)
{
	for (auto& block : s_blocks)
	{
		if (memory.address < block.base || memory.address >= block.base + block.size)
			continue;
		size_t offset = memory.address - block.base;
		size_t size = memory.size;
		auto next = block.free.lower_bound(offset);
		if (next != block.free.end() && next->first == offset + size)
		{
			size += next->second;
			next = block.free.erase(next);
		}
		if (next != block.free.begin())
		{
			auto previous = std::prev(next);
			if (previous->first + previous->second == offset)
			{
				previous->second += size;
				return;
			}
		}
		block.free[offset] = size;
		return;
	}
}

static void FreeLater(GpuMemory& memory)
{
	if (memory.address == nullptr)
		return;
	pthread_mutex_lock(&s_poolLock);
	s_freeLater.push_back(std::make_pair(memory, s_frame.load()));
	pthread_mutex_unlock(&s_poolLock);
	memory = GpuMemory();
}

static void FreeCompleted(uint64_t frame)
{
	pthread_mutex_lock(&s_poolLock);
	size_t kept = 0;
	for (size_t i = 0; i < s_freeLater.size(); i++)
	{
		if (s_freeLater[i].second <= frame)
			GpuFreeLocked(s_freeLater[i].first);
		else
			s_freeLater[kept++] = s_freeLater[i];
	}
	s_freeLater.resize(kept);
	pthread_mutex_unlock(&s_poolLock);
}


struct MGG_GraphicsSystem
{
};

struct MGG_GraphicsAdapter
{
	MGG_DisplayMode mode;
};

struct MGG_BlendState
{
	GnmBlendControl control[MAX_TARGETS];
	uint32_t writeMask;
};

struct MGG_DepthStencilState
{
	GnmDepthStencilControl control;
	uint32_t stencilControl;
	uint32_t stencilRefMask;
};

struct MGG_RasterizerState
{
	GnmPrimitiveSetup setup;
	bool scissorTestEnable;
	float depthBias;
	float slopeScaleDepthBias;
};

struct MGG_SamplerState
{
	GnmSampler sampler;
};

struct MGG_Buffer
{
	MGBufferType type;
	std::vector<mgbyte> data;
	uint32_t version = 0;
	uint32_t gpuVersion = UINT32_MAX;
	uint32_t drawnVersion = UINT32_MAX;
	uint32_t drawsOfVersion = 0;
	GpuMemory gpu;
	bool drawn = false;
	bool dynamic = false;
};

struct MGG_Texture
{
	MGTextureType type;
	GnmDataFormat format;
	mgint width;
	mgint height;
	mgint levels;
	mgint faces;
	bool compressed;
	uint32_t elementBytes;
	GnmTexture texture;
	GpuMemory memory;
	std::vector<uint64_t> levelOffsets;
	std::vector<uint32_t> levelPitches;

	bool renderTarget = false;
	GnmRenderTarget target;
	uint32_t targetBytes = 0;
	bool hasDepth = false;
	GnmDepthRenderTarget depth;
	GpuMemory depthMemory;
	uint32_t depthBytes = 0;
	uint32_t stencilOffset = 0;
	bool hasStencil = false;
	uint64_t usedFrame = 0;
	uint32_t usedChunk = 0;
};

struct FetchVariant
{
	std::vector<GnmFetchShaderInstancingMode> modes;
	GpuMemory fetch;
	GnmVsStageRegisters vsRegs;
};

struct MGG_Shader
{
	MGShaderStage stage;
	uint32_t textureMask = 0;
	int cbufferCount = 0;
	GpuMemory code;
	GpuMemory fetch;
	GnmVsStageRegisters vsRegs;
	// The registers as compiled, before a fetch shader modifies them; instanced layouts get their own fetch shaders.
	GnmVsStageRegisters compiledRegs;
	std::vector<FetchVariant> instancedFetches;
	GnmPsStageRegisters psRegs;
	std::vector<GnmInputUsageSlot> usages;
	std::vector<GnmVertexInputSemantic> inputs;
	std::vector<GnmVertexExportSemantic> exports;
	std::vector<GnmPixelInputSemantic> psInputs;
};

struct MGG_InputLayout
{
	std::vector<mgint> strides;
	std::vector<MGG_InputElement> elements;
	std::vector<GnmFetchShaderInstancingMode> modes;
	uint32_t stepRates[2] = { 1, 1 };
	bool instanced = false;
};

// Per render backend the DB writes a 64-bit begin and end pass count, 16 bytes apart; bit 63 marks a written count.
#define QUERY_BACKENDS 16

struct MGG_OcclusionQuery
{
	GpuMemory memory;
	uint64_t endFrame = 0;
	uint32_t endChunk = 0;
};

struct FrameSlot
{
	uint8_t* ring;
	uint32_t used;
	volatile uint64_t* label;
};

enum Dirty : uint32_t
{
	DirtyTarget = 1 << 0,
	DirtyViewport = 1 << 1,
	DirtyScissor = 1 << 2,
	DirtyBlend = 1 << 3,
	DirtyDepthStencil = 1 << 4,
	DirtyRasterizer = 1 << 5,
	DirtyShaders = 1 << 6,
	DirtyVertexTable = 1 << 7,
	DirtyPixelTable = 1 << 8,
	DirtyAll = 0xFFFFFFFF,
};

struct MGG_GraphicsDevice
{
	GnmVideoOut videoOut;
	GnmRenderTarget backTargets[FRAME_COUNT];
	mgint backWidth = 0;
	mgint backHeight = 0;
	uint32_t backBytes;
	MGG_Texture* backDepth = nullptr;
	FrameSlot frames[FRAME_COUNT];
	uint8_t* rings = nullptr;
	size_t ringsBytes = 0;
	off_t ringsPhysical = 0;
	volatile uint32_t* syncLabel;
	uint32_t syncValue = 0;
	// The last sync value the CPU waited for; Barrier raises syncValue for a GPU-side wait only.
	uint32_t syncedValue = 0;
	uint32_t ringEpoch = 0;

	bool frameStarted = false;
	FrameSlot* frame = nullptr;
	uint32_t backIndex = 0;
	GnmCommandBuffer cmd;
	void* chunk = nullptr;
	bool chunkWaitsForBackBuffer = false;
	uint32_t dirty = DirtyAll;

	MGG_Shader* shaders[(int)MGShaderStage::Count] = {};
	MGG_InputLayout* layout = nullptr;
	MGG_Buffer* vertexBuffers[MAX_VERTEX_BUFFERS] = {};
	mgint vertexOffsets[MAX_VERTEX_BUFFERS] = {};
	MGG_Buffer* indexBuffer = nullptr;
	MGIndexElementSize indexSize = MGIndexElementSize::SixteenBits;
	MGG_Buffer* cbuffers[(int)MGShaderStage::Count][MAX_CONSTANT_SLOTS] = {};
	MGG_Texture* textures[(int)MGShaderStage::Count][MAX_TEXTURE_SLOTS] = {};
	MGG_SamplerState* samplers[(int)MGShaderStage::Count][MAX_TEXTURE_SLOTS] = {};
	MGG_Buffer* uploaded[(int)MGShaderStage::Count] = {};
	uint32_t uploadedVersion[(int)MGShaderStage::Count] = {};
	uint32_t uploadedEpoch[(int)MGShaderStage::Count] = {};
	uint8_t* uploadedAddress[(int)MGShaderStage::Count] = {};

	MGG_BlendState* blend = nullptr;
	float blendFactor[4] = {};
	MGG_DepthStencilState* depthStencil = nullptr;
	MGG_RasterizerState* rasterizer = nullptr;
	GnmPrimitiveType primitive = GNM_PT_NONE;
	MGIndexElementSize boundIndexSize = (MGIndexElementSize)-1;
	uint32_t numInstances = 1;
	const void* boundFetch = nullptr;

	MGG_Texture* targets[MAX_TARGETS] = {};
	mgint viewport[4] = { 0, 0, PS4_WIDTH, PS4_HEIGHT };
	float depthRange[2] = { 0, 1 };
	mgint scissor[4] = { 0, 0, PS4_WIDTH, PS4_HEIGHT };

	MGG_Texture* blank = nullptr;
	MGG_OcclusionQuery* query = nullptr;
	MGG_SamplerState* defaultSampler = nullptr;
};

static MGG_GraphicsAdapter s_adapter = { { MGSurfaceFormat::Color, PS4_WIDTH, PS4_HEIGHT } };

// Destroys asked for by other threads run on the render thread, which may still hold the objects in its slots.
enum class PendingKind { Texture, Shader, Buffer };
static pthread_mutex_t s_pendingLock = PTHREAD_MUTEX_INITIALIZER;
static std::vector<std::pair<PendingKind, void*>> s_pending;
static std::atomic<bool> s_hasPending;

static void DestroyTexture(MGG_GraphicsDevice* device, MGG_Texture* texture);
static void DestroyShader(MGG_GraphicsDevice* device, MGG_Shader* shader);
static void DestroyBuffer(MGG_GraphicsDevice* device, MGG_Buffer* buffer);

static void FlushPending(MGG_GraphicsDevice* device)
{
	if (!s_hasPending)
		return;
	pthread_mutex_lock(&s_pendingLock);
	std::vector<std::pair<PendingKind, void*>> pending;
	pending.swap(s_pending);
	s_hasPending = false;
	pthread_mutex_unlock(&s_pendingLock);
	for (auto& op : pending)
	{
		if (op.first == PendingKind::Texture)
			DestroyTexture(device, (MGG_Texture*)op.second);
		else if (op.first == PendingKind::Shader)
			DestroyShader(device, (MGG_Shader*)op.second);
		else
			DestroyBuffer(device, (MGG_Buffer*)op.second);
	}
}

static void Enqueue(PendingKind kind, void* object)
{
	pthread_mutex_lock(&s_pendingLock);
	s_pending.push_back(std::make_pair(kind, object));
	s_hasPending = true;
	pthread_mutex_unlock(&s_pendingLock);
}


static GnmBlendOp ToGnm(MGBlend blend)
{
	switch (blend)
	{
	default:
	case MGBlend::One: return GNM_BLEND_ONE;
	case MGBlend::Zero: return GNM_BLEND_ZERO;
	case MGBlend::SourceColor: return GNM_BLEND_SRC_COLOR;
	case MGBlend::InverseSourceColor: return GNM_BLEND_ONE_MINUS_SRC_COLOR;
	case MGBlend::SourceAlpha: return GNM_BLEND_SRC_ALPHA;
	case MGBlend::InverseSourceAlpha: return GNM_BLEND_ONE_MINUS_SRC_ALPHA;
	case MGBlend::DestinationColor: return GNM_BLEND_DEST_COLOR;
	case MGBlend::InverseDestinationColor: return GNM_BLEND_ONE_MINUS_DEST_COLOR;
	case MGBlend::DestinationAlpha: return GNM_BLEND_DEST_ALPHA;
	case MGBlend::InverseDestinationAlpha: return GNM_BLEND_ONE_MINUS_DEST_ALPHA;
	case MGBlend::BlendFactor: return GNM_BLEND_CONSTANT_COLOR;
	case MGBlend::InverseBlendFactor: return GNM_BLEND_ONE_MINUS_CONSTANT_COLOR;
	case MGBlend::SourceAlphaSaturation: return GNM_BLEND_SRC_ALPHA_SATURATE;
	}
}

static GnmCombFunc ToGnm(MGBlendFunction function)
{
	switch (function)
	{
	default:
	case MGBlendFunction::Add: return GNM_COMB_DST_PLUS_SRC;
	case MGBlendFunction::Subtract: return GNM_COMB_SRC_MINUS_DST;
	case MGBlendFunction::ReverseSubtract: return GNM_COMB_DST_MINUS_SRC;
	case MGBlendFunction::Min: return GNM_COMB_MIN_DST_SRC;
	case MGBlendFunction::Max: return GNM_COMB_MAX_DST_SRC;
	}
}

static GnmDepthCompare ToGnm(MGCompareFunction function)
{
	switch (function)
	{
	default:
	case MGCompareFunction::Always: return GNM_DEPTH_COMPARE_ALWAYS;
	case MGCompareFunction::Never: return GNM_DEPTH_COMPARE_NEVER;
	case MGCompareFunction::Less: return GNM_DEPTH_COMPARE_LESS;
	case MGCompareFunction::LessEqual: return GNM_DEPTH_COMPARE_LESSEQUAL;
	case MGCompareFunction::Equal: return GNM_DEPTH_COMPARE_EQUAL;
	case MGCompareFunction::GreaterEqual: return GNM_DEPTH_COMPARE_GREATEREQUAL;
	case MGCompareFunction::Greater: return GNM_DEPTH_COMPARE_GREATER;
	case MGCompareFunction::NotEqual: return GNM_DEPTH_COMPARE_NOTEQUAL;
	}
}

static uint32_t ToGnm(MGStencilOperation operation)
{
	switch (operation)
	{
	default:
	case MGStencilOperation::Keep: return 0;
	case MGStencilOperation::Zero: return 1;
	case MGStencilOperation::Replace: return 3;
	case MGStencilOperation::IncrementSaturation: return 5;
	case MGStencilOperation::DecrementSaturation: return 6;
	case MGStencilOperation::Invert: return 7;
	case MGStencilOperation::Increment: return 8;
	case MGStencilOperation::Decrement: return 9;
	}
}

static GnmTexClamp ToGnm(MGTextureAddressMode mode)
{
	switch (mode)
	{
	default:
	case MGTextureAddressMode::Wrap: return GNM_TEX_CLAMP_WRAP;
	case MGTextureAddressMode::Mirror: return GNM_TEX_CLAMP_MIRROR;
	case MGTextureAddressMode::Clamp: return GNM_TEX_CLAMP_CLAMP_LAST_TEXEL;
	case MGTextureAddressMode::Border: return GNM_TEX_CLAMP_CLAMP_BORDER;
	}
}

static GnmPrimitiveType ToGnm(MGPrimitiveType type)
{
	switch (type)
	{
	default:
	case MGPrimitiveType::TriangleList: return GNM_PT_TRILIST;
	case MGPrimitiveType::TriangleStrip: return GNM_PT_TRISTRIP;
	case MGPrimitiveType::LineList: return GNM_PT_LINELIST;
	case MGPrimitiveType::LineStrip: return GNM_PT_LINESTRIP;
	case MGPrimitiveType::PointList: return GNM_PT_POINTLIST;
	}
}

static mgint IndexCount(MGPrimitiveType type, mgint primitiveCount)
{
	switch (type)
	{
	default:
	case MGPrimitiveType::TriangleList: return primitiveCount * 3;
	case MGPrimitiveType::TriangleStrip: return primitiveCount + 2;
	case MGPrimitiveType::LineList: return primitiveCount * 2;
	case MGPrimitiveType::LineStrip: return primitiveCount + 1;
	case MGPrimitiveType::PointList: return primitiveCount;
	}
}

static GnmDataFormat MakeFormat(int surface, int number, GnmChannel x, GnmChannel y, GnmChannel z, GnmChannel w)
{
	GnmDataFormat format;
	format.asuint = 0;
	format.surfacefmt = (GnmImageFormat)surface;
	format.chantype = (GnmImgNumFormat)number;
	format.chanx = x;
	format.chany = y;
	format.chanz = z;
	format.chanw = w;
	return format;
}

// Missing components read as 0, alpha as 1, as in Direct3D.
static GnmDataFormat ToGnm(MGVertexElementFormat format)
{
	const GnmChannel X = GNM_CHAN_X, Y = GNM_CHAN_Y, Z = GNM_CHAN_Z, W = GNM_CHAN_W, Zero = GNM_CHAN_CONSTANT0, One = GNM_CHAN_CONSTANT1;
	switch (format)
	{
	default:
	case MGVertexElementFormat::Single: return MakeFormat(GNM_BUF_DATA_FORMAT_32, GNM_BUF_NUM_FORMAT_FLOAT, X, Zero, Zero, One);
	case MGVertexElementFormat::Vector2: return MakeFormat(GNM_BUF_DATA_FORMAT_32_32, GNM_BUF_NUM_FORMAT_FLOAT, X, Y, Zero, One);
	case MGVertexElementFormat::Vector3: return MakeFormat(GNM_BUF_DATA_FORMAT_32_32_32, GNM_BUF_NUM_FORMAT_FLOAT, X, Y, Z, One);
	case MGVertexElementFormat::Vector4: return MakeFormat(GNM_BUF_DATA_FORMAT_32_32_32_32, GNM_BUF_NUM_FORMAT_FLOAT, X, Y, Z, W);
	case MGVertexElementFormat::Color: return MakeFormat(GNM_BUF_DATA_FORMAT_8_8_8_8, GNM_BUF_NUM_FORMAT_UNORM, X, Y, Z, W);
	case MGVertexElementFormat::Byte4: return MakeFormat(GNM_BUF_DATA_FORMAT_8_8_8_8, GNM_BUF_NUM_FORMAT_USCALED, X, Y, Z, W);
	case MGVertexElementFormat::Short2: return MakeFormat(GNM_BUF_DATA_FORMAT_16_16, GNM_BUF_NUM_FORMAT_SSCALED, X, Y, Zero, One);
	case MGVertexElementFormat::Short4: return MakeFormat(GNM_BUF_DATA_FORMAT_16_16_16_16, GNM_BUF_NUM_FORMAT_SSCALED, X, Y, Z, W);
	case MGVertexElementFormat::NormalizedShort2: return MakeFormat(GNM_BUF_DATA_FORMAT_16_16, GNM_BUF_NUM_FORMAT_SNORM, X, Y, Zero, One);
	case MGVertexElementFormat::NormalizedShort4: return MakeFormat(GNM_BUF_DATA_FORMAT_16_16_16_16, GNM_BUF_NUM_FORMAT_SNORM, X, Y, Z, W);
	case MGVertexElementFormat::HalfVector2: return MakeFormat(GNM_BUF_DATA_FORMAT_16_16, GNM_BUF_NUM_FORMAT_FLOAT, X, Y, Zero, One);
	case MGVertexElementFormat::HalfVector4: return MakeFormat(GNM_BUF_DATA_FORMAT_16_16_16_16, GNM_BUF_NUM_FORMAT_FLOAT, X, Y, Z, W);
	}
}

// MonoGame's packed formats store blue in the low bits.
static GnmDataFormat ToGnm(MGSurfaceFormat surface)
{
	const GnmChannel X = GNM_CHAN_X, Y = GNM_CHAN_Y, Z = GNM_CHAN_Z, W = GNM_CHAN_W, Zero = GNM_CHAN_CONSTANT0, One = GNM_CHAN_CONSTANT1;
	switch (surface)
	{
	default:
		mgps4_log("MGG: unsupported surface format %d, using Color\n", (int)surface);
	case MGSurfaceFormat::Color: return MakeFormat(GNM_IMG_DATA_FORMAT_8_8_8_8, GNM_IMG_NUM_FORMAT_UNORM, X, Y, Z, W);
	case MGSurfaceFormat::ColorSRgb: return MakeFormat(GNM_IMG_DATA_FORMAT_8_8_8_8, GNM_IMG_NUM_FORMAT_SRGB, X, Y, Z, W);
	case MGSurfaceFormat::Bgra32: return MakeFormat(GNM_IMG_DATA_FORMAT_8_8_8_8, GNM_IMG_NUM_FORMAT_UNORM, Z, Y, X, W);
	case MGSurfaceFormat::Bgra32SRgb: return MakeFormat(GNM_IMG_DATA_FORMAT_8_8_8_8, GNM_IMG_NUM_FORMAT_SRGB, Z, Y, X, W);
	case MGSurfaceFormat::Bgr32: return MakeFormat(GNM_IMG_DATA_FORMAT_8_8_8_8, GNM_IMG_NUM_FORMAT_UNORM, Z, Y, X, One);
	case MGSurfaceFormat::Bgr565: return MakeFormat(GNM_IMG_DATA_FORMAT_5_6_5, GNM_IMG_NUM_FORMAT_UNORM, Z, Y, X, One);
	case MGSurfaceFormat::Bgra5551: return MakeFormat(GNM_IMG_DATA_FORMAT_1_5_5_5, GNM_IMG_NUM_FORMAT_UNORM, Z, Y, X, W);
	case MGSurfaceFormat::Bgra4444: return MakeFormat(GNM_IMG_DATA_FORMAT_4_4_4_4, GNM_IMG_NUM_FORMAT_UNORM, Z, Y, X, W);
	case MGSurfaceFormat::Alpha8: return MakeFormat(GNM_IMG_DATA_FORMAT_8, GNM_IMG_NUM_FORMAT_UNORM, Zero, Zero, Zero, X);
	case MGSurfaceFormat::Single: return MakeFormat(GNM_IMG_DATA_FORMAT_32, GNM_IMG_NUM_FORMAT_FLOAT, X, Zero, Zero, One);
	case MGSurfaceFormat::Vector2: return MakeFormat(GNM_IMG_DATA_FORMAT_32_32, GNM_IMG_NUM_FORMAT_FLOAT, X, Y, Zero, One);
	case MGSurfaceFormat::Vector4: return MakeFormat(GNM_IMG_DATA_FORMAT_32_32_32_32, GNM_IMG_NUM_FORMAT_FLOAT, X, Y, Z, W);
	case MGSurfaceFormat::HalfVector4:
	case MGSurfaceFormat::HdrBlendable: return MakeFormat(GNM_IMG_DATA_FORMAT_16_16_16_16, GNM_IMG_NUM_FORMAT_FLOAT, X, Y, Z, W);
	case MGSurfaceFormat::Dxt1:
	case MGSurfaceFormat::Dxt1a: return MakeFormat(GNM_IMG_DATA_FORMAT_BC1, GNM_IMG_NUM_FORMAT_UNORM, X, Y, Z, W);
	case MGSurfaceFormat::Dxt1SRgb: return MakeFormat(GNM_IMG_DATA_FORMAT_BC1, GNM_IMG_NUM_FORMAT_SRGB, X, Y, Z, W);
	case MGSurfaceFormat::Dxt3: return MakeFormat(GNM_IMG_DATA_FORMAT_BC2, GNM_IMG_NUM_FORMAT_UNORM, X, Y, Z, W);
	case MGSurfaceFormat::Dxt3SRgb: return MakeFormat(GNM_IMG_DATA_FORMAT_BC2, GNM_IMG_NUM_FORMAT_SRGB, X, Y, Z, W);
	case MGSurfaceFormat::Dxt5: return MakeFormat(GNM_IMG_DATA_FORMAT_BC3, GNM_IMG_NUM_FORMAT_UNORM, X, Y, Z, W);
	case MGSurfaceFormat::Dxt5SRgb: return MakeFormat(GNM_IMG_DATA_FORMAT_BC3, GNM_IMG_NUM_FORMAT_SRGB, X, Y, Z, W);
	}
}


#define QUERY_COUNT_CONTROL (S_028004_PERFECT_ZPASS_COUNTS(1) | S_028004_ZPASS_ENABLE(1) | S_028004_SLICE_EVEN_ENABLE(1) | S_028004_SLICE_ODD_ENABLE(1))

static void SetContextRegister(GnmCommandBuffer* cmd, uint32_t reg, uint32_t value)
{
	cmd->cmdptr[0] = PKT3(PKT3_SET_CONTEXT_REG, 1, 0);
	cmd->cmdptr[1] = (reg - SI_CONTEXT_REG_OFFSET) >> 2;
	cmd->cmdptr[2] = value;
	cmd->cmdptr += 3;
}

static void SetUserDataRegister(GnmCommandBuffer* cmd, GnmShaderStage stage, uint32_t slot, uint32_t value)
{
	uint32_t reg = (stage == GNM_STAGE_PS ? R_00B030_SPI_SHADER_USER_DATA_PS_0 : R_00B130_SPI_SHADER_USER_DATA_VS_0) + slot * 4;
	cmd->cmdptr[0] = PKT3(PKT3_SET_SH_REG, 1, 0);
	cmd->cmdptr[1] = (reg - SI_SH_REG_OFFSET) >> 2;
	cmd->cmdptr[2] = value;
	cmd->cmdptr += 3;
}

static void InvalidateCaches(GnmCommandBuffer* cmd)
{
	cmd->cmdptr[0] = PKT3(PKT3_ACQUIRE_MEM, 5, 0);
	cmd->cmdptr[1] = S_0301F0_TC_ACTION_ENA(1) | S_0301F0_TCL1_ACTION_ENA(1) | S_0301F0_SH_KCACHE_ACTION_ENA(1) |
		S_0301F0_SH_ICACHE_ACTION_ENA(1) | S_0301F0_TC_WB_ACTION_ENA(1);
	cmd->cmdptr[2] = 0xffffffff;
	cmd->cmdptr[3] = 0x000000ff;
	cmd->cmdptr[4] = 0;
	cmd->cmdptr[5] = 0;
	cmd->cmdptr[6] = 0xa;
	cmd->cmdptr += 7;
}

static void Barrier(MGG_GraphicsDevice* device)
{
	uint32_t value = ++device->syncValue;
	sceGnmDrawCmdEventWriteEop(&device->cmd, GNM_CACHE_FLUSH_AND_INV_TS_EVENT, (uint64_t)(uintptr_t)device->syncLabel, GNM_DATA_SEL_SEND_DATA32, value);
	sceGnmDrawCmdWaitMem(&device->cmd, GNM_WAIT_REG_MEM_FUNC_EQUAL, (uint64_t)(uintptr_t)device->syncLabel, value, 0xffffffff);
	InvalidateCaches(&device->cmd);
}

static uint8_t* RingAlloc(MGG_GraphicsDevice* device, uint32_t size, uint32_t align)
{
	FrameSlot* frame = device->frame;
	uint32_t start = (frame->used + align - 1) & ~(align - 1);
	if (start + size > RING_BYTES)
		return nullptr;
	frame->used = start + size;
	return frame->ring + start;
}

static void BeginChunk(MGG_GraphicsDevice* device)
{
	device->chunk = RingAlloc(device, CHUNK_BYTES, 256);
	device->cmd = sceGnmCmdInit(device->chunk, CHUNK_BYTES, nullptr, nullptr);
	sceGnmDrawCmdInitDefaultHardwareState(&device->cmd);
	InvalidateCaches(&device->cmd);
	if (device->chunkWaitsForBackBuffer)
	{
		sceGnmDrawCmdWaitUntilSafeForRendering(&device->cmd, device->videoOut.handle, device->backIndex);
		device->chunkWaitsForBackBuffer = false;
	}
	sceGnmDrawCmdSetNumInstances(&device->cmd, 1);
	GnmDbRenderControl dbControl;
	memset(&dbControl, 0, sizeof(dbControl));
	sceGnmDrawCmdSetDbRenderControl(&device->cmd, &dbControl);
	// The default state stops pass counting; a query open across chunks counts on.
	if (device->query)
		SetContextRegister(&device->cmd, R_028004_DB_COUNT_CONTROL, QUERY_COUNT_CONTROL);
	device->dirty = DirtyAll;
	device->primitive = GNM_PT_NONE;
	device->boundIndexSize = (MGIndexElementSize)-1;
	device->numInstances = 1;
}

static void SubmitChunk(MGG_GraphicsDevice* device, bool flip)
{
	void* dcb[1] = { device->chunk };
	uint32_t dcbBytes[1] = { (uint32_t)((uint8_t*)device->cmd.cmdptr - (uint8_t*)device->chunk) };
	void* ccb[1] = { nullptr };
	uint32_t ccbBytes[1] = { 0 };
	int result = flip
		? sceGnmSubmitAndFlipCommandBuffers(1, dcb, dcbBytes, ccb, ccbBytes, device->videoOut.handle, device->backIndex, GNM_VIDEO_OUT_FLIP_VSYNC, (int64_t)s_frame.load())
		: sceGnmSubmitCommandBuffers(1, dcb, dcbBytes, ccb, ccbBytes);
	if (result != 0)
		mgps4_log("MGG: command buffer submit failed 0x%x\n", result);
}

static void WaitLabel32(volatile uint32_t* label, uint32_t value)
{
	while (*label != value)
		sched_yield();
}

static void SyncGpu(MGG_GraphicsDevice* device)
{
	Barrier(device);
	uint32_t value = ++device->syncValue;
	sceGnmDrawCmdEventWriteEop(&device->cmd, GNM_CACHE_FLUSH_TS, (uint64_t)(uintptr_t)device->syncLabel, GNM_DATA_SEL_SEND_DATA32, value);
	SubmitChunk(device, false);
	WaitLabel32(device->syncLabel, value);
	device->syncedValue = value;
	BeginChunk(device);
}

static void MarkUsed(MGG_GraphicsDevice* device, MGG_Texture* texture)
{
	texture->usedFrame = s_frame.load() + 1;
	texture->usedChunk = device->syncValue;
}

static bool UseDone(MGG_GraphicsDevice* device, uint64_t usedFrame, uint32_t usedChunk, bool wait)
{
	if (usedFrame == 0)
		return true;
	uint64_t frame = usedFrame - 1;
	if (frame == s_frame.load() && t_renderThread && device->frameStarted)
	{
		if (device->syncedValue > usedChunk)
			return true;
		if (!wait)
			return false;
		SyncGpu(device);
		return true;
	}
	// Other threads wait for the frame the render thread recorded the use in to be presented and finished.
	while (*device->frames[frame % FRAME_COUNT].label < frame + 1)
	{
		if (!wait)
			return false;
		sched_yield();
	}
	return true;
}

static void WaitTextureIdle(MGG_GraphicsDevice* device, MGG_Texture* texture)
{
	UseDone(device, texture->usedFrame, texture->usedChunk, true);
}

static void StartFrame(MGG_GraphicsDevice* device)
{
	if (device->frameStarted)
		return;
	uint64_t frame = s_frame.load();
	FrameSlot* slot = &device->frames[frame % FRAME_COUNT];
	if (frame >= FRAME_COUNT)
	{
		while (*slot->label < frame - FRAME_COUNT + 1)
			sched_yield();
		FreeCompleted(frame - FRAME_COUNT);
	}
	device->frame = slot;
	slot->used = 0;
	device->ringEpoch++;
	device->backIndex = (uint32_t)(frame % FRAME_COUNT);
	device->frameStarted = true;
	device->chunkWaitsForBackBuffer = true;
	BeginChunk(device);
}

static void Reserve(MGG_GraphicsDevice* device, uint32_t ringBytes)
{
	StartFrame(device);
	if (device->frame->used + ringBytes + CHUNK_BYTES + 4096 > RING_BYTES)
	{
		SyncGpu(device);
		device->frame->used = 0;
		device->ringEpoch++;
		uint8_t* chunk = (uint8_t*)device->chunk;
		// The new chunk was taken from the old ring contents; move it to the start of the emptied ring.
		uint32_t used = (uint32_t)((uint8_t*)device->cmd.cmdptr - chunk);
		device->chunk = RingAlloc(device, CHUNK_BYTES, 256);
		memmove(device->chunk, chunk, used);
		device->cmd = sceGnmCmdInit(device->chunk, CHUNK_BYTES, nullptr, nullptr);
		device->cmd.cmdptr += used / 4;
	}
	if (device->cmd.endptr - device->cmd.cmdptr < CHUNK_RESERVE_DWORDS)
	{
		SubmitChunk(device, false);
		BeginChunk(device);
	}
}


static uint64_t AlignUp(uint64_t value, uint64_t align)
{
	return (value + align - 1) / align * align;
}

static GnmTileMode LinearTiling()
{
	return GNM_TM_DISPLAY_LINEAR_ALIGNED;
}

static void ComputeLevels(MGG_Texture* texture)
{
	GpaTextureInfo info = sceGnmTexBuildInfo(&texture->texture);
	texture->levelOffsets.resize(texture->faces * texture->levels);
	texture->levelPitches.resize(texture->faces * texture->levels);
	for (int face = 0; face < texture->faces; face++)
	{
		for (int level = 0; level < texture->levels; level++)
		{
			uint64_t size = 0, offset = 0;
			sceGpaComputeSurfaceSizeOffset(&size, &offset, &info, level, face);
			GpaTilingParams tiling;
			GpaSurfaceInfo surface;
			memset(&surface, 0, sizeof(surface));
			sceGpaTpInit(&tiling, &info, level, face);
			sceGpaComputeSurfaceInfo(&surface, &tiling);
			texture->levelOffsets[face * texture->levels + level] = offset;
			// Pitches count texels, also for BC formats, whose element is a 4x4 block; level 0 takes the one the GPU reads.
			uint32_t pitch = level == 0 ? sceGnmTexGetPitch(&texture->texture) : surface.pitch;
			texture->levelPitches[face * texture->levels + level] = pitch / sceGnmDfGetTexelsPerElementWide(texture->format) * texture->elementBytes;
		}
	}
}

static MGG_Texture* NewTexture(MGTextureType type, MGSurfaceFormat format, mgint width, mgint height, mgint mipmaps, uint32_t pitch)
{
	auto texture = new MGG_Texture();
	texture->type = type;
	texture->format = ToGnm(format);
	texture->width = width;
	texture->height = height;
	texture->levels = std::max(1, mipmaps);
	texture->faces = type == MGTextureType::Cube ? 6 : 1;
	texture->compressed = sceGnmDfIsBlockCompressed(texture->format);
	texture->elementBytes = sceGnmDfGetTotalBytesPerElement(texture->format);
	if (type == MGTextureType::_3D)
		mgps4_log("MGG: 3D textures are not supported\n");

	GnmTextureCreateInfo info;
	memset(&info, 0, sizeof(info));
	info.format = texture->format;
	info.texturetype = type == MGTextureType::Cube ? GNM_TEXTURE_CUBEMAP : GNM_TEXTURE_2D;
	info.width = width;
	info.height = height;
	info.depth = 1;
	info.pitch = width;
	info.nummiplevels = texture->levels;
	info.numslices = 1;
	info.numfragments = 0;
	info.tilemodehint = LinearTiling();
	info.mingpumode = GNM_GPU_BASE;
	GnmError error = sceGnmCreateTexture(&texture->texture, &info);
	if (error != GNM_ERROR_OK)
		mgps4_log("MGG: texture %dx%d format %d failed 0x%x\n", width, height, (int)format, error);
	// Linear textures get their pitch from the width; one over a render target must read rows at the target's pitch.
	if (pitch)
		sceGnmTexSetPitch(&texture->texture, pitch);
	uint64_t size = 0;
	uint32_t align = 0;
	sceGnmTexCalcByteSize(&size, &align, &texture->texture);
	if (pitch)
		size = std::max<uint64_t>(size, (uint64_t)pitch * height * texture->elementBytes);
	texture->memory = GpuAlloc(size, align);
	if (texture->memory.address)
		memset(texture->memory.address, 0, size);
	sceGnmTexSetBaseAddress(&texture->texture, texture->memory.address);
	sceGnmTexSetMemoryType(&texture->texture, GNM_MEMORY_READONLY, false);
	ComputeLevels(texture);
	return texture;
}

static bool CreateDepthTarget(MGG_Texture* texture, MGDepthFormat format)
{
	texture->hasStencil = format == MGDepthFormat::Depth24Stencil8;
	GnmZFormat zFormat = format == MGDepthFormat::Depth16 ? GNM_Z_16 : GNM_Z_32_FLOAT;
	GpaSurfaceProperties properties;
	memset(&properties, 0, sizeof(properties));
	if (sceGpaFindOptimalSurface(&properties, texture->hasStencil ? GPA_SURFACE_DEPTHSTENCIL : GPA_SURFACE_DEPTH,
		zFormat == GNM_Z_16 ? 16 : 32, 1, false, GNM_GPU_BASE) != GPA_ERR_OK)
		return false;
	GnmDepthRenderTargetCreateInfo info;
	memset(&info, 0, sizeof(info));
	info.width = texture->width;
	info.height = texture->height;
	info.pitch = texture->width;
	info.numslices = 1;
	info.zfmt = zFormat;
	info.stencilfmt = texture->hasStencil ? GNM_STENCIL_8 : GNM_STENCIL_INVALID;
	info.tilemodehint = properties.tilemode;
	info.mingpumode = GNM_GPU_BASE;
	info.numfragments = 1;
	if (sceGnmCreateDepthRenderTarget(&texture->depth, &info) != GNM_ERROR_OK)
		return false;
	uint64_t size = 0, stencilOffset = 0;
	uint32_t align = 0;
	sceGnmDrtCalcByteSize(&size, &align, &texture->depth);
	texture->depthMemory = GpuAlloc(size, align);
	if (texture->depthMemory.address == nullptr)
		return false;
	texture->depthBytes = (uint32_t)size;
	texture->stencilOffset = (uint32_t)size;
	sceGnmDrtSetZReadAddress(&texture->depth, texture->depthMemory.address);
	sceGnmDrtSetZWriteAddress(&texture->depth, texture->depthMemory.address);
	if (texture->hasStencil)
	{
		sceGnmDrtCalcStencilByteOffset(&stencilOffset, &texture->depth);
		texture->stencilOffset = (uint32_t)stencilOffset;
		sceGnmDrtSetStencilReadAddress(&texture->depth, texture->depthMemory.address + stencilOffset);
		sceGnmDrtSetStencilWriteAddress(&texture->depth, texture->depthMemory.address + stencilOffset);
	}
	texture->hasDepth = true;
	return true;
}

static uint8_t* MapRings(size_t size, off_t& physical)
{
	physical = 0;
	if (sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), size, 2 << 20, GNM_DIRECT_MEMORY_TYPE_WC_GARLIC, &physical) != 0)
		return nullptr;
	for (uint64_t offset = 0; offset + size <= (4ull << 30); offset += 256ull << 20)
	{
		void* address = (void*)((DESCRIPTOR_ADDRESS_HIGH << 32) + offset);
		if (sceKernelMapDirectMemory(&address, size, GNM_PROT_CPU_GPU_RW, ORBIS_MAP_FIXED | ORBIS_MAP_NO_OVERWRITE, physical, 2 << 20) == 0)
			return (uint8_t*)address;
	}
	sceKernelReleaseDirectMemory(physical, size);
	return nullptr;
}


void MGG_EffectResource_GetBytecode(const char* name, mgbyte*& bytecode, mgint& size)
{
	bytecode = nullptr;
	size = 0;

#define EFFECT(effect) \
	if (strcmp(name, #effect) == 0) \
	{ \
		bytecode = effect##_ps4_mgfxo; \
		size = effect##_ps4_mgfxo_len; \
		return; \
	}
	EFFECT(AlphaTestEffect)
	EFFECT(BasicEffect)
	EFFECT(DualTextureEffect)
	EFFECT(EnvironmentMapEffect)
	EFFECT(SkinnedEffect)
	EFFECT(SpriteEffect)
#undef EFFECT
	mgps4_log("MGG: no PlayStation 4 build of effect %s\n", name);
}

MGG_GraphicsSystem* MGG_GraphicsSystem_Create()
{
	mgps4_system_init();
	return new MGG_GraphicsSystem();
}

void MGG_GraphicsSystem_Destroy(MGG_GraphicsSystem* system)
{
	delete system;
}

MGG_GraphicsAdapter* MGG_GraphicsAdapter_Get(MGG_GraphicsSystem* system, mgint index)
{
	return index == 0 ? &s_adapter : nullptr;
}

void MGG_GraphicsAdapter_GetInfo(MGG_GraphicsAdapter* adapter, MGG_GraphicsAdaptor_Info& info)
{
	static const char DeviceName[] = "GNM";
	static const char Description[] = "PlayStation 4 GPU (GNM)";
	info.DeviceName = (void*)DeviceName;
	info.Description = (void*)Description;
	info.DeviceId = 0;
	info.Revision = 0;
	info.VendorId = 0;
	info.SubSystemId = 0;
	info.MonitorHandle = nullptr;
	info.DisplayModes = &adapter->mode;
	info.DisplayModeCount = 1;
	info.CurrentDisplayMode = adapter->mode;
}

// VideoOut scales its registered buffers to the output, so the back buffers can be any size the game asks for.
static void OpenBackBuffers(MGG_GraphicsDevice* device, mgint width, mgint height)
{
	GnmVideoOutCreateInfo videoInfo;
	sceGnmVideoOutInitDefaultCreateInfo(&videoInfo, width, height);
	videoInfo.numbuffers = FRAME_COUNT;
	GnmError error = sceGnmVideoOutOpen(&device->videoOut, &videoInfo);
	if (error != GNM_ERROR_OK)
	{
		mgps4_log("MGG: VideoOut open %dx%d failed at step %u (0x%x)\n", width, height, device->videoOut.last_error_stage, device->videoOut.last_error_code);
		MG_GENERATE_TRAP();
	}
	for (int i = 0; i < FRAME_COUNT; i++)
	{
		uint64_t size = 0;
		uint32_t align = 0;
		sceGnmRtCreateColorTarget(&device->backTargets[i], sceGnmVideoOutGetBuffer(&device->videoOut, i), GNM_FMT_R8G8B8A8_UNORM,
			width, height, 1, 1, 1, LinearTiling(), GNM_GPU_BASE, &size, &align);
		// The colour buffer covers pitch x height; the size helper pads the padded pitch again.
		device->backBytes = sceGnmRtGetPitch(&device->backTargets[i]) * (uint32_t)height * 4;
		if (sceGnmRtGetPitch(&device->backTargets[i]) != device->videoOut.pitch)
			mgps4_log("MGG: back buffer pitch %u, VideoOut pitch %u\n", sceGnmRtGetPitch(&device->backTargets[i]), device->videoOut.pitch);
	}
	device->backWidth = width;
	device->backHeight = height;
}

static void WaitGpuIdle(MGG_GraphicsDevice* device)
{
	uint64_t frame = s_frame.load();
	for (uint64_t f = frame > FRAME_COUNT ? frame - FRAME_COUNT : 0; f < frame; f++)
		while (*device->frames[f % FRAME_COUNT].label < f + 1)
			sched_yield();
}

MGG_GraphicsDevice* MGG_GraphicsDevice_Create(MGG_GraphicsSystem* system, MGG_GraphicsAdapter* adapter)
{
	t_renderThread = true;
	auto device = new MGG_GraphicsDevice();
	OpenBackBuffers(device, PS4_WIDTH, PS4_HEIGHT);

	size_t labelBytes = 64 * 1024;
	device->ringsBytes = labelBytes + (size_t)RING_BYTES * FRAME_COUNT;
	uint8_t* rings = MapRings(device->ringsBytes, device->ringsPhysical);
	device->rings = rings;
	if (rings == nullptr)
	{
		mgps4_log("MGG: no GPU memory in the descriptor window 0x%llx00000000\n", (unsigned long long)DESCRIPTOR_ADDRESS_HIGH);
		MG_GENERATE_TRAP();
	}
	memset(rings, 0, labelBytes);
	device->syncLabel = (volatile uint32_t*)(rings + 64);
	for (int i = 0; i < FRAME_COUNT; i++)
	{
		device->frames[i].label = (volatile uint64_t*)(rings + i * 8);
		device->frames[i].ring = rings + labelBytes + (size_t)RING_BYTES * i;
		device->frames[i].used = 0;
	}

	device->blank = NewTexture(MGTextureType::_2D, MGSurfaceFormat::Color, 1, 1, 1, 0);
	MGG_SamplerState_Info samplerInfo;
	memset(&samplerInfo, 0, sizeof(samplerInfo));
	samplerInfo.AddressU = samplerInfo.AddressV = samplerInfo.AddressW = MGTextureAddressMode::Clamp;
	samplerInfo.Filter = MGTextureFilter::Linear;
	device->defaultSampler = MGG_SamplerState_Create(device, &samplerInfo);
	return device;
}

void MGG_GraphicsDevice_Destroy(MGG_GraphicsDevice* device)
{
	assert(device != nullptr);

	WaitGpuIdle(device);
	sceGnmVideoOutClose(&device->videoOut);

	FlushPending(device);
	DestroyTexture(nullptr, device->blank);
	if (device->backDepth)
		DestroyTexture(nullptr, device->backDepth);
	delete device->defaultSampler;

	pthread_mutex_lock(&s_poolLock);
	for (auto& block : s_blocks)
		sceGnmDirectMemoryRelease(&block.direct);
	s_blocks.clear();
	s_freeLater.clear();
	pthread_mutex_unlock(&s_poolLock);
	sceKernelMunmap(device->rings, device->ringsBytes);
	sceKernelReleaseDirectMemory(device->ringsPhysical, device->ringsBytes);
	delete device;
}

void MGG_GraphicsDevice_GetCaps(MGG_GraphicsDevice* device, MGG_GraphicsDevice_Caps& caps)
{
	assert(device != nullptr);
	caps.MaxTextureSlots = MAX_TEXTURE_SLOTS;
	caps.MaxVertexTextureSlots = MAX_TEXTURE_SLOTS;
	caps.MaxVertexBufferSlots = MAX_VERTEX_BUFFERS;
	caps.ShaderProfile = PS4_SHADER_PROFILE;
}

void MGG_GraphicsDevice_ResizeSwapchain(MGG_GraphicsDevice* device, void* nativeWindowHandle, mgint width, mgint height, MGSurfaceFormat color, MGDepthFormat depth)
{
	assert(device != nullptr);

	if (width <= 0 || height <= 0)
	{
		width = device->backWidth;
		height = device->backHeight;
	}
	bool resize = width != device->backWidth || height != device->backHeight;
	if (resize)
	{
		// Work recorded for the old buffers runs first; the frame goes on in the new ones.
		if (device->frameStarted)
			SyncGpu(device);
		WaitGpuIdle(device);
		sceGnmVideoOutClose(&device->videoOut);
		OpenBackBuffers(device, width, height);
		device->chunkWaitsForBackBuffer = device->frameStarted;
		device->dirty |= DirtyTarget | DirtyViewport | DirtyScissor;
	}
	if (device->backDepth && (resize || depth == MGDepthFormat::None))
	{
		DestroyTexture(nullptr, device->backDepth);
		device->backDepth = nullptr;
		device->dirty |= DirtyTarget;
	}
	if (depth != MGDepthFormat::None && device->backDepth == nullptr)
	{
		// The back buffers share one depth buffer: frames run one after another on the GPU.
		device->backDepth = new MGG_Texture();
		device->backDepth->width = width;
		device->backDepth->height = height;
		if (!CreateDepthTarget(device->backDepth, depth))
			mgps4_log("MGG: back buffer depth %dx%d failed\n", width, height);
		device->dirty |= DirtyTarget;
	}
}

mgint MGG_GraphicsDevice_BeginFrame(MGG_GraphicsDevice* device)
{
	assert(device != nullptr);
	FlushPending(device);
	StartFrame(device);
	return (mgint)(s_frame.load() % FRAME_COUNT);
}

static GnmRenderTarget* CurrentTarget(MGG_GraphicsDevice* device, mgint& width, mgint& height, uint32_t& bytes)
{
	if (device->targets[0])
	{
		width = device->targets[0]->width;
		height = device->targets[0]->height;
		bytes = device->targets[0]->targetBytes;
		return &device->targets[0]->target;
	}
	width = device->backWidth;
	height = device->backHeight;
	bytes = device->backBytes;
	return &device->backTargets[device->backIndex];
}

static MGG_Texture* CurrentDepth(MGG_GraphicsDevice* device)
{
	MGG_Texture* owner = device->targets[0] ? device->targets[0] : device->backDepth;
	return owner && owner->hasDepth ? owner : nullptr;
}

static uint32_t Unorm(float value, int bits)
{
	float clamped = value < 0 ? 0 : value > 1 ? 1 : value;
	return (uint32_t)(clamped * ((1 << bits) - 1) + 0.5f);
}

static uint32_t PackColor(GnmDataFormat format, const Vector4& color)
{
	uint32_t r = Unorm(color.X, 8), g = Unorm(color.Y, 8), b = Unorm(color.Z, 8), a = Unorm(color.W, 8);
	switch (format.surfacefmt)
	{
	case GNM_IMG_DATA_FORMAT_5_6_5:
	{
		uint32_t value = Unorm(color.Z, 5) | Unorm(color.Y, 6) << 5 | Unorm(color.X, 5) << 11;
		return value | value << 16;
	}
	case GNM_IMG_DATA_FORMAT_4_4_4_4:
	{
		uint32_t value = Unorm(color.Z, 4) | Unorm(color.Y, 4) << 4 | Unorm(color.X, 4) << 8 | Unorm(color.W, 4) << 12;
		return value | value << 16;
	}
	case GNM_IMG_DATA_FORMAT_1_5_5_5:
	{
		uint32_t value = Unorm(color.Z, 5) | Unorm(color.Y, 5) << 5 | Unorm(color.X, 5) << 10 | Unorm(color.W, 1) << 15;
		return value | value << 16;
	}
	default:
		return format.chanx == GNM_CHAN_Z ? b | g << 8 | r << 16 | a << 24 : r | g << 8 | b << 16 | a << 24;
	}
}

void MGG_GraphicsDevice_Clear(MGG_GraphicsDevice* device, MGClearOptions options, Vector4& color, mgfloat depth, mgint stencil)
{
	assert(device != nullptr);
	Reserve(device, 0);

	// A clear fills the whole target, ignoring the viewport, scissor and write masks, as in Direct3D.
	Barrier(device);
	mgint width, height;
	uint32_t bytes;
	GnmRenderTarget* target = CurrentTarget(device, width, height, bytes);
	if (((int)options & (int)MGClearOptions::Target) != 0)
	{
		GnmDataFormat format = device->targets[0] ? device->targets[0]->format : GNM_FMT_R8G8B8A8_UNORM;
		sceGnmDrawCmdFillMemory(&device->cmd, (uint64_t)(uintptr_t)sceGnmRtGetBaseAddr(target), bytes & ~3u, PackColor(format, color));
		for (int i = 1; i < MAX_TARGETS; i++)
			if (device->targets[i])
				sceGnmDrawCmdFillMemory(&device->cmd, (uint64_t)(uintptr_t)device->targets[i]->memory.address,
					device->targets[i]->targetBytes & ~3u, PackColor(device->targets[i]->format, color));
	}
	MGG_Texture* depthTarget = CurrentDepth(device);
	if (depthTarget && ((int)options & (int)MGClearOptions::DepthBuffer) != 0)
	{
		uint32_t value;
		if (depthTarget->depth.zinfo.format == GNM_Z_16)
			value = Unorm(depth, 16) | Unorm(depth, 16) << 16;
		else
			memcpy(&value, &depth, 4);
		sceGnmDrawCmdFillMemory(&device->cmd, (uint64_t)(uintptr_t)depthTarget->depthMemory.address, depthTarget->stencilOffset & ~3u, value);
	}
	if (depthTarget && depthTarget->hasStencil && ((int)options & (int)MGClearOptions::Stencil) != 0)
		sceGnmDrawCmdFillMemory(&device->cmd, (uint64_t)(uintptr_t)(depthTarget->depthMemory.address + depthTarget->stencilOffset),
			(depthTarget->depthBytes - depthTarget->stencilOffset) & ~3u, (stencil & 0xFF) * 0x01010101u);
	InvalidateCaches(&device->cmd);
}

void MGG_GraphicsDevice_Present(MGG_GraphicsDevice* device, mgint currentFrame, mgint syncInterval)
{
	assert(device != nullptr);
	Reserve(device, 0);

	uint64_t frame = s_frame.load();
	sceGnmDrawCmdEventWriteEop(&device->cmd, GNM_CACHE_FLUSH_AND_INV_TS_EVENT, (uint64_t)(uintptr_t)device->frame->label, GNM_DATA_SEL_SEND_DATA64, frame + 1);
	// Submit-and-flip refuses a DCB that does not end with Gnm's prepareFlip: a 64-dword NOP tagged 0x68750777 the driver fills in.
	while (((uint8_t*)device->cmd.cmdptr - (uint8_t*)device->chunk) % 32)
		*device->cmd.cmdptr++ = 0xFFFF1000;
	device->cmd.cmdptr[0] = PKT3(PKT3_NOP, 62, 0);
	device->cmd.cmdptr[1] = 0x68750777;
	memset(device->cmd.cmdptr + 2, 0, 62 * 4);
	device->cmd.cmdptr += 64;
	SubmitChunk(device, true);
	sceGnmSubmitDone();
	s_frame.store(frame + 1);
	device->frameStarted = false;
}

void MGG_GraphicsDevice_SetBlendState(MGG_GraphicsDevice* device, MGG_BlendState* state, mgfloat factorR, mgfloat factorG, mgfloat factorB, mgfloat factorA)
{
	assert(device != nullptr);
	device->blend = state;
	device->blendFactor[0] = factorR;
	device->blendFactor[1] = factorG;
	device->blendFactor[2] = factorB;
	device->blendFactor[3] = factorA;
	device->dirty |= DirtyBlend;
}

void MGG_GraphicsDevice_SetDepthStencilState(MGG_GraphicsDevice* device, MGG_DepthStencilState* state)
{
	assert(device != nullptr);
	device->depthStencil = state;
	device->dirty |= DirtyDepthStencil;
}

void MGG_GraphicsDevice_SetRasterizerState(MGG_GraphicsDevice* device, MGG_RasterizerState* state)
{
	assert(device != nullptr);
	device->rasterizer = state;
	device->dirty |= DirtyRasterizer | DirtyScissor;
}

void MGG_GraphicsDevice_GetTitleSafeArea(mgint& x, mgint& y, mgint& width, mgint& height)
{
	x = 0;
	y = 0;
	width = PS4_WIDTH;
	height = PS4_HEIGHT;
}

void MGG_GraphicsDevice_SetViewport(MGG_GraphicsDevice* device, mgint x, mgint y, mgint width, mgint height, mgfloat minDepth, mgfloat maxDepth)
{
	assert(device != nullptr);
	device->viewport[0] = x;
	device->viewport[1] = y;
	device->viewport[2] = width;
	device->viewport[3] = height;
	device->depthRange[0] = minDepth;
	device->depthRange[1] = maxDepth;
	device->dirty |= DirtyViewport;
}

void MGG_GraphicsDevice_SetScissorRectangle(MGG_GraphicsDevice* device, mgint x, mgint y, mgint width, mgint height)
{
	assert(device != nullptr);
	device->scissor[0] = x;
	device->scissor[1] = y;
	device->scissor[2] = width;
	device->scissor[3] = height;
	device->dirty |= DirtyScissor;
}

void MGG_GraphicsDevice_SetRenderTargets(MGG_GraphicsDevice* device, MGG_Texture** targets, mgint count)
{
	assert(device != nullptr);

	MGG_Texture* bound[MAX_TARGETS] = {};
	for (int i = 0; i < count && i < MAX_TARGETS; i++)
		bound[i] = targets[i];
	if (memcmp(bound, device->targets, sizeof(bound)) == 0)
		return;
	Reserve(device, 0);
	// The targets just left may be sampled next.
	Barrier(device);
	memcpy(device->targets, bound, sizeof(bound));
	device->dirty |= DirtyTarget | DirtyViewport | DirtyScissor;
}

void MGG_GraphicsDevice_SetConstantBuffer(MGG_GraphicsDevice* device, MGShaderStage stage, mgint slot, MGG_Buffer* buffer)
{
	assert(device != nullptr);
	assert(slot >= 0 && slot < MAX_CONSTANT_SLOTS);
	device->cbuffers[(int)stage][slot] = buffer;
	device->dirty |= stage == MGShaderStage::Vertex ? DirtyVertexTable : DirtyPixelTable;
}

void MGG_GraphicsDevice_SetTexture(MGG_GraphicsDevice* device, MGShaderStage stage, mgint slot, MGG_Texture* texture)
{
	assert(device != nullptr);
	assert(slot >= 0 && slot < MAX_TEXTURE_SLOTS);
	device->textures[(int)stage][slot] = texture;
	device->dirty |= stage == MGShaderStage::Vertex ? DirtyVertexTable : DirtyPixelTable;
}

void MGG_GraphicsDevice_SetSamplerState(MGG_GraphicsDevice* device, MGShaderStage stage, mgint slot, MGG_SamplerState* state)
{
	assert(device != nullptr);
	assert(slot >= 0 && slot < MAX_TEXTURE_SLOTS);
	device->samplers[(int)stage][slot] = state;
	device->dirty |= stage == MGShaderStage::Vertex ? DirtyVertexTable : DirtyPixelTable;
}

void MGG_GraphicsDevice_SetIndexBuffer(MGG_GraphicsDevice* device, MGIndexElementSize size, MGG_Buffer* buffer)
{
	assert(device != nullptr);
	device->indexBuffer = buffer;
	device->indexSize = size;
}

void MGG_GraphicsDevice_SetVertexBuffer(MGG_GraphicsDevice* device, mgint slot, MGG_Buffer* buffer, mgint vertexOffset)
{
	assert(device != nullptr);
	assert(slot >= 0 && slot < MAX_VERTEX_BUFFERS);
	device->vertexBuffers[slot] = buffer;
	device->vertexOffsets[slot] = vertexOffset;
}

void MGG_GraphicsDevice_SetShader(MGG_GraphicsDevice* device, MGShaderStage stage, MGG_Shader* shader)
{
	assert(device != nullptr);
	if (device->shaders[(int)stage] == shader)
		return;
	device->shaders[(int)stage] = shader;
	device->dirty |= DirtyShaders | (stage == MGShaderStage::Vertex ? DirtyVertexTable : DirtyPixelTable);
}

void MGG_GraphicsDevice_SetInputLayout(MGG_GraphicsDevice* device, MGG_InputLayout* layout)
{
	assert(device != nullptr);
	device->layout = layout;
}

static uint8_t* BufferRange(MGG_GraphicsDevice* device, MGG_Buffer* buffer, mgint first, mgint count)
{
	uint32_t version = buffer->version;
	buffer->drawn = true;
	if (buffer->drawnVersion != version)
	{
		buffer->drawnVersion = version;
		buffer->drawsOfVersion = 0;
	}
	buffer->drawsOfVersion++;
	if (!buffer->dynamic || buffer->drawsOfVersion > 2)
	{
		if (buffer->gpuVersion != version)
		{
			FreeLater(buffer->gpu);
			buffer->gpu = GpuAlloc(buffer->data.size(), 256);
			if (buffer->gpu.address)
				memcpy(buffer->gpu.address, buffer->data.data(), buffer->data.size());
			buffer->gpuVersion = version;
		}
		if (buffer->gpu.address)
			return buffer->gpu.address + first;
	}
	uint8_t* address = RingAlloc(device, (uint32_t)count, 16);
	memcpy(address, buffer->data.data() + first, count);
	return address;
}

static uint32_t StreamBytes(MGG_GraphicsDevice* device, mgint baseVertex, mgint vertexCount, mgint instanceCount, uint32_t indexBytes)
{
	uint32_t bytes = indexBytes + 16 * 1024;
	auto layout = device->layout;
	for (int slot = 0; layout && slot < (int)layout->strides.size() && slot < MAX_VERTEX_BUFFERS; slot++)
		if (device->vertexBuffers[slot])
			bytes += (uint32_t)(std::max(vertexCount, instanceCount) * layout->strides[slot]) + 16;
	for (int stage = 0; stage < (int)MGShaderStage::Count; stage++)
		if (device->cbuffers[stage][0])
			bytes += (uint32_t)device->cbuffers[stage][0]->data.size() + 256;
	return bytes;
}

static void ApplyTable(MGG_GraphicsDevice* device, MGShaderStage stage, GnmShaderStage gnmStage)
{
	auto shader = device->shaders[(int)stage];
	int s = (int)stage;
	int bindings = shader->textureMask ? 2 * (31 - __builtin_clz(shader->textureMask)) + 3 : shader->cbufferCount;
	if (bindings == 0)
		return;
	uint8_t* table = RingAlloc(device, bindings * BINDING_STRIDE, 256);

	auto cbuffer = device->cbuffers[s][0];
	if (shader->cbufferCount > 0 && cbuffer)
	{
		if (device->uploaded[s] != cbuffer || device->uploadedVersion[s] != cbuffer->version || device->uploadedEpoch[s] != device->ringEpoch)
		{
			device->uploadedAddress[s] = RingAlloc(device, (uint32_t)cbuffer->data.size(), 256);
			memcpy(device->uploadedAddress[s], cbuffer->data.data(), cbuffer->data.size());
			device->uploaded[s] = cbuffer;
			device->uploadedVersion[s] = cbuffer->version;
			device->uploadedEpoch[s] = device->ringEpoch;
		}
		GnmBuffer constants = sceGnmCreateConstBuffer(device->uploadedAddress[s], (uint32_t)cbuffer->data.size());
		memcpy(table, &constants, sizeof(constants));
	}
	for (int slot = 0; slot < MAX_TEXTURE_SLOTS; slot++)
	{
		if ((shader->textureMask & (1u << slot)) == 0)
			continue;
		auto texture = device->textures[s][slot] ? device->textures[s][slot] : device->blank;
		auto sampler = device->samplers[s][slot] ? device->samplers[s][slot] : device->defaultSampler;
		memcpy(table + (2 * slot + 1) * BINDING_STRIDE, &texture->texture, sizeof(GnmTexture));
		MarkUsed(device, texture);
		memcpy(table + (2 * slot + 2) * BINDING_STRIDE, &sampler->sampler, sizeof(GnmSampler));
	}
	for (auto& usage : shader->usages)
		if (usage.usagetype == GNM_SHINPUTUSAGE_PTR_INDIRECTRESOURCETABLE)
			SetUserDataRegister(&device->cmd, gnmStage, usage.startregister, (uint32_t)(uintptr_t)table);
}

static bool CreateFetch(MGG_Shader* shader, const GnmFetchShaderInstancingMode* modes, GpuMemory& fetch, GnmVsStageRegisters& regs)
{
	GnmFetchShaderCreateInfo info;
	memset(&info, 0, sizeof(info));
	info.regs = &shader->compiledRegs;
	info.inputusages = shader->usages.data();
	info.numinputusages = (uint32_t)shader->usages.size();
	info.vtxinputs = shader->inputs.data();
	info.numvtxinputs = (uint32_t)shader->inputs.size();
	info.instancedata = modes;
	info.numinstancedata = modes ? (uint32_t)shader->inputs.size() : 0;
	uint32_t size = 0;
	GnmFetchShaderResults results;
	regs = shader->compiledRegs;
	sceGnmVsRegsSetAddress(&regs, shader->code.address);
	if (sceGnmFetchShaderCalcSize(&size, &info) != GNM_ERROR_OK || (fetch = GpuAlloc(size, 256)).address == nullptr ||
		sceGnmCreateFetchShader(fetch.address, size, &info, &results) != GNM_ERROR_OK)
	{
		mgps4_log("MGG: fetch shader for %zu inputs failed\n", shader->inputs.size());
		return false;
	}
	sceGnmVsRegsSetFetchShaderModifier(&regs, &results);
	return true;
}

static FetchVariant* InstancedFetch(MGG_Shader* shader, MGG_InputLayout* layout)
{
	std::vector<GnmFetchShaderInstancingMode> modes(shader->inputs.size(), GNM_FETCH_MODE_VERTEXINDEX);
	for (size_t i = 0; i < modes.size() && i < layout->modes.size(); i++)
		modes[i] = layout->modes[i];
	for (auto& variant : shader->instancedFetches)
		if (variant.modes == modes)
			return variant.fetch.address ? &variant : nullptr;
	shader->instancedFetches.emplace_back();
	auto& variant = shader->instancedFetches.back();
	variant.modes = modes;
	if (!CreateFetch(shader, modes.data(), variant.fetch, variant.vsRegs))
		return nullptr;
	return &variant;
}

static void ApplyState(MGG_GraphicsDevice* device, mgint baseVertex, mgint vertexCount, mgint instanceCount, uint32_t indexBytes)
{
	FlushPending(device);
	Reserve(device, StreamBytes(device, baseVertex, vertexCount, instanceCount, indexBytes));
	auto cmd = &device->cmd;
	auto vertex = device->shaders[(int)MGShaderStage::Vertex];
	auto pixel = device->shaders[(int)MGShaderStage::Pixel];
	mgint width, height;
	uint32_t bytes;
	GnmRenderTarget* target = CurrentTarget(device, width, height, bytes);

	if (device->dirty & DirtyTarget)
	{
		sceGnmDrawCmdSetRenderTarget(cmd, 0, target);
		for (int i = 0; i < MAX_TARGETS; i++)
		{
			if (device->targets[i])
				MarkUsed(device, device->targets[i]);
			if (i > 0)
				sceGnmDrawCmdSetRenderTarget(cmd, i, device->targets[i] ? &device->targets[i]->target : nullptr);
		}
		MGG_Texture* depth = CurrentDepth(device);
		sceGnmDrawCmdSetDepthRenderTarget(cmd, depth ? &depth->depth : nullptr);
	}

	if (device->dirty & DirtyViewport)
	{
		float x = (float)device->viewport[0], y = (float)device->viewport[1], w = (float)device->viewport[2], h = (float)device->viewport[3];
		GnmSetViewportInfo viewport;
		viewport.dmin = std::min(device->depthRange[0], device->depthRange[1]);
		viewport.dmax = std::max(device->depthRange[0], device->depthRange[1]);
		viewport.scale[0] = w * 0.5f;
		viewport.scale[1] = -h * 0.5f;
		viewport.scale[2] = device->depthRange[1] - device->depthRange[0];
		viewport.offset[0] = x + w * 0.5f;
		viewport.offset[1] = y + h * 0.5f;
		viewport.offset[2] = device->depthRange[0];
		sceGnmDrawCmdSetViewport(cmd, 0, &viewport);
		GnmViewportTransformControl transform;
		memset(&transform, 0, sizeof(transform));
		transform.scalex = transform.offsetx = transform.scaley = transform.offsety = transform.scalez = transform.offsetz = true;
		transform.invertw = true;
		sceGnmDrawCmdSetViewportTransformControl(cmd, &transform);
		// Pixels outside the viewport are dropped, as Direct3D clips to it.
		sceGnmDrawCmdSetScreenScissor(cmd, std::max(0, device->viewport[0]), std::max(0, device->viewport[1]),
			std::min(width, device->viewport[0] + device->viewport[2]), std::min(height, device->viewport[1] + device->viewport[3]));
		int offsetX = std::min(508, (int)floorf(viewport.offset[0] / 16.0f + 0.5f)) & ~3;
		int offsetY = std::min(508, (int)floorf(viewport.offset[1] / 16.0f + 0.5f)) & ~3;
		sceGnmDrawCmdSetHwScreenOffset(cmd, offsetX, offsetY);
		const float hwMin = -(float)(1 << 23) / (float)(1 << 8);
		const float hwMax = (float)((1 << 23) - 1) / (float)(1 << 8);
		float scaleX = fabsf(viewport.scale[0]) > 0 ? fabsf(viewport.scale[0]) : 1, scaleY = fabsf(viewport.scale[1]) > 0 ? fabsf(viewport.scale[1]) : 1;
		float bandX = std::min(hwMax - scaleX - viewport.offset[0] + offsetX * 16, -scaleX + viewport.offset[0] - offsetX * 16 - hwMin);
		float bandY = std::min(hwMax - scaleY - viewport.offset[1] + offsetY * 16, -scaleY + viewport.offset[1] - offsetY * 16 - hwMin);
		sceGnmDrawCmdSetGuardBands(cmd, bandX / scaleX, bandY / scaleY, 1.0f, 1.0f);
	}

	if (device->dirty & DirtyScissor)
	{
		bool enabled = device->rasterizer && device->rasterizer->scissorTestEnable;
		int left = enabled ? std::max(0, device->scissor[0]) : 0;
		int top = enabled ? std::max(0, device->scissor[1]) : 0;
		int right = enabled ? std::max(left, std::min(width, device->scissor[0] + device->scissor[2])) : width;
		int bottom = enabled ? std::max(top, std::min(height, device->scissor[1] + device->scissor[3])) : height;
		SetContextRegister(cmd, R_028240_PA_SC_GENERIC_SCISSOR_TL, (uint32_t)left | (uint32_t)top << 16 | 1u << 31);
		SetContextRegister(cmd, R_028244_PA_SC_GENERIC_SCISSOR_BR, (uint32_t)right | (uint32_t)bottom << 16);
	}

	if ((device->dirty & DirtyBlend) && device->blend)
	{
		// sceGnmDrawCmdSetBlendControl adds the slot to CB_BLEND0_CONTROL's byte address, so slots past 0 rewrite slot 0.
		for (int i = 0; i < MAX_TARGETS; i++)
		{
			const GnmBlendControl& control = device->blend->control[i];
			SetContextRegister(cmd, R_028780_CB_BLEND0_CONTROL + 4 * i,
				S_028780_COLOR_SRCBLEND(control.colorsrcmult) | S_028780_COLOR_COMB_FCN(control.colorfunc) |
				S_028780_COLOR_DESTBLEND(control.colordstmult) | S_028780_ALPHA_SRCBLEND(control.alphasrcmult) |
				S_028780_ALPHA_COMB_FCN(control.alphafunc) | S_028780_ALPHA_DESTBLEND(control.alphadstmult) |
				S_028780_SEPARATE_ALPHA_BLEND(control.separatealphaenable) | S_028780_ENABLE(control.blendenabled));
		}
		sceGnmDrawCmdSetRenderTargetMask(cmd, device->blend->writeMask);
		sceGnmDrawCmdSetBlendColor(cmd, device->blendFactor[0], device->blendFactor[1], device->blendFactor[2], device->blendFactor[3]);
	}

	if ((device->dirty & DirtyDepthStencil) && device->depthStencil)
	{
		sceGnmDrawCmdSetDepthStencilControl(cmd, &device->depthStencil->control);
		SetContextRegister(cmd, R_02842C_DB_STENCIL_CONTROL, device->depthStencil->stencilControl);
		SetContextRegister(cmd, R_028430_DB_STENCILREFMASK, device->depthStencil->stencilRefMask);
		SetContextRegister(cmd, R_028434_DB_STENCILREFMASK_BF, device->depthStencil->stencilRefMask);
	}

	if ((device->dirty & DirtyRasterizer) && device->rasterizer)
		sceGnmDrawCmdSetPrimitiveSetup(cmd, &device->rasterizer->setup);

	// The polygon offset depends on the depth format, as radeonsi programs it: Z16 counts 16 bits (units x4), Z32F 23.
	if ((device->dirty & (DirtyRasterizer | DirtyTarget)) && device->rasterizer && device->rasterizer->setup.frontoffsetmode)
	{
		MGG_Texture* depth = CurrentDepth(device);
		bool z16 = depth && depth->depth.zinfo.format == GNM_Z_16;
		SetContextRegister(cmd, R_028B78_PA_SU_POLY_OFFSET_DB_FMT_CNTL, z16 ? S_028B78_POLY_OFFSET_NEG_NUM_DB_BITS(-16 & 0xFF) :
			S_028B78_POLY_OFFSET_NEG_NUM_DB_BITS(-23 & 0xFF) | S_028B78_POLY_OFFSET_DB_IS_FLOAT_FMT(1));
		// MonoGame's DepthBias is a fraction of the depth range, as Direct3D's DepthBias / (2^bits - 1).
		float units = device->rasterizer->depthBias * (z16 ? 65535.0f * 4.0f : 16777215.0f);
		float scale = device->rasterizer->slopeScaleDepthBias * 16.0f;
		uint32_t unitsBits, scaleBits, clampBits = 0;
		memcpy(&unitsBits, &units, 4);
		memcpy(&scaleBits, &scale, 4);
		SetContextRegister(cmd, R_028B7C_PA_SU_POLY_OFFSET_CLAMP, clampBits);
		SetContextRegister(cmd, R_028B80_PA_SU_POLY_OFFSET_FRONT_SCALE, scaleBits);
		SetContextRegister(cmd, R_028B84_PA_SU_POLY_OFFSET_FRONT_OFFSET, unitsBits);
		SetContextRegister(cmd, R_028B88_PA_SU_POLY_OFFSET_BACK_SCALE, scaleBits);
		SetContextRegister(cmd, R_028B8C_PA_SU_POLY_OFFSET_BACK_OFFSET, unitsBits);
	}

	const GnmVsStageRegisters* vsRegs = &vertex->vsRegs;
	void* fetch = vertex->fetch.address;
	bool instanced = instanceCount > 0 && device->layout && device->layout->instanced;
	if (instanced)
	{
		if (auto variant = InstancedFetch(vertex, device->layout))
		{
			vsRegs = &variant->vsRegs;
			fetch = variant->fetch.address;
		}
		sceGnmDrawCmdSetInstanceStepRate(cmd, device->layout->stepRates[0], device->layout->stepRates[1]);
	}
	if (fetch != device->boundFetch)
		device->dirty |= DirtyShaders;
	device->boundFetch = fetch;
	uint32_t numInstances = instanceCount > 0 ? (uint32_t)instanceCount : 1;
	if (numInstances != device->numInstances)
	{
		sceGnmDrawCmdSetNumInstances(cmd, numInstances);
		device->numInstances = numInstances;
	}

	if (device->dirty & DirtyShaders)
	{
		sceGnmDrawCmdSetVsShader(cmd, vsRegs, 0);
		sceGnmDrawCmdSetPsShader(cmd, &pixel->psRegs);
		sceGnmDrawCmdSetPsInputUsage(cmd, vertex->exports.data(), (uint32_t)vertex->exports.size(), pixel->psInputs.data(), (uint32_t)pixel->psInputs.size());
		for (auto& usage : vertex->usages)
			if (usage.usagetype == GNM_SHINPUTUSAGE_SUBPTR_FETCHSHADER)
				sceGnmDrawCmdSetPointerUserData(cmd, GNM_STAGE_VS, usage.startregister, fetch);
	}

	if (device->dirty & DirtyVertexTable)
		ApplyTable(device, MGShaderStage::Vertex, GNM_STAGE_VS);
	if (device->dirty & DirtyPixelTable)
		ApplyTable(device, MGShaderStage::Pixel, GNM_STAGE_PS);

	if (!vertex->inputs.empty())
	{
		auto layout = device->layout;
		auto table = (GnmBuffer*)RingAlloc(device, (uint32_t)(vertex->inputs.size() * sizeof(GnmBuffer)), 16);
		uint8_t* slotAddress[MAX_VERTEX_BUFFERS] = {};
		for (size_t i = 0; i < vertex->inputs.size(); i++)
		{
			GnmBuffer& entry = table[i];
			memset(&entry, 0, sizeof(entry));
			if (layout == nullptr || i >= layout->elements.size())
				continue;
			auto& element = layout->elements[i];
			int slot = (int)element.VertexBufferSlot;
			auto buffer = slot < MAX_VERTEX_BUFFERS ? device->vertexBuffers[slot] : nullptr;
			if (buffer == nullptr || slot >= (int)layout->strides.size())
				continue;
			mgint stride = layout->strides[slot];
			// Instance data is indexed from the first instance, not offset by the base vertex.
			mgint rate = (mgint)element.InstanceDataStepRate;
			mgint first = (device->vertexOffsets[slot] + (rate > 0 && instanced ? 0 : baseVertex)) * stride;
			mgint records = rate > 0 && instanced ? (instanceCount + rate - 1) / rate : vertexCount;
			mgint count = std::min<mgint>(records * stride, (mgint)buffer->data.size() - first);
			if (count <= 0)
				continue;
			if (slotAddress[slot] == nullptr)
				slotAddress[slot] = BufferRange(device, buffer, first, count);
			sceGnmBufSetBaseAddress(&entry, slotAddress[slot] + element.AlignedByteOffset);
			entry.stride = stride;
			entry.numrecords = (uint32_t)(count / stride);
			sceGnmBufSetFormat(&entry, ToGnm(element.Format));
			sceGnmBufSetMemoryType(&entry, GNM_MEMORY_READONLY, false, false);
		}
		for (auto& usage : vertex->usages)
			if (usage.usagetype == GNM_SHINPUTUSAGE_PTR_VERTEXBUFFERTABLE)
				sceGnmDrawCmdSetPointerUserData(cmd, GNM_STAGE_VS, usage.startregister, table);
	}

	device->dirty = 0;
}

static bool CanDraw(MGG_GraphicsDevice* device)
{
	auto vertex = device->shaders[(int)MGShaderStage::Vertex];
	auto pixel = device->shaders[(int)MGShaderStage::Pixel];
	return vertex && pixel && vertex->code.address && pixel->code.address;
}

void MGG_GraphicsDevice_Draw(MGG_GraphicsDevice* device, MGPrimitiveType primitiveType, mgint vertexStart, mgint vertexCount)
{
	assert(device != nullptr);
	if (!CanDraw(device))
		return;
	ApplyState(device, vertexStart, vertexCount, 0, 0);
	GnmPrimitiveType primitive = ToGnm(primitiveType);
	if (device->primitive != primitive)
	{
		sceGnmDrawCmdSetPrimitiveType(&device->cmd, primitive);
		device->primitive = primitive;
	}
	sceGnmDrawCmdDrawIndexAuto(&device->cmd, vertexCount);
}

static void DrawIndexed(MGG_GraphicsDevice* device, MGPrimitiveType primitiveType, mgint primitiveCount, mgint indexStart, mgint vertexStart, mgint instanceCount)
{
	assert(device != nullptr);
	assert(device->indexBuffer != nullptr);
	if (!CanDraw(device))
		return;

	// The base vertex is folded into the vertex buffer addresses; the highest index bounds the vertices to stream.
	auto indices = device->indexBuffer;
	bool wide = device->indexSize == MGIndexElementSize::ThirtyTwoBits;
	int indexCount = IndexCount(primitiveType, primitiveCount);
	uint32_t highest = 0;
	if (wide)
	{
		auto index = (const uint32_t*)indices->data.data() + indexStart;
		for (int i = 0; i < indexCount; i++)
			highest = std::max(highest, index[i]);
	}
	else
	{
		auto index = (const uint16_t*)indices->data.data() + indexStart;
		for (int i = 0; i < indexCount; i++)
			highest = std::max<uint32_t>(highest, index[i]);
	}
	int indexBytes = wide ? 4 : 2;
	ApplyState(device, vertexStart, (mgint)highest + 1, instanceCount, indexCount * indexBytes);
	uint8_t* address = BufferRange(device, indices, indexStart * indexBytes, indexCount * indexBytes);
	GnmPrimitiveType primitive = ToGnm(primitiveType);
	if (device->primitive != primitive)
	{
		sceGnmDrawCmdSetPrimitiveType(&device->cmd, primitive);
		device->primitive = primitive;
	}
	if (device->boundIndexSize != device->indexSize)
	{
		sceGnmDrawCmdSetIndexSize(&device->cmd, wide ? GNM_INDEX_32 : GNM_INDEX_16, GNM_POLICY_LRU);
		device->boundIndexSize = device->indexSize;
	}
	sceGnmDrawCmdDrawIndex(&device->cmd, indexCount, address);
}

void MGG_GraphicsDevice_DrawIndexed(MGG_GraphicsDevice* device, MGPrimitiveType primitiveType, mgint primitiveCount, mgint indexStart, mgint vertexStart)
{
	DrawIndexed(device, primitiveType, primitiveCount, indexStart, vertexStart, 0);
}

void MGG_GraphicsDevice_DrawIndexedInstanced(MGG_GraphicsDevice* device, MGPrimitiveType primitiveType, mgint primitiveCount, mgint indexStart, mgint vertexStart, mgint instanceCount)
{
	DrawIndexed(device, primitiveType, primitiveCount, indexStart, vertexStart, instanceCount);
}

MGG_BlendState* MGG_BlendState_Create(MGG_GraphicsDevice* device, MGG_BlendState_Info* infos)
{
	assert(infos != nullptr);
	auto state = new MGG_BlendState();
	memset(state->control, 0, sizeof(state->control));
	state->writeMask = 0;
	for (int i = 0; i < MAX_TARGETS; i++)
	{
		auto& info = infos[i];
		auto& control = state->control[i];
		bool opaque = info.colorSourceBlend == MGBlend::One && info.colorDestBlend == MGBlend::Zero && info.colorBlendFunc == MGBlendFunction::Add &&
			info.alphaSourceBlend == MGBlend::One && info.alphaDestBlend == MGBlend::Zero && info.alphaBlendFunc == MGBlendFunction::Add;
		control.blendenabled = !opaque;
		control.colorfunc = ToGnm(info.colorBlendFunc);
		control.colorsrcmult = ToGnm(info.colorSourceBlend);
		control.colordstmult = ToGnm(info.colorDestBlend);
		control.alphafunc = ToGnm(info.alphaBlendFunc);
		control.alphasrcmult = ToGnm(info.alphaSourceBlend);
		control.alphadstmult = ToGnm(info.alphaDestBlend);
		control.separatealphaenable = true;
		state->writeMask |= ((uint32_t)info.colorWriteChannels & 0xF) << (4 * i);
	}
	return state;
}

void MGG_BlendState_Destroy(MGG_GraphicsDevice* device, MGG_BlendState* state)
{
	if (device && device->blend == state)
		device->blend = nullptr;
	delete state;
}

MGG_DepthStencilState* MGG_DepthStencilState_Create(MGG_GraphicsDevice* device, MGG_DepthStencilState_Info* info)
{
	assert(info != nullptr);
	auto state = new MGG_DepthStencilState();
	memset(&state->control, 0, sizeof(state->control));
	state->control.depthenable = info->depthBufferEnable;
	state->control.zwrite = info->depthBufferEnable && info->depthBufferWriteEnable;
	state->control.zfunc = info->depthBufferEnable ? ToGnm(info->depthBufferFunction) : GNM_DEPTH_COMPARE_ALWAYS;
	state->control.stencilenable = info->stencilEnable;
	state->control.stencilfunc = ToGnm(info->stencilFunction);
	state->control.stencilbackfunc = state->control.stencilfunc;
	uint32_t fail = ToGnm(info->stencilFail), pass = ToGnm(info->stencilPass), depthFail = ToGnm(info->stencilDepthBufferFail);
	uint32_t ops = fail | pass << 4 | depthFail << 8;
	state->stencilControl = ops | ops << 12;
	state->stencilRefMask = (uint32_t)(info->referenceStencil & 0xFF) | (uint32_t)(info->stencilMask & 0xFF) << 8 |
		(uint32_t)(info->stencilWriteMask & 0xFF) << 16 | 1u << 24;
	return state;
}

void MGG_DepthStencilState_Destroy(MGG_GraphicsDevice* device, MGG_DepthStencilState* state)
{
	if (device && device->depthStencil == state)
		device->depthStencil = nullptr;
	delete state;
}

MGG_RasterizerState* MGG_RasterizerState_Create(MGG_GraphicsDevice* device, MGG_RasterizerState_Info* info)
{
	assert(info != nullptr);
	auto state = new MGG_RasterizerState();
	memset(&state->setup, 0, sizeof(state->setup));
	// Direct3D's clockwise front faces, in screen space.
	state->setup.frontface = GNM_FACE_CW;
	state->setup.cullmode = info->cullMode == MGCullMode::CullCounterClockwiseFace ? GNM_CULL_BACK :
		info->cullMode == MGCullMode::CullClockwiseFace ? GNM_CULL_FRONT : GNM_CULL_NONE;
	state->setup.frontmode = state->setup.backmode = info->fillMode == MGFillMode::WireFrame ? GNM_FILL_WIREFRAME : GNM_FILL_SOLID;
	state->setup.provokemode = GNM_PROVOKINGVTX_FIRST;
	state->scissorTestEnable = info->scissorTestEnable;
	state->depthBias = info->depthBias;
	state->slopeScaleDepthBias = info->slopeScaleDepthBias;
	state->setup.frontoffsetmode = state->setup.backoffsetmode = info->depthBias != 0 || info->slopeScaleDepthBias != 0;
	return state;
}

void MGG_RasterizerState_Destroy(MGG_GraphicsDevice* device, MGG_RasterizerState* state)
{
	if (device && device->rasterizer == state)
		device->rasterizer = nullptr;
	delete state;
}

MGG_SamplerState* MGG_SamplerState_Create(MGG_GraphicsDevice* device, MGG_SamplerState_Info* info)
{
	assert(info != nullptr);

	auto state = new MGG_SamplerState();
	GnmSampler& sampler = state->sampler;
	memset(&sampler, 0, sizeof(sampler));
	sampler.clampx = ToGnm(info->AddressU);
	sampler.clampy = ToGnm(info->AddressV);
	sampler.clampz = ToGnm(info->AddressW);

	bool minLinear, magLinear, mipLinear;
	switch (info->Filter)
	{
	default:
	case MGTextureFilter::Linear:
	case MGTextureFilter::Anisotropic: minLinear = true; magLinear = true; mipLinear = true; break;
	case MGTextureFilter::Point: minLinear = false; magLinear = false; mipLinear = false; break;
	case MGTextureFilter::LinearMipPoint: minLinear = true; magLinear = true; mipLinear = false; break;
	case MGTextureFilter::PointMipLinear: minLinear = false; magLinear = false; mipLinear = true; break;
	case MGTextureFilter::MinLinearMagPointMipLinear: minLinear = true; magLinear = false; mipLinear = true; break;
	case MGTextureFilter::MinLinearMagPointMipPoint: minLinear = true; magLinear = false; mipLinear = false; break;
	case MGTextureFilter::MinPointMagLinearMipLinear: minLinear = false; magLinear = true; mipLinear = true; break;
	case MGTextureFilter::MinPointMagLinearMipPoint: minLinear = false; magLinear = true; mipLinear = false; break;
	}
	if (info->Filter == MGTextureFilter::Anisotropic)
	{
		int ratio = std::max(1, std::min(16, info->MaximumAnisotropy));
		sampler.xymagfilter = sampler.xyminfilter = GNM_FILTER_ANISO_BILINEAR;
		sampler.maxanisoratio = 31 - __builtin_clz(ratio);
	}
	else
	{
		sampler.xymagfilter = magLinear ? GNM_FILTER_BILINEAR : GNM_FILTER_POINT;
		sampler.xyminfilter = minLinear ? GNM_FILTER_BILINEAR : GNM_FILTER_POINT;
	}
	sampler.mipfilter = mipLinear ? GNM_MIPFILTER_LINEAR : GNM_MIPFILTER_POINT;
	sampler.zfilter = magLinear ? GNM_ZFILTER_LINEAR : GNM_ZFILTER_POINT;
	sampler.filtermode = GNM_FILTER_MODE_BLEND;
	// LODs are unsigned 4.8 fixed point, the bias signed 6.8.
	sampler.minlod = std::max(0, std::min(15, info->MaxMipLevel)) << 8;
	sampler.maxlod = 0xFFF;
	sampler.lodbias = (uint32_t)(int)(info->MipMapLevelOfDetailBias * 256.0f) & 0x3FFF;
	if (info->FilterMode == MGTextureFilterMode::Comparison)
		sampler.depthcomparefunc = ToGnm(info->ComparisonFunction);
	sampler.bordercolortype = info->BorderColor == 0xFFFFFFFF ? GNM_BORDER_COLOR_OPAQUE_WHITE :
		info->BorderColor == 0xFF000000 ? GNM_BORDER_COLOR_OPAQUE_BLACK : GNM_BORDER_COLOR_TRANS_BLACK;
	return state;
}

void MGG_SamplerState_Destroy(MGG_GraphicsDevice* device, MGG_SamplerState* state)
{
	if (device)
	{
		for (auto& stage : device->samplers)
			for (auto& slot : stage)
				if (slot == state)
					slot = nullptr;
	}
	delete state;
}

MGG_Buffer* MGG_Buffer_Create(MGG_GraphicsDevice* device, MGBufferType type, mgint sizeInBytes)
{
	assert(device != nullptr);
	auto buffer = new MGG_Buffer();
	buffer->type = type;
	buffer->data.resize(sizeInBytes);
	return buffer;
}

static void DestroyBuffer(MGG_GraphicsDevice* device, MGG_Buffer* buffer)
{
	if (device)
	{
		for (auto& slot : device->vertexBuffers)
			if (slot == buffer)
				slot = nullptr;
		if (device->indexBuffer == buffer)
			device->indexBuffer = nullptr;
		for (auto& stage : device->cbuffers)
			for (auto& slot : stage)
				if (slot == buffer)
					slot = nullptr;
		for (auto& uploaded : device->uploaded)
			if (uploaded == buffer)
				uploaded = nullptr;
	}
	FreeLater(buffer->gpu);
	delete buffer;
}

void MGG_Buffer_Destroy(MGG_GraphicsDevice* device, MGG_Buffer* buffer)
{
	assert(buffer != nullptr);
	if (t_renderThread)
		DestroyBuffer(device, buffer);
	else
		Enqueue(PendingKind::Buffer, buffer);
}

void MGG_Buffer_SetData(MGG_GraphicsDevice* device, MGG_Buffer*& buffer, mgint offset, mgbyte* data, mgint length, mgbool discard)
{
	assert(buffer != nullptr);
	assert(offset >= 0 && offset + length <= (mgint)buffer->data.size());
	memcpy(buffer->data.data() + offset, data, length);
	buffer->version++;
	buffer->dynamic |= buffer->drawn;
}

void MGG_Buffer_GetData(MGG_GraphicsDevice* device, MGG_Buffer* buffer, mgint offset, mgbyte* data, mgint dataCount, mgint dataBytes, mgint dataStride)
{
	assert(buffer != nullptr);
	assert(data != nullptr);
	memcpy(data, buffer->data.data() + offset, dataCount * dataBytes);
}

static void DestroyTexture(MGG_GraphicsDevice* device, MGG_Texture* texture)
{
	if (device)
	{
		for (auto& stage : device->textures)
			for (auto& slot : stage)
				if (slot == texture)
					slot = nullptr;
		for (auto& slot : device->targets)
		{
			if (slot == texture)
			{
				slot = nullptr;
				device->dirty |= DirtyTarget | DirtyViewport | DirtyScissor;
			}
		}
		device->dirty |= DirtyVertexTable | DirtyPixelTable;
	}
	FreeLater(texture->memory);
	FreeLater(texture->depthMemory);
	delete texture;
}

MGG_Texture* MGG_Texture_Create(MGG_GraphicsDevice* device, MGTextureType type, MGSurfaceFormat format, mgint width, mgint height, mgint depth, mgint mipmaps, mgint slices)
{
	assert(device != nullptr);
	return NewTexture(type, format, width, height, mipmaps, 0);
}

MGG_Texture* MGG_RenderTarget_Create(MGG_GraphicsDevice* device, MGTextureType type, MGSurfaceFormat format, mgint width, mgint height, mgint depth, mgint mipmaps, mgint slices, MGDepthFormat depthFormat, mgint multiSampleCount, MGRenderTargetUsage usage)
{
	assert(device != nullptr);

	// SetRenderTargets binds whole 2D targets only (no face, slice or mip), so mip 0 of face 0 is the target.
	// opengnm create functions fill only the fields they use; stale bits would enable CMASK at address 0.
	GnmRenderTarget target = {};
	// sceGnmRtCreateColorTarget passes fragment count 1 where the pitch maths takes log2, giving the pitch of 2 fragments.
	GnmRenderTargetCreateInfo info;
	sceGnmRtInitColorTargetCreateInfo(&info, ToGnm(format), width, height, 1, 1, 1, LinearTiling(), GNM_GPU_BASE);
	info.numfragments = 0;
	GnmError error = sceGnmCreateRenderTarget(&target, &info);
	if (error != GNM_ERROR_OK)
		mgps4_log("MGG: render target %dx%d format %d failed 0x%x\n", width, height, (int)format, error);
	auto texture = NewTexture(type, format, width, height, mipmaps, sceGnmRtGetPitch(&target));
	texture->renderTarget = true;
	texture->target = target;
	// sceGnmRtCalcByteSize pads the already padded pitch again (1066 wide: 1072 -> 1088), so clears would run past the texture.
	texture->targetBytes = sceGnmRtGetPitch(&target) * (uint32_t)height * texture->elementBytes;
	sceGnmRtSetBaseAddr(&texture->target, texture->memory.address);
	if (depthFormat != MGDepthFormat::None && !CreateDepthTarget(texture, depthFormat))
		mgps4_log("MGG: render target depth %dx%d failed\n", width, height);
	return texture;
}

void MGG_Texture_Destroy(MGG_GraphicsDevice* device, MGG_Texture* texture)
{
	assert(texture != nullptr);
	if (t_renderThread)
		DestroyTexture(device, texture);
	else
		Enqueue(PendingKind::Texture, texture);
}

static void CopyRegion(MGG_Texture* texture, mgint level, mgint slice, mgint x, mgint y, mgint width, mgint height, mgbyte* data, mgint dataBytes, bool write)
{
	int face = texture->faces > 1 ? std::max(0, std::min(texture->faces - 1, slice)) : 0;
	int index = face * texture->levels + level;
	uint8_t* base = texture->memory.address + texture->levelOffsets[index];
	uint32_t pitch = texture->levelPitches[index];
	int block = texture->compressed ? 4 : 1;
	int columns = (width + block - 1) / block;
	int rows = (height + block - 1) / block;
	size_t rowBytes = (size_t)columns * texture->elementBytes;
	if ((size_t)rows * rowBytes > (size_t)dataBytes)
		rows = (int)(dataBytes / rowBytes);
	uint8_t* first = base + (size_t)(y / block) * pitch + (size_t)(x / block) * texture->elementBytes;
	for (int row = 0; row < rows; row++)
	{
		if (write)
			memcpy(first + (size_t)row * pitch, data + row * rowBytes, rowBytes);
		else
			memcpy(data + row * rowBytes, first + (size_t)row * pitch, rowBytes);
	}
}

void MGG_Texture_SetData(MGG_GraphicsDevice* device, MGG_Texture* texture, mgint level, mgint slice, mgint x, mgint y, mgint z, mgint width, mgint height, mgint depth, mgbyte* data, mgint dataBytes)
{
	assert(device != nullptr);
	assert(texture != nullptr);
	if (texture->memory.address == nullptr || level >= texture->levels)
		return;

	if (width == 0)
	{
		width = std::max(1, texture->width >> level);
		height = std::max(1, texture->height >> level);
	}
	WaitTextureIdle(device, texture);
	CopyRegion(texture, level, slice, x, y, width, height, data, dataBytes, true);
}

void MGG_Texture_GetData(MGG_GraphicsDevice* device, MGG_Texture* texture, mgint level, mgint slice, mgint x, mgint y, mgint z, mgint width, mgint height, mgint depth, mgbyte* data, mgint dataBytes)
{
	assert(device != nullptr);
	assert(texture != nullptr);
	if (texture->memory.address == nullptr || level >= texture->levels)
	{
		memset(data, 0, dataBytes);
		return;
	}
	if (texture->renderTarget)
		WaitTextureIdle(device, texture);
	CopyRegion(texture, level, slice, x, y, width, height, data, dataBytes, false);
}

MGG_InputLayout* MGG_InputLayout_Create(MGG_GraphicsDevice* device, mgint* strides, mgint streamCount, MGG_InputElement* elements, mgint elementCount)
{
	assert(elementCount <= MAX_ATTRIBUTES);
	auto layout = new MGG_InputLayout();
	layout->strides.assign(strides, strides + streamCount);
	layout->elements.assign(elements, elements + elementCount);
	// Step rate 1 reads by instance id; other rates divide it in the GPU, which has two divisors.
	int rateCount = 0;
	for (int i = 0; i < elementCount; i++)
	{
		uint32_t rate = elements[i].InstanceDataStepRate;
		GnmFetchShaderInstancingMode mode = rate == 0 ? GNM_FETCH_MODE_VERTEXINDEX : GNM_FETCH_MODE_INSTANCEID;
		if (rate > 1)
		{
			int r = 0;
			while (r < rateCount && layout->stepRates[r] != rate)
				r++;
			if (r == rateCount && rateCount < 2)
				layout->stepRates[rateCount++] = rate;
			if (r < 2)
				mode = r == 0 ? GNM_FETCH_MODE_INSTANCEID_OVERSTEPRATE0 : GNM_FETCH_MODE_INSTANCEID_OVERSTEPRATE1;
			else
				mgps4_log("MGG: instance step rate %u needs a third divisor\n", rate);
		}
		layout->modes.push_back(mode);
		layout->instanced |= rate != 0;
	}
	return layout;
}

void MGG_InputLayout_Destroy(MGG_GraphicsDevice* device, MGG_InputLayout* layout)
{
	if (device && device->layout == layout)
		device->layout = nullptr;
	delete layout;
}

static void DestroyShader(MGG_GraphicsDevice* device, MGG_Shader* shader)
{
	if (device)
	{
		for (auto& slot : device->shaders)
			if (slot == shader)
				slot = nullptr;
		device->dirty |= DirtyShaders | DirtyVertexTable | DirtyPixelTable;
	}
	FreeLater(shader->code);
	FreeLater(shader->fetch);
	for (auto& variant : shader->instancedFetches)
		FreeLater(variant.fetch);
	delete shader;
}

MGG_Shader* MGG_Shader_Create(MGG_GraphicsDevice* device, MGShaderStage stage, mgbyte* bytecode, mgint sizeInBytes)
{
	assert(bytecode != nullptr);

	auto shader = new MGG_Shader();
	shader->stage = stage;

	uint32_t header[3];
	if (sizeInBytes < 12 || (memcpy(header, bytecode, 12), header[0] != 0x3453474D))
	{
		mgps4_log("MGG: shader was not compiled for the PlayStation4 profile\n");
		MG_GENERATE_TRAP();
	}
	shader->textureMask = header[1];
	shader->cbufferCount = (int)header[2];
	GnmShaderMetadata meta;
	if (sceGnmShaderBinaryGetMetadata(bytecode + 12, sizeInBytes - 12, &meta) != GNM_ERROR_OK ||
		meta.type != (stage == MGShaderStage::Vertex ? GNM_SHADER_VERTEX : GNM_SHADER_PIXEL))
	{
		mgps4_log("MGG: bad shader binary\n");
		return shader;
	}
	shader->usages.assign(meta.inputusageslots, meta.inputusageslots + meta.numinputusageslots);
	shader->code = GpuAlloc(meta.shadercodesize, 256);
	if (shader->code.address == nullptr)
		return shader;
	memcpy(shader->code.address, meta.shadercode, meta.shadercodesize);

	if (stage == MGShaderStage::Vertex)
	{
		auto vs = (const GnmVsShader*)meta.stage;
		shader->compiledRegs = vs->registers;
		shader->vsRegs = vs->registers;
		sceGnmVsRegsSetAddress(&shader->vsRegs, shader->code.address);
		auto inputs = sceGnmVsShaderInputSemanticTable(vs);
		auto exports = sceGnmVsShaderExportSemanticTable(vs);
		shader->inputs.assign(inputs, inputs + vs->numinputsemantics);
		shader->exports.assign(exports, exports + vs->numexportsemantics);
		if (!shader->inputs.empty())
			CreateFetch(shader, nullptr, shader->fetch, shader->vsRegs);
	}
	else
	{
		auto ps = (const GnmPsShader*)meta.stage;
		shader->psRegs = ps->registers;
		sceGnmPsRegsSetAddress(&shader->psRegs, shader->code.address);
		auto inputs = sceGnmPsShaderInputSemanticTable(ps);
		shader->psInputs.assign(inputs, inputs + ps->numinputsemantics);
	}
	for (auto& usage : shader->usages)
		if (usage.usagetype != GNM_SHINPUTUSAGE_SUBPTR_FETCHSHADER && usage.usagetype != GNM_SHINPUTUSAGE_PTR_VERTEXBUFFERTABLE &&
			usage.usagetype != GNM_SHINPUTUSAGE_PTR_INDIRECTRESOURCETABLE)
			mgps4_log("MGG: shader input usage 0x%x is not supported\n", usage.usagetype);
	return shader;
}

void MGG_Shader_Destroy(MGG_GraphicsDevice* device, MGG_Shader* shader)
{
	assert(shader != nullptr);
	if (t_renderThread)
		DestroyShader(device, shader);
	else
		Enqueue(PendingKind::Shader, shader);
}

static void WriteZpassDone(GnmCommandBuffer* cmd, uint64_t address)
{
	cmd->cmdptr[0] = PKT3(PKT3_EVENT_WRITE, 2, 0);
	cmd->cmdptr[1] = EVENT_TYPE(V_028A90_ZPASS_DONE) | EVENT_INDEX(1);
	cmd->cmdptr[2] = (uint32_t)address;
	cmd->cmdptr[3] = (uint32_t)(address >> 32);
	cmd->cmdptr += 4;
}

MGG_OcclusionQuery* MGG_OcclusionQuery_Create(MGG_GraphicsDevice* device)
{
	auto query = new MGG_OcclusionQuery();
	query->memory = GpuAlloc(QUERY_BACKENDS * 16, 16);
	if (query->memory.address)
		memset(query->memory.address, 0, QUERY_BACKENDS * 16);
	return query;
}

void MGG_OcclusionQuery_Destroy(MGG_GraphicsDevice* device, MGG_OcclusionQuery* query)
{
	assert(query != nullptr);
	if (device && device->query == query)
		device->query = nullptr;
	FreeLater(query->memory);
	delete query;
}

void MGG_OcclusionQuery_Begin(MGG_GraphicsDevice* device, MGG_OcclusionQuery* query)
{
	assert(device != nullptr);
	assert(query != nullptr);
	if (query->memory.address == nullptr)
		return;
	// The counts of the last run are cleared once the GPU wrote them.
	UseDone(device, query->endFrame, query->endChunk, true);
	query->endFrame = 0;
	memset(query->memory.address, 0, QUERY_BACKENDS * 16);
	Reserve(device, 0);
	device->query = query;
	SetContextRegister(&device->cmd, R_028004_DB_COUNT_CONTROL, QUERY_COUNT_CONTROL);
	WriteZpassDone(&device->cmd, (uint64_t)(uintptr_t)query->memory.address);
}

void MGG_OcclusionQuery_End(MGG_GraphicsDevice* device, MGG_OcclusionQuery* query)
{
	assert(device != nullptr);
	assert(query != nullptr);
	if (device->query != query)
		return;
	Reserve(device, 0);
	WriteZpassDone(&device->cmd, (uint64_t)(uintptr_t)query->memory.address + 8);
	SetContextRegister(&device->cmd, R_028004_DB_COUNT_CONTROL, 0);
	device->query = nullptr;
	query->endFrame = s_frame.load() + 1;
	query->endChunk = device->syncValue;
}

mgbool MGG_OcclusionQuery_GetResult(MGG_GraphicsDevice* device, MGG_OcclusionQuery* query, mgint& pixelCount)
{
	assert(device != nullptr);
	assert(query != nullptr);
	pixelCount = 0;
	if (query->memory.address == nullptr)
		return true;
	if (device->query == query || !UseDone(device, query->endFrame, query->endChunk, false))
		return false;
	// Disabled render backends write nothing, so only pairs with both counts written are summed.
	auto counts = (const volatile uint64_t*)query->memory.address;
	uint64_t pixels = 0;
	for (int i = 0; i < QUERY_BACKENDS; i++)
		if ((counts[2 * i] & counts[2 * i + 1]) >> 63)
			pixels += counts[2 * i + 1] - counts[2 * i];
	pixelCount = (mgint)pixels;
	return true;
}
