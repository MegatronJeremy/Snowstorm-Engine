#include "Snowstorm/Render/FrameSlotRing.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <map>
#include <vector>

using namespace Snowstorm;

TEST_CASE("FrameSlotRing: a publish never lands on a copy that a frame in flight reads", "[tlas][ring]")
{
	constexpr uint64_t kFramesInFlight = 2;
	FrameSlotRing<int> ring;
	std::map<const int*, uint64_t> lastRead; // copy -> last frame that read it
	int* published = nullptr;

	// Publishes on some frames and not others, then each frame reads the published copy.
	for (uint64_t frame = 0; frame < 200; ++frame)
	{
		if (frame % 7 < 4 || frame % 11 == 0)
		{
			int& copy = ring.Acquire(frame);
			if (lastRead.contains(&copy))
			{
				// Frame `frame` has waited for frame `frame - kFramesInFlight`.
				CHECK(lastRead[&copy] + kFramesInFlight <= frame);
			}
			published = &copy;
		}
		if (published)
		{
			lastRead[published] = frame + 1;
		}
	}
	CHECK(ring.Size() <= FrameSlotRing<int>::kReuseDelay + 1);
}

TEST_CASE("FrameSlotRing: publishes with no frame in between reuse one copy", "[tlas][ring]")
{
	FrameSlotRing<int> ring;
	int& first = ring.Acquire(5);
	first = 1;
	for (int i = 0; i < 10; ++i)
	{
		CHECK(ring.Acquire(5) == 1);
	}
	CHECK(ring.Size() == 1);
}

TEST_CASE("FrameSlotRing: a released copy comes back after the reuse delay", "[tlas][ring]")
{
	FrameSlotRing<int> ring;
	ring.Acquire(1) = 10;
	ring.Acquire(2) = 20; // releases 10 at frame 2
	CHECK(ring.Size() == 2);
	CHECK(ring.Acquire(2 + FrameSlotRing<int>::kReuseDelay) == 10);
	CHECK(ring.Size() == 2);
}

TEST_CASE("PerFrameSlotValue: each slot is written once per publish", "[tlas][ring]")
{
	PerFrameSlotValue<int, 2> value;
	CHECK_FALSE(value.Refresh(0));

	value.Publish(7);
	CHECK(value.Refresh(0) == 7);
	CHECK_FALSE(value.Refresh(0));
	CHECK(value.Refresh(1) == 7);

	// Same number again, as a recycled driver handle would be: still a new value.
	value.Publish(7);
	CHECK(value.Refresh(1) == 7);
}

TEST_CASE("PerFrameSlotValue: a destroyed value is not written into a late slot", "[tlas][ring]")
{
	PerFrameSlotValue<int, 2> value;
	value.Publish(7);
	CHECK(value.Refresh(0) == 7);
	value.Forget(3); // not the current value
	value.Forget(7);
	CHECK_FALSE(value.Refresh(1));

	value.Publish(8);
	CHECK(value.Refresh(1) == 8);
}

TEST_CASE("KeyedWorkQueue: a key holds its latest work and a drain runs it once", "[tlas][ring]")
{
	KeyedWorkQueue<int> queue;
	const int a = 0;
	const int b = 0;
	std::vector<int> ran;

	// Three skipped frames of one owner, another owner queued in between.
	queue.Queue(&a, [&](const int slot)
	            { ran.push_back(10 + slot); });
	queue.Queue(&b, [&](const int slot)
	            { ran.push_back(20 + slot); });
	queue.Queue(&a, [&](const int slot)
	            { ran.push_back(30 + slot); });
	queue.Drain(1);
	CHECK(ran == std::vector<int>{31, 21});

	CHECK(queue.Empty());
	queue.Drain(1);
	CHECK(ran.size() == 2);
}

TEST_CASE("KeyedWorkQueue: cancelled work never runs", "[tlas][ring]")
{
	KeyedWorkQueue<> queue;
	const int owner = 0;
	int runs = 0;

	queue.Queue(&owner, [&]
	            { ++runs; });
	queue.Cancel(&owner);
	CHECK(queue.Empty());
	queue.Drain();
	CHECK(runs == 0);
}
