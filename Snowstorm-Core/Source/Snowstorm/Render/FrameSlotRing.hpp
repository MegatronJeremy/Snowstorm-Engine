#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

// CPU-side data that frames in flight read while the next version is being written (#11). The types are
// GPU-free: the caller supplies the frame counter or frame slot that its fence wait has made safe.
namespace Snowstorm
{
	// Copies of a resource the CPU rewrites between frames. `frame` counts begun frames: it advances after the
	// fence wait, so frames up to `frame` minus the frames in flight have completed on the GPU.
	template <typename T>
	class FrameSlotRing
	{
	public:
		// One more than the frames in flight, the margin every other retire delay in the engine uses.
		static constexpr uint64_t kReuseDelay = 3;

		// The copy to overwrite and publish next: no frame in flight reads it. The reference is valid until the
		// next Acquire.
		T& Acquire(const uint64_t frame)
		{
			// Published and no frame begun since, so nothing has read it. This keeps the ring bounded while frames
			// are skipped (minimized window) and publishes go on.
			if (!m_Slots.empty() && m_PublishedAt == frame)
			{
				return m_Slots[m_Current].Value;
			}

			size_t next = 0;
			while (next < m_Slots.size() && (next == m_Current || m_Slots[next].ReleasedAt + kReuseDelay > frame))
			{
				++next;
			}
			if (!m_Slots.empty())
			{
				m_Slots[m_Current].ReleasedAt = frame;
			}
			if (next == m_Slots.size())
			{
				m_Slots.emplace_back();
			}
			m_Current = next;
			m_PublishedAt = frame;
			return m_Slots[next].Value;
		}

		[[nodiscard]] size_t Size() const { return m_Slots.size(); }

	private:
		struct Slot
		{
			T Value{};
			uint64_t ReleasedAt = 0; // frame at which it stopped being the published copy
		};

		std::vector<Slot> m_Slots;
		size_t m_Current = 0;
		uint64_t m_PublishedAt = 0;
	};

	// Work that waits for the next begun frame. A key holds one entry, so requests made while frames are skipped
	// replace each other instead of accumulating. Main thread only.
	template <typename... Args>
	class KeyedWorkQueue
	{
	public:
		using Fn = std::function<void(Args...)>;

		void Queue(const void* key, Fn fn)
		{
			for (Entry& e : m_Entries)
			{
				if (e.Key == key)
				{
					e.Work = std::move(fn);
					return;
				}
			}
			m_Entries.push_back({key, std::move(fn)});
		}

		// The owner of `key` is being destroyed.
		void Cancel(const void* key)
		{
			std::erase_if(m_Entries, [key](const Entry& e)
			              { return e.Key == key; });
		}

		// Runs every entry once, in the order the keys were first queued.
		void Drain(Args... args)
		{
			std::vector<Entry> entries;
			entries.swap(m_Entries);
			for (Entry& e : entries)
			{
				e.Work(args...);
			}
		}

		[[nodiscard]] bool Empty() const { return m_Entries.empty(); }

	private:
		struct Entry
		{
			const void* Key;
			Fn Work;
		};

		std::vector<Entry> m_Entries;
	};

	// One value mirrored into a copy per frame slot (a descriptor in each slot's set). A copy is brought up to
	// date only when its slot comes round, after that slot's fence wait.
	template <typename T, uint32_t SlotCount>
	class PerFrameSlotValue
	{
	public:
		void Publish(const T value)
		{
			m_Value = value;
			++m_Version;
		}

		// The value is being destroyed: slots not yet refreshed must not be handed it.
		void Forget(const T value)
		{
			if (m_Value == value)
			{
				m_Value = T{};
			}
		}

		// The value to write into `slot`'s copy, or nothing when the copy is current or there is no value.
		std::optional<T> Refresh(const uint32_t slot)
		{
			if (m_Value == T{} || m_Written[slot] == m_Version)
			{
				return std::nullopt;
			}
			m_Written[slot] = m_Version;
			return m_Value;
		}

	private:
		T m_Value{};
		uint64_t m_Version = 0; // a handle value can be recycled by the driver, so currency is by version
		std::array<uint64_t, SlotCount> m_Written{};
	};
}
