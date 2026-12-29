cd /tmp; git -c advice.detachedHead=false clone -q --depth 1 --branch v0.15.0 https://github.com/wolfpld/tracy tracy || exit 1
cd tracy/public
sed -n '/~Thread()/,+32p' client/TracyThread.hpp | head -75
grep -n '~Profiler\|~ProfilerData\|s_shutdownFinished\|m_shutdownFinished\|ThreadExitHandler\|m_shutdownManual' client/TracyProfiler.cpp | head -20
a=$(grep -n '^Profiler::~Profiler' client/TracyProfiler.cpp | cut -d: -f1); sed -n "$a,$((a+75))p" client/TracyProfiler.cpp
sed -n 195,240p client/TracySysTrace.cpp; sed -n 1965,1980p client/TracyProfiler.cpp
