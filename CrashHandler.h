#pragma once

#include <Dbghelp.h>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>
#include <sstream>
#include <iomanip>
#include <detours.h>
#include <ShlObj.h>
#include <psapi.h>

#include "WindowsFunctions.h"

#pragma comment(lib, "Psapi.lib")

class CrashHandler
{
public:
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

private:
	CrashHandler() { m_normalCrashHandler = ::SetUnhandledExceptionFilter(unhandledHandler); }

private:
	static void makeMinidump(EXCEPTION_POINTERS *e)
	{
		auto hDbgHelp = LoadLibraryA("dbghelp");
	
		if (hDbgHelp == nullptr)
		    return;
	
		auto pMiniDumpWriteDump = (decltype(&MiniDumpWriteDump))GetProcAddress(hDbgHelp, "MiniDumpWriteDump");
	
		if (pMiniDumpWriteDump == nullptr)
		    return;

		MINIDUMP_EXCEPTION_INFORMATION exceptionInfo;
		exceptionInfo.ThreadId = GetCurrentThreadId();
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

		if (!instance().m_errorMessage.empty())
		    MessageBoxA(NULL, instance().m_errorMessage.c_str(), instance().m_errorTitle.c_str(), MB_OK | MB_ICONERROR | MB_TASKMODAL);

		HANDLE hFileStackDmp = CreateFileW(finalPath_StackDmp.c_str(), GENERIC_WRITE, FILE_SHARE_READ, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
	
		if (hFileStackDmp != INVALID_HANDLE_VALUE)
		{
		    // Small dmp with just stack, in case heap is huge and something goes wrong with how easy it is to open
		    auto dumped = pMiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), hFileStackDmp, MINIDUMP_TYPE(MiniDumpWithIndirectlyReferencedMemory | MiniDumpScanMemory), e ? &exceptionInfo : nullptr, nullptr, nullptr);
		    sendReportToSentry(instance().m_logfilePaths, finalPath_StackDmp, instance().m_sentryURI, e);
		    CloseHandle(hFileStackDmp);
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

		return json + "}}";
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

	EXCEPTION_POINTERS *m_exceptionPointers = nullptr;

	// Detour function
	static void MyExit(int status)
	{
		// OBS crash handler calls exit() at the end
		makeMinidump(instance().m_exceptionPointers);
		instance().m_exceptionPointers = nullptr;
	}

	static LONG CALLBACK unhandledHandler(EXCEPTION_POINTERS* e)
	{
		instance().m_exceptionPointers = e;

		// Override exit function
		if (instance().m_normalCrashHandler)
		{
		    HMODULE hModules[1024];
		    DWORD cbNeeded;
		    if (EnumProcessModules(GetCurrentProcess(), hModules, sizeof(hModules), &cbNeeded))
		    {
			    for (unsigned int i = 0; i < (cbNeeded / sizeof(HMODULE)); i++)
			    {
				    char szModuleName[MAX_PATH];
				    if (GetModuleFileNameExA(GetCurrentProcess(), hModules[i], szModuleName, sizeof(szModuleName)))
				    {
					    if (strstr(szModuleName, "msvcrt.dll") || strstr(szModuleName, "ucrtbase.dll"))
					    {
						    FARPROC pExit = GetProcAddress(hModules[i], "exit");

						    if (pExit != NULL)
						    {
							    // Hook the exit function in the main module
							    DetourTransactionBegin();
							    DetourUpdateThread(GetCurrentThread());
							    DetourAttach((void **)&pExit, (void *)MyExit);
							    DetourTransactionCommit();
						    }
					    }
				    }
			    }
		    }

		    // If not handled, call the previous filter if it exists
		    if (instance().m_normalCrashHandler != nullptr)
			    instance().m_normalCrashHandler(e);
		}

		// Run ours if haven't yet
		if (instance().m_exceptionPointers != nullptr)
			makeMinidump(e);

		return EXCEPTION_CONTINUE_SEARCH;
	}
};
