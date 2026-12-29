#include "DeploymentManager.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <winnetwk.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace
{
constexpr DWORD kAlreadyInstalledNoUpgrade = 0x8A15002B;
constexpr DWORD kPackageNotFound = 0x8A150014;

[[noreturn]] void ThrowWin32(const std::wstring& operation, DWORD error = GetLastError())
{
    throw std::runtime_error(
        std::string(operation.begin(), operation.end()) + ": " +
        "Windows error " + std::to_string(error));
}

std::wstring QuoteArgument(const std::wstring& argument)
{
    if (argument.find_first_of(L" \t\"") == std::wstring::npos)
    {
        return argument;
    }

    std::wstring result = L"\"";
    std::size_t backslashes = 0;
    for (const wchar_t character : argument)
    {
        if (character == L'\\')
        {
            ++backslashes;
        }
        else if (character == L'"')
        {
            result.append(backslashes * 2 + 1, L'\\');
            result.push_back(L'"');
            backslashes = 0;
        }
        else
        {
            result.append(backslashes, L'\\');
            backslashes = 0;
            result.push_back(character);
        }
    }
    result.append(backslashes * 2, L'\\');
    result.push_back(L'"');
    return result;
}

std::wstring FindExecutable(const std::wstring& name)
{
    if (name.find_first_of(L"\\/") != std::wstring::npos)
    {
        if (GetFileAttributesW(name.c_str()) != INVALID_FILE_ATTRIBUTES)
        {
            return name;
        }
        return {};
    }

    const DWORD required = SearchPathW(nullptr, name.c_str(), nullptr, 0, nullptr, nullptr);
    if (required == 0)
    {
        return {};
    }

    std::vector<wchar_t> buffer(static_cast<std::size_t>(required) + 1);
    const DWORD length = SearchPathW(
        nullptr, name.c_str(), nullptr, static_cast<DWORD>(buffer.size()), buffer.data(), nullptr);
    if (length == 0 || length >= buffer.size())
    {
        return {};
    }
    return std::wstring(buffer.data(), length);
}

std::wstring FindWinget()
{
    auto path = FindExecutable(L"winget.exe");
    if (!path.empty())
    {
        return path;
    }

    wchar_t localAppData[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableW(
        L"LOCALAPPDATA", localAppData, static_cast<DWORD>(std::size(localAppData)));
    if (length == 0 || length >= std::size(localAppData))
    {
        return {};
    }

    const auto alias = std::filesystem::path(localAppData) / L"Microsoft" / L"WindowsApps" /
                       L"winget.exe";
    return std::filesystem::exists(alias) ? alias.wstring() : std::wstring{};
}

DWORD RunProcess(
    const std::wstring& executable,
    const std::vector<std::wstring>& arguments)
{
    const auto resolvedExecutable = FindExecutable(executable);
    if (resolvedExecutable.empty())
    {
        throw std::runtime_error(
            std::string("could not find executable: ") +
            std::string(executable.begin(), executable.end()));
    }

    std::wstring commandLine = QuoteArgument(resolvedExecutable);
    for (const auto& argument : arguments)
    {
        commandLine.push_back(L' ');
        commandLine += QuoteArgument(argument);
    }
    std::vector<wchar_t> mutableCommandLine(commandLine.begin(), commandLine.end());
    mutableCommandLine.push_back(L'\0');

    STARTUPINFOW startupInfo{};
    startupInfo.cb = sizeof(startupInfo);
    startupInfo.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startupInfo.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startupInfo.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    const bool inheritStandardHandles =
        startupInfo.hStdInput != nullptr && startupInfo.hStdInput != INVALID_HANDLE_VALUE &&
        startupInfo.hStdOutput != nullptr && startupInfo.hStdOutput != INVALID_HANDLE_VALUE &&
        startupInfo.hStdError != nullptr && startupInfo.hStdError != INVALID_HANDLE_VALUE;
    if (inheritStandardHandles)
    {
        startupInfo.dwFlags = STARTF_USESTDHANDLES;
    }

    PROCESS_INFORMATION processInfo{};
    if (!CreateProcessW(
            resolvedExecutable.c_str(), mutableCommandLine.data(), nullptr, nullptr,
            inheritStandardHandles ? TRUE : FALSE,
            CREATE_UNICODE_ENVIRONMENT, nullptr, nullptr, &startupInfo, &processInfo))
    {
        ThrowWin32(L"CreateProcessW failed");
    }

    CloseHandle(processInfo.hThread);
    const DWORD waitResult = WaitForSingleObject(processInfo.hProcess, INFINITE);
    if (waitResult != WAIT_OBJECT_0)
    {
        const DWORD error = GetLastError();
        CloseHandle(processInfo.hProcess);
        ThrowWin32(L"waiting for child process failed", error);
    }

    DWORD exitCode = 0;
    if (!GetExitCodeProcess(processInfo.hProcess, &exitCode))
    {
        const DWORD error = GetLastError();
        CloseHandle(processInfo.hProcess);
        ThrowWin32(L"GetExitCodeProcess failed", error);
    }
    CloseHandle(processInfo.hProcess);
    return exitCode;
}

bool IsPathAccessible(const std::wstring& path)
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

class ShareConnection
{
public:
    explicit ShareConnection(std::wstring root) : m_root(std::move(root))
    {
        while (m_root.size() > 2 && (m_root.back() == L'\\' || m_root.back() == L'/'))
        {
            m_root.pop_back();
        }
        if (m_root.rfind(L"\\\\", 0) != 0)
        {
            throw std::invalid_argument("NAS root must be a UNC share path");
        }
        ConnectIfNeeded();
    }

    ~ShareConnection()
    {
        if (m_connected)
        {
            WNetCancelConnection2W(m_root.c_str(), 0, TRUE);
        }
    }

    const std::wstring& Root() const
    {
        return m_root;
    }

private:
    class ConsoleEchoGuard
    {
    public:
        ConsoleEchoGuard()
        {
            m_input = GetStdHandle(STD_INPUT_HANDLE);
            if (m_input == nullptr || m_input == INVALID_HANDLE_VALUE ||
                !GetConsoleMode(m_input, &m_originalMode))
            {
                throw std::runtime_error(
                    "NAS credentials are required; run from an interactive console or "
                    "configure Windows Credential Manager");
            }
            if (!SetConsoleMode(m_input, m_originalMode & ~ENABLE_ECHO_INPUT))
            {
                ThrowWin32(L"could not disable console echo for the NAS password");
            }
        }

        ~ConsoleEchoGuard()
        {
            SetConsoleMode(m_input, m_originalMode);
        }

    private:
        HANDLE m_input = nullptr;
        DWORD m_originalMode = 0;
    };

    class SensitiveString
    {
    public:
        ~SensitiveString()
        {
            if (!value.empty())
            {
                SecureZeroMemory(value.data(), value.size() * sizeof(wchar_t));
            }
        }

        std::wstring value;
    };

    std::wstring ReadPassword()
    {
        SensitiveString password;
        {
            ConsoleEchoGuard echoGuard;
            std::wcout << L"NAS password (input hidden): " << std::flush;
            if (!std::getline(std::wcin, password.value))
            {
                throw std::runtime_error("could not read NAS password from the console");
            }
        }
        std::wcout << L'\n';
        return password.value;
    }

    void ConnectIfNeeded()
    {
        if (IsPathAccessible(m_root))
        {
            return;
        }

        std::wstring username;
        std::wcout << L"NAS username: " << std::flush;
        if (!std::getline(std::wcin, username) || username.empty())
        {
            throw std::runtime_error("NAS username is required");
        }
        auto password = ReadPassword();

        NETRESOURCEW resource{};
        resource.dwType = RESOURCETYPE_DISK;
        resource.lpRemoteName = m_root.data();
        const DWORD connectResult = WNetAddConnection2W(
            &resource, password.data(), username.c_str(), 0);
        if (!password.empty())
        {
            SecureZeroMemory(password.data(), password.size() * sizeof(wchar_t));
        }
        if (connectResult != NO_ERROR)
        {
            throw std::runtime_error(
                std::string("connecting to NAS failed: ") +
                "Windows error " + std::to_string(connectResult));
        }

        m_connected = true;
        if (!IsPathAccessible(m_root))
        {
            WNetCancelConnection2W(m_root.c_str(), 0, TRUE);
            m_connected = false;
            throw std::runtime_error("NAS share is not accessible after connecting");
        }
    }

    std::wstring m_root;
    bool m_connected = false;
};

std::filesystem::path GetKnownFolder(REFKNOWNFOLDERID folderId)
{
    PWSTR rawPath = nullptr;
    const HRESULT result = SHGetKnownFolderPath(folderId, KF_FLAG_DEFAULT, nullptr, &rawPath);
    if (FAILED(result))
    {
        throw std::runtime_error("SHGetKnownFolderPath failed");
    }
    std::filesystem::path path(rawPath);
    CoTaskMemFree(rawPath);
    return path;
}

void CopyNewFiles(const std::filesystem::path& source, const std::filesystem::path& destination)
{
    if (!std::filesystem::is_directory(source))
    {
        throw std::runtime_error("a required NAS source directory does not exist");
    }

    std::filesystem::create_directories(destination);
    std::wcout << L"Copying " << source.wstring() << L" to " << destination.wstring() << L"...\n";
    const DWORD result = RunProcess(
        L"robocopy.exe",
        {source.wstring(), destination.wstring(), L"/E", L"/XC", L"/XN", L"/XO",
         L"/R:2", L"/W:2", L"/NFL", L"/NDL", L"/MT:16"});
    if (result >= 8)
    {
        throw std::runtime_error(
            "Robocopy failed with exit code " + std::to_string(result));
    }
    std::wcout << L"Robocopy completed with code " << result << L".\n";
}

bool SamePath(const std::wstring& left, const std::wstring& right)
{
    return CompareStringOrdinal(
               left.c_str(), static_cast<int>(left.size()), right.c_str(),
               static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

void AddMinGWToMachinePath()
{
    constexpr wchar_t kEnvironmentKey[] =
        L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment";
    HKEY key = nullptr;
    const LONG openResult = RegOpenKeyExW(
        HKEY_LOCAL_MACHINE, kEnvironmentKey, 0,
        KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY, &key);
    if (openResult != ERROR_SUCCESS)
    {
        ThrowWin32(L"opening machine environment registry key failed",
                   static_cast<DWORD>(openResult));
    }

    DWORD type = REG_EXPAND_SZ;
    DWORD bytes = 0;
    LONG queryResult = RegQueryValueExW(
        key, L"Path", nullptr, &type, nullptr, &bytes);
    if (queryResult != ERROR_SUCCESS && queryResult != ERROR_FILE_NOT_FOUND)
    {
        RegCloseKey(key);
        ThrowWin32(L"reading machine PATH failed", static_cast<DWORD>(queryResult));
    }

    std::wstring current;
    if (bytes != 0)
    {
        current.resize(bytes / sizeof(wchar_t));
        queryResult = RegQueryValueExW(
            key, L"Path", nullptr, &type,
            reinterpret_cast<BYTE*>(current.data()), &bytes);
        if (queryResult != ERROR_SUCCESS)
        {
            RegCloseKey(key);
            ThrowWin32(L"reading machine PATH failed", static_cast<DWORD>(queryResult));
        }
        while (!current.empty() && current.back() == L'\0')
        {
            current.pop_back();
        }
    }

    constexpr wchar_t kBinPath[] = L"C:\\mingw64\\bin";
    bool found = false;
    std::size_t start = 0;
    while (start <= current.size())
    {
        const std::size_t end = current.find(L';', start);
        const auto entry = current.substr(
            start, end == std::wstring::npos ? std::wstring::npos : end - start);
        if (SamePath(entry, kBinPath))
        {
            found = true;
            break;
        }
        if (end == std::wstring::npos)
        {
            break;
        }
        start = end + 1;
    }

    if (!found)
    {
        if (!current.empty() && current.back() != L';')
        {
            current.push_back(L';');
        }
        current += kBinPath;
        const DWORD setResult = RegSetValueExW(
            key, L"Path", 0, REG_EXPAND_SZ,
            reinterpret_cast<const BYTE*>(current.c_str()),
            static_cast<DWORD>((current.size() + 1) * sizeof(wchar_t)));
        if (setResult != ERROR_SUCCESS)
        {
            RegCloseKey(key);
            ThrowWin32(L"updating machine PATH failed", setResult);
        }
        std::wcout << L"Added C:\\mingw64\\bin to the machine PATH.\n";
    }
    else
    {
        std::wcout << L"C:\\mingw64\\bin is already in the machine PATH.\n";
    }
    RegCloseKey(key);

    DWORD_PTR ignored = 0;
    SendMessageTimeoutW(
        HWND_BROADCAST, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"Environment"),
        SMTO_ABORTIFHUNG, 5000, &ignored);
}

std::wstring Lowercase(std::wstring value)
{
    std::transform(value.begin(), value.end(), value.begin(),
                   [](wchar_t character) { return static_cast<wchar_t>(towlower(character)); });
    return value;
}

class TemporaryDirectory
{
public:
    TemporaryDirectory()
    {
        wchar_t tempPath[MAX_PATH]{};
        const DWORD length = GetTempPathW(
            static_cast<DWORD>(std::size(tempPath)), tempPath);
        if (length == 0 || length >= std::size(tempPath))
        {
            ThrowWin32(L"GetTempPathW failed");
        }

        m_path = std::filesystem::path(tempPath) /
                 (L"winget_install_" + std::to_wstring(GetCurrentProcessId()) + L"_" +
                  std::to_wstring(GetTickCount64()));
        if (!CreateDirectoryW(m_path.c_str(), nullptr))
        {
            ThrowWin32(L"creating WinGet package temporary directory failed");
        }
    }

    ~TemporaryDirectory()
    {
        std::error_code error;
        std::filesystem::remove_all(m_path, error);
        if (error)
        {
            std::cerr << "Could not remove temporary package directory "
                      << error.message() << '\n';
        }
    }

    const std::filesystem::path& Path() const
    {
        return m_path;
    }

private:
    std::filesystem::path m_path;
};

std::wstring EscapePowerShellLiteral(const std::wstring& value)
{
    std::wstring escaped = L"'";
    for (const wchar_t character : value)
    {
        escaped.push_back(character);
        if (character == L'\'')
        {
            escaped.push_back(L'\'');
        }
    }
    escaped.push_back(L'\'');
    return escaped;
}

std::vector<std::filesystem::path> FindFiles(
    const std::filesystem::path& directory,
    const std::wstring& prefix,
    const std::wstring& extension,
    const std::wstring& exactName = {})
{
    std::vector<std::filesystem::path> matches;
    if (!std::filesystem::is_directory(directory))
    {
        return matches;
    }

    for (const auto& entry : std::filesystem::recursive_directory_iterator(directory))
    {
        if (!entry.is_regular_file())
        {
            continue;
        }
        const auto filename = entry.path().filename().wstring();
        const auto lowerFilename = Lowercase(filename);
        const auto lowerExtension = Lowercase(entry.path().extension().wstring());
        if (!exactName.empty())
        {
            if (lowerFilename == Lowercase(exactName))
            {
                matches.push_back(entry.path());
            }
        }
        else if (lowerExtension == Lowercase(extension) &&
                 lowerFilename.rfind(Lowercase(prefix), 0) == 0)
        {
            matches.push_back(entry.path());
        }
    }
    std::sort(matches.begin(), matches.end());
    return matches;
}

void InstallAppxFile(const std::filesystem::path& powershell,
                     const std::filesystem::path& package)
{
    std::wcout << L"Installing package " << package.filename().wstring() << L"...\n";
    const auto command = L"Add-AppxPackage -Path " +
                         EscapePowerShellLiteral(package.wstring()) +
                         L" -ForceApplicationShutdown -ErrorAction Stop";
    const DWORD result = RunProcess(
        powershell.wstring(),
        {L"-NoProfile", L"-ExecutionPolicy", L"Bypass", L"-Command", command});
    if (result != 0)
    {
        std::wcerr << L"AppX installation failed with exit code " << result << L".\n";
        throw std::runtime_error("an AppX package could not be installed");
    }
}

bool CopyAndInstallWinGetPackages(const std::filesystem::path& sourceTools)
{
    const auto powershell = FindExecutable(L"powershell.exe");
    if (powershell.empty())
    {
        std::wcerr << L"PowerShell was not found; local WinGet packages were not installed.\n";
        return false;
    }

    if (!std::filesystem::is_directory(sourceTools))
    {
        std::wcout << L"No NAS tools directory; skipping local WinGet package installation.\n";
        return true;
    }

    TemporaryDirectory temporaryDirectory;
    std::size_t copied = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(sourceTools))
    {
        if (!entry.is_regular_file())
        {
            continue;
        }

        const auto extension = Lowercase(entry.path().extension().wstring());
        if (extension != L".appx" && extension != L".msixbundle")
        {
            continue;
        }

        const auto relative = std::filesystem::relative(entry.path(), sourceTools);
        const auto destination = temporaryDirectory.Path() / relative;
        std::filesystem::create_directories(destination.parent_path());
        std::filesystem::copy_file(
            entry.path(), destination, std::filesystem::copy_options::overwrite_existing);
        ++copied;
    }

    if (copied == 0)
    {
        std::wcout << L"No local .appx or .msixbundle packages found; skipping package installation.\n";
        return true;
    }

    const auto vclibs = FindFiles(temporaryDirectory.Path(), L"Microsoft.VCLibs", L".appx");
    const auto runtimes = FindFiles(
        temporaryDirectory.Path(), L"Microsoft.WindowsAppRuntime", L".appx");
    const auto installers = FindFiles(
        temporaryDirectory.Path(), L"", L"",
        L"Microsoft.DesktopAppInstaller_8wekyb3d8bbwe.msixbundle");

    bool success = true;
    const auto installGroup = [&](const std::vector<std::filesystem::path>& packages)
    {
        for (const auto& package : packages)
        {
            try
            {
                InstallAppxFile(powershell, package);
            }
            catch (const std::exception& error)
            {
                std::cerr << error.what() << '\n';
                success = false;
            }
        }
    };
    installGroup(vclibs);
    installGroup(runtimes);
    installGroup(installers);
    return success;
}

struct WingetPackage
{
    const wchar_t* id;
    const wchar_t* overrideArguments;
};

constexpr std::array<WingetPackage, 15> kInstallPackages{{
    {L"Git.Git", L"/o:DefaultBranchOption=main"},
    {L"GitHub.cli", nullptr},
    {L"OpenJS.NodeJS.LTS", nullptr},
    {L"pnpm.pnpm", nullptr},
    {L"agalwood.Motrix", nullptr},
    {L"XPDNH1FMW7NB40", nullptr},
    {L"Anomaly.OpenCode.Desktop", nullptr},
    {L"Microsoft.VisualStudioCode", nullptr},
    {L"aria2.aria2", nullptr},
    {L"Microsoft.VisualStudio.BuildTools",
     L"--wait --passive --add Microsoft.VisualStudio.Workload.VCTools "
     L"--includeRecommended --add Microsoft.VisualStudio.Component.VC.Tools.x86.x64 "
     L"--add Microsoft.VisualStudio.Component.Windows11SDK.26100 "
     L"--add Microsoft.VisualStudio.Component.VC.CMake.Project "
     L"--add Microsoft.VisualStudio.Component.TestTools.BuildTools "
     L"--add Microsoft.VisualStudio.Component.VC.ASAN "
     L"--add Microsoft.VisualStudio.Component.Vcpkg"},
    {L"9MTCFHS560NG", nullptr},
    {L"7zip.7zip", nullptr},
    {L"OpenSSLShiningLight.OpenSSL.Dev", nullptr},
    {L"Cloudflare.Warp", nullptr},
    {L"Cloudflare.cloudflared", nullptr},
}};

constexpr std::array<const wchar_t*, 10> kUninstallPackages{{
    L"HaiYing.OfficeAI",
    L"ARP\\Machine\\X86\\钉钉",
    L"Tencent.TencentMeeting",
    L"Hitencent.JisuPDF",
    L"ARP\\Machine\\X86\\QQMailPlugin",
    L"Tencent.QQMusic",
    L"ARP\\Machine\\X86\\DSMT6",
    L"Bandisoft.Bandizip",
    L"ARP\\Machine\\X86\\{38CE8FAD-2E31-4CA8-B671-1BA7A8A54B28}",
    L"GeoGebra.Classic",
}};

class PackageOperations
{
public:
    explicit PackageOperations(std::wstring winget) : m_winget(std::move(winget))
    {
    }

    void Install()
    {
        for (const auto& package : kInstallPackages)
        {
            std::wcout << L"Installing " << package.id << L"...\n";
            std::vector<std::wstring> arguments{
                L"install", L"--id", package.id, L"-e",
                L"--accept-package-agreements", L"--accept-source-agreements"};
            if (package.overrideArguments != nullptr)
            {
                arguments.push_back(L"--override");
                arguments.push_back(package.overrideArguments);
            }
            const DWORD result = RunProcess(m_winget, arguments);
            if (result == 0)
            {
                continue;
            }
            if (result == kAlreadyInstalledNoUpgrade)
            {
                std::wcout << L"No applicable update for " << package.id
                           << L"; it may already be installed.\n";
                continue;
            }
            ReportFailure(L"WinGet install", package.id, result);
        }
    }

    void UpgradeAll()
    {
        std::wcout << L"Upgrading installed packages...\n";
        const DWORD result = RunProcess(
            m_winget,
            {L"upgrade", L"--all", L"--accept-package-agreements",
             L"--accept-source-agreements"});
        if (result != 0)
        {
            ReportFailure(L"WinGet upgrade --all", L"", result);
        }
    }

    void Uninstall()
    {
        for (const auto* id : kUninstallPackages)
        {
            std::wcout << L"Uninstalling " << id << L"...\n";
            const DWORD result = RunProcess(
                m_winget,
                {L"uninstall", L"--id", id, L"-e", L"--silent",
                 L"--accept-source-agreements"});
            if (result != 0)
            {
                ReportFailure(L"WinGet uninstall", id, result);
            }
        }

        VerifyUninstallList();
    }

    bool HasFailures() const
    {
        return m_hasFailures;
    }

private:
    void ReportFailure(const wchar_t* operation, const wchar_t* id, DWORD result)
    {
        std::wcerr << operation;
        if (id != nullptr && id[0] != L'\0')
        {
            std::wcerr << L" [" << id << L"]";
        }
        std::wcerr << L" failed with exit code " << result << L".\n";
        m_hasFailures = true;
    }

    void VerifyUninstallList()
    {
        std::wcout << L"Checking requested uninstall results...\n";
        for (const auto* id : kUninstallPackages)
        {
            const DWORD result = RunProcess(
                m_winget,
                {L"list", L"--id", id, L"-e", L"--accept-source-agreements",
                 L"--disable-interactivity"});
            if (result == 0)
            {
                std::wcerr << L"Package is still listed as installed: " << id << L'\n';
                m_hasFailures = true;
            }
            else if (result != kPackageNotFound)
            {
                ReportFailure(L"WinGet uninstall verification", id, result);
            }
        }
    }

    std::wstring m_winget;
    bool m_hasFailures = false;
};

bool IsCurrentSessionProcess(DWORD processId)
{
    DWORD processSession = 0;
    DWORD currentSession = 0;
    return ProcessIdToSessionId(processId, &processSession) &&
           ProcessIdToSessionId(GetCurrentProcessId(), &currentSession) &&
           processSession == currentSession;
}

bool HasEdgeProcess()
{
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
    {
        ThrowWin32(L"creating process snapshot failed");
    }

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;
    if (Process32FirstW(snapshot, &entry))
    {
        do
        {
            if (_wcsicmp(entry.szExeFile, L"msedge.exe") == 0 &&
                IsCurrentSessionProcess(entry.th32ProcessID))
            {
                found = true;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return found;
}

void StopEdgeProcesses()
{
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
    {
        ThrowWin32(L"creating process snapshot failed");
    }

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry))
    {
        do
        {
            if (_wcsicmp(entry.szExeFile, L"msedge.exe") != 0 ||
                !IsCurrentSessionProcess(entry.th32ProcessID))
            {
                continue;
            }

            HANDLE process = OpenProcess(
                PROCESS_TERMINATE | SYNCHRONIZE, FALSE, entry.th32ProcessID);
            if (process == nullptr)
            {
                const DWORD error = GetLastError();
                CloseHandle(snapshot);
                ThrowWin32(L"opening Edge process failed", error);
            }
            if (!TerminateProcess(process, 1))
            {
                const DWORD error = GetLastError();
                CloseHandle(process);
                CloseHandle(snapshot);
                ThrowWin32(L"stopping Edge process failed", error);
            }
            WaitForSingleObject(process, 5000);
            CloseHandle(process);
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    Sleep(1000);
    if (HasEdgeProcess())
    {
        throw std::runtime_error("Edge is still running; bookmark files were not removed");
    }
}

std::filesystem::path CreateBookmarkBackupDirectory()
{
    const auto desktop = GetKnownFolder(FOLDERID_Desktop);
    SYSTEMTIME time{};
    GetLocalTime(&time);
    wchar_t name[64]{};
    swprintf(name, std::size(name), L"EdgeBookmarks-Backup-%04u%02u%02u_%02u%02u%02u",
             time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond);

    auto backup = desktop / name;
    if (std::filesystem::exists(backup))
    {
        backup += L"-" + std::to_wstring(GetCurrentProcessId());
    }
    std::filesystem::create_directory(backup);
    return backup;
}

void DeleteEdgeBookmarks()
{
    const auto defaultProfile =
        GetKnownFolder(FOLDERID_LocalAppData) / L"Microsoft" / L"Edge" /
        L"User Data" / L"Default";
    const std::array<std::filesystem::path, 2> files{
        defaultProfile / L"Bookmarks", defaultProfile / L"Bookmarks.bak"};

    std::vector<std::filesystem::path> existing;
    for (const auto& file : files)
    {
        if (std::filesystem::is_regular_file(file))
        {
            existing.push_back(file);
        }
    }
    if (existing.empty())
    {
        std::wcout << L"No Edge bookmark files were found.\n";
        return;
    }

    const auto backup = CreateBookmarkBackupDirectory();
    for (const auto& file : existing)
    {
        std::filesystem::copy_file(file, backup / file.filename());
    }

    StopEdgeProcesses();
    for (const auto& file : existing)
    {
        if (std::filesystem::is_regular_file(file))
        {
            std::filesystem::copy_file(
                file, backup / file.filename(),
                std::filesystem::copy_options::overwrite_existing);
            std::filesystem::remove(file);
        }
    }

    std::wcout << L"Edge bookmarks removed. Backup: " << backup.wstring() << L'\n';
}
}

bool IsProcessElevated()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
    {
        ThrowWin32(L"OpenProcessToken failed");
    }

    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    const BOOL success = GetTokenInformation(
        token, TokenElevation, &elevation, sizeof(elevation), &size);
    const DWORD error = GetLastError();
    CloseHandle(token);
    if (!success)
    {
        ThrowWin32(L"GetTokenInformation failed", error);
    }
    return elevation.TokenIsElevated != 0;
}

int RelaunchElevated(int argc, wchar_t* argv[])
{
    std::wstring parameters;
    for (int i = 1; i < argc; ++i)
    {
        if (!parameters.empty())
        {
            parameters.push_back(L' ');
        }
        parameters += QuoteArgument(argv[i]);
    }

    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS;
    info.lpVerb = L"runas";
    std::vector<wchar_t> executable(32768);
    const DWORD executableLength = GetModuleFileNameW(
        nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (executableLength == 0 || executableLength >= executable.size())
    {
        ThrowWin32(L"GetModuleFileNameW failed");
    }
    info.lpFile = executable.data();
    info.lpParameters = parameters.empty() ? nullptr : parameters.c_str();
    info.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&info))
    {
        const DWORD error = GetLastError();
        if (error == ERROR_CANCELLED)
        {
            std::wcerr << L"Administrator elevation was canceled.\n";
            return static_cast<int>(ERROR_CANCELLED);
        }
        ThrowWin32(L"could not relaunch with administrator privileges", error);
    }

    const DWORD waitResult = WaitForSingleObject(info.hProcess, INFINITE);
    if (waitResult != WAIT_OBJECT_0)
    {
        const DWORD error = GetLastError();
        CloseHandle(info.hProcess);
        ThrowWin32(L"waiting for elevated deployer failed", error);
    }
    DWORD exitCode = 1;
    if (!GetExitCodeProcess(info.hProcess, &exitCode))
    {
        const DWORD error = GetLastError();
        CloseHandle(info.hProcess);
        ThrowWin32(L"reading elevated deployer exit code failed", error);
    }
    CloseHandle(info.hProcess);
    return static_cast<int>(exitCode);
}

int RunDeployment(const DeploymentOptions& options)
{
    ShareConnection share(options.nasRoot);
    const std::filesystem::path sourceRoot(share.Root());
    const auto desktop = GetKnownFolder(FOLDERID_Desktop);

    CopyNewFiles(sourceRoot / L"mingw64", L"C:\\mingw64");
    CopyNewFiles(sourceRoot / L"code", desktop / L"code");
    AddMinGWToMachinePath();

    bool hadFailures = !CopyAndInstallWinGetPackages(sourceRoot / L"tools");
    auto winget = FindWinget();
    if (winget.empty())
    {
        std::wcout << L"Waiting for WinGet registration...\n";
        Sleep(5000);
        winget = FindWinget();
    }
    if (winget.empty())
    {
        std::wcerr << L"WinGet is not available after the local package step.\n";
        return 1;
    }

    PackageOperations packages(winget);
    if (options.mode == L"all" || options.mode == L"install")
    {
        packages.Install();
    }
    if (options.mode == L"all" || options.mode == L"update")
    {
        packages.UpgradeAll();
    }
    if (options.mode == L"all" || options.mode == L"uninstall")
    {
        packages.Uninstall();
    }

    if (options.deleteEdgeBookmarks)
    {
        DeleteEdgeBookmarks();
    }
    else
    {
        std::wcout << L"Edge bookmarks were preserved. Use --delete-edge-bookmarks to remove them "
                      L"after creating a backup.\n";
    }

    hadFailures = hadFailures || packages.HasFailures();
    return hadFailures ? 1 : 0;
}
