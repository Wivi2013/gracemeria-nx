#if defined(_WIN32)
#include <windows.h>
#endif

#include <rex/hook.h>
#include <rex/cvar.h>
#include "globals.h"
#include "profiler/profiler.h"
#include "renut_engine/display_sync.h"
#include "renut_engine/limiter_spin.h"

#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>

REXCVAR_DEFINE_INT32(target_refreshRate, -1, "Nuts&Bolts/Performance", "The index for a given VSync setting. Options are: \n\t-1 = Unaffected\n\t0 = Immediate (Uncapped)\n\t1 = 60Hz\n\t2 = 30Hz (No Threshold)\n\t3 = 20Hz\n\t4 - 9 = Variants of 30Hz.").range(-1, 9);

REX_IMPORT(__imp__rex_setParamInterval, setParamInterval, void(int));

static std::once_flag g_refreshRateCallbackSet_once;
bool isInKlungoGame = false;

void refreshRate_hook(PPCRegister& r3)
{
	bool overrideTarget = false;
	
	if(REXCVAR_GET(target_refreshRate) == -1){
		overrideTarget = true;
	}
	
	if(isInKlungoGame && !overrideTarget){
		r3.u32 = 7;
		overrideTarget = true;
	}
	
	if(r3.u32 == 0 && !overrideTarget) {
		overrideTarget = true;
	}
	
	if(!overrideTarget) r3.u32 = REXCVAR_GET(target_refreshRate);
	
	currentSyncVal = r3.u32;
}

void klungoConstruct_hook()
{
	isInKlungoGame = true;
	setParamInterval(2);
}

void klungoDestruct_hook()
{
	isInKlungoGame = false;
	setParamInterval(REXCVAR_GET(target_refreshRate));
}

void klungoDlcConstruct_hook()
{
	klungoConstruct_hook();
}

void klungoDlcDestruct_hook()
{
	klungoDestruct_hook();
}

#if defined(_WIN32)
#  ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#  define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#  endif

#endif

REXCVAR_DEFINE_STRING(frame_cap, "Off", "Nuts&Bolts/Performance",
	"Frame-rate cap (low-overhead limiter that cuts GPU load). "
	"Off = uncapped, Display = match monitor refresh.")
	.allowed({ "Off", "30", "60", "120", "144", "Display" });

#if defined(_WIN32)
static HANDLE renutFrameTimer()
{
	static HANDLE timer = []() -> HANDLE {
		HANDLE h = CreateWaitableTimerExW(nullptr, nullptr,
			CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
		if (!h) h = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
		return h;
	}();
	return timer;
}
#endif

static int renutFrameCapFps()
{
	const std::string& v = REXCVAR_GET(frame_cap);
	if (v.empty() || v == "Off") return 0;
	if (v == "Display") {
#if defined(_WIN32)
		static int hz = []() -> int {
			DEVMODEW dm{}; dm.dmSize = sizeof(dm);
			if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) &&
				dm.dmDisplayFrequency > 1)
				return static_cast<int>(dm.dmDisplayFrequency);
			return 60;
		}();
		return hz;
#else
		return 60;
#endif
	}
	return std::atoi(v.c_str());
}

void renutFrameLimit()
{
	using clock = std::chrono::steady_clock;
	static clock::time_point next = clock::now();
	banjo::display_sync::Start();

	const int fps = renutFrameCapFps();
	if (fps <= 0) {
		next = clock::now();
		banjo::profiler::RecordLimiterWait(0.0);
		return;
	}
	const clock::time_point waitStart = clock::now();
	struct WaitRecorder {
		clock::time_point start;
		~WaitRecorder() {
			banjo::profiler::RecordLimiterWait(
				std::chrono::duration<double, std::milli>(clock::now() - start).count());
		}
	} waitRecorder{waitStart};

	const auto frameDur = std::chrono::duration_cast<clock::duration>(
		std::chrono::duration<double>(1.0 / fps));
	clock::time_point now = clock::now();

	static uint64_t previousRelease = 0;
	{
		const auto toNs = [](clock::time_point t) {
			return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count());
		};
		bool anchored = false;
		const uint64_t release = banjo::display_sync::NextRelease(
			toNs(now), previousRelease,
			uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(frameDur).count()), &anchored);
		if (release) {
			previousRelease = release;
			next = clock::time_point(std::chrono::duration_cast<clock::duration>(std::chrono::nanoseconds(release)));
			if (next > now) {
				const bool hint = renut::limiter::SpinHintOn();
				const auto kTail = renut::limiter::Tail(hint);
				for (;;) {
					now = clock::now();
					if (now >= next) break;
					if (next - now > kTail) std::this_thread::sleep_for(next - now - kTail);
					else renut::limiter::SpinPause(hint);
				}
			}
			banjo::display_sync::NoteRelease(release, anchored);
			return;
		}
		previousRelease = 0;
	}

	next += frameDur;
	if (next <= now) {
		next = now;
		return;
	}

#if defined(_WIN32)
	HANDLE timer = renutFrameTimer();
#endif
	const bool spinHint = renut::limiter::SpinHintOn();
	const auto kSpinTail = renut::limiter::Tail(spinHint);
	for (;;) {
		now = clock::now();
		if (now >= next) break;
		const auto remaining = next - now;
		if (remaining > kSpinTail) {
			const auto waitFor = remaining - kSpinTail;
#if defined(_WIN32)
			if (timer) {
				LARGE_INTEGER due;
				due.QuadPart = -static_cast<LONGLONG>(
					std::chrono::duration_cast<std::chrono::nanoseconds>(waitFor).count() / 100);
				if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
					WaitForSingleObject(timer, INFINITE);
				else
					std::this_thread::sleep_for(waitFor);
			} else {
				std::this_thread::sleep_for(waitFor);
			}
#else
			std::this_thread::sleep_for(waitFor);
#endif
		} else {
			renut::limiter::SpinPause(spinHint);
		}
	}
}

REXCVAR_DEFINE_BOOL(sync_shader_compile, true, "Nuts&Bolts/Graphics",
	"Compile shaders synchronously to stop the black flash when new effects first "
	"appear (small one-time stutter instead). Off = engine default (async).");

void renutApplyShaderCompileMode()
{
	static int applied = -1;
	const bool sync = REXCVAR_GET(sync_shader_compile);
	if (static_cast<int>(sync) != applied) {
		applied = static_cast<int>(sync);
		rex::cvar::SetFlagByName("async_shader_compilation", sync ? "false" : "true");
	}
}
