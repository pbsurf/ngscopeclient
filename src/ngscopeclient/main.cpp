/***********************************************************************************************************************
*                                                                                                                      *
* ngscopeclient                                                                                                        *
*                                                                                                                      *
* Copyright (c) 2012-2026 Andrew D. Zonenberg and contributors                                                         *
* All rights reserved.                                                                                                 *
*                                                                                                                      *
* Redistribution and use in source and binary forms, with or without modification, are permitted provided that the     *
* following conditions are met:                                                                                        *
*                                                                                                                      *
*    * Redistributions of source code must retain the above copyright notice, this list of conditions, and the         *
*      following disclaimer.                                                                                           *
*                                                                                                                      *
*    * Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the       *
*      following disclaimer in the documentation and/or other materials provided with the distribution.                *
*                                                                                                                      *
*    * Neither the name of the author nor the names of any contributors may be used to endorse or promote products     *
*      derived from this software without specific prior written permission.                                           *
*                                                                                                                      *
* THIS SOFTWARE IS PROVIDED BY THE AUTHORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED   *
* TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL *
* THE AUTHORS BE HELD LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES        *
* (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR       *
* BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT *
* (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE       *
* POSSIBILITY OF SUCH DAMAGE.                                                                                          *
*                                                                                                                      *
***********************************************************************************************************************/

/**
	@file
	@author Andrew D. Zonenberg
	@brief Program entry point
 */
#define IMGUI_DEFINE_MATH_OPERATORS
#include "ngscopeclient.h"
#include <SDL.h>
#include "ngscopeclient-version.h"
#include "MainWindow.h"
#include "SessionStorage.h"
#include "../scopeprotocols/scopeprotocols.h"
#include "imgui_internal.h"

using namespace std;

unique_ptr<MainWindow> g_mainWindow;

GuiLogSink* g_guiLog;

#ifndef _WIN32
void Relaunch(int argc, char* argv[]);
#endif

extern Event g_rerenderRequestedEvent;

/**
	@brief Check if an event should close the application

	SDL only sends SDL_QUIT once the last window is closed, so while an ImGui viewport (e.g. a dialog dragged outside
	the main window) is open we also have to watch for the main window itself being closed.
 */
static bool IsQuitEvent(const SDL_Event& event)
{
	if(event.type == SDL_QUIT)
		return true;
	return (event.type == SDL_WINDOWEVENT) &&
		(event.window.event == SDL_WINDOWEVENT_CLOSE) &&
		(event.window.windowID == SDL_GetWindowID(g_mainWindow->GetWindow()));
}

static void print_help(FILE* stream)
{
	fprintf(stream,
		"usage: ngscopeclient [option...] [session | instrument...]\n"
		"\n"
		"ngscopeclient is a test and measurement remote control and analysis suite\n"
		"\n"
		"General options:\n"
		"  --version        print the application version and exit\n"
		"  --help, -h       print this help and exit\n"
		"  --maximize, -m   maximize ngscopeclient window on startup\n"
		"  --restore, -r    restore previous ngscopeclient window size and position\n"
		"\n"
		"Logging options:\n"
		"  -q, --quiet  make logging one level quieter (can be repeated)\n"
		"  --verbose    emit more detailed logs that might be useful to end users\n"
		"  --debug      emit very detailed logs only useful to developers\n"
		"  --trace <channel>\n"
		"      emit maximally detailed logs for the given channel\n"
		"  -l, --logfile <file>\n"
		"      write log entries to the specified file\n"
		"  -L, --logfile-lines <file>\n"
		"      write log entries to the specified file with line buffering\n"
		"  --stdout-only\n"
		"      only write logs to stdout (normally warning and above go to stderr)\n"
		"  --perf-log <n>\n"
		"      every n waveforms, log the waveform rate and the average filter graph,\n"
		"      per filter and rendering times\n"
		"\n"
		"Session files:\n"
		"  If you wish to resume a prior session, pass the path to a session file\n"
		"  saved from the graphical interface as the sole non-option argument.\n"
		"  The file name _must_ end in '.scopesession' (or '.scopearchive' for a\n"
		"  session saved as a single archive file, '.scopeconfig' for one saved\n"
		"  without waveform data).\n"
		"\n"
		"  Normally you will be asked whether to reconnect to the instruments or\n"
		"  load the saved data for offline analysis. To skip the question, use:\n"
		"  --reconnect      reconnect to the instruments the session was using\n"
		"  --offline        load the session for offline analysis\n"
		"\n"
		"  --crash-restart  tell the user that ngscopeclient was restarted after a\n"
		"                   crash (used by Windows when it restarts ngscopeclient)\n"
		"\n"
		"Instrument connection strings:\n"
		"  When starting a new session, you may provide one or more instrument\n"
		"  connection strings as arguments, which will be added to the session.\n"
		"  Connection strings are not accepted when resuming an existing session.\n"
		"\n"
		"For full documentation, see https://ngscopeclient.org\n"
	);
}

int main(int argc, char* argv[])
{
	//Global settings
	Severity console_verbosity = Severity::NOTICE;

	//Windows needs special console handling!
	#ifdef _WIN32
		bool attachConsoleFailed = false;
		bool getConsoleWindowFailed = false;
		//If we have a parent process console, we were probably run from a powershell/cmd.exe session.
		//If we had one, we need to attach to it (since as a Win32 subsystem application we aren't connected by default)
		//Failing here indicates we were run from explorer, and thus should not be spawning a console window
		//(we just log to the GuiLogSink instead)
		if(!AttachConsole(ATTACH_PARENT_PROCESS))
		{
			attachConsoleFailed = true;
		}

		//Once we've attached to the console (if we had one), make sure we had a window for it
		else if(GetConsoleWindow() == NULL)
			getConsoleWindowFailed = true;

		//If we get here, we were run from a Windows shell session and should log to that console
		else
		{
			//We're using the existing parent process console.
			//Reopen stdio streams so they point to it
			freopen("CON", "w", stdout);
			freopen("CON", "w", stderr);
			freopen("CON", "r", stdin);
		}
	#endif

	string sessionToOpen;
	bool maximize = false;
	bool restore = false;
	bool reconnectSession = false;
	bool offlineSession = false;
	bool crashRestart = false;
	vector<string> instrumentConnectionStrings;
	for(int i=1; i<argc; i++)
	{
		string s(argv[i]);

		//Let the logger eat its args first
		if(ParseLoggerArguments(i, argc, argv, console_verbosity))
			continue;

		if (s == "--version")
		{
			fprintf(stdout, "ngscopeclient %s\n", NGSCOPECLIENT_VERSION);
			return 0;
		}

		if (s == "--help" || s == "-h")
		{
			print_help(stdout);
			return 0;
		}

		if (s == "--maximize" || s == "-m")
		{
			maximize = true;
			continue;
		}

		if (s == "--restore" || s == "-r")
		{
			restore = true;
			continue;
		}

		if (s == "--reconnect")
		{
			reconnectSession = true;
			continue;
		}

		if (s == "--offline")
		{
			offlineSession = true;
			continue;
		}

		if (s == "--crash-restart")
		{
			crashRestart = true;
			continue;
		}

		if( (s == "--perf-log") && (i+1 < argc) )
		{
			g_perfLogInterval = max(atoi(argv[++i]), 0);
			continue;
		}

		//Other switch (unrecognized)
		if(s.find('-') == 0)
		{
			//Don't know what it is
			fprintf(stderr, "ngscopeclient: unrecognized option '%s'\n", s.c_str());
			fprintf(stderr, "Try 'ngscopeclient --help' for more information.\n");
			return 1;
		}

		//If it ends in .scopesession, .scopearchive or .scopeconfig assume it's a session file
		if(IsSessionFilePath(s) || IsSessionArchivePath(s) || IsSessionConfigPath(s))
			sessionToOpen = s;

		//Assume it's an instrument
		else
			instrumentConnectionStrings.push_back(s);
	}

	//Set up logging to the GUI
	g_guiLog = new GuiLogSink(console_verbosity);
	g_log_sinks.push_back(unique_ptr<GuiLogSink>(g_guiLog));

	//Windows needs special console handling!
	#ifdef _WIN32

		//If we have a parent process console, we were probably run from a powershell/cmd.exe session.
		//If we had one, we need to attach to it (since as a Win32 subsystem application we aren't connected by default)
		//Failing here indicates we were run from explorer, and thus should not be spawning a console window
		//(we just log to the GuiLogSink instead)
		if(attachConsoleFailed)
		{
			LogNotice(
				"Startup: skipping stdout log sink since not run from a console "
				"(AttachConsole reports parent process has no console)\n");
		}

		//Once we've attached to the console (if we had one), make sure we had a window for it
		else if(getConsoleWindowFailed)
			LogNotice("Startup: skipping stdout log sink since not run from a console (no console window)\n");

		//If we get here, we were run from a Windows shell session and should log to that console
		else
		{
	#endif

			//Creating the log sink is done on all platforms, windows and otherwise
			g_log_sinks.push_back(make_unique<ColoredSTDLogSink>(console_verbosity));

	#ifdef _WIN32
			LogNotice("Startup: run from a console, keeping stdout log sink attached\n");
		}
	#endif

	//Check the options that skip the prompt when loading a session
	if(reconnectSession && offlineSession)
	{
		LogError("Cannot use --reconnect and --offline together\n");
		return 1;
	}
	if( (reconnectSession || offlineSession) && sessionToOpen.empty() )
	{
		LogError("--reconnect and --offline can only be used when loading a session\n");
		return 1;
	}

	//Can't load a session and reconnect to an instrument, has to be one or the other
	if( !sessionToOpen.empty() && !instrumentConnectionStrings.empty())
	{
		LogError("Cannot load a session and connect to an instrument simultaneously\n");
		return 1;
	}

	//Complain if the OpenMP wait policy isn't set right
	const char* policy = getenv("OMP_WAIT_POLICY");
	#ifndef _WIN32
		bool need_relaunch = false;
	#endif
	if((policy == NULL) || (strcmp(policy, "PASSIVE") != 0) )
	{
		#ifdef _WIN32
			LogWarning("ngscopeclient works best with the OMP_WAIT_POLICY environment variable set to PASSIVE\n");
		#else
			LogDebug("OMP_WAIT_POLICY not set to PASSIVE\n");
			setenv("OMP_WAIT_POLICY", "PASSIVE", true);

			need_relaunch = true;
		#endif
	}

	#ifndef _WIN32
		if(need_relaunch)
		{
			LogDebug("Re-exec'ing with correct environment\n");
			Relaunch(argc, argv);
		}
	#endif

	//Make locale handling thread safe on Windows
	#ifdef _WIN32
	_configthreadlocale(_ENABLE_PER_THREAD_LOCALE);
	Unit::SetDefaultLocale();
	#endif

	//Initialize object creation tables for predefined libraries
	if(!VulkanInit())
		return 1;
	TransportStaticInit();
	DriverStaticInit();
	ScopeProtocolStaticInit();
	InitializePlugins();

	{
		//Make the top level window
		auto queue = (g_vkQueueManager->GetQueueFromPool(QueueManager::QUEUE_POOL_RENDER, "g_mainWindow.render"));
		g_mainWindow = make_unique<MainWindow>(queue, maximize, restore);


		auto& session = g_mainWindow->GetSession();

		if(crashRestart)
			g_mainWindow->SetCrashRestarted();

		//Load a session on startup if requested
		if(!sessionToOpen.empty())
		{
			auto mode = MainWindow::STARTUP_SESSION_PROMPT;
			if(reconnectSession)
				mode = MainWindow::STARTUP_SESSION_RECONNECT;
			else if(offlineSession)
				mode = MainWindow::STARTUP_SESSION_OFFLINE;
			g_mainWindow->SetStartupSession(sessionToOpen, mode);
		}

		//Otherwise open the most recent file if the user asked for that
		else if(instrumentConnectionStrings.empty())
		{
			auto openRecent = session.GetPreferences().GetEnumRaw("Files.open_recent_at_startup");
			auto path = g_mainWindow->GetMostRecentFile();
			if( (openRecent != OPEN_RECENT_OFF) && !path.empty() )
			{
				auto mode = MainWindow::STARTUP_SESSION_PROMPT;
				if(openRecent == OPEN_RECENT_RECONNECT)
					mode = MainWindow::STARTUP_SESSION_RECONNECT;
				else if(openRecent == OPEN_RECENT_OFFLINE)
					mode = MainWindow::STARTUP_SESSION_OFFLINE;
				g_mainWindow->SetStartupSession(path, mode);
			}
		}

		//Render the main window once, so it can initialize a new empty session before we connect any instruments
		SDL_Event startupEvent;
		while(SDL_PollEvent(&startupEvent))
			ImGui_ImplSDL2_ProcessEvent(&startupEvent);
		g_mainWindow->Render();

		//Initialize the session with the requested arguments
		for(auto s : instrumentConnectionStrings)
		{
			LogTrace("Setup: connecting to %s\n", s.c_str());
			LogIndenter li;

			char name[128];
			char driver[128];
			char transport[128];
			char args[256];
			sscanf(s.c_str(), "%127[^:]:%127[^:]:%127[^:]:%255s", name, driver, transport, args);

			//Try to connect
			auto ptransport = SCPITransport::CreateTransport(transport, args);
			if(ptransport == nullptr)
			{
				LogError("Failed to create transport of type \"%s\"\n", transport);
				return 1;
			}
			if(!ptransport->IsConnected())
			{
				delete ptransport;
				LogError("Failed to connect to \"%s\"\n", args);
				return 1;
			}

			session.CreateAndAddInstrument(driver, ptransport, name);
		}

		//Main event loop
		//In event driven (power saving) mode, the loop sleeps until there's an event or the polling timeout expires.
		//Dear ImGui often needs several frames to finish reacting to an input: a menu or popup only becomes visible
		//the frame after the click that opened it, new windows are sized on their first frame, and so on.
		//So after an event we render a few frames without waiting, then keep polling quickly for a while
		//(for things that happen a fixed time after the mouse stops, like tooltips) before going back to sleep.
		//While no window is on screen (e.g. minimized), we don't draw frames at all, in either mode: the loop sleeps
		//until an event and only does the background work, such as taking in new waveforms. The waveform thread and
		//HTTP export trigger requests wake it up, so the timeout is only a safety net.
		//The background work runs at most once per display refresh, since that's how often a visible window takes in
		//waveforms; otherwise minimizing would make acquisition and filters run faster than when on screen.
		const int settleFrameCount = 3;
		const Uint32 activeWindowMs = 1000;
		const int activePollMs = 33;
		const int hiddenPollMs = 250;
		int settleFramesLeft = 0;
		Uint32 lastEventTicks = 0;
		double hiddenWorkInterval = 1.0 / 60;
		double lastHiddenWorkTime = 0;
		bool pausedWhileMinimized = false;
		auto pausedTriggerType = TriggerGroup::TRIGGER_TYPE_NORMAL;

		HTTPExportServer::Get().SetTriggerRequestCallback(WakeMainLoop);

		SDL_Event event;
		while(!g_mainWindow->ShouldClose())
		{
			bool hadEvent = false;

			//How long to wait for an event before going on (negative = don't wait)
			int timeoutMs = -1;
			bool hidden = g_mainWindow->IsHidden();

			//Don't rasterize or tone map waveforms nobody can see. When a window is back on screen, re-render
			//everything once so the plots show the latest data
			if(hidden != g_waveformRenderingPaused)
			{
				g_waveformRenderingPaused = hidden;

				//Look up the refresh rate each time, in case the window moved to another display
				if(hidden)
				{
					SDL_DisplayMode mode;
					int display = SDL_GetWindowDisplayIndex(g_mainWindow->GetWindow());
					if( (display >= 0) && (SDL_GetCurrentDisplayMode(display, &mode) == 0) && (mode.refresh_rate > 0) )
						hiddenWorkInterval = 1.0 / mode.refresh_rate;
					else
						hiddenWorkInterval = 1.0 / 60;
				}
				else
					g_rerenderRequestedEvent.Signal();
			}

			//Block or allow the screensaver / display sleep according to the user preference.
			//Once acquisition is stopped and no window is on screen there's nothing to watch, so let it sleep.
			bool blockScreensaver = session.GetPreferences().GetBool("Power.Display.block_screensaver") &&
				(session.IsTriggerRunning() || !hidden);
			if(blockScreensaver == (SDL_IsScreenSaverEnabled() == SDL_TRUE))
			{
				if(blockScreensaver)
					SDL_DisableScreenSaver();
				else
					SDL_EnableScreenSaver();
			}

			//Pause a running acquisition while minimized if the user asked for that, and restart it on restore
			if(hidden && session.IsTriggerRunning() &&
				session.GetPreferences().GetBool("Power.Acquisition.pause_when_minimized"))
			{
				pausedTriggerType = session.GetTriggerType();
				session.StopTrigger();
				pausedWhileMinimized = true;
			}
			else if(!hidden && pausedWhileMinimized)
			{
				session.ArmTrigger(pausedTriggerType);
				pausedWhileMinimized = false;
			}

			if(hidden)
			{
				//If we did the background work less than a refresh interval ago, sleep until the next one is due
				timeoutMs = hiddenPollMs;
				double untilNext = lastHiddenWorkTime + hiddenWorkInterval - GetTime();
				if(untilNext > 0)
					timeoutMs = (int)ceil(untilNext * 1000);
			}

			//Check which event loop model to use
			//(never sleep with an uncapped framerate, since that's only used for benchmarking)
			else if( (session.GetPreferences().GetEnumRaw("Power.Events.event_driven_ui") == 1) &&
				!g_mainWindow->IsUncappedFramerate() )
			{
				if(settleFramesLeft > 0)
					settleFramesLeft --;

				//Docking takes several frames; don't sleep until it's finished
				else if(g_mainWindow->IsLayoutPending())
				{}

				else
				{
					//polling_timeout preference is in femtoseconds; SDL_WaitEventTimeout wants milliseconds
					timeoutMs = (int)(
						session.GetPreferences().GetReal("Power.Events.polling_timeout") / FS_PER_SECOND * 1000.0);
					if( (SDL_GetTicks() - lastEventTicks) < activeWindowMs)
						timeoutMs = min(timeoutMs, activePollMs);
				}
			}

			if( (timeoutMs >= 0) && SDL_WaitEventTimeout(&event, timeoutMs))
			{
				hadEvent = true;
				ImGui_ImplSDL2_ProcessEvent(&event);
				if(IsQuitEvent(event))
					g_mainWindow->RequestClose();
			}

			//Drain any additional events pending this frame (SDL_WaitEventTimeout only pops one)
			while(SDL_PollEvent(&event))
			{
				hadEvent = true;
				ImGui_ImplSDL2_ProcessEvent(&event);
				if(IsQuitEvent(event))
					g_mainWindow->RequestClose();
			}

			if(hadEvent)
			{
				settleFramesLeft = settleFrameCount;
				lastEventTicks = SDL_GetTicks();
			}

			//Draw the main window, or if nothing is on screen just do the work that doesn't need a frame
			if(hidden)
			{
				double now = GetTime();
				if(now >= lastHiddenWorkTime + hiddenWorkInterval)
				{
					lastHiddenWorkTime = now;
					g_mainWindow->DoBackgroundWork();
				}
			}
			else
				g_mainWindow->Render();
		}
		HTTPExportServer::Get().SetTriggerRequestCallback(nullptr);

		//The user is closing us, so don't come back if something crashes during shutdown
		#ifdef _WIN32
			UnregisterApplicationRestart();
		#endif

		//Save the session if the user asked for that
		g_mainWindow->SaveSessionOnExit();

		// Store window position and size for next startup
		g_mainWindow->SaveWindowPositionAndSize();

		session.ClearBackgroundThreads();
	}

	//Done, clean up
	g_mainWindow = nullptr;

	//Save preferences explicitly rather than from the PreferenceManager destructor: by the time static objects
	//are destroyed, function-local statics inside yaml-cpp may already be gone and emitting would crash
	PreferenceManager::GetPreferences().SavePreferences();

	ScopehalStaticCleanup();
	return 0;
}

#ifndef _WIN32
void Relaunch(int argc, char* argv[])
{
	//make a copy of arguments since argv[] does not have to be null terminated, but execvp requires that
	vector<char*> args;
	for(int i=0; i<argc; i++)
		args.push_back(argv[i]);
	args.push_back(NULL);

	//Launch ourself with the new environment
	execvp(argv[0], &args[0]);
}
#endif

/**
	@brief Wakes up the main thread's event loop from any thread, so that it renders a frame

	In power-saving (event driven) mode the main loop sleeps until an input event arrives or the polling timeout
	expires. Background threads that have something new to show (e.g. a waveform) should call this after making it
	available, so the display doesn't wait for the timeout or for the user to move the mouse.

	Does nothing if a wake-up is already pending.
 */
void WakeMainLoop()
{
	if(SDL_HasEvent(SDL_USEREVENT))
		return;

	SDL_Event wake;
	memset(&wake, 0, sizeof(wake));
	wake.type = SDL_USEREVENT;
	SDL_PushEvent(&wake);
}

/**
	@brief Helper function for right justified text in a table
 */
void RightJustifiedText(const string& str)
{
	//Getting column width is a pain, we have to use some nonpublic APIs here
	auto rect = ImGui::TableGetCellBgRect(ImGui::GetCurrentTable(), ImGui::TableGetColumnIndex());

	float delta = rect.GetWidth() -
		(ImGui::CalcTextSize(str.c_str()).x + ImGui::GetScrollX() + 2*ImGui::GetStyle().ItemSpacing.x);
	if(delta < 0)
		delta = 0;

	ImGui::SetCursorPosX(ImGui::GetCursorPosX() + delta);
	ImGui::TextUnformatted(str.c_str());
}

/**
	@brief Check if two rectangles intersect
 */
bool RectIntersect(ImVec2 posA, ImVec2 sizeA, ImVec2 posB, ImVec2 sizeB)
{
	//Enlarge hitboxes by a small margin to keep spacing between nodes
	float margin = 5;
	posA.x -= margin;
	posA.y -= margin;
	posB.x -= margin;
	posB.y -= margin;
	sizeA.x += 2*margin;
	sizeA.y += 2*margin;
	sizeB.x += 2*margin;
	sizeB.y += 2*margin;

	//A completely above B? No intersection
	if( (posA.y + sizeA.y) < posB.y)
		return false;

	//B completely above A? No intersection
	if( (posB.y + sizeB.y) < posA.y)
		return false;

	//A completely left of B? No intersection
	if( (posA.x + sizeA.x) < posB.x)
		return false;

	//B completely left of A? No intersection
	if( (posB.x + sizeB.x) < posA.x)
		return false;

	//If we get here, they overlap
	return true;
}

/**
	@brief Check if a rectangle is completely within the other one

	A is outer, B is inner
 */
bool RectContains(ImVec2 posA, ImVec2 sizeA, ImVec2 posB, ImVec2 sizeB)
{
	//Top left of B must be in A
	ImVec2 brA (posA.x + sizeA.x, posA.y + sizeA.y);
	if( (posB.x < posA.x) || (posB.x >= brA.x) )
		return false;
	if( (posB.y < posA.y) || (posB.y >= brA.y) )
		return false;

	//Bottom right of B must be in A
	ImVec2 brB (posB.x + sizeB.x, posB.y + sizeB.y);
	if( (brB.x < posA.x) || (brB.x >= brA.x) )
		return false;
	if( (brB.y < posA.y) || (brB.y >= brA.y) )
		return false;

	//Contained if we get here
	return true;
}

/**
	@brief Given a background color, choose white or black text to get better contrast
 */
ImU32 GetTextColor(ImU32 bgColor)
{
	//If not dark background, use black text
	if(IsColorDark(bgColor) == false)
		return ColorFromString("#000000");

	//if below, use white
	else
		return ColorFromString("#ffffff");
}

/**
	@brief Checks if a color is broadly "light" or "dark" using NTSC weighted luminance
 */
bool IsColorDark(ImU32 bgColor)
{
	float r = (bgColor >> IM_COL32_R_SHIFT) & 0xff;
	float g = (bgColor >> IM_COL32_G_SHIFT) & 0xff;
	float b = (bgColor >> IM_COL32_B_SHIFT) & 0xff;

	//Get NTSC luminance from 0 to 255
	float y = 0.2126*r + 0.7152*g + 0.0722*b;

	//If more than half brightness, it's light
	if(y > 128)
		return false;
	else
		return true;
}

/**
	@brief Scales the opacity of a color, e.g. to draw secondary text more faintly

	@param color	The color
	@param scale	Factor for its alpha channel (0 to 1)
 */
ImU32 ScaleAlpha(ImU32 color, float scale)
{
	ImU32 alpha = (color >> IM_COL32_A_SHIFT) & 0xff;
	alpha = lround(alpha * clamp(scale, 0.0f, 1.0f));
	return (color & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
}

/**
	@brief Steps a positive value along the 1-2-5 sequence (..., 0.5, 1, 2, 5, 10, 20, ...) used by scope knobs

	A value that isn't in the sequence goes to the nearest value in the sequence in the direction of the step, so the
	first step from a scale that was set some other way snaps it to the sequence.

	@param value	Current value (must be positive)
	@param steps	Number of steps: positive for larger values, negative for smaller
 */
double Step125(double value, int steps)
{
	static const double mantissas[3] = {1, 2, 5};
	const double epsilon = 1e-6;

	//Find the index of the largest value in the sequence that's not above ours (three per decade)
	int exp = floor(log10(value));
	double mant = value / pow(10, exp) * (1 + epsilon);
	if(mant >= 10)
	{
		exp ++;
		mant /= 10;
	}
	int index = 3*exp;
	if(mant >= 5)
		index += 2;
	else if(mant >= 2)
		index += 1;

	//If we're between two values, the next one down is the first step down
	double below = mantissas[index - 3*exp] * pow(10, exp);
	if( (steps < 0) && (fabs(value/below - 1) > epsilon) )
		steps ++;
	index += steps;

	//Floor division, so negative indexes (values below 1) work too
	exp = (index >= 0) ? (index / 3) : -((2 - index) / 3);
	return mantissas[index - 3*exp] * pow(10, exp);
}

/**
	@brief Rounds a positive value up to the 1-2-5 sequence (..., 0.5, 1, 2, 5, 10, 20, ...) used by scope knobs

	A value already in the sequence is kept as it is.
 */
double Ceil125(double value)
{
	//A step down then up lands on the value itself if it's in the sequence, otherwise on the next value above it
	return Step125(Step125(value, -1), 1);
}

/**
	@brief Rounds a positive value down to the 1-2-5 sequence (..., 0.5, 1, 2, 5, 10, 20, ...) used by scope knobs

	A value already in the sequence is kept as it is.
 */
double Floor125(double value)
{
	return Step125(value, 0);
}

/**
	@brief Rounds a positive value to the nearest value in the 1-2-5 sequence, by ratio (so 1.5 goes to 2, not 1)
 */
double Round125(double value)
{
	double below = Floor125(value);
	double above = Ceil125(value);
	return (value / below < above / value) ? below : above;
}
