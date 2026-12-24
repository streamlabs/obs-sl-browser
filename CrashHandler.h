#pragma once

#include <Dbghelp.h>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>
#include <memory>
#include <new>
#include <sstream>
#include <iomanip>
#include <intrin.h>
#include <ShlObj.h>

#include "WindowsFunctions.h"

class CrashHandler
{
public:
	class FreezeReport
	{
	public:
		FreezeReport(DWORD uiThreadId, const std::wstring &helperPath, const std::wstring &workingDirectory)
			: m_uiThreadId(uiThreadId)
		{
			if (helperPath.empty() || workingDirectory.empty())
				return;

			wchar_t directory[MAX_PATH];
			const DWORD length = GetTempPathW(MAX_PATH, directory);
			if (!length || length >= MAX_PATH)
				return;

			wchar_t path[MAX_PATH];
			if (!GetTempFileNameW(directory, L"slf", 0, path))
				return;

			m_snapshot = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
						FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
			if (m_snapshot == INVALID_HANDLE_VALUE)
			{
				DeleteFileW(path);
				return;
			}

			try
			{
				if (!captureSnapshot(helperPath, workingDirectory))
					discardSnapshot();
			}
			catch (const std::bad_alloc &)
			{
				discardSnapshot();
			}
		}

		~FreezeReport() { discardSnapshot(); }

		FreezeReport(const FreezeReport &) = delete;
		FreezeReport &operator=(const FreezeReport &) = delete;

		void discardSnapshot()
		{
			if (m_snapshot != INVALID_HANDLE_VALUE)
			{
				CloseHandle(m_snapshot);
				m_snapshot = INVALID_HANDLE_VALUE;
			}
		}

		[[noreturn]] void forceClose(ULONGLONG promptElapsedMs) const
		{
			t_freezeReport = this;
			t_freezePromptElapsedMs = promptElapsedMs;
			RaiseException(kFreezeException, EXCEPTION_NONCONTINUABLE, 0, nullptr);
			std::abort();
		}

		static int runHelper(std::string_view pipeArg)
		{
			uintptr_t pipe = 0;
			const auto parsed = std::from_chars(pipeArg.data(), pipeArg.data() + pipeArg.size(), pipe);
			if (parsed.ec != std::errc{} || parsed.ptr != pipeArg.data() + pipeArg.size() || !pipe)
				return EXIT_FAILURE;

			const HANDLE control = reinterpret_cast<HANDLE>(pipe);
			SnapshotRequest request{};
			DWORD read = 0;
			const bool received = ReadFile(control, &request, sizeof(request), &read, nullptr) &&
					      read == sizeof(request);
			CloseHandle(control);
			if (!received || WaitForSingleObject(request.cancel, 0) != WAIT_TIMEOUT)
				return EXIT_FAILURE;

			MINIDUMP_CALLBACK_INFORMATION callbacks{filterSnapshot, &request};
			return writeMinidump(request.process, request.file, MiniDumpNormal, nullptr, &callbacks)
				? EXIT_SUCCESS : EXIT_FAILURE;
		}

	private:
		friend class CrashHandler;

		struct SnapshotRequest
		{
			HANDLE process;
			HANDLE file;
			HANDLE cancel;
			DWORD uiThreadId;
		};

		bool captureSnapshot(const std::wstring &helperPath, const std::wstring &workingDirectory) const
		{
			using UniqueHandle = std::unique_ptr<void, decltype(&CloseHandle)>;
			HANDLE rawRead = nullptr;
			HANDLE rawWrite = nullptr;
			if (!CreatePipe(&rawRead, &rawWrite, nullptr, 0))
				return false;
			UniqueHandle readPipe(rawRead, CloseHandle);
			UniqueHandle writePipe(rawWrite, CloseHandle);
			if (!SetHandleInformation(readPipe.get(), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT))
				return false;

			const UniqueHandle cancel(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
			if (!cancel)
				return false;

			SIZE_T bytes = 0;
			InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
			if (!bytes)
				return false;
			std::vector<BYTE> storage(bytes);
			const auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
			if (!InitializeProcThreadAttributeList(attributes, 1, 0, &bytes))
				return false;
			const std::unique_ptr<_PROC_THREAD_ATTRIBUTE_LIST, decltype(&DeleteProcThreadAttributeList)>
				attributeList(attributes, DeleteProcThreadAttributeList);
			HANDLE inherited = readPipe.get();
			if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
						       &inherited, sizeof(inherited), nullptr, nullptr))
				return false;

			STARTUPINFOEXW startup{};
			startup.StartupInfo.cb = sizeof(startup);
			startup.lpAttributeList = attributes;
			PROCESS_INFORMATION child{};
			std::wstring command = L"sl-browser --capture-ui-freeze " +
				std::to_wstring(reinterpret_cast<uintptr_t>(readPipe.get()));
			if (!CreateProcessW(helperPath.c_str(), command.data(), nullptr, nullptr, TRUE,
					    EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr,
					    workingDirectory.c_str(), &startup.StartupInfo, &child))
				return false;
			CloseHandle(child.hThread);
			const UniqueHandle helper(child.hProcess, CloseHandle);
			readPipe.reset();

			// Keep access to OBS and the output file out of other children that inherit handles.
			const HANDLE current = GetCurrentProcess();
			SnapshotRequest request{};
			request.uiThreadId = m_uiThreadId;
			if (!DuplicateHandle(current, current, helper.get(), &request.process,
					     PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, 0) ||
			    !DuplicateHandle(current, m_snapshot, helper.get(), &request.file, GENERIC_WRITE, FALSE, 0) ||
			    !DuplicateHandle(current, cancel.get(), helper.get(), &request.cancel, SYNCHRONIZE, FALSE, 0))
				return false;

			DWORD written = 0;
			if (!WriteFile(writePipe.get(), &request, sizeof(request), &written, nullptr) ||
			    written != sizeof(request))
				return false;
			writePipe.reset();

			// Cancel cooperatively so DbgHelp can resume any threads it suspended.
			if (WaitForSingleObject(helper.get(), 2000) != WAIT_OBJECT_0)
			{
				SetEvent(cancel.get());
				return false;
			}
			DWORD exitCode = EXIT_FAILURE;
			return GetExitCodeProcess(helper.get(), &exitCode) && exitCode == EXIT_SUCCESS;
		}

		static BOOL CALLBACK filterSnapshot(PVOID param, PMINIDUMP_CALLBACK_INPUT input,
						    MINIDUMP_CALLBACK_OUTPUT *output)
		{
			const auto &request = *static_cast<const SnapshotRequest *>(param);
			if (input->CallbackType == IncludeThreadCallback)
				return input->IncludeThread.ThreadId == request.uiThreadId;
			if (input->CallbackType == CancelCallback)
			{
				output->CheckCancel = TRUE;
				output->Cancel = WaitForSingleObject(request.cancel, 0) == WAIT_OBJECT_0;
			}
			return TRUE;
		}

		DWORD m_uiThreadId;
		HANDLE m_snapshot = INVALID_HANDLE_VALUE;
	};

	void reportBeforePreviousFilter() { m_reportBeforePreviousFilter.store(true, std::memory_order_release); }
	void setUploadMsg(const std::string &msg) { m_uploadMessage = msg; }
	void setUploadTitle(const std::string &msg) { m_uploadTitle = msg; }
	void setErrorMsg(const std::string &msg) { m_errorMessage = msg; }
	void setErrorTitle(const std::string &msg) { m_errorTitle = msg; }
	void setSentryUri(const std::string &uri) { m_sentryURI = uri; }
	void setObsRuntimeVersion(const char *version) { m_obsRuntimeVersion = version ? version : ""; }
	void addLogfilePath(const std::filesystem::path &path) { m_logfilePaths.push_back(path); }

public:
	static CrashHandler& instance()
	{
		static CrashHandler a;
		return a;
	}

private:
	std::string m_errorTitle;
	std::string m_errorMessage;
	std::string m_uploadTitle;
	std::string m_uploadMessage;
	std::string m_sentryURI;
	std::string m_obsRuntimeVersion;
	std::vector<std::filesystem::path> m_logfilePaths;
	LPTOP_LEVEL_EXCEPTION_FILTER m_normalCrashHandler = nullptr;
	std::atomic<bool> m_reportBeforePreviousFilter{false};
	std::atomic<DWORD> m_reportingThreadId{0};
	// A timestamp records when dump creation starts. Reserve two values for terminal states.
	static constexpr ULONGLONG kReportFinished = UINT64_MAX;
	static constexpr ULONGLONG kReportTimedOut = kReportFinished - 1;
	std::atomic<ULONGLONG> m_reportProgress{0};
	void *volatile *m_hostExitSlot = nullptr;

private:
	static constexpr DWORD kFreezeException = 0xE0534C01;
	inline static thread_local const FreezeReport *t_freezeReport = nullptr;
	inline static thread_local ULONGLONG t_freezePromptElapsedMs = 0;

	CrashHandler()
	{
		m_hostExitSlot = findHostExitImport();
		m_normalCrashHandler = ::SetUnhandledExceptionFilter(unhandledHandler);
	}

	[[noreturn]] static void terminateCrashedProcess(UINT status)
	{
		// Skip CRT and DLL teardown in a process that may still hold locks.
		TerminateProcess(GetCurrentProcess(), status);
		__fastfail(FAST_FAIL_FATAL_APP_EXIT);
	}

	void waitForReport(UINT timeoutStatus)
	{
		// A waiting thread can hold a lock the reporter needs. Give the native
		// handler time to finish, then allow a fresh window to dump and upload.
		constexpr ULONGLONG timeoutMs = 120000;
		const ULONGLONG waitStartedAt = GetTickCount64();
		for (;;)
		{
			const ULONGLONG now = GetTickCount64();
			ULONGLONG progress = m_reportProgress.load();
			if (progress == kReportFinished)
				return;
			// Commit to termination only while the phase that timed out is still current.
			if (progress == kReportTimedOut || (now >= (std::max)(waitStartedAt, progress) + timeoutMs && m_reportProgress.compare_exchange_strong(progress, kReportTimedOut)))
				terminateCrashedProcess(timeoutStatus);
			Sleep(50);
		}
	}

private:
	static bool writeMinidump(HANDLE process, HANDLE file, MINIDUMP_TYPE type, MINIDUMP_EXCEPTION_INFORMATION *exception,
				  MINIDUMP_CALLBACK_INFORMATION *callbacks = nullptr)
	{
		const HMODULE dbgHelp = LoadLibraryW(L"dbghelp.dll");
		const auto writeDump = dbgHelp
			? reinterpret_cast<decltype(&MiniDumpWriteDump)>(GetProcAddress(dbgHelp, "MiniDumpWriteDump"))
			: nullptr;
		const bool written = writeDump && writeDump(process, GetProcessId(process), file, type,
							    exception, nullptr, callbacks);
		if (dbgHelp)
			FreeLibrary(dbgHelp);
		return written;
	}

	static void makeMinidump(EXCEPTION_POINTERS *e, DWORD faultingThreadId)
	{
		MINIDUMP_EXCEPTION_INFORMATION exceptionInfo;
		exceptionInfo.ThreadId = faultingThreadId;
		exceptionInfo.ExceptionPointers = e;
		exceptionInfo.ClientPointers = FALSE;
	
		char moduleFileName[MAX_PATH];
		GetModuleFileNameA(GetModuleHandleA(0), moduleFileName, MAX_PATH);
		std::string exeName = std::filesystem::path(moduleFileName).stem().string();
	
		SYSTEMTIME st;
		GetSystemTime(&st);
	
		std::ostringstream oss;
		oss << std::setfill('0')
		    << std::setw(4) << st.wYear
		    << std::setw(2) << st.wMonth
		    << std::setw(2) << st.wDay << '_'
		    << std::setw(2) << st.wHour
		    << std::setw(2) << st.wMinute
		    << std::setw(2) << st.wSecond << ".dmp";	
	
		const std::filesystem::path roamingPath = WindowsFunctions::RoamingAppDataPath();
		const std::filesystem::path prefix = roamingPath.empty() ? std::filesystem::path(L"Crashes") : roamingPath / L"StreamlabsOBS" / L"Crashes";

		std::string timestamp = oss.str();
		std::filesystem::path finalPath_FullDmp = prefix / (exeName + timestamp);
		std::filesystem::path finalPath_StackDmp = prefix / (exeName + "_stack_" + timestamp);

		std::error_code ec;
		std::filesystem::create_directories(prefix, ec);

		HANDLE hFileStackDmp = CreateFileW(finalPath_StackDmp.c_str(), GENERIC_WRITE, FILE_SHARE_READ, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
	
		if (hFileStackDmp != INVALID_HANDLE_VALUE)
		{
		    // Small dmp with just stack, in case heap is huge and something goes wrong with how easy it is to open
		    const bool dumped = writeMinidump(GetCurrentProcess(), hFileStackDmp,
						      MINIDUMP_TYPE(MiniDumpWithIndirectlyReferencedMemory | MiniDumpScanMemory),
						      e ? &exceptionInfo : nullptr);
		    CloseHandle(hFileStackDmp);
		    if (dumped)
			sendReportToSentry(instance().m_logfilePaths, finalPath_StackDmp, instance().m_sentryURI, e);
		    std::filesystem::remove(finalPath_StackDmp, ec);
		}

		// todo
		
		//int ret = MessageBoxA(NULL, instance().m_uploadMessage.c_str(), instance().m_uploadTitle.c_str(), MB_YESNO | MB_ICONQUESTION | MB_TASKMODAL);
		//
		//if (ret == IDYES)
		//{
		//    HANDLE hFileFullDmp = CreateFileA(finalPath_FullDmp.c_str(), GENERIC_WRITE, FILE_SHARE_READ, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
		//
		//    if (hFileFullDmp != INVALID_HANDLE_VALUE)
		//    {
		//	    // Full dmp with everything
		//	    auto dumped = pMiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), hFileFullDmp,
		//					     MINIDUMP_TYPE(MiniDumpWithFullMemory | MiniDumpWithHandleData | MiniDumpWithThreadInfo | MiniDumpWithProcessThreadData | MiniDumpWithFullMemoryInfo | MiniDumpWithUnloadedModules | MiniDumpIgnoreInaccessibleMemory),
		//					     e ? &exceptionInfo : nullptr, nullptr, nullptr);
		//
		//	    CloseHandle(hFileFullDmp);
		//    }
		//}
	}

	static std::string jsonEscape(const std::string &in)
	{
		std::string out;
		for (unsigned char c : in)
		{
			if (c == '"' || c == '\\')
			{
				out += '\\';
				out += (char)c;
			}
			else if (c < 0x20)
			{
				char buf[8];
				snprintf(buf, sizeof(buf), "\\u%04x", c);
				out += buf;
			}
			else
				out += (char)c;
		}
		return out;
	}

	struct CrashSite
	{
		std::string module;
		std::string offset;
		std::string moduleId;
	};

	static CrashSite describeCrashSite(const EXCEPTION_POINTERS *e)
	{
		CrashSite site;

		if (!e || !e->ExceptionRecord)
			return site;

		const void *address = e->ExceptionRecord->ExceptionAddress;
		if (!address)
			return site;
		HMODULE hModule = nullptr;

		if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)address, &hModule) || !hModule)
			return site;

		wchar_t modulePath[MAX_PATH];
		DWORD len = GetModuleFileNameW(hModule, modulePath, MAX_PATH);

		if (len == 0 || len >= MAX_PATH)
			return site;

		const auto *dos = (const IMAGE_DOS_HEADER *)hModule;
		const auto *nt = (const IMAGE_NT_HEADERS *)((const BYTE *)hModule + dos->e_lfanew);

		char buf[32];
		snprintf(buf, sizeof(buf), "0x%llx", (unsigned long long)((const BYTE *)address - (const BYTE *)hModule));
		site.offset = buf;
		snprintf(buf, sizeof(buf), "%08lx%lx", (unsigned long)nt->FileHeader.TimeDateStamp, (unsigned long)nt->OptionalHeader.SizeOfImage);
		site.moduleId = buf;
		site.module = WindowsFunctions::PathToUtf8(std::filesystem::path(modulePath).filename());
		return site;
	}

	static std::string buildSentryJson(const std::string &version, const std::string &runtimeVersion, const std::string &githubRevision, const std::string &revision, const CrashSite &site)
	{
		std::string json = "{\"release\":\"" + jsonEscape(version) + "\", \"tags\":{\"gitrev\":\"" + jsonEscape(githubRevision) + "\", \"revision\":\"" + jsonEscape(revision) + "\", \"obs_build_version\":\"" + jsonEscape(version) + "\"";

		if (!runtimeVersion.empty())
			json += ", \"obs_runtime_version\":\"" + jsonEscape(runtimeVersion) + "\"";

		if (!site.module.empty())
			json += ", \"crash_module\":\"" + jsonEscape(site.module) + "\", \"crash_offset\":\"" + jsonEscape(site.offset) + "\", \"crash_module_id\":\"" + jsonEscape(site.moduleId) + "\"";

		if (t_freezeReport)
			json += ", \"crash_reason\":\"ui_watchdog_force_close\"";

		json += "}";
		if (t_freezeReport)
			json += ", \"extra\":{\"ui_thread_id\":" + std::to_string(t_freezeReport->m_uiThreadId) +
				", \"watchdog_prompt_elapsed_ms\":" + std::to_string(t_freezePromptElapsedMs) + "}";
		return json + "}";
	}

	static void appendFreezeSnapshot(std::string &payload, HANDLE file)
	{
		constexpr DWORD maxSnapshotSize = 2 * 1024 * 1024;
		LARGE_INTEGER size;
		if (file == INVALID_HANDLE_VALUE || !GetFileSizeEx(file, &size) ||
		    size.QuadPart <= 0 || size.QuadPart > maxSnapshotSize ||
		    !SetFilePointerEx(file, {}, nullptr, FILE_BEGIN))
			return;

		std::string snapshot(static_cast<size_t>(size.QuadPart), '\0');
		DWORD read = 0;
		if (!ReadFile(file, snapshot.data(), static_cast<DWORD>(snapshot.size()), &read, nullptr) ||
		    read != snapshot.size())
			return;

		payload += "Content-Disposition: form-data; name=\"ui_freeze_snapshot\"; filename=\"ui-freeze.dmp\"\r\n";
		payload += "Content-Type: application/octet-stream\r\n\r\n";
		payload += snapshot + "\r\n--BOUNDARY\r\n";
	}

	static void sendReportToSentry(const std::vector<std::filesystem::path> &logfiles, const std::filesystem::path &minidump_path, const std::string &uri, const EXCEPTION_POINTERS *e)
	{
		DWORD httpCode = 0;
		DWORD timeoutMS = 10000;

		std::string method = "POST";
		std::string headers = "Content-Type: multipart/form-data; boundary=BOUNDARY\r\n";
		std::string response;
		std::string payload;
		std::string version;
		std::string githubRevision;
		std::string revision;

		#ifdef SL_OBS_VERSION
			version = SL_OBS_VERSION;
		#else
			version = "debug";
		#endif

		#ifdef GITHUB_REVISION
			githubRevision = GITHUB_REVISION;
		#else
			githubRevision = "debug";
		#endif

		#ifdef SL_REVISION
			revision = SL_REVISION;
		#else
			revision = "debug";
		#endif

		// Read .dmp file content
		std::ifstream minidump_file(minidump_path, std::ios::binary);
		std::string minidumpContent((std::istreambuf_iterator<char>(minidump_file)), std::istreambuf_iterator<char>());

		// Construct payload
		payload += "--BOUNDARY\r\n";
		payload += "Content-Disposition: form-data; name=\"upload_file_minidump\"; filename=\"mini.dmp\"\r\n";
		payload += "Content-Type: application/octet-stream\r\n";
		payload += "\r\n";
		payload += minidumpContent + "\r\n";
		payload += "--BOUNDARY\r\n";

		if (t_freezeReport)
			appendFreezeSnapshot(payload, t_freezeReport->m_snapshot);

		for (size_t i = 0; i < logfiles.size(); ++i)
		{
			const std::filesystem::path &logfile_path = logfiles[i];

			// Open log file
			std::ifstream logfile(logfile_path, std::ios::binary | std::ios::ate);
			std::streamsize size = logfile.tellg();

			if (size <= 0)
				continue;

			logfile.seekg(0, std::ios::beg);
			
			// If the log file is larger than 2MB, we want to keep only the last 2MB
			const std::streamsize maxSize = 2 * 1024 * 1024;
			if (size > maxSize)
			    logfile.seekg(-maxSize, std::ios::end);
			
			// Read the log file content into a string
			std::string logfileContent((std::istreambuf_iterator<char>(logfile)), std::istreambuf_iterator<char>());
			std::string filename = WindowsFunctions::PathToUtf8(logfile_path.filename());

			// Construct payload
			payload += "Content-Disposition: form-data; name=\"log_file" + std::to_string(i) + "\"; filename=\"" + filename + "\"\r\n";
			payload += "Content-Type: text/plain\r\n";
			payload += "\r\n";
			payload += logfileContent + "\r\n";
			payload += "--BOUNDARY\r\n";
		}

		// Construct tags payload
		payload += "Content-Disposition: form-data; name=\"sentry\"\r\n";
		payload += "\r\n";
		payload += buildSentryJson(version, instance().m_obsRuntimeVersion, githubRevision, revision, describeCrashSite(e)) + "\r\n";
		payload += "--BOUNDARY--\r\n";


		// Ship it
		WindowsFunctions::HTTPRequest(uri, method, headers, &httpCode, timeoutMS, response, payload, "application/json");
	}

	using ExitFunction = void (__cdecl *)(int);

	struct CrashContext
	{
		EXCEPTION_POINTERS *exception;
		DWORD threadId;
		bool reported = false;
	};

	inline static thread_local CrashContext *t_crashContext = nullptr;

	static void attemptReport(const CrashContext &context)
	{
		try
		{
			makeMinidump(context.exception, context.threadId);
		}
		catch (...)
		{
			// An upload or dump preparation failure must still allow process termination.
		}
	}

	static void reportWithExceptionGuard(CrashContext &context)
	{
		bool reportStarted = false;
		__try
		{
			if (context.reported)
				return;
			context.reported = true;
			ULONGLONG notStarted = 0;
			if (!instance().m_reportProgress.compare_exchange_strong(notStarted, GetTickCount64()))
				return;
			reportStarted = true;
			attemptReport(context);
		}
		__except (EXCEPTION_EXECUTE_HANDLER)
		{
			// A second hardware fault during reporting must not prevent process termination.
		}

		if (!reportStarted)
			return;
		__try
		{
			const auto &handler = instance();
			if (!handler.m_errorMessage.empty())
				MessageBoxA(NULL, handler.m_errorMessage.c_str(), handler.m_errorTitle.c_str(), MB_OK | MB_ICONERROR | MB_TASKMODAL);
		}
		__except (EXCEPTION_EXECUTE_HANDLER)
		{
			// A dialog fault must not prevent process termination.
		}
	}

	[[noreturn]] static void __cdecl exitWithReport(int status)
	{
		if (t_crashContext)
			reportWithExceptionGuard(*t_crashContext);
		else
			// An unrelated exit through the temporary hook must not interrupt the crash report.
			instance().waitForReport(static_cast<UINT>(status));

		terminateCrashedProcess(static_cast<UINT>(status));
	}

	static LONG callPreviousFilter(LPTOP_LEVEL_EXCEPTION_FILTER filter, EXCEPTION_POINTERS *e)
	{
		__try
		{
			return filter(e);
		}
		__except (EXCEPTION_EXECUTE_HANDLER)
		{
			// The original fault context is still available if OBS faults while handling it.
			return EXCEPTION_CONTINUE_SEARCH;
		}
	}

	static bool replaceExitImport(void *volatile *slot, ExitFunction expected, ExitFunction replacement)
	{
		auto *address = const_cast<void **>(slot);
		DWORD protection = 0;
		if (!VirtualProtect(address, sizeof(*slot), PAGE_READWRITE, &protection))
			return false;

		void *previous = InterlockedCompareExchangePointer(
			slot, reinterpret_cast<void *>(replacement), reinterpret_cast<void *>(expected));
		DWORD ignored;
		VirtualProtect(address, sizeof(*slot), protection, &ignored);
		return previous == reinterpret_cast<void *>(expected);
	}

	static void *volatile *findHostExitImport()
	{
		const auto *image = reinterpret_cast<const BYTE *>(GetModuleHandleW(nullptr));
		if (!image)
			return nullptr;
		const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(image);
		if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < static_cast<LONG>(sizeof(IMAGE_DOS_HEADER)))
			return nullptr;
		const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(image + dos->e_lfanew);
		if (nt->Signature != IMAGE_NT_SIGNATURE ||
		    nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_IMPORT)
			return nullptr;
		const DWORD imageSize = nt->OptionalHeader.SizeOfImage;
		const auto &imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
		if (imageSize < sizeof(IMAGE_THUNK_DATA) ||
		    !imports.VirtualAddress || imports.VirtualAddress >= imageSize ||
		    imports.Size > imageSize - imports.VirtualAddress)
			return nullptr;

		const auto *descriptor = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR *>(image + imports.VirtualAddress);
		for (DWORD i = 0; i < imports.Size / sizeof(*descriptor) && descriptor[i].Name; ++i)
		{
			DWORD name = descriptor[i].OriginalFirstThunk;
			DWORD entry = descriptor[i].FirstThunk;
			if (!name || !entry)
				continue;

			for (; name <= imageSize - sizeof(IMAGE_THUNK_DATA) && entry <= imageSize - sizeof(IMAGE_THUNK_DATA);
			     name += sizeof(IMAGE_THUNK_DATA), entry += sizeof(IMAGE_THUNK_DATA))
			{
				const auto *lookup = reinterpret_cast<const IMAGE_THUNK_DATA *>(image + name);
				const auto data = lookup->u1.AddressOfData;
				if (!data)
					break;
				if (IMAGE_SNAP_BY_ORDINAL(data) ||
				    data > imageSize - offsetof(IMAGE_IMPORT_BY_NAME, Name) - sizeof("exit"))
					continue;
				const auto *import = reinterpret_cast<const IMAGE_IMPORT_BY_NAME *>(image + data);
				if (std::memcmp(import->Name, "exit", sizeof("exit")) != 0)
					continue;

				return reinterpret_cast<void *volatile *>(const_cast<BYTE *>(image + entry));
			}
		}
		return nullptr;
	}

	ExitFunction hookHostExit()
	{
		if (!m_hostExitSlot)
			return nullptr;
		const auto original = reinterpret_cast<ExitFunction>(*m_hostExitSlot);
		return original && replaceExitImport(m_hostExitSlot, original, exitWithReport) ? original : nullptr;
	}

	static LONG CALLBACK unhandledHandler(EXCEPTION_POINTERS *e)
	{
		auto &handler = instance();
		const DWORD threadId = GetCurrentThreadId();
		DWORD reportingThreadId = 0;
		if (!handler.m_reportingThreadId.compare_exchange_strong(reportingThreadId, threadId))
		{
			// A nested fault on the reporting thread must never wait on itself.
			if (reportingThreadId != threadId)
				handler.waitForReport(e->ExceptionRecord->ExceptionCode);
			return EXCEPTION_CONTINUE_SEARCH;
		}

		CrashContext context{e, threadId};
		t_crashContext = &context;
		LONG result = EXCEPTION_CONTINUE_SEARCH;
		ExitFunction originalExit = nullptr;
		if (handler.m_normalCrashHandler)
		{
			// OBS's filter handles its own report first. The proxy's CRT filter
			// can fail-fast on C++ exceptions, so the proxy reports before calling it.
			if (!handler.m_reportBeforePreviousFilter.load(std::memory_order_acquire))
				originalExit = handler.hookHostExit();
			if (!originalExit)
				reportWithExceptionGuard(context);
			result = callPreviousFilter(handler.m_normalCrashHandler, e);
		}

		// Cover a missing previous filter or an OBS filter that returned without exiting.
		reportWithExceptionGuard(context);
		if (originalExit)
			replaceExitImport(handler.m_hostExitSlot, exitWithReport, originalExit);
		t_crashContext = nullptr;
		ULONGLONG progress = handler.m_reportProgress.load();
		if (progress != kReportTimedOut)
			handler.m_reportProgress.compare_exchange_strong(progress, kReportFinished);
		return result;
	}
};
