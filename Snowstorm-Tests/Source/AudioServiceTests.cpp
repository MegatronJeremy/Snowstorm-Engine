#include <catch2/catch_test_macros.hpp>

#include "Snowstorm/Audio/AudioService.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace Snowstorm;

namespace
{
	constexpr uint32_t kRate = 48000; // the offline device rate, so nothing is resampled
	constexpr uint32_t kBlock = 480;

	// S16 WAV holding a quiet first half and a loud second half, so the first audible block says
	// whether playback began at the start of the clip.
	class TempWav
	{
	public:
		TempWav(const char* name, const uint32_t frames, const uint16_t channels = 1, const uint32_t rate = kRate)
		    : m_Path(std::filesystem::temp_directory_path() / name)
		{
			std::ofstream file(m_Path, std::ios::binary);
			const auto u32 = [&file](const uint32_t v)
			{ file.write(reinterpret_cast<const char*>(&v), 4); };
			const auto u16 = [&file](const uint16_t v)
			{ file.write(reinterpret_cast<const char*>(&v), 2); };

			file.write("RIFF", 4);
			u32(36 + frames * channels * 2);
			file.write("WAVEfmt ", 8);
			u32(16);
			u16(1); // PCM
			u16(channels);
			u32(rate);
			u32(rate * channels * 2);
			u16(channels * 2);
			u16(16);
			file.write("data", 4);
			u32(frames * channels * 2);
			for (uint32_t i = 0; i < frames * channels; ++i)
			{
				u16(static_cast<uint16_t>(i < frames * channels / 2 ? 3277 : 16384)); // 0.1 and 0.5 of full scale
			}
		}

		~TempWav()
		{
			std::error_code ignored;
			std::filesystem::remove(m_Path, ignored);
		}

		[[nodiscard]] const std::filesystem::path& Path() const { return m_Path; }

	private:
		std::filesystem::path m_Path;
	};

	float RenderPeak(AudioService& audio)
	{
		std::array<float, kBlock * 2> frames{};
		audio.RenderOffline(frames.data(), kBlock);

		float peak = 0.0f;
		for (const float sample : frames)
		{
			peak = std::max(peak, std::abs(sample));
		}
		return peak;
	}

	// The decode runs on another thread, so anything that waits on it renders until a deadline rather than
	// for a number of blocks.
	template <typename Predicate>
	bool RenderUntil(Predicate done)
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (std::chrono::steady_clock::now() < deadline)
		{
			if (done())
			{
				return true;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return false;
	}

	std::optional<float> FirstAudiblePeak(AudioService& audio)
	{
		float peak = 0.0f;
		const bool heard = RenderUntil([&audio, &peak]
		                               { return (peak = RenderPeak(audio)) > 0.0f; });
		return heard ? std::optional(peak) : std::nullopt;
	}

	AudioService::InstanceId CreateFlat(AudioService& audio, const std::filesystem::path& path)
	{
		const AudioService::InstanceId id = audio.CreateInstance(path);
		audio.SetInstanceSpatial(id, false);
		return id;
	}
}

TEST_CASE("A missing clip fails in CreateInstance although the decode is async", "[audio][service]")
{
	AudioService audio(AudioService::Output::Offline);
	REQUIRE(audio.IsAvailable());

	CHECK(audio.CreateInstance("no/such/file.wav") == AudioService::NullInstance);
}

TEST_CASE("A voice played before its clip is decoded starts from the beginning", "[audio][service]")
{
	const TempWav wav("ss_audio_early.wav", kRate * 8);
	AudioService audio(AudioService::Output::Offline);
	const AudioService::InstanceId id = CreateFlat(audio, wav.Path());
	REQUIRE(id != AudioService::NullInstance);

	audio.Play(id);
	CHECK(audio.IsPlaying(id));

	const std::optional<float> peak = FirstAudiblePeak(audio);
	REQUIRE(peak.has_value());
	CHECK(*peak < 0.3f);
	CHECK(audio.IsPlaying(id));
}

TEST_CASE("A short clip played behind a queue of decodes is heard whole", "[audio][service]")
{
	// The queue keeps the job thread away from the short clip while the mixer is already running. Its clips
	// are resampled and downmixed, so each second of them takes a while to decode.
	std::vector<std::unique_ptr<TempWav>> queued;
	for (int i = 0; i < 32; ++i)
	{
		const std::string name = "ss_audio_queued" + std::to_string(i) + ".wav";
		queued.push_back(std::make_unique<TempWav>(name.c_str(), 44100 * 2, 8, 44100));
	}
	constexpr uint32_t kShortFrames = kRate / 5;
	const TempWav wav("ss_audio_short.wav", kShortFrames);
	AudioService audio(AudioService::Output::Offline);
	for (const std::unique_ptr<TempWav>& clip : queued)
	{
		REQUIRE(audio.CreateInstance(clip->Path()) != AudioService::NullInstance);
	}
	const AudioService::InstanceId id = CreateFlat(audio, wav.Path());
	audio.Play(id);

	// Rendered without sleeping: a mixer that runs past samples not yet decoded has to be faster than the
	// decode for this to notice, and a 1 ms sleep can last 15 ms on Windows.
	std::array<float, kBlock * 2> frames{};
	uint32_t audible = 0;
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (audio.IsPlaying(id) && std::chrono::steady_clock::now() < deadline)
	{
		audio.RenderOffline(frames.data(), kBlock);
		for (uint32_t i = 0; i < kBlock; ++i)
		{
			audible += std::abs(frames[i * 2]) > 0.05f ? 1u : 0u;
		}
		std::this_thread::yield();
	}

	CHECK_FALSE(audio.IsPlaying(id));
	CHECK(audible >= kShortFrames - 2); // the resampler holds back a frame
}

TEST_CASE("A looping voice set up before the decode finishes keeps playing past the end", "[audio][service]")
{
	const TempWav wav("ss_audio_loop.wav", kBlock * 4);
	AudioService audio(AudioService::Output::Offline);
	const AudioService::InstanceId id = CreateFlat(audio, wav.Path());
	audio.SetInstanceLooping(id, true);
	audio.Play(id);

	// The clip is four blocks long, so a twelfth audible block can only come from the loop.
	int audible = 0;
	CHECK(RenderUntil([&audio, &audible]
	                  { return (audible += RenderPeak(audio) > 0.0f ? 1 : 0) >= 12; }));
	CHECK(audio.IsPlaying(id));
}

TEST_CASE("A one-shot ends and Play restarts it from the beginning", "[audio][service]")
{
	const TempWav wav("ss_audio_oneshot.wav", kBlock * 8);
	AudioService audio(AudioService::Output::Offline);
	const AudioService::InstanceId id = CreateFlat(audio, wav.Path());
	audio.Play(id);
	REQUIRE(FirstAudiblePeak(audio).has_value());

	REQUIRE(RenderUntil([&audio, id]
	                    {
		                    RenderPeak(audio);
		                    return !audio.IsPlaying(id); }));

	audio.Play(id);
	// The mixer's resampler still holds the previous play's last frame, so the first block is skipped.
	REQUIRE(FirstAudiblePeak(audio).has_value());
	const float peak = RenderPeak(audio);
	CHECK(peak > 0.0f);
	CHECK(peak < 0.3f);
}

TEST_CASE("Thousands of voices can share a clip that is still decoding", "[audio][service]")
{
	const TempWav wav("ss_audio_shared.wav", kRate * 30);
	AudioService audio(AudioService::Output::Offline);

	std::vector<AudioService::InstanceId> ids;
	for (int i = 0; i < 2000; ++i)
	{
		ids.push_back(CreateFlat(audio, wav.Path()));
		REQUIRE(ids.back() != AudioService::NullInstance);
	}

	// The last one, not the one that started the decode, and after the one that did is gone.
	audio.DestroyInstance(ids.front());
	audio.Play(ids.back());
	const std::optional<float> peak = FirstAudiblePeak(audio);
	REQUIRE(peak.has_value());
	CHECK(*peak < 0.3f);

	for (const AudioService::InstanceId id : ids)
	{
		audio.DestroyInstance(id);
	}
}

TEST_CASE("Voices can be destroyed, and the service torn down, while clips are decoding", "[audio][service]")
{
	const TempWav wav("ss_audio_teardown.wav", kRate * 30);
	AudioService audio(AudioService::Output::Offline);

	// Destroying the only voice of a clip frees its data, so each pass starts a fresh decode.
	for (int i = 0; i < 20; ++i)
	{
		const AudioService::InstanceId id = CreateFlat(audio, wav.Path());
		REQUIRE(id != AudioService::NullInstance);
		audio.Play(id);
		RenderPeak(audio);
		audio.DestroyInstance(id);
		CHECK_FALSE(audio.IsPlaying(id));
	}

	// Two voices sharing one decode, left for the destructor.
	const AudioService::InstanceId first = CreateFlat(audio, wav.Path());
	const AudioService::InstanceId second = CreateFlat(audio, wav.Path());
	REQUIRE(first != AudioService::NullInstance);
	REQUIRE(second != AudioService::NullInstance);
	audio.Play(first);
	audio.DestroyInstance(second);
}
