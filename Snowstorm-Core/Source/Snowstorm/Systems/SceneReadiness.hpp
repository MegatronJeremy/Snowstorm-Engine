#pragma once

#include <cstdint>

namespace Snowstorm
{
	// "Scene is ready": no asset loads or shader compiles pending for kSettleFrames consecutive frames.
	// The settle window exists because the resolve systems request their assets during a frame, so the
	// pending count reads 0 on the frames between a scene load and its first request.
	class SceneReadiness
	{
	public:
		static constexpr uint32_t kSettleFrames = 2;

		// Call once per frame. Returns true once the scene has been idle for kSettleFrames frames.
		bool Update(const uint32_t pendingAssets, const uint32_t pendingShaders)
		{
			const bool wasReady = Ready();
			if (pendingAssets > 0 || pendingShaders > 0)
				m_IdleFrames = 0;
			else if (m_IdleFrames < kSettleFrames)
				++m_IdleFrames;
			m_BecameReady = !wasReady && Ready();
			return Ready();
		}

		// True only on the Update call that turned the scene Ready (not-ready to ready). A scene that loads
		// more later and settles again reports it again.
		[[nodiscard]] bool BecameReady() const { return m_BecameReady; }

		[[nodiscard]] bool Ready() const { return m_IdleFrames >= kSettleFrames; }

		void Reset()
		{
			m_IdleFrames = 0;
			m_BecameReady = false;
		}

	private:
		uint32_t m_IdleFrames = 0;
		bool m_BecameReady = false;
	};
}
