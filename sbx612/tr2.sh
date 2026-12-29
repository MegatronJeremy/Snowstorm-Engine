cd /tmp; git -c advice.detachedHead=false clone -q --depth 1 --branch v0.15.0 https://github.com/wolfpld/tracy tracy || exit 1
cd tracy/public
cat > /tmp/fn.awk <<'A'
$0 ~ pat && !p {p=1; d=0; s=0} p {print FNR": "$0; n=gsub(/{/,"{"); m=gsub(/}/,"}"); d+=n-m; if(n) s=1; if(s && d<=0) p=0}
A
for f in '^Profiler::~Profiler' '^void SysTraceStop|^static void StopSystemTracing' '^static LONG WINAPI CrashFilter|^LONG WINAPI CrashFilter' 'void ShutdownProfiler'; do awk -v pat="$f" -f /tmp/fn.awk client/TracyProfiler.cpp client/TracySysTrace.cpp; done
grep -n 'm_shutdownFinished\|DllMain\|init_order\|init_seg\|atexit\|s_profilerData\|RtlDllShutdownInProgress\|DllShutdown' client/TracyProfiler.cpp | head -30
grep -n -i 'StopSession\|StopEventConsumer\|EventConsumerLoop\|ProcessTrace\|CloseTrace\|ControlTrace\|WaitFor' client/windows/TracyETW.cpp client/TracySysTrace.cpp client/TracySysPower.cpp | head -30
awk '/~Thread\(\)/,/}/' client/TracyThread.hpp
