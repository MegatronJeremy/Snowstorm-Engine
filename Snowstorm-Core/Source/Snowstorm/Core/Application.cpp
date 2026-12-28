#include "Application.hpp"

#include <GLFW/glfw3.h>

#include <ranges>

#include "Snowstorm/Assets/SourceHashIndex.hpp"
#include "Snowstorm/Core/CoreServices.hpp"
#include "Snowstorm/Core/EngineCVars.hpp"
#include "Snowstorm/Core/JobSystem.hpp"
#include "Snowstorm/Debug/Instrumentor.hpp"
#include "Snowstorm/Render/PerfBench.hpp"
#include "Snowstorm/Render/Renderer.hpp"
#include "Snowstorm/Render/RendererService.hpp"
#include "Snowstorm/Render/Texture.hpp"

#include <array>
#include <chrono>
#include <fstream>

namespace Snowstorm
{
	namespace
	{
		// Averages N values over a fixed window of frames for the headless periodic logs.
		template <size_t N>
		class WindowAverage
		{
		public:
			static constexpr int kWindowFrames = 60;

			// True once a full window has been added, with its mean in `mean`. The next window starts empty.
			bool Add(const std::array<double, N>& sample, std::array<double, N>& mean)
			{
				for (size_t i = 0; i < N; ++i)
				{
					m_Sum[i] += sample[i];
				}
				if (++m_Frames < kWindowFrames)
				{
					return false;
				}
				for (size_t i = 0; i < N; ++i)
				{
					mean[i] = m_Sum[i] / m_Frames;
				}
				m_Sum = {};
				m_Frames = 0;
				return true;
			}

		private:
			std::array<double, N> m_Sum{};
			int m_Frames = 0;
		};
	}

	Application* Application::s_Instance = nullptr;

	Application::Application(const std::string& name)
	{
		SS_PROFILE_FUNCTION();

		SS_CORE_ASSERT(!s_Instance, "Application already exists!");
		s_Instance = this;

		m_Window = Window::Create(WindowProps(name));
		m_Window->SetEventCallback(SS_BIND_EVENT_FN(OnEvent));

		m_EventBus = CreateScope<EventBus>();

		// TODO think about this (but it's probably fine)
		m_ServiceManager = CreateScope<ServiceManager>();

		m_LayerStack = CreateScope<LayerStack>();

		Renderer::Init(m_Window->GetNativeWindow());

		// GPU subsystems (renderer + shader/mesh caches) are application-scoped and device-bound, so they
		// register here — after the device exists, before any World is created. Shared across all Worlds.
		RegisterCoreServices(*m_ServiceManager);

		// Component reflection (RTTR) + editor/serializer registration happen via per-component static
		// initializers (RTTR_REGISTRATION + AUTO_REGISTER_COMPONENT). Snowstorm-Core is a static lib, so
		// the executables link it WHOLE_ARCHIVE to keep those initializer TUs from being dropped — there
		// is no manual registration list to call here.
	}

	Application::~Application()
	{
		SS_PROFILE_FUNCTION();

		// Drain the job pool before the layers free their worlds. Async asset loads capture their World's
		// AssetManagerSingleton, and the pool (a service) outlives the layers, so a cook still running here
		// would write into a freed World. The same safe point the editor's CloseProject takes.
		// Abort cold texture cooks first, otherwise this wait lasts for the whole compression queue.
		Texture::AbortCooking();
		m_ServiceManager->GetService<JobSystem>().WaitAll();
		SourceHashIndex::Get().Save();

		// Finish all in-flight GPU work before tearing down layers/worlds, which destroy GPU
		// resources (textures, descriptor sets, views). Without this they can be destroyed while
		// still referenced by the last submitted command buffer -> "in use by command buffer"
		// validation errors on shutdown.
		Renderer::WaitIdle();

		m_LayerStack.reset();

		Renderer::ShutdownImGuiBackend();

		m_ServiceManager.reset();

		m_Window.reset();
		Renderer::Shutdown();
	}

	void Application::Run()
	{
		SS_PROFILE_FUNCTION();

		// Smoke-test hook: if the smoke.frames CVar is a positive integer, run that many frames and
		// then exit cleanly. Lets automated smoke tests boot the app, exercise the init/update/
		// shutdown path, and return a real exit code without a human closing the window. Zero (the
		// normal case) -> runs until the window is closed.
		uint64_t smokeFramesLeft = 0;
		bool smokeMode = false;
		const auto smokeRunStart = std::chrono::steady_clock::now();
		auto lastSettleLog = smokeRunStart;
		constexpr auto kSettleLogInterval = std::chrono::seconds(10);
		if (const int smokeFrames = CVars::SmokeFrames.Get(); smokeFrames > 0)
		{
			smokeMode = true;
			smokeFramesLeft = static_cast<uint64_t>(smokeFrames);
			SS_CORE_INFO("Smoke mode: running {0} frames then exiting.", smokeFramesLeft);
		}

		// Frame-time watchdog: when debug.max_frame_ms > 0, a single CPU frame exceeding it logs [error].
		// The smoke harness treats [error] as failure, so a per-frame stall (hitch/freeze) that the
		// N-frames-then-exit smoke would otherwise sail past becomes a hard, headless-reproducible failure.
		const int maxFrameMs = CVars::MaxFrameMs.Get();
		uint64_t frameNo = 0;

		// Headless profiler capture: if profile.capture_frames > 0, request a capture once profile.capture_delay
		// frames have passed. The delay must clear STARTUP ASSET STREAMING (in-flight mesh/texture loads run
		// for ~15-20 frames on a big scene like Sponza) -- capturing during it clobbers the steady-state
		// per-system averages (AssetLoadSystem alone read ~6ms/frame averaged, but is really ~19ms for the
		// first ~18 frames then 0). Default 60 clears typical scenes; raise it for larger ones.
		const int profileCaptureFrames = CVars::ProfileCaptureFrames.Get();
		const auto profileCaptureDelay = static_cast<uint64_t>(std::max(0, CVars::ProfileCaptureDelay.Get()));
		bool profileRequested = false;

		// Headless frame-stats accumulation (debug.frame_stats): average the frame / GPU-wait / GPU-frame
		// over a ~1s window and log the split, so the CPU-vs-GPU-bound question is answerable without the
		// editor Performance panel. CPU-submit = total frame - GPU present-wait (the fence stall folded
		// into RenderSystem). Off unless the CVar is set.
		const bool frameStats = CVars::FrameStats.Get();
		WindowAverage<3> frameStatsWindow;

		// Headless PSNR/SSIM windowed logging (render.metrics.log); see the log block below.
		const bool metricsLog = CVars::MetricsLog.Get();
		WindowAverage<2> metricsWindow;

		// Headless GPU perf benchmark (perf.bench.frames > 0): accumulate the per-pass GPU timings over a
		// fixed frame budget (past warmup), write an averaged JSON, then exit. The GPU analogue of smoke mode
		// — Scripts/perf-bench.py drives RT-effect configs + diffs a committed baseline. Off unless set.
		const int perfBenchFrames = CVars::PerfBenchFrames.Get();
		const bool perfBenchMode = perfBenchFrames > 0;
		PerfBenchAccumulator perfBench;
		// Warmup ends when the GPU frame time stops moving, not after a fixed count. The old 15 frames was
		// ~0.25s: too short to reach DVFS steady state, so a run averaged part of the clock ramp and its
		// result depended on how warm the machine already was. The minimum still covers pipeline/shader
		// creation, streaming, and the 1-frame timestamp-resolve lag.
		constexpr uint32_t kPerfBenchMinWarmup = 15;
		constexpr uint32_t kPerfBenchWarmupWindow = 30;
		SteadyStateDetector perfBenchWarmup(kPerfBenchWarmupWindow,
		                                    CVars::PerfBenchWarmupEpsilon.Get(),
		                                    kPerfBenchMinWarmup,
		                                    static_cast<uint32_t>(CVars::PerfBenchWarmupMaxFrames.Get()));
		bool perfBenchSampling = false;

		// VSync-toggle stress (debug.vsync_stress > 0): flip VSync every N frames to force repeated
		// swapchain recreation. A test hook — surfaces present/acquire-semaphore reuse bugs that only
		// appear across a swapchain rebuild (the steady-state smoke never toggles). Off by default.
		const int vsyncStress = CVars::VSyncStress.Get();

		// Quality-capture readiness: the *Active() predicates AND in IsRayTracingSupported(), so an RT technique
		// requested on a non-RT adapter degrades to raster silently. That contract is deliberate for interactive
		// and perf-bench use, although for a metric capture it writes a raster image under an RT technique's name
		// and the comparison is then meaningless. Read the RAW requested modes (an *Active() query is false in
		// exactly the case being detected) and refuse to capture instead.
		if (CVars::QualityCaptureFrames.Get() > 0 && !Renderer::IsRayTracingSupported())
		{
			const std::pair<bool, const char*> rtModes[] = {
			    {CVars::ShadowsMode.Get() == 2, "render.shadows.mode"},
			    {CVars::AoMode.Get() == 2, "render.ao.mode"},
			    {CVars::ReflectionsMode.Get() == 2, "render.reflections.mode"},
			    {CVars::GiMode.Get() == 2, "render.gi.mode"},
			    {CVars::PathTrace.Get(), "render.pathtrace"},
			};
			std::string rtRequested;
			for (const auto& [requested, name] : rtModes)
			{
				if (requested)
				{
					rtRequested += rtRequested.empty() ? name : std::string(", ") + name;
				}
			}
			if (!rtRequested.empty())
			{
				SS_CORE_ERROR("Quality capture: ray tracing unsupported on {}; requested RT modes: {}. No capture written.",
				              Renderer::GetDeviceName(), rtRequested);
				m_Running = false;
			}
		}

		while (m_Running)
		{
			if (vsyncStress > 0 && frameNo > 0 && frameNo % static_cast<uint64_t>(vsyncStress) == 0)
			{
				Renderer::SetVSync(!Renderer::IsVSync());
			}

			if (profileCaptureFrames > 0 && !profileRequested && frameNo >= profileCaptureDelay)
			{
				Instrumentor::Get().RequestCapture(profileCaptureFrames, CVars::ProfileCapturePath.Get());
				profileRequested = true;
			}

			// Drive on-demand frame capture (editor "Capture Frames" button). Must run before the frame
			// body so the whole frame's scopes are recorded; ends a capture once its frame budget elapses.
			Instrumentor::Get().OnFrameBoundary();

			SS_PROFILE_SCOPE("RunLoop");

			const double frameStart = glfwGetTime();
			const auto time = static_cast<float>(frameStart); // Platform::GetTime
			const Timestep ts = time - m_LastFrameTime;
			m_LastFrameTime = time;

			// Pause when minimized
			if (!m_Minimized)
			{
				SS_PROFILE_SCOPE("LayerStack OnUpdate");

				m_ServiceManager->ExecuteUpdate(ts);

				for (Layer* layer : *m_LayerStack)
				{
					layer->OnUpdate(ts);
				}

				m_ServiceManager->ExecutePostUpdate(ts);
			}

			m_Window->OnUpdate();

			// Watchdog check. Frame 0 is exempt: one-time init (pipeline/shader/resource warmup) legitimately
			// takes longer and isn't the per-frame stall we're hunting.
			if (maxFrameMs > 0 && frameNo > 0)
			{
				const double frameMs = (glfwGetTime() - frameStart) * 1000.0;
				if (frameMs > static_cast<double>(maxFrameMs))
				{
					SS_CORE_ERROR("Frame-time watchdog: frame {0} took {1:.1f} ms (budget {2} ms)", frameNo, frameMs, maxFrameMs);
				}
			}
			++frameNo;

			// Frames 0-3 are warmup and skipped. Mean order: frame, GPU wait, GPU exec.
			if (std::array<double, 3> mean{};
			    frameStats && frameNo > 3 &&
			    frameStatsWindow.Add({(glfwGetTime() - frameStart) * 1000.0, Renderer::GetLastGpuWaitMs(), Renderer::GetLastGpuFrameMs()}, mean))
			{
				SS_CORE_INFO("FrameStats: frame={0:.2f}ms  cpu-submit={1:.2f}ms  gpu-wait={2:.2f}ms  gpu-exec={3:.2f}ms",
				             mean[0], mean[0] - mean[1], mean[1], mean[2]);
			}

			// Metrics log (render.metrics.log): average PSNR/SSIM over a ~1s window and log it, so a headless
			// scripted-camera benchmark (camera.path + render.compare + render.metrics) prints a comparable
			// quality trace without the editor panel. Mirrors FrameStats. Only accumulates valid frames.
			const auto& metrics = m_ServiceManager->GetService<RendererService>().GetMetrics();
			if (std::array<double, 2> mean{};
			    metricsLog && frameNo > 3 && metrics.Valid && metricsWindow.Add({metrics.Psnr, metrics.Ssim}, mean))
			{
				SS_CORE_INFO("Metrics: PSNR={0:.2f}dB  SSIM={1:.4f}  (avg over {2} frames)", mean[0], mean[1],
				             WindowAverage<2>::kWindowFrames);
			}

			// GPU perf benchmark accumulation + exit. GetGpuPassTimes() returns the PREVIOUS frame's resolved
			// scopes (1-frame lag), so the warmup skip also covers that lag. Accumulate past warmup; once the
			// budget is met, write the averaged JSON and request shutdown (mirrors smoke mode).
			// While warming, feed the detector and start sampling only once it reports steady.
			if (perfBenchMode && !perfBenchSampling && perfBenchWarmup.Update(Renderer::GetLastGpuFrameMs()))
			{
				perfBenchSampling = true;
				if (perfBenchWarmup.TimedOut())
				{
					SS_CORE_WARN("Perf bench: frame time never settled within {} frames; sampling anyway "
					             "(results are NOT from a steady state).",
					             perfBenchWarmup.FramesObserved());
				}
				else
				{
					SS_CORE_INFO("Perf bench: steady state after {} warmup frames.", perfBenchWarmup.FramesObserved());
				}
			}
			else if (perfBenchMode && perfBenchSampling)
			{
				auto& renderer = m_ServiceManager->GetService<RendererService>();
				perfBench.AddFrame(renderer.GetGpuPassTimes(), Renderer::GetLastGpuFrameMs());
				if (perfBench.FrameCount() >= static_cast<uint32_t>(perfBenchFrames))
				{
					const std::string& path = CVars::PerfBenchPath.Get();
					// Device name (GPU) tags the JSON: the script slugs it into the baseline directory, so a run
					// only ever diffs against the set captured on the same adapter. TimestampsSupported = we
					// actually captured scopes (false on a device without GPU timestamps -> script skips).
					const RendererService::FrameViewInfo& view = renderer.GetFrameViewInfo();
					const PerfBenchRunInfo info{.Device = Renderer::GetDeviceName(),
					                            .Config = CVars::PerfBenchConfig.Get(),
					                            .TimestampsSupported = !perfBench.Empty(),
					                            .Width = view.Width,
					                            .Height = view.Height,
					                            .CameraPosition = view.CameraPosition,
					                            .CameraRotation = view.CameraRotation};
					const std::string json = perfBench.ToJson(info);
					if (std::ofstream out(path); out)
					{
						out << json;
						SS_CORE_INFO("Perf bench: wrote {} ({} frames, {} passes).", path, perfBench.FrameCount(),
						             perfBench.Empty() ? 0 : 1);
					}
					else
					{
						SS_CORE_ERROR("Perf bench: failed to open '{}' for writing.", path);
					}
					m_Running = false;
				}
			}

			if (smokeMode && smokeFramesLeft > 0)
				--smokeFramesLeft;
			if (smokeMode && smokeFramesLeft == 0)
			{
				// A load that never finishes must fail the run, not pass it after N frames. The deadline counts from
				// process start so it always fires before the harness's wall-clock timeout, however long the frames took.
				std::string unsettled;
				const int settleSeconds = CVars::SmokeSettleSeconds.Get();
				if (settleSeconds > 0)
				{
					for (Layer* layer : *m_LayerStack)
					{
						if (unsettled = layer->SmokeUnsettled(); !unsettled.empty())
							break;
					}
				}
				const bool timedOut = std::chrono::steady_clock::now() - smokeRunStart >
				                      std::chrono::seconds(settleSeconds);
				if (unsettled.empty())
				{
					SS_CORE_INFO("Smoke mode: frame budget reached, requesting shutdown.");
					m_Running = false;
				}
				else if (timedOut)
				{
					SS_CORE_ERROR("Smoke mode: not settled after {}s: {}", settleSeconds, unsettled);
					m_Running = false;
				}
				else if (const auto now = std::chrono::steady_clock::now(); now - lastSettleLog >= kSettleLogInterval)
				{
					// The harness kills a run that prints nothing for its stall timeout, and a cold texture cook can
					// keep this wait silent for minutes.
					lastSettleLog = now;
					SS_CORE_INFO("Smoke mode: waiting for assets to settle: {}", unsettled);
				}
			}

			// Dataset export (#46): stop once the requested number of tuples has been written to disk, so a
			// headless capture run produces a fixed-size dataset then exits cleanly.
			if (const int datasetFrames = CVars::DatasetExportFrames.Get();
			    datasetFrames > 0 && CVars::DatasetExport.Get())
			{
				const uint64_t written = m_ServiceManager->GetService<RendererService>().GetDatasetFramesWritten();
				if (written >= static_cast<uint64_t>(datasetFrames))
				{
					SS_CORE_INFO("Dataset export: {} tuples written, requesting shutdown.", written);
					m_Running = false;
				}
			}

			// Quality capture (#153 increment 2): once the single reference/technique frame has been dumped to
			// disk (a static camera has accumulated the path tracer by then), exit — the headless analogue of the
			// dataset/perf-bench runs. Scripts/quality-bench.py drives per-(viewpoint, technique) captures.
			// Completion, not "wrote something": a motion capture writes one image per requested route frame
			// and is finished only after the last one, so a nonzero count is not a stop condition for it.
			if (CVars::QualityCaptureFrames.Get() > 0 &&
			    m_ServiceManager->GetService<RendererService>().IsQualityCaptureComplete())
			{
				SS_CORE_INFO("Quality capture: complete, requesting shutdown.");
				m_Running = false;
			}

			// End-of-frame marker: Tracy uses this to segment its timeline into frames (enables the
			// per-frame view / frame-time graph). No-op for the JSON tracer.
			SS_PROFILE_FRAME_MARK();
		}
	}

	void Application::OnEvent(Event& e)
	{
		SS_PROFILE_FUNCTION();

		// Core app handling first (no EventDispatcher)
		switch (e.GetEventType())
		{
		case EventType::WindowClose:
		{
			m_Running = false;
			e.Handled = true;
			break;
		}
		case EventType::WindowResize:
		{
			const auto& re = static_cast<WindowResizeEvent&>(e);

			m_Window->Resize(re.Width, re.Height);

			if (re.Width == 0 || re.Height == 0)
			{
				m_Minimized = true;
			}
			else
			{
				m_Minimized = false;
			}

			// Let others also react if they want; do NOT force handled here unless you truly want to.
			// e.Handled = true; // optional
			break;
		}
		default:
			break;
		}

		// Always publish (subscribers decide what to do)
		m_EventBus->Publish(e);
	}

	void Application::PushLayer(Layer* layer) const
	{
		SS_PROFILE_FUNCTION();

		m_LayerStack->PushLayer(layer);
		layer->OnAttach();
	}

	void Application::Close()
	{
		m_Running = false;
	}
}
