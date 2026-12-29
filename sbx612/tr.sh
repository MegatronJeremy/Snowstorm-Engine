cd /tmp; git -c advice.detachedHead=false clone -q --depth 1 --branch v0.15.0 https://github.com/wolfpld/tracy tracy || exit 1
cd tracy/public
sed -n 1185,1245p client/TracyProfiler.cpp; echo ----; sed -n 1755,1775p client/TracyProfiler.cpp; echo ----; sed -n 2280,2300p client/TracyProfiler.cpp; echo ---; sed -n 4095,4110p client/TracyProfiler.cpp
echo ---- ETW; grep -n -A22 'StopEventConsumer(\|StopSession(\|EventConsumerLoop(' client/windows/TracyETW.cpp | head -60
echo ---- Thread; grep -n -A8 '~Thread()' client/TracyThread.hpp
