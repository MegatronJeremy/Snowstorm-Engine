cd /tmp; git -c advice.detachedHead=false clone -q --depth 1 --branch v0.15.0 https://github.com/wolfpld/tracy tracy || exit 1
cd tracy/public
sed -n '/^class Thread$/,/~Thread()/p' client/TracyThread.hpp | head -40
sed -n '/~Thread()/,+22p' client/TracyThread.hpp | head -24
sed -n '/static DWORD WINAPI Launch/,+30p' client/TracyThread.hpp
a=$(grep -n '^void Profiler::CompressWorker' client/TracyProfiler.cpp | cut -d: -f1); sed -n "$a,$((a+40))p" client/TracyProfiler.cpp
