#include "api_MGM.h"

#include "MGM_common.h"
#include "mgps4.h"

#include <vector>

#define STB_VORBIS_NO_PUSHDATA_API
#include <stb/stb_vorbis.c>

#define OGG_DECODE_FRAMES 4096

struct OggAudioDecoder : MGM_AudioDecoder
{
	stb_vorbis* vorbis = nullptr;
	int channels = 0;
	unsigned int sampleRate = 0;
	std::vector<short> samples;

	~OggAudioDecoder() override
	{
		if (vorbis)
			stb_vorbis_close(vorbis);
	}

	void Initialize(const char* filepath, MGM_AudioDecoderInfo& info) override
	{
		int error = 0;
		vorbis = stb_vorbis_open_filename(filepath, &error, nullptr);
		if (vorbis == nullptr)
		{
			mgps4_log("MGM: %s is not Ogg Vorbis (%d)\n", filepath, error);
			info.samplerate = 0;
			info.channels = 0;
			info.duration = 0;
			return;
		}
		stb_vorbis_info vorbisInfo = stb_vorbis_get_info(vorbis);
		channels = vorbisInfo.channels;
		sampleRate = vorbisInfo.sample_rate;
		samples.resize(OGG_DECODE_FRAMES * channels);
		info.samplerate = (mgint)sampleRate;
		info.channels = channels;
		info.duration = (mgulong)(stb_vorbis_stream_length_in_seconds(vorbis) * 1000);
	}

	void SetPosition(mgulong timeMs) override
	{
		stb_vorbis_seek(vorbis, (unsigned int)(timeMs * sampleRate / 1000));
	}

	bool Decode(mgbyte*& buffer, mguint& size) override
	{
		int frames = stb_vorbis_get_samples_short_interleaved(vorbis, channels, samples.data(), (int)samples.size());
		buffer = (mgbyte*)samples.data();
		size = (mguint)(frames * channels * sizeof(short));
		return frames == 0;
	}
};

MGM_AudioDecoder* MGM_AudioDecoder_Create(const char* filepath, MGM_AudioDecoderInfo& info)
{
	assert(filepath != nullptr);
	auto decoder = new OggAudioDecoder();
	decoder->Initialize(filepath, info);
	if (decoder->vorbis == nullptr)
	{
		delete decoder;
		return nullptr;
	}
	return decoder;
}

MGM_VideoDecoder* MGM_VideoDecoder_Create(MGG_GraphicsDevice* device, const char* filepath, MGM_VideoDecoderInfo& info)
{
	// As on MonoGame's other native platforms, there is no Theora or H.264 decoder yet.
	mgps4_log("MGM: no video decoder for %s\n", filepath ? filepath : "");
	return nullptr;
}
