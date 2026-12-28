#include "AudioService.hpp"

#include "Snowstorm/Core/EngineCVars.hpp"
#include "Snowstorm/Audio/StreamRing.hpp"
#include "Snowstorm/Core/Log.hpp"

#include <miniaudio.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace Snowstorm
{
	struct AudioService::Impl
	{
		ma_engine Engine{};

		// A sound, plus (for the in-memory case) the buffer it reads from. ma_sound is not movable once
		// started and ma_audio_buffer holds a pointer into Pcm, so all three are owned together through
		// stable heap allocations rather than as map values that could move or fall out of step.
		struct Entry
		{
			Scope<ma_sound> Sound;
			Scope<ma_audio_buffer> Buffer; // null for file-backed sounds
			std::vector<uint8_t> Pcm;      // the copy Buffer points into; empty for file-backed sounds
			std::string File;              // empty for PCM sounds
		};
		std::unordered_map<InstanceId, Entry> Sounds;

		// Streams are not in the instance table: their producers hold raw pointers and never look them up
		// by id. Tracked here only so the destructor can reclaim any the caller did not.
		std::vector<StreamHandle*> Streams;

		// Lives on Impl rather than being a private member of AudioService so it can return ma_sound*
		// without that type appearing in the header.
		[[nodiscard]] ma_sound* Find(const InstanceId id) const
		{
			const auto it = Sounds.find(id);
			return it != Sounds.end() ? it->second.Sound.get() : nullptr;
		}
	};

	AudioService::AudioService(const Output output)
	    : m_Offline(output == Output::Offline)
	{
		if (!m_Offline && !CVars::AudioEnabled.Get())
		{
			SS_CORE_INFO("Audio: disabled (audio.enabled=0); no output device opened.");
			return;
		}

		auto impl = CreateScope<Impl>();

		// The default config picks the default playback device and its native sample rate, which is what a
		// game should do: resampling to a hardcoded rate costs quality and latency for nothing. Without a
		// device there is no native rate or layout, so both have to be named.
		ma_engine_config config = ma_engine_config_init();
		if (m_Offline)
		{
			config.noDevice = MA_TRUE;
			config.channels = 2;
			config.sampleRate = 48000;
		}
		if (const ma_result result = ma_engine_init(&config, &impl->Engine); result != MA_SUCCESS)
		{
			// Not an error: a machine with no sound card, or one whose device is exclusively held by
			// something else, must still run. Every call below no-ops from here.
			SS_CORE_WARN("Audio: no output device ({}); running silently.", ma_result_description(result));
			return;
		}

		m_Impl = std::move(impl);

		m_MasterVolume = CVars::AudioMasterVolume.Get();
		ma_engine_set_volume(&m_Impl->Engine, m_MasterVolume);

		const ma_device* device = ma_engine_get_device(&m_Impl->Engine);
		SS_CORE_INFO("Audio: '{}' at {} Hz, {} channels.",
		             device != nullptr ? device->playback.name : "<unknown device>",
		             ma_engine_get_sample_rate(&m_Impl->Engine),
		             ma_engine_get_channels(&m_Impl->Engine));
	}

	AudioService::~AudioService()
	{
		if (!m_Impl)
		{
			return;
		}

		// Order matters: every sound must be torn down before the engine that mixes it. ma_engine_uninit
		// stops and joins the callback thread, so doing it the other way round would leave that thread
		// walking sounds as they are freed.
		for (auto& [id, entry] : m_Impl->Sounds)
		{
			ma_sound_uninit(entry.Sound.get());
			if (entry.Buffer)
			{
				ma_audio_buffer_uninit(entry.Buffer.get());
			}
		}
		m_Impl->Sounds.clear();

		for (StreamHandle* stream : m_Impl->Streams)
		{
			DestroyStreamObject(stream);
		}
		m_Impl->Streams.clear();

		ma_engine_uninit(&m_Impl->Engine);
	}

	AudioService::InstanceId AudioService::CreateInstance(const std::filesystem::path& path)
	{
		if (!m_Impl)
		{
			return NullInstance;
		}

		auto sound = CreateScope<ma_sound>();

		// MA_SOUND_FLAG_DECODE keeps the whole clip decoded in memory rather than streaming it: a sound
		// effect is small and re-triggered often, and decoding on the audio thread is what causes dropouts.
		// Long music beds are the case for streaming, which is a flag change here when something needs it.
		// MA_SOUND_FLAG_ASYNC moves that decode off this thread. The file is still opened and its header
		// read before this returns, so a missing or unrecognised file fails here.
		//
		// Only the first live voice of a file asks for it. The later ones share that voice's decoded data,
		// so they cost nothing here either way, and an async one would hold a slot in miniaudio's job queue
		// until the decode ends. The queue has 1024 slots, and filling it fails the call and then hangs
		// DestroyInstance.
		//
		// MA_SOUND_FLAG_UNKNOWN_LENGTH is not about the length: it makes miniaudio keep the decoded data in
		// pages, which report "busy" until samples exist. With a known length it preallocates the whole clip
		// as silence, and a voice played early runs its cursor through it, losing the start of the clip.
		// Shared voices need it too, since they read the same data while it is still decoding.
		const std::string pathStr = path.string();
		const bool shared = std::ranges::any_of(m_Impl->Sounds, [&pathStr](const auto& voice)
		                                        { return voice.second.File == pathStr; });
		const ma_uint32 flags = MA_SOUND_FLAG_DECODE | MA_SOUND_FLAG_UNKNOWN_LENGTH |
		                        (shared ? 0u : static_cast<ma_uint32>(MA_SOUND_FLAG_ASYNC));
		if (const ma_result result = ma_sound_init_from_file(&m_Impl->Engine, pathStr.c_str(), flags,
		                                                     nullptr, nullptr, sound.get());
		    result != MA_SUCCESS)
		{
			SS_CORE_ERROR("Audio: cannot load '{}' ({})", pathStr, ma_result_description(result));
			return NullInstance;
		}

		const InstanceId id = m_NextInstanceId++;
		m_Impl->Sounds.emplace(id, Impl::Entry{std::move(sound), nullptr, {}, pathStr});
		return id;
	}

	void AudioService::DestroyInstance(const InstanceId id)
	{
		if (!m_Impl)
		{
			return;
		}
		if (const auto it = m_Impl->Sounds.find(id); it != m_Impl->Sounds.end())
		{
			// Sound before buffer: the sound reads from the buffer, so tearing the buffer down first
			// would leave a live reader pointing at freed memory.
			ma_sound_uninit(it->second.Sound.get());
			if (it->second.Buffer)
			{
				ma_audio_buffer_uninit(it->second.Buffer.get());
			}
			m_Impl->Sounds.erase(it);
		}
	}

	void AudioService::Play(const InstanceId id)
	{
		if (ma_sound* sound = m_Impl ? m_Impl->Find(id) : nullptr)
		{
			// Restart from the beginning rather than resuming: a re-trigger is what a caller asking to
			// play a stopped one-shot means. ma_sound_start alone would continue from where Stop left off.
			ma_sound_seek_to_pcm_frame(sound, 0);
			ma_sound_start(sound);
		}
	}

	void AudioService::Stop(const InstanceId id)
	{
		if (ma_sound* sound = m_Impl ? m_Impl->Find(id) : nullptr)
		{
			ma_sound_stop(sound);
		}
	}

	bool AudioService::IsPlaying(const InstanceId id) const
	{
		const ma_sound* sound = m_Impl ? m_Impl->Find(id) : nullptr;
		return sound != nullptr && ma_sound_is_playing(sound) == MA_TRUE;
	}

	void AudioService::SetInstanceVolume(const InstanceId id, const float volume)
	{
		if (ma_sound* sound = m_Impl ? m_Impl->Find(id) : nullptr)
		{
			ma_sound_set_volume(sound, volume);
		}
	}

	void AudioService::SetInstancePitch(const InstanceId id, const float pitch)
	{
		if (ma_sound* sound = m_Impl ? m_Impl->Find(id) : nullptr)
		{
			ma_sound_set_pitch(sound, pitch);
		}
	}

	void AudioService::SetInstanceLooping(const InstanceId id, const bool loop)
	{
		if (ma_sound* sound = m_Impl ? m_Impl->Find(id) : nullptr)
		{
			ma_sound_set_looping(sound, loop ? MA_TRUE : MA_FALSE);
		}
	}

	AudioService::InstanceId AudioService::CreateInstanceFromPcm(const void* frames, const uint64_t frameCount,
	                                                             const PcmFormat format, const uint32_t channels,
	                                                             const uint32_t sampleRate)
	{
		if (!m_Impl || frames == nullptr || frameCount == 0 || channels == 0 || sampleRate == 0)
		{
			return NullInstance;
		}

		ma_format maFormat = ma_format_u8;
		uint32_t bytesPerSample = 1;
		switch (format)
		{
		case PcmFormat::U8:
			maFormat = ma_format_u8;
			bytesPerSample = 1;
			break;
		case PcmFormat::S16:
			maFormat = ma_format_s16;
			bytesPerSample = 2;
			break;
		case PcmFormat::F32:
			maFormat = ma_format_f32;
			bytesPerSample = 4;
			break;
		}

		Impl::Entry entry{};
		entry.Pcm.resize(static_cast<size_t>(frameCount) * channels * bytesPerSample);
		std::memcpy(entry.Pcm.data(), frames, entry.Pcm.size());

		entry.Buffer = CreateScope<ma_audio_buffer>();
		ma_audio_buffer_config bufferConfig =
		    ma_audio_buffer_config_init(maFormat, channels, frameCount, entry.Pcm.data(), nullptr);
		bufferConfig.sampleRate = sampleRate; // miniaudio resamples to the device rate on playback
		if (const ma_result result = ma_audio_buffer_init(&bufferConfig, entry.Buffer.get()); result != MA_SUCCESS)
		{
			SS_CORE_ERROR("Audio: cannot wrap PCM ({})", ma_result_description(result));
			return NullInstance;
		}

		entry.Sound = CreateScope<ma_sound>();
		if (const ma_result result = ma_sound_init_from_data_source(&m_Impl->Engine, entry.Buffer.get(),
		                                                            0, nullptr, entry.Sound.get());
		    result != MA_SUCCESS)
		{
			ma_audio_buffer_uninit(entry.Buffer.get());
			SS_CORE_ERROR("Audio: cannot create a sound from PCM ({})", ma_result_description(result));
			return NullInstance;
		}

		const InstanceId id = m_NextInstanceId++;
		m_Impl->Sounds.emplace(id, std::move(entry));
		return id;
	}

	void AudioService::SetInstancePanLaw(const InstanceId id, const PanLaw law)
	{
		if (ma_sound* sound = m_Impl ? m_Impl->Find(id) : nullptr)
		{
			ma_sound_set_pan_mode(sound, law == PanLaw::ConstantSum ? ma_pan_mode_pan : ma_pan_mode_balance);
		}
	}

	void AudioService::SetInstancePan(const InstanceId id, const float pan)
	{
		if (ma_sound* sound = m_Impl ? m_Impl->Find(id) : nullptr)
		{
			ma_sound_set_pan(sound, pan);
		}
	}

	// A generator-backed source. The vtable is hand-rolled rather than using ma_pcm_rb directly as a
	// data source because the underrun policy matters: an empty ring must read as SILENCE, not as
	// end-of-stream, or the first time the producer falls behind the sound stops for good.
	struct AudioService::StreamHandle
	{
		ma_data_source_base Base{};
		Scope<StreamRing> Ring;
		ma_sound Sound{};
		ma_format Format = ma_format_f32;
		uint32_t Channels = 2;
		uint32_t SampleRate = 48000;
		bool SoundReady = false;
	};

	namespace
	{
		AudioService::StreamHandle* AsStream(ma_data_source* ds)
		{
			return static_cast<AudioService::StreamHandle*>(ds);
		}

		ma_result StreamRead(ma_data_source* ds, void* framesOut, const ma_uint64 frameCount, ma_uint64* framesRead)
		{
			AsStream(ds)->Ring->Read(framesOut, frameCount);

			// Always reports frameCount so the engine keeps pulling: reporting short would let miniaudio
			// treat this as a finished sound.
			if (framesRead != nullptr)
			{
				*framesRead = frameCount;
			}
			return MA_SUCCESS;
		}

		ma_result StreamSeek(ma_data_source*, ma_uint64)
		{
			return MA_SUCCESS; // a live stream has no position; succeed so nothing treats it as an error
		}

		ma_result StreamGetFormat(ma_data_source* ds, ma_format* format, ma_uint32* channels,
		                          ma_uint32* sampleRate, ma_channel*, size_t)
		{
			const auto* stream = AsStream(ds);
			if (format != nullptr)
			{
				*format = stream->Format;
			}
			if (channels != nullptr)
			{
				*channels = stream->Channels;
			}
			if (sampleRate != nullptr)
			{
				*sampleRate = stream->SampleRate;
			}
			return MA_SUCCESS;
		}

		constexpr ma_data_source_vtable kStreamVTable = {
		    StreamRead,
		    StreamSeek,
		    StreamGetFormat,
		    nullptr, // no cursor: a stream has no absolute position
		    nullptr, // no length: it is endless by definition
		    nullptr,
		    0,
		};

		ma_format ToMaFormat(const AudioService::PcmFormat format)
		{
			switch (format)
			{
			case AudioService::PcmFormat::U8:
				return ma_format_u8;
			case AudioService::PcmFormat::S16:
				return ma_format_s16;
			case AudioService::PcmFormat::F32:
				return ma_format_f32;
			}
			return ma_format_u8;
		}
	}

	AudioService::StreamHandle* AudioService::CreateStream(const PcmFormat format, const uint32_t channels,
	                                                       const uint32_t sampleRate, const uint32_t capacityFrames)
	{
		if (!m_Impl || channels == 0 || sampleRate == 0 || capacityFrames == 0)
		{
			return nullptr;
		}

		auto stream = CreateScope<StreamHandle>();
		stream->Format = ToMaFormat(format);
		stream->Channels = channels;
		stream->SampleRate = sampleRate;

		stream->Ring = CreateScope<StreamRing>(format, channels, capacityFrames);
		if (!stream->Ring->Valid())
		{
			SS_CORE_ERROR("Audio: cannot create a stream ring buffer");
			return nullptr;
		}

		ma_data_source_config dsConfig = ma_data_source_config_init();
		dsConfig.vtable = &kStreamVTable;
		if (ma_data_source_init(&dsConfig, &stream->Base) != MA_SUCCESS)
		{
			SS_CORE_ERROR("Audio: cannot create a stream data source");
			return nullptr;
		}

		if (const ma_result result =
		        ma_sound_init_from_data_source(&m_Impl->Engine, &stream->Base, 0, nullptr, &stream->Sound);
		    result != MA_SUCCESS)
		{
			ma_data_source_uninit(&stream->Base);
			SS_CORE_ERROR("Audio: cannot create a stream sound ({})", ma_result_description(result));
			return nullptr;
		}
		stream->SoundReady = true;
		ma_sound_start(&stream->Sound);

		StreamHandle* raw = stream.release();
		m_Impl->Streams.emplace_back(raw);
		return raw;
	}

	void AudioService::DestroyStream(StreamHandle* stream)
	{
		if (!m_Impl || stream == nullptr)
		{
			return;
		}
		std::erase_if(m_Impl->Streams, [stream](const StreamHandle* s)
		              { return s == stream; });
		DestroyStreamObject(stream);
	}

	void AudioService::DestroyStreamObject(StreamHandle* stream)
	{
		// Sound first: it is the reader, and tearing the ring down under a live reader is the one ordering
		// that corrupts rather than merely stops.
		if (stream->SoundReady)
		{
			ma_sound_uninit(&stream->Sound);
		}
		ma_data_source_uninit(&stream->Base);
		delete stream;
	}

	uint32_t AudioService::StreamWrite(StreamHandle* stream, const void* frames, const uint32_t frameCount)
	{
		if (stream == nullptr || frames == nullptr || frameCount == 0)
		{
			return 0;
		}

		return stream->Ring->Write(frames, frameCount);
	}

	void AudioService::StreamFlush(StreamHandle* stream)
	{
		if (stream != nullptr)
		{
			stream->Ring->RequestFlush();
		}
	}

	uint32_t AudioService::StreamWritableFrames(const StreamHandle* stream) const
	{
		if (stream == nullptr)
		{
			return 0;
		}
		return stream->Ring->WritableFrames();
	}

	void AudioService::RenderOffline(float* frames, const uint32_t frameCount)
	{
		if (m_Impl && m_Offline)
		{
			ma_engine_read_pcm_frames(&m_Impl->Engine, frames, frameCount, nullptr);
		}
	}

	uint32_t AudioService::GetSampleRate() const
	{
		return m_Impl ? ma_engine_get_sample_rate(&m_Impl->Engine) : 0;
	}

	void AudioService::SetListener(const glm::vec3& position, const glm::vec3& forward, const glm::vec3& up)
	{
		if (!m_Impl)
		{
			return;
		}
		constexpr ma_uint32 listenerIndex = 0;
		ma_engine_listener_set_position(&m_Impl->Engine, listenerIndex, position.x, position.y, position.z);
		ma_engine_listener_set_direction(&m_Impl->Engine, listenerIndex, forward.x, forward.y, forward.z);
		ma_engine_listener_set_world_up(&m_Impl->Engine, listenerIndex, up.x, up.y, up.z);
	}

	void AudioService::SetInstanceSpatial(const InstanceId id, const bool enabled)
	{
		if (ma_sound* sound = m_Impl ? m_Impl->Find(id) : nullptr)
		{
			ma_sound_set_spatialization_enabled(sound, enabled ? MA_TRUE : MA_FALSE);
		}
	}

	void AudioService::SetInstancePosition(const InstanceId id, const glm::vec3& position)
	{
		if (ma_sound* sound = m_Impl ? m_Impl->Find(id) : nullptr)
		{
			ma_sound_set_position(sound, position.x, position.y, position.z);
		}
	}

	void AudioService::SetInstanceDistances(const InstanceId id, const float minDistance, const float maxDistance)
	{
		if (ma_sound* sound = m_Impl ? m_Impl->Find(id) : nullptr)
		{
			ma_sound_set_min_distance(sound, minDistance);
			ma_sound_set_max_distance(sound, maxDistance);
		}
	}

	void AudioService::OnUpdate(Timestep)
	{
		if (const float cvarVolume = CVars::AudioMasterVolume.Get(); cvarVolume != m_MasterVolume)
		{
			SetMasterVolume(cvarVolume);
		}
	}

	void AudioService::SetMasterVolume(const float volume)
	{
		m_MasterVolume = volume;
		if (m_Impl)
		{
			ma_engine_set_volume(&m_Impl->Engine, volume);
		}
	}
}
