#!/bin/bash
# VisibilityCull and TextureCache tests under TSan and ASan (#612), in a Linux sandbox with g++ >= 12.
# JobSystem is forced to 8 workers: a small box would take ParallelFor's inline serial path and test nothing.
set -e
export DEBIAN_FRONTEND=noninteractive
command -v g++ >/dev/null || (apt-get update -qq && apt-get install -yqq g++ git >/dev/null)
g++ --version | head -1; nproc; free -m | head -2; cat /sys/fs/cgroup/memory.max 2>/dev/null || true
W=/tmp/w612; mkdir -p $W; cd $W
get() { git -c advice.detachedHead=false clone -q --depth 1 ${3:+--branch $3} https://github.com/$1 $2; }
get MegatronJeremy/Snowstorm-Engine eng; get catchorg/Catch2 catch v3.5.4; get g-truc/glm glm 1.0.1; get skypjack/entt entt v3.13.2; get nlohmann/json json v3.11.3; get gabime/spdlog spdlog v1.14.1
git -C eng log -1 --format=%h
# Catch2 amalgamation
mkdir -p inc/catch2/reporters
for h in catch_test_macros catch_session catch_test_case_info reporters/catch_reporter_event_listener reporters/catch_reporter_registrars; do echo '#include "catch_amalgamated.hpp"' > inc/catch2/$h.hpp; done
S=$W/eng/Snowstorm-Core/Source/Snowstorm; T=$W/eng/Snowstorm-Tests/Source
echo '#pragma once' > $S/Core/PlatformDetection.hpp
sed -i 's/std::thread::hardware_concurrency()/9u/' $S/Core/JobSystem.cpp
# The registry half of SystemManager and World: the rest needs Vulkan.
cat > $S/ECS/SystemManager.hpp <<'S'
#pragma once
#include "Snowstorm/ECS/TrackedRegistry.hpp"
namespace Snowstorm { class World; class SystemManager { public: explicit SystemManager(World*) {} TrackedRegistry& GetRegistry() { return m_R; } private: TrackedRegistry m_R; }; }
S
cat > world_stub.cpp <<'S'
#include "Snowstorm/World/Entity.hpp"
#include "Snowstorm/ECS/SystemManager.hpp"
#include "Snowstorm/Components/IDComponent.hpp"
#include "Snowstorm/Components/TagComponent.hpp"
#include "Snowstorm/Core/EngineCVars.hpp"
namespace Snowstorm {
namespace CVars { CVar<std::string> EngineRoot{"engine.root", "", ""}; }
World::World() { m_SystemManager = CreateScope<SystemManager>(this); m_SingletonManager = CreateScope<SingletonManager>(); }
World::~World() = default;
Entity World::CreateEntity(const std::string& n) { Entity e = {m_SystemManager->GetRegistry().create(), this}; e.AddComponent<IDComponent>(); e.AddComponent<TagComponent>().Tag = n; return e; }
TrackedRegistry& World::GetRegistry() { return m_SystemManager->GetRegistry(); }
TrackedRegistry& World::GetRegistry() const { return m_SystemManager->GetRegistry(); }
}
S
INC="-I$W/inc -I$W/catch/extras -I$W/eng/Snowstorm-Core/Source -I$W/glm -I$W/entt/src -I$W/json/include -I$W/spdlog/include -DSS_REPO_ROOT=\"$W/eng\""
SRC="$W/catch/extras/catch_amalgamated.cpp $T/TestMain.cpp $T/VisibilityCullTests.cpp $T/TextureCacheTests.cpp world_stub.cpp $S/Core/JobSystem.cpp $S/Core/Log.cpp $S/Core/LogBuffer.cpp $S/Assets/TextureCache.cpp $S/Assets/DerivedData.cpp $S/Assets/SourceHashIndex.cpp $S/Utility/Hash.cpp $S/Utility/EnginePaths.cpp $S/Utility/UUID.cpp $S/Utility/CVar.cpp $EXTRA"
for san in ${SANS:-thread address}; do echo "build $san at ${SECONDS}s"
  o=$W/${san%,*}; mkdir -p $o; : > $o/fail
  for f in $SRC; do [ -f $f ] || { echo "missing $f"; continue; }; while [ $(jobs -rp | wc -l) -ge ${J:-2} ]; do wait -n; done; { g++ -std=c++20 -fsanitize=$san -g1 $([ ${f##*/} = catch_amalgamated.cpp ] && echo -O0 -g0 || echo -O1) --param ggc-min-expand=10 --param ggc-min-heapsize=32768 -w -pthread -ffunction-sections $INC -c $f -o $o/$(basename $f .cpp).o 2>$o/$(basename $f .cpp).err || echo $f >> $o/fail; } & done; wait
  if [ -s $o/fail ]; then cat $o/fail; grep -h -m5 'error' $o/*.err | head -20; exit 1; fi
  g++ -fsanitize=$san -pthread -Wl,--gc-sections $o/*.o -o $o/t 2>$o/link.err || { grep -o 'undefined reference to .*' $o/link.err | sort -u | head -30; exit 1; }
done
run() { local n=0 bad=0 end=$((SECONDS+$3)); while [ $SECONDS -lt $end ]; do n=$((n+1)); cpus=$([ $((n%2)) = 0 ] && echo 0 || echo 0-$(($(nproc)-1))); timeout 90 setarch x86_64 -R taskset -c $cpus $1 --durations yes >$2 2>&1 || { bad=$((bad+1)); tail -40 $2; }; [ $bad -ge 3 ] && break; done; echo "$1: $n runs, $bad failed or hung"; tail -3 $2; grep -c 'WARNING: ThreadSanitizer\|ERROR: AddressSanitizer\|runtime error' $2 || true; }
echo "run at ${SECONDS}s"
[ -x $W/thread/t ] && run $W/thread/t $W/tsan.log ${TSECS:-100}
[ -x $W/address/t ] && run $W/address/t $W/asan.log ${ASECS:-40}
true
