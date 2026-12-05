#include "api_MGA.h"

#include "mg_common.h"
#include "mgps4.h"

#include <math.h>
#include <string.h>
#include <pthread.h>
#include <orbis/AudioOut.h>
#include <orbis/UserService.h>

#define MIX_RATE 48000
#define MIX_FRAMES 1024

struct MGA_Buffer
{
	std::vector<int16_t> samples;
	mgint channels = 1;
	mgint sampleRate = MIX_RATE;
	mgint loopStart = 0;
	mgint loopLength = 0;

	mgint Frames() const { return channels ? (mgint)samples.size() / channels : 0; }
};

struct MGA_Voice
{
	MGA_Buffer* buffer = nullptr;
	bool dynamic = false;
	std::deque<MGA_Buffer*> queue;
	mgint sampleRate = 0;
	mgint channels = 0;

	MGSoundState state = MGSoundState::Stopped;
	bool looped = false;
	double position = 0;
	mgulong played = 0;
	float volume = 1;
	float pan = 0;
	float pitch = 0;
};

struct MGA_System
{
	pthread_mutex_t lock;
	pthread_t thread;
	int port = -1;
	bool running = false;
	std::vector<MGA_Voice*> voices;
};

static MGA_System* s_system;

static void ConvertPCM(MGA_Buffer* buffer, const mgbyte* data, mgint length, mgint bits, bool isFloat)
{
	mgint count = length / (bits / 8);
	buffer->samples.resize(count);
	for (mgint i = 0; i < count; i++)
	{
		if (isFloat)
			buffer->samples[i] = (int16_t)(std::max(-1.0f, std::min(1.0f, ((const float*)data)[i])) * 32767);
		else if (bits == 8)
			buffer->samples[i] = (int16_t)((data[i] - 128) << 8);
		else if (bits == 16)
			buffer->samples[i] = ((const int16_t*)data)[i];
		else if (bits == 24)
			buffer->samples[i] = (int16_t)(data[i * 3 + 1] | (data[i * 3 + 2] << 8));
		else
			buffer->samples[i] = (int16_t)(((const int32_t*)data)[i] >> 16);
	}
}

static const int kMsAdaptation[16] = { 230, 230, 230, 230, 307, 409, 512, 614, 768, 614, 512, 409, 307, 230, 230, 230 };
static const int kMsCoeff1[7] = { 256, 512, 0, 192, 240, 460, 392 };
static const int kMsCoeff2[7] = { 0, -256, 0, 64, 0, -208, -232 };
static const int kImaSteps[89] =
{
	7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
	130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060,
	1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484,
	7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};
static const int kImaIndex[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };

static int ReadInt16(const mgbyte* data)
{
	return (int16_t)(data[0] | (data[1] << 8));
}

static int16_t ClampSample(int sample)
{
	return (int16_t)std::max(-32768, std::min(32767, sample));
}

static void DecodeMsAdpcm(MGA_Buffer* buffer, const mgbyte* data, mgint length, mgint blockAlign)
{
	int channels = buffer->channels;
	buffer->samples.clear();
	for (mgint offset = 0; offset + 7 * channels <= length; offset += blockAlign)
	{
		const mgbyte* block = data + offset;
		mgint blockSize = std::min(blockAlign, length - offset);
		int coeff1[2], coeff2[2], delta[2], sample1[2], sample2[2];
		for (int c = 0; c < channels; c++)
		{
			int predictor = std::min<int>(block[c], 6);
			coeff1[c] = kMsCoeff1[predictor];
			coeff2[c] = kMsCoeff2[predictor];
			delta[c] = ReadInt16(block + channels + 2 * c);
			sample1[c] = ReadInt16(block + 3 * channels + 2 * c);
			sample2[c] = ReadInt16(block + 5 * channels + 2 * c);
		}
		for (int c = 0; c < channels; c++)
			buffer->samples.push_back((int16_t)sample2[c]);
		for (int c = 0; c < channels; c++)
			buffer->samples.push_back((int16_t)sample1[c]);
		int c = 0;
		for (mgint i = 7 * channels; i < blockSize; i++)
		{
			for (int shift = 4; shift >= 0; shift -= 4)
			{
				int nibble = (block[i] >> shift) & 15;
				int16_t sample = ClampSample((sample1[c] * coeff1[c] + sample2[c] * coeff2[c]) / 256 + (nibble - (nibble & 8 ? 16 : 0)) * delta[c]);
				sample2[c] = sample1[c];
				sample1[c] = sample;
				delta[c] = std::max(16, kMsAdaptation[nibble] * delta[c] / 256);
				buffer->samples.push_back(sample);
				c = (c + 1) % channels;
			}
		}
	}
}

static void DecodeImaAdpcm(MGA_Buffer* buffer, const mgbyte* data, mgint length, mgint blockAlign)
{
	int channels = buffer->channels;
	buffer->samples.clear();
	for (mgint offset = 0; offset + 4 * channels <= length; offset += blockAlign)
	{
		const mgbyte* block = data + offset;
		mgint dataBytes = std::min(blockAlign, length - offset) - 4 * channels;
		mgint frames = 1 + dataBytes / channels * 2;
		size_t first = buffer->samples.size();
		buffer->samples.resize(first + (size_t)frames * channels);
		int16_t* out = buffer->samples.data() + first;
		int predictor[2], index[2];
		for (int c = 0; c < channels; c++)
		{
			predictor[c] = ReadInt16(block + 4 * c);
			index[c] = std::min<int>(block[4 * c + 2], 88);
			out[c] = (int16_t)predictor[c];
		}
		for (mgint i = 0; i < dataBytes; i++)
		{
			int run = i / 4;
			int c = run % channels;
			mgint frame = 1 + run / channels * 8 + i % 4 * 2;
			for (int shift = 0; shift <= 4; shift += 4, frame++)
			{
				int nibble = (block[4 * channels + i] >> shift) & 15;
				int step = kImaSteps[index[c]];
				int diff = (step >> 3) + (nibble & 4 ? step : 0) + (nibble & 2 ? step >> 1 : 0) + (nibble & 1 ? step >> 2 : 0);
				predictor[c] = ClampSample(predictor[c] + (nibble & 8 ? -diff : diff));
				index[c] = std::max(0, std::min(88, index[c] + kImaIndex[nibble]));
				if (frame < frames)
					out[frame * channels + c] = (int16_t)predictor[c];
			}
		}
	}
}

static void FinishVoice(MGA_Voice* voice)
{
	voice->state = MGSoundState::Stopped;
	voice->position = 0;
}

static MGA_Buffer* CurrentBuffer(MGA_Voice* voice)
{
	if (!voice->dynamic)
		return voice->buffer;
	while (!voice->queue.empty() && voice->position >= voice->queue.front()->Frames())
	{
		voice->position -= voice->queue.front()->Frames();
		delete voice->queue.front();
		voice->queue.pop_front();
	}
	return voice->queue.empty() ? nullptr : voice->queue.front();
}

static const int16_t* FrameAt(MGA_Voice* voice, MGA_Buffer* buffer, mgint f, mgint loopEnd)
{
	static const int16_t silence[2] = {};
	f = std::max(f, 0);
	if (voice->dynamic)
	{
		for (auto queued : voice->queue)
		{
			if (f < queued->Frames())
				return queued->samples.data() + f * queued->channels;
			f -= queued->Frames();
		}
		return silence;
	}
	if (voice->looped && loopEnd > buffer->loopStart && f >= loopEnd)
		f = buffer->loopStart + (f - loopEnd) % (loopEnd - buffer->loopStart);
	return f < buffer->Frames() ? buffer->samples.data() + f * buffer->channels : silence;
}

static void MixVoice(MGA_Voice* voice, float* mix)
{
	float gainLeft = voice->volume * (voice->pan > 0 ? 1 - voice->pan : 1);
	float gainRight = voice->volume * (voice->pan < 0 ? 1 + voice->pan : 1);
	float rate = powf(2.0f, voice->pitch);

	for (int frame = 0; frame < MIX_FRAMES; frame++)
	{
		auto buffer = CurrentBuffer(voice);
		if (buffer == nullptr)
			return;

		mgint frames = buffer->Frames();
		mgint loopEnd = buffer->loopLength > 0 ? buffer->loopStart + buffer->loopLength : frames;
		if (voice->position >= (voice->looped ? loopEnd : frames))
		{
			if (voice->dynamic)
				continue;
			if (!voice->looped || loopEnd <= buffer->loopStart)
			{
				FinishVoice(voice);
				return;
			}
			voice->position = buffer->loopStart + fmod(voice->position - buffer->loopStart, loopEnd - buffer->loopStart);
		}

		// Catmull-Rom between the frames around the position; nearest-frame picking aliases badly at 44.1 to 48 kHz.
		mgint index = (mgint)voice->position;
		float t = (float)(voice->position - index);
		const int16_t* p[4];
		for (int i = 0; i < 4; i++)
			p[i] = FrameAt(voice, buffer, index - 1 + i, loopEnd);
		float out[2];
		for (int c = 0; c < 2; c++)
		{
			int channel = buffer->channels > 1 ? c : 0;
			float p0 = p[0][channel], p1 = p[1][channel], p2 = p[2][channel], p3 = p[3][channel];
			out[c] = p1 + 0.5f * t * (p2 - p0 + t * (2 * p0 - 5 * p1 + 4 * p2 - p3 + t * (3 * (p1 - p2) + p3 - p0)));
		}
		float left = out[0];
		float right = out[1];
		mix[frame * 2] += left * gainLeft;
		mix[frame * 2 + 1] += right * gainRight;

		voice->position += rate * buffer->sampleRate / MIX_RATE;
		voice->played++;
	}
}

static void* MixThread(void* arg)
{
	auto system = (MGA_System*)arg;
	float mix[MIX_FRAMES * 2];
	float output[MIX_FRAMES * 2];

	while (system->running)
	{
		memset(mix, 0, sizeof(mix));
		pthread_mutex_lock(&system->lock);
		for (auto voice : system->voices)
		{
			if (voice->state == MGSoundState::Playing)
				MixVoice(voice, mix);
		}
		pthread_mutex_unlock(&system->lock);

		for (int i = 0; i < MIX_FRAMES * 2; i++)
			output[i] = std::max(-1.0f, std::min(1.0f, mix[i] / 32768.0f));

		// Blocks until the port takes the next block, which paces the thread.
		sceAudioOutOutput(system->port, output);
	}
	return nullptr;
}

MGA_System* MGA_System_Create()
{
	mgps4_system_init();

	auto system = new MGA_System();
	pthread_mutex_init(&system->lock, nullptr);

	sceAudioOutInit();
	// The main port belongs to the system user (0xFF); a player's id is refused.
	system->port = sceAudioOutOpen(0xFF, ORBIS_AUDIO_OUT_PORT_TYPE_MAIN, 0, MIX_FRAMES, MIX_RATE, ORBIS_AUDIO_OUT_PARAM_FORMAT_FLOAT_STEREO);
	if (system->port < 0)
		mgps4_log("MGA: sceAudioOutOpen failed 0x%x\n", system->port);
	else
	{
		system->running = true;
		// Above the game's threads: a missed sceAudioOutOutput deadline is an audible gap.
		pthread_attr_t attributes;
		pthread_attr_init(&attributes);
		pthread_attr_setinheritsched(&attributes, PTHREAD_EXPLICIT_SCHED);
		sched_param priority = {};
		priority.sched_priority = 256;
		pthread_attr_setschedparam(&attributes, &priority);
		pthread_create(&system->thread, &attributes, MixThread, system);
		pthread_attr_destroy(&attributes);
	}

	s_system = system;
	return system;
}

void MGA_System_Destroy(MGA_System* system)
{
	assert(system != nullptr);

	if (system->running)
	{
		system->running = false;
		pthread_join(system->thread, nullptr);
		sceAudioOutClose(system->port);
	}
	pthread_mutex_destroy(&system->lock);
	s_system = nullptr;
	delete system;
}

mgint MGA_System_GetMaxInstances()
{
	return INT_MAX;
}

void MGA_System_SetReverbSettings(MGA_System* system, ReverbSettings& settings)
{
}

MGA_Buffer* MGA_Buffer_Create(MGA_System* system)
{
	assert(system != nullptr);
	return new MGA_Buffer();
}

void MGA_Buffer_Destroy(MGA_Buffer* buffer)
{
	assert(buffer != nullptr);

	if (s_system)
	{
		pthread_mutex_lock(&s_system->lock);
		for (auto voice : s_system->voices)
		{
			if (voice->buffer == buffer)
			{
				voice->buffer = nullptr;
				FinishVoice(voice);
			}
		}
		pthread_mutex_unlock(&s_system->lock);
	}
	delete buffer;
}

void MGA_Buffer_InitializeFormat(MGA_Buffer* buffer, mgbyte* waveHeader, mgbyte* waveData, mgint length, mgint loopStart, mgint loopLength)
{
	assert(buffer != nullptr);
	assert(waveHeader != nullptr);
	assert(waveData != nullptr);

	uint16_t format = *(uint16_t*)(waveHeader + 0);
	if (format == 0xFFFE)
		format = *(uint16_t*)(waveHeader + 24);
	buffer->channels = *(uint16_t*)(waveHeader + 2);
	buffer->sampleRate = *(uint32_t*)(waveHeader + 4);
	mgint blockAlign = *(uint16_t*)(waveHeader + 12);
	mgint bits = *(uint16_t*)(waveHeader + 14);

	if (format == 1 || format == 3)
		ConvertPCM(buffer, waveData, length, bits, format == 3);
	else if ((format == 2 || format == 0x11) && blockAlign > 0 && buffer->channels >= 1 && buffer->channels <= 2)
		(format == 2 ? DecodeMsAdpcm : DecodeImaAdpcm)(buffer, waveData, length, blockAlign);
	else
	{
		mgps4_log("MGA: unsupported wave format 0x%x\n", format);
		return;
	}
	buffer->loopStart = loopStart;
	buffer->loopLength = loopLength;
}

void MGA_Buffer_InitializePCM(MGA_Buffer* buffer, mgbyte* waveData, mgint offset, mgint length, mgint sampleBits, mgint sampleRate, mgint channels, mgint loopStart, mgint loopLength)
{
	assert(buffer != nullptr);
	assert(waveData != nullptr);

	buffer->channels = channels;
	buffer->sampleRate = sampleRate;
	ConvertPCM(buffer, waveData + offset, length, sampleBits, false);
	buffer->loopStart = loopStart;
	buffer->loopLength = loopLength;
}

void MGA_Buffer_InitializeXact(MGA_Buffer* buffer, mguint codec, mgbyte* waveData, mgint length, mgint sampleRate, mgint blockAlignment, mgint channels, mgint loopStart, mgint loopLength)
{
	// XMA and xWMA are Xbox codecs; as on OpenAL, only ADPCM wave banks play.
	if (codec != 2 || channels < 1 || channels > 2)
	{
		mgps4_log("MGA: XACT codec %u is not supported\n", codec);
		return;
	}
	buffer->channels = channels;
	buffer->sampleRate = sampleRate;
	DecodeMsAdpcm(buffer, waveData, length, (blockAlignment + 22) * channels);
	buffer->loopStart = loopStart;
	buffer->loopLength = loopLength;
}

mgulong MGA_Buffer_GetDuration(MGA_Buffer* buffer)
{
	assert(buffer != nullptr);
	return buffer->sampleRate ? (mgulong)buffer->Frames() * 1000 / buffer->sampleRate : 0;
}

MGA_Voice* MGA_Voice_Create(MGA_System* system, mgint sampleRate, mgint channels)
{
	assert(system != nullptr);

	auto voice = new MGA_Voice();
	voice->dynamic = sampleRate > 0;
	voice->sampleRate = sampleRate;
	voice->channels = channels;

	pthread_mutex_lock(&system->lock);
	system->voices.push_back(voice);
	pthread_mutex_unlock(&system->lock);
	return voice;
}

void MGA_Voice_Destroy(MGA_Voice* voice)
{
	assert(voice != nullptr);

	pthread_mutex_lock(&s_system->lock);
	mg_remove(s_system->voices, voice);
	pthread_mutex_unlock(&s_system->lock);

	while (!voice->queue.empty())
	{
		delete voice->queue.front();
		voice->queue.pop_front();
	}
	delete voice;
}

mgint MGA_Voice_GetBufferCount(MGA_Voice* voice)
{
	assert(voice != nullptr);

	pthread_mutex_lock(&s_system->lock);
	CurrentBuffer(voice);
	mgint count = (mgint)voice->queue.size();
	pthread_mutex_unlock(&s_system->lock);
	return count;
}

void MGA_Voice_SetBuffer(MGA_Voice* voice, MGA_Buffer* buffer)
{
	assert(voice != nullptr);

	pthread_mutex_lock(&s_system->lock);
	FinishVoice(voice);
	voice->buffer = buffer;
	pthread_mutex_unlock(&s_system->lock);
}

void MGA_Voice_AppendBuffer(MGA_Voice* voice, mgbyte* buffer, mguint size)
{
	assert(voice != nullptr);
	assert(buffer != nullptr);

	auto queued = new MGA_Buffer();
	queued->channels = voice->channels;
	queued->sampleRate = voice->sampleRate;
	ConvertPCM(queued, buffer, size, 16, false);

	pthread_mutex_lock(&s_system->lock);
	voice->queue.push_back(queued);
	pthread_mutex_unlock(&s_system->lock);
}

void MGA_Voice_Play(MGA_Voice* voice, mgbool looped)
{
	assert(voice != nullptr);

	pthread_mutex_lock(&s_system->lock);
	if (!voice->dynamic)
	{
		voice->position = 0;
		voice->played = 0;
		voice->looped = looped;
	}
	voice->state = MGSoundState::Playing;
	pthread_mutex_unlock(&s_system->lock);
}

void MGA_Voice_Pause(MGA_Voice* voice)
{
	assert(voice != nullptr);

	pthread_mutex_lock(&s_system->lock);
	if (voice->state == MGSoundState::Playing)
		voice->state = MGSoundState::Paused;
	pthread_mutex_unlock(&s_system->lock);
}

void MGA_Voice_Resume(MGA_Voice* voice)
{
	assert(voice != nullptr);

	pthread_mutex_lock(&s_system->lock);
	if (voice->state == MGSoundState::Paused)
		voice->state = MGSoundState::Playing;
	pthread_mutex_unlock(&s_system->lock);
}

void MGA_Voice_Stop(MGA_Voice* voice, mgbool immediate)
{
	assert(voice != nullptr);

	pthread_mutex_lock(&s_system->lock);
	// As XAudio2: a sound effect leaves its loop and plays out to the end.
	if (!immediate && !voice->dynamic && voice->state != MGSoundState::Stopped)
	{
		voice->looped = false;
		pthread_mutex_unlock(&s_system->lock);
		return;
	}
	FinishVoice(voice);
	while (!voice->queue.empty())
	{
		delete voice->queue.front();
		voice->queue.pop_front();
	}
	pthread_mutex_unlock(&s_system->lock);
}

MGSoundState MGA_Voice_GetState(MGA_Voice* voice)
{
	assert(voice != nullptr);
	return voice->state;
}

mgulong MGA_Voice_GetPosition(MGA_Voice* voice)
{
	assert(voice != nullptr);
	return voice->played * 1000 / MIX_RATE;
}

void MGA_Voice_SetPan(MGA_Voice* voice, mgfloat pan)
{
	assert(voice != nullptr);
	voice->pan = pan;
}

void MGA_Voice_SetPitch(MGA_Voice* voice, mgfloat pitch)
{
	assert(voice != nullptr);
	voice->pitch = pitch;
}

void MGA_Voice_SetVolume(MGA_Voice* voice, mgfloat volume)
{
	assert(voice != nullptr);
	voice->volume = volume;
}

void MGA_Voice_SetReverbMix(MGA_Voice* voice, mgfloat mix)
{
}

void MGA_Voice_SetFilterMode(MGA_Voice* voice, MGFilterMode mode, mgfloat filterQ, mgfloat frequency)
{
}

void MGA_Voice_ClearFilterMode(MGA_Voice* voice)
{
}

void MGA_Voice_Apply3D(MGA_Voice* voice, Listener& listener, Emitter& emitter, mgfloat distanceScale)
{
}
