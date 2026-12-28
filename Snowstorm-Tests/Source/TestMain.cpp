#include <catch2/catch_test_case_info.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include "Snowstorm/Core/Log.hpp"

#include <iostream>

#ifdef _MSC_VER
#include <crtdbg.h>
#include <cstdlib>
#endif

// The engine's loggers (Log::s_CoreLogger / s_ClientLogger) are normally initialized by Log::Init() in
// the app entry point, which the Catch2 test runner never calls. Anything that logs — e.g. JobSystem's
// ctor does SS_CORE_INFO — would dereference a null logger and crash. Initialize logging once before any
// test runs via a Catch2 global listener, so tests can freely construct engine subsystems.
namespace
{
	// A failed CRT or STL debug check opens a message box by default. Nobody can close it on a CI runner, so
	// the run would sit until it is killed. Report to stderr and abort instead.
	void ReportCrtFailuresToStderr()
	{
#ifdef _MSC_VER
		_set_error_mode(_OUT_TO_STDERR);
		_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#ifdef _DEBUG
		for (const int report : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT})
		{
			_CrtSetReportMode(report, _CRTDBG_MODE_FILE);
			_CrtSetReportFile(report, _CRTDBG_FILE_STDERR);
		}
#endif
#endif
	}

	struct TestRunListener final : Catch::EventListenerBase
	{
		using Catch::EventListenerBase::EventListenerBase;

		void testRunStarting(const Catch::TestRunInfo&) override
		{
			ReportCrtFailuresToStderr();
			Snowstorm::Log::Init();
		}

		// The suite is one ctest entry, so the last of these lines is what names a hung test. Flushed, since the
		// CTest TIMEOUT that ends a hung run kills the process and whatever is still buffered is lost.
		void testCaseStarting(const Catch::TestCaseInfo& info) override
		{
			std::cerr << "[test] " << info.name << std::endl;
		}
	};
}

CATCH_REGISTER_LISTENER(TestRunListener)
